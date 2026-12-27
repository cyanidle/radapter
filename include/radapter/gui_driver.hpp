#pragma once
#include "radapter/common.hpp"

namespace radapter {

class Instance;
class Loop;

// Main-loop hooks implemented by the radapter_gui plugin. The executable has no
// Qt dependency: in --gui mode it opens the plugin, asks it to create the Qt
// application and lets the plugin drive the uv loop from the Qt event loop. The
// plugin also registers the QML / QML_Tester workers on each Instance.
struct GuiDriver {
    // creates the QApplication (widgets). Qt keeps references to argc/argv, so
    // these must be the caller's main() variables, not copies.
    void (*initApplication)(int& argc, char**& argv);
    // arguments as Qt sees them (Qt-specific options consumed)
    vector<string> (*arguments)();
    // true when a QGuiApplication was created (i.e. --gui mode)
    bool (*hasApplication)();
    // registers the QML / QML_Tester workers and RADAPTER_GUI on a fresh Instance
    void (*initInstance)(Instance* inst);
    void (*attach)(Loop* loop);
    void (*detach)();
    int (*exec)();
    void (*exit)(int code);
    // destroys the application object (after exec() has returned)
    void (*destroyApplication)();
    // run fn on the next turn of the Qt event loop (QTimer::singleShot(0))
    void (*schedule)(void (*fn)(void*), void* ctx);
    // dispatch pending DeferredDelete events while the application still exists
    void (*flushDeferred)();
    // callbacks return a connection id for disconnect()
    unsigned (*onLastWindowClosed)(void (*fn)(void*), void* ctx);
    unsigned (*onAboutToQuit)(void (*fn)(void*), void* ctx);
    void (*disconnect)(unsigned id);
    // --gui-record: start recording and write the JSON to `path` on shutdown
    void (*startRecording)(Instance* inst, string const& path);
    // --gui-replay: returns an error message, empty on success
    string (*replayFile)(Instance* inst, string const& path, double speed);
};

}
