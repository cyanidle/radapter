#include "radapter/gui_driver.hpp"
#include "radapter/radapter.hpp"
#include "radapter/loop.hpp"
#include "radapter/utils.hpp"
#include "qt_bridge.hpp"
#include "gui_state.hpp"
#include <QApplication>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QTimer>
#include <QSocketNotifier>
#include <QJsonDocument>
#include <QFile>
#include <cstdio>
#include <memory>
#include <unordered_map>

namespace radapter::gui {

namespace {

QApplication* g_app = nullptr;

// Drives the instance's event loop from the Qt event loop. The backend fd wakes
// on loop events; a Qt timer reproduces the loop's poll timeout for its timers.
class UvPump : public QObject {
public:
    void attach(Loop* l) {
        loop = l;
        timer = new QTimer(this);
        timer->setSingleShot(true);
        QObject::connect(timer, &QTimer::timeout, this, [this]{ run(); });
        int fd = loop->BackendFd();
        if (fd >= 0) {
            notifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
            QObject::connect(notifier, &QSocketNotifier::activated, this, [this]{ run(); });
        } else {
            poll = true;
        }
        loop->SetWakeup([this]{ schedule(); });
        schedule();
    }
    void detach() {
        if (!loop) {
            return;
        }
        loop->SetWakeup({});
        delete timer;
        timer = nullptr;
        delete notifier;
        notifier = nullptr;
        loop = nullptr;
        poll = false;
    }
private:
    void run() {
        if (!loop) {
            return;
        }
        loop->RunOnce();
        schedule();
    }
    void schedule() {
        if (!loop || !timer) {
            return;
        }
        if (poll) {
            timer->start(10);
            return;
        }
        int timeout = loop->BackendTimeout();
        if (timeout < 0) {
            timer->stop();
        } else {
            timer->start(timeout);
        }
    }
    Loop* loop = nullptr;
    QTimer* timer = nullptr;
    QSocketNotifier* notifier = nullptr;
    bool poll = false;
};

std::unique_ptr<UvPump> g_pump;

unsigned g_nextConnection = 1;
std::unordered_map<unsigned, QMetaObject::Connection> g_connections;

struct RecordingConnections {
    Signal<void()>::Connection request;
    QMetaObject::Connection quit;
};
std::unordered_map<Instance*, RecordingConnections> g_recordings;

void initApplication(int& argc, char**& argv) {
    auto* app = new QApplication(argc, argv);
    app->setQuitOnLastWindowClosed(false);
    // QtQuick.Dialogs' fallback file dialog persists its state via QSettings, which
    // warns unless the application identity is set
    QCoreApplication::setOrganizationName("radapter");
    QCoreApplication::setOrganizationDomain("radapter.local");
    QCoreApplication::setApplicationName("radapter");
    g_app = app;
}

vector<string> arguments() {
    vector<string> result;
    if (!g_app) {
        return result;
    }
    for (auto const& a: g_app->arguments()) {
        result.push_back(QStringToStd(a));
    }
    return result;
}

bool hasApplication() {
    return qobject_cast<QGuiApplication*>(qApp) != nullptr;
}

void initInstance(Instance* inst) {
    RegisterQmlWorker(inst);
    RegisterQmlTester(inst);
    inst->RegisterGlobal("RADAPTER_GUI", Value::From(inst->LuaState(), true));
}

void attach(Loop* loop) {
    if (!g_pump) {
        g_pump = std::make_unique<UvPump>();
    }
    g_pump->attach(loop);
}

void detach() {
    if (g_pump) {
        g_pump->detach();
    }
}

int exec() {
    return g_app ? g_app->exec() : 1;
}

void exit(int code) {
    if (g_app) {
        g_app->exit(code);
    }
}

void destroyApplication() {
    delete g_app;
    g_app = nullptr;
}

void schedule(void (*fn)(void*), void* ctx) {
    // a timer object owned by qApp: teardown deletes pending posts
    auto* timer = new QTimer(qApp);
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, qApp, [timer, fn, ctx]{
        timer->deleteLater();
        fn(ctx);
    });
    timer->start(0);
}

void flushDeferred() {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

unsigned onLastWindowClosed(void (*fn)(void*), void* ctx) {
    auto* app = qobject_cast<QGuiApplication*>(qApp);
    auto conn = QObject::connect(app, &QGuiApplication::lastWindowClosed,
        app, [fn, ctx]{ fn(ctx); });
    auto id = g_nextConnection++;
    g_connections.emplace(id, conn);
    return id;
}

unsigned onAboutToQuit(void (*fn)(void*), void* ctx) {
    auto conn = QObject::connect(qApp, &QCoreApplication::aboutToQuit,
        qApp, [fn, ctx]{ fn(ctx); });
    auto id = g_nextConnection++;
    g_connections.emplace(id, conn);
    return id;
}

void disconnect(unsigned id) {
    auto it = g_connections.find(id);
    if (it == g_connections.end()) {
        return;
    }
    QObject::disconnect(it->second);
    g_connections.erase(it);
}

void startRecording(Instance* inst, string const& path) {
    StartRecording(inst);
    QString qpath = QStringFromUtf8(path);
    auto saved = std::make_shared<bool>(false);
    auto save = [inst, qpath, saved]{
        if (*saved) {
            return;
        }
        *saved = true;
        try {
            auto evs = StopRecording(inst);
            auto data = QJsonDocument::fromVariant(QVariant::fromValue(evs)).toJson(QJsonDocument::Indented);
            QFile f(qpath);
            if (!f.open(QIODevice::WriteOnly)) {
                Raise("QML_Tester: cannot write '{}'", QStringToStd(qpath));
            }
            f.write(data);
        } catch (std::exception& e) {
            fmt::print(stderr, "# --gui-record: save error: {}\n", e.what());
        }
    };
    RecordingConnections conns;
    conns.request = inst->sigShutdownRequest.connect(save);
    conns.quit = QObject::connect(qApp, &QCoreApplication::aboutToQuit, qApp, save);
    g_recordings[inst] = conns;
    inst->sigDestroyed.connect([inst]{
        auto it = g_recordings.find(inst);
        if (it == g_recordings.end()) {
            return;
        }
        inst->sigShutdownRequest.disconnect(it->second.request);
        QObject::disconnect(it->second.quit);
        g_recordings.erase(it);
    });
}

string replayFile(Instance*, string const& path, double speed) {
    try {
        ReplayFile(QStringFromUtf8(path), speed);
    } catch (std::exception& e) {
        return e.what();
    }
    return {};
}

GuiDriver const driver = {
    &initApplication,
    &arguments,
    &hasApplication,
    &initInstance,
    &attach,
    &detach,
    &exec,
    &exit,
    &destroyApplication,
    &schedule,
    &flushDeferred,
    &onLastWindowClosed,
    &onAboutToQuit,
    &disconnect,
    &startRecording,
    &replayFile,
};

} // namespace

} // namespace radapter::gui

extern "C" RADAPTER_PLUGIN_EXPORT radapter::GuiDriver const* radapter_gui_driver()
{
    return &radapter::gui::driver;
}

#if defined(RADAPTER_STATIC_PLUGIN)
namespace {
struct GuiDriverSymbol {
    GuiDriverSymbol()
    {
        radapter::RegisterStaticPluginSymbol("radapter_gui", "radapter_gui_driver",
            reinterpret_cast<void*>(&radapter_gui_driver));
    }
} guiDriverSymbol;
}
#endif

RADAPTER_PLUGIN(radapter_gui, "radapter_gui") {
    ::radapter::gui::RegisterQmlWorker(radapter);
    ::radapter::gui::RegisterQmlTester(radapter);
    radapter->RegisterGlobal("RADAPTER_GUI", ::radapter::Value::From(radapter->LuaState(), true));
}
