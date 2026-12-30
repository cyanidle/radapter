#pragma once
#include "radapter/common.hpp"
#include "radapter/value.hpp"
#include <memory>

namespace radapter {

/// A `key=value` token (key `[A-Za-z0-9_-]+`, split at the first `=`) becomes
/// `args[key]`; every other token stays positional in token order.
Value RADAPTER_API BuildCliArgs(lua_State* L, vector<string> const& tokens);

string RADAPTER_API RandomUuid();

/// The Lua LSP type stub for the public API (the repo's definitions.lua), embedded
/// as source text at build time.
string RADAPTER_API Definitions();

/// Resolve `path` from a Lua script whose source is `scriptSource`
/// (`Instance::CurrentScriptSource()`): a relative path resolves against the
/// script file's directory, or against the script's URL when it was loaded
/// over HTTP (the result is a URL then). Absolute paths, URLs with a scheme
/// and an empty source leave `path` unchanged.
string RADAPTER_API ResolveScriptPath(string const& scriptSource, string const& path);

/// True when `value` is a URL (it starts with a scheme, e.g. `http://host/x`
/// or `qrc:/x`), false for a local path. A Windows drive letter is a path.
bool RADAPTER_API IsUrl(string const& value);

/// Parsed absolute URL (scheme, host, port, target, string form).
class RADAPTER_API Url {
public:
    Url();
    explicit Url(string_view url);

    Url(Url const& other);
    Url(Url&& other) noexcept;
    Url& operator=(Url const& other);
    Url& operator=(Url&& other) noexcept;
    ~Url();

    bool Valid() const;
    string Scheme() const;
    bool Secure() const;
    string Host() const;
    string HostHeader() const;
    uint16_t Port() const;
    string Target() const;
    string String() const;

    static Url Resolve(Url const& base, string_view ref);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

/// Directories searched for a short plugin name (`load_plugin("name")`), in order:
/// `RADAPTER_PLUGIN_DIR`, `;`-separated `RADAPTER_PLUGIN_DIRS`, the executable's
/// directory, its `plugins` subdirectory, /usr/lib/radapter/plugins.
vector<string> RADAPTER_API PluginSearchDirs();

/// Open a plugin library by short name or path using the same search order as
/// `load_plugin` (a plugin compiled into the executable under
/// `RADAPTER_STATIC_PLUGINS` first, then plugin files by metadata name and file
/// name). Returns an opaque handle, or nullptr with *error set.
RADAPTER_API void* OpenPluginLibrary(string const& name, string* error = nullptr);
/// Resolve a symbol from a handle returned by OpenPluginLibrary.
RADAPTER_API void* PluginLibrarySymbol(void* handle, char const* name);

}
