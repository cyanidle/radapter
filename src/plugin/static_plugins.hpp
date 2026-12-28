#pragma once

#include "radapter/common.hpp"
#include "radapter/plugin_meta.hpp"

namespace radapter {

class Instance;
class Value;

namespace detail {

struct StaticPluginRecord {
    PluginMeta meta;
    PluginEntry entry;
};

/// The first registered static plugin with that metadata name, nullptr when none.
StaticPluginRecord const* FindStaticPlugin(string_view name);

/// The first registered static plugin of `category` (and `name` when non-empty)
/// built for the SDK minor version `minor`, nullptr when none.
StaticPluginRecord const* FindStaticPluginByCategory(string_view category, string_view name, int minor);

/// A named symbol of a static plugin, nullptr when none.
void* FindStaticPluginSymbol(string_view plugin, char const* symbol);

}

}
