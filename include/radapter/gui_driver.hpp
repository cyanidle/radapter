#pragma once
#include "radapter/common.hpp"

namespace radapter {

class Instance;

// Main-loop hooks implemented by the radapter_gui plugin. The executable has no
// Qt dependency: in --gui mode it opens the plugin, which runs the Qt event loop
// on its own thread while the Instance (its libuv loop, Lua and fibers) stays on
// the main thread. All communication between the two loops is message passing:
// calls to Qt are tasks posted to the Qt thread that resolve futures (the
// awaiting fiber resumes on the uv loop), and Qt callbacks post back onto the
// instance loop. The plugin also registers the QML / QML_Tester workers on each
// Instance.
struct GuiDriver {
    // starts the Qt thread, creates the QApplication there and returns once the
    // application is ready. Qt keeps references to argc/argv, so these must be
    // the caller's main() variables, not copies.
    void (*initApplication)(int& argc, char**& argv);
    // arguments as Qt sees them (Qt-specific options consumed)
    vector<string> (*arguments)();
    // true when a QGuiApplication was created (i.e. --gui mode)
    bool (*hasApplication)();
    // enter QCoreApplication::exec() on the Qt thread (non-blocking)
    void (*startLoop)();
    // wait until the Qt event loop has exited; returns the application exit code
    int (*waitLoop)();
    // thread-safe: ask the Qt loop to exit with `code` once queued messages ran
    void (*exit)(int code);
    // stop the Qt thread if needed, join it and destroy the application
    void (*destroyApplication)();
    // registers the QML / QML_Tester workers and RADAPTER_GUI on a fresh Instance
    void (*initInstance)(Instance* inst);
    // callbacks return a connection id for disconnect()
    // fn runs on the instance's loop thread when the last window is closed
    unsigned (*onLastWindowClosed)(Instance* inst, void (*fn)(void*), void* ctx);
    // fn runs on the Qt thread when the application is about to quit
    unsigned (*onAboutToQuit)(void (*fn)(void*), void* ctx);
    void (*disconnect)(unsigned id);
    // --gui-record: start recording on the Qt thread, saved on shutdown
    void (*startRecording)(Instance* inst, string const& path);
    // --gui-replay: replay on the Qt thread; done(ctx, err) runs on the
    // instance's loop thread (empty err on success)
    void (*replayFile)(Instance* inst, string const& path, double speed,
                       void (*done)(void*, string const&), void* ctx);
};

}
