#pragma once

#include "export.hpp"
#include "logs.hpp"
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace radapter {

class Instance;
class Value;

/// Sink for plugin discovery messages: severity plus the already-formatted text.
/// The callback owns level filtering, so a logger can apply the same rules as the
/// process logging it represents.
using PluginLog = std::function<void(LogLevel level, std::string_view message)>;

/// Plugin discovery logger writing through `inst` (category `plugins`), filtered by
/// the instance's global and per-category log levels.
PluginLog RADAPTER_API PluginLogToInstance(Instance* inst);

/// Plugin discovery logger writing to stderr in the standard log line format, for
/// callers that have no Instance yet (the executable resolving the GUI plugin before
/// it starts one). Filters by `level`, the same global level an Instance starts with
/// (DefaultLogLevel); the CLI `--log-level` configures it alongside the Instance.
PluginLog RADAPTER_API PluginLogToStderr(LogLevel level = DefaultLogLevel);

// Plugin metadata is a JSON object embedded in the plugin file after this
// marker (the RADAPTER_PLUGIN macro puts it into the `.radapter_plugin`
// section). It is read from the file bytes, so a plugin can be identified and
// its ABI checked without loading it. JSON keeps the format easy to version and
// extend: unknown fields are ignored, `format` versions the schema.
#define RADAPTER_PLUGIN_MARKER "RADAPTER_PLUGIN_META:"
#define RADAPTER_PLUGIN_META_FORMAT 1
#define RADAPTER_STRINGIFY_IMPL(x) #x
#define RADAPTER_STRINGIFY(x) RADAPTER_STRINGIFY_IMPL(x)
#define RADAPTER_PLUGIN_META_FORMAT_STR RADAPTER_STRINGIFY(RADAPTER_PLUGIN_META_FORMAT)

inline constexpr char const* PluginMetaMarker = RADAPTER_PLUGIN_MARKER;
inline constexpr int PluginMetaFormat = RADAPTER_PLUGIN_META_FORMAT;

struct PluginMeta {
    std::string name;
    /// Plugin type: `gui` for the Qt GUI plugins (radapter_qt5, radapter_qt6),
    /// `sql` for SQL backends, `radapter` for the generic worker plugins (the
    /// stock ros/test plugins, custom ones).
    std::string category;
    /// Machine architecture the plugin was built for (`x86_64`, `aarch64`).
    std::string arch;
    /// SDK minor version the plugin was built for — the ABI contract.
    int minor_version = 0;
};

/// Parse the embedded metadata blob (marker followed by a NUL-terminated JSON
/// object, as defined by the plugin macro).
bool RADAPTER_API ParsePluginMetaBlob(std::string_view blob, PluginMeta* out,
    std::string* error = nullptr);

/// Read the metadata of a plugin file without loading it. Returns false and
/// sets *error when the file cannot be read or carries no valid metadata.
bool RADAPTER_API TryReadPluginMeta(std::string const& path, PluginMeta* out, std::string* error = nullptr);

/// Same, raising on failure.
PluginMeta RADAPTER_API ReadPluginMeta(std::string const& path);

/// Every plugin whose category (type) matches and whose name matches too when
/// non-empty, skipping plugins built for a different SDK minor version, in
/// preference order: plugins compiled into the executable (`RADAPTER_STATIC_PLUGINS`)
/// first, then the plugin files of the search directories sorted so the later name
/// comes first (radapter_qt6 is preferred over radapter_qt5). Each entry is the
/// plugin's metadata name for a compiled-in plugin or its file path for a runtime
/// one. `log` receives debug-level trace. In a static build (`RADAPTER_STATIC`, not
/// `RADAPTER_MUSL`) only compiled-in plugins are considered.
std::vector<std::string> RADAPTER_API FindPlugins(PluginLog const& log,
    std::string_view category, std::string_view name = {});

/// The first candidate FindPlugins() returns, or an empty string when none.
std::string RADAPTER_API FindPlugin(PluginLog const& log,
    std::string_view category, std::string_view name = {});

/// Entry point of a plugin.
using PluginEntry = int (*)(Instance*, Value const*, size_t);

/// Register a plugin compiled into the executable (`RADAPTER_STATIC_PLUGINS`):
/// `metaBlob` is the metadata JSON a shared plugin carries in its file, `entry`
/// the initialization function `load_plugin` calls. `load_plugin`, `find_plugin`
/// and `plugin_meta` then resolve the plugin by name, in memory, before any
/// runtime plugin file. RADAPTER_PLUGIN emits one registration per plugin under
/// RADAPTER_STATIC_PLUGIN.
void RADAPTER_API RegisterStaticPlugin(std::string_view metaBlob, PluginEntry entry);

/// Register a named symbol of a static plugin, resolved through
/// OpenPluginLibrary()/PluginLibrarySymbol() (e.g. radapter_gui_driver).
void RADAPTER_API RegisterStaticPluginSymbol(std::string_view plugin, char const* symbol, void* address);

/// Register a function as a named symbol of the compiled-in plugin `plugin`
/// when this is a static plugin build (`RADAPTER_STATIC_PLUGIN`); a no-op for
/// a shared plugin, whose exported symbol is resolved with dlsym.
#if defined(RADAPTER_STATIC_PLUGIN)
#define RADAPTER_PLUGIN_SYMBOL(plugin, symbol) \
    namespace { \
        struct radapter_plugin_symbol_##symbol { \
            radapter_plugin_symbol_##symbol() { \
                ::radapter::RegisterStaticPluginSymbol(plugin, #symbol, \
                    reinterpret_cast<void*>(&symbol)); \
            } \
        } radapter_plugin_symbol_##symbol##_registration; \
    }
#else
#define RADAPTER_PLUGIN_SYMBOL(plugin, symbol)
#endif

/// Self-registration object emitted by RADAPTER_PLUGIN for a static plugin.
struct StaticPluginRegistration {
    StaticPluginRegistration(std::string_view metaBlob, PluginEntry entry) {
        RegisterStaticPlugin(metaBlob, entry);
    }
};

}
