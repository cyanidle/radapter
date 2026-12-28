#ifndef RADAPTER_VALUE
#define RADAPTER_VALUE
#pragma once

#include "radapter/common.hpp"
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

struct lua_State;

namespace radapter {

class Instance;
class Value;

enum ConsumeTopTag {ConsumeTop};
enum RegistryRefTag {RegistryRef};

namespace detail {
template<typename T> struct is_vector : std::false_type {};
template<typename T, typename A> struct is_vector<vector<T, A>> : std::true_type {};
template<typename T> struct is_map : std::false_type {};
template<typename K, typename V, typename C, typename A> struct is_map<map<K, V, C, A>> : std::true_type {};
template<typename T> struct is_optional : std::false_type {};
template<typename T> struct is_optional<std::optional<T>> : std::true_type {};

bool RADAPTER_API GetBool(Value const& v);
int64_t RADAPTER_API GetInt(Value const& v);
double RADAPTER_API GetDouble(Value const& v);
string_view RADAPTER_API GetString(Value const& v);
/// the bytes userdata read as a string_view - valid while this Value is alive
string_view RADAPTER_API GetBytes(Value const& v);
void RADAPTER_API RequireList(Value const& v);
void RADAPTER_API RequireMap(Value const& v);
void RADAPTER_API RaiseRange(int64_t v, int bits, bool isSigned);
void RADAPTER_API PushValueChecked(lua_State* L, Value const& v);
// the Lua stack primitives PushValue needs; lua_State is opaque in the headers
void RADAPTER_API PushNil(lua_State* L);
void RADAPTER_API PushBool(lua_State* L, bool v);
void RADAPTER_API PushInteger(lua_State* L, int64_t v);
void RADAPTER_API PushNumber(lua_State* L, double v);
void RADAPTER_API PushString(lua_State* L, string_view v);
void RADAPTER_API CreateTable(lua_State* L, int items, int fields);
void RADAPTER_API RawSetI(lua_State* L, int idx, int64_t n);
void RADAPTER_API SetTable(lua_State* L, int idx);
}

/// Immutable byte vector. Lives in Lua as the `bytes` userdata.
struct RADAPTER_API Bytes {
    vector<uint8_t> bytes;

    Bytes() = default;
    Bytes(vector<uint8_t> v) : bytes(std::move(v)) {}
    Bytes(string_view s) : bytes(s.begin(), s.end()) {}
    Bytes(void const* p, size_t n) : bytes(static_cast<uint8_t const*>(p),
                                            static_cast<uint8_t const*>(p) + n) {}

    uint8_t const* data() const noexcept { return bytes.data(); }
    size_t size() const noexcept { return bytes.size(); }
    bool empty() const noexcept { return bytes.empty(); }
    uint8_t const* begin() const noexcept { return bytes.data(); }
    uint8_t const* end() const noexcept { return bytes.data() + bytes.size(); }
    uint8_t const& operator[](size_t i) const noexcept { return bytes[i]; }

    bool operator==(Bytes const& o) const noexcept { return bytes == o.bytes; }
    bool operator!=(Bytes const& o) const noexcept { return bytes != o.bytes; }
};

/// Handle to a Lua value: a reference into a lua_State's registry. Messages are
/// Lua tables, so a Value is what replaces QVariant: cheap to copy, zero-copy to
/// and from Lua, converted to native types only on demand.
/// Tied to its lua_State - every Value must die before lua_close and be used on
/// the state's thread.
class RADAPTER_API Value {
public:
    Value() noexcept;
    /// nil in L; Dump/Schema write into such an empty value
    explicit Value(lua_State* L);
    Value(lua_State* L, int idx);
    Value(lua_State* L, ConsumeTopTag);
    Value(lua_State* L, RegistryRefTag, int ref);

    Value(const Value& o);
    Value(Value&& o) noexcept :
        _L(std::exchange(o._L, nullptr)),
        _ref(o._ref)
    {}
    Value& operator=(const Value& o);
    Value& operator=(Value&& o) noexcept {
        if (this != &o) {
            this->~Value();
            _L = std::exchange(o._L, nullptr);
            _ref = o._ref;
        }
        return *this;
    }
    ~Value();

    explicit operator bool() const noexcept;
    /// identity of the Lua object (a table compares equal only to itself), not its contents
    bool operator==(Value const& o) const noexcept;
    bool IsValid() const noexcept { return bool(*this); }

    lua_State* Lua() const noexcept { return _L; }

    void Push(lua_State* L) const;
    void Push() const { Push(_L); }

    enum class Type { Nil, Bool, Number, String, Bytes, Table, Function, UserData, Other };
    Type GetType() const;
    const char* TypeName() const;

    bool IsNil() const;
    bool IsBool() const;
    bool IsNumber() const;
    /// a number holding an exact 64-bit integer (Lua integer; under JIT, an integral double)
    bool IsInteger() const;
    bool IsString() const;
    bool IsBytes() const;
    bool IsTable() const;
    /// a table with `t[1]` set; an empty table is a map (but get<T> accepts it as either)
    bool IsList() const;
    /// a table without `t[1]`
    bool IsMap() const;
    /// a table with no entries at all
    bool IsEmptyTable() const;
    bool IsFunction() const;

    /// Container access (raises when this is not a table)
    Value Get(string_view key) const;
    Value At(int64_t i) const;
    bool Has(string_view key) const;
    /// list length (`#table`)
    size_t Size() const;
    vector<Value> Items() const;
    /// map entries sorted by key
    vector<std::pair<string, Value>> Fields() const;

    /// Writes into a table (raises when this is not a table)
    void Set(string_view key, Value const& v) const;
    void Append(Value const& v) const;

    /// Typed access (raises on a type mismatch):
    ///   get<bool>(), get<int>(), get<double>(), get<string>(), get<string_view>(),
    ///   get<Bytes>(), get<vector<T>>(), get<map<string, T>>(), get<optional<T>>()
    /// Calls returning views (string_view, Bytes) refer into the Lua value, valid
    /// while this Value is alive. Binary data is get<Bytes>() - a vector<uint8_t>
    /// is a Lua list of numbers like any other vector.
    template<typename T>
    T get() const {
        using U = std::decay_t<T>;
        if constexpr (std::is_same_v<U, Value>) {
            return *this;
        } else if constexpr (std::is_same_v<U, bool>) {
            return detail::GetBool(*this);
        } else if constexpr (std::is_integral_v<U>) {
            auto v = detail::GetInt(*this);
            if constexpr (std::is_signed_v<U>) {
                if (v < int64_t(std::numeric_limits<U>::min())
                    || v > int64_t(std::numeric_limits<U>::max())) {
                    detail::RaiseRange(v, int(sizeof(U) * 8), true);
                }
            } else {
                if (v < 0 || uint64_t(v) > uint64_t(std::numeric_limits<U>::max())) {
                    detail::RaiseRange(v, int(sizeof(U) * 8), false);
                }
            }
            return static_cast<U>(v);
        } else if constexpr (std::is_floating_point_v<U>) {
            return static_cast<U>(detail::GetDouble(*this));
        } else if constexpr (std::is_same_v<U, string>) {
            return string(detail::GetString(*this));
        } else if constexpr (std::is_same_v<U, string_view>) {
            return detail::GetString(*this);
        } else if constexpr (std::is_same_v<U, Bytes>) {
            auto b = detail::GetBytes(*this);
            return Bytes(b.data(), b.size());
        } else if constexpr (detail::is_optional<U>::value) {
            if (IsNil()) {
                return std::nullopt;
            }
            return get<typename U::value_type>();
        } else if constexpr (detail::is_vector<U>::value) {
            detail::RequireList(*this);
            auto items = Items();
            U res;
            res.reserve(items.size());
            for (auto const& item: items) {
                res.push_back(item.template get<typename U::value_type>());
            }
            return res;
        } else if constexpr (detail::is_map<U>::value) {
            detail::RequireMap(*this);
            U res;
            for (auto const& [k, v]: Fields()) {
                res[k] = v.template get<typename U::mapped_type>();
            }
            return res;
        } else {
            static_assert(!sizeof(U), "Value::get: unsupported type");
        }
    }

    /// new empty tables
    static Value Map(lua_State* L);
    static Value List(lua_State* L);

    template<typename T>
    static Value From(lua_State* L, T const& v);

    // The registry ref; the worker/tag listener lists read it directly
    lua_State* _L;
    int _ref;
};

template<typename T>
void PushValue(lua_State* L, T const& v) {
    using U = std::decay_t<T>;
    if constexpr (std::is_same_v<U, bool>) {
        detail::PushBool(L, v);
    } else if constexpr (std::is_integral_v<U>) {
        detail::PushInteger(L, int64_t(v));
    } else if constexpr (std::is_floating_point_v<U>) {
        detail::PushNumber(L, double(v));
    } else if constexpr (std::is_same_v<U, std::nullptr_t>) {
        detail::PushNil(L);
    } else if constexpr (std::is_constructible_v<string_view, U>) {
        if constexpr (std::is_pointer_v<U> && !std::is_array_v<T>) {
            if (v)
                detail::PushString(L, v);
            else
                detail::PushNil(L);
        } else {
            detail::PushString(L, string_view(v));
        }
    } else if constexpr (std::is_same_v<U, Bytes>) {
        PushBytes(L, v);
    } else if constexpr (std::is_base_of_v<Value, U>) {
        detail::PushValueChecked(L, v);
    } else if constexpr (detail::is_optional<U>::value) {
        if (v) {
            PushValue(L, *v);
        } else {
            detail::PushNil(L);
        }
    } else if constexpr (detail::is_vector<U>::value) {
        detail::CreateTable(L, int(v.size()), 0);
        int i = 1;
        for (auto const& item: v) {
            PushValue(L, item);
            detail::RawSetI(L, -2, i++);
        }
    } else if constexpr (detail::is_map<U>::value) {
        detail::CreateTable(L, 0, int(v.size()));
        for (auto const& kv: v) {
            PushValue(L, kv.first);
            PushValue(L, kv.second);
            detail::SetTable(L, -3);
        }
    } else {
        static_assert(!sizeof(U), "PushValue: unsupported type");
    }
}

template<typename T>
Value Value::From(lua_State* L, T const& v) {
    PushValue(L, v);
    return Value(L, ConsumeTop);
}

void RADAPTER_API PushBytes(lua_State* L, Bytes const& v);
void RADAPTER_API PushBytes(lua_State* L, Bytes&& v);
/// a number as text: integers exact, doubles shortest round-trip
string RADAPTER_API FormatNumber(Value const& v);
RADAPTER_API Bytes* TestBytes(lua_State* L, int idx);
/// `bytes[N]: 01 02 ...` - the `tostring(bytes)` form
string RADAPTER_API BytesRepr(Bytes const& v);
string RADAPTER_API BytesRepr(char const* data, size_t size);

using LuaValue = Value;

struct RADAPTER_API LuaUserData : Value {
    using Value::Value;
    /// the same registry reference typed as userdata, unchecked
    explicit LuaUserData(Value const& v) : Value(v) {}

    using Dtor = void(*)(void*);

    template<typename T>
    LuaUserData Create(lua_State* L, const char* tname, T value) noexcept {
        auto* mem = init(L, sizeof(T));
        new (mem) T{std::move(value)};
        return initDone(L, tname, [](void* d){ static_cast<T*>(d)->~T(); });
    }

    void* Data(const char* tname);
    void* UnsafeData();

private:
    static void* init(lua_State* L, size_t sz);
    static LuaUserData initDone(lua_State* L, const char* tname, Dtor dtor);
};

}

#endif //RADAPTER_VALUE
