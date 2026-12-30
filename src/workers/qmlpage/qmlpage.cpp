#include "radapter/radapter.hpp"
#include "radapter/http_handler.hpp"
#include "radapter/qmlcore.hpp"
#include "radapter/utils.hpp"
#include "builtin.hpp"
#include "utils.hpp"

// A QML component compiled to a browser page and served over HttpServer. This
// worker needs no GUI: it never instantiates QML, only compiles it with the
// engine's Qt-free qmlcore, so a headless build serves the very page the
// desktop windows are built from.

namespace radapter::qmlpage {

struct QmlPageConfig : WorkerConfig {
    /// The .qml file compiled into the page (the component is named after it).
    std::string url;
    WithDefault<std::string> title;
    /// Port of the json view hub the page connects to on its own host; 0 leaves
    /// the connection to the page.
    WithDefault<uint16_t> hub;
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

static http::Response Text(std::string const& body, std::string const& type, int status = 200)
{
    http::Response response;
    response.status = status;
    response.contentType = type;
    response.body = body;
    return response;
}

class PageHandler final : public http::Handler {
    std::string const component;
    std::string const appJs;
    std::string const title;
    std::string const theme;
    uint16_t hub;
    std::string view;
    /// `{ page_property = hub_namespace }` for a page hosting several panels; the
    /// `view` entry, when it is here, is bridged as a model under that name.
    std::map<std::string, std::string> views;
public:
    PageHandler(std::string const& name, std::string const& app, std::string const& pageTitle,
                std::string const& themeCss, uint16_t hubPort, std::string const& viewName,
                std::map<std::string, std::string> const& viewMap) :
        component(name), appJs(app), title(pageTitle), theme(themeCss),
        hub(hubPort), view(viewName.empty() ? name : viewName), views(viewMap)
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
            std::string const panel = it == request.query.end() ? std::string() : it->second;
            return Text(bootstrapHtml(views.count(panel) ? panel : std::string()),
                        "text/html; charset=utf-8");
        }
        if (path == "/app.js") {
            return Text(appJs, "application/javascript");
        }
        if (path == "/theme.css" && !theme.empty()) {
            return Text(theme, "text/css; charset=utf-8");
        }
        if (path == "/qmlcore/runtime.js") {
            return Text(qmlcore::RuntimeSource(), "application/javascript");
        }
        return Text("not found: " + path + "\n", "text/plain", 404);
    }

private:
    /// A JS string literal for a value that came from the request. JSON escapes
    /// quotes and backslashes but not `<`, and the literal lands inside a
    /// `<script>` element: an unescaped `</script>` there closes the element and
    /// the rest of the value parses as HTML.
    static std::string jsString(std::string const& text) {
        std::string body = "\"";
        for (auto c: text) {
            auto byte = static_cast<unsigned char>(c);
            if (c == '"' || c == '\\') {
                body += '\\';
                body += c;
            } else if (byte < 0x20 || c == '<' || c == '>' || c == '&') {
                body += fmt::format("\\u{:04x}", static_cast<unsigned>(byte));
            } else {
                body += c;
            }
        }
        body += '"';
        return body;
    }

    std::string bootstrapHtml(std::string const& panel) const {
        auto pageTitle = title.empty() ? component : title;
        // a single-panel page gets the one view flat (its keys land on the
        // component); a shell gets one model per panel, under its own name
        std::string connect;
        if (hub) {
            std::string body = fmt::format(
                "var hub = __qc.connect(\"ws://\" + location.hostname + \":{}\");\n", hub);
            if (views.empty()) {
                body += fmt::format("var view = hub.view(\"{}\");\n"
                                    "__qc.bridge(view, page);\n", view);
            } else {
                // the panel namespace flat, the others under their own prefix
                body += fmt::format("__qc.bridge(hub.view(\"{}\"), page);\n", view);
                for (auto const& entry: views) {
                    body += fmt::format("__qc.bridge(hub.view(\"{}\"), page, \"{}\");\n",
                                        entry.second, entry.first);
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
        if (!panel.empty()) {
            connect += fmt::format("page.set(\"panel\", {});\n", jsString(panel));
            connect += "page.set(\"closePage\", function() { window.close(); });\n";
        } else {
            connect +=
                "var openPages = {};\n"
                "page.set(\"openPage\", function(tab) {\n"
                " openPages[tab] = window.open(location.pathname + \"?panel=\"\n"
                "  + encodeURIComponent(tab), \"_blank\"); });\n"
                "page.set(\"closePage\", function(tab) {\n"
                " var w = openPages[tab];\n"
                " if (w && !w.closed) { w.close(); openPages[tab] = null; } });\n";
        }
        // the theme comes last in the document, so it wins over the runtime's
        // base rules and the inline styles QML sets can be overridden with
        // !important — the page's look is a stylesheet, not a QML property
        auto themeLink = theme.empty()
            ? std::string()
            : std::string("<link rel=\"stylesheet\" href=\"/theme.css\">\n");
        return fmt::format(
            "<!doctype html>\n"
            "<html><head><meta charset=\"utf-8\"><title>{}</title>\n"
            "{}"
            "</head>\n"
            "<body style=\"margin:0\"><div id=\"app\"></div>\n"
            "<script src=\"/qmlcore/runtime.js\"></script>\n"
            "<script src=\"/app.js\"></script>\n"
            "<script>\n"
            "var page = __qc.create(\"{}\", null);\n"
            "{}"
            "page.attach(document.getElementById(\"app\"));\n"
            "</script>\n</body></html>\n",
            pageTitle, themeLink, component, connect);
    }
};

class QmlPage final : public Worker {
    QmlPageConfig config;
    std::string component;
    std::string appJs;
    std::string theme;
public:
    QmlPage(QmlPageConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, fmt::format("page:{}", conf.url)),
               "qml_page")
    {
        config = std::move(conf);
        // relative paths resolve against the Lua script that built the page
        auto scriptSource = inst->CurrentScriptSource();
        config.url = ResolveScriptPath(scriptSource, config.url);
        if (!config.theme.value.empty()) {
            config.theme.value = ResolveScriptPath(scriptSource, config.theme.value);
        }
        component = fs::path(config.url).stem().string();
        appJs = qmlcore::CompilePage(config.url);
        Info("page {} compiled ({} bytes of JS)", component, appJs.size());
        if (!config.theme.value.empty()) {
            if (!detail::ReadWholeFile(config.theme.value, theme)) {
                Raise("theme {} cannot be read", config.theme.value);
            }
            Info("theme {} ({} bytes of CSS)", config.theme.value, theme.size());
        }
    }

    /// A native handler HttpServer mounts on a route:
    ///   http:Route("/", page:CreateHttpHandler())
    Value CreateHttpHandler(vector<Value> const&) {
        std::map<std::string, std::string> viewMap;
        for (auto& entry: config.views.value) {
            viewMap.insert({entry.first, entry.second});
        }
        auto handler = std::make_shared<PageHandler>(component, appJs, config.title.value, theme,
                                                     config.hub.value, config.view.value, viewMap);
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
