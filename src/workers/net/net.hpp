#pragma once
#include "radapter/radapter.hpp"
#include "radapter/loop.hpp"
#include "radapter/worker.hpp"
#include "../wire.hpp"
#include <uv.h>
#include <utility>
#include <vector>

namespace radapter::net {

struct NetConfig : WorkerConfig {
    WithDefault<wire::Protocol> protocol = wire::json;
    std::optional<wire::Compression> compression;
};
RAD_DESCRIBE(NetConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(protocol);
    RAD_MEMBER(compression);
}

struct ServerConfig : NetConfig {
    WithDefault<string> host = "0.0.0.0";
    WithDefault<unsigned> port = 0u;
    WithDefault<bool> per_client = false;
};
RAD_DESCRIBE(ServerConfig) {
    PARENT(NetConfig);
    RAD_MEMBER(host);
    RAD_MEMBER(port);
    RAD_MEMBER(per_client);
}

struct ClientConfig : NetConfig {
    string host;
    unsigned port = 0;
};
RAD_DESCRIBE(ClientConfig) {
    PARENT(NetConfig);
    RAD_MEMBER(host);
    RAD_MEMBER(port);
}

struct TcpClientConfig : ClientConfig {
    WithDefault<unsigned> reconnect_timeout = 300u;
};
RAD_DESCRIBE(TcpClientConfig) {
    PARENT(ClientConfig);
    RAD_MEMBER(reconnect_timeout);
}

struct SockAddr {
    sockaddr_storage ss{};
    int len = 0;

    sockaddr* sa() { return reinterpret_cast<sockaddr*>(&ss); }
    sockaddr const* sa() const { return reinterpret_cast<sockaddr const*>(&ss); }
};

inline unsigned AddrPort(sockaddr const* sa) {
    if (sa->sa_family == AF_INET) {
        return ntohs(reinterpret_cast<sockaddr_in const*>(sa)->sin_port);
    }
    if (sa->sa_family == AF_INET6) {
        return ntohs(reinterpret_cast<sockaddr_in6 const*>(sa)->sin6_port);
    }
    return 0;
}

inline int AddrLen(sockaddr const* sa) {
    if (sa->sa_family == AF_INET6) {
        return sizeof(sockaddr_in6);
    }
    return sizeof(sockaddr_in);
}

string FormatAddr(sockaddr const* sa);

// parks the calling fiber on getaddrinfo's answer, so a constructor resolves synchronously
vector<SockAddr> Resolve(Loop* loop, string const& host, unsigned port, int socktype, bool passive, string* error);

struct ReadBuf {
    vector<uint8_t> buf;
    char raw[65536]{};

    uv_buf_t Span() { return uv_buf_init(raw, sizeof(raw)); }
    void Push(char const* data, size_t size) { buf.insert(buf.end(), data, data + size); }
};

template<typename OnMsg, typename OnErr>
void DrainFramed(ReadBuf& rb, NetConfig const& cfg, lua_State* L, OnMsg&& onMsg, OnErr&& onErr) {
    wire::DrainFrames(rb.buf, cfg.protocol.value, cfg.compression, L,
                      std::forward<OnMsg>(onMsg), std::forward<OnErr>(onErr));
}

inline Value Keyed(Instance* inst, string const& id, Value const& v) {
    auto wrapped = Value::Map(inst->_L);
    wrapped.Set(id, v);
    return wrapped;
}

template<typename Known, typename Send>
bool SendTargeted(Value const& raw, Known&& known, Send&& send) {
    if (!raw.IsMap()) {
        return false;
    }
    bool targeted = false;
    for (auto& [key, val]: raw.Fields()) {
        if (known(key)) {
            targeted = true;
            send(key, val);
        }
    }
    return targeted;
}

void RegisterTcp(Instance* inst);
void RegisterUdp(Instance* inst);

}
