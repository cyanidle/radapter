#pragma once
#include "radapter/radapter.hpp"
#include "json_view/json_view.hpp"
#include "lua.hpp"

static constexpr int intCut(size_t src) {
    return (std::max)(0, int(src));
}

namespace radapter {

inline void Push(lua_State* L, radapter::LuaValue const& val) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, val._ref);
}

}

#ifdef RADAPTER_JIT
#define lua_udata(L, ...) lua_newuserdata(L, (__VA_ARGS__))
#else
#define lua_udata(L, ...) lua_newuserdatauv(L, (__VA_ARGS__), 0)
#endif

namespace radapter::builtin {

namespace plugins {
struct Entry {
    char const* name;
    PluginInit init;
};
extern Entry const* selected;
extern size_t const selectedCount;
}

int traceback(lua_State* L) noexcept;

namespace help {

void PrintStack(lua_State* L, string msg = "");
string_view toSV(lua_State* L, int idx = -1) noexcept;
vector<Value> toArgs(lua_State* L, int from);
/// Lua worker userdata -> its worker, or nullptr for anything else
Worker* ToWorker(Value const& v);
Value FromWorker(lua_State* L, Worker* w);
bool isExitMarker(lua_State* L, int idx);
void pushExitMarker(lua_State* L);
void pushBytes(lua_State* L, Bytes const& bytes);
Bytes* testBytes(lua_State* L, int idx);
/// The `sep` argument of get()/set() (default ':'), validated.
string_view Sep(lua_State* L, int idx, int argNum, const char* fname);
/// One `get()`/`set()` path segment as a Lua key: `[N]` is an integer, anything
/// else a string.
void PushPathPart(lua_State* L, string_view part);
}

// Use this instead of glua::protect for every Lua-facing registration: a ForcedShutdown
// escaping a C function is an exit request, and stringifying it would lose the exit marker.
template<auto f>
int protect(lua_State* L) {
    try {
        return f(L);
    } catch (ForcedShutdown const&) {
        help::pushExitMarker(L);
    } catch (std::exception& e) {
        lua_pushstring(L, e.what());
    }
    lua_error(L);
    std::abort();
}

namespace api {
int Format(lua_State* L);
int Bytes(lua_State* L);
int Get(lua_State* L);
int Set(lua_State* L);
int Each(lua_State* L);
int After(lua_State* L);
int LoadPlugin(lua_State* L);
int FindPlugin(lua_State* L);
int PluginInfo(lua_State* L);
int AwaitNative(lua_State* L);
int SpawnNative(lua_State* L);
int ExitNative(lua_State* L);
int json_decode(lua_State* L);
int json_encode(lua_State* L);
}


namespace workers {

inline int Marker;

void test(Instance* inst);
void modbus(Instance* inst);
void websocket(Instance* inst);
void redis(Instance* inst);
void sql(Instance* inst);
void serial(Instance* inst);
void can(Instance* inst);
void cyphal(Instance* inst);
void process(Instance* inst);
void stdio(Instance* inst);
void local(Instance* inst);
void mqtt(Instance* inst);
void http(Instance* inst);
void httpserver(Instance* inst);
void qmlpage(Instance* inst);
void net(Instance* inst);

using InitSystem = void(*)(Instance*);

extern InitSystem* all;
extern size_t count;

}

}
