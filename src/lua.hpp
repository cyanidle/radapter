#pragma once

// LuaJIT's headers carry no extern "C" guard of their own
extern "C" {
#include <lua.h>
#include <lauxlib.h>
}

namespace radapter::compat {

// the 5.2+ API LuaJIT lacks, plus the raw accessors whose index type differs
int lua_absindex(lua_State* L, int i);
int luaL_getsubtable(lua_State* L, int i, const char* name);
void luaL_requiref(lua_State* L, const char* modname, lua_CFunction openf, int glb);
const char* luaL_tolstring(lua_State* L, int idx, size_t* len);
// luaL_requiref under pcall with a traceback, raising a C++ error on failure
void prequiref(lua_State* L, const char* modname, lua_CFunction openf, int glb);

inline void rawgeti(lua_State* L, int idx, lua_Integer n) {
#ifdef RADAPTER_JIT
    lua_rawgeti(L, idx, static_cast<int>(n));
#else
    lua_rawgeti(L, idx, n);
#endif
}
inline void rawseti(lua_State* L, int idx, lua_Integer n) {
#ifdef RADAPTER_JIT
    lua_rawseti(L, idx, static_cast<int>(n));
#else
    lua_rawseti(L, idx, n);
#endif
}

}
