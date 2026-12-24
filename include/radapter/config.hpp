#ifndef RADAPTER_CONFIG_HPP
#define RADAPTER_CONFIG_HPP

#include <fmt/ranges.h>
#include <limits>
#include <optional>
#include <tuple>
#include <type_traits>
#include <QObject>
#include "describe/describe.hpp"
#include "radapter/common.hpp"
#include "logs.hpp"
#include "trace_frame.hpp"
#include "function.hpp"
#include "value.hpp"

#define RAD_DESCRIBE(x) DESCRIBE(#x, x, void)
#define RAD_MEMBER(x) MEMBER(#x, &_::x)
#define RAD_ENUM(x) MEMBER(#x, _::x)

namespace radapter {

template<typename T>
struct WithDefault {
    template<typename...Args>
    WithDefault(Args&&...a) : value{std::forward<Args>(a)...} {}

    operator T const&() const noexcept {
        return value;
    }
    T value;
};

template<typename T>
struct OptionalPtr {
    std::unique_ptr<T> value;

    OptionalPtr() noexcept {}
    template<typename...Args>
    OptionalPtr(Args&&...a) : value(std::make_unique<T>(std::forward<Args>(a)...)) {}

    explicit operator bool() const noexcept {
        return bool(value);
    }
};

string RADAPTER_API TypeNameOf(Value const& conf);
string RADAPTER_API NumericTypeName(int size, bool isSigned, bool isFloat);

template<typename T>
constexpr bool string_like = std::is_convertible_v<T, string_view>;
template<typename T>
using if_struct = std::enable_if_t<describe::is_described_struct_v<T>, int>;
template<typename T>
using if_enum = std::enable_if_t<describe::is_described_enum_v<T>, int>;
template<typename T>
using if_numeric = std::enable_if_t<std::is_arithmetic_v<T>, int>;
template<typename T>
using if_custom_object = std::enable_if_t<std::is_base_of_v<QObject, T>, int>;

/// Parse

void RADAPTER_API Parse(bool& out, Value const& conf, const TraceFrame &frame = {});
void RADAPTER_API Parse(string& out, Value const& conf, const TraceFrame &frame = {});
void RADAPTER_API Parse(Bytes& out, Value const& conf, const TraceFrame &frame = {});
void RADAPTER_API Parse(Value& out, Value const& conf, const TraceFrame &frame = {});
void RADAPTER_API Parse(vector<Value>& out, Value const& conf, const TraceFrame &frame = {});
void RADAPTER_API Parse(QObject*& out, Value const& conf, const TraceFrame &frame = {});
void RADAPTER_API Parse(LuaFunction& out, Value const& conf, const TraceFrame &frame = {});
void RADAPTER_API Parse(QUuid& out, Value const& conf, const TraceFrame &frame = {});

template<typename T, if_custom_object<T> = 1>
void Parse(T*& out, Value const& conf, TraceFrame const& frame = {}) {
    QObject* o = nullptr;
    Parse(o, conf, frame);
    if (auto c = qobject_cast<T*>(o)) {
        out = c;
    } else {
        Raise("{}: could not cast {} => {}",
                  frame,
                  o ? o->metaObject()->className() : "<nil>",
                  T::staticMetaObject.className());
    }
}

template<typename T, if_enum<T> = 1>
void Parse(T& out, Value const& conf, TraceFrame const& frame = {}) {
    constexpr auto desc = describe::Get<T>();
    if (!conf.IsString()) {
        Raise("{}: Cannot convert to {} from {}", frame, desc.name, TypeNameOf(conf));
    }
    auto name = conf.get<string>();
    if (!describe::name_to_enum(name, out)) {
        Raise("{}: Invalid value for enum ({}): {}. Valid: [{}]",
                  frame, desc.name, name, fmt::join(describe::enum_names<T>(), ", "));
    }
}

template<typename T, if_numeric<T> = 1>
void Parse(T& out, Value const& conf, TraceFrame const& frame = {}) {
    if (!conf.IsNumber()) {
        Raise("{}: Could not convert to number from a {}", frame, TypeNameOf(conf));
    }
    if constexpr (std::is_floating_point_v<T>) {
        out = static_cast<T>(conf.get<double>());
    } else {
        out = conf.get<T>();
    }
}

template<typename T, if_struct<T> = 1>
void Parse(T& out, Value const& conf, TraceFrame const& frame = {}) {
    constexpr auto desc = describe::Get<T>();
    TraceFrame clsroot = TraceFrame(desc.name, frame);
    TraceFrame const& current = frame.IsRoot() ? clsroot : frame;
    if (!conf.IsMap()) {
        Raise("{}: Cannot get {} from {}", current, desc.name, TypeNameOf(conf));
    }
    desc.for_each([&](auto f){
        if constexpr (f.is_field) {
            Parse(f.get(out), conf.Get(string_view(f.name.data(), f.name.size())), TraceFrame(f.name, current));
        }
    });
}

template<typename T>
void Parse(WithDefault<T>& out, Value const& conf, TraceFrame const& frame = {}) {
    if (conf.IsNil()) return;
    Parse(out.value, conf, frame);
}

template<typename T>
void Parse(std::optional<T>& out, Value const& conf, TraceFrame const& frame = {}) {
    if (conf.IsNil()) {
        out.reset();
    } else {
        Parse(out.emplace(), conf, frame);
    }
}

template<typename T>
void Parse(OptionalPtr<T>& out, Value const& conf, TraceFrame const& frame = {}) {
    if (conf.IsNil()) {
        out.value.reset();
    } else {
        out.value.reset(new T);
        Parse(*out.value, conf, frame);
    }
}

template<typename T>
void Parse(vector<T>& out, Value const& conf, TraceFrame const& frame = {}) {
    if (conf.IsEmptyTable()) {
        out.clear();
        return;
    }
    if (!conf.IsList()) {
        Raise("{}: Non-array config passed ({})", frame, TypeNameOf(conf));
    }
    auto items = conf.Items();
    out.resize(items.size());
    int idx = 0;
    for (auto& v: out) {
        auto i = idx++;
        Parse(v, items[size_t(i)], TraceFrame(unsigned(i), frame));
    }
}

template<typename K, typename T>
void Parse(map<K, T>& out, Value const& conf, TraceFrame const& frame = {}) {
    static_assert(string_like<K>);
    if (!conf.IsTable() || conf.IsList()) {
        Raise("{}: Cannot parse map from {}", frame, TypeNameOf(conf));
    }
    out.clear();
    for (auto const& [key, val]: conf.Fields()) {
        if constexpr (std::is_same_v<K, string>) {
            Parse(out[key], val, TraceFrame(key, frame));
        } else {
            Parse(out[K(key)], val, TraceFrame(key, frame));
        }
    }
}

template<typename...Ts, size_t...Is>
void ParseTuple(std::tuple<Ts...>& tup, vector<Value> const& conf, std::index_sequence<Is...>, TraceFrame const& frame) {
    (Parse(std::get<Is>(tup), conf[Is], TraceFrame(Is, frame)), ...);
}

template<typename...Ts>
void Parse(std::tuple<Ts...>& tup, Value const& conf, TraceFrame const& frame = {}) {
    constexpr size_t sz = sizeof...(Ts);
    if (!conf.IsList() && !conf.IsEmptyTable()) {
        Raise("{}: Tuple of size at least({}) expected", frame, sz);
    }
    auto list = conf.Items();
    if (list.size() < sz) {
        Raise("{}: Tuple of size at least({}) expected, got {}", frame, sz, list.size());
    }
    ParseTuple(tup, list, std::make_index_sequence<sz>{}, frame);
}

template<typename T>
T ParseAs(Value const& conf, TraceFrame const& frame = {}) {
    T res;
    Parse(res, conf, frame);
    return res;
}

/// Dump: writes into `out`, which must already carry the lua_State (Value{L})

void RADAPTER_API Dump(const bool&, Value& out);
void RADAPTER_API Dump(const string&, Value& out);
void RADAPTER_API Dump(const Bytes&, Value& out);
void RADAPTER_API Dump(const Value&, Value& out);
void RADAPTER_API Dump(const vector<Value>&, Value& out);
void RADAPTER_API Dump(QObject*, Value& out);
void RADAPTER_API Dump(const LuaFunction&, Value& out);
void RADAPTER_API Dump(const QUuid&, Value& out);

template<typename T, if_enum<T> = 1>
void Dump(T in, Value& out) {
    std::string_view name;
    if (!describe::enum_to_name(in, name)) {
        Raise("Invalid enum value: {}", fmt::underlying(in));
    }
    out = Value::From(out.Lua(), name);
}

template<typename T, if_numeric<T> = 1>
void Dump(const T& in, Value& out) {
    if constexpr (std::is_same_v<T, uint64_t>) {
        if (in > uint64_t((std::numeric_limits<int64_t>::max)())) {
            out = Value::From(out.Lua(), double(in));
            return;
        }
    }
    out = Value::From(out.Lua(), in);
}

template<typename T> void Dump(const WithDefault<T>& in, Value& out);
template<typename T> void Dump(const std::optional<T>& in, Value& out);
template<typename T> void Dump(const OptionalPtr<T>& in, Value& out);
template<typename K, typename T> void Dump(const map<K, T>& in, Value& out);
template<typename T> void Dump(const vector<T>& in, Value& out);

template<typename T, if_struct<T> = 1>
void Dump(const T& in, Value& out) {
    constexpr auto desc = describe::Get<T>();
    auto L = out.Lua();
    out = Value::Map(L);
    desc.for_each([&](auto f){
        if constexpr (f.is_field) {
            Value nested{L};
            Dump(f.get(in), nested);
            out.Set(string_view(f.name.data(), f.name.size()), nested);
        }
    });
}

template<typename T>
void Dump(const WithDefault<T>& in, Value& out) {
    Dump(in.value, out);
}

template<typename T>
void Dump(const std::optional<T>& in, Value& out) {
    if (in) {
        Dump(*in, out);
    } else {
        out = Value(out.Lua());
    }
}

template<typename T>
void Dump(const OptionalPtr<T>& in, Value& out) {
    if (in) {
        Dump(*in.value, out);
    } else {
        out = Value(out.Lua());
    }
}

template<typename T>
void Dump(const vector<T>& in, Value& out) {
    auto L = out.Lua();
    out = Value::List(L);
    for (auto& v: in) {
        Value item{L};
        Dump(v, item);
        out.Append(item);
    }
}

template<typename K, typename T>
void Dump(const map<K, T>& in, Value& out) {
    auto L = out.Lua();
    out = Value::Map(L);
    for (auto& [k, v]: in) {
        Value item{L};
        Dump(v, item);
        out.Set(string_view(k), item);
    }
}

template<typename T>
void DumpItem(Value& out, T const& item) {
    Value nested{out.Lua()};
    Dump(item, nested);
    out.Append(nested);
}

template<typename...Ts, size_t...Is>
void DumpTuple(std::tuple<Ts...> const& tup, Value& out, std::index_sequence<Is...>) {
    auto L = out.Lua();
    out = Value::List(L);
    (DumpItem(out, std::get<Is>(tup)), ...);
}

template<typename...Ts>
void Dump(std::tuple<Ts...> const& tup, Value& out) {
    DumpTuple(tup, out, std::make_index_sequence<sizeof...(Ts)>{});
}

/// Populate Schema

void RADAPTER_API PopulateSchema(bool&, Value& schema);
void RADAPTER_API PopulateSchema(string&, Value& schema);
void RADAPTER_API PopulateSchema(Bytes&, Value& schema);
void RADAPTER_API PopulateSchema(Value&, Value& schema);
void RADAPTER_API PopulateSchema(vector<Value>&, Value& schema);
void RADAPTER_API PopulateSchema(QObject*&, Value& schema);
void RADAPTER_API PopulateSchema(LuaFunction&, Value& schema);
void RADAPTER_API PopulateSchema(QUuid&, Value& schema);

template<typename T, if_custom_object<T> = 1>
void PopulateSchema(T*&, Value& schema) {
    schema = Value::From(schema.Lua(), T::staticMetaObject.className());
}

template<typename T, if_enum<T> = 1>
void PopulateSchema(T&, Value& schema) {
    auto L = schema.Lua();
    schema = Value::List(L);
    for (auto k: describe::enum_names<T>()) {
        schema.Append(Value::From(L, string_view(k)));
    }
}

template<typename T, if_numeric<T> = 1>
void PopulateSchema(T&, Value& schema) {
    schema = Value::From(schema.Lua(),
        NumericTypeName(int(sizeof(T)), std::is_signed_v<T>, std::is_floating_point_v<T>));
}

template<typename T> void PopulateSchema(WithDefault<T>&, Value& schema);
template<typename T> void PopulateSchema(std::optional<T>& in, Value& schema);
template<typename T> void PopulateSchema(OptionalPtr<T>& in, Value& schema);
template<typename K, typename T> void PopulateSchema(map<K, T>& in, Value& schema);
template<typename T> void PopulateSchema(vector<T>& in, Value& schema);

template<typename T, if_struct<T> = 1>
void PopulateSchema(T& in, Value& schema) {
    constexpr auto desc = describe::Get<T>();
    auto L = schema.Lua();
    schema = Value::Map(L);
    desc.for_each([&](auto f){
        if constexpr (f.is_field) {
            Value nested{L};
            PopulateSchema(f.get(in), nested);
            schema.Set(string_view(f.name.data(), f.name.size()), nested);
        }
    });
}

template<typename T>
void PopulateSchema(WithDefault<T>& in, Value& schema) {
    auto L = schema.Lua();
    Value nested{L};
    PopulateSchema(in.value, nested);
    auto map = Value::Map(L);
    map.Set("[has_default]", nested);
    // Some fields use a sentinel value (e.g. an unregistered 0) to mean "leave at
    // engine default"; Dump raises for those. Omit "default" in that case — the
    // schema consumer still knows the field has a default, just not what it is.
    try {
        Value def{L};
        Dump(in.value, def);
        map.Set("default", def);
    } catch (...) {}
    schema = map;
}

template<typename T>
void PopulateSchema(std::optional<T>& in, Value& schema) {
    auto L = schema.Lua();
    Value nested{L};
    PopulateSchema(in.emplace(), nested);
    auto map = Value::Map(L);
    map.Set("[optional]", nested);
    schema = map;
}

template<typename T>
void PopulateSchema(OptionalPtr<T>&, Value& schema) {
    std::optional<T> opt;
    PopulateSchema(opt, schema);
}

template<typename T>
void PopulateSchema(vector<T>& in, Value& schema) {
    auto L = schema.Lua();
    Value nested{L};
    PopulateSchema(in.emplace_back(), nested);
    schema = Value::List(L);
    schema.Append(nested);
}

template<typename T>
void PopulateSchemaItem(Value& schema, T& item) {
    Value nested{schema.Lua()};
    PopulateSchema(item, nested);
    schema.Append(nested);
}

template<typename...Ts, size_t...Is>
void PopulateSchemaTuple(std::tuple<Ts...>& in, Value& schema, std::index_sequence<Is...>) {
    auto L = schema.Lua();
    schema = Value::List(L);
    (PopulateSchemaItem(schema, std::get<Is>(in)), ...);
}

template<typename...Ts>
void PopulateSchema(std::tuple<Ts...>& in, Value& schema) {
    PopulateSchemaTuple(in, schema, std::make_index_sequence<sizeof...(Ts)>{});
}

template<typename K, typename T>
void PopulateSchema(map<K, T>& in, Value& schema) {
    auto L = schema.Lua();
    Value nested{L};
    PopulateSchema(in[K{}], nested);
    auto map = Value::Map(L);
    map.Set("<key>", nested);
    schema = map;
}

} //radapter

template<typename T> struct fmt::formatter<radapter::WithDefault<T>> : fmt::formatter<T>  {
    template<typename Ctx>
    auto format(radapter::WithDefault<T> const& s, Ctx& ctx) const {
        return fmt::formatter<T>::format(s.value, ctx);
    }
};

#endif //RADAPTER_CONFIG_HPP
