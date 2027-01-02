#include "net.hpp"
#include "builtin.hpp"
#include "../../uv.hpp"
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>

namespace radapter::net {

struct UdpServerConfig : ServerConfig {
    WithDefault<unsigned> peer_timeout = 60000u;
};
RAD_DESCRIBE(UdpServerConfig) {
    PARENT(ServerConfig);
    RAD_MEMBER(peer_timeout);
}

class UdpServer : public Worker {
    struct State {
        UdpServer* self = nullptr;
        Loop* loop = nullptr;
        Loop::Id sweep = 0;
        char rbuf[65536]{};
    };
    using Handle = uv::Handle<uv_udp_t, State>;

    struct Peer {
        sockaddr_storage ss{};
        int len = 0;
        uint64_t seen = 0;
    };

    struct SendReq {
        uv_udp_send_t req{};
        std::shared_ptr<vector<uint8_t>> data;
        std::shared_ptr<State> state;
    };

    UdpServerConfig config;
    std::shared_ptr<State> state;
    Handle* listener = nullptr;
    std::map<string, Peer> peers;

    static void onSend(uv_udp_send_t* req, int status) {
        auto* w = static_cast<SendReq*>(req->data);
        if (status < 0 && w->state->self) {
            w->state->self->Warn("send error: {}", uv_strerror(status));
        }
        delete w;
    }

    static void alloc(uv_handle_t* h, size_t, uv_buf_t* buf) {
        auto* st = Handle::From(reinterpret_cast<uv_udp_t*>(h))->owner.get();
        buf->base = st->rbuf;
        buf->len = sizeof(st->rbuf);
    }

    static void onRecv(uv_udp_t* h, ssize_t nread, const uv_buf_t* buf, const sockaddr* addr, unsigned) {
        auto st = Handle::From(h)->owner;
        auto* self = st->self;
        if (!self) {
            return;
        }
        if (nread < 0) {
            self->Warn("receive error: {}", uv_strerror(int(nread)));
            return;
        }
        if (!addr || nread == 0) {
            return;
        }
        self->onDatagram(string(buf->base, size_t(nread)), addr);
    }

    void onDatagram(string const& data, sockaddr const* addr) {
        vector<uint8_t> payload(data.begin(), data.end());
        auto v = wire::Decode(_Inst->_L, config.protocol.value, config.compression, payload,
            [this](string_view e) { Error("receive parse error: {}", e); });
        if (!v) {
            return;
        }
        auto id = FormatAddr(addr);
        auto now = Loop::NowMs();
        auto it = peers.find(id);
        if (it == peers.end()) {
            Peer p;
            p.len = AddrLen(addr);
            std::memcpy(&p.ss, addr, size_t(p.len));
            p.seen = now;
            it = peers.emplace(id, p).first;
            Info("peer {} joined", id);
            SendEventField("connected", Value::From(_Inst->_L, id));
        } else {
            it->second.seen = now;
        }
        if (config.per_client.value) {
            SendMsg(Keyed(_Inst, id, *v));
        } else {
            SendMsg(*v);
        }
    }

    void sweepPeers() {
        auto now = Loop::NowMs();
        auto timeout = uint64_t(config.peer_timeout.value);
        for (auto it = peers.begin(); it != peers.end();) {
            if (now - it->second.seen > timeout) {
                auto id = it->first;
                it = peers.erase(it);
                Info("peer {} timed out", id);
                SendEventField("disconnected", Value::From(_Inst->_L, id));
            } else {
                ++it;
            }
        }
    }

    void sendTo(vector<uint8_t> const& payload, sockaddr const* dest) {
        if (!listener) {
            return;
        }
        auto* w = new SendReq;
        w->data = std::make_shared<vector<uint8_t>>(payload);
        w->state = state;
        w->req.data = w;
        uv_buf_t b = uv_buf_init(reinterpret_cast<char*>(w->data->data()), unsigned(w->data->size()));
        int rc = uv_udp_send(&w->req, listener->get(), &b, 1, dest, &onSend);
        if (rc < 0) {
            Warn("send error: {}", uv_strerror(rc));
            delete w;
        }
    }

    unsigned listenPort() const {
        if (!listener) {
            return 0;
        }
        sockaddr_storage ss{};
        int len = sizeof(ss);
        if (uv_udp_getsockname(listener->get(), reinterpret_cast<sockaddr*>(&ss), &len) < 0) {
            return 0;
        }
        return AddrPort(reinterpret_cast<sockaddr*>(&ss));
    }

    void close() {
        state->self = nullptr;
        if (state->sweep) {
            state->loop->StopTimer(state->sweep);
            state->sweep = 0;
        }
        if (listener) {
            listener->Close();
            listener = nullptr;
        }
        peers.clear();
    }

public:
    UdpServer(UdpServerConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, fmt::format("udp:{}:{}", conf.host.value, conf.port.value)), "udp_server")
    {
        config = std::move(conf);
        if (config.port.value > 65535) {
            Raise("port out of range: {}", config.port.value);
        }
        auto* loop = _Inst->GetLoop();
        auto* uvLoop = UvLoop(loop);
        state = std::make_shared<State>();
        state->self = this;
        state->loop = loop;
        string err;
        auto addrs = Resolve(loop, config.host.value, config.port.value, SOCK_DGRAM, true, &err);
        if (addrs.empty()) {
            Raise("could not resolve {}:{}: {}", config.host.value, config.port.value, err);
        }
        string lastErr;
        for (auto& a: addrs) {
            auto* h = new Handle(state);
            int rc = uv_udp_init(uvLoop, h->get());
            if (rc == 0) {
                rc = uv_udp_bind(h->get(), a.sa(), 0);
            }
            if (rc == 0) {
                listener = h;
                break;
            }
            lastErr = uv_strerror(rc);
            h->Close();
        }
        if (!listener) {
            Raise("could not bind {}:{}: {}", config.host.value, config.port.value, lastErr);
        }
        int rc = uv_udp_recv_start(listener->get(), &UdpServer::alloc, &UdpServer::onRecv);
        if (rc < 0) {
            listener->Close();
            listener = nullptr;
            Raise("could not receive on {}:{}: {}", config.host.value, config.port.value, uv_strerror(rc));
        }
        if (config.peer_timeout.value > 0) {
            auto interval = uint64_t(std::clamp(config.peer_timeout.value / 4, 100u, 10000u));
            auto st = state;
            state->sweep = loop->StartTimer(interval, [st]{
                if (st->self) {
                    st->self->sweepPeers();
                }
            }, true);
        }
        Info("listening on {} (port {})", config.host.value, listenPort());
    }

    ~UdpServer() override {
        close();
    }

    void OnMsg(Value const& raw) override {
        if (config.per_client.value) {
            bool targeted = SendTargeted(raw,
                [this](string const& id) { return peers.count(id) != 0; },
                [this](string const& id, Value const& v) {
                    sendTo(wire::Encode(config.protocol.value, config.compression, v),
                           reinterpret_cast<sockaddr const*>(&peers.at(id).ss));
                });
            if (targeted) {
                return;
            }
        }
        auto payload = wire::Encode(config.protocol.value, config.compression, raw);
        for (auto& [id, p]: peers) {
            (void)id;
            sendTo(payload, reinterpret_cast<sockaddr const*>(&p.ss));
        }
    }

    Value Port(vector<Value> const&) {
        return Value::From(_Inst->_L, int64_t(listenPort()));
    }

    void Destroy() override {
        close();
        Worker::Destroy();
    }
};

class UdpClient : public Worker {
    struct State {
        UdpClient* self = nullptr;
        char rbuf[65536]{};
    };
    using Handle = uv::Handle<uv_udp_t, State>;

    struct SendReq {
        uv_udp_send_t req{};
        vector<uint8_t> data;
        std::shared_ptr<State> state;
    };

    ClientConfig config;
    std::shared_ptr<State> state;
    Handle* sock = nullptr;

    static void onSend(uv_udp_send_t* req, int status) {
        auto* w = static_cast<SendReq*>(req->data);
        if (status < 0 && w->state->self) {
            w->state->self->Warn("send error: {}", uv_strerror(status));
        }
        delete w;
    }

    static void alloc(uv_handle_t* h, size_t, uv_buf_t* buf) {
        auto* st = Handle::From(reinterpret_cast<uv_udp_t*>(h))->owner.get();
        buf->base = st->rbuf;
        buf->len = sizeof(st->rbuf);
    }

    static void onRecv(uv_udp_t* h, ssize_t nread, const uv_buf_t* buf, const sockaddr* addr, unsigned) {
        auto st = Handle::From(h)->owner;
        auto* self = st->self;
        if (!self) {
            return;
        }
        if (nread < 0) {
            self->Warn("receive error: {}", uv_strerror(int(nread)));
            return;
        }
        if (!addr || nread == 0) {
            return;
        }
        vector<uint8_t> payload(buf->base, buf->base + nread);
        auto v = wire::Decode(self->_Inst->_L, self->config.protocol.value, self->config.compression, payload,
            [self](string_view e) { self->Error("receive parse error: {}", e); });
        if (v) {
            self->SendMsg(*v);
        }
    }

public:
    UdpClient(ClientConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, fmt::format("udp:{}:{}", conf.host, conf.port)), "udp_client")
    {
        config = std::move(conf);
        if (config.port > 65535) {
            Raise("port out of range: {}", config.port);
        }
        string err;
        auto addrs = Resolve(_Inst->GetLoop(), config.host, config.port, SOCK_DGRAM, false, &err);
        if (addrs.empty()) {
            Raise("could not resolve {}:{}: {}", config.host, config.port, err);
        }
        auto* uvLoop = UvLoop(_Inst->GetLoop());
        state = std::make_shared<State>();
        state->self = this;
        sock = new Handle(state);
        auto bail = [&](char const* what, int rc) {
            sock->Close();
            sock = nullptr;
            Raise("could not {} {}:{}: {}", what, config.host, config.port, uv_strerror(rc));
        };
        int rc = uv_udp_init(uvLoop, sock->get());
        if (rc < 0) {
            bail("create a socket for", rc);
        }
        auto const& peer = addrs.front();
        sockaddr_storage any{};
        if (peer.sa()->sa_family == AF_INET6) {
            uv_ip6_addr("::", 0, reinterpret_cast<sockaddr_in6*>(&any));
        } else {
            uv_ip4_addr("0.0.0.0", 0, reinterpret_cast<sockaddr_in*>(&any));
        }
        rc = uv_udp_bind(sock->get(), reinterpret_cast<sockaddr*>(&any), 0);
        if (rc < 0) {
            bail("bind", rc);
        }
        rc = uv_udp_connect(sock->get(), peer.sa());
        if (rc < 0) {
            bail("connect to", rc);
        }
        rc = uv_udp_recv_start(sock->get(), &UdpClient::alloc, &UdpClient::onRecv);
        if (rc < 0) {
            bail("receive from", rc);
        }
        Info("sending to {} (port {})", config.host, config.port);
    }

    ~UdpClient() override {
        close();
    }

    void close() {
        state->self = nullptr;
        if (sock) {
            sock->Close();
            sock = nullptr;
        }
    }

    void OnMsg(Value const& msg) override {
        if (!sock) {
            Warn("send ignored: closed");
            return;
        }
        auto* w = new SendReq;
        w->data = wire::Encode(config.protocol.value, config.compression, msg);
        w->state = state;
        w->req.data = w;
        uv_buf_t b = uv_buf_init(reinterpret_cast<char*>(w->data.data()), unsigned(w->data.size()));
        int rc = uv_udp_send(&w->req, sock->get(), &b, 1, nullptr, &onSend);
        if (rc < 0) {
            Warn("send error: {}", uv_strerror(rc));
            delete w;
        }
    }

    void Destroy() override {
        close();
        Worker::Destroy();
    }
};

void RegisterUdp(Instance* inst) {
    inst->RegisterWorker<UdpServer>("UdpServer", {
        {"Port", AsExtraMethod<&UdpServer::Port>},
    });
    inst->RegisterSchema<UdpServerConfig>("UdpServer");
    inst->RegisterWorker<UdpClient>("UdpClient");
    inst->RegisterSchema<ClientConfig>("UdpClient");
}

}
