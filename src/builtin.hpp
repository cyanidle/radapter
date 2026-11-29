#pragma once
#include "radapter/radapter.hpp"
#include "json_view/json_view.hpp"

static constexpr int intCut(size_t src) {
    return (std::max)(0, int(src));
}

inline std::string_view fromStr(const QString& s, jv::Arena& alloc) {
    auto u8 = s.toUtf8();
    return CopyString(std::string_view(u8.data(), unsigned(u8.size())), alloc);
}

template<>
struct jv::Convert<QVariant>
{
    static JsonView DoIntoJson(QVariant const& value, Arena& alloc) {
        switch (value.metaType().id()) {
        case QMetaType::QVariantMap: {
            auto& map = *static_cast<const QVariantMap*>(value.constData());
            auto count = unsigned(map.size());
            auto res = MakeObjectOf(count, alloc);
            auto it = map.cbegin();
            for (auto i = 0u; i < count; ++i) {
                auto current = it++;
                res[i].key = fromStr(current.key(), alloc);
                res[i].value = JsonView::From(current.value(), alloc);
            }
            return JsonView(res, count);
        }
        case QMetaType::QVariantList: {
            auto& list = *static_cast<const QVariantList*>(value.constData());
            auto count = unsigned(list.size());
            auto res = MakeArrayOf(count, alloc);
            for (auto i = 0u; i < count; ++i) {
                res[i] = JsonView::From(list[int(i)], alloc);
            }
            return JsonView(res, count);
        }
        case QMetaType::Bool: {
            return JsonView(*static_cast<const bool*>(value.constData()));
        }
        case QMetaType::Int: {
            return JsonView(*static_cast<const int*>(value.constData()));
        }
        case QMetaType::UInt: {
            return JsonView(*static_cast<const unsigned int*>(value.constData()));
        }
        case QMetaType::ULongLong: {
            return JsonView(*static_cast<const unsigned long long*>(value.constData()));
        }
        case QMetaType::LongLong: {
            return JsonView(*static_cast<const long long*>(value.constData()));
        }
        case QMetaType::Double: {
            return JsonView(*static_cast<const double*>(value.constData()));
        }
        case QMetaType::QByteArray: {
            auto& arr = *static_cast<const QByteArray*>(value.constData());
            return JsonView::Binary(string_view(arr.data(), unsigned(arr.size())));
        }
        case QMetaType::QChar: {
            auto ch = *static_cast<const QChar*>(value.constData());
            return fromStr(QString(ch), alloc);
        }
        case QMetaType::QString: {
            auto& str = *static_cast<const QString*>(value.constData());
            return fromStr(str, alloc);
        }
        case QMetaType::QStringList: {
            auto& list = *static_cast<const QStringList*>(value.constData());
            auto count = unsigned(list.size());
            auto res = MakeArrayOf(count, alloc);
            for (auto i = 0u; i < count; ++i) {
                res[i] = fromStr(list[int(i)], alloc);
            }
            return JsonView(res, count);
        }
        default: {
            return {};
        }
        }
    }

    static void DoFromJson(QVariant& value, JsonView json, TraceFrame const& frame) {
        switch (json.GetType())
        {
        case t_binary: {
            auto bin = json.GetBinaryUnsafe();
            value = QByteArray(bin.data(), intCut(bin.size()));
            break;
        }
        case t_boolean: {
            value = json.GetUnsafe().d.boolean;
            break;
        }
        case t_number: {
            value = json.GetUnsafe().d.number;
            break;
        }
        case t_string: {
            auto str = json.GetStringUnsafe();
            value = QString::fromUtf8(str.data(), intCut(str.size()));
            break;
        }
        case t_signed: {
            value = QVariant(qlonglong(json.GetUnsafe().d.integer));
            break;
        }
        case t_unsigned: {
            value = QVariant(qulonglong(json.GetUnsafe().d.uinteger));
            break;
        }
        case t_array: {
            QVariantList res;
            auto src = json.Array(false);
            if (src.size() > INT_MAX) {
                radapter::Raise("List is too big for conversion from json");
            }
            res.reserve(int(src.size()));
            for (unsigned i = 0; i < src.size(); ++i) {
                res.push_back(src.begin()[i].Get<QVariant>(TraceFrame(i, frame)));
            }
            value = std::move(res);
            break;
        }
        case t_object: {
            QVariantMap res;
            auto src = json.Object(false);
            for (unsigned i = 0; i < src.size(); ++i) {
                auto& curr = src.begin()[i];
                auto& v = res[QString::fromUtf8(curr.key.data(), intCut(curr.key.size()))];
                v = curr.value.Get<QVariant>(TraceFrame(curr.key, frame));
            }
            value = std::move(res);
            break;
        }
        default:
            break;
        }
    }
};


namespace glua {
void Push(lua_State* L, QVariant const& val);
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

int traceback(lua_State* L) noexcept;

namespace help {

void PrintStack(lua_State* L, string msg = "");
QVariant toQVar(lua_State* L, int idx = -1);
QVariant toStrOrBinary(lua_State* L, int idx = -1);
string_view toSV(lua_State* L, int idx = -1) noexcept;
QVariantList toArgs(lua_State* L, int from);
bool isExitMarker(lua_State* L, int idx);
void pushExitMarker(lua_State* L);
void pushBytes(lua_State* L, QByteArray bytes);
QByteArray* testBytes(lua_State* L, int idx);
/// Human readable binary leaves for logs and JSON-ish output.
QVariant reprBinaries(QVariant v);
/// The `sep` argument of get()/set() (default ':'), validated.
string_view Sep(lua_State* L, int idx, int argNum, const char* fname);
/// One `get()`/`set()` path segment as a Lua key: `[N]` is an integer, anything
/// else a string. Plain tables and lazy views must agree on this.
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
int AwaitNative(lua_State* L);
int SpawnNative(lua_State* L);
int ExitNative(lua_State* L);
int json_decode(lua_State* L);
int json_encode(lua_State* L);
}


namespace workers {

inline int Marker;

void gui(Instance* inst);
void qml_test_init(Instance* inst);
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
void http(Instance* inst);
void httpserver(Instance* inst);
void qmlpage(Instance* inst);

using InitSystem = void(*)(Instance*);

extern InitSystem* all;
extern size_t count;

}

}
