#include "radapter/radapter.hpp"
#include "radapter/json.hpp"
#include "radapter/loop.hpp"
#include "radapter/backoff.hpp"
#include "builtin.hpp"
#include "lua.hpp"
#include "../../uv.hpp"
#include "radapter/utils.hpp"
#include "../wire.hpp"
#include <libwebsockets.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <utility>
#include <json_view/json_view.hpp>
#include <json_view/parse.hpp>
#include <json_view/dump.hpp>
#ifndef _WIN32
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace radapter::ws {

struct WsConfig : WorkerConfig {
    WithDefault<string> origin = "radapter";
    WithDefault<string> cert_file = "";
    WithDefault<string> key_file = "";
    optional<wire::Compression> compression;
    WithDefault<wire::Protocol> protocol = wire::json;
    WithDefault<int> compression_level = -1;
};

RAD_DESCRIBE(WsConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(origin);
    RAD_MEMBER(cert_file);
    RAD_MEMBER(key_file);
    RAD_MEMBER(compression);
    RAD_MEMBER(protocol);
    RAD_MEMBER(compression_level);
}

struct WsClientConfig : WsConfig {
    string url;

    WithDefault<unsigned> reconnect_timeout = 10000u;
};

RAD_DESCRIBE(WsClientConfig) {
    PARENT(WsConfig);
    RAD_MEMBER(url);
    RAD_MEMBER(reconnect_timeout);
}

struct WsServerConfig : WsConfig {
    uint16_t port;

    WithDefault<string> host = "0.0.0.0";
    WithDefault<bool> per_client = false;
};

RAD_DESCRIBE(WsServerConfig) {
    PARENT(WsConfig);
    RAD_MEMBER(port);
    RAD_MEMBER(host);
    RAD_MEMBER(per_client);
}

using namespace jv;

static bool isBinary(WsConfig const& config) {
    return bool(config.compression) || config.protocol != wire::json;
}

static vector<uint8_t> prepareMsg(WsConfig const& config, Value const& state) {
    return wire::Encode(config.protocol.value, config.compression, state, config.compression_level.value);
}

static optional<Value> decodeMsg(WsConfig const& config, vector<uint8_t> payload, lua_State* L, string& err) {
    return wire::Decode(L, config.protocol.value, config.compression, payload,
                        [&](string_view msg) { err = string(msg); });
}

class Server;
class Client;

// what the lws callback sees as context user; owned by lws (freed with the context)
struct Owner {
    Server* server = nullptr;
    Client* client = nullptr;
};

struct Peer {
    string addr;
    std::deque<vector<uint8_t>> tx;
    vector<uint8_t> rx;
};

// per-connection block, allocated zeroed by lws
struct Session {
    Peer* peer = nullptr;
};

// The lws context outlives its worker until the foreign loop has finished closing
// lws's handles; the reaper keeps this block (and the pcontext slot) alive.
struct LwsCtx {
    lws_context* ctx = nullptr;
    // info.pcontext target: lws writes NULL here once the context is fully
    // destroyed (which a foreign loop defers until its uv handles have closed)
    lws_context* finalize = nullptr;
    Owner* owner = nullptr;
    Loop* loop = nullptr;
    Instance* inst = nullptr;
    string name;
    string logCat = "ws";
    lws_log_cx_t logCx{};
    int reapTries = 0;
};

static void lwsLogEmit(lws_log_cx_t* cx, int level, char const* line, size_t len) {
    auto* state = static_cast<LwsCtx*>(cx->opaque);
    if (!state || !state->inst) {
        return;
    }
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
        --len;
    }
    if (!len) {
        return;
    }
    string_view msg(line, len);
    if (level & LLL_ERR) {
        state->inst->Error(state->logCat.c_str(), "{}", msg);
    } else if (level & LLL_WARN) {
        state->inst->Warn(state->logCat.c_str(), "{}", msg);
    } else if (level & (LLL_NOTICE | LLL_USER)) {
        state->inst->Info(state->logCat.c_str(), "{}", msg);
    } else {
        state->inst->Debug(state->logCat.c_str(), "{}", msg);
    }
}

static string peerAddress(lws* wsi) {
#ifdef _WIN32
    SOCKET fd = lws_get_socket_fd(wsi);
    if (fd == INVALID_SOCKET) {
        return "unknown";
    }
#else
    int fd = lws_get_socket_fd(wsi);
    if (fd < 0) {
        return "unknown";
    }
#endif
    sockaddr_storage ss{};
    socklen_t len = sizeof(ss);
    if (getpeername(fd, reinterpret_cast<sockaddr*>(&ss), &len) != 0) {
        return "unknown";
    }
    char host[INET6_ADDRSTRLEN] = {};
    uint16_t port = 0;
    if (ss.ss_family == AF_INET) {
        auto* a = reinterpret_cast<sockaddr_in*>(&ss);
        inet_ntop(AF_INET, &a->sin_addr, host, sizeof(host));
        port = ntohs(a->sin_port);
    } else if (ss.ss_family == AF_INET6) {
        auto* a = reinterpret_cast<sockaddr_in6*>(&ss);
        inet_ntop(AF_INET6, &a->sin6_addr, host, sizeof(host));
        port = ntohs(a->sin6_port);
    }
    return fmt::format("{}:{}", host, port);
}

static bool writeFrame(lws* wsi, vector<uint8_t> const& payload, bool binary) {
    vector<uint8_t> buf(LWS_PRE + payload.size());
    if (!payload.empty()) {
        std::memcpy(buf.data() + LWS_PRE, payload.data(), payload.size());
    }
    auto flags = binary ? LWS_WRITE_BINARY : LWS_WRITE_TEXT;
    int n = lws_write(wsi, buf.data() + LWS_PRE, payload.size(), flags);
    return n >= 0 && size_t(n) >= payload.size();
}

static int lwsCallback(lws* wsi, lws_callback_reasons reason, void* user, void* in, size_t len);

static lws_protocols const* lwsProtocols() {
    static const lws_protocols protocols[] = {
        { "radapter", &lwsCallback, sizeof(Session), 0, 0, nullptr, 0 },
        LWS_PROTOCOL_LIST_TERM
    };
    return protocols;
}

// On a foreign loop lws finishes destroying its context only after its uv handles
// have closed, and the final step is one more lws_context_destroy() call.
static void scheduleReap(std::shared_ptr<LwsCtx> const& state) {
    if (!state || !state->ctx) return;
    state->loop->Post([state] {
        if (!state->finalize) return;
        lws_context_destroy(state->ctx);
        if (!state->finalize) return;
        if (++state->reapTries > 1000) {
            fmt::print(stderr, "radapter: websocket {}: lws context was not released\n", state->name);
            return;
        }
        state->loop->StartTimer(5, [state] {
            if (!state->finalize) return;
            lws_context_destroy(state->ctx);
            if (state->finalize) scheduleReap(state);
        });
    });
}

// A context that failed to create still has its uv handles (and its log_cx)
// on the foreign loop: lws finalizes it from its own close callbacks, so the
// state has to outlive it until info.pcontext reports completion.
static void reapFailedContext(std::shared_ptr<LwsCtx> const& state) {
    if (!state || !state->loop) return;
    auto loop = state->loop;
    loop->Post([state, loop] {
        if (!state->finalize) return;
        if (++state->reapTries > 1000) {
            fmt::print(stderr, "radapter: websocket {}: failed lws context was not released\n",
                state->name);
            return;
        }
        loop->StartTimer(5, [state] { reapFailedContext(state); });
    });
}

// lws defers a context destroy requested from inside its own service callback,
// and resuming that path on a later call frees the vhosts while the wsies are
// still pending their uv close; start the destroy outside the callback instead
static thread_local int inLwsCallback = 0;

struct LwsCallbackScope {
    LwsCallbackScope() { ++inLwsCallback; }
    ~LwsCallbackScope() { --inLwsCallback; }
};

static void shutdownContext(std::shared_ptr<LwsCtx>& state) {
    if (!state) return;
    if (state->ctx) {
        // the callbacks must not reach the worker once its teardown has begun
        if (state->owner) {
            state->owner->server = nullptr;
            state->owner->client = nullptr;
        }
        if (inLwsCallback) {
            auto kept = state;
            state->loop->Post([kept] {
                lws_context_destroy(kept->ctx);
                scheduleReap(kept);
            });
        } else {
            lws_context_destroy(state->ctx);
            scheduleReap(state);
        }
    }
    state.reset();
}

static void initLwsLogging() {
    // logs emitted outside any lws context have no instance to go to
    static const int once = [] {
        lws_set_log_level(LLL_ERR, nullptr);
        return 0;
    }();
    (void)once;
}

// non-null sentinel in LwsCtx::finalize until lws reports the context gone
static lws_context* const kContextAlive = reinterpret_cast<lws_context*>(1);

static bool fileReadable(string const& path) {
    if (path.empty()) return true;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

// lws only reports a failed bind after partially creating its context, which
// cannot be cleaned up on a foreign loop; detect a busy port beforehand
static bool portBindable(string const& iface, uint16_t port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    addrinfo* res = nullptr;
    auto portStr = std::to_string(port);
    if (getaddrinfo(iface.empty() ? nullptr : iface.c_str(), portStr.c_str(), &hints, &res) != 0) {
        return true;
    }
    bool ok = true;
    for (auto* ai = res; ai; ai = ai->ai_next) {
#ifdef _WIN32
        SOCKET fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd == INVALID_SOCKET) {
            continue;
        }
#else
        int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
#endif
        int yes = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char const*>(&yes), sizeof(yes));
        if (::bind(fd, ai->ai_addr, ai->ai_addrlen) != 0) {
            ok = false;
        }
#ifdef _WIN32
        ::closesocket(fd);
#else
        ::close(fd);
#endif
        break;
    }
    freeaddrinfo(res);
    return ok;
}

static std::shared_ptr<LwsCtx> createContext(Owner* owner, Instance* inst, WsConfig const& config,
                                             string const& origin, string const& bindIface, int port, bool server) {
    initLwsLogging();
    auto state = std::make_shared<LwsCtx>();
    state->owner = owner;
    state->loop = inst->GetLoop();
    state->inst = inst;
    state->logCx.u.emit_cx = &lwsLogEmit;
    state->logCx.lll_flags = LLL_ERR | LLL_WARN | LLL_NOTICE | LLL_INFO | LLL_DEBUG | LLL_USER
        | LLLF_LOG_CONTEXT_AWARE;
    state->logCx.opaque = state.get();
    if (!fileReadable(config.cert_file.value) || !fileReadable(config.key_file.value)) {
        std::free(owner);
        state->owner = nullptr;
        Raise("cannot read certificate file '{}' or key file '{}'",
            config.cert_file.value, config.key_file.value);
    }
    lws_context_creation_info info{};
    info.log_cx = &state->logCx;
    info.port = port;
    info.protocols = lwsProtocols();
    info.user = owner;
    info.external_baggage_free_on_destroy = owner;
    state->finalize = kContextAlive;
    info.pcontext = &state->finalize;
    info.options = LWS_SERVER_OPTION_LIBUV | LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
    void* loops[1] = { UvLoop(inst->GetLoop()) };
    info.foreign_loops = loops;
    info.count_threads = 1;
    if (server) {
        info.server_string = origin.c_str();
        if (!bindIface.empty()) {
            info.iface = bindIface.c_str();
        }
    } else {
        // Origin is the literal header value, as the config documents it
        info.options |= LWS_SERVER_OPTION_JUST_USE_RAW_ORIGIN;
    }
    if (!config.cert_file.value.empty() || !config.key_file.value.empty()) {
        info.ssl_cert_filepath = config.cert_file.value.c_str();
        info.ssl_private_key_filepath = config.key_file.value.c_str();
    }
    state->ctx = lws_create_context(&info);
    if (!state->ctx) {
        // lws frees the owner itself (external_baggage_free_on_destroy) when the
        // failed context is finally destroyed
        state->owner = nullptr;
        reapFailedContext(state);
    }
    return state;
}

class Server : public Worker {
    WsServerConfig config;
    std::shared_ptr<LwsCtx> wsCtx;
    std::map<string, lws*> peers;

public:
    Server(WsServerConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, fmt::format("{}:{}", conf.host.value, conf.port)),
               "ws_server")
    {
        config = std::move(conf);
        string bind = config.host.value;
        string iface;
        if (!bind.empty() && bind != "0.0.0.0" && bind != "::" && bind != "*") {
#ifndef LWS_WITH_IPV6
            if (bind.find(':') != string::npos) {
                Raise("websocket server: IPv6 host '{}' is not supported by this libwebsockets build", bind);
            }
#endif
            iface = bind;
        }
        if (!portBindable(iface, config.port)) {
            Raise("could not listen on: {}:{}", config.host.value, config.port);
        }
        auto* owner = static_cast<Owner*>(std::calloc(1, sizeof(Owner)));
        // lws calls the protocol callback (TLS verify-cert) while the context is
        // still being created, so the owner must already point at the worker
        owner->server = this;
        wsCtx = createContext(owner, inst, config, config.origin.value, iface, config.port, true);
        if (!wsCtx->ctx) {
            Raise("could not listen on: {}:{}", config.host.value, config.port);
        }
        wsCtx->name = Name();
        wsCtx->logCat = _LogCat;
        Info("listening on {}:{}", config.host.value, config.port);
    }

    ~Server() override {
        shutdown();
    }

    void Destroy() override {
        shutdown();
        Worker::Destroy();
    }

    void OnMsg(Value const& raw) override {
        if (config.per_client && raw.IsMap()) {
            bool targeted = false;
            for (auto& [key, val] : raw.Fields()) {
                auto it = peers.find(key);
                if (it != peers.end()) {
                    targeted = true;
                    sendTo(it->second, prepareMsg(config, val));
                }
            }
            if (targeted) return;
        }
        auto toSend = prepareMsg(config, raw);
        for (auto& [_, wsi]: peers) {
            sendTo(wsi, toSend);
        }
    }

    void onEstablished(lws* wsi, Session* session) {
        if (!session || session->peer) return;
        auto* peer = new Peer;
        peer->addr = peerAddress(wsi);
        session->peer = peer;
        peers[peer->addr] = wsi;
        Info("new client {}", peer->addr);
        emitEvent("connected", peer->addr);
    }

    void onMessage(Peer* peer) {
        string err;
        auto payload = decodeMsg(config, std::move(peer->rx), _Inst->_L, err);
        peer->rx.clear();
        if (!payload) {
            Error("Error receiving from {}: {}", peer->addr, err);
            return;
        }
        if (config.per_client) {
            auto wrapped = Value::Map(_Inst->_L);
            wrapped.Set(peer->addr, *payload);
            SendMsg(wrapped);
        } else {
            SendMsg(*payload);
        }
    }

    bool onWritable(lws* wsi, Session* session) {
        auto* peer = session->peer;
        if (!peer || peer->tx.empty()) return true;
        if (!writeFrame(wsi, peer->tx.front(), isBinary(config))) {
            return false;
        }
        peer->tx.pop_front();
        if (!peer->tx.empty()) {
            lws_callback_on_writable(wsi);
        }
        return true;
    }

    void onClosed(Session* session) {
        auto* peer = session->peer;
        if (!peer) return;
        peers.erase(peer->addr);
        peer->tx.clear();
        peer->rx.clear();
        Warn("client disconnected {}", peer->addr);
        emitEvent("disconnected", peer->addr);
    }

private:
    void shutdown() {
        peers.clear();
        shutdownContext(wsCtx);
    }

    void sendTo(lws* wsi, vector<uint8_t> const& payload) {
        auto* session = static_cast<Session*>(lws_wsi_user(wsi));
        if (!session || !session->peer) return;
        session->peer->tx.push_back(payload);
        lws_callback_on_writable(wsi);
    }

    void emitEvent(char const* key, string const& value) {
        auto L = _Inst->_L;
        auto ev = Value::Map(L);
        ev.Set(key, Value::From(L, string_view(value)));
        SendEvent(ev);
    }
};

class Client : public Worker {
    WsClientConfig config;
    Url url;
    std::shared_ptr<LwsCtx> wsCtx;
    lws* wsi = nullptr;
    bool connecting = false;
    bool connected = false;
    vector<uint8_t> rx;
    std::deque<vector<uint8_t>> tx;
    Loop::Id reconnectTimer = 0;
    Backoff backoff;

public:
    Client(WsClientConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, conf.url), "ws_client")
    {
        config = std::move(conf);
        url = Url(config.url);
        if (url.Scheme() != "ws" && url.Scheme() != "wss") {
            Raise("websocket url must start with ws:// or wss://: '{}'", config.url);
        }
        if (url.Host().empty()) {
            Raise("websocket url has no host: '{}'", config.url);
        }
        auto* owner = static_cast<Owner*>(std::calloc(1, sizeof(Owner)));
        // lws calls the protocol callback (TLS verify-cert) while the context is
        // still being created, so the owner must already point at the worker
        owner->client = this;
        wsCtx = createContext(owner, inst, config, config.origin.value, "", CONTEXT_PORT_NO_LISTEN, false);
        if (!wsCtx->ctx) {
            Raise("could not create websocket client: {}", config.url);
        }
        wsCtx->name = Name();
        wsCtx->logCat = _LogCat;
        connect();
    }

    ~Client() override {
        shutdown();
    }

    void Destroy() override {
        shutdown();
        Worker::Destroy();
    }

    void OnMsg(Value const& raw) override {
        tx.push_back(prepareMsg(config, raw));
        if (wsi && connected) {
            lws_callback_on_writable(wsi);
        }
    }

    void onEstablished(lws* w) {
        if (w != wsi) return;
        connecting = false;
        connected = true;
        backoff.Reset();
        Info("connected to {}", config.url);
        emitState("ConnectedState");
        if (!tx.empty()) {
            lws_callback_on_writable(w);
        }
    }

    void onReceive(lws* w, void* in, size_t len) {
        if (w != wsi) return;
        auto* p = static_cast<uint8_t*>(in);
        if (len) rx.insert(rx.end(), p, p + len);
        if (!lws_is_final_fragment(w)) return;
        string err;
        auto payload = decodeMsg(config, std::move(rx), _Inst->_L, err);
        rx.clear();
        if (!payload) {
            Error("Error receiving from {}: {}", config.url, err);
            return;
        }
        SendMsg(*payload);
    }

    bool onWritable(lws* w) {
        if (w != wsi || tx.empty()) return true;
        if (!writeFrame(w, tx.front(), isBinary(config))) {
            return false;
        }
        tx.pop_front();
        if (!tx.empty()) {
            lws_callback_on_writable(w);
        }
        return true;
    }

    void onConnectionError(char const* reason) {
        Warn("connection to {} failed: {}", config.url, reason ? reason : "unknown");
        wsi = nullptr;
        bool was = connecting || connected;
        connecting = false;
        connected = false;
        tx.clear();
        rx.clear();
        if (was) emitState("UnconnectedState");
        scheduleReconnect();
    }

    void onClosed(lws* w) {
        if (w != wsi) return;
        wsi = nullptr;
        bool was = connecting || connected;
        connecting = false;
        connected = false;
        tx.clear();
        rx.clear();
        if (was) {
            Warn("disconnected from {}", config.url);
            emitState("UnconnectedState");
        }
        scheduleReconnect();
    }

private:
    void connect() {
        if (!wsCtx || !wsCtx->ctx) return;
        connecting = true;
        lws_client_connect_info ci{};
        ci.context = wsCtx->ctx;
        auto host = url.Host();
        auto target = url.Target();
        auto hostHeader = url.HostHeader();
        ci.address = host.c_str();
        ci.port = url.Port();
        ci.path = target.c_str();
        ci.host = hostHeader.c_str();
        ci.origin = config.origin.value.c_str();
        ci.ietf_version_or_minus_one = -1;
        if (url.Secure()) {
            ci.ssl_connection = LCCSCF_USE_SSL | LCCSCF_ALLOW_SELFSIGNED |
                                LCCSCF_ALLOW_INSECURE | LCCSCF_SKIP_SERVER_CERT_HOSTNAME_CHECK;
        }
        ci.pwsi = &wsi;
        if (!lws_client_connect_via_info(&ci)) {
            wsi = nullptr;
            connecting = false;
            Warn("could not start connection to {}", config.url);
            scheduleReconnect();
        }
    }

    void scheduleReconnect() {
        if (!wsCtx || !wsCtx->ctx || reconnectTimer) return;
        reconnectTimer = _Inst->GetLoop()->StartTimer(backoff.Next(config.reconnect_timeout.value), [this] {
            reconnectTimer = 0;
            connect();
        });
    }

    void emitState(char const* state) {
        Info("state: {}", state);
        auto L = _Inst->_L;
        auto ev = Value::Map(L);
        ev.Set("state", Value::From(L, string_view(state)));
        SendEvent(ev);
    }

    void shutdown() {
        if (reconnectTimer) {
            _Inst->GetLoop()->StopTimer(reconnectTimer);
            reconnectTimer = 0;
        }
        wsi = nullptr;
        connecting = false;
        connected = false;
        tx.clear();
        rx.clear();
        shutdownContext(wsCtx);
    }
};

static int lwsCallback(lws* wsi, lws_callback_reasons reason, void* user, void* in, size_t len) {
    LwsCallbackScope scope;
    auto* session = static_cast<Session*>(user);
    if (reason == LWS_CALLBACK_WSI_DESTROY) {
        if (session) {
            delete std::exchange(session->peer, nullptr);
        }
        return 0;
    }
    auto* owner = static_cast<Owner*>(lws_context_user(lws_get_context(wsi)));
    if (!owner) return -1;
    if (owner->server) {
        auto* srv = owner->server;
        switch (reason) {
        case LWS_CALLBACK_HTTP:
            lws_return_http_status(wsi, 426, nullptr);
            return -1;
        case LWS_CALLBACK_ESTABLISHED:
            srv->onEstablished(wsi, session);
            break;
        case LWS_CALLBACK_RECEIVE:
            if (session && session->peer) {
                if (len) {
                    auto* p = static_cast<uint8_t*>(in);
                    session->peer->rx.insert(session->peer->rx.end(), p, p + len);
                }
                if (lws_is_final_fragment(wsi)) {
                    srv->onMessage(session->peer);
                }
            }
            break;
        case LWS_CALLBACK_SERVER_WRITEABLE:
            if (session && !srv->onWritable(wsi, session)) return -1;
            break;
        case LWS_CALLBACK_CLOSED:
            if (session) srv->onClosed(session);
            break;
        default:
            break;
        }
        return 0;
    }
    if (owner->client) {
        auto* cli = owner->client;
        switch (reason) {
        case LWS_CALLBACK_CLIENT_ESTABLISHED:
            cli->onEstablished(wsi);
            break;
        case LWS_CALLBACK_CLIENT_RECEIVE:
            cli->onReceive(wsi, in, len);
            break;
        case LWS_CALLBACK_CLIENT_WRITEABLE:
            if (!cli->onWritable(wsi)) return -1;
            break;
        case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
            cli->onConnectionError(in ? static_cast<char const*>(in) : nullptr);
            break;
        case LWS_CALLBACK_CLIENT_CLOSED:
            cli->onClosed(wsi);
            break;
        default:
            break;
        }
        return 0;
    }
    return -1;
}

}

void radapter::builtin::workers::websocket(radapter::Instance* inst) {
    inst->RegisterWorker<ws::Server>("WebsocketServer");
    inst->RegisterSchema<ws::WsServerConfig>("WebsocketServer");
    inst->RegisterWorker<ws::Client>("WebsocketClient");
    inst->RegisterSchema<ws::WsClientConfig>("WebsocketClient");
}
