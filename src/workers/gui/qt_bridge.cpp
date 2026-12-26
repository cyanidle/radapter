#include "radapter/radapter.hpp"
#include "radapter/qt_bridge.hpp"
#include "builtin.hpp"
#include "worker_impl.hpp"
#include "glua/glua.hpp"
#include <QStringDecoder>

using namespace radapter;
using namespace glua;

static void pushQStr(lua_State* L, QString const& str) {
    auto std = str.toStdString();
    lua_pushlstring(L, std.data(), std.size());
}

static QString toStrOrBinary(lua_State* L, int idx) {
    size_t len;
    auto s = luaL_tolstring(L, idx, &len);
    lua_pop(L, 1);
    QStringDecoder utf8("UTF-8");
    QString res = utf8(QByteArrayView(s, static_cast<qsizetype>(len)));
    if (!utf8.hasError()) {
        return res;
    }
    return QString::fromLatin1(s, int(len));
}

static QVariant toQVar(lua_State* L, int idx) {
    int t = lua_type(L, idx);
    switch (t) {
    case LUA_TTABLE: {
        if (!lua_checkstack(L, 3)) // nil + key + val
            return {};
        lua_pushvalue(L, idx);
        lua_rawgeti(L, -1, 1);
        if (lua_type(L, -1) == LUA_TNIL) {
            lua_pop(L, 1);
            QVariantMap map;
            lua_pushnil(L);
            while (lua_next(L, -2)) {
                auto key = -2;
                QString k;
                switch (lua_type(L, key)) {
                case LUA_TSTRING: {
                    k = toStrOrBinary(L, key);
                    break;
                }
                case LUA_TNUMBER: {
                    Value kv(L, key);
                    if (kv.IsInteger()) {
                        k = QString::number(qint64(kv.get<int64_t>()));
                    } else {
                        k = QString::number(kv.get<double>());
                    }
                    break;
                }
                default:
                    lua_pop(L, 1);
                    continue;
                }
                map.insert(k, toQVar(L, -1));
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
            return map;
        } else {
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
        size_t len;
        auto* s = lua_tolstring(L, idx, &len);
        QStringDecoder utf8("UTF-8");
        QString res = utf8(QByteArrayView(s, static_cast<qsizetype>(len)));
        if (!utf8.hasError()) {
            return res;
        }
        return QByteArray(s, int(len));
    }
    case LUA_TBOOLEAN: {
        return bool(lua_toboolean(L, idx));
    }
    case LUA_TNUMBER: {
        Value v(L, idx);
        if (v.IsInteger()) {
            return qlonglong(v.get<int64_t>());
        }
        return v.get<double>();
    }
    case LUA_TFUNCTION: {
        return QVariant::fromValue(LuaFunction(L, idx));
    }
    case LUA_TUSERDATA: {
        if (auto b = builtin::help::testBytes(L, idx)) {
            return QByteArray(reinterpret_cast<char const*>(b->data()), qsizetype(b->size()));
        }
        if (auto* w = builtin::help::ToWorker(Value(L, idx))) {
            return QVariant::fromValue(w);
        }
        return QVariant::fromValue(LuaUserData(L, idx));
    }
    default:
        return {};
    }
}

QVariant radapter::ToQVariant(Value const& v) {
    if (!v.IsValid() || v.IsNil()) {
        return {};
    }
    auto* L = v.Lua();
    if (!lua_checkstack(L, 1)) {
        Raise("ToQVariant: no Lua stack space");
    }
    v.Push(L);
    auto res = toQVar(L, -1);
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
        } else if (auto w = val.value<Worker*>()) {
            builtin::help::FromWorker(L, w).Push(L);
        } else {
            lua_pushnil(L);
        }
        break;
    }
}
