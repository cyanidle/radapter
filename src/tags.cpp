#include "radapter/tags.hpp"
#include "glua/glua.hpp"
#include "instance_impl.hpp"
#include <chrono>

namespace radapter {

static int changed_get_listeners(lua_State* L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    return 1;
}

static int changed_index(lua_State* L);

// build a pipable { get_listeners = () -> listeners } on top of the stack
static void pushPipable(lua_State* L, LuaValue& listeners) {
    lua_newtable(L);
    listeners.Push(L);
    lua_pushcclosure(L, changed_get_listeners, 1);
    lua_setfield(L, -2, "get_listeners");
}

static void callListeners(Instance* inst, LuaValue& listeners, Value const& ev) {
    if (!listeners) return;
    LuaFunction::Global(inst->LuaState(), "call_all")
        .Call({listeners, ev, Value{}}, [inst](std::string_view err) {
            inst->Error("tags", "call_all error: {}", err);
        });
}

static bool startsWith(string const& s, string_view prefix) {
    return s.compare(0, prefix.size(), prefix.data(), prefix.size()) == 0;
}

TagRegistry::TagRegistry(Instance* inst) : _inst(inst) {
    auto* L = inst->LuaState();

    lua_newtable(L);
    changedListeners = LuaValue(L, ConsumeTop);

    pushPipable(L, changedListeners);
    changedObj = LuaValue(L, ConsumeTop);

    // metatable so `tags.changed["tag-name"]` yields a per-tag pipe target
    changedObj.Push(L);
    lua_newtable(L);
    lua_pushlightuserdata(L, this);
    lua_pushcclosure(L, builtin::protect<changed_index>, 1);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    lua_pop(L, 1);

    _workerCreatedConn = inst->sigWorkerCreated.connect([this](Worker* w){
        onWorkerCreated(w);
    });
}

void TagRegistry::onWorkerCreated(Worker* w) {
    auto wname = w->Name();
    auto prefix = wname + ":";
    for (auto& [tagName, tag] : _tags) {
        if (!startsWith(tagName, prefix)) continue;
        if (!tag.source) {
            tag.source = w;
            tag.field = tagName.substr(prefix.size());
        }
    }
}

void TagRegistry::Advertise(Worker* w, vector<string> const& fields) {
    auto wname = w->Name();
    for (auto const& field : fields) {
        auto tagName = wname + ":" + field;
        auto& tag = _tags[tagName];
        tag.source = w;
        tag.field = field;
        tag.quality = Quality::CommFail;
    }
}

void TagRegistry::Subscribe(string const& tagName, LuaFunction fn) {
    _tags[tagName].subscribers.push_back(std::move(fn));
}

TagRegistry::Tag const* TagRegistry::GetTag(string const& tagName) const {
    auto it = _tags.find(tagName);
    return it != _tags.end() ? &it->second : nullptr;
}

vector<string> TagRegistry::TagNames() const {
    vector<string> res;
    for (auto const& [name, tag] : _tags) {
        res.push_back(name);
    }
    return res;
}

static void flattenMsg(Value const& input, string& path, vector<std::pair<string, Value>>& out) {
    if (input.IsMap()) {
        for (auto const& [key, val] : input.Fields()) {
            auto was = path.size();
            path += key;
            path += ':';
            flattenMsg(val, path, out);
            path.resize(was);
        }
    } else if (input.IsList()) {
        auto items = input.Items();
        for (size_t i = 0; i < items.size(); ++i) {
            auto was = path.size();
            path += fmt::format("[{}]:", i);
            flattenMsg(items[i], path, out);
            path.resize(was);
        }
    } else {
        if (!path.empty() && path.back() == ':') {
            path.pop_back();
        }
        if (!input.IsNil()) {
            out.emplace_back(path, input);
        }
    }
}

void TagRegistry::onWorkerMsg(Worker* w, Value const& msg) {
    vector<std::pair<string, Value>> flat;
    string path;
    flattenMsg(msg, path, flat);
    auto wname = w->Name();
    for (auto& [k, v] : flat) {
        updateTag(wname + ":" + k, v, w);
    }
}

void TagRegistry::onWorkerEvent(Worker* w, Value const& msg) {
    if (!msg.IsMap()) return;

    bool disconnected = false;
    bool connected = false;

    if (auto state = msg.Get("state"); !state.IsNil()) {
        auto s = state.IsString() ? state.get<string>() : string{};
        disconnected = (s == "UnconnectedState" || s == "disconnected");
        connected = (s == "ConnectedState" || s == "connected");
    }
    if (msg.Has("disconnected")) disconnected = true;
    if (msg.Has("connected")) connected = true;

    if (disconnected) setWorkerQuality(w, Quality::CommFail);
    else if (connected) setWorkerQuality(w, Quality::Good);
}

void TagRegistry::setWorkerQuality(Worker* w, Quality q) {
    auto wname = w->Name();
    auto prefix = wname + ":";
    for (auto& [tagName, tag] : _tags) {
        if (!startsWith(tagName, prefix)) continue;
        if (tag.quality == q) continue;
        tag.quality = q;
        notifyTag(tagName, tag);
    }
}

void TagRegistry::updateTag(string const& tagName, Value const& value, Worker* source) {
    auto& tag = _tags[tagName];
    if (!tag.source) {
        tag.source = source;
        auto prefix = source->Name() + ":";
        tag.field = startsWith(tagName, prefix) ? tagName.substr(prefix.size()) : tagName;
    }
    tag.value = value;
    tag.ts = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    tag.quality = Quality::Good;
    notifyTag(tagName, tag);
}

void TagRegistry::notifyTag(string const& tagName, Tag const& tag) {
    auto* L = _inst->LuaState();
    auto ev = Value::Map(L);
    ev.Set("name", Value::From(L, string_view(tagName)));
    ev.Set("value", tag.value);
    ev.Set("quality", Value::From(L, string_view(qualityStr(tag.quality))));
    ev.Set("ts", Value::From(L, tag.ts));

    for (auto& fn : tag.subscribers) {
        fn.Call({ev}, [inst = _inst](std::string_view err) {
            inst->Error("tags", "Uncaught error:\n\t{}", err);
        });
    }

    callListeners(_inst, changedListeners, ev);       // tags.changed
    if (auto it = _perTag.find(tagName); it != _perTag.end()) {
        callListeners(_inst, it->second, ev);         // tags.changed["name"]
    }

    tagChanged(tagName, tag.value, string(qualityStr(tag.quality)));
}

LuaValue& TagRegistry::PerTagListeners(string const& tagName) {
    auto it = _perTag.find(tagName);
    if (it != _perTag.end()) return it->second;
    auto* L = _inst->LuaState();
    lua_newtable(L);
    return _perTag.emplace(tagName, LuaValue(L, ConsumeTop)).first->second;
}

// Lua API functions – each captures a TagRegistry* upvalue

static TagRegistry* getRegistry(lua_State* L) {
    return static_cast<TagRegistry*>(lua_touserdata(L, lua_upvalueindex(1)));
}

static string checkTagName(lua_State* L) {
    auto* s = luaL_checkstring(L, 2);
    return string(s);
}

// tags.changed[tagName] -> a pipe target scoped to that single tag
static int changed_index(lua_State* L) {
    auto* reg = getRegistry(L);
    pushPipable(L, reg->PerTagListeners(checkTagName(L)));
    return 1;
}

static int tags_subscribe(lua_State* L) {
    auto* reg = getRegistry(L);
    // args: [1]=self (ignored), [2]=name, [3]=fn
    auto name = checkTagName(L);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    reg->Subscribe(name, LuaFunction{L, 3});
    return 0;
}

static int tags_get(lua_State* L) {
    auto* reg = getRegistry(L);
    auto name = checkTagName(L);
    auto const* tag = reg->GetTag(name);
    if (!tag || !tag->value.IsValid() || tag->value.IsNil()) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 3);
    PushValue(L, tag->value);
    lua_setfield(L, -2, "value");
    lua_pushstring(L, TagRegistry::qualityStr(tag->quality));
    lua_setfield(L, -2, "quality");
    lua_pushinteger(L, tag->ts);
    lua_setfield(L, -2, "ts");
    return 1;
}

#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
static int tags_source(lua_State* L) {
    auto* reg = getRegistry(L);
    auto name = checkTagName(L);
    auto const* tag = reg->GetTag(name);
    if (!tag || !tag->source) {
        lua_pushnil(L);
        return 1;
    }
    auto* w = tag->source.get();
    auto ref = w ? w->_luaSelfRef : LUA_NOREF;
    if (ref == LUA_NOREF) {
        lua_pushnil(L);
        return 1;
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    return 1;
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

TagRegistry* Instance::Tags() const {
    return d->tagRegistry.get();
}

void Instance::EnableTags() {
    if (d->tagRegistry) return;
    d->tagRegistry = std::make_unique<TagRegistry>(this);
    auto* reg = d->tagRegistry.get();
    auto* L = _L;

    lua_newtable(L); // the `tags` global

    lua_pushlightuserdata(L, reg);
    lua_pushcclosure(L, builtin::protect<tags_subscribe>, 1);
    lua_setfield(L, -2, "subscribe");

    lua_pushlightuserdata(L, reg);
    lua_pushcclosure(L, builtin::protect<tags_get>, 1);
    lua_setfield(L, -2, "get");

    lua_pushlightuserdata(L, reg);
    lua_pushcclosure(L, builtin::protect<tags_source>, 1);
    lua_setfield(L, -2, "source");

    reg->changedObj.Push(L);
    lua_setfield(L, -2, "changed");

    lua_setglobal(L, "tags");
}

} // namespace radapter
