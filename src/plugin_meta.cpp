#include "radapter/plugin_meta.hpp"
#include "radapter/logs.hpp"
#include "radapter/utils.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {

bool stringFieldOk(char const* s, size_t cap) {
    auto nul = std::find(s, s + cap, '\0');
    if (nul == s || nul == s + cap) {
        return false;
    }
    for (auto p = s; p != nul; ++p) {
        auto c = static_cast<unsigned char>(*p);
        if (c < 0x20 || c >= 0x7f) {
            return false;
        }
    }
    return true;
}

}

bool radapter::PluginMetaValid(PluginMeta const& m)
{
    if (std::memcmp(m.magic, PluginMetaMagic, sizeof(m.magic)) != 0) {
        return false;
    }
    if (m.format != PluginMetaFormat) {
        return false;
    }
    if (m.checksum != PluginMetaChecksum(m)) {
        return false;
    }
    return stringFieldOk(m.name, sizeof(m.name)) && stringFieldOk(m.type, sizeof(m.type));
}

bool radapter::TryReadPluginMeta(std::string const& path, PluginMeta* out, std::string* error)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error) {
            *error = "cannot open " + path;
        }
        return false;
    }
    std::string data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string_view magic(PluginMetaMagic, sizeof(PluginMetaMagic));
    size_t pos = 0;
    while ((pos = data.find(magic, pos)) != std::string::npos) {
        if (pos + sizeof(PluginMeta) <= data.size()) {
            PluginMeta m;
            std::memcpy(&m, data.data() + pos, sizeof(m));
            if (PluginMetaValid(m)) {
                if (out) {
                    *out = m;
                }
                return true;
            }
        }
        pos += 1;
    }
    if (error) {
        *error = "no valid radapter plugin metadata in " + path;
    }
    return false;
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

std::string radapter::FindPlugin(std::string_view type, std::string_view name)
{
    namespace fs = std::filesystem;
    for (auto const& dir: PluginSearchDirs()) {
        std::error_code ec;
        fs::directory_iterator it(dir, ec);
        if (ec) {
            continue;
        }
        vector<fs::path> files;
        for (auto const& entry: it) {
            if (entry.is_regular_file(ec)) {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (auto const& file: files) {
            PluginMeta m;
            if (!TryReadPluginMeta(file.string(), &m)) {
                continue;
            }
            if (m.type != type) {
                continue;
            }
            if (!name.empty() && m.name != name) {
                continue;
            }
            if (m.minor_version != uint32_t(VerMinor)) {
                continue;
            }
            return file.string();
        }
    }
    return {};
}
