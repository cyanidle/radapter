#pragma once
#include "radapter/radapter.hpp"
#include <mutex>
#include <set>
#include <vector>
#include "builtin.hpp"
#include "radapter/loop.hpp"
#include "radapter/can.hpp"
#include "radapter/sql.hpp"
#include "tags.hpp"

#ifdef RADAPTER_GUI
#include <QObject>
#include <QPointer>
class QQuickItem;
#endif

struct radapter::Instance::Impl {
    Instance* self;

    // guards a background HTTP fetch posting back into the loop while the instance dies
    struct HttpAlive {
        std::mutex mx;
        bool alive = true;
        Loop* loop = nullptr;
    };

    lua_State* currentCaller = nullptr; // thread invoking a worker factory (may be a fiber's Lua thread)
    std::unique_ptr<Loop> loop;
    std::unique_ptr<FiberPool> fibers;
    std::set<Loop::Id> luaTimers;
    Loop::Id shutdownTimer = 0;
    std::unique_ptr<TagRegistry> tagRegistry;
    std::set<Worker*> workers;
    std::set<string> loadedPlugins;
    std::shared_ptr<HttpAlive> httpAlive = std::make_shared<HttpAlive>();
    LogLevel globalLevel = LogLevel::debug;
    std::map<string, LogLevel, std::less<>> perCat;
    std::map<string, ExtraSchema> schemas;
    FactoryRegistry<sql::SqlBackendFactory> sqlBackends{"Sql: backend"};
    FactoryRegistry<can::CanBackendFactory> canBackends{"CAN backend"};
    std::vector<LuaFunction> shutdownHandlers;
    bool shutdown = false;
    bool shutdownDone = false;
    bool shutdownIdleArmed = false;
    unsigned shutdownTimeout = 5000; // Shutdown()'s default budget
    int exitCode = 0;
    int debuggerActive = 0; // 1 normal, 2 vscode
    int insideLogHandler = false;
    int luaLogHandler = LUA_NOREF;
    unsigned logCatLen = 12;
    optional<fs::path> currentFile;
    // non-empty when the running script was loaded over HTTP; base URL that relative
    // `require` paths resolve against.
    string scriptBaseUrl;
#ifdef RADAPTER_GUI
    QPointer<QObject> guiRecordFilter;
    // non-window QQuickItem roots from QML{} workers with an Item-rooted QML file;
    // QML_Tester searches these when there is no QQuickWindow to search through
    std::vector<QPointer<QQuickItem>> guiItems;
#endif

    static int luaLog(lua_State* L);
    static int log_level(lua_State* L);
    static int log__call(lua_State* L); // convert __call(t, ...) -> luaLog(...)
    static int log_handler(lua_State* L);
    static int onShutdown(lua_State* L);

    void newThreadCreated(lua_State* T);
};
