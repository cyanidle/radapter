#include "radapter/radapter.hpp"
#include "builtin.hpp"
#include <QTcpServer>
#include <QTcpSocket>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QUrl>
#include <array>
#include <map>

namespace radapter::fsrv {

struct FileServerConfig : WorkerConfig {
    uint16_t port;

    WithDefault<std::string> host = "0.0.0.0";
    std::string root;
    WithDefault<std::string> index = "index.html";
    WithDefault<int> max_request_kb = 16;
};

RAD_DESCRIBE(FileServerConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(port);
    RAD_MEMBER(host);
    RAD_MEMBER(root);
    RAD_MEMBER(index);
    RAD_MEMBER(max_request_kb);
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

class FileServer : public Worker {
    Q_OBJECT

    FileServerConfig config;
    QTcpServer* server = nullptr;
    QString root;
    std::map<QTcpSocket*, QByteArray> buffers;
public:
    FileServer(FileServerConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, QString("files:%1").arg(conf.port)),
               "file_server")
    {
        config = std::move(conf);
        auto rootInfo = QFileInfo(QString::fromStdString(config.root));
        if (!rootInfo.exists() || !rootInfo.isDir()) {
            Raise("root does not exist or is not a directory: {}", config.root);
        }
        root = rootInfo.absoluteFilePath();
        server = new QTcpServer(this);
        if (!server->listen(QHostAddress(QString::fromStdString(config.host)), config.port)) {
            Raise("could not listen on {}:{}", config.host.value, config.port);
        }
        Info("serving {} on {}:{}", root, config.host.value, config.port);
        connect(server, &QTcpServer::newConnection, this, [this]{
            while (server->hasPendingConnections()) {
                accept(server->nextPendingConnection());
            }
        });
    }

    void OnMsg(QVariant const& msg) override {
        if (!msg.isValid()) return;
        Warn("FileServer takes no messages");
    }

private:
    void accept(QTcpSocket* sock) {
        sock->setParent(this);
        buffers[sock] = QByteArray();
        connect(sock, &QTcpSocket::disconnected, this, [this, sock]{
            buffers.erase(sock);
            sock->deleteLater();
        });
        connect(sock, &QTcpSocket::errorOccurred, this, [this, sock](QAbstractSocket::SocketError){
            buffers.erase(sock);
            sock->deleteLater();
        });
        connect(sock, &QTcpSocket::readyRead, this, [this, sock]{
            read(sock);
        });
    }

    void read(QTcpSocket* sock) {
        auto& buffer = buffers[sock];
        buffer += sock->readAll();
        if (buffer.size() > config.max_request_kb.value * 1024) {
            respond(sock, 431, "Request Header Fields Too Large", "text/plain", "request too large\n");
            return;
        }
        auto headerEnd = buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) return;
        auto request = QString::fromUtf8(buffer.left(headerEnd));
        buffer.clear();
        handle(sock, request);
    }

    void handle(QTcpSocket* sock, QString const& request) {
        auto lines = request.split("\r\n");
        auto parts = lines.value(0).split(' ');
        if (parts.size() != 3 || !parts.value(2).startsWith("HTTP/")) {
            respond(sock, 400, "Bad Request", "text/plain", "malformed request line\n");
            return;
        }
        auto method = parts.value(0);
        if (method != "GET" && method != "HEAD") {
            respond(sock, 405, "Method Not Allowed", "text/plain", "only GET and HEAD are served\n");
            return;
        }
        auto target = parts.value(1).section('?', 0, 0);
        auto decoded = QUrl::fromPercentEncoding(target.toUtf8());
        // the only rule that matters: the cleaned path must stay inside root
        auto cleaned = QDir::cleanPath(root + "/" + decoded);
        if (!cleaned.startsWith(root + "/") && cleaned != root) {
            respond(sock, 403, "Forbidden", "text/plain", "path escapes the served root\n");
            return;
        }
        auto path = cleaned;
        QFileInfo info(path);
        if (info.isDir()) {
            path = QDir(path).filePath(QString::fromStdString(config.index.value));
            info = QFileInfo(path);
        }
        if (!info.exists() || !info.isFile()) {
            respond(sock, 404, "Not Found", "text/plain",
                    ("not found: " + decoded + "\n").toUtf8());
            return;
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            respond(sock, 500, "Internal Server Error", "text/plain", "cannot open the file\n");
            return;
        }
        auto body = file.readAll();
        file.close();
        Info("GET {} -> {} bytes", decoded, body.size());
        respond(sock, 200, "OK", ContentType(path), body, method == "HEAD");
    }

    void respond(QTcpSocket* sock, int status, char const* reason,
                 QByteArray const& type, QByteArray const& body, bool headOnly = false)
    {
        auto header = QString("HTTP/1.1 %1 %2\r\n"
                              "Content-Type: %3\r\n"
                              "Content-Length: %4\r\n"
                              "Cache-Control: no-cache\r\n"
                              "Connection: close\r\n"
                              "\r\n")
                          .arg(status)
                          .arg(reason)
                          .arg(QString::fromUtf8(type))
                          .arg(body.size());
        sock->write(header.toUtf8());
        if (!headOnly) sock->write(body);
        sock->disconnectFromHost();
    }
};

}

void radapter::builtin::workers::fileserver(radapter::Instance* inst) {
    inst->RegisterWorker<fsrv::FileServer>("FileServer");
    inst->RegisterSchema<fsrv::FileServerConfig>("FileServer");
}

#include "fileserver.moc"
