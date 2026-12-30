#include "static_plugins.hpp"
#include "radapter/logs.hpp"

namespace radapter::detail {

namespace {

struct StaticPluginRegistry {
    vector<StaticPluginRecord> plugins;
    map<string, map<string, void*, std::less<>>, std::less<>> symbols;
};

StaticPluginRegistry& registry()
{
    static StaticPluginRegistry registry;
    return registry;
}

}

}

void radapter::RegisterStaticPlugin(string_view metaBlob, PluginEntry entry)
{
    PluginMeta meta;
    string error;
    if (!ParsePluginMetaBlob(metaBlob, &meta, &error)) {
        Raise("RegisterStaticPlugin: {}", error);
    }
    auto& plugins = detail::registry().plugins;
    for (auto const& plugin: plugins) {
        if (plugin.meta.name == meta.name) {
            Raise("RegisterStaticPlugin: plugin '{}' is registered twice", meta.name);
        }
    }
    plugins.push_back({std::move(meta), entry});
}

void radapter::RegisterStaticPluginSymbol(string_view plugin, char const* symbol, void* address)
{
    auto& table = detail::registry().symbols[string(plugin)];
    if (!table.emplace(string(symbol), address).second) {
        Raise("RegisterStaticPluginSymbol: symbol '{}' of plugin '{}' is registered twice", symbol, plugin);
    }
}

radapter::detail::StaticPluginRecord const* radapter::detail::FindStaticPlugin(string_view name)
{
    for (auto const& plugin: registry().plugins) {
        if (plugin.meta.name == name) {
            return &plugin;
        }
    }
    return nullptr;
}

radapter::detail::StaticPluginRecord const* radapter::detail::FindStaticPluginByCategory(
    string_view category, string_view name, int minor)
{
    auto matches = FindStaticPluginsByCategory(category, name, minor);
    return matches.empty() ? nullptr : matches.front();
}

std::vector<radapter::detail::StaticPluginRecord const*>
radapter::detail::FindStaticPluginsByCategory(string_view category, string_view name, int minor)
{
    vector<StaticPluginRecord const*> matches;
    for (auto const& plugin: registry().plugins) {
        if (plugin.meta.category != category || plugin.meta.arch != Arch
            || plugin.meta.minor_version != minor) {
            continue;
        }
        if (!name.empty() && plugin.meta.name != name) {
            continue;
        }
        matches.push_back(&plugin);
    }
    return matches;
}

void* radapter::detail::FindStaticPluginSymbol(string_view plugin, char const* symbol)
{
    auto& symbols = registry().symbols;
    auto table = symbols.find(plugin);
    if (table == symbols.end()) {
        return nullptr;
    }
    auto found = table->second.find(symbol);
    return found == table->second.end() ? nullptr : found->second;
}

void* radapter::detail::FindStaticPluginSymbolByHandle(void* handle, char const* symbol)
{
    if (!handle || !symbol) {
        return nullptr;
    }
    for (auto const& plugin: registry().plugins) {
        if (&plugin == handle) {
            return FindStaticPluginSymbol(plugin.meta.name, symbol);
        }
    }
    return nullptr;
}
