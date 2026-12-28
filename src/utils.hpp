#pragma once
#include "radapter/common.hpp"
#include <cerrno>
#include <cstdio>

namespace radapter::detail {
inline bool IsWouldBlock(int err) {
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
    return err == EAGAIN || err == EWOULDBLOCK;
#else
    return err == EAGAIN;
#endif
}

inline bool ReadWholeFile(std::string const& path, std::string& out) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        return false;
    }
    out.clear();
    char buf[64 * 1024];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), file)) > 0) {
        out.append(buf, n);
    }
    bool ok = !std::ferror(file);
    std::fclose(file);
    return ok;
}
}

[[maybe_unused]]
static long tryInt(std::string_view part) {
    long res = 0;
    auto sz = part.size();
    if (sz < 3 || part[0] != '[' || part[sz-1] != ']') return -1;
    part = part.substr(1, sz - 2);
    for (auto ch: part) {
        if ('0' <= ch && ch <= '9') {
            res = res * 10 + (ch - '0'); //check for overflow?
        } else {
            return -1;
        }
    }
    return res;
}
