#pragma once

#include "export.hpp"
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>

namespace radapter {

// Fixed-size, pointer-free description of a native plugin. It is read straight
// out of the plugin file (the magic is scanned in the file bytes, the checksum
// guards against false hits), so a plugin can be identified and its ABI checked
// without loading it.
inline constexpr char PluginMetaMagic[16] = "RADAPTERPLUGIN";
inline constexpr uint32_t PluginMetaFormat = 1;
inline constexpr size_t PluginMetaNameMax = 48;
inline constexpr size_t PluginMetaTypeMax = 32;

struct PluginMeta {
    char magic[16];
    uint32_t format;
    uint32_t minor_version;
    uint64_t checksum;
    char name[PluginMetaNameMax];
    char type[PluginMetaTypeMax];
};
static_assert(std::is_trivially_copyable_v<PluginMeta>);

namespace detail {
inline constexpr uint64_t PluginMetaFnvOffset = 14695981039346656037ull;
inline constexpr uint64_t PluginMetaFnvPrime = 1099511628211ull;

constexpr uint64_t PluginMetaMixBytes(uint64_t h, char const* p, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        h = (h ^ static_cast<uint8_t>(p[i])) * PluginMetaFnvPrime;
    }
    return h;
}

constexpr uint64_t PluginMetaMixU32(uint64_t h, uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        h = (h ^ static_cast<uint8_t>(v >> (i * 8))) * PluginMetaFnvPrime;
    }
    return h;
}
}

constexpr uint64_t PluginMetaChecksum(PluginMeta const& m) {
    uint64_t h = detail::PluginMetaFnvOffset;
    h = detail::PluginMetaMixBytes(h, m.magic, sizeof(m.magic));
    h = detail::PluginMetaMixU32(h, m.format);
    h = detail::PluginMetaMixU32(h, m.minor_version);
    h = detail::PluginMetaMixBytes(h, m.name, sizeof(m.name));
    h = detail::PluginMetaMixBytes(h, m.type, sizeof(m.type));
    return h;
}

constexpr void PluginMetaCopyString(char* dst, size_t cap, std::string_view src) {
    if (src.size() >= cap) {
        throw "plugin metadata string is too long";
    }
    for (size_t i = 0; i < src.size(); ++i) {
        dst[i] = src[i];
    }
}

constexpr PluginMeta MakePluginMeta(std::string_view name, std::string_view type, uint32_t minorVersion) {
    PluginMeta m{};
    for (size_t i = 0; i < sizeof(m.magic); ++i) {
        m.magic[i] = PluginMetaMagic[i];
    }
    m.format = PluginMetaFormat;
    m.minor_version = minorVersion;
    PluginMetaCopyString(m.name, sizeof(m.name), name);
    PluginMetaCopyString(m.type, sizeof(m.type), type);
    m.checksum = PluginMetaChecksum(m);
    return m;
}

/// True when the struct is a well-formed metadata block for this SDK format.
bool RADAPTER_API PluginMetaValid(PluginMeta const& m);

/// Read the metadata of a plugin file without loading it. Returns false and
/// sets *error when the file cannot be read or carries no valid metadata.
bool RADAPTER_API TryReadPluginMeta(std::string const& path, PluginMeta* out, std::string* error = nullptr);

/// Same, raising on failure.
PluginMeta RADAPTER_API ReadPluginMeta(std::string const& path);

/// Find the first plugin in the plugin search directories whose type matches
/// and whose name matches too when non-empty, skipping plugins built for a
/// different SDK minor version. Returns an empty string when none is found.
std::string RADAPTER_API FindPlugin(std::string_view type, std::string_view name = {});

}
