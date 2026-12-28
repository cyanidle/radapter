#include "radapter/function.hpp"
#include "radapter/async_helpers.hpp"
#include "builtin.hpp"
#include "instance_impl.hpp"
#include "lua.hpp"

using namespace radapter;

static Value callOn(lua_State* T, LuaFunction const& fn, vector<Value> const& args, bool result, bool entry)
{
    if (!lua_checkstack(T, int(args.size() + 2))) {
        Raise("Could not reserve stack for call");
    }
    auto base = lua_gettop(T);
    lua_pushcfunction(T, builtin::traceback);
    auto msgh = lua_gettop(T);
    lua_rawgeti(T, LUA_REGISTRYINDEX, fn._ref);
    for (auto& a: args) {
        if (a._L) {
            a.Push(T);
        } else {
            lua_pushnil(T);
        }
    }
    auto status = lua_pcall(T, int(args.size()), 1, msgh);
    if (status != LUA_OK) {
        if (builtin::help::isExitMarker(T, -1)) {
            lua_settop(T, base);
            throw ForcedShutdown{};
        }
        auto err = string(builtin::help::toSV(T, -1));
        lua_settop(T, base);
        if (auto f = Fiber::Current(); f && f->Unwinding()) {
            // only the fiber entry consumes the unwind; a nested call must let the
            // "Forced shutdown" error reach the Lua frames above it (pcall/xpcall)
            if (entry) {
                throw ForcedShutdown{};
            }
        }
        Raise("{}", err);
    }
    if (result) {
        auto res = Value(T, ConsumeTop);
        lua_settop(T, base);
        return res;
    } else {
        lua_settop(T, base);
        return {};
    }
}

static bool isCallable(lua_State* L, int idx)
{
    if (lua_isfunction(L, idx)) {
        return true;
    }
    if (!lua_getmetatable(L, idx)) {
        return false;
    }
    lua_getfield(L, -1, "__call");
    auto callable = !lua_isnil(L, -1);
    lua_pop(L, 2);
    return callable;
}

LuaFunction LuaFunction::Global(lua_State* L, char const* name)
{
    lua_getglobal(L, name);
    return {L, ConsumeTop};
}

void LuaFunction::Call(vector<Value> args, fut::MoveFunc<void(std::string_view)> onError) const
{
    if (!(*this)) {
        Raise("Attempt to call invalid lua function");
    }
    auto* inst = Instance::FromLua(_L);
    bool entry = Fiber::Current() == nullptr;
    inst->Fibers()->Run([self = *this, args = std::move(args), onError = std::move(onError), entry](Fiber* f) mutable {
        try {
            callOn(f->LuaState(), self, args, false, entry);
        } catch (ForcedShutdown const&) {
            throw;
        } catch (std::exception& e) {
            if (auto* cur = Fiber::Current(); cur && cur->Unwinding()) {
                throw;
            }
            onError(e.what());
        }
    });
}

fut::Future<Value> LuaFunction::Call(vector<Value> args) const
{
    fut::Promise<Value> promise;
    fut::Future<Value> res = promise.GetFuture();
    if (!(*this)) {
        promise(std::make_exception_ptr(std::runtime_error("Attempt to call invalid lua function")));
        return res;
    }
    auto* inst = Instance::FromLua(_L);
    bool entry = Fiber::Current() == nullptr;
    inst->Fibers()->Run([self = *this, MV(promise), args = std::move(args), entry](Fiber* f) mutable {
        try {
            promise(callOn(f->LuaState(), self, args, true, entry));
        } catch (...) {
            promise(std::current_exception());
        }
    });
    return res;
}

int builtin::api::SpawnNative(lua_State* L)
{
    if (!isCallable(L, 1)) {
        luaL_argerror(L, 1, "function or callable expected");
    }
    auto* inst = Instance::FromLua(L);
    auto args = builtin::help::toArgs(L, 2);
    auto fn = LuaFunction(L, 1);
    fut::Promise<Value> promise;
    auto fut = promise.GetFuture();
    inst->GetLoop()->Post([inst, fn, args = std::move(args), MV(promise)]() mutable {
        if (inst->_GetPrivate()->shutdown)
            return;
        inst->Fibers()->Run([fn, args = std::move(args), MV(promise)](Fiber* f) mutable {
            try {
                promise(callOn(f->LuaState(), fn, args, true, true));
            } catch (...) {
                promise(std::current_exception());
            }
        });
    });
    PushValue(L, MakeLuaPromise(inst, fut));
    return 1;
}

void radapter::RunOnLoop(Instance* inst, fut::MoveFunc<void()> body)
{
    auto* loop = inst->GetLoop();
    if (!Fiber::Current() && loop->IsLoopThread()) {
        body();
        return;
    }
    fut::Promise<void> prom;
    auto fut = prom.GetFuture();
    loop->Post([body = std::move(body), MV(prom)] () mutable {
        try {
            body();
            prom();
        } catch (...) {
            prom(std::current_exception());
        }
    });
    Await(std::move(fut));
}

Value radapter::CallLuaSync(Instance* inst, LuaFunction const& fn, vector<Value> const& args)
{
    Value result;
    bool done = false;
    bool entry = Fiber::Current() == nullptr;
    inst->Fibers()->Run([&](Fiber* fiber) {
        result = callOn(fiber->LuaState(), fn, args, true, entry);
        done = true;
    });
    if (!done) {
        Raise("Lua callable did not complete synchronously");
    }
    return result;
}

Value radapter::detail::NewPromiseTable(lua_State* L, ExtraFunction subscribe)
{
    lua_getfield(L, LUA_REGISTRYINDEX, "radapter_promise_mt");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        Raise("promise metatable is not registered (async.lua missing?)");
    }
    lua_createtable(L, 0, 1);
    PushFunction(L, std::move(subscribe));
    lua_setfield(L, -2, "_subscribe");
    lua_pushvalue(L, -2);
    lua_setmetatable(L, -2);
    lua_remove(L, -2);
    return Value(L, ConsumeTop);
}
