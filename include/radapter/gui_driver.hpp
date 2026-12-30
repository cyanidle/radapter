#pragma once
#include "radapter/common.hpp"

namespace radapter {

class Instance;

// Main-loop hooks implemented by the Qt GUI plugins (radapter_qt5, radapter_qt6). The executable has no Qt
// dependency: in --gui mode it opens the plugin, which creates the QApplication on
// the main thread and runs `QCoreApplication::exec()` there, while the Instance
// (its libuv loop, Lua and fibers) runs on its own thread. All communication
// between the two is message passing: a call to Qt is a task posted to the main
// thread that resolves a future (the awaiting fiber resumes on the uv loop), and a
// Qt callback posts back onto the instance loop. The plugin also registers the
// QML / QML_Tester workers on each Instance.
struct GuiDriver {
    // main thread: creates the QApplication there (Qt keeps references to argc/argv,
    // so these must be the caller's main() variables, not copies)
    void (*initApplication)(int& argc, char**& argv);
    // true when a QApplication was created (i.e. --gui mode)
    bool (*hasApplication)();
    // main thread: run QCoreApplication::exec() until exit(); returns its exit code
    int (*startLoop)();
    // any thread: ask the Qt loop to exit with `code` once queued messages ran
    void (*exit)(int code);
    // main thread, after startLoop returned: destroy the application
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
