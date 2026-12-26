#pragma once
#include "radapter/radapter.hpp"
#include <zlib.h>
#include <zstd.h>

// The wire format Qt's qCompress/qUncompress produced: 4-byte big-endian
// uncompressed size followed by a zlib stream.
namespace radapter::zcodec {

inline Bytes Compress(string_view data, int level = -1) {
    uLong bound = compressBound(uLong(data.size()));
    vector<uint8_t> out(4 + size_t(bound));
    auto size = uint32_t(data.size());
    out[0] = uint8_t((size >> 24) & 0xFF);
    out[1] = uint8_t((size >> 16) & 0xFF);
    out[2] = uint8_t((size >> 8) & 0xFF);
    out[3] = uint8_t(size & 0xFF);
    uLongf destLen = bound;
    int rc = compress2(out.data() + 4, &destLen,
                       reinterpret_cast<Bytef const*>(data.data()), uLong(data.size()), level);
    if (rc != Z_OK) {
        Raise("zlib compress failed: {}", rc);
    }
    out.resize(4 + size_t(destLen));
    return Bytes(std::move(out));
}

inline Bytes Uncompress(Bytes const& in) {
    if (in.size() < 4) {
        Raise("zlib: truncated header");
    }
    uint32_t expected = (uint32_t(in[0]) << 24) | (uint32_t(in[1]) << 16)
                      | (uint32_t(in[2]) << 8)  | uint32_t(in[3]);
    vector<uint8_t> out(expected);
    uLongf destLen = expected;
    int rc = uncompress(out.data(), &destLen, in.data() + 4, uLong(in.size() - 4));
    if (rc != Z_OK) {
        Raise("zlib decompress failed: {}", rc);
    }
    out.resize(size_t(destLen));
    return Bytes(std::move(out));
}

inline Bytes ZstdCompress(string_view data, int level = -1) {
    vector<uint8_t> out(ZSTD_compressBound(data.size()));
    int lvl = level < 0 ? ZSTD_CLEVEL_DEFAULT : level;
    size_t got = ZSTD_compress(out.data(), out.size(), data.data(), data.size(), lvl);
    if (ZSTD_isError(got)) {
        Raise("zstd compress failed: {}", ZSTD_getErrorName(got));
    }
    out.resize(got);
    return Bytes(std::move(out));
}

// Only frames that declare their content size (ZstdCompress always does); a
// streamed frame without one is rejected rather than decoded incrementally.
inline Bytes ZstdUncompress(Bytes const& in) {
    unsigned long long expected = ZSTD_getFrameContentSize(in.data(), in.size());
    if (expected == ZSTD_CONTENTSIZE_ERROR) {
        Raise("zstd: invalid frame");
    }
    if (expected == ZSTD_CONTENTSIZE_UNKNOWN) {
        Raise("zstd: frame has no content size");
    }
    vector<uint8_t> out(static_cast<size_t>(expected));
    size_t got = ZSTD_decompress(out.data(), out.size(), in.data(), in.size());
    if (ZSTD_isError(got)) {
        Raise("zstd decompress failed: {}", ZSTD_getErrorName(got));
    }
    out.resize(got);
    return Bytes(std::move(out));
}

}
