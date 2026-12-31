#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "radapter/http_handler.hpp"
#include "radapter/json.hpp"
#include "radapter/loop.hpp"
#include "builtin.hpp"
#include "utils.hpp"
#include "../../uv.hpp"
#include <llhttp.h>
#include <array>
#include <cctype>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

// An HTTP/1.1 server on libuv TCP sockets, parsed by llhttp (the parser Node.js
// uses). The parser is what makes the framing details trustworthy: keep-alive,
// pipelining, chunked request bodies and HEAD (headers with the real
// Content-Length, no body) all come from the grammar instead of a hand-rolled
// scan for "\r\n\r\n".

namespace radapter::httpsrv {

struct HttpServerConfig : WorkerConfig {
    uint16_t port;

    WithDefault<std::string> host = "0.0.0.0";
    /// Directory served as static files; empty serves routes only.
    WithDefault<std::string> root;
    WithDefault<std::string> index = "index.html";
    /// Request line + headers cap, KiB.
    WithDefault<int> max_header_kb = 64;
    /// Request body cap, KiB (a JSON map upload is the largest thing a page sends).
    WithDefault<int> max_body_kb = 8192;
};

RAD_DESCRIBE(HttpServerConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(port);
    RAD_MEMBER(host);
    RAD_MEMBER(root);
    RAD_MEMBER(index);
    RAD_MEMBER(max_header_kb);
    RAD_MEMBER(max_body_kb);
}

static string ContentType(string const& path) {
    static std::array<std::pair<char const*, char const*>, 13> const types = {{
        {"html", "text/html; charset=utf-8"},
        {"js", "application/javascript"},
        {"mjs", "application/javascript"},
        {"css", "text/css; charset=utf-8"},
        {"json", "application/json"},
        {"map", "application/json"},
        {"svg", "image/svg+xml"},
        {"png", "image/png"},
        {"jpg", "image/jpeg"},
        {"jpeg", "image/jpeg"},
        {"ico", "image/x-icon"},
        {"txt", "text/plain; charset=utf-8"},
        {"wasm", "application/wasm"},
    }};
    auto ext = fs::path(path).extension().string();
    if (!ext.empty() && ext[0] == '.') {
        ext.erase(0, 1);
    }
    for (auto& c: ext) {
        c = char(std::tolower(static_cast<unsigned char>(c)));
    }
    for (auto& t: types) {
        if (ext == t.first) return t.second;
    }
    return "application/octet-stream";
}

static char const* Reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    default: return "Unknown";
    }
}

static string percentDecode(string_view s, bool plusSpace) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '%' && i + 2 < s.size()) {
            int h = hex(s[i + 1]);
            int l = hex(s[i + 2]);
            if (h >= 0 && l >= 0) {
                out.push_back(char((h << 4) | l));
                i += 2;
                continue;
            }
        }
        if (plusSpace && c == '+') {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

/// Per-connection parser state: llhttp delivers a message in pieces, so the
/// pieces are accumulated here until the message completes.
struct Conn {
    struct Message {
        string target;
        std::vector<std::pair<string, string>> headers;
        string body;
        int method = 0;
        bool keepAlive = true;
    };

    string pending;          //!< bytes not yet fed to the parser
    string target;
    string field;
    string value;
    std::vector<std::pair<string, string>> headers;
    string body;
    bool lastPieceWasValue = false;
    bool keepAlive = true;      //!< of the message being served
    bool closed = false;
    size_t headerBytes = 0;
    size_t headerLimit = 64 * 1024;
    size_t bodyLimit = 8 * 1024 * 1024;
    char rbuf[65536]{};
    std::deque<Message> done;

    void resetMessage() {
        target.clear();
        field.clear();
        value.clear();
        headers.clear();
        body.clear();
        lastPieceWasValue = false;
        headerBytes = 0;
    }

    void commitHeader() {
        if (field.empty()) return;
        auto name = field;
        for (auto& c: name) {
            c = char(std::tolower(static_cast<unsigned char>(c)));
        }
        headers.emplace_back(std::move(name), value);
        field.clear();
        value.clear();
    }
};

class HttpServer;

struct ConnState {
    HttpServer* self = nullptr;
    Loop::Id idle = 0;
    uv::Handle<uv_tcp_t, ConnState>* h = nullptr;
    llhttp_t parser{};
    std::unique_ptr<Conn> conn;
};

using ConnHandle = uv::Handle<uv_tcp_t, ConnState>;

class HttpServer : public Worker {
    struct ServerState {
        HttpServer* self = nullptr;
    };
    using ListenHandle = uv::Handle<uv_tcp_t, ServerState>;

    struct LuaRoute {
        string path;
        LuaFunction handler;
        std::shared_ptr<http::Handler> native;
    };

    struct WriteReq {
        uv_write_t req{};
        vector<uint8_t> data;
        std::shared_ptr<ConnState> st;
        bool closeAfter = false;
    };

    HttpServerConfig config;
    string root;
    std::shared_ptr<ServerState> srv;
    ListenHandle* listener = nullptr;
    std::map<ConnState*, std::shared_ptr<ConnState>> conns;
    std::vector<LuaRoute> routes;
    llhttp_settings_t settings{};

    static void alloc(uv_handle_t* h, size_t, uv_buf_t* buf) {
        auto* st = ConnHandle::From(reinterpret_cast<uv_tcp_t*>(h))->owner.get();
        buf->base = st->conn->rbuf;
        buf->len = sizeof(st->conn->rbuf);
    }

    static void onRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
        auto* h = ConnHandle::From(reinterpret_cast<uv_tcp_t*>(stream));
        auto st = h->owner;
        auto* self = st->self;
        if (nread > 0) {
            if (!self || st->conn->closed) return;
            self->resetIdle(st);
            st->conn->pending.append(buf->base, size_t(nread));
            self->read(st);
            return;
        }
        if (nread == 0) {
            return;
        }
        if (self) {
            self->dropConn(st);
        } else if (st->h) {
            st->h->Close();
            st->h = nullptr;
        }
    }

    static void onWrite(uv_write_t* req, int status) {
        auto* w = static_cast<WriteReq*>(req->data);
        auto st = std::move(w->st);
        bool closeAfter = w->closeAfter;
        if (status < 0 && st->self && !st->conn->closed) {
            st->self->Warn("write error: {}", uv_strerror(status));
        }
        delete w;
        if (st->self && !st->conn->closed && (closeAfter || status < 0)) {
            st->self->dropConn(st);
        }
    }

    static void onConnection(uv_stream_t* server, int status) {
        auto* lh = ListenHandle::From(reinterpret_cast<uv_tcp_t*>(server));
        auto* self = lh->owner->self;
        if (!self) {
            return;
        }
        if (status < 0) {
            self->Warn("accept error: {}", uv_strerror(status));
            return;
        }
        auto st = std::shared_ptr<ConnState>(new ConnState);
        st->self = self;
        st->conn = std::make_unique<Conn>();
        auto* c = st->conn.get();
        c->headerLimit = size_t(self->config.max_header_kb.value) * 1024;
        c->bodyLimit = size_t(self->config.max_body_kb.value) * 1024;
        st->h = new ConnHandle(st);
        uv_tcp_init(server->loop, st->h->get());
        int rc = uv_accept(server, reinterpret_cast<uv_stream_t*>(st->h->get()));
        if (rc < 0) {
            self->Warn("accept error: {}", uv_strerror(rc));
            st->h->Close();
            st->h = nullptr;
            return;
        }
        uv_tcp_nodelay(st->h->get(), 1);
        llhttp_init(&st->parser, HTTP_REQUEST, &self->settings);
        st->parser.data = st.get();
        self->conns[st.get()] = st;
        self->resetIdle(st);
        rc = uv_read_start(reinterpret_cast<uv_stream_t*>(st->h->get()), &HttpServer::alloc, &HttpServer::onRead);
        if (rc < 0) {
            self->Warn("read start error: {}", uv_strerror(rc));
            self->dropConn(st);
        }
    }

    void resetIdle(std::shared_ptr<ConnState> const& st) {
        if (st->idle) {
            _Inst->GetLoop()->StopTimer(st->idle);
            st->idle = 0;
        }
        // keep-alive holds sockets open between requests; reap an idle one so a
        // page closed without a goodbye does not pin a slot forever
        st->idle = _Inst->GetLoop()->StartTimer(30000, [st]{
            st->idle = 0;
            if (st->self && !st->conn->closed) {
                st->self->dropConn(st);
            }
        });
    }

    void dropConn(std::shared_ptr<ConnState> const& st) {
        if (st->conn->closed) {
            return;
        }
        st->conn->closed = true;
        conns.erase(st.get());
        if (st->idle) {
            _Inst->GetLoop()->StopTimer(st->idle);
            st->idle = 0;
        }
        if (st->h) {
            st->h->Close();
            st->h = nullptr;
        }
    }

    void shutdown() {
        if (srv) {
            srv->self = nullptr;
        }
        if (listener) {
            listener->Close();
            listener = nullptr;
        }
        auto copy = conns;
        conns.clear();
        for (auto& [key, st] : copy) {
            st->self = nullptr;
            if (st->idle) {
                _Inst->GetLoop()->StopTimer(st->idle);
                st->idle = 0;
            }
            if (st->h) {
                st->h->Close();
                st->h = nullptr;
            }
        }
    }

    // ---- parsing --------------------------------------------------------------

    void read(std::shared_ptr<ConnState> const& st) {
        auto* c = st->conn.get();
        if (c->closed) {
            return;
        }
        auto err = llhttp_execute(&st->parser, c->pending.data(), c->pending.size());
        if (err != HPE_OK) {
            if (c->headerBytes > c->headerLimit) {
                closeWith(st, 431, "request header fields too large\n");
            } else if (c->body.size() > c->bodyLimit) {
                closeWith(st, 413, "request body too large\n");
            } else {
                auto const* reason = llhttp_get_error_reason(&st->parser);
                Warn("malformed request: {}", reason ? reason : "?");
                closeWith(st, 400, "malformed request\n");
            }
            return;
        }
        c->pending.clear();
        while (!c->done.empty()) {
            auto message = std::move(c->done.front());
            c->done.pop_front();
            serve(st, message);
            if (c->closed || !message.keepAlive) {
                return;
            }
        }
    }

    // ---- serving --------------------------------------------------------------

    static http::Request buildRequest(Conn::Message const& message) {
        http::Request r;
        auto method = llhttp_method_name(static_cast<llhttp_method_t>(message.method));
        r.method = method ? method : "?";
        r.target = message.target;
        r.url = message.target;
        auto q = message.target.find('?');
        auto rawPath = q == string::npos ? message.target : message.target.substr(0, q);
        r.path = percentDecode(rawPath, false);
        if (q != string::npos) {
            auto query = string_view(message.target).substr(q + 1);
            while (!query.empty()) {
                auto amp = query.find('&');
                auto part = query.substr(0, amp);
                query = amp == string_view::npos ? string_view() : query.substr(amp + 1);
                if (part.empty()) {
                    continue;
                }
                auto eq = part.find('=');
                auto k = eq == string_view::npos ? part : part.substr(0, eq);
                auto v = eq == string_view::npos ? string_view() : part.substr(eq + 1);
                r.query[percentDecode(k, true)] = percentDecode(v, true);
            }
        }
        for (auto& [name, value] : message.headers) {
            r.headers[name] = value;
        }
        r.body = message.body;
        return r;
    }

    void serve(std::shared_ptr<ConnState> const& st, Conn::Message const& message) {
        st->conn->keepAlive = message.keepAlive;
        auto req = buildRequest(message);
        auto headOnly = req.method == "HEAD";
        for (auto& route : routes) {
            auto match = route.path.back() == '/'
                ? req.path.rfind(route.path, 0) == 0
                : req.path == route.path;
            if (!match) continue;
            http::Response response;
            try {
                if (route.handler) {
                    response = dispatch(route, req);
                } else if (!route.native) {
                    response = http::Response::text("the route's handler is gone\n", 500);
                } else {
                    response = route.native->handle(req);
                }
            } catch (std::exception& e) {
                Warn("route {} failed: {}", route.path, e.what());
                response = http::Response::text(string(e.what()) + "\n", 500);
            }
            write(st, response, headOnly);
            return;
        }
        serveStatic(st, req, headOnly);
    }

    http::Response dispatch(LuaRoute const& route, http::Request const& req) {
        auto L = _Inst->_L;
        auto request = Value::Map(L);
        request.Set("method", Value::From(L, string_view(req.method)));
        request.Set("path", Value::From(L, string_view(req.path)));
        request.Set("url", Value::From(L, string_view(req.url)));
        auto query = Value::Map(L);
        for (auto& [k, v] : req.query) {
            query.Set(k, Value::From(L, v));
        }
        request.Set("query", query);
        auto headers = Value::Map(L);
        for (auto& [k, v] : req.headers) {
            headers.Set(k, Value::From(L, v));
        }
        request.Set("headers", headers);
        request.Set("body", Value::From(L, string_view(req.body)));
        auto value = CallLuaSync(_Inst, route.handler, {request});
        return toResponse(value);
    }

    static string valueBytes(Value const& v) {
        if (v.IsBytes()) {
            auto b = v.get<Bytes>();
            return string(reinterpret_cast<char const*>(b.data()), b.size());
        }
        if (v.IsString()) {
            auto s = v.get<string_view>();
            return string(s);
        }
        return {};
    }

    static http::Response toResponse(Value const& value) {
        if (value.IsString() || value.IsBytes()) {
            return http::Response::text(valueBytes(value));
        }
        http::Response response;
        if (!value.IsTable()) {
            return response;
        }
        if (auto status = value.Get("status"); status.IsNumber()) {
            response.status = status.get<int>();
        }
        if (auto extra = value.Get("headers"); extra.IsValid() && extra.IsTable()) {
            for (auto const& [key, val] : extra.Fields()) {
                response.headers.emplace_back(key, valueBytes(val));
            }
        }
        if (auto contentType = value.Get("content_type"); contentType.IsString()) {
            response.contentType = valueBytes(contentType);
        }
        response.body = valueBytes(value.Get("body"));
        return response;
    }

    void serveStatic(std::shared_ptr<ConnState> const& st, http::Request const& req, bool headOnly) {
        if (req.method != "GET" && req.method != "HEAD") {
            write(st, http::Response::text("only GET and HEAD are served here\n", 405), headOnly);
            return;
        }
        if (root.empty()) {
            write(st, http::Response::text("no route for " + req.target + "\n", 404), headOnly);
            return;
        }
        // percent-decoding turns %2F into '/', so an encoded traversal arrives
        // here as a real ../ and the containment check below refuses it
        auto rootPath = fs::path(root).lexically_normal();
        auto resolved = (rootPath / fs::path(req.path).relative_path()).lexically_normal();
        auto rootIt = rootPath.begin();
        auto resolvedIt = resolved.begin();
        for (; rootIt != rootPath.end(); ++rootIt, ++resolvedIt) {
            if (resolvedIt == resolved.end() || *resolvedIt != *rootIt) {
                write(st, http::Response::text("path escapes the served root\n", 403), headOnly);
                return;
            }
        }
        std::error_code ec;
        if (fs::is_directory(resolved, ec)) {
            resolved /= config.index.value;
        }
        if (!fs::is_regular_file(resolved, ec)) {
            write(st, http::Response::text("not found: " + req.path + "\n", 404), headOnly);
            return;
        }
        http::Response response;
        if (!detail::ReadWholeFile(resolved.string(), response.body)) {
            write(st, http::Response::text("cannot open the file\n", 500), headOnly);
            return;
        }
        response.contentType = ContentType(resolved.string());
        Info("{} {} -> {} bytes", req.method, req.path, response.body.size());
        write(st, response, headOnly);
    }

    void write(std::shared_ptr<ConnState> const& st, http::Response const& response, bool headOnly) {
        if (st->conn->closed || !st->h) {
            return;
        }
        string head;
        head += "HTTP/1.1 " + std::to_string(response.status) + ' '
            + Reason(response.status) + "\r\n";
        if (!response.contentType.empty()) {
            head += "Content-Type: " + response.contentType + "\r\n";
        }
        for (auto& [name, value] : response.headers) {
            head += name + ": " + value + "\r\n";
        }
        // the length describes the entity: a HEAD reply carries the same
        // Content-Length as the GET would, just no body
        head += "Content-Length: " + std::to_string(response.body.size()) + "\r\n";
        head += "Cache-Control: no-cache\r\n";
        head += st->conn->keepAlive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
        head += "\r\n";
        auto* w = new WriteReq;
        w->data.reserve(head.size() + (headOnly || response.status == 204 ? 0 : response.body.size()));
        w->data.insert(w->data.end(), head.begin(), head.end());
        if (!headOnly && response.status != 204) {
            w->data.insert(w->data.end(), response.body.begin(), response.body.end());
        }
        w->st = st;
        w->closeAfter = !st->conn->keepAlive;
        w->req.data = w;
        uv_buf_t b = uv_buf_init(reinterpret_cast<char*>(w->data.data()), unsigned(w->data.size()));
        int rc = uv_write(&w->req, reinterpret_cast<uv_stream_t*>(st->h->get()), &b, 1, &HttpServer::onWrite);
        if (rc < 0) {
            Warn("write error: {}", uv_strerror(rc));
            delete w;
            dropConn(st);
        }
    }

    void closeWith(std::shared_ptr<ConnState> const& st, int status, string body) {
        if (st->conn->closed) {
            return;
        }
        auto response = http::Response::text(std::move(body), status);
        response.contentType = "text/plain";
        st->conn->keepAlive = false;
        write(st, response, false);
    }

    // ---- llhttp callbacks ----------------------------------------------------

    static Conn* conn(llhttp_t* parser) {
        return static_cast<ConnState*>(parser->data)->conn.get();
    }

    void initSettings() {
        llhttp_settings_init(&settings);
        settings.on_url = [](llhttp_t* parser, char const* at, size_t length) {
            auto* c = conn(parser);
            c->target.append(at, length);
            c->headerBytes += length;
            return c->headerBytes > c->headerLimit ? HPE_USER : 0;
        };
        settings.on_header_field = [](llhttp_t* parser, char const* at, size_t length) {
            auto* c = conn(parser);
            if (c->lastPieceWasValue) {
                c->commitHeader();
                c->lastPieceWasValue = false;
            }
            c->field.append(at, length);
            c->headerBytes += length;
            return c->headerBytes > c->headerLimit ? HPE_USER : 0;
        };
        settings.on_header_value = [](llhttp_t* parser, char const* at, size_t length) {
            auto* c = conn(parser);
            c->lastPieceWasValue = true;
            c->value.append(at, length);
            c->headerBytes += length;
            return c->headerBytes > c->headerLimit ? HPE_USER : 0;
        };
        settings.on_headers_complete = [](llhttp_t* parser) {
            conn(parser)->commitHeader();
            return 0;
        };
        settings.on_body = [](llhttp_t* parser, char const* at, size_t length) {
            auto* c = conn(parser);
            c->body.append(at, length);
            return c->body.size() > c->bodyLimit ? HPE_USER : 0;
        };
        settings.on_message_complete = [](llhttp_t* parser) {
            auto* c = conn(parser);
            Conn::Message message;
            message.target = std::move(c->target);
            message.headers = std::move(c->headers);
            message.body = std::move(c->body);
            message.method = llhttp_get_method(parser);
            message.keepAlive = llhttp_should_keep_alive(parser) != 0;
            c->done.push_back(std::move(message));
            c->resetMessage();
            return 0;
        };
    }

public:
    HttpServer(HttpServerConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, "http:" + std::to_string(conf.port)),
               "http_server")
    {
        config = std::move(conf);
        if (!config.root.value.empty()) {
            std::error_code ec;
            auto p = fs::absolute(fs::path(config.root.value), ec).lexically_normal();
            if (!fs::is_directory(p, ec)) {
                Raise("root does not exist or is not a directory: {}", config.root.value);
            }
            root = p.string();
            auto keep = std::max<size_t>(1, fs::path(root).root_path().string().size());
            while (root.size() > keep && (root.back() == '/' || root.back() == '\\')) {
                root.pop_back();
            }
        }
        initSettings();
        auto* loop = UvLoop(_Inst->GetLoop());
        srv = std::shared_ptr<ServerState>(new ServerState);
        srv->self = this;
        listener = new ListenHandle(srv);
        uv_tcp_init(loop, listener->get());
        auto host = config.host.value;
        sockaddr_storage addr{};
        int rc = uv_ip4_addr(host.c_str(), config.port, reinterpret_cast<sockaddr_in*>(&addr));
        sockaddr* sa = rc == 0 ? reinterpret_cast<sockaddr*>(&addr) : nullptr;
        if (!sa && host == "localhost") {
            rc = uv_ip4_addr("127.0.0.1", config.port, reinterpret_cast<sockaddr_in*>(&addr));
            sa = rc == 0 ? reinterpret_cast<sockaddr*>(&addr) : nullptr;
        }
        if (!sa) {
            rc = uv_ip6_addr(host.c_str(), config.port, reinterpret_cast<sockaddr_in6*>(&addr));
            sa = rc == 0 ? reinterpret_cast<sockaddr*>(&addr) : nullptr;
        }
        if (!sa) {
            listener->Close();
            listener = nullptr;
            Raise("could not resolve listen address {}:{}", config.host.value, config.port);
        }
        rc = uv_tcp_bind(listener->get(), sa, 0);
        if (rc < 0) {
            listener->Close();
            listener = nullptr;
            Raise("could not listen on {}:{}: {}", config.host.value, config.port, uv_strerror(rc));
        }
        rc = uv_listen(reinterpret_cast<uv_stream_t*>(listener->get()), 128, &HttpServer::onConnection);
        if (rc < 0) {
            listener->Close();
            listener = nullptr;
            Raise("could not listen on {}:{}: {}", config.host.value, config.port, uv_strerror(rc));
        }
        Info("serving {} on {}:{}", root.empty() ? "<routes only>" : root,
             config.host.value, config.port);
    }

    ~HttpServer() override {
        shutdown();
    }

    void Destroy() override {
        shutdown();
        Worker::Destroy();
    }

    /// Register a handler for `path`: a Lua function or a native
    /// `radapter::http::Handler` (e.g. `page:CreateHttpHandler()`). A path
    /// ending in '/' is a prefix, anything else an exact match. The Lua handler
    /// receives one table ({method, path, url, query, headers, body}) and
    /// returns the response: a string (200 text/plain) or {status, headers,
    /// content_type, body}.
    Value Route(vector<Value> const& args) {
        if (args.size() < 2) {
            Raise("Route(path, handler): expected 2 arguments");
        }
        auto path = args[0].get<string>();
        if (path.empty() || path[0] != '/') {
            Raise("route path must start with '/', got '{}'", path);
        }
        LuaRoute route;
        route.path = path;
        if (args[1].IsFunction()) {
            route.handler = LuaFunction(args[1]);
        } else {
            route.native = http::ToLuaHandler(args[1]);
            if (!route.native) {
                Raise("route {} expects a Lua function or an HTTP handler object", path);
            }
        }
        auto prefix = path.back() == '/';
        routes.push_back(std::move(route));
        Info("route {}{} registered", path, prefix ? " (prefix)" : "");
        return {};
    }

    void OnMsg(Value const& msg) override {
        if (!msg.IsValid()) return;
        Warn("HttpServer takes no messages");
    }
};

}

void radapter::builtin::workers::httpserver(radapter::Instance* inst) {
    inst->RegisterWorker<httpsrv::HttpServer>("HttpServer", {
        {"Route", AsExtraMethod<&httpsrv::HttpServer::Route>},
    });
    inst->RegisterSchema<httpsrv::HttpServerConfig>("HttpServer");
}
