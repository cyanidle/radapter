#include "utils.hpp"
#include "radapter/radapter.hpp"
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

using namespace radapter;

string radapter::detail::RandomUuid() {
    static thread_local boost::uuids::random_generator gen;
    return boost::uuids::to_string(gen());
}

static void flatten(
    FlatMap& out,
    QVariant const& input,
    string& path)
{
    switch (input.metaType().id()) {
    case QMetaType::QVariantMap: {
        auto& m = *static_cast<const QVariantMap*>(input.constData());
        for (auto it = m.keyValueBegin(); it != m.keyValueEnd(); ++it) {
            auto part = it->first.toStdString() + ':';
            path += part;
            flatten(out, it->second, path);
            path.resize(path.size() - part.size() + 1);
        }
        break;
    }
    case QMetaType::QVariantList: {
        auto& l = *static_cast<const QVariantList*>(input.constData());
        unsigned idx = 0;
        for (auto& v: l) {
            auto part = '[' + std::to_string(idx++) + "]:";
            path += part;
            flatten(out, v, path);
            path.resize(path.size() - part.size() + 1);
        }
        break;
    }
    default: {
        if (path.size()) {
            path.pop_back();
        }
        out.push_back({path, input});
    }
    }
}

void radapter::Flatten(FlatMap &out, const QVariant &input)
{
    string path;
    flatten(out, input, path);
}

template<typename Fn>
static void walkParts(string_view key, Fn&& f) {
    if (key.empty()) {
        return;
    }
    if (key[0] == ':') {
        key = key.substr(1);
    }
    size_t pos = 0;
    size_t split = 0;
    while((split = key.find_first_of(':', pos)) != string_view::npos) {
        f(key.substr(pos, split - pos), false);
        pos = split + 1;
    }
    f(key.substr(pos, split - pos), true);
}

void radapter::Unflatten(QVariant &out, const FlatMap &flat)
{
    for (auto it: flat) {
        QVariant* level = &out;
        walkParts(it.key, [&](string_view subkey, bool last){
            auto idx = tryInt(subkey);
            if (idx < 0 || idx > (std::numeric_limits<int>::max)()) {
                auto q = QString::fromUtf8(subkey.data(), int(subkey.size()));
                if (level->metaType().id() != QMetaType::QVariantMap) {
                    *level = QVariantMap{};
                }
                QVariantMap& out = *static_cast<QVariantMap*>(level->data());
                if (last) {
                    out[q] = it.value;
                } else {
                    level = &out[q];
                }
            } else {
                if (level->metaType().id() != QMetaType::QVariantList) {
                    *level = QVariantList{};
                }
                QVariantList& out = *static_cast<QVariantList*>(level->data());
                while (out.size() <= idx) {
                    out.push_back(QVariant{});
                }
                if (last) {
                    out[int(idx)] = it.value;
                } else {
                    level = &out[int(idx)];
                }
            }
        });
    }
}

size_t radapter::MergePatch(QVariant& out, QVariant const& _patch, QVariant *diff) {
    // if _patch is an alias to 'out&' or anything inside out (if not - its ok bc of COW)
    size_t result = 0;
    auto patch = _patch;
    if (patch.metaType().id() == QMetaType::QVariantMap) {
        if (out.metaType().id() != QMetaType::QVariantMap) {
            out = QVariantMap{};
        }
        QVariantMap& outMap = *static_cast<QVariantMap*>(out.data());
        QVariantMap const& inMap = *static_cast<const QVariantMap*>(_patch.data());
        QVariantMap* diffMap = nullptr;
        if (diff) {
            if (diff->metaType().id() != QMetaType::QVariantMap) *diff = QVariantMap{};
            diffMap = static_cast<QVariantMap*>(diff->data());
        }
        for (auto it = inMap.constKeyValueBegin(); it != inMap.keyValueEnd(); ++it) {
            auto* diffValue = diffMap ? &(*diffMap)[it->first] : nullptr;
            if (!it->second.isValid()) {
                if (auto p = outMap.find(it->first); p != outMap.end()) {
                    outMap.erase(p);
                    if (diffValue) *diffValue = QVariant{};
                }
            } else if (auto p = outMap.find(it->first); p != outMap.end()) {
                result += MergePatch(*p, it->second, diffValue);
            } else {
                result += MergePatch(outMap[it->first], it->second, diffValue);
            }
        }
    } else {
        if (out != _patch) {
            out = _patch;
            if (diff) *diff = _patch;
            result++;
        }
    }
    return result;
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
    lua_rawseti(L, -2, lua_Integer(index1));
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
