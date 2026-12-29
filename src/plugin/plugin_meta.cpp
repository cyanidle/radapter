#include "radapter/plugin_meta.hpp"
#include "radapter/logs.hpp"
#include "radapter/radapter.hpp"
#include "radapter/utils.hpp"
#include "plugin/static_plugins.hpp"
#include "json_view/parse.hpp"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <limits>

namespace {

constexpr size_t MaxMetaJson = 4096;

// Chunks overlap by the marker length so a marker or JSON spanning a read
// boundary is still found.
bool scanFile(std::string const& path, std::string* blob, std::string* error)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        if (error) {
            *error = "cannot open " + path;
        }
        return false;
    }
    std::string_view const marker = radapter::PluginMetaMarker;
    std::string buf;
    buf.reserve(64 * 1024);
    size_t searched = 0;
    char chunk[64 * 1024];
    bool found = false;
    while (auto n = std::fread(chunk, 1, sizeof(chunk), f)) {
        buf.append(chunk, n);
        size_t pos = searched;
        while (true) {
            auto at = buf.find(marker, pos);
            if (at == std::string::npos) {
                searched = buf.size() >= marker.size() ? buf.size() - (marker.size() - 1) : 0;
                break;
            }
            size_t start = at + marker.size();
            if (start >= buf.size()) {
                searched = at;
                break;
            }
            // the marker literal alone appears in any binary that names it (the
            // SDK does); only a JSON object right after it is a metadata block
            if (buf[start] != '{') {
                pos = at + 1;
                continue;
            }
            auto nul = buf.find('\0', start);
            if (nul != std::string::npos) {
                blob->assign(buf, at, nul - at);
                found = true;
                break;
            }
            if (buf.size() - start > MaxMetaJson) {
                pos = at + 1;
                continue;
            }
            searched = at;
            break;
        }
        if (found) {
            break;
        }
        if (searched > 4096) {
            buf.erase(0, searched);
            searched = 0;
        }
    }
    std::fclose(f);
    if (!found) {
        if (error) {
            *error = "no radapter plugin metadata in " + path;
        }
    }
    return found;
}

bool jsonInt(jv::JsonView const& v, int* out)
{
    if (v.GetType() == jv::t_signed) {
        *out = int(v.GetUnsafe().d.integer);
        return true;
    }
    if (v.GetType() == jv::t_unsigned) {
        auto u = v.GetUnsafe().d.uinteger;
        if (u > uint64_t(std::numeric_limits<int>::max())) {
            return false;
        }
        *out = int(u);
        return true;
    }
    return false;
}

bool jsonString(jv::JsonView const& obj, std::string_view key, std::string* out)
{
    auto const* pair = obj.Find(key);
    if (!pair || pair->value.GetType() != jv::t_string) {
        return false;
    }
    auto value = pair->value.GetStringUnsafe();
    if (value.empty()) {
        return false;
    }
    *out = std::string(value);
    return true;
}

bool parseMeta(std::string_view text, radapter::PluginMeta* out, std::string* error)
{
    std::string copy(text);
    jv::DefaultArena arena;
    jv::JsonView json;
    try {
        jv::ParseSettings settings;
        settings.maxDepth = 8;
        json = jv::ParseJsonInPlace(copy.data(), copy.size(), arena, settings);
    } catch (std::exception& e) {
        if (error) {
            *error = std::string("invalid plugin metadata JSON: ") + e.what();
        }
        return false;
    }
    if (json.GetType() != jv::t_object) {
        if (error) {
            *error = "plugin metadata is not a JSON object";
        }
        return false;
    }
    int format = 0;
    auto const* formatPair = json.Find("format");
    if (!formatPair || !jsonInt(formatPair->value, &format)
        || format != radapter::PluginMetaFormat) {
        if (error) {
            *error = "unsupported plugin metadata format";
        }
        return false;
    }
    radapter::PluginMeta meta;
    if (!jsonString(json, "name", &meta.name)) {
        if (error) {
            *error = "plugin metadata has no name";
        }
        return false;
    }
    if (!jsonString(json, "category", &meta.category)) {
        if (error) {
            *error = "plugin metadata has no category";
        }
        return false;
    }
    if (!jsonString(json, "arch", &meta.arch)) {
        if (error) {
            *error = "plugin metadata has no arch";
        }
        return false;
    }
    auto const* minorPair = json.Find("minor_version");
    if (!minorPair || !jsonInt(minorPair->value, &meta.minor_version)) {
        if (error) {
            *error = "plugin metadata has no minor_version";
        }
        return false;
    }
    if (out) {
        *out = std::move(meta);
    }
    return true;
}

}

bool radapter::ParsePluginMetaBlob(std::string_view blob, PluginMeta* out, std::string* error)
{
    std::string_view marker(PluginMetaMarker);
    if (blob.substr(0, marker.size()) != marker) {
        if (error) {
            *error = "plugin metadata blob has no marker";
        }
        return false;
    }
    auto json = blob.substr(marker.size());
    if (auto nul = json.find('\0'); nul != std::string_view::npos) {
        json = json.substr(0, nul);
    }
    return parseMeta(json, out, error);
}

bool radapter::TryReadPluginMeta(std::string const& path, PluginMeta* out, std::string* error)
{
    std::string blob;
    if (!scanFile(path, &blob, error)) {
        return false;
    }
    return ParsePluginMetaBlob(blob, out, error);
}

radapter::PluginMeta radapter::ReadPluginMeta(std::string const& path)
{
    PluginMeta m;
    std::string err;
    if (!TryReadPluginMeta(path, &m, &err)) {
        Raise("{}", err);
    }
    return m;
}

std::string radapter::FindPlugin(std::string_view category, std::string_view name, Instance* log)
{
#if defined(RADAPTER_STATIC) && !defined(RADAPTER_MUSL)
    if (log) {
        log->Debug("plugins", "find_plugin(category='{}', name='{}')", category, name);
    }
    auto const* plugin = detail::FindStaticPluginByCategory(category, name, VerMinor);
    if (!plugin) {
        if (log) {
            log->Debug("plugins", "find_plugin: no static plugin matches");
        }
        return {};
    }
    if (log) {
        log->Debug("plugins", "  static plugin '{}' matched", plugin->meta.name);
    }
    return plugin->meta.name;
#else
    namespace fs = std::filesystem;
    if (log) {
        log->Debug("plugins", "find_plugin(category='{}', name='{}')", category, name);
    }
    if (auto const* plugin = detail::FindStaticPluginByCategory(category, name, VerMinor)) {
        if (log) {
            log->Debug("plugins", "  static plugin '{}' matched", plugin->meta.name);
        }
        return plugin->meta.name;
    }
    for (auto const& dir: PluginSearchDirs()) {
        if (log) {
            log->Debug("plugins", "  scanning {}", dir);
        }
        std::error_code ec;
        fs::directory_iterator it(dir, ec);
        if (ec) {
            continue;
        }
        vector<fs::path> files;
        for (auto const& entry: it) {
            if (entry.is_regular_file(ec)
                && entry.path().extension() == detail::PluginLibrarySuffix()) {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (auto const& file: files) {
            PluginMeta m;
            std::string err;
            if (!TryReadPluginMeta(file.string(), &m, &err)) {
                if (log) {
                    log->Debug("plugins", "  {}: {}", file.string(), err);
                }
                continue;
            }
            if (m.category != category) {
                if (log) {
                    log->Debug("plugins", "  {}: category '{}' does not match", file.string(), m.category);
                }
                continue;
            }
            if (!name.empty() && m.name != name) {
                if (log) {
                    log->Debug("plugins", "  {}: name '{}' does not match", file.string(), m.name);
                }
                continue;
            }
            if (m.arch != Arch) {
                if (log) {
                    log->Debug("plugins", "  {}: arch '{}' does not match {}", file.string(), m.arch, Arch);
                }
                continue;
            }
            if (m.minor_version != VerMinor) {
                if (log) {
                    log->Debug("plugins", "  {}: ABI minor {} does not match {}", file.string(),
                        m.minor_version, VerMinor);
                }
                continue;
            }
            if (log) {
                log->Debug("plugins", "  {}: matched plugin '{}'", file.string(), m.name);
            }
            return file.string();
        }
    }
    if (log) {
        log->Debug("plugins", "find_plugin: no match");
    }
    return {};
#endif
}
