#pragma once
#include "radapter/radapter.hpp"
#include "radapter/loop.hpp"
#include "radapter/async_helpers.hpp"
#include <QMetaType>
#include <atomic>
#include <memory>
#include <mutex>

namespace radapter::gui {

// One Instance's link to its Qt-side UI state. Owned by the instance side
// (shared between the loop-thread registry and in-flight Qt callbacks): Post is
// thread-safe and stops accepting work once the instance is being destroyed.
class Session {
public:
    Session(Instance* inst, Loop* loop, uint64_t id) :
        _inst(inst), _loop(loop), _id(id)
    {}

    uint64_t Id() const { return _id; }
    // loop thread only
    Instance* Inst() const { return _inst; }
    // loop thread: ids for Qt-side objects owned by this session
    uint64_t NextId() { return _nextId.fetch_add(1, std::memory_order_relaxed); }

    // any thread: run fn on the instance's loop thread (dropped after Kill)
    void Post(fut::MoveFunc<void()> fn);
    // loop thread, before the loop is destroyed
    void Kill();
    bool Alive() const;

private:
    mutable std::mutex _mx;
    Instance* _inst;
    Loop* _loop;
    uint64_t _id;
    bool _alive = true;
    std::atomic<uint64_t> _nextId{1};
};
using SessionPtr = std::shared_ptr<Session>;

// A Lua callable handed to QML: the value itself stays on the instance thread, the
// Qt side only carries this token and resolves it to a JS function per engine
struct LuaFnToken {
    uint64_t id = 0;
};

// A QML/JS callable handed to Lua: symmetrically, the function stays on the Qt thread
// and the instance side carries this token, resolving it to a Lua callable
struct JsFnToken {
    uint64_t id = 0;
};

// loop thread: the Lua callable behind a JsFnToken — calling it runs the JS function
// on the Qt thread and returns a promise settling with its JSON round-trip
Value MakeQtCallable(lua_State* L, uint64_t token);

// loop thread: keep `fn` alive for QML and return its token
LuaFnToken RegisterLuaCall(Value const& fn);

// loop thread: drop the callable behind `token` (its JS function was collected)
void ReleaseLuaCall(SessionPtr const& session, uint64_t token);

// loop thread: call the token's Lua function with the JSON-encoded argument array;
// `done` receives the JSON-encoded result or an error message
void InvokeLuaCall(SessionPtr const& session, uint64_t token, string argsJson,
                   fut::MoveFunc<void(string, string)> done);

// loop thread: the session of this instance, created on first use
SessionPtr GetSession(Instance* inst);

// thread-safe: run fn on the Qt thread; false when the Qt thread is not running
bool PostQt(fut::MoveFunc<void()> fn);

// Call fn on the Qt thread and await the result on the calling thread/fiber.
// The promise is resolved on the Qt thread; an awaiting fiber is resumed on the
// uv loop by Loop's executor, so from Lua the call looks synchronous.
// The value travels in a shared_ptr: fut's fulfilValue brace-initializes the
// result, which turns a QList into a one-element initializer_list copy.
template<typename Fn>
auto CallQtSync(SessionPtr session, Fn&& fn) -> decltype(fn()) {
    using T = decltype(fn());
    auto task = std::make_shared<std::function<T()>>(std::forward<Fn>(fn));
    if constexpr (std::is_void_v<T>) {
        auto prom = std::make_shared<fut::Promise<void>>();
        auto fut = prom->GetFuture();
        if (!PostQt([session, task, prom]() mutable {
                try {
                    (*task)();
                    (*prom)();
                } catch (...) {
                    (*prom)(std::current_exception());
                }
            })) {
            Raise("Qt event loop is not running (start radapter with --gui)");
        }
        Await(std::move(fut));
    } else {
        auto prom = std::make_shared<fut::Promise<std::shared_ptr<T>>>();
        auto fut = prom->GetFuture();
        if (!PostQt([session, task, prom]() mutable {
                try {
                    (*prom)(std::make_shared<T>((*task)()));
                } catch (...) {
                    (*prom)(std::current_exception());
                }
            })) {
            Raise("Qt event loop is not running (start radapter with --gui)");
        }
        auto res = Await(std::move(fut));
        return std::move(*res);
    }
}

// Qt application lifecycle (implemented in bridge.cpp). The application lives on the
// main thread; the instance and its loop live on the engine thread.
void InitQtApplication(int& argc, char**& argv);
bool HasQtApplication();
int StartQtLoop();
void ExitQtLoop(int code);
void DestroyQtApplication();

}

Q_DECLARE_METATYPE(radapter::gui::LuaFnToken)
Q_DECLARE_METATYPE(radapter::gui::JsFnToken)
