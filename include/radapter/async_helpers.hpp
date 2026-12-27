#ifndef RADAPTER_ASYNC_HELPERS_HPP
#define RADAPTER_ASYNC_HELPERS_HPP

#include <future/future.hpp>
#include <future/multi_future.hpp>
#include <optional>

#include "radapter/radapter.hpp"
#include "radapter/worker.hpp"
#include "radapter/function.hpp"

namespace radapter
{

using namespace fut;

namespace detail {

template<typename T>
Value ToLuaValue(lua_State* L, T const& v) {
#ifdef RADAPTER_GUI
    if constexpr (std::is_same_v<std::decay_t<T>, QVariant>) {
        return FromQVariant(L, v);
    } else
#endif
    if constexpr (std::is_same_v<std::decay_t<T>, Value>) {
        return v;
    } else {
        Value out{L};
        Dump(v, out);
        return out;
    }
}

}

template<typename T>
void ResolveLuaCallback(Worker* worker, Future<T>& fut, LuaFunction& func, std::string ctx = {}) {
    // WorkerHandle: the future may resolve as/after the worker is destroyed (e.g.
    // Worker::shutdown resolves on deletion), so never deref a dead worker.
    fut.AtLastSync([worker = WorkerHandle(worker), cb = std::move(func), ctx = std::move(ctx)](Result<T> res) mutable noexcept {
        if (!cb) {
            if (!res && worker) worker->Error("Unhandled error (invalid callback): {}");
            return;
        }
        auto* L = cb._L;
        vector<Value> args;
        try {
            args.push_back(detail::ToLuaValue(L, res.get()));
            args.push_back(Value(L));
        } catch (std::exception& e) {
            args.clear();
            args.push_back(Value(L));
            args.push_back(Value::From(L, string_view(e.what())));
        }
        if (ctx.empty()) {
            auto* w = worker.get();
            ctx = w ? "worker callback: " + w->_Origin : string("worker callback: <dead>");
        }
        auto* inst = Instance::FromLua(L);
        cb.Call(std::move(args), [inst, ctx = std::move(ctx)](std::string_view err) {
            inst->Error(ctx.c_str(), "Uncaught error:\n\t{}", err);
        });
    });
}

namespace detail {

template<typename T>
Value MakeLuaPromiseOn(lua_State* L, WorkerHandle worker, std::string cbCtx, Future<T>& future) {
    MultiFuture<T> multi{std::move(future)};
    lua_getfield(L, LUA_REGISTRYINDEX, "radapter_promise_mt");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        Raise("promise metatable is not registered (async.lua missing?)");
    }
    lua_createtable(L, 0, 1);
    PushFunction(L, ExtraFunction(
        [multi = std::move(multi), worker = std::move(worker), cbCtx = std::move(cbCtx)](
            Instance*, vector<Value> const& args) mutable -> Value {
            if (args.empty() || !args[0].IsFunction()) {
                Raise("promise: expected a callback function");
            }
            auto cb = LuaFunction(args[0]);
            auto fut = multi.GetFuture();
            ResolveLuaCallback(worker.get(), fut, cb, cbCtx);
            return {};
        }));
    lua_setfield(L, -2, "_subscribe");
    lua_pushvalue(L, -2);
    lua_setmetatable(L, -2);
    lua_remove(L, -2);
    return Value(L, ConsumeTop);
}

}

template<typename T>
Value MakeLuaPromise(Worker* worker, Future<T>& future) {
    return detail::MakeLuaPromiseOn(worker->LuaState(), WorkerHandle(worker), {}, future);
}

/// Same as above, for futures that belong to no worker (e.g. spawn).
template<typename T>
Value MakeLuaPromise(Instance* instance, Future<T>& future) {
    return detail::MakeLuaPromiseOn(instance->LuaState(), WorkerHandle{}, "spawn callback", future);
}

void RunOnLoop(Instance* inst, fut::MoveFunc<void()> body);

/// Call `fn` on a fresh fiber and WAIT for it, returning its result. Must run on
/// the instance's loop thread outside a fiber (an HTTP/worker event handler): a
/// handler that awaits never completes here, so the call raises instead.
Value RADAPTER_API CallLuaSync(Instance* inst, LuaFunction const& fn, vector<Value> const& args);

}

#endif //RADAPTER_ASYNC_HELPERS_HPP
