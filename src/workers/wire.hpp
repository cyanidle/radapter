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
// zlib or zstd compression. Stream transports (e.g. local sockets) prepend a
// length to each Encode() result; see FrameInto.
namespace radapter::wire {

enum Protocol { json, msgpack };
RAD_DESCRIBE(Protocol) {
    MEMBER("json", json);
    MEMBER("msgpack", msgpack);
}

enum Compression { zlib, zstd };
RAD_DESCRIBE(Compression) {
    MEMBER("zlib", zlib);
    MEMBER("zstd", zstd);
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
        out = (*comp == zlib ? zcodec::Compress(sv, level) : zcodec::ZstdCompress(sv, level)).bytes;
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
            payload = (*comp == zlib ? zcodec::Uncompress(Bytes(msg)) : zcodec::ZstdUncompress(Bytes(msg))).bytes;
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
    auto len = uint32_t(payload.size());
    vector<uint8_t> out;
    out.reserve(4 + payload.size());
    out.push_back(uint8_t((len >> 24) & 0xFF));
    out.push_back(uint8_t((len >> 16) & 0xFF));
    out.push_back(uint8_t((len >> 8) & 0xFF));
    out.push_back(uint8_t(len & 0xFF));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// pop every complete [len][payload] frame from `buf` (leaving any partial tail)
template<typename OnMsg, typename OnErr>
void DrainFrames(vector<uint8_t>& buf, Protocol proto, std::optional<Compression> comp, lua_State* L,
                 OnMsg&& onMsg, OnErr&& onError) {
    while (buf.size() >= 4) {
        uint32_t len = (uint32_t(buf[0]) << 24) | (uint32_t(buf[1]) << 16)
                     | (uint32_t(buf[2]) << 8)  | uint32_t(buf[3]);
        if (buf.size() < 4 + size_t(len)) break;   // wait for the rest of the frame
        vector<uint8_t> payload(buf.begin() + 4, buf.begin() + 4 + long(len));
        buf.erase(buf.begin(), buf.begin() + 4 + long(len));
        auto v = Decode(L, proto, comp, payload, onError);
        if (v) onMsg(*v);
    }
}

}
