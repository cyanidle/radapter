#include "radapter/value.hpp"
#include "radapter/radapter.hpp"
#include "radapter/logs.hpp"
#include "builtin.hpp"
#include "lua.hpp"
#include <fmt/format.h>
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace radapter;

static lua_State* mainState(lua_State* L) {
    if (auto* inst = Instance::FromLua(L)) {
        return inst->LuaState();
    }
    return L;
}

static size_t rawLen(lua_State* L, int idx) {
#if LUA_VERSION_NUM >= 502
    return lua_rawlen(L, idx);
#else
    return lua_objlen(L, idx);
#endif
}

Value::Value() noexcept : _L(nullptr), _ref(LUA_NOREF)
{

}

Value::Value(const radapter::Value& o) : _L(o._L), _ref(LUA_NOREF)
{
    if (o) {
        lua_checkstack(_L, 1);
        lua_rawgeti(_L, LUA_REGISTRYINDEX, o._ref);
        _ref = luaL_ref(_L, LUA_REGISTRYINDEX);
    }
}

Value &Value::operator=(const Value &o)
{
    if (this != &o) {
        this->~Value();
        _L = nullptr;
        _ref = LUA_NOREF;
        if (o) {
            _L = o._L;
            lua_checkstack(_L, 1);
            lua_rawgeti(_L, LUA_REGISTRYINDEX, o._ref);
            _ref = luaL_ref(_L, LUA_REGISTRYINDEX);
        }
    }
    return *this;
}

Value::Value(lua_State* L)
{
    this->_L = mainState(L);
    if (!lua_checkstack(L, 1)) {
        Raise("Could not reserve stack space");
    }
    lua_pushnil(L);
    _ref = luaL_ref(L, LUA_REGISTRYINDEX);
}

Value::Value(lua_State *L, int idx)
{
    this->_L = mainState(L);
    if (!lua_checkstack(L, 1)) {
        Raise("Could not reserve stack space");
    }
    lua_pushvalue(L, idx);
    _ref = luaL_ref(L, LUA_REGISTRYINDEX);
}

Value::Value(lua_State *L, ConsumeTopTag)
{
    this->_L = mainState(L);
    _ref = luaL_ref(L, LUA_REGISTRYINDEX);
}

Value::Value(lua_State* L, RegistryRefTag, int ref)
{
    this->_L = mainState(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    _ref = luaL_ref(L, LUA_REGISTRYINDEX);
}

Value::operator bool() const noexcept
{
    return _L && _ref != LUA_NOREF;
}

bool Value::operator==(const Value &o) const noexcept
{
    if (!_L || !o._L) {
        return _L == o._L;
    }
    if (_L != o._L || !lua_checkstack(_L, 2)) {
        return false;
    }
    lua_rawgeti(_L, LUA_REGISTRYINDEX, _ref);
    lua_rawgeti(_L, LUA_REGISTRYINDEX, o._ref);
    auto eq = lua_rawequal(_L, -1, -2);
    lua_pop(_L, 2);
    return eq != 0;
}

void Value::Push(lua_State* L) const {
    lua_rawgeti(L, LUA_REGISTRYINDEX, _ref);
}

Value Value::Map(lua_State* L)
{
    if (!lua_checkstack(L, 1)) {
        Raise("Value::Map: no Lua stack space");
    }
    lua_createtable(L, 0, 0);
    return Value(L, ConsumeTop);
}

Value Value::List(lua_State* L)
{
    return Map(L);
}

Value::~Value()
{
    if (_L) {
        luaL_unref(_L, LUA_REGISTRYINDEX, _ref);
    }
    _L = nullptr;
    _ref = LUA_NOREF;
}

static void pushOrNil(lua_State* L, Value const& v) {
    if (v._L) {
        v.Push(L);
    } else {
        lua_pushnil(L);
    }
}

static int pushValue(lua_State* L, Value const& v) {
    if (!L || !v._L) {
        Raise("Value: nil value has no Lua state");
    }
    if (!lua_checkstack(L, 4)) {
        Raise("Value: could not reserve Lua stack space");
    }
    v.Push(L);
    return lua_gettop(L);
}

Value::Type Value::GetType() const
{
    if (!_L) {
        return Type::Nil;
    }
    auto top = pushValue(_L, *this);
    int t = lua_type(_L, top);
    Type res = Type::Other;
    switch (t) {
    case LUA_TNIL: res = Type::Nil; break;
    case LUA_TBOOLEAN: res = Type::Bool; break;
    case LUA_TNUMBER: res = Type::Number; break;
    case LUA_TSTRING: res = Type::String; break;
    case LUA_TTABLE: res = Type::Table; break;
    case LUA_TFUNCTION: res = Type::Function; break;
    case LUA_TUSERDATA: res = TestBytes(_L, top) ? Type::Bytes : Type::UserData; break;
    default: break;
    }
    lua_pop(_L, 1);
    return res;
}

const char* Value::TypeName() const
{
    switch (GetType()) {
    case Type::Nil: return "nil";
    case Type::Bool: return "bool";
    case Type::Number: return "number";
    case Type::String: return "string";
    case Type::Bytes: return "bytes";
    case Type::Table: return "table";
    case Type::Function: return "function";
    case Type::UserData: return "userdata";
    case Type::Other: return "other";
    }
    return "other";
}

bool Value::IsNil() const { return GetType() == Type::Nil; }
bool Value::IsBool() const { return GetType() == Type::Bool; }
bool Value::IsNumber() const { return GetType() == Type::Number; }

bool Value::IsInteger() const
{
    if (!_L || !lua_checkstack(_L, 2)) {
        return false;
    }
    auto top = pushValue(_L, *this);
    bool res = false;
    if (lua_type(_L, top) == LUA_TNUMBER) {
#ifdef RADAPTER_JIT
        auto d = lua_tonumber(_L, top);
        res = std::isfinite(d) && std::floor(d) == d
            && d >= -9223372036854775808.0 && d < 9223372036854775808.0;
#else
        res = lua_isinteger(_L, top) != 0;
#endif
    }
    lua_settop(_L, top - 1);
    return res;
}
bool Value::IsString() const { return GetType() == Type::String; }
bool Value::IsBytes() const { return GetType() == Type::Bytes; }
bool Value::IsTable() const { return GetType() == Type::Table; }
bool Value::IsFunction() const { return GetType() == Type::Function; }

bool Value::IsList() const
{
    if (!_L || !lua_checkstack(_L, 3)) {
        return false;
    }
    auto top = pushValue(_L, *this);
    auto res = lua_istable(_L, top);
    if (res) {
        lua_rawgeti(_L, top, 1);
        res = !lua_isnil(_L, -1);
    }
    lua_settop(_L, top - 1);
    return res;
}

bool Value::IsMap() const
{
    return IsTable() && !IsList();
}

bool Value::IsEmptyTable() const
{
    if (!_L || !lua_checkstack(_L, 3)) {
        return false;
    }
    auto top = pushValue(_L, *this);
    auto res = lua_istable(_L, top);
    if (res) {
        lua_pushnil(_L);
        res = !lua_next(_L, top);
    }
    lua_settop(_L, top - 1);
    return res;
}

Value Value::Get(string_view key) const
{
    auto top = pushValue(_L, *this);
    if (!lua_istable(_L, top)) {
        lua_pop(_L, 1);
        Raise("Value::Get({}): not a table, but a {}", key, TypeName());
    }
    lua_pushlstring(_L, key.data(), key.size());
    lua_gettable(_L, top);
    Value res(_L, ConsumeTop);
    lua_pop(_L, 1);
    return res;
}

bool Value::Has(string_view key) const
{
    return !Get(key).IsNil();
}

Value Value::At(int64_t i) const
{
    auto top = pushValue(_L, *this);
    if (!lua_istable(_L, top)) {
        lua_pop(_L, 1);
        Raise("Value::At({}): not a table, but a {}", i, TypeName());
    }
    compat::rawgeti(_L, top, lua_Integer(i));
    Value res(_L, ConsumeTop);
    lua_pop(_L, 1);
    return res;
}

size_t Value::Size() const
{
    auto top = pushValue(_L, *this);
    if (!lua_istable(_L, top)) {
        lua_pop(_L, 1);
        Raise("Value::Size(): not a table, but a {}", TypeName());
    }
    auto n = rawLen(_L, top);
    lua_pop(_L, 1);
    return n;
}

vector<Value> Value::Items() const
{
    auto top = pushValue(_L, *this);
    if (!lua_istable(_L, top)) {
        lua_pop(_L, 1);
        Raise("Value::Items(): not a table, but a {}", TypeName());
    }
    vector<Value> res;
    auto n = rawLen(_L, top);
    res.reserve(n);
    for (size_t i = 1; i <= n; ++i) {
        compat::rawgeti(_L, top, lua_Integer(i));
        res.emplace_back(_L, ConsumeTop);
    }
    lua_pop(_L, 1);
    return res;
}

vector<std::pair<string, Value>> Value::Fields() const
{
    auto top = pushValue(_L, *this);
    if (!lua_istable(_L, top)) {
        lua_pop(_L, 1);
        Raise("Value::Fields(): not a table, but a {}", TypeName());
    }
    vector<std::pair<string, Value>> res;
    lua_pushnil(_L);
    while (lua_next(_L, top)) {
        string key;
        switch (lua_type(_L, -2)) {
        case LUA_TSTRING: {
            size_t len;
            auto s = lua_tolstring(_L, -2, &len);
            key.assign(s, len);
            break;
        }
        case LUA_TNUMBER:
#ifdef RADAPTER_JIT
            key = fmt::format("{}", lua_tonumber(_L, -2));
#else
            if (lua_isinteger(_L, -2)) {
                key = fmt::format("{}", lua_tointeger(_L, -2));
            } else {
                key = fmt::format("{}", lua_tonumber(_L, -2));
            }
#endif
            break;
        default: {
            auto bad = lua_typename(_L, lua_type(_L, -2));
            lua_settop(_L, top - 1);
            Raise("Value::Fields(): a table key must be a string or a number, but it is a {}",
                  bad);
        }
        }
        res.emplace_back(std::move(key), Value(_L, -1));
        lua_pop(_L, 1);
    }
    lua_pop(_L, 1);
    std::sort(res.begin(), res.end(), [](auto const& a, auto const& b){ return a.first < b.first; });
    return res;
}

void Value::Set(string_view key, Value const& v) const
{
    if (v._L && v._L != _L) {
        Raise("Value::Set({}): the value belongs to another Lua state", key);
    }
    auto top = pushValue(_L, *this);
    if (!lua_istable(_L, top)) {
        lua_pop(_L, 1);
        Raise("Value::Set({}): not a table, but a {}", key, TypeName());
    }
    lua_pushlstring(_L, key.data(), key.size());
    pushOrNil(_L, v);
    lua_settable(_L, top);
    lua_pop(_L, 1);
}

void Value::Append(Value const& v) const
{
    if (v._L && v._L != _L) {
        Raise("Value::Append(): the value belongs to another Lua state");
    }
    auto top = pushValue(_L, *this);
    if (!lua_istable(_L, top)) {
        lua_pop(_L, 1);
        Raise("Value::Append(): not a table, but a {}", TypeName());
    }
    auto n = rawLen(_L, top);
    pushOrNil(_L, v);
    compat::rawseti(_L, top, lua_Integer(n + 1));
    lua_pop(_L, 1);
}

namespace radapter::detail {

bool GetBool(Value const& v)
{
    auto top = pushValue(v._L, v);
    if (!lua_isboolean(v._L, top)) {
        auto tn = v.TypeName();
        lua_pop(v._L, 1);
        Raise("expected bool, got a {}", tn);
    }
    auto res = lua_toboolean(v._L, top) != 0;
    lua_pop(v._L, 1);
    return res;
}

double GetDouble(Value const& v)
{
    auto top = pushValue(v._L, v);
    if (lua_type(v._L, top) != LUA_TNUMBER) {
        auto tn = v.TypeName();
        lua_pop(v._L, 1);
        Raise("expected a number, got a {}", tn);
    }
    auto res = lua_tonumber(v._L, top);
    lua_pop(v._L, 1);
    return res;
}

int64_t GetInt(Value const& v)
{
    auto top = pushValue(v._L, v);
    if (lua_type(v._L, top) != LUA_TNUMBER) {
        auto tn = v.TypeName();
        lua_pop(v._L, 1);
        Raise("expected an integer, got a {}", tn);
    }
#ifdef RADAPTER_JIT
    auto n = lua_tonumber(v._L, top);
    constexpr auto limit = 9223372036854775808.0; // 2^63, a double; the max int64 rounds up to it
    if (!std::isfinite(n) || std::floor(n) != n || n < -limit || n >= limit) {
        lua_pop(v._L, 1);
        Raise("expected an integer, got a non-integral or out-of-range number {}", n);
    }
    auto i = lua_Integer(n);
#else
    if (!lua_isinteger(v._L, top)) {
        auto n = lua_tonumber(v._L, top);
        lua_pop(v._L, 1);
        Raise("expected an integer, got a non-integral number {}", n);
    }
    auto i = lua_tointeger(v._L, top);
#endif
    lua_pop(v._L, 1);
    return int64_t(i);
}

string_view GetString(Value const& v)
{
    auto top = pushValue(v._L, v);
    if (lua_type(v._L, top) != LUA_TSTRING) {
        auto tn = v.TypeName();
        lua_pop(v._L, 1);
        Raise("expected a string, got a {}", tn);
    }
    size_t len;
    auto s = lua_tolstring(v._L, top, &len);
    lua_pop(v._L, 1);
    return {s, len};
}

string_view GetBytes(Value const& v)
{
    auto top = pushValue(v._L, v);
    auto* b = TestBytes(v._L, top);
    if (!b) {
        auto tn = v.TypeName();
        lua_pop(v._L, 1);
        Raise("expected bytes, got a {}", tn);
    }
    string_view res(reinterpret_cast<char const*>(b->data()), b->size());
    lua_pop(v._L, 1);
    return res;
}

void RequireList(Value const& v)
{
    if (!v.IsList() && !v.IsEmptyTable()) {
        Raise("expected a list, got a {}", v.TypeName());
    }
}

void RequireMap(Value const& v)
{
    if (!v.IsMap() && !v.IsEmptyTable()) {
        Raise("expected a map, got a {}", v.TypeName());
    }
}

void RaiseRange(int64_t v, int bits, bool isSigned)
{
    Raise("integer {} does not fit into a {}-bit {} integer", v, bits, isSigned ? "signed" : "unsigned");
}

void PushValueChecked(lua_State* L, Value const& v)
{
    if (!v._L) {
        lua_pushnil(L);
        return;
    }
    if (mainState(L) != v._L) {
        Raise("Value belongs to another Lua state");
    }
    v.Push(L);
}

void PushNil(lua_State* L)
{
    lua_pushnil(L);
}

void PushBool(lua_State* L, bool v)
{
    lua_pushboolean(L, v);
}

void PushInteger(lua_State* L, int64_t v)
{
    lua_pushinteger(L, lua_Integer(v));
}

void PushNumber(lua_State* L, double v)
{
    lua_pushnumber(L, lua_Number(v));
}

void PushString(lua_State* L, string_view v)
{
    lua_pushlstring(L, v.data(), v.size());
}

void CreateTable(lua_State* L, int items, int fields)
{
    lua_createtable(L, items, fields);
}

void RawSetI(lua_State* L, int idx, int64_t n)
{
    compat::rawseti(L, idx, lua_Integer(n));
}

void SetTable(lua_State* L, int idx)
{
    lua_settable(L, idx);
}

}

void *LuaUserData::Data(const char *tname)
{
    if (!(*this)) {
        Raise("Attempt to get data of invalid UserData");
    }
    if (!lua_checkstack(_L, 1)) {
        Raise("Could not reserve stack for call");
    }
    lua_rawgeti(_L, LUA_REGISTRYINDEX, _ref);
    auto* d = luaL_testudata(_L, -1, tname);
    lua_pop(_L, 1);
    return d;
}

void *LuaUserData::UnsafeData()
{
    if (!lua_checkstack(_L, 1)) {
        Raise("Could not reserve stack for call");
    }
    lua_rawgeti(_L, LUA_REGISTRYINDEX, _ref);
    void* res = lua_touserdata(_L, -1);;
    lua_pop(_L, 1);
    return res;
}

void* LuaUserData::init(lua_State *L, size_t sz)
{
    return lua_udata(L, sz);
}

static int wrapDtor(lua_State* L) noexcept {
    auto* dtor = reinterpret_cast<LuaUserData::Dtor>(lua_touserdata(L, lua_upvalueindex(1)));
    dtor(lua_touserdata(L, 1));
    return 0;
}

LuaUserData LuaUserData::initDone(lua_State* L, const char *tname, Dtor dtor)
{
    if (luaL_newmetatable(L, tname)) {
        lua_pushlightuserdata(L, reinterpret_cast<void*>(dtor));
        lua_pushcclosure(L, wrapDtor, 1);
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    auto res = LuaUserData{L, -1};
    lua_pop(L, 1);
    return res;
}

/// The `bytes` userdata: an immutable Bytes payload with a small method set.

static const char BytesMeta[] = "radapter.bytes";

Bytes* radapter::TestBytes(lua_State* L, int idx)
{
    return static_cast<Bytes*>(luaL_testudata(L, idx, BytesMeta));
}

static Bytes& checkBytes(lua_State* L, int idx)
{
    if (auto b = TestBytes(L, idx)) {
        return *b;
    }
    Raise("arg #{} is not bytes, but a {}", idx, luaL_typename(L, idx));
}

string radapter::BytesRepr(char const* data, size_t size)
{
    constexpr size_t cut = 32;
    auto res = fmt::format("bytes[{}]", size);
    if (!size) {
        return res;
    }
    res += ':';
    auto shown = (std::min)(size, cut);
    for (size_t i = 0; i < shown; ++i) {
        res += fmt::format(" {:02x}", uint8_t(data[i]));
    }
    if (size > cut) {
        res += " ..";
    }
    return res;
}

string radapter::BytesRepr(Bytes const& b)
{
    return BytesRepr(reinterpret_cast<char const*>(b.data()), b.size());
}

static int bytesToString(lua_State* L)
{
    auto repr = BytesRepr(checkBytes(L, 1));
    lua_pushlstring(L, repr.data(), repr.size());
    return 1;
}

static int bytesStr(lua_State* L)
{
    auto& b = checkBytes(L, 1);
    lua_pushlstring(L, reinterpret_cast<char const*>(b.data()), b.size());
    return 1;
}

static int bytesHex(lua_State* L)
{
    auto& b = checkBytes(L, 1);
    static const char hex[] = "0123456789abcdef";
    string res;
    res.resize(b.size() * 2);
    for (size_t i = 0; i < b.size(); ++i) {
        res[2 * i] = hex[b[i] >> 4];
        res[2 * i + 1] = hex[b[i] & 0xf];
    }
    lua_pushlstring(L, res.data(), res.size());
    return 1;
}

static int bytesSize(lua_State* L)
{
    lua_pushinteger(L, lua_Integer(checkBytes(L, 1).size()));
    return 1;
}

static ptrdiff_t bytesPos(lua_Integer i, size_t size)
{
    return i < 0 ? ptrdiff_t(size) + ptrdiff_t(i) : ptrdiff_t(i) - 1;
}

static int bytesByteAt(lua_State* L)
{
    auto& b = checkBytes(L, 1);
    auto pos = bytesPos(luaL_optinteger(L, 2, 1), b.size());
    if (pos < 0 || ptrdiff_t(b.size()) <= pos) {
        return 0;
    }
    lua_pushinteger(L, b[size_t(pos)]);
    return 1;
}

static int bytesSub(lua_State* L)
{
    auto& b = checkBytes(L, 1);
    auto i = (std::max)(bytesPos(luaL_optinteger(L, 2, 1), b.size()), ptrdiff_t(0));
    auto j = (std::min)(bytesPos(luaL_optinteger(L, 3, -1), b.size()), ptrdiff_t(b.size()) - 1);
    if (i > j) {
        PushBytes(L, Bytes{});
        return 1;
    }
    PushBytes(L, Bytes(b.data() + i, size_t(j - i + 1)));
    return 1;
}

static int bytesEq(lua_State* L)
{
    auto a = TestBytes(L, 1);
    auto b = TestBytes(L, 2);
    lua_pushboolean(L, a && b && *a == *b);
    return 1;
}

static Bytes concatOperand(lua_State* L, int idx)
{
    if (auto b = TestBytes(L, idx)) {
        return *b;
    }
    if (lua_type(L, idx) == LUA_TSTRING) {
        size_t len;
        auto s = lua_tolstring(L, idx, &len);
        return Bytes(s, len);
    }
    Raise("cannot concatenate bytes with a {}", luaL_typename(L, idx));
}

static int bytesConcat(lua_State* L)
{
    auto a = concatOperand(L, 1);
    auto b = concatOperand(L, 2);
    a.bytes.insert(a.bytes.end(), b.bytes.begin(), b.bytes.end());
    PushBytes(L, std::move(a));
    return 1;
}

static int bytesNewIndex(lua_State* L)
{
    return luaL_error(L, "bytes are immutable");
}

static int bytesIndex(lua_State* L)
{
    if (lua_type(L, 2) == LUA_TNUMBER) {
        return bytesByteAt(L);
    }
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    return 1;
}

void radapter::PushBytes(lua_State* L, Bytes const& bytes)
{
    PushBytes(L, Bytes(bytes));
}

void radapter::PushBytes(lua_State* L, Bytes&& bytes)
{
    if (!lua_checkstack(L, 4)) {
        Raise("PushBytes(): out of stack space");
    }
    auto* ud = lua_udata(L, sizeof(Bytes));
    new (ud) Bytes(std::move(bytes));
    if (luaL_newmetatable(L, BytesMeta)) {
        luaL_Reg methods[] = {
            {"str", builtin::protect<bytesStr>},
            {"hex", builtin::protect<bytesHex>},
            {"size", builtin::protect<bytesSize>},
            {"byte", builtin::protect<bytesByteAt>},
            {"sub", builtin::protect<bytesSub>},
            {nullptr, nullptr},
        };
        lua_createtable(L, 0, 5);
        luaL_setfuncs(L, methods, 0);
        luaL_Reg meta[] = {
            {"__gc", [](lua_State* L){ static_cast<Bytes*>(lua_touserdata(L, 1))->~Bytes(); return 0; }},
            {"__tostring", builtin::protect<bytesToString>},
            {"__len", builtin::protect<bytesSize>},
            {"__eq", bytesEq},
            {"__concat", builtin::protect<bytesConcat>},
            {"__newindex", bytesNewIndex},
            {"__index", builtin::protect<bytesIndex>},
            {nullptr, nullptr},
        };
        luaL_setfuncs(L, meta, 1);
    }
    lua_setmetatable(L, -2);
}

string radapter::FormatNumber(Value const& v)
{
    if (v.GetType() != Value::Type::Number) {
        Raise("FormatNumber: not a number, but a {}", v.TypeName());
    }
    if (v.IsInteger()) {
        return fmt::format("{}", v.get<int64_t>());
    }
    return fmt::format("{}", v.get<double>());
}
