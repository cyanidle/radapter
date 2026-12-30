#include "radapter/plugin_meta.hpp"
#include "radapter/logs.hpp"
#include "radapter/radapter.hpp"
#include "radapter/utils.hpp"
#include "plugin/static_plugins.hpp"
#include "json_view/parse.hpp"
#include "pretty.hpp"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fmt/format.h>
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

namespace radapter {

namespace {

template<typename... Args>
void logDebug(PluginLog const& log, fmt::format_string<Args...> fmt, Args&&... args)
{
    if (log) {
        log(debug, fmt::format(fmt, std::forward<Args>(args)...));
    }
}

}

}

radapter::PluginLog radapter::PluginLogToInstance(Instance* inst)
{
    if (!inst) {
        return {};
    }
    return [inst](LogLevel level, std::string_view message) {
        inst->Log(level, "plugins", "{}", fmt::make_format_args(message));
    };
}

radapter::PluginLog radapter::PluginLogToStderr(LogLevel level)
{
    return [level](LogLevel messageLevel, std::string_view message) {
        if (messageLevel < level) {
            return;
        }
        PrintLogLine(messageLevel, "plugins", message, DefaultLogCategoryWidth);
    };
}

std::vector<std::string> radapter::FindPlugins(PluginLog const& log, std::string_view category,
                                               std::string_view name)
{
    logDebug(log, "find_plugins(category='{}', name='{}')", category, name);
    std::vector<std::string> found;
    for (auto const* plugin: detail::FindStaticPluginsByCategory(category, name, VerMinor)) {
        logDebug(log, "  static plugin '{}' matched", plugin->meta.name);
        found.push_back(plugin->meta.name);
    }
#if defined(RADAPTER_STATIC) && !defined(RADAPTER_MUSL)
    if (found.empty()) {
        logDebug(log, "find_plugins: no static plugin matches");
    }
    return found;
#else
    namespace fs = std::filesystem;
    for (auto const& dir: PluginSearchDirs()) {
        logDebug(log, "  scanning {}", dir);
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
        // later names first: a versioned variant (radapter_qt6) is tried before
        // the older one (radapter_qt5)
        std::sort(files.begin(), files.end(), [](fs::path const& a, fs::path const& b) {
            return a.filename().string() > b.filename().string();
        });
        for (auto const& file: files) {
            PluginMeta m;
            std::string err;
            if (!TryReadPluginMeta(file.string(), &m, &err)) {
                logDebug(log, "  {}: {}", file.string(), err);
                continue;
            }
            if (m.category != category) {
                logDebug(log, "  {}: category '{}' does not match", file.string(), m.category);
                continue;
            }
            if (!name.empty() && m.name != name) {
                logDebug(log, "  {}: name '{}' does not match", file.string(), m.name);
                continue;
            }
            if (m.arch != Arch) {
                logDebug(log, "  {}: arch '{}' does not match {}", file.string(), m.arch, Arch);
                continue;
            }
            if (m.minor_version != VerMinor) {
                logDebug(log, "  {}: ABI minor {} does not match {}", file.string(),
                    m.minor_version, VerMinor);
                continue;
            }
            logDebug(log, "  {}: matched plugin '{}'", file.string(), m.name);
            found.push_back(file.string());
        }
    }
    if (found.empty()) {
        logDebug(log, "find_plugins: no match");
    }
    return found;
#endif
}

std::string radapter::FindPlugin(PluginLog const& log, std::string_view category,
                                 std::string_view name)
{
    auto found = FindPlugins(log, category, name);
    if (found.empty()) {
        return {};
    }
    return std::move(found.front());
}
