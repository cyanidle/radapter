#include "bridge.hpp"
#include "gui_state.hpp"
#include "qt_bridge.hpp"
#include "radapter/json.hpp"
#include <QApplication>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QMetaObject>
#include <QObject>
#include <condition_variable>
#include <cstdlib>
#include <fmt/format.h>
#include <iterator>
#include <thread>
#include <unordered_map>

namespace radapter::gui {

namespace {

// instance thread only
std::unordered_map<Instance*, SessionPtr> g_sessions;
std::atomic<uint64_t> g_nextSessionId{1};

// instance thread only: Lua callables QML may invoke, keyed by a globally unique token
struct LuaCallEntry {
    uint64_t sessionId = 0;
    LuaFunction fn;
};
std::unordered_map<uint64_t, LuaCallEntry> g_luaCalls;
std::atomic<uint64_t> g_nextLuaCall{1};

std::mutex g_qtMx;
std::condition_variable g_qtCv;
std::thread g_qtThread;
QApplication* g_app = nullptr;
QObject* g_dispatcher = nullptr;
std::thread::id g_qtThreadId;
vector<string> g_arguments;
bool g_appReady = false;
bool g_startRequested = false;
bool g_stopRequested = false;
bool g_loopDone = false;
int g_loopExitCode = 0;

void qtThreadMain(int& argc, char**& argv) {
    auto* app = new QApplication(argc, argv);
    app->setQuitOnLastWindowClosed(false);
    // QtQuick.Dialogs' fallback file dialog persists its state via QSettings, which
    // warns unless the application identity is set
    QCoreApplication::setOrganizationName("radapter");
    QCoreApplication::setOrganizationDomain("radapter.local");
    QCoreApplication::setApplicationName("radapter");
    auto* dispatcher = new QObject;
    vector<string> args;
    for (auto const& a : app->arguments()) {
        args.push_back(QStringToStd(a));
    }
    {
        std::lock_guard lk(g_qtMx);
        g_app = app;
        g_dispatcher = dispatcher;
        g_qtThreadId = std::this_thread::get_id();
        g_arguments = std::move(args);
        g_appReady = true;
    }
    g_qtCv.notify_all();
    bool start = false;
    {
        std::unique_lock lk(g_qtMx);
        g_qtCv.wait(lk, []{ return g_startRequested || g_stopRequested; });
        start = g_startRequested;
    }
    int rc = 0;
    if (start) {
        rc = app->exec();
        // teardown messages posted before the quit task still have to run while
        // the application is alive (destroying windows, flushing deferred deletes)
        for (int i = 0; i < 3; ++i) {
            QCoreApplication::sendPostedEvents();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
    }
    {
        std::lock_guard lk(g_qtMx);
        g_loopExitCode = rc;
        g_loopDone = true;
    }
    g_qtCv.notify_all();
    {
        std::lock_guard lk(g_qtMx);
        g_dispatcher = nullptr;
        g_app = nullptr;
    }
    delete dispatcher;
    delete app;
    std::lock_guard lk(g_qtMx);
    g_qtThreadId = {};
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
    std::lock_guard lk(g_qtMx);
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
        // the Lua functions die with the state they belong to
        for (auto c = g_luaCalls.begin(); c != g_luaCalls.end();) {
            c = c->second.sessionId == s->Id() ? g_luaCalls.erase(c) : std::next(c);
        }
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

void InitQtApplication(int& argc, char**& argv)
{
    {
        std::lock_guard lk(g_qtMx);
        if (g_qtThread.joinable()) {
            Raise("Qt application is already running");
        }
    }
    g_qtThread = std::thread([&argc, &argv]{ qtThreadMain(argc, argv); });
    {
        std::unique_lock lk(g_qtMx);
        g_qtCv.wait(lk, []{ return g_appReady; });
    }
    // exit() from anywhere (argparse exits on a bad option) must still stop the Qt
    // thread before static destruction: a joinable std::thread terminates the process
    std::atexit([]{ DestroyQtApplication(); });
}

vector<string> QtArguments() {
    std::lock_guard lk(g_qtMx);
    return g_arguments;
}

bool HasQtApplication() {
    std::lock_guard lk(g_qtMx);
    return g_app != nullptr;
}

void StartQtLoop() {
    {
        std::lock_guard lk(g_qtMx);
        g_startRequested = true;
    }
    g_qtCv.notify_all();
}

int WaitQtLoop() {
    std::unique_lock lk(g_qtMx);
    g_qtCv.wait(lk, []{ return g_loopDone; });
    return g_loopExitCode;
}

void ExitQtLoop(int code) {
    PostQt([code]{
        QCoreApplication::exit(code);
    });
}

void DestroyQtApplication() {
    bool needWait = false;
    {
        std::lock_guard lk(g_qtMx);
        needWait = g_app && g_startRequested && !g_loopDone;
    }
    if (needWait) {
        ExitQtLoop(0);
        std::unique_lock lk(g_qtMx);
        g_qtCv.wait(lk, []{ return g_loopDone; });
    }
    {
        std::lock_guard lk(g_qtMx);
        g_stopRequested = true;
    }
    g_qtCv.notify_all();
    if (g_qtThread.joinable()) {
        g_qtThread.join();
    }
    std::lock_guard lk(g_qtMx);
    g_appReady = false;
    g_startRequested = false;
    g_stopRequested = false;
    g_loopDone = false;
    g_loopExitCode = 0;
    g_arguments.clear();
    g_app = nullptr;
    g_dispatcher = nullptr;
    g_qtThreadId = {};
}

bool OnQtThread() {
    std::lock_guard lk(g_qtMx);
    return g_qtThreadId == std::this_thread::get_id();
}

}
