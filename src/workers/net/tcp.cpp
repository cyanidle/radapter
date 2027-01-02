#include "net.hpp"
#include "builtin.hpp"
#include "../../uv.hpp"
#include "radapter/backoff.hpp"
#include <map>
#include <memory>

namespace radapter::net {

class TcpServer : public Worker {
    struct Conn;
    using ConnHandle = uv::Handle<uv_tcp_t, Conn>;

    struct ServerState {
        TcpServer* self = nullptr;
    };
    using ListenHandle = uv::Handle<uv_tcp_t, ServerState>;

    struct Conn {
        TcpServer* self = nullptr;
        string id;
        ReadBuf rb;
        ConnHandle* h = nullptr;

        static void alloc(uv_handle_t* h, size_t, uv_buf_t* buf) {
            auto* conn = ConnHandle::From(reinterpret_cast<uv_tcp_t*>(h))->owner.get();
            *buf = conn->rb.Span();
        }

        static void onRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
            auto* h = ConnHandle::From(reinterpret_cast<uv_tcp_t*>(stream));
            auto conn = h->owner;
            auto* self = conn->self;
            if (nread > 0) {
                conn->rb.Push(buf->base, size_t(nread));
                if (self) {
                    self->readConn(conn);
                }
                return;
            }
            if (nread == 0) {
                return;
            }
            if (self) {
                self->dropConn(conn);
            } else if (conn->h) {
                conn->h->Close();
                conn->h = nullptr;
            }
        }
    };

    struct WriteReq {
        uv_write_t req{};
        vector<uint8_t> data;
        std::shared_ptr<Conn> conn;
    };

    ServerConfig config;
    std::shared_ptr<ServerState> srv;
    ListenHandle* listener = nullptr;
    std::map<string, std::shared_ptr<Conn>> conns;
    unsigned counter = 0;

    static void onWrite(uv_write_t* req, int status) {
        auto* w = static_cast<WriteReq*>(req->data);
        if (status < 0 && w->conn && w->conn->self) {
            w->conn->self->Warn("write error: {}", uv_strerror(status));
        }
        delete w;
    }

    static void onConnection(uv_stream_t* server, int status) {
        auto* lh = ListenHandle::From(reinterpret_cast<uv_tcp_t*>(server));
        auto* st = lh->owner.get();
        auto* self = st->self;
        if (!self) {
            return;
        }
        if (status < 0) {
            self->Warn("accept error: {}", uv_strerror(status));
            return;
        }
        auto conn = std::shared_ptr<Conn>(new Conn);
        conn->self = self;
        conn->id = std::to_string(++self->counter);
        conn->h = new ConnHandle(conn);
        uv_tcp_init(server->loop, conn->h->get());
        int rc = uv_accept(server, reinterpret_cast<uv_stream_t*>(conn->h->get()));
        if (rc < 0) {
            self->Warn("accept error: {}", uv_strerror(rc));
            conn->h->Close();
            conn->h = nullptr;
            return;
        }
        uv_tcp_nodelay(conn->h->get(), 1);
        rc = uv_read_start(reinterpret_cast<uv_stream_t*>(conn->h->get()), &Conn::alloc, &Conn::onRead);
        if (rc < 0) {
            self->Warn("read start error: {}", uv_strerror(rc));
            conn->h->Close();
            conn->h = nullptr;
            return;
        }
        self->conns[conn->id] = conn;
        self->Info("client {} connected", conn->id);
        self->SendEventField("connected", Value::From(self->_Inst->_L, conn->id));
    }

    void readConn(std::shared_ptr<Conn> const& conn) {
        auto L = _Inst->_L;
        auto id = conn->id;
        DrainFramed(conn->rb, config, L,
            [this, &id](Value const& v) {
                if (config.per_client.value) {
                    SendMsg(Keyed(_Inst, id, v));
                } else {
                    SendMsg(v);
                }
            },
            [this](string_view e) { Error("receive parse error: {}", e); });
    }

    void dropConn(std::shared_ptr<Conn> const& conn) {
        auto it = conns.find(conn->id);
        if (it == conns.end()) {
            conn->self = nullptr;
            if (conn->h) {
                conn->h->Close();
                conn->h = nullptr;
            }
            return;
        }
        conns.erase(it);
        Warn("client {} disconnected", conn->id);
        SendEventField("disconnected", Value::From(_Inst->_L, conn->id));
        conn->self = nullptr;
        conn->h->Close();
        conn->h = nullptr;
    }

    void writeFrame(std::shared_ptr<Conn> const& conn, vector<uint8_t> const& frame) {
        if (!conn || !conn->h) {
            return;
        }
        auto* w = new WriteReq;
        w->data = frame;
        w->conn = conn;
        w->req.data = w;
        uv_buf_t b = uv_buf_init(reinterpret_cast<char*>(w->data.data()), unsigned(w->data.size()));
        int rc = uv_write(&w->req, reinterpret_cast<uv_stream_t*>(conn->h->get()), &b, 1, &onWrite);
        if (rc < 0) {
            Warn("write error: {}", uv_strerror(rc));
            delete w;
        }
    }

    unsigned listenPort() const {
        if (!listener) {
            return 0;
        }
        sockaddr_storage ss{};
        int len = sizeof(ss);
        if (uv_tcp_getsockname(listener->get(), reinterpret_cast<sockaddr*>(&ss), &len) < 0) {
            return 0;
        }
        return AddrPort(reinterpret_cast<sockaddr*>(&ss));
    }

public:
    TcpServer(ServerConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, fmt::format("tcp:{}:{}", conf.host.value, conf.port.value)), "tcp_server")
    {
        config = std::move(conf);
        if (config.port.value > 65535) {
            Raise("port out of range: {}", config.port.value);
        }
        auto* loop = _Inst->GetLoop();
        auto* uvLoop = UvLoop(loop);
        srv = std::make_shared<ServerState>();
        srv->self = this;
        string err;
        auto addrs = Resolve(loop, config.host.value, config.port.value, SOCK_STREAM, true, &err);
        if (addrs.empty()) {
            Raise("could not resolve {}:{}: {}", config.host.value, config.port.value, err);
        }
        string lastErr;
        for (auto& a: addrs) {
            auto* h = new ListenHandle(srv);
            uv_tcp_init(uvLoop, h->get());
            int rc = uv_tcp_bind(h->get(), a.sa(), 0);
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
        int rc = uv_listen(reinterpret_cast<uv_stream_t*>(listener->get()), 128, &TcpServer::onConnection);
        if (rc < 0) {
            listener->Close();
            listener = nullptr;
            Raise("could not listen on {}:{}: {}", config.host.value, config.port.value, uv_strerror(rc));
        }
        Info("listening on {} (port {})", config.host.value, listenPort());
    }

    ~TcpServer() override {
        srv->self = nullptr;
        if (listener) {
            listener->Close();
            listener = nullptr;
        }
        for (auto& [id, c]: conns) {
            c->self = nullptr;
            if (c->h) {
                c->h->Close();
                c->h = nullptr;
            }
        }
        conns.clear();
    }

    void OnMsg(Value const& raw) override {
        if (config.per_client.value) {
            bool targeted = SendTargeted(raw,
                [this](string const& id) { return conns.count(id) != 0; },
                [this](string const& id, Value const& v) {
                    writeFrame(conns.at(id), wire::Frame(config.protocol.value, config.compression, v));
                });
            if (targeted) {
                return;
            }
        }
        auto framed = wire::Frame(config.protocol.value, config.compression, raw);
        for (auto& [id, c]: conns) {
            (void)id;
            writeFrame(c, framed);
        }
    }

    Value Port(vector<Value> const&) {
        return Value::From(_Inst->_L, int64_t(listenPort()));
    }

    void Destroy() override {
        if (listener) {
            listener->Close();
            listener = nullptr;
        }
        auto copy = conns;
        conns.clear();
        for (auto& [id, c]: copy) {
            (void)id;
            c->self = nullptr;
            if (c->h) {
                c->h->Close();
                c->h = nullptr;
            }
        }
        srv->self = nullptr;
        Worker::Destroy();
    }
};

class TcpClient : public Worker {
    struct ConnState;

    struct WriteReq {
        uv_write_t req{};
        vector<uint8_t> data;
        std::shared_ptr<ConnState> st;
    };

    struct ConnState {
        TcpClient* self = nullptr;
        Loop* loop = nullptr;
        uv::Handle<uv_tcp_t, ConnState>* h = nullptr;
        uv_connect_t req{};
        Loop::Id reconnect = 0;
        ReadBuf rb;
        bool connected = false;

        static void alloc(uv_handle_t* h, size_t, uv_buf_t* buf) {
            auto* s = uv::Handle<uv_tcp_t, ConnState>::From(reinterpret_cast<uv_tcp_t*>(h))->owner.get();
            *buf = s->rb.Span();
        }

        static void onConnect(uv_connect_t* req, int status) {
            std::unique_ptr<std::shared_ptr<ConnState>> keep(static_cast<std::shared_ptr<ConnState>*>(req->data));
            auto s = *keep;
            auto* self = s->self;
            if (status < 0) {
                if (self) {
                    self->onConnectFailed(uv_strerror(status));
                } else if (s->h) {
                    s->h->Close();
                    s->h = nullptr;
                }
                return;
            }
            s->connected = true;
            if (!self || !s->h) {
                if (s->h) {
                    s->h->Close();
                    s->h = nullptr;
                }
                return;
            }
            self->backoff.Reset();
            self->emitState("ConnectedState");
            uv_read_start(reinterpret_cast<uv_stream_t*>(s->h->get()), &ConnState::alloc, &ConnState::onRead);
        }

        static void onRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
            auto* h = uv::Handle<uv_tcp_t, ConnState>::From(reinterpret_cast<uv_tcp_t*>(stream));
            auto s = h->owner;
            auto* self = s->self;
            if (nread > 0) {
                s->rb.Push(buf->base, size_t(nread));
                if (self) {
                    self->readData(s);
                }
                return;
            }
            if (nread == 0) {
                return;
            }
            s->connected = false;
            if (self) {
                self->Warn("connection closed: {}", nread == UV_EOF ? "eof" : uv_strerror(int(nread)));
                self->closeHandle();
                self->emitState("UnconnectedState");
                self->scheduleReconnect();
            } else if (s->h) {
                s->h->Close();
                s->h = nullptr;
            }
        }

        static void onWrite(uv_write_t* req, int status) {
            auto* w = static_cast<WriteReq*>(req->data);
            if (status < 0 && w->st->self) {
                w->st->self->Warn("write error: {}", uv_strerror(status));
            }
            delete w;
        }
    };

    TcpClientConfig config;
    std::shared_ptr<ConnState> st;
    vector<SockAddr> addrs;
    size_t nextAddr = 0;
    Backoff backoff;

    void emitState(string_view state) {
        Info("state: {}", state);
        SendEventField("state", Value::From(_Inst->_L, state));
    }

    void closeHandle() {
        st->connected = false;
        st->rb.buf.clear();
        if (st->h) {
            st->h->Close();
            st->h = nullptr;
        }
    }

    void stopTimer() {
        if (st->reconnect) {
            st->loop->StopTimer(st->reconnect);
            st->reconnect = 0;
        }
    }

    void scheduleReconnect() {
        if (st->reconnect) {
            return;
        }
        auto s = st;
        st->reconnect = st->loop->StartTimer(backoff.Next(config.reconnect_timeout.value), [s]{
            s->reconnect = 0;
            if (s->self) {
                s->self->connect();
            }
        });
    }

    void connect() {
        stopTimer();
        if (st->h) {
            return;
        }
        auto const& addr = addrs[nextAddr % addrs.size()];
        auto* h = new uv::Handle<uv_tcp_t, ConnState>(st);
        uv_tcp_init(UvLoop(st->loop), h->get());
        uv_tcp_nodelay(h->get(), 1);
        st->h = h;
        st->req.data = new std::shared_ptr<ConnState>(st);
        int rc = uv_tcp_connect(&st->req, h->get(), addr.sa(), &ConnState::onConnect);
        if (rc < 0) {
            delete static_cast<std::shared_ptr<ConnState>*>(st->req.data);
            st->req.data = nullptr;
            onConnectFailed(uv_strerror(rc));
        }
    }

    void onConnectFailed(string_view what) {
        Warn("connect error: {}", what);
        closeHandle();
        emitState("UnconnectedState");
        nextAddr += 1;
        if (nextAddr % addrs.size() != 0) {
            connect();
            return;
        }
        nextAddr = 0;
        scheduleReconnect();
    }

    void readData(std::shared_ptr<ConnState> const& s) {
        DrainFramed(s->rb, config, _Inst->_L,
            [this](Value const& v) { SendMsg(v); },
            [this](string_view e) { Error("receive parse error: {}", e); });
    }

public:
    TcpClient(TcpClientConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, fmt::format("tcp:{}:{}", conf.host, conf.port)), "tcp_client")
    {
        config = std::move(conf);
        if (config.port > 65535) {
            Raise("port out of range: {}", config.port);
        }
        string err;
        addrs = Resolve(_Inst->GetLoop(), config.host, config.port, SOCK_STREAM, false, &err);
        if (addrs.empty()) {
            Raise("could not resolve {}:{}: {}", config.host, config.port, err);
        }
        st = std::make_shared<ConnState>();
        st->self = this;
        st->loop = _Inst->GetLoop();
        connect();
    }

    ~TcpClient() override {
        shut();
    }

    void shut() {
        st->self = nullptr;
        stopTimer();
        closeHandle();
    }

    void Destroy() override {
        shut();
        Worker::Destroy();
    }

    void OnMsg(Value const& msg) override {
        if (!st->h || !st->connected) {
            Warn("send ignored: not connected");
            return;
        }
        auto* w = new WriteReq;
        w->data = wire::Frame(config.protocol.value, config.compression, msg);
        w->st = st;
        w->req.data = w;
        uv_buf_t b = uv_buf_init(reinterpret_cast<char*>(w->data.data()), unsigned(w->data.size()));
        int rc = uv_write(&w->req, reinterpret_cast<uv_stream_t*>(st->h->get()), &b, 1, &ConnState::onWrite);
        if (rc < 0) {
            Warn("write error: {}", uv_strerror(rc));
            delete w;
        }
    }
};

void RegisterTcp(Instance* inst) {
    inst->RegisterWorker<TcpServer>("TcpServer", {
        {"Port", AsExtraMethod<&TcpServer::Port>},
    });
    inst->RegisterSchema<ServerConfig>("TcpServer");
    inst->RegisterWorker<TcpClient>("TcpClient");
    inst->RegisterSchema<TcpClientConfig>("TcpClient");
}

}
