#include "radapter/http_handler.hpp"
#include "radapter/logs.hpp"
#include "radapter/value.hpp"
#include "lua.hpp"

namespace radapter::http {

namespace {
constexpr char HandlerMeta[] = "radapter.http_handler";

struct Box {
    std::shared_ptr<Handler> handler;
};
}

Value LuaHandler(lua_State* L, std::shared_ptr<Handler> handler) {
    LuaUserData ud;
    return ud.Create(L, HandlerMeta, Box{std::move(handler)});
}

std::shared_ptr<Handler> ToLuaHandler(Value const& v) {
    if (!v.IsValid() || v.GetType() != Value::Type::UserData) {
        return {};
    }
    auto* L = v.Lua();
    if (!lua_checkstack(L, 1)) {
        Raise("ToLuaHandler: no Lua stack space");
    }
    v.Push(L);
    auto* box = static_cast<Box*>(luaL_testudata(L, -1, HandlerMeta));
    std::shared_ptr<Handler> res;
    if (box) {
        res = box->handler;
    }
    lua_pop(L, 1);
    return res;
}

}
