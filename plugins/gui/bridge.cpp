#include "bridge.hpp"
#include "gui_state.hpp"
#include "qt_bridge.hpp"
#include "radapter/json.hpp"
#include <QApplication>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QMetaObject>
#include <QObject>
#include <cstdlib>
#include <fmt/format.h>
#include <iterator>
#include <unordered_map>

namespace radapter::gui {

namespace {

// engine thread only
std::unordered_map<Instance*, SessionPtr> g_sessions;
std::atomic<uint64_t> g_nextSessionId{1};

// engine thread only: Lua callables QML may invoke, keyed by a globally unique token
struct LuaCallEntry {
    uint64_t sessionId = 0;
    LuaFunction fn;
};
std::unordered_map<uint64_t, LuaCallEntry> g_luaCalls;
std::atomic<uint64_t> g_nextLuaCall{1};

// the application lives on the main thread; g_dispatcher is the object its event
// loop delivers posted tasks to
std::atomic<QApplication*> g_app{nullptr};
std::mutex g_appMx;
QObject* g_dispatcher = nullptr;

// loop thread only: QML calls in flight. The promise belongs to the loop — the Qt side
// only posts an outcome back — so it is settled, and destroyed, where Lua lives.
struct QtCall {
    uint64_t sessionId = 0;
    fut::Promise<Value> prom;
};
std::unordered_map<uint64_t, QtCall> g_qtCalls;
std::atomic<uint64_t> g_nextQtCall{1};

void FailQtCalls(uint64_t sessionId, string const& error)
{
    std::vector<fut::Promise<Value>> doomed;
    for (auto it = g_qtCalls.begin(); it != g_qtCalls.end();) {
        if (it->second.sessionId == sessionId) {
            doomed.push_back(std::move(it->second.prom));
            it = g_qtCalls.erase(it);
        } else {
            ++it;
        }
    }
    auto exc = std::make_exception_ptr(std::runtime_error(error));
    for (auto& prom : doomed) {
        prom(exc);
    }
}

// any thread: hand a QML call's outcome to the loop that waits for it
void PostQtCallResult(SessionPtr const& session, uint64_t callId, string json, string error)
{
    session->Post([session, callId, json = std::move(json),
                   error = std::move(error)]() mutable {
        auto it = g_qtCalls.find(callId);
        if (it == g_qtCalls.end()) {
            return;
        }
        auto prom = std::move(it->second.prom);
        g_qtCalls.erase(it);
        if (error.empty()) {
            try {
                prom(ParseJson(session->Inst()->LuaState(), json));
                return;
            } catch (std::exception& e) {
                error = e.what();
            }
        }
        prom(std::make_exception_ptr(std::runtime_error(error)));
    });
}

}

void Session::Post(fut::MoveFunc<void()> fn) {
    if (!fn) {
        return;
    }
    std::lock_guard lk(_mx);
    if (!_alive || !_loop) {
        return;
    }
    _loop->Post(std::move(fn));
}

void Session::Kill() {
    std::lock_guard lk(_mx);
    _alive = false;
}

bool Session::Alive() const {
    std::lock_guard lk(_mx);
    return _alive;
}

bool PostQt(fut::MoveFunc<void()> fn) {
    if (!fn) {
        return false;
    }
    auto task = std::make_shared<fut::MoveFunc<void()>>(std::move(fn));
    std::lock_guard lk(g_appMx);
    if (!g_dispatcher) {
        return false;
    }
    // an exception must not escape into Qt's event loop: it terminates the process
    QMetaObject::invokeMethod(g_dispatcher, [task]() mutable {
        try {
            (*task)();
        } catch (std::exception const& e) {
            fmt::print(stderr, "# Unhandled error in Qt task: {}\n", e.what());
        } catch (...) {
            fmt::print(stderr, "# Unhandled error in Qt task\n");
        }
    }, Qt::QueuedConnection);
    return true;
}

SessionPtr GetSession(Instance* inst) {
    auto it = g_sessions.find(inst);
    if (it != g_sessions.end()) {
        return it->second;
    }
    auto session = std::make_shared<Session>(inst, inst->GetLoop(),
        g_nextSessionId.fetch_add(1, std::memory_order_relaxed));
    g_sessions.emplace(inst, session);
    inst->sigShutdownRequest.connect([inst]{
        if (auto it = g_sessions.find(inst); it != g_sessions.end()) {
            auto s = it->second;
            PostQt([s]{ SaveRecordingFor(s); });
        }
    });
    inst->sigDestroying.connect([inst]{
        auto it = g_sessions.find(inst);
        if (it == g_sessions.end()) {
            return;
        }
        auto s = it->second;
        g_sessions.erase(it);
        s->Kill();
        // the Lua callables die with the state they belong to, and a call that will
        // never be answered has to fail while Lua is still alive
        for (auto c = g_luaCalls.begin(); c != g_luaCalls.end();) {
            c = c->second.sessionId == s->Id() ? g_luaCalls.erase(c) : std::next(c);
        }
        FailQtCalls(s->Id(), "QML function call aborted: the instance is shutting down");
        PostQt([s]{
            SaveRecordingFor(s);
            DestroyUi(s->Id());
        });
    });
    return session;
}

LuaFnToken RegisterLuaCall(Value const& fn)
{
    auto* inst = Instance::FromLua(fn.Lua());
    if (!inst) {
        Raise("Cannot hand a Lua value to QML: it does not belong to an instance");
    }
    auto session = GetSession(inst);
    auto id = g_nextLuaCall.fetch_add(1, std::memory_order_relaxed);
    g_luaCalls.emplace(id, LuaCallEntry{session->Id(), LuaFunction(fn)});
    return LuaFnToken{id};
}

void ReleaseLuaCall(SessionPtr const& session, uint64_t token)
{
    auto it = g_luaCalls.find(token);
    if (it != g_luaCalls.end() && it->second.sessionId == session->Id()) {
        g_luaCalls.erase(it);
    }
}

void InvokeLuaCall(SessionPtr const& session, uint64_t token, string argsJson,
                   fut::MoveFunc<void(string, string)> done)
{
    auto it = g_luaCalls.find(token);
    if (it == g_luaCalls.end() || it->second.sessionId != session->Id()) {
        done(string{}, "Lua function is gone");
        return;
    }
    auto* inst = session->Inst();
    auto fut = it->second.fn.Call(ParseJson(inst->LuaState(), argsJson).Items());
    auto cb = std::make_shared<fut::MoveFunc<void(string, string)>>(std::move(done));
    fut.AtLast(inst->GetLoop()->Executor(), [cb](fut::Result<Value> res) mutable {
        if (auto exc = res.get_exception()) {
            string err = "Lua error";
            try {
                std::rethrow_exception(exc);
            } catch (std::exception& e) {
                err = e.what();
            }
            (*cb)(string{}, std::move(err));
            return;
        }
        (*cb)(JsonOf(res.get()), string{});
    });
}

namespace {

// The JS function behind a JsFnToken lives in the Qt-side session; the Lua callable
// owns this guard, so the token is released when that callable becomes garbage.
struct JsCallRelease {
    SessionPtr session;
    uint64_t token = 0;

    JsCallRelease(SessionPtr s, uint64_t t) : session(std::move(s)), token(t) {}
    JsCallRelease(JsCallRelease const&) = delete;
    JsCallRelease& operator=(JsCallRelease const&) = delete;

    ~JsCallRelease() {
        auto id = session->Id();
        PostQt([id, token = token]{
            if (auto* ui = FindUi(id)) {
                ui->ReleaseJsCall(token);
            }
        });
    }
};

}

Value MakeQtCallable(lua_State* L, uint64_t token)
{
    auto* inst = Instance::FromLua(L);
    if (!inst) {
        Raise("Cannot resolve a QML function: it does not belong to an instance");
    }
    auto session = GetSession(inst);
    auto release = std::make_shared<JsCallRelease>(session, token);
    PushFunction(L, ExtraFunction([session, token, release](Instance* in, vector<Value> const& args) {
        auto list = Value::List(in->LuaState());
        for (auto const& arg : args) {
            list.Append(arg);
        }
        fut::Promise<Value> prom;
        auto future = prom.GetFuture();
        auto callId = g_nextQtCall.fetch_add(1, std::memory_order_relaxed);
        auto s = session;
        g_qtCalls.emplace(callId, QtCall{s->Id(), std::move(prom)});
        if (!PostQt([s, token, callId, argsJson = JsonOf(list)]() mutable {
                auto* ui = FindOrCreateUi(s);
                if (!ui) {
                    PostQtCallResult(s, callId, string{}, "QML session is gone");
                    return;
                }
                ui->InvokeJsCall(token, QStringFromUtf8(argsJson),
                    [s, callId](string json, string error) {
                        PostQtCallResult(s, callId, std::move(json), std::move(error));
                    });
            })) {
            g_qtCalls.erase(callId);
            Raise("Qt event loop is not running (start radapter with --gui)");
        }
        return MakeLuaPromise(in, future);
    }));
    return Value(L, ConsumeTop);
}

void InitQtApplication(int& argc, char**& argv)
{
    if (g_app.load()) {
        Raise("Qt application is already running");
    }
    auto* app = new QApplication(argc, argv);
    app->setQuitOnLastWindowClosed(false);
    // QtQuick.Dialogs' fallback file dialog persists its state via QSettings, which
    // warns unless the application identity is set
    QCoreApplication::setOrganizationName("radapter");
    QCoreApplication::setOrganizationDomain("radapter.local");
    QCoreApplication::setApplicationName("radapter");
    auto* dispatcher = new QObject;
    {
        std::lock_guard lk(g_appMx);
        g_dispatcher = dispatcher;
    }
    g_app = app;
    // an exit() from anywhere must not leave the application half torn down behind
    // static destruction
    std::atexit([]{ DestroyQtApplication(); });
}

bool HasQtApplication()
{
    return g_app.load() != nullptr;
}

int StartQtLoop()
{
    auto* app = g_app.load();
    if (!app) {
        Raise("Qt application is not running");
    }
    int rc = app->exec();
    // teardown messages posted before the quit task still have to run while the
    // application is alive (destroying windows, flushing deferred deletes)
    for (int i = 0; i < 3; ++i) {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    return rc;
}

void ExitQtLoop(int code)
{
    PostQt([code]{
        QCoreApplication::exit(code);
    });
}

void DestroyQtApplication()
{
    QObject* dispatcher = nullptr;
    {
        std::lock_guard lk(g_appMx);
        dispatcher = std::exchange(g_dispatcher, nullptr);
    }
    if (dispatcher) {
        QCoreApplication::sendPostedEvents(dispatcher);
        delete dispatcher;
    }
    delete g_app.exchange(nullptr);
}

}
