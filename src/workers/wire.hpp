#pragma once
#include "radapter/radapter.hpp"
#include "radapter/json.hpp"
#include "builtin.hpp"
#include "../zlib_util.hpp"
#include <json_view/json_view.hpp>
#include <json_view/parse.hpp>
#include <json_view/dump.hpp>
#include <optional>

// Shared message codec for framed transports: json|msgpack payloads with optional
// zlib, zstd or lz4 compression. Stream transports (e.g. local sockets) prepend a
// length to each Encode() result; see FrameInto.
namespace radapter::wire {

enum Protocol { json, msgpack };
RAD_DESCRIBE(Protocol) {
    MEMBER("json", json);
    MEMBER("msgpack", msgpack);
}

enum Compression { zlib, zstd, lz4 };
RAD_DESCRIBE(Compression) {
    MEMBER("zlib", zlib);
    MEMBER("zstd", zstd);
    MEMBER("lz4", lz4);
}

inline Bytes Compress(Compression comp, string_view data, int level) {
    switch (comp) {
    case zlib: return zcodec::Compress(data, level);
    case zstd: return zcodec::ZstdCompress(data, level);
    case lz4: return zcodec::Lz4Compress(data, level);
    }
    Raise("unknown compression {}", int(comp));
}

inline Bytes Uncompress(Compression comp, Bytes const& in) {
    switch (comp) {
    case zlib: return zcodec::Uncompress(in);
    case zstd: return zcodec::ZstdUncompress(in);
    case lz4: return zcodec::Lz4Uncompress(in);
    }
    Raise("unknown compression {}", int(comp));
}

inline vector<uint8_t> Encode(Protocol proto, std::optional<Compression> comp, Value const& v, int level = -1) {
    vector<uint8_t> out;
    {
        jv::DefaultArena alloc;
        auto j = ToJson(v, alloc);
        membuff::StringOut<std::vector<uint8_t>> buff;
        if (proto == msgpack) {
            jv::DumpMsgPackInto(buff, j);
        } else {
            jv::DumpJsonInto(buff, j);
        }
        out = buff.Consume();
    }
    if (comp) {
        auto sv = string_view(reinterpret_cast<char const*>(out.data()), out.size());
        out = Compress(*comp, sv, level).bytes;
    }
    return out;
}

// decode one payload; on failure calls onError(msg) and returns nullopt
template<typename OnErr>
std::optional<Value> Decode(lua_State* L, Protocol proto, std::optional<Compression> comp,
                            vector<uint8_t> const& msg, OnErr&& onError) {
    jv::DefaultArena alloc;
    try {
        if (msg.empty()) Raise("empty payload");
        auto payload = msg;
        if (comp) {
            payload = Uncompress(*comp, Bytes(msg)).bytes;
            if (payload.empty()) Raise("could not uncompress");
        }
        auto sv = string_view(reinterpret_cast<char const*>(payload.data()), payload.size());
        jv::JsonView recv;
        if (proto == msgpack) {
            auto res = jv::ParseMsgPackInPlace(sv, alloc);
            if (res.consumed != sv.size()) Raise("not whole msgpack consumed");
            recv = res.result;
        } else {
            recv = jv::ParseJsonInPlace(reinterpret_cast<char*>(payload.data()), payload.size(), alloc);
        }
        return FromJson(L, recv);
    } catch (std::exception& e) {
        onError(string_view(e.what()));
        return std::nullopt;
    }
}

// length-prefixed framing for byte streams: 4-byte big-endian length + payload
inline vector<uint8_t> Frame(Protocol proto, std::optional<Compression> comp, Value const& v, int level = -1) {
    auto payload = Encode(proto, comp, v, level);
    vector<uint8_t> out;
    out.reserve(4 + payload.size());
    out.resize(4);
    zcodec::WriteSize(out, uint32_t(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// pop every complete [len][payload] frame from `buf` (leaving any partial tail)
template<typename OnMsg, typename OnErr>
void DrainFrames(vector<uint8_t>& buf, Protocol proto, std::optional<Compression> comp, lua_State* L,
                 OnMsg&& onMsg, OnErr&& onError) {
    while (buf.size() >= 4) {
        uint32_t len = zcodec::ReadSize(buf.data());
        if (buf.size() < 4 + size_t(len)) break;   // wait for the rest of the frame
        vector<uint8_t> payload(buf.begin() + 4, buf.begin() + 4 + long(len));
        buf.erase(buf.begin(), buf.begin() + 4 + long(len));
        auto v = Decode(L, proto, comp, payload, onError);
        if (v) onMsg(*v);
    }
}

}
