#include "embedded.hpp"
#include "embedded_format.hpp"
#include "radapter/logs.hpp"
#include <cstring>
#include <map>
#include <mutex>
#include <zstd.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
extern "C" char const radapter_embed_begin[];
extern "C" char const radapter_embed_end[];
#endif

namespace radapter::embedded {

namespace {

struct Blob {
    char const* data = nullptr;
    size_t size = 0;
};

Blob const& blob()
{
    static Blob const b = []{
        Blob out;
#ifdef _WIN32
        HMODULE mod = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&blob), &mod)) {
            Raise("embedded: cannot locate the module holding the bundle");
        }
        auto res = FindResourceA(mod, "RADAPTER_EMBED", RT_RCDATA);
        if (!res) {
            Raise("embedded: resource RADAPTER_EMBED is missing");
        }
        out.size = SizeofResource(mod, res);
        auto* handle = LoadResource(mod, res);
        out.data = static_cast<char const*>(LockResource(handle));
        if (!out.data) {
            Raise("embedded: resource RADAPTER_EMBED is unreadable");
        }
#else
        out.data = radapter_embed_begin;
        out.size = size_t(radapter_embed_end - radapter_embed_begin);
#endif
        if (out.size < embed_format::HeaderSize) {
            Raise("embedded: bundle is truncated ({} bytes)", out.size);
        }
        return out;
    }();
    return b;
}

uint32_t rd32(char const* p)
{
    uint32_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

struct Entry {
    string_view name;
    uint32_t dataOff = 0;
    uint32_t compSize = 0;
    uint32_t rawSize = 0;
};

size_t entryCount()
{
    auto const& b = blob();
    if (rd32(b.data) != embed_format::Magic) {
        Raise("embedded: bad bundle magic");
    }
    if (rd32(b.data + 4) != embed_format::Version) {
        Raise("embedded: unsupported bundle version {}", rd32(b.data + 4));
    }
    return rd32(b.data + 8);
}

Entry entryAt(size_t i)
{
    auto const& b = blob();
    auto nameBase = embed_format::HeaderSize + entryCount() * embed_format::EntrySize;
    auto const* base = b.data + embed_format::HeaderSize + i * embed_format::EntrySize;
    Entry e;
    auto nameOff = rd32(base);
    auto nameLen = rd32(base + 4);
    e.name = string_view(b.data + nameBase + nameOff, nameLen);
    e.dataOff = rd32(base + 8);
    e.compSize = rd32(base + 12);
    e.rawSize = rd32(base + 16);
    if (nameBase + size_t(nameOff) + nameLen > b.size || size_t(e.dataOff) + e.compSize > b.size) {
        Raise("embedded: corrupt bundle entry");
    }
    return e;
}

std::mutex cacheMx;
std::map<string, string> cache;

}

string_view Find(string_view name)
{
    std::lock_guard lk(cacheMx);
    if (auto it = cache.find(string(name)); it != cache.end()) {
        return it->second;
    }
    for (size_t i = 0, n = entryCount(); i < n; ++i) {
        auto e = entryAt(i);
        if (e.name != name) {
            continue;
        }
        string out(e.rawSize, '\0');
        auto got = ZSTD_decompress(out.data(), out.size(), blob().data + e.dataOff, e.compSize);
        if (ZSTD_isError(got) || got != e.rawSize) {
            Raise("embedded: could not unpack '{}': {}", name, ZSTD_getErrorName(got));
        }
        return cache.emplace(string(name), std::move(out)).first->second;
    }
    Raise("embedded: resource '{}' was not found", name);
}

vector<string> Names()
{
    vector<string> out;
    for (size_t i = 0, n = entryCount(); i < n; ++i) {
        out.emplace_back(entryAt(i).name);
    }
    return out;
}

}
