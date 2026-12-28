#include "radapter/gui_driver.hpp"
#include "radapter/radapter.hpp"
#include "radapter/loop.hpp"
#include "radapter/utils.hpp"
#include "bridge.hpp"
#include "qt_bridge.hpp"
#include "gui_state.hpp"
#include <QApplication>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QObject>
#include <cstdio>
#include <unordered_map>

namespace radapter::gui {

namespace {

std::atomic<unsigned> g_nextConnection{1};
// Qt thread only
std::unordered_map<unsigned, QMetaObject::Connection> g_connections;

vector<string> arguments() {
    return QtArguments();
}

bool hasApplication() {
    return HasQtApplication();
}

void initInstance(Instance* inst) {
    GetSession(inst);
    RegisterQmlWorker(inst);
    RegisterQmlTester(inst);
    inst->RegisterGlobal("RADAPTER_GUI", Value::From(inst->LuaState(), true));
}

unsigned onLastWindowClosed(Instance* inst, void (*fn)(void*), void* ctx) {
    auto session = GetSession(inst);
    auto id = g_nextConnection.fetch_add(1);
    PostQt([session, fn, ctx, id]{
        auto* app = qobject_cast<QGuiApplication*>(qApp);
        if (!app) {
            return;
        }
        auto conn = QObject::connect(app, &QGuiApplication::lastWindowClosed, app,
            [session, fn, ctx]{
                session->Post([fn, ctx]{ fn(ctx); });
            });
        g_connections.emplace(id, conn);
    });
    return id;
}

unsigned onAboutToQuit(void (*fn)(void*), void* ctx) {
    auto id = g_nextConnection.fetch_add(1);
    PostQt([fn, ctx, id]{
        auto conn = QObject::connect(qApp, &QCoreApplication::aboutToQuit, qApp,
            [fn, ctx]{ fn(ctx); });
        g_connections.emplace(id, conn);
    });
    return id;
}

void disconnect(unsigned id) {
    PostQt([id]{
        auto it = g_connections.find(id);
        if (it == g_connections.end()) {
            return;
        }
        QObject::disconnect(it->second);
        g_connections.erase(it);
    });
}

void startRecording(Instance* inst, string const& path) {
    auto session = GetSession(inst);
    auto qpath = QStringFromUtf8(path);
    PostQt([session, qpath]{
        // the instance may have died before the Qt thread ran this: nothing to record
        if (auto* ui = FindOrCreateUi(session)) {
            ui->StartRecording(qpath);
        }
    });
}

void replayFile(Instance* inst, string const& path, double speed,
                void (*done)(void*, string const&), void* ctx) {
    auto session = GetSession(inst);
    auto qpath = QStringFromUtf8(path);
    PostQt([session, qpath, speed, done, ctx]{
        string err;
        try {
            ReplayFile(qpath, speed);
        } catch (std::exception& e) {
            err = e.what();
        }
        session->Post([done, ctx, err = std::move(err)]{
            done(ctx, err);
        });
    });
}

GuiDriver const driver = {
    &InitQtApplication,
    &arguments,
    &hasApplication,
    &StartQtLoop,
    &WaitQtLoop,
    &ExitQtLoop,
    &DestroyQtApplication,
    &initInstance,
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
