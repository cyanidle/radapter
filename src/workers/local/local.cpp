#include "radapter/radapter.hpp"
#include "radapter/loop.hpp"
#include "radapter/backoff.hpp"
#include "builtin.hpp"
#include "../wire.hpp"
#include "../net/net.hpp"
#include "../../uv.hpp"
#include <map>
#include <cstdlib>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace radapter::local {

// `socket` is the local socket / named-pipe name (the base `name` is the worker name).
struct ServerConfig : net::NetConfig {
    string socket;
    WithDefault<bool> per_client = false;
};
RAD_DESCRIBE(ServerConfig) {
    PARENT(net::NetConfig);
    RAD_MEMBER(socket);
    RAD_MEMBER(per_client);
}

struct ClientConfig : net::NetConfig {
    string socket;
    WithDefault<unsigned> reconnect_timeout = 300u;
};
RAD_DESCRIBE(ClientConfig) {
    PARENT(net::NetConfig);
    RAD_MEMBER(socket);
    RAD_MEMBER(reconnect_timeout);
}

static string socketPath(string const& name) {
#ifdef _WIN32
    if (name.rfind("\\\\.\\pipe\\", 0) == 0 || name.rfind("\\\\?\\pipe\\", 0) == 0) {
        return name;
    }
    return "\\\\.\\pipe\\" + name;
#else
    if (!name.empty() && name[0] == '/') {
        return name;
    }
    const char* tmp = std::getenv("TMPDIR");
    string dir = (tmp && *tmp) ? tmp : "/tmp";
    return dir + "/" + name;
#endif
}

class Server : public Worker {
    struct Conn;
    using ConnHandle = uv::Handle<uv_pipe_t, Conn>;

    struct ServerState {
        Server* self = nullptr;
        string path;
    };
    using ListenHandle = uv::Handle<uv_pipe_t, ServerState>;

    struct Conn {
        Server* self = nullptr;
        string id;
        net::ReadBuf rb;
        ConnHandle* h = nullptr;

        static void alloc(uv_handle_t* h, size_t, uv_buf_t* buf) {
            auto* conn = ConnHandle::From(reinterpret_cast<uv_pipe_t*>(h))->owner.get();
            *buf = conn->rb.Span();
        }

        static void onRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
            auto* h = ConnHandle::From(reinterpret_cast<uv_pipe_t*>(stream));
            auto conn = h->owner;
            auto* self = conn->self;
            if (nread > 0) {
                conn->rb.Push(buf->base, size_t(nread));
                if (self) self->readConn(conn);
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
        auto* lh = ListenHandle::From(reinterpret_cast<uv_pipe_t*>(server));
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
        uv_pipe_init(server->loop, conn->h->get(), 0);
        int rc = uv_accept(server, reinterpret_cast<uv_stream_t*>(conn->h->get()));
        if (rc < 0) {
            self->Warn("accept error: {}", uv_strerror(rc));
            conn->h->Close();
            conn->h = nullptr;
            return;
        }
        rc = uv_read_start(reinterpret_cast<uv_stream_t*>(conn->h->get()), &Conn::alloc, &Conn::onRead);
        if (rc < 0) {
            self->Warn("read start error: {}", uv_strerror(rc));
            conn->h->Close();
            conn->h = nullptr;
            return;
        }
        self->conns[conn->id] = conn;
        self->Info("new client {}", conn->id);
        auto ev = Value::Map(self->_Inst->_L);
        ev.Set("connected", Value::From(self->_Inst->_L, conn->id));
        self->SendEvent(ev);
    }

    void readConn(std::shared_ptr<Conn> const& conn) {
        auto id = conn->id;
        net::DrainFramed(conn->rb, config, _Inst->_L,
            [this, &id](Value const& v) {
                if (config.per_client.value) {
                    SendMsg(net::Keyed(_Inst, id, v));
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
        Warn("client disconnected {}", conn->id);
        auto ev = Value::Map(_Inst->_L);
        ev.Set("disconnected", Value::From(_Inst->_L, conn->id));
        SendEvent(ev);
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

public:
    Server(ServerConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, conf.socket), "local_server")
    {
        config = std::move(conf);
        auto* loop = UvLoop(_Inst->GetLoop());
        srv = std::shared_ptr<ServerState>(new ServerState);
        srv->self = this;
        srv->path = socketPath(config.socket);
#ifndef _WIN32
        ::unlink(srv->path.c_str());
#endif
        listener = new ListenHandle(srv);
        uv_pipe_init(loop, listener->get(), 0);
        int rc = uv_pipe_bind(listener->get(), srv->path.c_str());
        if (rc < 0) {
            listener->Close();
            listener = nullptr;
            Raise("could not listen on local socket {}: {}", config.socket, uv_strerror(rc));
        }
        rc = uv_listen(reinterpret_cast<uv_stream_t*>(listener->get()), 128, &Server::onConnection);
        if (rc < 0) {
            listener->Close();
            listener = nullptr;
            Raise("could not listen on local socket {}: {}", config.socket, uv_strerror(rc));
        }
        Info("listening on local socket {}", config.socket);
    }

    ~Server() override {
        srv->self = nullptr;
        if (listener) {
            listener->Close();
            listener = nullptr;
        }
        for (auto& [id, c] : conns) {
            c->self = nullptr;
            if (c->h) {
                c->h->Close();
                c->h = nullptr;
            }
        }
        conns.clear();
#ifndef _WIN32
        if (!srv->path.empty()) {
            ::unlink(srv->path.c_str());
        }
#endif
    }

    void OnMsg(Value const& raw) override {
        if (config.per_client.value) {
            bool targeted = net::SendTargeted(raw,
                [this](string const& id) { return conns.count(id) != 0; },
                [this](string const& id, Value const& v) {
                    writeFrame(conns.at(id), wire::Frame(config.protocol.value, config.compression, v));
                });
            if (targeted) {
                return;
            }
        }
        auto framed = wire::Frame(config.protocol.value, config.compression, raw);
        for (auto& [id, c] : conns) {
            (void)id;
            writeFrame(c, framed);
        }
    }

    void Destroy() override {
        if (listener) {
            listener->Close();
            listener = nullptr;
        }
        auto copy = conns;
        conns.clear();
        for (auto& [id, c] : copy) {
            c->self = nullptr;
            if (c->h) {
                c->h->Close();
                c->h = nullptr;
            }
        }
        srv->self = nullptr;
#ifndef _WIN32
        // the destructor must not unlink the path again: a new server may have
        // rebound the same socket name in the meantime
        ::unlink(srv->path.c_str());
        srv->path.clear();
#endif
        Worker::Destroy();
    }
};

class Client : public Worker {
    struct ConnState;

    struct WriteReq {
        uv_write_t req{};
        vector<uint8_t> data;
        std::shared_ptr<ConnState> st;
    };

    struct ConnState {
        Client* self = nullptr;
        Loop* loop = nullptr;
        uv::Handle<uv_pipe_t, ConnState>* h = nullptr;
        uv_connect_t req{};
        Loop::Id reconnect = 0;
        net::ReadBuf rb;
        bool connected = false;
        bool connecting = false;
        string path;

        static void alloc(uv_handle_t* h, size_t, uv_buf_t* buf) {
            auto* s = uv::Handle<uv_pipe_t, ConnState>::From(reinterpret_cast<uv_pipe_t*>(h))->owner.get();
            *buf = s->rb.Span();
        }

        static void onConnect(uv_connect_t* req, int status) {
            std::unique_ptr<std::shared_ptr<ConnState>> keep(static_cast<std::shared_ptr<ConnState>*>(req->data));
            auto s = *keep;
            s->connecting = false;
            auto* self = s->self;
            if (status < 0) {
                if (self) {
                    self->Warn("connect error: {}", uv_strerror(status));
                    self->closeHandle();
                    self->emitState("UnconnectedState");
                    self->scheduleReconnect();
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
            auto* h = uv::Handle<uv_pipe_t, ConnState>::From(reinterpret_cast<uv_pipe_t*>(stream));
            auto s = h->owner;
            auto* self = s->self;
            if (nread > 0) {
                s->rb.Push(buf->base, size_t(nread));
                if (self) self->readData(s);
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

    ClientConfig config;
    std::shared_ptr<ConnState> st;
    Backoff backoff;

    void emitState(string_view state) {
        Info("state: {}", state);
        auto ev = Value::Map(_Inst->_L);
        ev.Set("state", Value::From(_Inst->_L, state));
        SendEvent(ev);
    }

    void closeHandle() {
        st->connected = false;
        st->rb.buf.clear();
        if (st->h) {
            st->h->Close();
            st->h = nullptr;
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
        if (st->reconnect) {
            st->loop->StopTimer(st->reconnect);
            st->reconnect = 0;
        }
        if (st->h) {
            return;
        }
        auto* loop = UvLoop(st->loop);
        st->h = new uv::Handle<uv_pipe_t, ConnState>(st);
        uv_pipe_init(loop, st->h->get(), 0);
        st->req.data = new std::shared_ptr<ConnState>(st);
        st->connecting = true;
        uv_pipe_connect(&st->req, st->h->get(), st->path.c_str(), &ConnState::onConnect);
    }

    void readData(std::shared_ptr<ConnState> const& s) {
        net::DrainFramed(s->rb, config, _Inst->_L,
            [this](Value const& v) { SendMsg(v); },
            [this](string_view e) { Error("receive parse error: {}", e); });
    }

public:
    Client(ClientConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, conf.socket), "local_client")
    {
        config = std::move(conf);
        st = std::shared_ptr<ConnState>(new ConnState);
        st->self = this;
        st->loop = _Inst->GetLoop();
        st->path = socketPath(config.socket);
        connect();
    }

    ~Client() override {
        shut();
    }

    void shut() {
        st->self = nullptr;
        if (st->reconnect) {
            st->loop->StopTimer(st->reconnect);
            st->reconnect = 0;
        }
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
        auto frame = wire::Frame(config.protocol.value, config.compression, msg);
        auto* w = new WriteReq;
        w->data = std::move(frame);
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

}

void radapter::builtin::workers::local(radapter::Instance* inst) {
    inst->RegisterWorker<local::Server>("LocalServer");
    inst->RegisterSchema<local::ServerConfig>("LocalServer");
    inst->RegisterWorker<local::Client>("LocalClient");
    inst->RegisterSchema<local::ClientConfig>("LocalClient");
}
