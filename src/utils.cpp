#include "utils.hpp"
#include "radapter/radapter.hpp"
#include "radapter/utils.hpp"
#include "embed/embedded.hpp"
#include "lua.hpp"
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <cctype>
#include <cstdlib>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

using namespace radapter;

Value radapter::BuildCliArgs(lua_State* L, vector<string> const& tokens)
{
    auto args = Value::Map(L);
    for (auto const& token: tokens) {
        auto eq = token.find('=');
        bool named = eq != string::npos && eq > 0;
        for (size_t i = 0; named && i < eq; ++i) {
            auto c = token[i];
            named = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                || c == '_' || c == '-';
        }
        if (named) {
            args.Set(string_view(token.data(), eq),
                     Value::From(L, string_view(token.data() + eq + 1, token.size() - eq - 1)));
        } else {
            args.Append(Value::From(L, string_view(token)));
        }
    }
    return args;
}

string radapter::RandomUuid() {
    static thread_local boost::uuids::random_generator gen;
    return boost::uuids::to_string(gen());
}

string radapter::Definitions() {
    return string(embedded::Find("definitions.lua"));
}

namespace {

bool looksLikeUrl(string_view s)
{
    if (s.size() < 2 || !std::isalpha(static_cast<unsigned char>(s[0]))) {
        return false;
    }
    for (size_t i = 1; i < s.size(); ++i) {
        char c = s[i];
        if (c == ':') {
            return i >= 2;
        }
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '+' && c != '-' && c != '.') {
            return false;
        }
    }
    return false;
}

}

bool radapter::IsUrl(string const& value)
{
    return looksLikeUrl(value);
}

string radapter::ResolveScriptPath(string const& scriptSource, string const& path)
{
    if (scriptSource.empty() || path.empty()) {
        return path;
    }
    if (fs::u8path(path).is_absolute() || IsUrl(path)) {
        return path;
    }
    if (IsUrl(scriptSource)) {
        return Url::Resolve(Url(scriptSource), path).String();
    }
    auto script = fs::u8path(scriptSource);
    return (script.parent_path() / fs::u8path(path)).lexically_normal().u8string();
}

namespace {

string exeDirPath() {
#ifdef _WIN32
    char buf[MAX_PATH * 4];
    auto n = GetModuleFileNameA(nullptr, buf, sizeof(buf));
    if (n == 0) return ".";
    return fs::path(string(buf, n)).parent_path().string();
#else
    std::error_code ec;
    auto p = fs::read_symlink("/proc/self/exe", ec);
    if (ec) return ".";
    return p.parent_path().string();
#endif
}

vector<string> envPluginDirs()
{
    vector<string> dirs;
    if (auto* dir = std::getenv("RADAPTER_PLUGIN_DIR"); dir && *dir) {
        dirs.push_back(dir);
    }
    if (auto* all = std::getenv("RADAPTER_PLUGIN_DIRS")) {
        string_view list = all;
        size_t pos = 0;
        while (pos <= list.size()) {
            auto sep = list.find(';', pos);
            auto part = list.substr(pos, sep == string_view::npos ? string_view::npos : sep - pos);
            if (!part.empty()) {
                dirs.push_back(string(part));
            }
            if (sep == string_view::npos) break;
            pos = sep + 1;
        }
    }
    return dirs;
}

}

vector<string> radapter::PluginSearchDirs() {
    auto exeDir = exeDirPath();
    vector<string> dirs = envPluginDirs();
    dirs.push_back(exeDir);
    dirs.push_back((fs::path(exeDir) / "plugins").string());
    dirs.push_back("/usr/lib/radapter/plugins");
    return dirs;
}

static void flattenValue(FlatValue& out, Value const& input, string& path)
{
    if (input.IsMap()) {
        for (auto const& [key, val]: input.Fields()) {
            auto was = path.size();
            path += key;
            path += ':';
            flattenValue(out, val, path);
            path.resize(was);
        }
    } else if (input.IsList()) {
        auto items = input.Items();
        for (size_t i = 0; i < items.size(); ++i) {
            auto was = path.size();
            path += '[' + std::to_string(i) + "]:";
            flattenValue(out, items[i], path);
            path.resize(was);
        }
    } else {
        if (!path.empty() && path.back() == ':') {
            path.pop_back();
        }
        out.push_back({path, input});
    }
}

void radapter::Flatten(FlatValue &out, Value const &input)
{
    string path;
    flattenValue(out, input, path);
}

static void setListItem(Value const& table, int64_t index1, Value const& v)
{
    auto* L = table.Lua();
    if (!L || !lua_checkstack(L, 2)) {
        Raise("Unflatten: no Lua stack space");
    }
    table.Push(L);
    v.Push(L);
    compat::rawseti(L, -2, lua_Integer(index1));
    lua_pop(L, 1);
}

void radapter::Unflatten(Value &out, FlatValue const &flat)
{
    lua_State* L = out.Lua();
    if (!L && !flat.empty()) {
        L = flat.front().value.Lua();
    }
    if (!L) {
        return;
    }
    if (!out.IsTable()) {
        out = Value::Map(L);
    }
    for (auto const& [flatKey, value]: flat) {
        string_view key = flatKey;
        if (key.empty()) {
            continue;
        }
        if (key[0] == ':') {
            key = key.substr(1);
        }
        Value level = out;
        size_t pos = 0;
        for (;;) {
            auto split = key.find(':', pos);
            auto part = key.substr(pos, split == string_view::npos ? key.size() - pos : split - pos);
            auto idx = tryInt(part);
            if (idx >= 0 && idx <= (std::numeric_limits<int>::max)()) {
                if (split == string_view::npos) {
                    setListItem(level, idx + 1, value);
                } else {
                    Value child = level.At(idx + 1);
                    if (!child.IsTable()) {
                        child = Value::Map(L);
                        setListItem(level, idx + 1, child);
                    }
                    level = child;
                }
            } else {
                string sub(part);
                if (split == string_view::npos) {
                    level.Set(sub, value);
                } else {
                    Value child = level.Get(sub);
                    if (!child.IsTable()) {
                        child = Value::Map(L);
                        level.Set(sub, child);
                    }
                    level = child;
                }
            }
            if (split == string_view::npos) {
                break;
            }
            pos = split + 1;
        }
    }
}

static bool sameValue(Value const& a, Value const& b)
{
    auto type = a.GetType();
    if (type != b.GetType()) {
        return false;
    }
    switch (type) {
    case Value::Type::Nil:
        return true;
    case Value::Type::Table: {
        if (a.IsList() != b.IsList()) {
            return false;
        }
        if (a.IsList()) {
            auto ai = a.Items();
            auto bi = b.Items();
            if (ai.size() != bi.size()) {
                return false;
            }
            for (size_t i = 0; i < ai.size(); ++i) {
                if (!sameValue(ai[i], bi[i])) {
                    return false;
                }
            }
            return true;
        }
        auto af = a.Fields();
        auto bf = b.Fields();
        if (af.size() != bf.size()) {
            return false;
        }
        for (size_t i = 0; i < af.size(); ++i) {
            if (af[i].first != bf[i].first || !sameValue(af[i].second, bf[i].second)) {
                return false;
            }
        }
        return true;
    }
    case Value::Type::Bytes:
        return a.get<Bytes>() == b.get<Bytes>();
    default:
        return a == b;
    }
}

static size_t mergeValuePatch(Value& out, Value const& patch, Value* diff)
{
    auto* L = patch.Lua();
    if (patch.IsMap()) {
        if (!out.IsMap()) {
            out = Value::Map(L);
        }
        size_t result = 0;
        Value diffMap;
        if (diff) {
            diffMap = Value::Map(L);
        }
        for (auto const& [key, pv]: patch.Fields()) {
            if (pv.IsMap()) {
                Value sub = out.Get(key);
                if (!sub.IsMap()) {
                    sub = Value::Map(L);
                    out.Set(key, sub);
                }
                Value subDiff;
                auto n = mergeValuePatch(sub, pv, diff ? &subDiff : nullptr);
                if (n) {
                    result += n;
                    if (diff) {
                        diffMap.Set(key, subDiff);
                    }
                }
            } else {
                Value cur = out.Get(key);
                if (!sameValue(cur, pv)) {
                    out.Set(key, pv);
                    if (diff) {
                        diffMap.Set(key, pv);
                    }
                    result++;
                }
            }
        }
        if (diff) {
            *diff = diffMap;
        }
        return result;
    }
    if (!sameValue(out, patch)) {
        out = patch;
        if (diff) {
            *diff = patch;
        }
        return 1;
    }
    return 0;
}

size_t radapter::MergePatch(Value &out, Value const &patch, Value *diff)
{
    return mergeValuePatch(out, patch, diff);
}
