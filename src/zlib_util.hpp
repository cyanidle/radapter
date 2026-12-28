#pragma once
#include "radapter/radapter.hpp"
#include <lz4.h>
#include <lz4hc.h>
#include <zlib.h>
#include <zstd.h>

// The wire format Qt's qCompress/qUncompress produced: 4-byte big-endian
// uncompressed size followed by a zlib stream.
namespace radapter::zcodec {

inline void WriteSize(vector<uint8_t>& out, uint32_t size) {
    out[0] = uint8_t((size >> 24) & 0xFF);
    out[1] = uint8_t((size >> 16) & 0xFF);
    out[2] = uint8_t((size >> 8) & 0xFF);
    out[3] = uint8_t(size & 0xFF);
}

inline uint32_t ReadSize(uint8_t const* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16)
         | (uint32_t(p[2]) << 8)  | uint32_t(p[3]);
}

inline Bytes Compress(string_view data, int level = -1) {
    uLong bound = compressBound(uLong(data.size()));
    vector<uint8_t> out(4 + size_t(bound));
    WriteSize(out, uint32_t(data.size()));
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
    uint32_t expected = ReadSize(in.data());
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

// An LZ4 block does not carry its uncompressed size, so it gets the same
// 4-byte big-endian size header as the zlib codec. A positive level selects
// the HC encoder (1..12); a level below -1 is the fast encoder's acceleration.
inline Bytes Lz4Compress(string_view data, int level = -1) {
    if (data.size() > size_t(LZ4_MAX_INPUT_SIZE)) {
        Raise("lz4: input too large ({} bytes)", data.size());
    }
    int srcSize = int(data.size());
    vector<uint8_t> out(4 + size_t(LZ4_compressBound(srcSize)));
    WriteSize(out, uint32_t(data.size()));
    auto* dst = reinterpret_cast<char*>(out.data() + 4);
    int dstCapacity = int(out.size() - 4);
    int got = 0;
    if (level > 0) {
        got = LZ4_compress_HC(data.data(), dst, srcSize, dstCapacity, level);
    } else if (level < -1) {
        // LZ4 clamps acceleration to LZ4_ACCELERATION_MAX (65537)
        long long acceleration = -(long long)level;
        got = LZ4_compress_fast(data.data(), dst, srcSize, dstCapacity,
                                int(acceleration > 65537 ? 65537 : acceleration));
    } else {
        got = LZ4_compress_default(data.data(), dst, srcSize, dstCapacity);
    }
    if (got <= 0) {
        Raise("lz4 compress failed: {}", got);
    }
    out.resize(4 + size_t(got));
    return Bytes(std::move(out));
}

inline Bytes Lz4Uncompress(Bytes const& in) {
    if (in.size() < 4) {
        Raise("lz4: truncated header");
    }
    uint32_t expected = ReadSize(in.data());
    if (expected > uint32_t(LZ4_MAX_INPUT_SIZE)) {
        Raise("lz4: declared size too large ({} bytes)", expected);
    }
    vector<uint8_t> out(expected ? expected : 1);
    int got = LZ4_decompress_safe(reinterpret_cast<char const*>(in.data() + 4),
                                  reinterpret_cast<char*>(out.data()),
                                  int(in.size() - 4), int(expected));
    if (got < 0) {
        Raise("lz4 decompress failed: {}", got);
    }
    if (size_t(got) != expected) {
        Raise("lz4: size mismatch (header {} bytes, decoded {})", expected, got);
    }
    out.resize(size_t(got));
    return Bytes(std::move(out));
}

}
