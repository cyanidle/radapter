#include "utils.hpp"
#include "radapter/radapter.hpp"
#include "radapter/utils.hpp"
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <cstdlib>
#include <fstream>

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

namespace {

string trimView(string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return string(s);
}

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

vector<string> configuredPluginDirs(string const& exeDir)
{
    vector<string> dirs;
    // qt.conf next to the executable: [Paths] Plugins=<dir>
    std::ifstream conf(fs::path(exeDir) / "qt.conf");
    string line;
    while (std::getline(conf, line)) {
        auto eq = line.find('=');
        if (eq == string::npos) continue;
        if (trimView(string_view(line).substr(0, eq)) != "Plugins") continue;
        auto val = trimView(string_view(line).substr(eq + 1));
        if (val.empty()) continue;
        fs::path p(val);
        if (p.is_relative()) {
            p = fs::path(exeDir) / p;
        }
        dirs.push_back(p.lexically_normal().string());
    }
    if (auto* env = std::getenv("QT_PLUGIN_PATH")) {
        string_view all = env;
#ifdef _WIN32
        constexpr string_view separators = ";";
#else
        constexpr string_view separators = ":";
#endif
        size_t pos = 0;
        while (pos <= all.size()) {
            auto sep = all.find_first_of(separators, pos);
            auto part = all.substr(pos, sep == string_view::npos ? string_view::npos : sep - pos);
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
    vector<string> dirs = configuredPluginDirs(exeDir);
    dirs.push_back("/usr/lib/radapter/plugins");
    dirs.push_back(exeDir);
    dirs.push_back((fs::path(exeDir) / "plugins").string());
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
