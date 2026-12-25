#include "radapter/radapter.hpp"
#include "radapter/json.hpp"
#include "builtin.hpp"
#include "../../zlib_util.hpp"
#include <QWebSocketServer>
#include <QWebSocket>
#include <QFile>
#include <QSslKey>
#include <QSslCertificate>
#include <QTimer>
#include <qmetaobject.h>
#include <map>
#include <json_view/json_view.hpp>
#include <json_view/parse.hpp>
#include <json_view/dump.hpp>

namespace radapter::ws {

static QSslConfiguration CreateSslConfiguration(string cert_file, string key_file)
{
    auto fcert = QFile(QString::fromStdString(cert_file));
    if (!fcert.open(QIODevice::ReadOnly)) {
        Raise("could not open certificate file: {}", cert_file);
    }
    auto fpkey = QFile(QString::fromStdString(key_file));
    if (!fpkey.open(QIODevice::ReadOnly)) {
        Raise("could not open key file: {}", key_file);
    }

    auto cert = QSslCertificate(&fcert, QSsl::Pem);
    auto pkey = QSslKey(&fpkey, QSsl::Rsa, QSsl::Pem);

    fcert.close();
    fpkey.close();

    // TODO: Verify

    auto ssl = QSslConfiguration();
    ssl.setPeerVerifyMode(QSslSocket::VerifyNone);
    ssl.setLocalCertificate(cert);
    ssl.setPrivateKey(pkey);

    return ssl;
}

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

static QByteArray toQByteArray(vector<uint8_t> const& bytes) {
    return QByteArray(reinterpret_cast<char const*>(bytes.data()), qsizetype(bytes.size()));
}

static std::optional<Value> recvFrom(QWebSocket* sock, Worker* self, WsConfig const& config, QByteArray msg, lua_State* L) {
    try {
        vector<uint8_t> payload(msg.begin(), msg.end());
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
        self->Error("Error receiving from ({}:{}): {}",
              sock->peerAddress().toString().toStdString(),
              sock->peerPort(), e.what());
        return std::nullopt;
    }
}

class Server : public Worker {
    Q_OBJECT

    WsServerConfig config;
    QWebSocketServer* server = nullptr;
    std::map<QString, QWebSocket*> socks;
public:
    Server(WsServerConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, fmt::format("{}:{}", conf.host.value, conf.port)),
               "ws_server")
    {
        config = std::move(conf);
        optional<QSslConfiguration> ssl;
        if (config.cert_file.value.size() || config.key_file.value.size()) {
            ssl = CreateSslConfiguration(config.cert_file, config.key_file);
        }
        auto mode = ssl ? QWebSocketServer::SecureMode : QWebSocketServer::NonSecureMode;
        server = new QWebSocketServer(QString::fromStdString(config.origin), mode, this);
        if (ssl) {
            server->setSslConfiguration(*ssl);
        }
        if (!server->listen(QHostAddress(QString::fromStdString(config.host)), config.port)) {
            Raise("could not listen on: {}:{}", config.host.value, config.port);
        }
        Info("listening on {}:{}", config.host.value, config.port);
        connect(server, &QWebSocketServer::newConnection, this, [this]{
            while(server->hasPendingConnections()) {
                accept(server->nextPendingConnection());
            }
        });
    }

    void sendMsg(QWebSocket* sock, vector<uint8_t> const& bytes) {
        if (isBinary(config)) {
            sock->sendBinaryMessage(toQByteArray(bytes));
        } else {
            sock->sendTextMessage(QString::fromUtf8(reinterpret_cast<char const*>(bytes.data()), qsizetype(bytes.size())));
        }
    }

    void OnMsg(Value const& raw) override {
        if (config.per_client && raw.IsMap()) {
            bool targeted = false;
            for (auto& [key, val] : raw.Fields()) {
                auto sockIt = socks.find(QString::fromStdString(key));
                if (sockIt != socks.end()) {
                    targeted = true;
                    sendMsg(sockIt->second, prepareMsg(config, val));
                }
            }
            if (targeted) return;
        }
        auto toSend = prepareMsg(config, raw);
        for (auto& [_, cli]: socks) sendMsg(cli, toSend);
    }

    void accept(QWebSocket* sock) {
        auto addrStr = fmt::format("{}:{}", sock->peerAddress().toString().toStdString(), sock->peerPort());
        auto addr = QString::fromStdString(addrStr);
        sock->setParent(this);
        sock->setObjectName(addr);
        Info("new client {}", addrStr);
        socks[addr] = sock;
        auto L = _Inst->_L;
        auto connected = Value::Map(L);
        connected.Set("connected", Value::From(L, string_view(addrStr)));
        emit SendEvent(connected);
        connect(sock, &QWebSocket::disconnected, this, [this, sock, addr, addrStr]{
            Warn("client disconnected {}", addrStr);
            auto L = _Inst->_L;
            auto disconnected = Value::Map(L);
            disconnected.Set("disconnected", Value::From(L, string_view(addrStr)));
            emit SendEvent(disconnected);
            sock->deleteLater();
        });
        connect(sock, &QWebSocket::textMessageReceived, this, [this, sock, addrStr](QString const& msg){
            auto payload = recvFrom(sock, this, config, msg.toUtf8(), _Inst->_L);
            if (!payload) return;
            if (config.per_client) {
                auto wrapped = Value::Map(_Inst->_L);
                wrapped.Set(addrStr, *payload);
                emit SendMsg(wrapped);
            } else {
                emit SendMsg(*payload);
            }
        });
        connect(sock, &QWebSocket::binaryMessageReceived, this, [this, sock, addrStr](QByteArray const& msg){
            auto payload = recvFrom(sock, this, config, msg, _Inst->_L);
            if (!payload) return;
            if (config.per_client) {
                auto wrapped = Value::Map(_Inst->_L);
                wrapped.Set(addrStr, *payload);
                emit SendMsg(wrapped);
            } else {
                emit SendMsg(*payload);
            }
        });
        connect(sock, &QWebSocket::destroyed, this, [this, addr]{
            socks.erase(addr);
        });
    }
};

class Client : public Worker {
    Q_OBJECT

    WsClientConfig config;
    QWebSocket* sock;
public:
    Client(WsClientConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, conf.url), "ws_client")
    {
        config = std::move(conf);
        optional<QSslConfiguration> ssl;
        if (config.cert_file.value.size() || config.key_file.value.size()) {
            ssl = CreateSslConfiguration(config.cert_file, config.key_file);
        }
        sock = new QWebSocket(QString::fromStdString(config.origin), QWebSocketProtocol::VersionLatest, this);
        if (ssl) {
            sock->setSslConfiguration(*ssl);
        }
        connect(sock, &QWebSocket::stateChanged, this, [=](auto state){
            const auto st = QMetaEnum::fromType<decltype(state)>().valueToKey(state);
            Info("state: {}", st);
            auto L = _Inst->_L;
            auto ev = Value::Map(L);
            ev.Set("state", Value::From(L, string_view(st)));
            emit SendEvent(ev);
            if (state == QAbstractSocket::UnconnectedState) {
                QTimer::singleShot(config.reconnect_timeout, this, [=]{
                    sock->open(QUrl(QString::fromStdString(config.url)));
                });
            }
        });
        connect(sock, &QWebSocket::binaryMessageReceived, this, [=](QByteArray const& msg){
            if (auto payload = recvFrom(sock, this, config, msg, _Inst->_L)) {
                emit SendMsg(*payload);
            }
        });
        connect(sock, &QWebSocket::textMessageReceived, this, [=](QString const& msg){
            if (auto payload = recvFrom(sock, this, config, msg.toUtf8(), _Inst->_L)) {
                emit SendMsg(*payload);
            }
        });
        sock->open(QUrl(QString::fromStdString(config.url)));
    }
    void OnMsg(Value const& raw) override {
        auto prepped = prepareMsg(config, raw);
        if (isBinary(config)) {
            sock->sendBinaryMessage(toQByteArray(prepped));
        } else {
            sock->sendTextMessage(QString::fromUtf8(reinterpret_cast<char const*>(prepped.data()), qsizetype(prepped.size())));
        }
    }
};

}

void radapter::builtin::workers::websocket(radapter::Instance* inst) {
    inst->RegisterWorker<ws::Server>("WebsocketServer");
    inst->RegisterSchema<ws::WsServerConfig>("WebsocketServer");
    inst->RegisterWorker<ws::Client>("WebsocketClient");
    inst->RegisterSchema<ws::WsClientConfig>("WebsocketClient");
}

#include "websocket.moc"
