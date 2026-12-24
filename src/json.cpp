#include "radapter/json.hpp"
#include "radapter/logs.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

using namespace radapter;
using namespace jv;

namespace {

void pushJson(lua_State* L, jv::JsonView const& json)
{
    if (!lua_checkstack(L, 4)) {
        Raise("FromJson: out of Lua stack");
    }
    switch (json.GetType()) {
    case t_null:
        lua_pushnil(L);
        break;
    case t_boolean:
        lua_pushboolean(L, json.GetUnsafe().d.boolean);
        break;
    case t_signed:
        lua_pushinteger(L, lua_Integer(json.GetUnsafe().d.integer));
        break;
    case t_unsigned: {
        auto v = json.GetUnsafe().d.uinteger;
        if (v > uint64_t((std::numeric_limits<lua_Integer>::max)())) {
            lua_pushnumber(L, double(v));
        } else {
            lua_pushinteger(L, lua_Integer(v));
        }
        break;
    }
    case t_number:
        lua_pushnumber(L, json.GetUnsafe().d.number);
        break;
    case t_string: {
        auto s = json.GetStringUnsafe();
        lua_pushlstring(L, s.data(), s.size());
        break;
    }
    case t_binary: {
        auto b = json.GetBinaryUnsafe();
        PushBytes(L, Bytes(b.data(), b.size()));
        break;
    }
    case t_array: {
        auto items = json.Array(false);
        lua_createtable(L, int(items.size()), 0);
        int i = 1;
        for (auto const& item: items) {
            pushJson(L, item);
            lua_rawseti(L, -2, i++);
        }
        break;
    }
    case t_object: {
        auto fields = json.Object(false);
        lua_createtable(L, 0, int(fields.size()));
        for (auto const& field: fields) {
            lua_pushlstring(L, field.key.data(), field.key.size());
            pushJson(L, field.value);
            lua_settable(L, -3);
        }
        break;
    }
    default:
        lua_pushnil(L);
        break;
    }
}

class JsonWriter {
public:
    explicit JsonWriter(bool pretty) : pretty(pretty) {}

    string out;

    void write(lua_State* L, int idx) {
        if (!lua_checkstack(L, 4)) {
            Raise("json_encode: out of Lua stack");
        }
        value(L, idx, 0);
    }

private:
    bool pretty;

    void newline(int level) {
        if (pretty) {
            out += '\n';
            out.append(size_t(level) * 4, ' ');
        }
    }

    void number(lua_State* L, int idx) {
#ifdef RADAPTER_JIT
        auto d = lua_tonumber(L, idx);
        if (std::isfinite(d) && std::floor(d) == d
            && d >= -9223372036854775808.0 && d < 9223372036854775808.0) {
            out += fmt::format("{}", int64_t(d));
            return;
        }
        writeDouble(d);
#else
        if (lua_isinteger(L, idx)) {
            out += fmt::format("{}", lua_tointeger(L, idx));
        } else {
            writeDouble(lua_tonumber(L, idx));
        }
#endif
    }

    void writeDouble(double d) {
        if (!std::isfinite(d)) {
            out += "null";
            return;
        }
        out += fmt::format("{}", d);
    }

    void replacement() {
        out += "\xEF\xBF\xBD";
    }

    void str(string_view s) {
        out += '"';
        size_t i = 0;
        while (i < s.size()) {
            auto c = static_cast<unsigned char>(s[i]);
            if (c < 0x80) {
                switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        out += fmt::format("\\u{:04x}", int(c));
                    } else {
                        out += char(c);
                    }
                    break;
                }
                ++i;
                continue;
            }
            int extra = 0;
            unsigned cp = 0;
            if ((c & 0xE0) == 0xC0) { extra = 1; cp = c & 0x1Fu; }
            else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0Fu; }
            else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07u; }
            bool ok = extra > 0 && i + size_t(extra) < s.size();
            for (int k = 1; ok && k <= extra; ++k) {
                auto b = static_cast<unsigned char>(s[i + size_t(k)]);
                if ((b & 0xC0) != 0x80) {
                    ok = false;
                    break;
                }
                cp = (cp << 6) | (b & 0x3Fu);
            }
            if (ok) {
                if (extra == 1 && cp < 0x80) ok = false;
                if (extra == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) ok = false;
                if (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)) ok = false;
            }
            if (!ok) {
                replacement();
                ++i;
                continue;
            }
            out.append(s.data() + i, size_t(extra) + 1);
            i += size_t(extra) + 1;
        }
        out += '"';
    }

    string keyOf(lua_State* L, int idx) {
        string key;
        switch (lua_type(L, idx)) {
        case LUA_TSTRING: {
            size_t len;
            auto s = lua_tolstring(L, idx, &len);
            key.assign(s, len);
            break;
        }
        case LUA_TNUMBER:
#ifdef RADAPTER_JIT
            key = fmt::format("{}", lua_tonumber(L, idx));
#else
            if (lua_isinteger(L, idx)) {
                key = fmt::format("{}", lua_tointeger(L, idx));
            } else {
                key = fmt::format("{}", lua_tonumber(L, idx));
            }
#endif
            break;
        default:
            break;
        }
        return key;
    }

    void table(lua_State* L, int idx, int depth) {
        if (depth > 1000) {
            Raise("json_encode: table nesting is too deep");
        }
        idx = lua_absindex(L, idx);
        lua_rawgeti(L, idx, 1);
        auto isList = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (isList) {
            out += '[';
            bool first = true;
            for (lua_Integer i = 1;; ++i) {
                lua_rawgeti(L, idx, i);
                if (lua_isnil(L, -1)) {
                    lua_pop(L, 1);
                    break;
                }
                if (!first) out += ',';
                newline(depth + 1);
                first = false;
                value(L, lua_gettop(L), depth + 1);
                lua_pop(L, 1);
            }
            newline(depth);
            out += ']';
            return;
        }
        std::map<string, Value> entries;
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            auto ktype = lua_type(L, -2);
            if (ktype == LUA_TSTRING || ktype == LUA_TNUMBER) {
                auto key = keyOf(L, -2);
                entries.insert_or_assign(std::move(key), Value(L, -2));
            }
            lua_pop(L, 1);
        }
        out += '{';
        bool first = true;
        for (auto const& [key, stored]: entries) {
            if (!first) out += ',';
            newline(depth + 1);
            first = false;
            str(key);
            out += pretty ? ": " : ":";
            stored.Push(L);
            lua_rawget(L, idx);
            value(L, lua_gettop(L), depth + 1);
            lua_pop(L, 1);
        }
        newline(depth);
        out += '}';
    }

    void value(lua_State* L, int idx, int depth) {
        if (!lua_checkstack(L, 8)) {
            Raise("json_encode: out of Lua stack");
        }
        switch (lua_type(L, idx)) {
        case LUA_TBOOLEAN:
            out += lua_toboolean(L, idx) ? "true" : "false";
            break;
        case LUA_TNUMBER:
            number(L, idx);
            break;
        case LUA_TSTRING: {
            size_t len;
            auto s = lua_tolstring(L, idx, &len);
            str(string_view(s, len));
            break;
        }
        case LUA_TUSERDATA:
            if (auto* b = TestBytes(L, idx)) {
                str(string_view(reinterpret_cast<char const*>(b->data()), b->size()));
            } else {
                out += "null";
            }
            break;
        case LUA_TTABLE:
            table(L, idx, depth);
            break;
        default:
            out += "null";
            break;
        }
    }
};

}

jv::JsonView radapter::ToJson(Value const& v, jv::Arena& alloc)
{
    using jv::JsonView;
    switch (v.GetType()) {
    case Value::Type::Bool:
        return JsonView(v.get<bool>());
    case Value::Type::Number: {
        auto i = int64_t(0);
        auto d = v.get<double>();
        if (std::isfinite(d) && std::floor(d) == d
            && d >= -9223372036854775808.0 && d < 9223372036854775808.0) {
            i = int64_t(d);
            return JsonView(i);
        }
        return JsonView(d);
    }
    case Value::Type::String: {
        auto s = v.get<string_view>();
        return JsonView(CopyString(s, alloc));
    }
    case Value::Type::Bytes: {
        return JsonView::Binary(CopyString(detail::GetBytes(v), alloc));
    }
    case Value::Type::Table: {
        if (v.IsMap()) {
            auto fields = v.Fields();
            auto res = MakeObjectOf(unsigned(fields.size()), alloc);
            unsigned i = 0;
            for (auto const& [key, val]: fields) {
                res[i].key = CopyString(key, alloc);
                res[i].value = ToJson(val, alloc);
                ++i;
            }
            return JsonView(res, unsigned(fields.size()));
        } else {
            auto items = v.Items();
            auto res = MakeArrayOf(unsigned(items.size()), alloc);
            for (unsigned i = 0; i < items.size(); ++i) {
                res[i] = ToJson(items[i], alloc);
            }
            return JsonView(res, unsigned(items.size()));
        }
    }
    default:
        return JsonView();
    }
}

Value radapter::FromJson(lua_State* L, jv::JsonView const& json)
{
    if (!lua_checkstack(L, 3)) {
        Raise("FromJson: out of Lua stack");
    }
    pushJson(L, json);
    return Value(L, ConsumeTop);
}

Value radapter::ParseJson(lua_State* L, string_view text)
{
    jv::DefaultArena alloc;
    string copy(text);
    jv::JsonView json;
    try {
        jv::ParseSettings settings;
        settings.maxDepth = 1000;
        json = jv::ParseJsonInPlace(copy.data(), copy.size(), alloc, settings);
    } catch (std::exception& e) {
        Raise("Error parsing json: {}", e.what());
    }
    return FromJson(L, json);
}

string radapter::JsonOf(Value const& v, bool pretty)
{
    JsonWriter w(pretty);
    if (!v.IsValid() || v.IsNil()) {
        w.out = "null";
        return std::move(w.out);
    }
    auto* L = v._L;
    if (!lua_checkstack(L, 4)) {
        Raise("json_encode: out of Lua stack");
    }
    v.Push(L);
    w.write(L, lua_gettop(L));
    lua_pop(L, 1);
    return std::move(w.out);
}
