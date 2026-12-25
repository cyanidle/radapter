#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "radapter/json.hpp"
#include "worker_impl.hpp"
#include "instance_impl.hpp"
#include "utils.hpp"
#include <fmt/args.h>
#include <QTemporaryFile>
#include "QPointer"
#include "builtin.hpp"
#include "glua/glua.hpp"
#include <QMetaObject>
#include <QPluginLoader>
#include <QCoreApplication>
#include <QDir>
#include <QStringDecoder>
#include <exception>

using namespace radapter;
using namespace glua;


#ifdef RADAPTER_JIT

static bool is_int(lua_State* L, int idx, lua_Integer& i, lua_Number& n) {
    n = lua_tonumber(L, idx);
    i = lua_tointeger(L, idx);
    if (n == lua_Number(i)) {
        return true;
    } else {
        return false;
    }
}

#endif

void builtin::help::PrintStack(lua_State* L, string msg) {
    auto top = lua_gettop(L);
    for (auto i = 1; i <= top; ++i) {
        lua_pushcfunction(L, protect<api::Format>);
        lua_pushvalue(L, i);
        lua_pcall(L, 1, 1, 0);
        msg += fmt::format("\n{}: {}", i, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    Instance::FromLua(L)->Debug("radapter", "Printing Stack: {}", msg);
}

#ifdef RADAPTER_JIT
#define luaL_tolstring radapter::compat::luaL_tolstring
#endif

Bytes* builtin::help::testBytes(lua_State* L, int idx) {
    return TestBytes(L, idx);
}

static Bytes const& checkBytes(lua_State* L, int idx) {
    if (auto b = builtin::help::testBytes(L, idx)) {
        return *b;
    }
    Raise("arg #{} is not bytes, but a {}", idx, luaL_typename(L, idx));
}

void builtin::help::pushBytes(lua_State* L, Bytes const& bytes) {
    PushBytes(L, bytes);
}

int builtin::api::Bytes(lua_State* L) {
    switch (lua_type(L, 1)) {
    case LUA_TNONE:
    case LUA_TNIL: {
        help::pushBytes(L, radapter::Bytes{});
        break;
    }
    case LUA_TSTRING: {
        size_t len;
        auto s = lua_tolstring(L, 1, &len);
        help::pushBytes(L, radapter::Bytes(s, len));
        break;
    }
    case LUA_TTABLE: {
        vector<uint8_t> b;
        for (int i = 1; ; ++i) {
            lua_rawgeti(L, 1, i);
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                break;
            }
            auto n = lua_tonumber(L, -1);
            auto v = lua_Integer(n);
            if (!lua_isnumber(L, -1) || lua_Number(v) != n || v < 0 || 255 < v) {
                Raise("bytes(): item #{} is not a byte (integer 0-255)", i);
            }
            b.push_back(uint8_t(v));
            lua_pop(L, 1);
        }
        help::pushBytes(L, radapter::Bytes(std::move(b)));
        break;
    }
    case LUA_TUSERDATA: {
        help::pushBytes(L, checkBytes(L, 1));
        break;
    }
    default:
        Raise("bytes(): cannot convert a {}", luaL_typename(L, 1));
    }
    return 1;
}


int builtin::api::Format(lua_State* L) {
    int idx = 2;
    auto top = lua_gettop(L);
    string_view fmt;
    if (top == 1) {
        fmt = "{}";
        idx--;
    } else {
        size_t len;
        auto s = luaL_tolstring(L, 1, &len);
        fmt = {s, len};
        lua_pop(L, 1);
    }
    /// Collect the arguments. `numbers_as_double` forces the float reading of a
    /// number: a LuaJIT number is a double, so an integral value (0.0 from a
    /// telemetry field, say) must still take a float spec like {:.3f}.
    auto collect = [&](bool numbers_as_double) {
        fmt::dynamic_format_arg_store<fmt::format_context> args;
        args.reserve(size_t(top - idx + 1), 0);
        for (int i = idx; i <= top; ++i) {
            switch (lua_type(L, i)) {
            case LUA_TBOOLEAN: {
                args.push_back(lua_toboolean(L, i));
                break;
            }
            case LUA_TNUMBER: {
                if (numbers_as_double) {
                    args.push_back(lua_tonumber(L, i));
                    break;
                }
#ifdef RADAPTER_JIT
                lua_Integer i2;
                lua_Number n2;
                if (is_int(L, i, i2, n2)) {
                    args.push_back(i2);
                } else {
                    args.push_back(n2);
                }
#else
                if (lua_isinteger(L, i)) {
                    args.push_back(lua_tointeger(L, i));
                } else {
                    args.push_back(lua_tonumber(L, i));
                }
#endif
                break;
            }
            case LUA_TSTRING: {
                size_t len;
                auto s = lua_tolstring(L, i, &len);
                args.push_back(string_view{s, len});
                break;
            }
            case LUA_TTABLE: {
                args.push_back(JsonOf(Value(L, i)));
                break;
            }
            case LUA_TFUNCTION: {
                args.push_back("<func>");
                break;
            }
            case LUA_TTHREAD: {
                args.push_back("<thread>");
                break;
            }
            case LUA_TUSERDATA:
            case LUA_TLIGHTUSERDATA: {
                size_t len;
                auto s = luaL_tolstring(L, i, &len);
                args.push_back(string{s, len});
                lua_pop(L, 1);
                break;
            }
            default:
                args.push_back("<nil>");
            }
        }
        return args;
    };

    std::string str;
    try {
        auto args = collect(false);
        str = fmt::vformat(fmt, args);
    } catch (fmt::format_error&) {
        // the integer reading was rejected by the spec — read the numbers as the
        // doubles they are in Lua and let a genuinely bad spec raise
        auto args = collect(true);
        str = fmt::vformat(fmt, args);
    }
    lua_pushlstring(L, str.data(), str.size());
    return 1;
}

void builtin::help::PushPathPart(lua_State* L, string_view part) {
    auto n = tryInt(part);
    if (n < 0) {
        lua_pushlstring(L, part.data(), part.size());
    } else {
        lua_pushinteger(L, n);
    }
}

// get(table, "deep:nested:key", sep = ':') -> nil/value
int builtin::api::Get(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TSTRING);
    auto sep = builtin::help::Sep(L, 3, 3, "get");

    lua_pushvalue(L, 1);
    auto k = builtin::help::toSV(L, 2);
    if (k.empty() || k == sep) {
        lua_pushvalue(L, 1);
        return 1;
    }
    size_t pos = 0;
    while(true) {
        auto ptr = k.find(sep, pos);
        if (ptr) {
            string_view part = k.substr(pos, ptr - pos);
            builtin::help::PushPathPart(L, part);
            lua_rawget(L, -2);
            if (lua_isnil(L, -1)) {
                return 1;
            }
            lua_remove(L, -2);
            if (ptr == string_view::npos) {
                return 1;
            }
        }
        pos = ptr + sep.size();
    }
}

// get(table, "deep:nested:key", val, sep = ':') -> table
int builtin::api::Set(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TSTRING);
    luaL_checkany(L, 3);
    auto sep = help::Sep(L, 4, 4, "set");

    lua_pushvalue(L, 1);
    auto k = help::toSV(L, 2);
    if (k.empty() || k == sep) {
        lua_pushvalue(L, 1);
        return 1;
    }
    size_t pos = 0;
    while(true) {
        auto ptr = k.find(sep, pos);
        if (ptr) {
            string_view part = k.substr(pos, ptr - pos);
            builtin::help::PushPathPart(L, part);
            if (ptr == string_view::npos) {
                lua_pushvalue(L, 3);
                lua_rawset(L, -3);
                lua_pushvalue(L, 1);
                return 1;
            } else {
                lua_rawget(L, -2);
                auto t = lua_type(L, -1);
                if (t != LUA_TTABLE) {
                    lua_pop(L, 1);
                    lua_newtable(L);
                    builtin::help::PushPathPart(L, part);
                    lua_pushvalue(L, -2);
                    lua_rawset(L, -4);
                }
                lua_remove(L, -2);
            }
        }
        pos = ptr + sep.size();
    }
}

struct LuaTimer {
    Instance* inst = nullptr;
    Loop::Id id = 0;
    int ref = LUA_NOREF;
    bool single = false;
};

static void stopLuaTimer(lua_State* L, LuaTimer* t) {
    if (t->id) {
        // GC during lua_close runs after the loop is gone; its timers died with it
        if (auto* loop = t->inst->GetLoop()) {
            loop->StopTimer(t->id);
            t->inst->_GetPrivate()->luaTimers.erase(t->id);
        }
        t->id = 0;
    }
    if (t->ref != LUA_NOREF) {
        luaL_unref(L, LUA_REGISTRYINDEX, t->ref);
        t->ref = LUA_NOREF;
    }
}

static int stopTimer(lua_State* L) {
    auto* t = static_cast<LuaTimer*>(luaL_checkudata(L, 1, "_each_timer"));
    stopLuaTimer(L, t);
    return 0;
}

static int gcTimer(lua_State* L) {
    auto* t = static_cast<LuaTimer*>(luaL_checkudata(L, 1, "_each_timer"));
    stopLuaTimer(L, t);
    t->~LuaTimer();
    return 0;
}

[[maybe_unused]]
static int timer(lua_State* L, bool oneshot) {
    luaL_checktype(L, 1, LUA_TNUMBER);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    auto period = lua_tointeger(L, 1);
    if (period < 0) {
        luaL_error(L, "each(): Negative period passed: %I", period);
    }
    auto* inst = Instance::FromLua(L);
    auto* ud = lua_udata(L, sizeof(LuaTimer));
    auto* t = new (ud) LuaTimer;
    t->inst = inst;
    t->single = oneshot;
    if (luaL_newmetatable(L, "_each_timer")) {
        luaL_Reg funcs[] = {
            {"Stop", stopTimer},
            {"__gc", gcTimer},
            {nullptr, nullptr},
        };
        lua_pushvalue(L, -1);
        lua_setfield(L, -2, "__index");
        luaL_setfuncs(L, funcs, 0);
    }
    lua_setmetatable(L, -2);
    lua_pushvalue(L, -1);
    t->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    if (inst->_GetPrivate()->shutdown) {
        return 1;
    }
    auto func = LuaFunction(L, 2);
    auto* loop = inst->GetLoop();
    auto id = loop->StartTimer(uint64_t(period), [inst, t, f = std::move(func)]() mutable {
        f.CallNoWait({}, "timers");
        if (t->single && t->id) {
            inst->_GetPrivate()->luaTimers.erase(t->id);
            if (t->ref != LUA_NOREF) {
                luaL_unref(f._L, LUA_REGISTRYINDEX, t->ref);
                t->ref = LUA_NOREF;
            }
            t->id = 0;
        }
    }, !oneshot);
    t->id = id;
    inst->_GetPrivate()->luaTimers.insert(id);
    return 1;
}

int builtin::api::Each(lua_State* L) {
    return timer(L, false);
}

int builtin::api::After(lua_State* L) {
    return timer(L, true);
}

string_view builtin::help::toSV(lua_State* L, int idx) noexcept {
    size_t len;
    auto s = luaL_tolstring(L, idx, &len);
    lua_pop(L, 1);
    return {s, len};
}

int builtin::api::json_decode(lua_State* L) {
    size_t len;
    auto* str = luaL_checklstring(L, 1, &len);
    PushValue(L, ParseJson(L, string_view(str, len)));
    return 1;
}

int builtin::api::json_encode(lua_State* L) {
    bool pretty = false;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "pretty");
        pretty = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    } else if (!lua_isnoneornil(L, 2)) {
        Raise("json_encode: opts (arg #2) must be a table");
    }
    auto enc = JsonOf(Value(L, 1), pretty);
    lua_pushlstring(L, enc.data(), enc.size());
    return 1;
}

static char exitMarker;

bool builtin::help::isExitMarker(lua_State* L, int idx)
{
    return lua_type(L, idx) == LUA_TLIGHTUSERDATA && lua_touserdata(L, idx) == &exitMarker;
}

void builtin::help::pushExitMarker(lua_State* L)
{
    lua_pushlightuserdata(L, &exitMarker);
}

int builtin::traceback(lua_State* L) noexcept {
    if (help::isExitMarker(L, 1)) {
        lua_pushvalue(L, 1);
        return 1;
    }
    auto msg = std::string(help::toSV(L, 1));
    luaL_traceback(L, L, msg.c_str(), 1);
    return 1;
}

int builtin::api::ExitNative(lua_State* L) {
    auto* inst = Instance::FromLua(L);
    inst->SetExitCode(int(luaL_checkinteger(L, 1)));
    QMetaObject::invokeMethod(inst, [inst]{
        inst->Shutdown();
    }, Qt::QueuedConnection);
    help::pushExitMarker(L);
    return lua_error(L);
}

template<typename Fn>
inline void iterateTable(lua_State* L, Fn&& f) {
    assert(lua_type(L, -1) == LUA_TTABLE);
    lua_pushnil(L);
    while(lua_next(L, -2)) {
        auto was = lua_gettop(L);
        bool contin = true;
        if constexpr (std::is_invocable_r_v<void, Fn>) {
            f();
        } else {
            contin = f();
        }
        auto now = lua_gettop(L);
        if (was != now) {
            Raise("After calling an iterator function =>"
                      " stack is not of the same size (was: {} != now: {})",
                      was, now);
        }
        if (!contin) {
            lua_pop(L, 2);
            return;
        }
        lua_pop(L, 1);
    }
}

vector<Value> builtin::help::toArgs(lua_State* L, int start = 1) {
    vector<Value> args;
    auto top = lua_gettop(L);
    args.reserve(size_t(std::max(0, top - start + 1)));
    for (auto i = start; i <= top; ++i) {
        args.emplace_back(L, i);
    }
    return args;
}

QVariant radapter::ToQVariant(Value const& v) {
    if (!v.IsValid()) {
        return {};
    }
    auto* L = v.Lua();
    if (!lua_checkstack(L, 1)) {
        Raise("ToQVariant: no Lua stack space");
    }
    v.Push(L);
    auto res = builtin::help::toQVar(L, -1);
    lua_pop(L, 1);
    return res;
}

Value radapter::FromQVariant(lua_State* L, QVariant const& v) {
    if (!lua_checkstack(L, 2)) {
        Raise("FromQVariant: no Lua stack space");
    }
    glua::Push(L, v);
    return Value(L, ConsumeTop);
}

static void pushQStr(lua_State* L, QString const& str) {
    auto std = str.toStdString();
    lua_pushlstring(L, std.data(), std.size());
}

using QObjPtr = QPointer<QObject>;
DESCRIBE("_radapter::QObjPtr", QObjPtr, void) {}

static int qobjToString(lua_State* L) {
    auto& ptr = glua::CheckUData<QObjPtr>(L, 1);
    auto* o = ptr.data();
    if (!o) {
        lua_pushliteral(L, "QObject(destroyed)");
    } else if (auto name = o->objectName(); !name.isEmpty()) {
        lua_pushfstring(L, "%s(%p, \"%s\")", o->metaObject()->className(), (void*)o, name.toUtf8().constData());
    } else {
        lua_pushfstring(L, "%s(%p)", o->metaObject()->className(), (void*)o);
    }
    return 1;
}

static void pushQObj(lua_State* L, QObject* q) {
    glua::Push(L, QObjPtr{q});
    lua_getmetatable(L, -1);
    lua_getfield(L, -1, "__tostring");
    auto missing = lua_isnil(L, -1);
    lua_pop(L, 1);
    if (missing) {
        lua_pushcfunction(L, builtin::protect<qobjToString>);
        lua_setfield(L, -2, "__tostring");
    }
    lua_pop(L, 1);
}

Value builtin::help::FromQObject(lua_State* L, QObject* o) {
    if (!o) {
        return Value::From(L, nullptr);
    }
    pushQObj(L, o);
    return Value(L, ConsumeTop);
}

QObject* builtin::help::ToQObject(Value const& v) {
    if (!v.IsValid() || v.IsNil()) {
        return nullptr;
    }
    auto* L = v.Lua();
    if (!lua_checkstack(L, 3)) {
        Raise("ToQObject: no Lua stack space");
    }
    v.Push(L);
    auto idx = lua_gettop(L);
    QObject* res = nullptr;
    auto isWorker = lua_getmetatable(L, idx);
    if (isWorker) {
        lua_getfield(L, -1, "__marker");
        isWorker = lua_type(L, -1) == LUA_TLIGHTUSERDATA && lua_touserdata(L, -1) == &workers::Marker;
        lua_pop(L, 2);
    }
    if (isWorker) {
        auto* impl = static_cast<WorkerImpl*>(lua_touserdata(L, idx));
        res = impl->self.data();
    } else if (auto qptr = glua::TestUData<QObjPtr>(L, idx)) {
        res = qptr->data();
    }
    lua_pop(L, 1);
    return res;
}


struct ExtraHelper {
    ExtraFunctionPtr func;
};
DESCRIBE("radapter::ExtraHelper", ExtraHelper, void) {}

static int wrapFunc(lua_State* L) {
    auto args = builtin::help::toArgs(L, 1);
    auto res = (*glua::CheckUData<ExtraHelper>(L, lua_upvalueindex(1)).func)(Instance::FromLua(L), args);
    PushValue(L, res);
    return 1;
}

void radapter::PushFunction(lua_State* L, ExtraFunction func) {
    glua::Push(L, ExtraHelper{std::make_shared<ExtraFunction>(std::move(func))});
    lua_pushcclosure(L, builtin::protect<wrapFunc>, 1);
}

void glua::Push(lua_State* L, QVariant const& val) {
    auto t = val.metaType().id();
    switch (t) {
    case QMetaType::QVariantMap: {
        lua_checkstack(L, 3); //key, val, table
        auto map = val.toMap();
        lua_createtable(L, 0, int(map.size()));
        for (auto it = map.keyValueBegin(); it != map.keyValueEnd(); ++it) {
            pushQStr(L, it->first);
            Push(L, it->second);
            lua_settable(L, -3);
        }
        break;
    }
    case QMetaType::QVariantList: {
        lua_checkstack(L, 2); //val, table
        auto arr = val.toList();
        lua_createtable(L, int(arr.size()), 0);
        int i = 1;
        for (auto& v: arr) {
            Push(L, v);
            lua_rawseti(L, -2, i++);
        }
        break;
    }
    case QMetaType::Bool: {
        lua_pushboolean(L, val.toBool());
        break;
    }
    case QMetaType::QChar: {
        pushQStr(L, QString(val.toChar()));
        break;
    }
    case QMetaType::SChar:
    case QMetaType::Short:
    case QMetaType::Int: {
        lua_pushinteger(L, val.toInt());
        break;
    }
    case QMetaType::UChar:
    case QMetaType::UShort:
    case QMetaType::UInt: {
        lua_pushinteger(L, val.toUInt());
        break;
    }
    case QMetaType::LongLong: {
        lua_pushinteger(L, val.toLongLong());
        break;
    }
    case QMetaType::ULongLong: {
        auto v = val.toULongLong();
        if (v > size_t((std::numeric_limits<lua_Integer>::max)())) {
            lua_pushnumber(L, double(v));
        } else {
            lua_pushinteger(L, lua_Integer(v));
        }
        break;
    }
    case QMetaType::Float: {
        lua_pushnumber(L, double(val.toFloat()));
        break;
    }
    case QMetaType::Double: {
        lua_pushnumber(L, val.toDouble());
        break;
    }
    case QMetaType::QString: {
        pushQStr(L, val.toString());
        break;
    }
    case QMetaType::QByteArray: {
        auto ba = val.toByteArray();
        builtin::help::pushBytes(L, Bytes(ba.constData(), size_t(ba.size())));
        break;
    }
    case QMetaType::QStringList: {
        lua_checkstack(L, 1); //val
        auto arr = val.toStringList();
        lua_createtable(L, int(arr.size()), 0);
        int i = 1;
        for (auto& v: arr) {
            pushQStr(L, v);
            lua_rawseti(L, -2, i++);
        }
        break;
    }
    default:
        if (auto f = val.value<LuaFunction>()) {
            f.Push(L);
        } else if (auto v = val.value<LuaValue>()) {
            v.Push(L);
        } else if (auto q = val.value<QObject*>()) {
            pushQObj(L, q);
        } else {
            lua_pushnil(L);
        }
        break;
    }
}

string_view builtin::help::Sep(lua_State* L, int idx, int argNum, const char* fname) {
    if (idx > lua_gettop(L) || lua_type(L, idx) == LUA_TNIL) {
        return ":";
    }
    luaL_checktype(L, idx, LUA_TSTRING);
    auto sep = toSV(L, idx);
    if (sep.empty()) {
        luaL_error(L, "empty 'sep' parameter #%d passed to %s()", argNum, fname);
    }
    return sep;
}

QVariant builtin::help::toStrOrBinary(lua_State* L, int idx) {
    size_t len;
    auto s = luaL_tolstring(L, idx, &len);
    lua_pop(L, 1);
    QStringDecoder utf8("UTF-8");
    QString res = utf8(QByteArrayView(s, static_cast<qsizetype>(len)));
    if (!utf8.hasError()) {
        return res;
    }
    return QByteArray(s, static_cast<int>(len));
}

QVariant builtin::help::toQVar(lua_State* L, int idx) {
#ifndef NDEBUG
    auto was = lua_gettop(L);
    defer check([&]{
        // an exception unwinds past this point with the stack abandoned, and the
        // Lua error it turns into discards that stack anyway
        assert((std::uncaught_exceptions() > 0 || lua_gettop(L) == was)
            && "toQVar unbalanced stack!");
    });
#endif
    int t = lua_type(L, idx);
    switch (t) {
    case LUA_TTABLE: {
        if (!lua_checkstack(L, 3)) // nil + key + val
            return {};
        lua_pushvalue(L, idx);
        lua_rawgeti(L, -1, 1);
        if (lua_type(L, -1) == LUA_TNIL) {
            lua_pop(L, 1);
            //object
            QVariantMap map;
            iterateTable(L, [&]{
                auto key = -2;
                QString k;
                switch (lua_type(L, key)) {
                case LUA_TSTRING: {
                    k = toStrOrBinary(L, key).value<QString>();
                    break;
                }
                case LUA_TNUMBER: {
#ifdef RADAPTER_JIT
                    lua_Integer i;
                    lua_Number n;
                    if (is_int(L, key, i, n)) {
                        k = QString::number(i);
                    } else {
                        k = QString::number(n);
                    }
#else
                        if (lua_isinteger(L, key)) {
                            k = QString::number(lua_tointeger(L, key));
                        } else {
                            k = QString::number(lua_tonumber(L, key));
                        }
#endif
                    break;
                }
                default: return;
                }
                auto v = toQVar(L);
                map.insert(k, std::move(v));
            });
            lua_pop(L, 1);
            return map;
        } else {
            //array
            QVariantList arr;
            arr.push_back(toQVar(L, -1));
            lua_pop(L, 1);
            for (int i = 2; lua_rawgeti(L, -1, i), lua_type(L, -1) != LUA_TNIL; ++i) {
                arr.push_back(toQVar(L, -1));
                lua_pop(L, 1);
            }
            lua_pop(L, 2); //pop temp top and last iter nil
            return arr;
        }
    }
    case LUA_TSTRING: {
        return toStrOrBinary(L, idx);
    }
    case LUA_TBOOLEAN: {
        return bool(lua_toboolean(L, idx));
    }
    case LUA_TNUMBER: {
#ifdef RADAPTER_JIT
        lua_Integer i;
        lua_Number n;
        if (is_int(L, idx, i, n)) {
            return qlonglong(i);
        } else {
            return n;
        }
#else
        if (lua_isinteger(L, idx)) {
            return lua_tointeger(L, idx);
        } else {
            return lua_tonumber(L, idx);
        }
#endif
    }
    case LUA_TFUNCTION: {
        return QVariant::fromValue(LuaFunction(L, idx));
    }
    case LUA_TUSERDATA: {
        if (auto b = testBytes(L, idx)) {
            return QByteArray(reinterpret_cast<char const*>(b->data()), qsizetype(b->size()));
        }
        auto isWorker = lua_getmetatable(L, idx);
        if (isWorker) {
            lua_getfield(L, -1, "__marker");
            isWorker = lua_type(L, -1) == LUA_TLIGHTUSERDATA && lua_touserdata(L, -1) == &workers::Marker;
            lua_pop(L, 2);
        }
        if (isWorker) {
            auto* impl = static_cast<WorkerImpl*>(lua_touserdata(L, idx));
            if (auto* w = impl->self.data()) {
                return QVariant::fromValue(w);
            } else {
                return {};
            }
        } else if (auto qptr = glua::TestUData<QObjPtr>(L, idx)) {
            auto object = qptr->data();
            if (!object) return {};
            return QVariant::fromValue(object);
        } else {
            return QVariant::fromValue(LuaUserData(L, idx));
        }
    }
    default:
        return {};
    }
}

#ifdef RADAPTER_STATIC

int builtin::api::LoadPlugin(lua_State *L)
{
    Raise("load_plugin() disabled: radapter-sdk is built as static");
}

#else

int builtin::api::LoadPlugin(lua_State *L)
{
    size_t len;
    auto* _path = luaL_checklstring(L, 1, &len);
    auto path = QString::fromUtf8(_path, int(len));
    auto args = help::toArgs(L, 2);
    auto* self = Instance::FromLua(L);
    auto already_loaded = self->findChildren<QPluginLoader*>(QString(), Qt::FindDirectChildrenOnly);
    QStringList candidates{path};
    if (!path.isEmpty() && QDir::isRelativePath(path)
        && !path.contains('/') && !path.contains('\\')) {
        const QDir exeDir(QCoreApplication::applicationDirPath());
        candidates << QDir(QStringLiteral("/usr/lib/radapter/plugins")).filePath(path)
                   << exeDir.filePath(path)
                   << exeDir.filePath(QStringLiteral("plugins/") + path);
    }
    auto* loader = new QPluginLoader(self);
    try {
        QStringList errors;
        for (const auto& candidate : candidates) {
            loader->setFileName(candidate);
            if (loader->load()) break;
            errors << QStringLiteral("%1 => %2").arg(candidate, loader->errorString());
        }
        if (!loader->isLoaded()) {
            Raise("Could not load {} => {}", path, errors.join(QStringLiteral("\n")));
        }
        for (auto* l: already_loaded) {
            if (l->instance() == loader->instance())
                Raise("Plugin: {} already loaded", l->fileName());
        }
        auto* inst = loader->instance();
        auto* plug = qobject_cast<WorkerPlugin*>(inst);
        if (!plug) {
            Raise("Loaded plugin does not implement: {}", qobject_interface_iid<WorkerPlugin*>());
        }
        plug->Initialize(self, args);
        return 0;
    } catch (...) {
        delete loader;
        throw;
    }
}

namespace radapter::builtin::workers
{

static InitSystem _all[] = {
    test, modbus, websocket,
    redis, sql, serial, can,
    cyphal, process, stdio, local, http,
    httpserver, qmlpage
};

InitSystem* all = _all;
size_t count = std::size(_all);

}

#endif
