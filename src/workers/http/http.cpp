#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "builtin.hpp"
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QUrl>
#include <QUrlQuery>
#include <QFile>
#include <QSslConfiguration>
#include <QSslCertificate>
#include <QSslKey>
#include <QJsonDocument>
#include <QStringDecoder>
#include <QTimer>

namespace radapter::http {

enum HttpResponseFormat {
    raw,
    json,
    text,
};

RAD_DESCRIBE(HttpResponseFormat) {
    MEMBER("raw", raw);
    MEMBER("json", json);
    MEMBER("text", text);
}

struct HttpConfig : WorkerConfig {
    WithDefault<string> base_url = "";
    WithDefault<string> user_agent = "radapter";
    WithDefault<bool> follow_redirects = true;
    WithDefault<unsigned> timeout_ms = 30000u;
    WithDefault<HttpResponseFormat> response_format = text;
    WithDefault<string> cert_file = "";
    WithDefault<string> key_file = "";
};

RAD_DESCRIBE(HttpConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(base_url);
    RAD_MEMBER(user_agent);
    RAD_MEMBER(follow_redirects);
    RAD_MEMBER(timeout_ms);
    RAD_MEMBER(response_format);
    RAD_MEMBER(cert_file);
    RAD_MEMBER(key_file);
}

static QSslConfiguration CreateSslConfiguration(QString const& cert_file, QString const& key_file)
{
    auto fcert = QFile(cert_file);
    if (!fcert.open(QIODevice::ReadOnly)) {
        Raise("could not open certificate file: {}", cert_file);
    }
    auto fpkey = QFile(key_file);
    if (!fpkey.open(QIODevice::ReadOnly)) {
        Raise("could not open key file: {}", key_file);
    }

    auto cert = QSslCertificate(&fcert, QSsl::Pem);
    auto pkey = QSslKey(&fpkey, QSsl::Rsa, QSsl::Pem);

    auto ssl = QSslConfiguration::defaultConfiguration();
    ssl.setLocalCertificate(cert);
    ssl.setPrivateKey(pkey);
    return ssl;
}

static QByteArray encodeBody(QVariant const& body, QByteArray& contentType)
{
    if (!body.isValid() || body.isNull()) {
        return {};
    }
    switch (body.metaType().id()) {
    case QMetaType::QByteArray:
        return body.toByteArray();
    case QMetaType::QString:
        return body.toString().toUtf8();
    case QMetaType::QVariantMap:
    case QMetaType::QVariantList: {
        if (contentType.isEmpty()) {
            contentType = "application/json";
        }
        return QJsonDocument::fromVariant(body).toJson(QJsonDocument::Compact);
    }
    default:
        return body.toString().toUtf8();
    }
}

static QVariant decodeBody(QByteArray const& data, HttpResponseFormat format)
{
    if (format == raw) {
        return data;
    } else if (format == text) {
        QStringDecoder utf8("UTF-8");
        QString res = utf8(data);
        if (!utf8.hasError()) {
            return res;
        }
        return data;
    } else { // json
        if (data.isEmpty()) {
            return {};
        }
        QJsonParseError err;
        auto doc = QJsonDocument::fromJson(data, &err);
        if (err.error) {
            Raise("error parsing json response: {}", err.errorString());
        }
        return doc.toVariant();
    }
}

class Http : public Worker {
    Q_OBJECT

    HttpConfig config;
    QNetworkAccessManager* manager;
    optional<QSslConfiguration> ssl;
public:
    Http(HttpConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, conf.base_url.value.empty()
                                     ? string_view("http") : string_view(conf.base_url.value)), "http")
    {
        config = std::move(conf);
        manager = new QNetworkAccessManager(this);
        if (config.cert_file.value.size() || config.key_file.value.size()) {
            ssl = CreateSslConfiguration(QString::fromStdString(config.cert_file.value),
                                         QString::fromStdString(config.key_file.value));
        }
    }

    // Resolve a request URL against the configured base_url.
    QUrl resolveUrl(QString const& url) const {
        if (config.base_url.value.empty()) {
            return QUrl(url);
        }
        return QUrl(QString::fromStdString(config.base_url.value)).resolved(QUrl(url));
    }

    // method: verb; url: target (resolved against base_url); body: optional payload;
    // opts: optional map with headers/format/timeout_ms/query overrides.
    Future<QVariant> request(QString const& method, QString const& url,
                             QVariant const& body, QVariantMap const& opts)
    {
        QUrl target = resolveUrl(url);
        if (auto q = opts.value("query").toMap(); !q.isEmpty()) {
            QUrlQuery query;
            for (auto it = q.begin(); it != q.end(); ++it) {
                query.addQueryItem(it.key(), it.value().toString());
            }
            target.setQuery(query);
        }

        QNetworkRequest req(target);
        req.setHeader(QNetworkRequest::UserAgentHeader, QString::fromStdString(config.user_agent.value));
        if (ssl) {
            req.setSslConfiguration(*ssl);
        }
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         config.follow_redirects.value
                             ? QNetworkRequest::NoLessSafeRedirectPolicy
                             : QNetworkRequest::ManualRedirectPolicy);

        QByteArray contentType;
        QByteArray payload = encodeBody(body, contentType);
        if (!contentType.isEmpty()) {
            req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
        }
        auto headers = opts.value("headers").toMap();
        for (auto it = headers.begin(); it != headers.end(); ++it) {
            req.setRawHeader(it.key().toUtf8(), it.value().toString().toUtf8());
        }

        auto format = config.response_format.value;
        if (auto f = opts.value("format"); f.isValid()) {
            Parse(format, FromQVariant(_Inst->_L, f));
        }

        // HEAD has no body by definition: QNAM only knows that when the request
        // goes through head(), and would otherwise wait for Content-Length bytes
        QNetworkReply* reply = method == "HEAD"
            ? manager->head(req)
            : manager->sendCustomRequest(req, method.toUtf8(), payload);
        Info("{} {}", method, target.toString());

        unsigned timeout = config.timeout_ms.value;
        if (auto t = opts.value("timeout_ms"); t.isValid()) {
            timeout = t.toUInt();
        }
        if (timeout) {
            QTimer::singleShot(int(timeout), reply, [reply]{ reply->abort(); });
        }

        Promise<QVariant> prom;
        auto fut = prom.GetFuture();
        connect(reply, &QNetworkReply::finished, this,
                [reply, format, prom = std::move(prom)]() mutable {
            reply->deleteLater();
            try {
                // an HTTP error status (4xx/5xx) is a response, not a transport
                // failure: deliver it with its status and body and let the
                // caller decide. Only errors without a status on the wire
                // (refused, closed, timed out) reject the promise.
                if (reply->error() != QNetworkReply::NoError
                    && !reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid()) {
                    Raise("{}", reply->errorString());
                }
                QVariantMap headers;
                auto const pairs = reply->rawHeaderPairs();
                for (auto& p : pairs) {
                    headers[QString::fromUtf8(p.first)] = QString::fromUtf8(p.second);
                }
                QVariantMap res;
                res["status"] = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                res["headers"] = headers;
                res["body"] = decodeBody(reply->readAll(), format);
                prom(QVariant(res));
            } catch (...) {
                prom(std::current_exception());
            }
        });
        return fut;
    }

    // url is posted to base_url (or used as-is) as the request body via the configured method.
    void OnMsg(Value const& msg) override {
        if (!msg.IsValid()) return;
        request("POST", {}, ToQVariant(msg), {})
            .CatchSync([this, ref = QPointer(this)](std::exception& e){
                if (!ref) return;
                Error("request failed: {}", e.what());
            });
    }

    // Parse the (body?, opts?, callback?) tail shared by all verb methods.
    // For verbs without a body, pass hasBody=false.
    Value invoke(string_view method, vector<Value> const& args, bool hasBody) {
        if (args.empty()) {
            Raise("Http {}: url expected", method);
        }
        QString url = QString::fromStdString(args[0].get<string>());
        QVariant body;
        QVariantMap opts;
        LuaFunction cb;
        size_t idx = 1;
        if (hasBody && idx < args.size() && !args[idx].IsFunction()) {
            body = ToQVariant(args[idx++]);
        }
        if (idx < args.size() && args[idx].IsMap()) {
            opts = ToQVariant(args[idx++]).toMap();
        }
        if (idx < args.size()) {
            if (!args[idx].IsFunction()) {
                Raise("Http {}: callback must be a function", method);
            }
            cb = LuaFunction(args[idx]);
        }
        auto fut = request(QString::fromStdString(string(method)), url, body, opts);
        if (cb) {
            ResolveLuaCallback(this, fut, cb);
            return {};
        }
        return MakeLuaPromise(this, fut);
    }

    Value Get(vector<Value> const& args)     { return invoke("GET", args, false); }
    Value Post(vector<Value> const& args)    { return invoke("POST", args, true); }
    Value Put(vector<Value> const& args)     { return invoke("PUT", args, true); }
    Value Patch(vector<Value> const& args)   { return invoke("PATCH", args, true); }
    Value Delete(vector<Value> const& args)  { return invoke("DELETE", args, false); }
    Value Head(vector<Value> const& args)    { return invoke("HEAD", args, false); }
    Value Options(vector<Value> const& args) { return invoke("OPTIONS", args, false); }
};

}

void radapter::builtin::workers::http(radapter::Instance* inst) {
    inst->RegisterWorker<http::Http>("Http", {
        {"Get", AsExtraMethod<&http::Http::Get>},
        {"Post", AsExtraMethod<&http::Http::Post>},
        {"Put", AsExtraMethod<&http::Http::Put>},
        {"Patch", AsExtraMethod<&http::Http::Patch>},
        {"Delete", AsExtraMethod<&http::Http::Delete>},
        {"Head", AsExtraMethod<&http::Http::Head>},
        {"Options", AsExtraMethod<&http::Http::Options>},
    });
    inst->RegisterSchema<http::HttpConfig>("Http");
}

#include "http.moc"
