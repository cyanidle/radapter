#include "radapter/radapter.hpp"
#include "radapter/http_handler.hpp"
#include "radapter/qmlcore.hpp"
#include "builtin.hpp"
#include <QFile>
#include <QFileInfo>
#include <QHttpServerRequest>
#include <QHttpServerResponse>

// A QML component compiled to a browser page and served over HttpServer. This
// worker needs no GUI: it never instantiates QML, only compiles it with the
// engine's qmlcore (QtCore only), so a headless build serves the very page the
// desktop windows are built from.

namespace radapter::qmlpage {

struct QmlPageConfig : WorkerConfig {
    /// The .qml file compiled into the page (the component is named after it).
    std::string url;
    WithDefault<std::string> title;
    /// Port of the json view hub the page connects to on its own host; 0 leaves
    /// the connection to the page.
    WithDefault<uint16_t> hub = 0;
    /// The hub namespace this page consumes (default: the component name).
    WithDefault<std::string> view;
};

RAD_DESCRIBE(QmlPageConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(url);
    RAD_MEMBER(title);
    RAD_MEMBER(hub);
    RAD_MEMBER(view);
}

static QHttpServerResponse Text(QString const& body, QByteArray const& type,
                                QHttpServerResponder::StatusCode status
                                    = QHttpServerResponder::StatusCode::Ok)
{
    return QHttpServerResponse(type, body.toUtf8(), status);
}

class PageHandler final : public QObject, public http::Handler {
    Q_OBJECT
    QString const component;
    QString const appJs;
    QString const title;
    uint16_t hub;
    QString view;
public:
    PageHandler(QString const& name, QString const& app, QString const& pageTitle, uint16_t hubPort,
                QString const& viewName, QObject* parent) :
        QObject(parent), component(name), appJs(app), title(pageTitle), hub(hubPort),
        view(viewName.isEmpty() ? name : viewName)
    {}

    QHttpServerResponse handle(QHttpServerRequest const& request) override {
        auto path = request.url().path();
        if (path == "/" || path == "/index.html") {
            return Text(bootstrapHtml(), "text/html; charset=utf-8");
        }
        if (path == "/app.js") {
            return Text(appJs, "application/javascript");
        }
        if (path == "/qmlcore/runtime.js") {
            return Text(qmlcore::RuntimeSource(), "application/javascript");
        }
        return Text(QStringLiteral("not found: ") + path + "\n", "text/plain",
                    QHttpServerResponder::StatusCode::NotFound);
    }

private:
    QString bootstrapHtml() const {
        auto pageTitle = title.isEmpty() ? component : title;
        auto connect = hub
            ? QStringLiteral("var hub = __qc.connect(\"ws://\" + location.hostname + \":%1\");\n"
                             "var view = hub.view(\"%2\");\n"
                             "__qc.bridge(view, page);\n")
                  .arg(QString::number(hub), view)
            : QString();
        return QStringLiteral(
            "<!doctype html>\n"
            "<html><head><meta charset=\"utf-8\"><title>%1</title></head>\n"
            "<body style=\"margin:0\"><div id=\"app\"></div>\n"
            "<script src=\"/qmlcore/runtime.js\"></script>\n"
            "<script src=\"/app.js\"></script>\n"
            "<script>\n"
            "var page = __qc.create(\"%2\", null);\n"
            "%3"
            "page.attach(document.getElementById(\"app\"));\n"
            "</script>\n</body></html>\n")
            .arg(pageTitle, component, connect);
    }
};

class QmlPage final : public Worker {
    Q_OBJECT

    QmlPageConfig config;
    QString component;
    QString appJs;
public:
    QmlPage(QmlPageConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, QString("page:%1").arg(QString::fromStdString(conf.url))),
               "qml_page")
    {
        config = std::move(conf);
        component = QFileInfo(QString::fromStdString(config.url)).baseName();
        appJs = qmlcore::CompilePage(QString::fromStdString(config.url));
        Info("page {} compiled ({} bytes of JS)", component.toStdString(), appJs.size());
    }

    /// A native handler HttpServer mounts on a route:
    ///   http:Route("/", page:CreateHttpHandler())
    QVariant CreateHttpHandler(QVariantList) {
        auto title = QString::fromStdString(config.title);
        auto view = QString::fromStdString(config.view);
        PageHandler* handler = new PageHandler(component, appJs, title, config.hub, view, this);
        return QVariant::fromValue<QObject*>(handler);
    }

    void OnMsg(QVariant const& msg) override {
        if (!msg.isValid()) return;
        Warn("QmlPage takes no messages");
    }
};

}

void radapter::builtin::workers::qmlpage(radapter::Instance* inst) {
    inst->RegisterWorker<qmlpage::QmlPage>("QmlPage", {
        {"CreateHttpHandler", AsExtraMethod<&qmlpage::QmlPage::CreateHttpHandler>},
    });
    inst->RegisterSchema<qmlpage::QmlPageConfig>("QmlPage");
}

#include "qmlpage.moc"
