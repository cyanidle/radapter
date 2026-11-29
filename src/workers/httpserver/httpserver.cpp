#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "radapter/http_handler.hpp"
#include "builtin.hpp"
#include <QHttpServer>
#include <QHttpServerRequest>
#include <QHttpServerResponder>
#include <QHttpServerResponse>
#include <QTcpServer>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QUrl>
#include <QUrlQuery>
#include <array>
#include <vector>

namespace radapter::httpsrv {

struct HttpServerConfig : WorkerConfig {
    uint16_t port;

    WithDefault<std::string> host = "0.0.0.0";
    /// Directory served as static files; empty serves routes only.
    WithDefault<std::string> root;
    WithDefault<std::string> index = "index.html";
};

RAD_DESCRIBE(HttpServerConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(port);
    RAD_MEMBER(host);
    RAD_MEMBER(root);
    RAD_MEMBER(index);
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

static QString MethodName(QHttpServerRequest::Method method) {
    using Method = QHttpServerRequest::Method;
    switch (method) {
    case Method::Get: return "GET";
    case Method::Head: return "HEAD";
    case Method::Post: return "POST";
    case Method::Put: return "PUT";
    case Method::Delete: return "DELETE";
    case Method::Patch: return "PATCH";
    case Method::Options: return "OPTIONS";
    case Method::Connect: return "CONNECT";
    case Method::Trace: return "TRACE";
    default: return "UNKNOWN";
    }
}

class HttpServer : public Worker {
    Q_OBJECT

    HttpServerConfig config;
    QHttpServer* http = nullptr;
    QTcpServer* tcp = nullptr;
    QString root;

    struct LuaRoute {
        QString path;
        LuaFunction handler;
        http::Handler* native = nullptr;
    };
    std::vector<LuaRoute> routes;
public:
    HttpServer(HttpServerConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, QString("http:%1").arg(conf.port)),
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
        // QAbstractHttpServer has no listen() anymore: the TCP listener is ours,
        // handed to the HTTP server after it is up
        tcp = new QTcpServer(this);
        if (!tcp->listen(QHostAddress(QString::fromStdString(config.host)), config.port)) {
            Raise("could not listen on {}:{}", config.host.value, config.port);
        }
        http = new QHttpServer(this);
        if (!http->bind(tcp)) {
            Raise("could not bind the HTTP server to its TCP listener");
        }
        // no catch-all route: requests no Lua route claims land here, which
        // serves the static root (or answers 404 when there is none)
        http->setMissingHandler(this, [this](QHttpServerRequest const& req, QHttpServerResponder& responder) {
            serve(req, responder);
        });
        auto where = root.isEmpty() ? QStringLiteral("<routes only>") : root;
        Info("serving {} on {}:{}", where, config.host.value, config.port);
    }

    /// Register a handler for `path`: a Lua function or a native
    /// `radapter::http::Handler` (e.g. `qml:CreateHttpHandler()`). A path ending
    /// in '/' is a prefix, anything else an exact match. The Lua handler
    /// receives one table ({method, path, url, query, headers, body}) and
    /// returns the response: a string (200 text/plain) or {status, headers,
    /// content_type, body}.
    QVariant Route(QVariantList args) {
        auto path = args.value(0).toString();
        if (!path.startsWith('/')) {
            Raise("route path must start with '/', got '{}'", path.toStdString());
        }
        LuaRoute route;
        route.path = path;
        route.handler = args.value(1).value<LuaFunction>();
        if (!route.handler) {
            auto object = args.value(1).value<QObject*>();
            route.native = dynamic_cast<http::Handler*>(object);
            if (!route.native) {
                Raise("route {} expects a Lua function or an HTTP handler object",
                      path.toStdString());
            }
        }
        routes.push_back(std::move(route));
        Info("route {}{} registered", path.toStdString(),
             path.endsWith('/') ? " (prefix)" : "");
        return {};
    }

    void OnMsg(QVariant const& msg) override {
        if (!msg.isValid()) return;
        Warn("HttpServer takes no messages");
    }

private:
    QHttpServerResponse dispatch(LuaRoute const& route, QHttpServerRequest const& req) {
        using StatusCode = QHttpServerResponder::StatusCode;
        QVariantMap query;
        for (auto& item : req.query().queryItems()) {
            query.insert(item.first, item.second);
        }
        QVariantMap headers;
        auto const& in = req.headers();
        for (auto i = 0; i < in.size(); ++i) {
            headers.insert(QString::fromUtf8(in.nameAt(i)), QString::fromUtf8(in.valueAt(i)));
        }
        QVariantMap request{
            {"method", MethodName(req.method())},
            {"path", req.url().path()},
            {"url", req.url().toString()},
            {"query", query},
            {"headers", headers},
            {"body", QString::fromUtf8(req.body())},
        };
        QVariant value;
        try {
            value = CallLuaSync(_Inst, route.handler, {request});
        } catch (std::exception& e) {
            return QHttpServerResponse(QString(e.what()) + "\n", StatusCode::InternalServerError);
        }
        return toResponse(value);
    }

    static QHttpServerResponse toResponse(QVariant const& value) {
        using StatusCode = QHttpServerResponder::StatusCode;
        auto type = value.metaType().id();
        if (type == QMetaType::QString || type == QMetaType::QByteArray) {
            return QHttpServerResponse(QByteArray("text/plain; charset=utf-8"),
                                       value.toByteArray(),
                                       StatusCode::Ok);
        }
        auto map = value.toMap();
        auto status = static_cast<StatusCode>(map.value("status", 200).toInt());
        QHttpHeaders headers;
        auto extra = map.value("headers").toMap();
        for (auto it = extra.begin(); it != extra.end(); ++it) {
            headers.append(it.key().toUtf8(), it.value().toString().toUtf8());
        }
        if (auto ct = map.value("content_type").toString(); !ct.isEmpty()) {
            headers.append(QHttpHeaders::WellKnownHeader::ContentType, ct);
        }
        QHttpServerResponse response(map.value("body").toByteArray(), status);
        response.setHeaders(headers);
        return response;
    }

    void serve(QHttpServerRequest const& req, QHttpServerResponder& responder) {
        auto path = req.url().path();
        for (auto& route: routes) {
            auto match = route.path.endsWith('/')
                ? path.startsWith(route.path)
                : path == route.path;
            if (!match) continue;
            try {
                if (route.native) {
                    responder.sendResponse(route.native->handle(req));
                } else {
                    responder.sendResponse(dispatch(route, req));
                }
            } catch (std::exception& e) {
                replyText(responder, QHttpServerResponder::StatusCode::InternalServerError,
                          (QString(e.what()) + "\n").toUtf8());
            }
            return;
        }
        auto method = req.method();
        if (method != QHttpServerRequest::Method::Get
                && method != QHttpServerRequest::Method::Head) {
            replyText(responder, QHttpServerResponder::StatusCode::MethodNotAllowed,
                      "only GET and HEAD are served\n");
            return;
        }
        if (root.isEmpty()) {
            replyText(responder, QHttpServerResponder::StatusCode::NotFound,
                      "no route for " + path.toUtf8() + "\n");
            return;
        }
        // FullyDecoded turns %2F into '/', so an encoded traversal arrives here
        // as a real ../ and the containment check below refuses it
        auto decoded = req.url().path(QUrl::FullyDecoded);
        // the only rule that matters: the cleaned path must stay inside root
        auto cleaned = QDir::cleanPath(root + "/" + decoded);
        if (!cleaned.startsWith(root + "/") && cleaned != root) {
            replyText(responder, QHttpServerResponder::StatusCode::Forbidden,
                      "path escapes the served root\n");
            return;
        }
        auto resolved = cleaned;
        QFileInfo info(resolved);
        if (info.isDir()) {
            resolved = QDir(resolved).filePath(QString::fromStdString(config.index.value));
            info = QFileInfo(resolved);
        }
        if (!info.exists() || !info.isFile()) {
            replyText(responder, QHttpServerResponder::StatusCode::NotFound,
                      ("not found: " + decoded + "\n").toUtf8());
            return;
        }
        QFile file(resolved);
        if (!file.open(QIODevice::ReadOnly)) {
            replyText(responder, QHttpServerResponder::StatusCode::InternalServerError,
                      "cannot open the file\n");
            return;
        }
        auto body = file.readAll();
        file.close();
        Info("GET {} -> {} bytes", decoded, body.size());
        QHttpHeaders headers;
        headers.append(QHttpHeaders::WellKnownHeader::ContentType, ContentType(resolved));
        headers.append(QHttpHeaders::WellKnownHeader::CacheControl, "no-cache");
        if (method == QHttpServerRequest::Method::Head) {
            // Qt 6.10 always writes the body for HEAD and always appends its own
            // Content-Length, so the only body-less reply is headers-only — at
            // the price of Content-Length: 0 instead of the file size
            responder.write(headers, QHttpServerResponder::StatusCode::Ok);
        } else {
            responder.write(body, headers, QHttpServerResponder::StatusCode::Ok);
        }
    }

    void replyText(QHttpServerResponder& responder, QHttpServerResponder::StatusCode status,
                   QByteArray const& body)
    {
        QHttpHeaders headers;
        headers.append(QHttpHeaders::WellKnownHeader::ContentType, "text/plain");
        headers.append(QHttpHeaders::WellKnownHeader::CacheControl, "no-cache");
        responder.write(body, headers, status);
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
