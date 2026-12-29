#pragma once
#include "modbus_settings.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>

namespace radapter::modbus
{

struct DataUnit {
    RegisterType type{};
    uint16_t start = 0;
    vector<uint16_t> values;

    uint16_t startAddress() const { return start; }
    uint16_t valueCount() const { return uint16_t(values.size()); }
    uint16_t value(uint16_t idx) const { return values.at(idx); }
};

struct RegValue {
    enum class Kind { Bool, Int, Double };
    Kind kind = Kind::Int;
    bool b = false;
    int64_t i = 0;
    double d = 0;

    static RegValue fromBool(bool v) { RegValue r; r.kind = Kind::Bool; r.b = v; return r; }
    static RegValue fromInt(int64_t v) { RegValue r; r.kind = Kind::Int; r.i = v; return r; }
    static RegValue fromDouble(double v) { RegValue r; r.kind = Kind::Double; r.d = v; return r; }

    bool operator==(RegValue const& o) const {
        if (kind != o.kind) return false;
        switch (kind) {
        case Kind::Bool: return b == o.b;
        case Kind::Int: return i == o.i;
        case Kind::Double: return d == o.d;
        }
        return false;
    }
    bool operator!=(RegValue const& o) const { return !(*this == o); }

    Value toLua(lua_State* L) const {
        switch (kind) {
        case Kind::Bool: return Value::From(L, b);
        case Kind::Int: return Value::From(L, i);
        case Kind::Double: return Value::From(L, d);
        }
        return {};
    }
};

[[maybe_unused]]
static string valueRepr(Value const& v) {
    switch (v.GetType()) {
    case Value::Type::Bool: return v.get<bool>() ? "true" : "false";
    case Value::Type::Number: return FormatNumber(v);
    case Value::Type::String: return fmt::format("'{}'", v.get<string>());
    case Value::Type::Bytes: return BytesRepr(v.get<Bytes>());
    default: return v.TypeName();
    }
}

struct PreparedRegister {
    string key;
    RegisterValueType type{};
    RegisterPacking packing{};
    optional<LuaFunction> validator;
    int index{};
    int sizeOf{};
};

struct PreparedWriteRegister : PreparedRegister {
    bool writeOnly{};
    RegisterType mbType{};
};

struct MergedRead {
    vector<PreparedRegister> regs;
    DataUnit unit;
};

using PreparedReads = vector<MergedRead>;

using RegPair = std::pair<string, Register>;

static int getSizeOf(RegisterValueType type) {
    switch (type) {
    case defaultValueType:
    case bit: return 2; //still a 'word'
    case uint16: return 2;
    case float32: return 4;
    case uint32: return 4;
    }
    std::abort();
}

template<typename T>
static bool compareByIndex(T const& lhs, T const& rhs) noexcept {
    return lhs.index < rhs.index;
}

static void validateReadOnly(string_view key, Register& reg, string_view type) {
    if (reg.mode == write || reg.mode == read_write) {
        Raise("Register {}: {} registers cannot be writable", key, type);
    }
}

static void validateSingleBit(string_view key, Register& reg, string_view type) {
    if (reg.type != defaultValueType && reg.type != bit) {
        Raise("Register {}: {} registers cannot have a type (single bit only)", key, type);
    }
}

[[maybe_unused]]
static void validateRegisters(RegistersMap& regs) {
    for (auto& [k, v]: regs.di.value) {
        validateReadOnly(k, v, "Discrete Input");
        validateSingleBit(k, v, "Discrete Input");
        v.mode = read;
        v.type = bit;
        v.packing = {};
    }
    for (auto& [k, v]: regs.coils.value) {
        validateSingleBit(k, v, "Coils");
        v.type = bit;
        v.packing = {};
    }
    for (auto& [k, v]: regs.input.value) {
        validateReadOnly(k, v, "Input");
        if (v.mode == defaultMode) {
            v.mode = read_write;
        }
        if (v.type == defaultValueType) {
            v.type = uint16;
        }
    }
    for (auto& [k, v]: regs.holding.value) {
        if (v.mode == defaultMode) {
            v.mode = read_write;
        }
        if (v.type == defaultValueType) {
            v.type = uint16;
        }
    }
}

static vector<PreparedRegister> prepareReadableSorted(SingleTypeMap const& map, bool include_write_only = false) {
    vector<PreparedRegister> sorted;
    for (auto& [k, reg]: map) {
        if (reg.mode == write && !include_write_only) {
            continue; //write-only register
        }
        PreparedRegister meta;
        meta.index = reg.index;
        meta.key = k;
        meta.type = reg.type;
        if (reg.validator) {
            meta.validator = *reg.validator.value;
        }
        meta.sizeOf = getSizeOf(reg.type);
        meta.packing = reg.packing;
        auto it = std::lower_bound(sorted.begin(), sorted.end(), meta, compareByIndex<PreparedRegister>);
        if (it != sorted.end() && it->index == meta.index) {
            Raise("Index collision for registers '{}' and '{}' @ index {}",
                      it->key, k, it->index);
        }
        if (it != sorted.end() && meta.index + meta.sizeOf/2 > it->index) {
            Raise("Register overlap of '{}' and '{}' @ index {} (+ {} > {})",
                      k, it->key, meta.index, meta.sizeOf / 2, it->index);
        }
        if (it != sorted.begin()) {
            auto prev = std::prev(it);
            if (prev->index + prev->sizeOf/2 > meta.index) {
                Raise("Register overlap of '{}' and '{}' @ index {} (+ {} > {})",
                          k, prev->key, prev->index, prev->sizeOf / 2, meta.index);
            }
        }
        sorted.insert(it, std::move(meta));
    }
    return sorted;
}

static void mergeSingle(
    vector<MergedRead> & out,
    SingleTypeMap const& map,
    RegisterType type)
{
    auto sorted = prepareReadableSorted(map);
    MergedRead merge;
    for (auto& reg: sorted) {
        auto setAsFirst = [&](PreparedRegister& r){
            merge.unit = DataUnit{};
            merge.unit.type = type;
            merge.unit.start = uint16_t(r.index);
            merge.unit.values.resize(size_t(r.sizeOf / 2), 0);
            merge.regs.push_back(std::move(r));
        };
        if (merge.regs.empty()) {
            setAsFirst(reg);
            continue;
        }
        auto lastIdx = merge.regs.back().index;
        auto lastCount = merge.regs.back().sizeOf/2;
        if (reg.index == lastIdx + lastCount) {
            merge.unit.values.resize(merge.unit.values.size() + size_t(reg.sizeOf / 2), 0);
            merge.regs.push_back(std::move(reg));
        } else {
            out.push_back(std::move(merge));
            merge = MergedRead{};
            setAsFirst(reg);
        }
    }
    if (!merge.regs.empty()) {
        out.push_back(std::move(merge));
    }
}

[[maybe_unused]]
static PreparedReads prepareReads(RegistersMap const& map) {
    PreparedReads result;
    mergeSingle(result, map.holding.value, holding);
    mergeSingle(result, map.di.value, di);
    mergeSingle(result, map.input.value, input);
    mergeSingle(result, map.coils.value, coil);
    return result;
}

static MergedRead prepareSingleManual(
    ManualQuery const& q,
    vector<PreparedRegister> const& regs,
    RegisterType type)
{
    MergedRead read;
    read.unit.type = type;
    read.unit.start = uint16_t(q.index);
    read.unit.values.resize(q.count, 0);
    auto end = q.index + q.count;
    for (auto& r: regs) {
        auto regEnd = r.index + r.sizeOf / 2;
        if (r.index >= int(q.index) && r.index < int(end)) {
            if (regEnd > int(end)) {
                string_view name;
                (void)describe::enum_to_name(q.type, name);
                Raise("Register {}: Manual query ({} {}-{}) would split register (it is in range of {}-{})",
                          r.key, name, q.index, end, r.index, regEnd);
            }
            read.regs.push_back(r);
        } else if (r.index >= int(end)) {
            break; // regs is sorted by index, we can skip the rest
        }
    }
    return read;
}

[[maybe_unused]]
static PreparedReads prepareManualReads(RegistersMap const& map, vector<ManualQuery> const& qs) {
    PreparedReads result;
    auto sortedHoldings = prepareReadableSorted(map.holding);
    auto sortedCoils = prepareReadableSorted(map.coils);
    auto sortedDI = prepareReadableSorted(map.di);
    auto sortedInputs = prepareReadableSorted(map.input);
    for (auto& q: qs) {
        result.push_back([&]{
            switch (q.type) {
            case holding: return prepareSingleManual(q, sortedHoldings, holding);
            case coil: return prepareSingleManual(q, sortedCoils, coil);
            case di: return prepareSingleManual(q, sortedDI, di);
            case input: return prepareSingleManual(q, sortedInputs, input);
            }
            std::abort();
        }());
    }
    return result;
}

using PreparedWrites = map<string, PreparedWriteRegister>;

[[maybe_unused]]
static PreparedWrites prepareWrites(RegistersMap const& map, bool include_read_only = false) {
    PreparedWrites result;
    vector<PreparedWriteRegister> regs;
    auto add = [&](SingleTypeMap const& src, RegisterType t) {
        regs.clear();
        for (auto& [k, r]: src) {
            if (r.mode == RegisterMode::read && !include_read_only) {
                continue;
            }
            PreparedWriteRegister reg;
            reg.index = r.index;
            reg.writeOnly = r.mode == RegisterMode::write;
            reg.mbType = t;
            reg.key = k;
            if (r.validator) {
                reg.validator = *r.validator.value;
            }
            reg.packing = r.packing;
            reg.type = r.type;
            reg.sizeOf = getSizeOf(reg.type);
            auto it = std::lower_bound(regs.begin(), regs.end(),
                                       reg, compareByIndex<PreparedWriteRegister>);
            if (it != regs.end() && reg.index + reg.sizeOf/2 > it->index) {
                Raise("Register overlap of '{}' and '{}' @ index {} (+ {} > {})",
                          reg.key, it->key, reg.index,
                          reg.sizeOf/2, it->index);
            }
            if (it != regs.begin()) {
                auto prev = std::prev(it);
                if (prev->index + prev->sizeOf/2 > reg.index) {
                    Raise("Register overlap of '{}' and '{}' @ index {} (+ {} > {})",
                              reg.key, prev->key, prev->index,
                              prev->sizeOf/2, reg.index);
                }
            }
            regs.insert(it, std::move(reg));
        }
        for (auto& r: regs) {
            result[r.key] = std::move(r);
        }
    };
    add(map.coils.value, coil);
    add(map.di.value, di);
    add(map.holding.value, holding);
    add(map.input.value, input);
    return result;
}

template<typename T>
static T byteswap(T v) {
    char buf[sizeof(T)];
    std::memcpy(buf, &v, sizeof(T));
    for (size_t i = 0; i < sizeof(T) / 2; ++i) {
        std::swap(buf[i], buf[sizeof(T) - 1 - i]);
    }
    std::memcpy(&v, buf, sizeof(T));
    return v;
}

static void applyPacking(vector<uint16_t>& words, RegisterPacking pack) {
    auto self = HostLittle ? little : big;
    if (words.size() == 2 && self != pack.word) {
        std::swap(words[0], words[1]);
    }
    for (auto& word: words) {
        if (pack.byte == little) {
            word = HostLittle ? word : byteswap(word);
        } else {
            word = HostLittle ? byteswap(word) : word;
        }
    }
}

template<typename T>
static T parseWords(RegisterPacking packing, void const* val) {
    T v;
    std::memcpy(&v, val, sizeof(T));
    if ((packing.byte == big) != HostLittle) {
        return v;
    }
    if constexpr (sizeof(T) == 4) {
        uint16_t words[2];
        std::memcpy(words, &v, sizeof(words));
        words[0] = byteswap(words[0]);
        words[1] = byteswap(words[1]);
        std::memcpy(&v, words, sizeof(words));
        return v;
    }
    return byteswap(v);
}

//! data must contain register words in poll order; word packing is applied here
[[maybe_unused]]
static RegValue decodeRegister(PreparedRegister const& reg, uint16_t (&data)[2]) {
    auto self = HostLittle ? little : big;
    if (reg.sizeOf == 4 && reg.packing.word != self) {
        std::swap(data[0], data[1]);
    }
    switch (reg.type) {
    case defaultValueType: assert(false && "lib error"); std::abort();
    case bit: return RegValue::fromBool(data[0] != 0);
    case uint16: return RegValue::fromInt(parseWords<uint16_t>(reg.packing, data));
    case uint32: return RegValue::fromInt(parseWords<uint32_t>(reg.packing, data));
    case float32: return RegValue::fromDouble(double(parseWords<float>(reg.packing, data)));
    }
    return {};
}

static bool toUInt(Value const& v, uint64_t max, uint64_t& out) {
    if (!v.IsNumber()) {
        return false;
    }
    if (v.IsInteger()) {
        auto i = v.get<int64_t>();
        if (i < 0 || uint64_t(i) > max) {
            return false;
        }
        out = uint64_t(i);
        return true;
    }
    auto d = v.get<double>();
    if (!(d >= 0) || d > double(max) || d != std::floor(d)) {
        return false;
    }
    out = uint64_t(d);
    return true;
}

[[maybe_unused]]
static bool encodeRegister(PreparedRegister const& reg, Value const& v, vector<uint16_t>& words) {
    words.clear();
    switch (reg.type) {
    case defaultValueType:
        assert(false && "lib error");
        std::abort();
    case bit: {
        if (v.IsBool()) {
            words.push_back(v.get<bool>() ? 1 : 0);
            return true;
        }
        if (v.IsNumber()) {
            words.push_back(v.get<double>() != 0 ? 1 : 0);
            return true;
        }
        return false;
    }
    case uint16: {
        uint64_t ui = 0;
        if (!toUInt(v, 0xFFFF, ui)) {
            return false;
        }
        words.push_back(uint16_t(ui));
        applyPacking(words, reg.packing);
        return true;
    }
    case uint32: {
        uint64_t ui = 0;
        if (!toUInt(v, 0xFFFFFFFF, ui)) {
            return false;
        }
        uint32_t val = uint32_t(ui);
        words.assign(2, 0);
        std::memcpy(words.data(), &val, sizeof(val));
        applyPacking(words, reg.packing);
        return true;
    }
    case float32: {
        if (!v.IsNumber()) {
            return false;
        }
        float f = float(v.get<double>());
        words.assign(2, 0);
        std::memcpy(words.data(), &f, sizeof(f));
        applyPacking(words, reg.packing);
        return true;
    }
    }
    return false;
}

[[maybe_unused]]
static RegValue decodeWords(PreparedRegister const& reg, vector<uint16_t> const& words) {
    uint16_t data[2] = {
        uint16_t(words.empty() ? 0 : words[0]),
        uint16_t(words.size() > 1 ? words[1] : 0),
    };
    return decodeRegister(reg, data);
}

}
