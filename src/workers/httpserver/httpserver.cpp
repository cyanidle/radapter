#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "radapter/http_handler.hpp"
#include "radapter/json.hpp"
#include "builtin.hpp"
#include <llhttp.h>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <array>
#include <chrono>
#include <deque>
#include <map>
#include <memory>
#include <vector>

// An HTTP/1.1 server on Qt's TCP sockets, parsed by llhttp (the parser Node.js
// uses). The parser is what makes the framing details trustworthy: keep-alive,
// pipelining, chunked request bodies and HEAD (headers with the real
// Content-Length, no body) all come from the grammar instead of a hand-rolled
// scan for "\r\n\r\n" — and the server needs no Qt HTTP module.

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

static QByteArray ContentType(QString const& path) {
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
    auto suffix = QFileInfo(path).suffix().toLower().toUtf8();
    for (auto& t: types) {
        if (suffix == t.first) return QByteArray(t.second);
    }
    return QByteArray("application/octet-stream");
}

static QByteArray Reason(int status) {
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

/// Per-connection parser state: llhttp delivers a message in pieces, so the
/// pieces are accumulated here until the message completes.
struct Connection {
    QTcpSocket* socket = nullptr;
    llhttp_t parser{};
    QByteArray pending;          //!< bytes not yet fed to the parser
    QByteArray target;
    QByteArray field;
    QByteArray value;
    std::vector<std::pair<QByteArray, QByteArray>> headers;
    QByteArray body;
    bool lastPieceWasValue = false;
    bool keepAlive = true;      //!< of the message being served
    size_t headerBytes = 0;
    size_t headerLimit = 64 * 1024;
    size_t bodyLimit = 8 * 1024 * 1024;

    /// One parsed request, queued when the parser finishes it: a buffer may
    /// carry several (pipelining), and they are served in order.
    struct Message {
        QByteArray target;
        std::vector<std::pair<QByteArray, QByteArray>> headers;
        QByteArray body;
        int method = 0;
        bool keepAlive = true;
    };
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
        if (field.isEmpty()) return;
        auto name = field.toLower();
        headers.emplace_back(name, value);
        field.clear();
        value.clear();
    }
};

class HttpServer : public Worker {
    Q_OBJECT

    HttpServerConfig config;
    QTcpServer* server = nullptr;
    QString root;
    std::map<QTcpSocket*, std::unique_ptr<Connection>> connections;
    std::map<QTcpSocket*, QTimer*> idles;

    struct LuaRoute {
        QString path;
        LuaFunction handler;
        http::Handler* native = nullptr;
        QPointer<QObject> owner;
    };
    std::vector<LuaRoute> routes;

    llhttp_settings_t settings{};
public:
    HttpServer(HttpServerConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, "http:" + std::to_string(conf.port)),
               "http_server")
    {
        config = std::move(conf);
        if (!config.root.value.empty()) {
            auto rootInfo = QFileInfo(QString::fromStdString(config.root));
            if (!rootInfo.exists() || !rootInfo.isDir()) {
                Raise("root does not exist or is not a directory: {}", config.root);
            }
            root = rootInfo.absoluteFilePath();
        }
        initSettings();
        server = new QTcpServer(this);
        if (!server->listen(QHostAddress(QString::fromStdString(config.host)), config.port)) {
            Raise("could not listen on {}:{}", config.host.value, config.port);
        }
        connect(server, &QTcpServer::newConnection, this, [this]{
            while (server->hasPendingConnections()) accept(server->nextPendingConnection());
        });
        auto where = root.isEmpty() ? QStringLiteral("<routes only>") : root;
        Info("serving {} on {}:{}", where, config.host.value, config.port);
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
        auto pathStr = args[0].get<string>();
        auto path = QString::fromStdString(pathStr);
        if (!path.startsWith('/')) {
            Raise("route path must start with '/', got '{}'", pathStr);
        }
        LuaRoute route;
        route.path = path;
        if (args[1].IsFunction()) {
            route.handler = LuaFunction(args[1]);
        } else {
            auto object = builtin::help::ToQObject(args[1]);
            route.native = dynamic_cast<http::Handler*>(object);
            if (!route.native) {
                Raise("route {} expects a Lua function or an HTTP handler object", pathStr);
            }
            route.owner = object;
        }
        routes.push_back(std::move(route));
        Info("route {}{} registered", pathStr,
             path.endsWith('/') ? " (prefix)" : "");
        return {};
    }

    void OnMsg(Value const& msg) override {
        if (!msg.IsValid()) return;
        Warn("HttpServer takes no messages");
    }

private:
    // ---- llhttp callbacks ----------------------------------------------------

    static Connection* conn(llhttp_t* parser) {
        return static_cast<Connection*>(parser->data);
    }

    void initSettings() {
        llhttp_settings_init(&settings);
        settings.on_url = [](llhttp_t* parser, char const* at, size_t length) {
            auto* c = conn(parser);
            c->target.append(at, int(length));
            c->headerBytes += length;
            return c->headerBytes > size_t(c->headerLimit) ? HPE_USER : 0;
        };
        settings.on_header_field = [](llhttp_t* parser, char const* at, size_t length) {
            auto* c = conn(parser);
            if (c->lastPieceWasValue) {
                c->commitHeader();
                c->lastPieceWasValue = false;
            }
            c->field.append(at, int(length));
            c->headerBytes += length;
            return c->headerBytes > size_t(c->headerLimit) ? HPE_USER : 0;
        };
        settings.on_header_value = [](llhttp_t* parser, char const* at, size_t length) {
            auto* c = conn(parser);
            c->lastPieceWasValue = true;
            c->value.append(at, int(length));
            c->headerBytes += length;
            return c->headerBytes > size_t(c->headerLimit) ? HPE_USER : 0;
        };
        settings.on_headers_complete = [](llhttp_t* parser) {
            conn(parser)->commitHeader();
            return 0;
        };
        settings.on_body = [](llhttp_t* parser, char const* at, size_t length) {
            auto* c = conn(parser);
            c->body.append(at, int(length));
            return c->body.size() > c->bodyLimit ? HPE_USER : 0;
        };
        settings.on_message_complete = [](llhttp_t* parser) {
            auto* c = conn(parser);
            Connection::Message message;
            message.target = c->target;
            message.headers = std::move(c->headers);
            message.body = std::move(c->body);
            message.method = llhttp_get_method(parser);
            message.keepAlive = llhttp_should_keep_alive(parser) != 0;
            c->done.push_back(std::move(message));
            c->resetMessage();
            c->headers.clear();
            c->body.clear();
            return 0;
        };
    }

    // ---- connection lifecycle -------------------------------------------------

    void accept(QTcpSocket* socket) {
        socket->setParent(this);
        auto owner = std::make_unique<Connection>();
        owner->socket = socket;
        owner->headerLimit = config.max_header_kb.value * 1024;
        owner->bodyLimit = size_t(config.max_body_kb.value) * 1024;
        auto* c = owner.get();
        connections[socket] = std::move(owner);
        llhttp_init(&c->parser, HTTP_REQUEST, &settings);
        c->parser.data = c;
        // keep-alive holds sockets open between requests; reap an idle one so a
        // page closed without a goodbye does not pin a slot forever
        auto idle = new QTimer(socket);
        idle->setInterval(std::chrono::seconds{30});
        connect(idle, &QTimer::timeout, this, [socket]{ socket->disconnectFromHost(); });
        idle->start();
        idles[socket] = idle;
        connect(socket, &QTcpSocket::disconnected, this, [this, socket]{ drop(socket); });
        connect(socket, &QTcpSocket::errorOccurred, this, [this, socket](QAbstractSocket::SocketError){
            drop(socket);
        });
        connect(socket, &QTcpSocket::readyRead, this, [this, socket]{ read(socket); });
    }

    void drop(QTcpSocket* socket) {
        connections.erase(socket);
        idles.erase(socket);
        socket->deleteLater();
    }

    // ---- parsing --------------------------------------------------------------

    void read(QTcpSocket* socket) {
        auto it = connections.find(socket);
        if (it == connections.end()) return;
        auto* c = it->second.get();
        if (auto* idle = idles[socket]) idle->start();
        c->pending += socket->readAll();
        if (c->pending.isEmpty()) return;
        auto const* base = c->pending.constData();
        auto size = size_t(c->pending.size());
        auto err = llhttp_execute(&c->parser, base, size);
        if (err != HPE_OK) {
            if (c->headerBytes > c->headerLimit) {
                closeWith(socket, 431, "request header fields too large\n");
            } else if (c->body.size() > c->bodyLimit) {
                closeWith(socket, 413, "request body too large\n");
            } else {
                auto const* reason = llhttp_get_error_reason(&c->parser);
                Warn("malformed request from {}: {}",
                     socket->peerAddress().toString().toStdString(), reason ? reason : "?");
                closeWith(socket, 400, "malformed request\n");
            }
            return;
        }
        c->pending.clear();
        while (!c->done.empty()) {
            auto message = std::move(c->done.front());
            c->done.pop_front();
            serve(c, message);
            if (!message.keepAlive) return;
        }
    }

    // ---- serving --------------------------------------------------------------

    http::Request request(Connection::Message const& message) {
        http::Request r;
        auto method = llhttp_method_name(static_cast<llhttp_method_t>(message.method));
        r.method = QByteArray(method ? method : "?");
        r.target = message.target;
        r.url = QUrl::fromEncoded(message.target);
        r.path = r.url.path();
        if (!r.url.query().isEmpty()) {
            for (auto& item: QUrlQuery(r.url).queryItems(QUrl::FullyDecoded)) {
                r.query.insert(item.first, item.second);
            }
        }
        for (auto& header: message.headers) {
            r.headers.insert(QString::fromUtf8(header.first), QString::fromUtf8(header.second));
        }
        r.body = message.body;
        return r;
    }

    void serve(Connection* c, Connection::Message const& message) {
        c->keepAlive = message.keepAlive;
        auto req = request(message);
        auto headOnly = req.method == "HEAD";
        for (auto& route: routes) {
            auto match = route.path.endsWith('/')
                ? req.path.startsWith(route.path)
                : req.path == route.path;
            if (!match) continue;
            http::Response response;
            try {
                if (!route.native) {
                    response = dispatch(route, req);
                } else if (route.owner.isNull()) {
                    response = http::Response::text("the route's handler is gone\n", 500);
                } else {
                    response = route.native->handle(req);
                }
            } catch (std::exception& e) {
                Warn("route {} failed: {}", route.path.toStdString(), e.what());
                response = http::Response::text(QByteArray(e.what()) + "\n", 500);
            }
            write(c, response, headOnly);
            return;
        }
        serveStatic(c, req, headOnly);
    }

    http::Response dispatch(LuaRoute const& route, http::Request const& req) {
        QVariantMap request{
            {"method", QString::fromUtf8(req.method)},
            {"path", req.path},
            {"url", QString::fromUtf8(QUrl::fromEncoded(req.target).toEncoded())},
            {"query", req.query},
            {"headers", req.headers},
            {"body", QString::fromUtf8(req.body)},
        };
        auto value = CallLuaSync(_Inst, route.handler, {FromQVariant(_Inst->_L, request)});
        return toResponse(value);
    }

    static QByteArray toBytes(Value const& v) {
        if (v.IsBytes()) {
            auto b = v.get<Bytes>();
            return QByteArray(reinterpret_cast<char const*>(b.data()), int(b.size()));
        }
        if (v.IsString()) {
            auto s = v.get<string_view>();
            return QByteArray(s.data(), int(s.size()));
        }
        return {};
    }

    static http::Response toResponse(Value const& value) {
        if (value.IsString() || value.IsBytes()) {
            return http::Response::text(toBytes(value));
        }
        http::Response response;
        if (!value.IsTable()) {
            return response;
        }
        if (auto status = value.Get("status"); status.IsNumber()) {
            response.status = status.get<int>();
        }
        if (auto extra = value.Get("headers"); extra.IsMap()) {
            for (auto const& [key, val] : extra.Fields()) {
                response.headers.append({QByteArray(key.data(), int(key.size())), toBytes(val)});
            }
        }
        if (auto contentType = value.Get("content_type"); contentType.IsString()) {
            response.contentType = toBytes(contentType);
        }
        response.body = toBytes(value.Get("body"));
        return response;
    }

    void serveStatic(Connection* c, http::Request const& req, bool headOnly) {
        if (req.method != "GET" && req.method != "HEAD") {
            write(c, http::Response::text("only GET and HEAD are served here\n", 405), headOnly);
            return;
        }
        if (root.isEmpty()) {
            write(c, http::Response::text("no route for " + req.target + "\n", 404), headOnly);
            return;
        }
        // QUrl::FullyDecoded turns %2F into '/', so an encoded traversal arrives
        // here as a real ../ and the containment check below refuses it
        auto decoded = req.url.path(QUrl::FullyDecoded);
        auto cleaned = QDir::cleanPath(root + "/" + decoded);
        if (!cleaned.startsWith(root + "/") && cleaned != root) {
            write(c, http::Response::text("path escapes the served root\n", 403), headOnly);
            return;
        }
        auto resolved = cleaned;
        QFileInfo info(resolved);
        if (info.isDir()) {
            resolved = QDir(resolved).filePath(QString::fromStdString(config.index.value));
            info = QFileInfo(resolved);
        }
        if (!info.exists() || !info.isFile()) {
            write(c, http::Response::text(("not found: " + decoded + "\n").toUtf8(), 404), headOnly);
            return;
        }
        QFile file(resolved);
        if (!file.open(QIODevice::ReadOnly)) {
            write(c, http::Response::text("cannot open the file\n", 500), headOnly);
            return;
        }
        http::Response response;
        response.contentType = ContentType(resolved);
        response.body = file.readAll();
        file.close();
        Info("{} {} -> {} bytes", QString::fromUtf8(req.method).toStdString(),
             decoded.toStdString(), response.body.size());
        write(c, response, headOnly);
    }

    void write(Connection* c, http::Response const& response, bool headOnly) {
        auto* socket = c->socket;
        QByteArray head;
        head += "HTTP/1.1 " + QByteArray::number(response.status) + ' '
            + Reason(response.status) + "\r\n";
        if (!response.contentType.isEmpty()) {
            head += "Content-Type: " + response.contentType + "\r\n";
        }
        for (auto& header: response.headers) {
            head += header.first + ": " + header.second + "\r\n";
        }
        // the length describes the entity: a HEAD reply carries the same
        // Content-Length as the GET would, just no body
        head += "Content-Length: " + QByteArray::number(response.body.size()) + "\r\n";
        head += "Cache-Control: no-cache\r\n";
        head += c->keepAlive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
        head += "\r\n";
        socket->write(head);
        if (!headOnly && response.status != 204) {
            socket->write(response.body);
        }
        if (!c->keepAlive) socket->disconnectFromHost();
    }

    void closeWith(QTcpSocket* socket, int status, char const* body) {
        if (auto it = connections.find(socket); it != connections.end()) {
            it->second->keepAlive = false;
            auto response = http::Response::text(body, status);
            auto head = QByteArray("HTTP/1.1 " + QByteArray::number(status) + ' '
                                   + Reason(status) + "\r\nContent-Type: text/plain\r\n"
                                   "Content-Length: " + QByteArray::number(response.body.size())
                                   + "\r\nConnection: close\r\n\r\n");
            socket->write(head);
            socket->write(response.body);
        }
        socket->disconnectFromHost();
    }
};

}

void radapter::builtin::workers::httpserver(radapter::Instance* inst) {
    inst->RegisterWorker<httpsrv::HttpServer>("HttpServer", {
        {"Route", AsExtraMethod<&httpsrv::HttpServer::Route>},
    });
    inst->RegisterSchema<httpsrv::HttpServerConfig>("HttpServer");
}

#include "httpserver.moc"
