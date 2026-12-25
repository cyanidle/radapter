#include "radapter/radapter.hpp"
#include "radapter/http_handler.hpp"
#include "radapter/qmlcore.hpp"
#include "builtin.hpp"
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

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
    /// More hub namespaces, as `{ page_property = namespace }`: a page hosting
    /// several panels gets one model per panel (`page.tuner = hub.view("tuner")`).
    /// The `view` entry above stays the flat one (its keys land on the page
    /// itself); when this is set the page is a shell and the entry named by
    /// `view` is bridged as a model too, under that name.
    WithDefault<std::map<string, string>> views;
    /// A stylesheet for the generated DOM (`/theme.css`), linked after the
    /// runtime so it overrides the base rules: the page is styled separately
    /// from the QML, which carries the structure and the model bindings only.
    WithDefault<std::string> theme;
};

RAD_DESCRIBE(QmlPageConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(url);
    RAD_MEMBER(title);
    RAD_MEMBER(hub);
    RAD_MEMBER(view);
    RAD_MEMBER(views);
    RAD_MEMBER(theme);
}

static http::Response Text(QString const& body, QString const& type, int status = 200)
{
    http::Response response;
    response.status = status;
    response.contentType = type.toStdString();
    response.body = body.toStdString();
    return response;
}

class PageHandler final : public http::Handler {
    QString const component;
    QString const appJs;
    QString const title;
    QString const theme;
    uint16_t hub;
    QString view;
    /// `{ page_property = hub_namespace }` for a page hosting several panels; the
    /// `view` entry, when it is here, is bridged as a model under that name.
    QMap<QString, QString> views;
public:
    PageHandler(QString const& name, QString const& app, QString const& pageTitle,
                QString const& themeCss, uint16_t hubPort, QString const& viewName,
                QMap<QString, QString> const& viewMap) :
        component(name), appJs(app), title(pageTitle), theme(themeCss),
        hub(hubPort), view(viewName.isEmpty() ? name : viewName), views(viewMap)
    {}

    http::Response handle(http::Request const& request) override {
        auto const& path = request.path;
        if (path == "/" || path == "/index.html") {
            // `?panel=<tab>` only names a panel this page hosts: the names are
            // the page properties its shell mounts (`views`), never free text
            // from the URL. An unknown one is ignored and the shell comes up
            // tabbed — a URL that can mount a component as a shell must be a
            // URL that can inject.
            auto it = request.query.find("panel");
            QString const panel = it == request.query.end() ? QString() : QString::fromStdString(it->second);
            return Text(bootstrapHtml(views.contains(panel) ? panel : QString()),
                        "text/html; charset=utf-8");
        }
        if (path == "/app.js") {
            return Text(appJs, "application/javascript");
        }
        if (path == "/theme.css" && !theme.isEmpty()) {
            return Text(theme, "text/css; charset=utf-8");
        }
        if (path == "/qmlcore/runtime.js") {
            return Text(qmlcore::RuntimeSource(), "application/javascript");
        }
        return Text(QStringLiteral("not found: ") + QString::fromStdString(path) + "\n", "text/plain", 404);
    }

private:
    /// A JS string literal for a value that came from the request. JSON escapes
    /// quotes and backslashes but not `<`, and the literal lands inside a
    /// `<script>` element: an unescaped `</script>` there closes the element and
    /// the rest of the value parses as HTML.
    static QString jsString(QString const& text) {
        QJsonArray one{text};
        auto json = QJsonDocument(one).toJson(QJsonDocument::Compact);
        QString body = QString::fromUtf8(json.mid(1, json.size() - 2));
        return body.replace("<", "\\u003c").replace(">", "\\u003e").replace("&", "\\u0026");
    }

    QString bootstrapHtml(QString const& panel) const {
        auto pageTitle = title.isEmpty() ? component : title;
        // a single-panel page gets the one view flat (its keys land on the
        // component); a shell gets one model per panel, under its own name
        QString connect;
        if (hub) {
            QString body = QStringLiteral("var hub = __qc.connect(\"ws://\" + location.hostname + \":%1\");\n")
                               .arg(QString::number(hub));
            if (views.isEmpty()) {
                body += QStringLiteral("var view = hub.view(\"%1\");\n"
                                       "__qc.bridge(view, page);\n").arg(view);
            } else {
                // the panel namespace flat, the others under their own prefix
                body += QStringLiteral("__qc.bridge(hub.view(\"%1\"), page);\n").arg(view);
                for (auto it = views.begin(); it != views.end(); ++it) {
                    body += QStringLiteral("__qc.bridge(hub.view(\"%1\"), page, \"%2\");\n")
                                .arg(it.value(), it.key());
                }
            }
            connect = body;
        }
        // `?panel=<tab>` is a detached panel's own page: the same component,
        // showing that one panel alone (the shell's `panel` property). A native
        // window opens and closes such views declaratively; a page has to do it
        // with browser tabs, so the shell is handed the two calls (`openPage`,
        // `closePage`). The tabbed page keeps the handles of the tabs it opened
        // — only the window that opened a tab may close it — and a detached
        // page closes itself when the panel is taken back into the tab bar.
        if (!panel.isEmpty()) {
            connect += QStringLiteral("page.set(\"panel\", %1);\n").arg(jsString(panel));
            connect += QStringLiteral(
                "page.set(\"closePage\", function() { window.close(); });\n");
        } else {
            connect += QStringLiteral(
                "var openPages = {};\n"
                "page.set(\"openPage\", function(tab) {\n"
                " openPages[tab] = window.open(location.pathname + \"?panel=\"\n"
                "  + encodeURIComponent(tab), \"_blank\"); });\n"
                "page.set(\"closePage\", function(tab) {\n"
                " var w = openPages[tab];\n"
                " if (w && !w.closed) { w.close(); openPages[tab] = null; } });\n");
        }
        // the theme comes last in the document, so it wins over the runtime's
        // base rules and the inline styles QML sets can be overridden with
        // !important — the page's look is a stylesheet, not a QML property
        auto themeLink = theme.isEmpty()
            ? QString()
            : QStringLiteral("<link rel=\"stylesheet\" href=\"/theme.css\">\n");
        return QStringLiteral(
            "<!doctype html>\n"
            "<html><head><meta charset=\"utf-8\"><title>%1</title>\n"
            "%4</head>\n"
            "<body style=\"margin:0\"><div id=\"app\"></div>\n"
            "<script src=\"/qmlcore/runtime.js\"></script>\n"
            "<script src=\"/app.js\"></script>\n"
            "<script>\n"
            "var page = __qc.create(\"%2\", null);\n"
            "%3"
            "page.attach(document.getElementById(\"app\"));\n"
            "</script>\n</body></html>\n")
            .arg(pageTitle, component, connect, themeLink);
    }
};

class QmlPage final : public Worker {
    Q_OBJECT

    QmlPageConfig config;
    QString component;
    QString appJs;
    QString theme;
public:
    QmlPage(QmlPageConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, fmt::format("page:{}", conf.url)),
               "qml_page")
    {
        config = std::move(conf);
        component = QFileInfo(QString::fromStdString(config.url)).baseName();
        appJs = qmlcore::CompilePage(QString::fromStdString(config.url));
        Info("page {} compiled ({} bytes of JS)", component.toStdString(), appJs.size());
        if (!config.theme.value.empty()) {
            QFile css(QString::fromStdString(config.theme));
            if (!css.open(QIODevice::ReadOnly)) {
                Raise("theme {} cannot be read", config.theme.value);
            }
            theme = QString::fromUtf8(css.readAll());
            Info("theme {} ({} bytes of CSS)", config.theme.value, theme.size());
        }
    }

    /// A native handler HttpServer mounts on a route:
    ///   http:Route("/", page:CreateHttpHandler())
    Value CreateHttpHandler(vector<Value> const&) {
        auto title = QString::fromStdString(config.title);
        auto view = QString::fromStdString(config.view);
        QMap<QString, QString> viewMap;
        for (auto& entry: config.views.value) {
            viewMap.insert(QString::fromStdString(entry.first), QString::fromStdString(entry.second));
        }
        auto handler = std::make_shared<PageHandler>(component, appJs, title, theme, config.hub, view, viewMap);
        return http::LuaHandler(_Inst->_L, handler);
    }

    void OnMsg(Value const& msg) override {
        if (!msg.IsValid()) return;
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
