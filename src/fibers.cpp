#include "radapter/fibers.hpp"

#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-conversion"
#endif
#include <boost/context/protected_fixedsize_stack.hpp>
#include <boost/coroutine2/coroutine.hpp>
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <cassert>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "future/multi_future.hpp"
#include "glua/glua.hpp"
#include "instance_impl.hpp"

using namespace radapter;

using push_type = boost::coroutines2::coroutine<void>::push_type;
using pull_type = boost::coroutines2::coroutine<void>::pull_type;

thread_local Fiber* t_current = nullptr;

struct Fiber::Impl
{
    Fiber* self;
    FiberPool* pool;

    std::optional<pull_type> step;
    push_type* yield = nullptr;

    bool busy = true;

    std::exception_ptr unwind = nullptr;
    std::exception_ptr exc = nullptr;
    fut::MoveFunc<void(Fiber*)> closure;

    LuaValue thread;

    void afterStep(bool resumed);
    void operator()(push_type& yield);
    void await(fut::Future<void>& sig);
    void resume(std::exception_ptr exc);
};

struct FiberPool::Impl
{
    FiberPool* self;
    Instance* inst;
    size_t pooledFibers;
    size_t stackSize;

    std::vector<rc::Strong<Fiber>> parked;
    std::set<Fiber*> flying;
    std::mutex stopMutex;

    bool waitingForIdle = false;

    void returnFiber(Fiber* fib) {
        if (parked.size() < pooledFibers)
            parked.push_back(fib);
        flying.erase(fib);
        if (flying.empty() && waitingForIdle)
            inst->GetLoop()->Stop();
    }
};

struct FiberPool::StepGuard
{
    Fiber* was;

    explicit StepGuard(Fiber* f) {
        was = std::exchange(t_current, f);
    }

    ~StepGuard() {
        t_current = was;
    }
};

Fiber::Fiber(FiberPool* pool) : d(new Impl)
{
    d->pool = pool;
    d->self = this;
    d->step.emplace(boost::context::protected_fixedsize_stack{pool->d->stackSize}, std::ref(*d));
}

void Fiber::Impl::operator()(push_type& yield)
{
    this->yield = &yield;
    while (yield) {
        yield();
        busy = true;
        assert(exc == nullptr);
        try {
            auto entry = std::move(closure);
            entry(self);
        } catch (ForcedShutdown const&) {
            // pass
        } catch (...) {
            exc = std::current_exception();
        }
        busy = false;
        if (unwind)
            std::rethrow_exception(unwind);
    }
}

FiberPool::FiberPool(Instance* inst, size_t pooledFibers, size_t stackSize)
    : d(new Impl)
{
    d->self = this;
    d->inst = inst;
    d->pooledFibers = pooledFibers;
    d->stackSize = stackSize;
}

FiberPool::~FiberPool()
{
    Stop(1);
}

void Fiber::Impl::afterStep(bool resumed) {
    if (!busy)
        pool->d->returnFiber(self);
    if (unwind)
        throw ForcedShutdown{};
    if (auto pending = std::exchange(exc, nullptr)) {
        try {
            std::rethrow_exception(pending);
        } catch (std::exception& e) {
            if (!resumed)
                throw;
            pool->d->inst->Error("fibers", "Unhandled error in fiber: {}", e.what());
        } catch (...) {
            if (!resumed)
                throw;
            pool->d->inst->Error("fibers", "Unhandled non-standard exception in fiber");
        }
    }
}

void FiberPool::Run(fut::MoveFunc<void(Fiber*)> closure)
{
    if (auto* current = t_current) {
        if (current->Unwinding())
            return;
        closure(current);
        return;
    }
    rc::Strong<Fiber> fiber;
    if (d->parked.empty()) {
        fiber = new Fiber(this);
    } else {
        fiber = std::move(d->parked.back());
        d->parked.pop_back();
    }
    d->flying.insert(fiber.get());
    fiber->d->closure = std::move(closure);
    {
        StepGuard guard_(fiber.get());
        fiber->d->step.value()();
    }
    fiber->d->afterStep(false);
}

void FiberPool::ForEachThread(fut::MoveFunc<void(lua_State*)> fn)
{
    auto* L = d->inst->LuaState();
    auto visit = [&](Fiber* f) {
        if (!f->d->thread) {
            return;
        }
        f->d->thread.Push(L);
        auto* T = lua_tothread(L, -1);
        lua_pop(L, 1);
        fn(T);
    };
    for (auto& f: d->parked) {
        visit(f.get());
    }
    for (auto* f: d->flying) {
        visit(f);
    }
}

void FiberPool::Stop(unsigned timeout)
{
    assert(Fiber::Current() == nullptr);
    auto* loop = d->inst->GetLoop();
    if (d->waitingForIdle) {
        Raise("FiberPool::Stop is not reentrant");
    }
    d->waitingForIdle = true;
    defer reset([this]{ d->waitingForIdle = false; });
    auto deadline = Loop::NowMs() + timeout;
    while (!d->flying.empty()) {
        auto now = Loop::NowMs();
        if (now >= deadline) {
            break;
        }
        auto wait = deadline - now;
        auto timer = loop->StartTimer(wait, [loop]{ loop->Stop(); });
        loop->Run();
        loop->StopTimer(timer);
    }
    auto stragglers = std::move(d->flying);
    d->flying.clear();
    for (auto* f: stragglers) {
        f->d->pool = nullptr;
        StepGuard guard_(f);
        f->d->step.reset();
        f->d->thread = {};
    }
}

void Fiber::Impl::await(fut::Future<void>& sig)
{
    if (unwind) {
        throw ForcedShutdown{};
    }
    Instance* inst = pool->d->inst;
    // the promise may be resolved on another thread, so resume through the loop's
    // executor: the continuation (and the fiber) always runs on the loop thread
    sig.AtLast(inst->GetLoop()->Executor(), [f = rc::Strong<Fiber>(self), inst](fut::Result<void> res) mutable {
        // Instance teardown destroys the loop before lua_close; a promise rejected
        // by Lua GC at that point must not touch the fiber, and the fiber goes with it
        if (!inst->GetLoop() || !f->d->pool)
            return;
        f->d->resume(res.get_exception());
    });
    try {
        (*yield)();
    } catch (boost::context::detail::forced_unwind&) {
        unwind = std::current_exception();
        throw ForcedShutdown{};
    }
    if (exc) {
        std::rethrow_exception(std::exchange(exc, nullptr));
    }
}

void Fiber::Impl::resume(std::exception_ptr exc)
{
    this->exc = std::move(exc);
    {
        FiberPool::StepGuard guard(self);
        step.value()();
    }
    afterStep(true);
}

Fiber::~Fiber()
{
}

lua_State* Fiber::LuaState()
{
    Instance* inst = d->pool->d->inst;
    auto* L = inst->LuaState();
    lua_State* T;
    if (d->thread) {
        d->thread.Push(L);
        T = lua_tothread(L, -1);
        lua_pop(L, 1);
    } else {
        T = lua_newthread(L);
        d->thread = {L, ConsumeTop};
        inst->_GetPrivate()->newThreadCreated(T);
    }
    return T;
}

bool Fiber::Unwinding() const
{
    return bool(d->unwind);
}

Fiber* Fiber::Current()
{
    return t_current;
}

static void awaitBlocking(fut::Future<void>& signal)
{
    if (Loop::OnLoopThread()) {
        Raise("await() without a fiber on the event loop thread would deadlock");
    }
    std::mutex mx;
    std::condition_variable cv;
    bool settled = false;
    std::exception_ptr exc = nullptr;
    signal.AtLastSync([&](fut::Result<void> res) {
        if (!res) {
            exc = std::move(res).get_exception();
        }
        std::lock_guard lk(mx);
        settled = true;
        cv.notify_all();
    });
    std::unique_lock lk(mx);
    cv.wait(lk, [&] { return settled; });
    if (exc) {
        std::rethrow_exception(exc);
    }
}

void radapter::Await(fut::Future<void> signal)
{
    if (Fiber* fiber = t_current) {
        fiber->d->await(signal);
    } else {
        awaitBlocking(signal);
    }
}

const char AwaitBoxMt[] = "radapter.awaitbox";

struct AwaitRes
{
    Value res, err;
};

struct AwaitBox
{
    fut::SharedPromise<AwaitRes> prom;
};

static int awaitSettleTrampoline(lua_State* L)
{
    auto& prom = static_cast<AwaitBox*>(lua_touserdata(L, lua_upvalueindex(1)))->prom;
    prom(AwaitRes{Value(L, 1), Value(L, 2)});
    return 0;
}

int builtin::api::AwaitNative(lua_State* L)
{
    if (!lua_isfunction(L, 1)) {
        if (luaL_getmetafield(L, 1, "__call") == LUA_TNIL) {
            Raise("await(): _subscribe must be callable");
        }
        lua_pop(L, 1);
    }
    auto* box = static_cast<AwaitBox*>(lua_newuserdata(L, sizeof(AwaitBox)));
    new (box) AwaitBox{};
    auto fut = box->prom.GetFuture();
    if (luaL_newmetatable(L, AwaitBoxMt)) {
        lua_pushcfunction(L, glua::dtor_for<AwaitBox>);
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    lua_pushcclosure(L, builtin::protect<awaitSettleTrampoline>, 1);
    lua_pushvalue(L, 1);
    lua_insert(L, -2);
    lua_pcall(L, 1, 0, 0);
    AwaitRes out;
    bool shutdown = false;
    try {
        out = Await(std::move(fut));
    } catch (ForcedShutdown const&) {
        shutdown = true;
    }
    if (shutdown)
        return luaL_error(L, "Forced shutdown");
    PushValue(L, out.res);
    PushValue(L, out.err);
    return 2;
}

char const *radapter::ForcedShutdown::what() const noexcept {
    return "Forced shutdown";
}

radapter::ForcedShutdown::ForcedShutdown()
{

}
