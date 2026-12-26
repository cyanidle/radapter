#pragma once
#include "radapter/common.hpp"
#include "radapter/value.hpp"

namespace radapter {

/// A `key=value` token (key `[A-Za-z0-9_-]+`, split at the first `=`) becomes
/// `args[key]`; every other token stays positional in token order.
Value RADAPTER_API BuildCliArgs(lua_State* L, vector<string> const& tokens);

string RADAPTER_API RandomUuid();

/// Directories searched for a short plugin name (`load_plugin("name")`), in order:
/// `RADAPTER_PLUGIN_DIR`, `;`-separated `RADAPTER_PLUGIN_DIRS`, the executable's
/// directory, its `plugins` subdirectory, /usr/lib/radapter/plugins.
vector<string> RADAPTER_API PluginSearchDirs();

}
