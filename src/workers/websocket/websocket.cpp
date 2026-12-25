#include "radapter/radapter.hpp"
#include "radapter/json.hpp"
#include "radapter/loop.hpp"
#include "builtin.hpp"
#include "../../zlib_util.hpp"
#include <libwebsockets.h>
#include <cctype>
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
#include <netinet/in.h>
#include <sys/socket.h>
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace radapter::ws {

enum WsProtocol {
    json,
    msgpack,
};

RAD_DESCRIBE(WsProtocol) {
    MEMBER("json", json);
    MEMBER("msgpack", msgpack);
}

enum WsCompression {
    zlib,
};

RAD_DESCRIBE(WsCompression) {
    MEMBER("zlib", zlib);
}

struct WsConfig : WorkerConfig {
    WithDefault<string> origin = "radapter";
    WithDefault<string> cert_file = "";
    WithDefault<string> key_file = "";
    optional<WsCompression> compression;
    WithDefault<WsProtocol> protocol = json;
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
    return bool(config.compression) || config.protocol != json;
}

static vector<uint8_t> prepareMsg(WsConfig const& config, Value const& state) {
    vector<uint8_t> toSend;
    {
        jv::DefaultArena alloc;
        auto j = ToJson(state, alloc);
        membuff::StringOut<std::vector<uint8_t>> buff;
        if (config.protocol == msgpack) {
            DumpMsgPackInto(buff, j);
        } else {
            DumpJsonInto(buff, j);
        }
        toSend = buff.Consume();
    }
    if (config.compression && *config.compression == zlib) {
        auto sv = string_view(reinterpret_cast<char const*>(toSend.data()), toSend.size());
        toSend = zcodec::Compress(sv, config.compression_level.value).bytes;
    }
    return toSend;
}

static optional<Value> decodeMsg(WsConfig const& config, vector<uint8_t> payload, lua_State* L, string& err) {
    try {
        if (payload.empty()) Raise("Empty msg");
        if (config.compression && *config.compression == zlib) {
            payload = zcodec::Uncompress(Bytes(payload)).bytes;
            if (payload.empty()) Raise("Could not uncompress using zlib");
        }
        DefaultArena alloc;
        auto sv = string_view(reinterpret_cast<char const*>(payload.data()), payload.size());
        JsonView recv;
        if (config.protocol == msgpack) {
            auto res = ParseMsgPackInPlace(sv, alloc);
            if (res.consumed != sv.size()) Raise("Not whole msgpack consumed");
            recv = res.result;
        } else {
            recv = ParseJsonInPlace(reinterpret_cast<char*>(payload.data()), payload.size(), alloc);
        }
        return FromJson(L, recv);
    } catch (std::exception& e) {
        err = e.what();
        return std::nullopt;
    }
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
    Owner* owner = nullptr;
    Loop* loop = nullptr;
    string name;
    int reapTries = 0;
};

struct WsUrl {
    bool tls = false;
    string host;
    int port = 0;
    string path = "/";
    string authority;
    string header;
};

static int parsePort(string const& s, string const& url) {
    if (s.empty() || s.size() > 5) Raise("bad port in websocket url: '{}'", url);
    int port = 0;
    for (char c: s) {
        if (c < '0' || c > '9') Raise("bad port in websocket url: '{}'", url);
        port = port * 10 + (c - '0');
    }
    if (port <= 0 || port > 65535) Raise("bad port in websocket url: '{}'", url);
    return port;
}

static bool hasPrefix(string const& s, char const* prefix) {
    size_t n = std::strlen(prefix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        auto c = static_cast<unsigned char>(s[i]);
        if (std::tolower(c) != std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

static WsUrl parseUrl(string const& url) {
    WsUrl out;
    string rest;
    if (hasPrefix(url, "ws://")) {
        rest = url.substr(5);
    } else if (hasPrefix(url, "wss://")) {
        out.tls = true;
        rest = url.substr(6);
    } else {
        Raise("websocket url must start with ws:// or wss://: '{}'", url);
    }
    auto delim = rest.find_first_of("/?#");
    out.authority = delim == string::npos ? rest : rest.substr(0, delim);
    if (delim != string::npos) {
        if (rest[delim] == '/') {
            out.path = rest.substr(delim);
        } else if (rest[delim] == '?') {
            out.path = "/" + rest.substr(delim);
        }
    }
    if (auto hash = out.path.find('#'); hash != string::npos) {
        out.path.resize(hash);
    }
    if (out.authority.empty()) Raise("websocket url has no host: '{}'", url);
    if (out.authority[0] == '[') {
        auto end = out.authority.find(']');
        if (end == string::npos) Raise("bad ipv6 host in websocket url: '{}'", url);
        out.host = out.authority.substr(1, end - 1);
        if (end + 1 < out.authority.size()) {
            if (out.authority[end + 1] != ':') Raise("bad websocket url: '{}'", url);
            out.port = parsePort(out.authority.substr(end + 2), url);
        }
    } else {
        auto colon = out.authority.rfind(':');
        if (colon != string::npos) {
            out.host = out.authority.substr(0, colon);
            out.port = parsePort(out.authority.substr(colon + 1), url);
        } else {
            out.host = out.authority;
        }
    }
    if (out.port == 0) out.port = out.tls ? 443 : 80;
    out.header = out.host.find(':') != string::npos ? "[" + out.host + "]" : out.host;
    if (out.port != (out.tls ? 443 : 80)) {
        out.header += ":" + std::to_string(out.port);
    }
    return out;
}

static string peerAddress(lws* wsi) {
    int fd = static_cast<int>(lws_get_socket_fd(wsi));
    sockaddr_storage ss{};
    socklen_t len = sizeof(ss);
    if (fd < 0 || getpeername(fd, reinterpret_cast<sockaddr*>(&ss), &len) != 0) {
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
        if (!state->ctx) return;
        lws_context_destroy(state->ctx);
        if (!state->ctx) return;
        if (++state->reapTries > 1000) {
            fmt::print(stderr, "radapter: websocket {}: lws context was not released\n", state->name);
            return;
        }
        state->loop->StartTimer(5, [state] {
            if (!state->ctx) return;
            lws_context_destroy(state->ctx);
            if (state->ctx) scheduleReap(state);
        });
    });
}

static void shutdownContext(std::shared_ptr<LwsCtx>& state) {
    if (!state) return;
    if (state->ctx) {
        // the callbacks must not reach the worker once its teardown has begun
        if (state->owner) {
            state->owner->server = nullptr;
            state->owner->client = nullptr;
        }
        lws_context_destroy(state->ctx);
        scheduleReap(state);
    }
    state.reset();
}

static void initLwsLogging() {
    static const int once = [] {
        lws_set_log_level(LLL_ERR, nullptr);
        return 0;
    }();
    (void)once;
}

static std::shared_ptr<LwsCtx> createContext(Owner* owner, Instance* inst, WsConfig const& config,
                                             string const& origin, string const& bindIface, int port, bool server) {
    initLwsLogging();
    auto state = std::make_shared<LwsCtx>();
    state->owner = owner;
    state->loop = inst->GetLoop();
    lws_context_creation_info info{};
    info.port = port;
    info.protocols = lwsProtocols();
    info.user = owner;
    info.external_baggage_free_on_destroy = owner;
    info.pcontext = &state->ctx;
    info.options = LWS_SERVER_OPTION_LIBUV | LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
    void* loops[1] = { inst->GetLoop()->Handle() };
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
        std::free(owner);
        state->owner = nullptr;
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
        auto* owner = static_cast<Owner*>(std::calloc(1, sizeof(Owner)));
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
        wsCtx = createContext(owner, inst, config, config.origin.value, iface, config.port, true);
        if (!wsCtx->ctx) {
            Raise("could not listen on: {}:{}", config.host.value, config.port);
        }
        wsCtx->name = Name();
        wsCtx->owner->server = this;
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
            Q_EMIT SendMsg(wrapped);
        } else {
            Q_EMIT SendMsg(*payload);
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
        Q_EMIT SendEvent(ev);
    }
};

class Client : public Worker {
    WsClientConfig config;
    WsUrl url;
    std::shared_ptr<LwsCtx> wsCtx;
    lws* wsi = nullptr;
    bool connecting = false;
    bool connected = false;
    vector<uint8_t> rx;
    std::deque<vector<uint8_t>> tx;
    Loop::Id reconnectTimer = 0;

public:
    Client(WsClientConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, conf.url), "ws_client")
    {
        config = std::move(conf);
        url = parseUrl(config.url);
        auto* owner = static_cast<Owner*>(std::calloc(1, sizeof(Owner)));
        wsCtx = createContext(owner, inst, config, config.origin.value, "", CONTEXT_PORT_NO_LISTEN, false);
        if (!wsCtx->ctx) {
            Raise("could not create websocket client: {}", config.url);
        }
        wsCtx->name = Name();
        wsCtx->owner->client = this;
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
        Q_EMIT SendMsg(*payload);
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
        ci.address = url.host.c_str();
        ci.port = url.port;
        ci.path = url.path.c_str();
        ci.host = url.header.c_str();
        ci.origin = config.origin.value.c_str();
        ci.ietf_version_or_minus_one = -1;
        if (url.tls) {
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
        reconnectTimer = _Inst->GetLoop()->StartTimer(config.reconnect_timeout.value, [this] {
            reconnectTimer = 0;
            connect();
        });
    }

    void emitState(char const* state) {
        Info("state: {}", state);
        auto L = _Inst->_L;
        auto ev = Value::Map(L);
        ev.Set("state", Value::From(L, string_view(state)));
        Q_EMIT SendEvent(ev);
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
