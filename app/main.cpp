#include <efsw/efsw.hpp>
#include "radapter/radapter.hpp"
#include "radapter/utils.hpp"
#include "radapter/json.hpp"
#include "radapter/loop.hpp"
#include "argparse/argparse.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "radapter/gui_driver.hpp"

using namespace efsw;
using std::vector;
using std::string;

using Strings = vector<string>;

// captured at the very start of main() before any QApplication can strip Qt
// arguments, so a re-exec relaunches with exactly what the user passed.
static std::vector<std::string> g_argv;

// true from the start of a reload until the fresh instance is up. Guards against
// pre-reload side effects (e.g. a build writing into a watched dir) retriggering
// a reload that is already in flight.
static bool g_reloading = false;

static bool g_exited = false;
static int g_exit_code = 0;

static std::string executablePath() {
#ifdef _WIN32
    char buf[MAX_PATH * 4];
    auto n = GetModuleFileNameA(nullptr, buf, sizeof(buf));
    return n ? std::string(buf, n) : std::string();
#else
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : p.string();
#endif
}

// Replace the running process image with a fresh launch of the (possibly
// rebuilt) executable. POSIX only; returns only on failure.
static void reexec() {
#ifdef _WIN32
    std::cerr << "# Re-exec is not supported on this platform" << std::endl;
#else
    auto exe = executablePath();
    std::vector<char*> a;
    for (auto& s : g_argv) a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    std::cerr << "# Re-exec: " << exe << std::endl;
    execv(exe.c_str(), a.data());
    std::perror("# Re-exec failed");
#endif
}

class Listener final : public efsw::FileWatchListener {
public:
    void handleFileAction(
        WatchID, const std::string&,
        const std::string&, Action act,
        std::string) final
    {
        if (act != Action::Modified) {
            return;
        }
        auto now = std::chrono::steady_clock::now();
        std::lock_guard lk(mx);
        if (!first && now - last < std::chrono::milliseconds(500)) {
            return;
        }
        first = false;
        last = now;
        if (!loop || !cb) {
            return;
        }
        loop->Post([fn = cb]{ fn(); });
    }
    void attach(radapter::Loop* l, std::function<void()> fn) {
        std::lock_guard lk(mx);
        loop = l;
        cb = std::move(fn);
        first = true;
    }
    void detach() {
        std::lock_guard lk(mx);
        loop = nullptr;
        cb = nullptr;
    }
private:
    std::mutex mx;
    radapter::Loop* loop = nullptr;
    std::function<void()> cb;
    std::chrono::steady_clock::time_point last{};
    bool first = true;
};

struct AppConfig {
    argparse::ArgumentParser& cli;
    Strings& lua_args;
    Strings& exprs;
    Listener* listener;
    bool shutdownOnLastClosed;
    radapter::GuiDriver const* gui = nullptr;
};

static std::function<void()> g_deferred;

static void runDeferred(void*)
{
    if (auto fn = std::move(g_deferred)) {
        fn();
    }
}

class AppState {
public:
    std::unique_ptr<radapter::Instance> inst;
    const AppConfig* config;
    Listener* listener;
    bool sigint = false;
    bool sigterm = false;
    bool wantReload = false;
    bool execOnReload = false;
    fut::MoveFunc<void()> onStopped;
    unsigned lastWindowClosedId = 0;

    static void onLastWindowClosed(void* ctx) {
        auto* self = static_cast<AppState*>(ctx);
        self->inst->Shutdown();
    }

    AppState(const AppConfig* _config) : config(_config), listener(_config->listener) {
        inst = std::make_unique<radapter::Instance>();
        auto* loop = inst->GetLoop();
        inst->sigShutdownDone.connect([this]{
            inst->GetLoop()->Stop();
            if (auto fn = std::move(onStopped)) {
                fn();
            }
        });
        loop->StartSignal(SIGINT, [this, loop]{
            sigint = true;
            loop->Post([this]{ shutdown(); });
        });
        loop->StartSignal(SIGTERM, [this, loop]{
            sigterm = true;
            loop->Post([this]{ shutdown(); });
        });

        auto* gui = config->gui;
        if (gui && gui->hasApplication()) {
            gui->initInstance(inst.get());
            if (config->shutdownOnLastClosed) {
                lastWindowClosedId = gui->onLastWindowClosed(&AppState::onLastWindowClosed, this);
            }
        }

        // --gui-record: start recording before user code runs (so windows created
        // during eval are captured) and save on any exit path.
        if (gui && gui->hasApplication()) {
            if (auto recPath = config->cli.present<std::string>("gui-record")) {
                gui->startRecording(inst.get(), *recPath);
                std::cerr << "# --gui-record: recording to " << *recPath << std::endl;
            }
        }

        if (config->cli["tags"] == true) {
            inst->EnableTags();
        }

        if (config->cli.is_used("schema")) {
            auto only = config->cli.get<std::vector<std::string>>("schema");
            std::cerr << JsonOf(inst->GetSchemas(only), true) << std::endl;
            std::exit(0);
        }

        bool debug = config->cli["debug"] == true;
        bool debugVscode = config->cli["debug-vscode"] == true;

        if (debug || debugVscode) {
            radapter::Instance::DebuggerOpts opts;
            opts.host = config->cli.get("debug-host");
            opts.port = config->cli.get<uint16_t>("debug-port");
            opts.vscode = debugVscode;
            inst->DebuggerConnect(opts);
        }

        inst->RegisterGlobal("args", radapter::BuildCliArgs(inst->LuaState(), config->lua_args));

        // --pre-script runs before any user script (and re-runs on every reload); local
        // filesystem only, takes no args of its own.
        if (auto ps = config->cli.present("pre-script")) {
            inst->EvalFile(radapter::fs::u8path(*ps));
        }

        for (auto& e: config->exprs) {
            inst->Eval(e);
        }

        if (auto f = config->cli.present("file")) {
            bool http = f->rfind("http://", 0) == 0 || f->rfind("https://", 0) == 0;
            if (http) {
                inst->EvalHttp(*f);
            } else {
                inst->EvalFile(radapter::fs::u8path(*f));
            }
        }

        // --gui-replay: once the event loop is running and windows exist, replay the
        // recorded events then exit. The single-shot fires after eval, inside the loop.
        if (gui && gui->hasApplication()) {
            if (auto replayPath = config->cli.present<std::string>("gui-replay")) {
                auto path = *replayPath;
                loop->StartTimer(1000, [this, gui, path]{
                    auto err = gui->replayFile(inst.get(), path, 1.0);
                    if (!err.empty()) {
                        std::cerr << "# --gui-replay error: " << err << std::endl;
                    }
                    inst->Shutdown();
                });
            }
        }

        // Lua reload() performs the same hot reload as -w, on demand and regardless of
        // whether a watcher is configured. RequestReload already deferred us out of the
        // Lua frame, but Shutdown still tears down this instance, so guard reentrancy.
        inst->sigReloadRequest.connect([this]{ requestReload(); });

        if (listener) {
            listener->attach(loop, [this]{ requestReload(); });
        }
    }

    ~AppState() {
        if (listener) {
            listener->detach();
        }
        if (config->gui && lastWindowClosedId) {
            config->gui->disconnect(lastWindowClosedId);
        }
    }

    void requestReload() {
        if (g_reloading) {
            return;
        }
        g_reloading = true;
        if (!reload()) {
            g_reloading = false;
        }
    }

    void shutdown() {
        inst->Shutdown(sigterm ? 500 : 5000);
    }

    bool reload() {
        if (auto cmd = config->cli.present("pre-reload")) {
            std::cerr << "# Pre-reload: " << *cmd << std::endl;
            if (int rc = std::system(cmd->c_str())) {
                std::cerr << "# Pre-reload command failed (exit " << rc
                          << "), keeping current instance" << std::endl;
                return false;
            }
        }
        execOnReload = config->cli["reload-exec"] == true;
        std::cerr << (execOnReload ? "# Restart..." : "# Hot reload...") << std::endl;
        wantReload = true;
        inst->Shutdown();
        return true;
    }
};

int main (int argc, char **argv) try {
    g_argv.assign(argv, argv + argc);
    bool shutdownOnLastClosed = false;
    bool guiRequested = false;
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--gui", 5) == 0) {
            guiRequested = true;
            break;
        }
    }
    radapter::GuiDriver const* gui = nullptr;
    if (guiRequested) {
        string err;
        auto* handle = radapter::OpenPluginLibrary("radapter_gui", &err);
        if (!handle) {
            std::cerr << "Error: --gui is unavailable: could not load the radapter_gui plugin:\n"
                      << err << std::endl;
            return 1;
        }
        using GetDriver = radapter::GuiDriver const*(*)();
        auto getDriver = reinterpret_cast<GetDriver>(
            radapter::PluginLibrarySymbol(handle, "radapter_gui_driver"));
        if (!getDriver || !(gui = getDriver())) {
            std::cerr << "Error: the radapter_gui plugin does not export radapter_gui_driver"
                      << std::endl;
            return 1;
        }
        gui->initApplication(argc, argv);
    }
    std::vector<std::string> args;
    if (gui) {
        args = gui->arguments();
    } else {
        for (int i = 0; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }
    }

    std::vector<std::string> exprs;
    std::vector<std::string> watch_dirs;
    Strings lua_args;
    auto ver = fmt::format(
        "{}.{}{} ({}+{})",
        radapter::VerMajor,
        radapter::VerMinor,
        radapter::JIT ? "-jit" : "",
        radapter::BuildId,
        radapter::BuildDate);
    argparse::ArgumentParser cli(argv[0], ver);
    cli.add_argument("file")
        .nargs(argparse::nargs_pattern::optional)
        .help("Execute file");
    cli.add_argument("args")
        .nargs(argparse::nargs_pattern::any)
        .action([&](std::string_view str){
            lua_args.emplace_back(str);
        })
        .help("Args array to be passed to script");
    cli.add_argument("-e", "--eval")
        .append()
        .store_into(exprs)
        .help("Execute expressions from cli");
    cli.add_argument("--gui")
        .flag()
        .help("Enable native gui mode (quits when the last GUI window is closed)");
    cli.add_argument("--gui-no-auto-quit")
        .flag()
        .help("Like --gui, but keep running after the last GUI window is closed");
    cli.add_argument("--gui-record")
        .help("Implies --gui. Record all GUI interactions to a JSON file for later replay");
    cli.add_argument("--gui-replay")
        .help("Implies --gui. Replay a recorded JSON file of GUI interactions, then exit");
    cli.add_argument("--watch-dir", "-w")
        .append()
        .store_into(watch_dirs)
        .help("Reload on modified files in <dir>");
    cli.add_argument("--pre-reload")
        .help("Shell command to run before each hot reload (e.g. a rebuild); "
              "the reload is skipped if it exits non-zero");
    cli.add_argument("--pre-script")
        .help("Lua file (local filesystem) to run before the main script, on every "
              "reload; takes no args of its own");
    cli.add_argument("--reload-exec", "-r")
        .flag()
        .help("On hot reload, re-exec the (rebuilt) binary instead of rebuilding "
              "the instance in-process (POSIX only); picks up changes baked into "
              "the executable such as embedded QML/scripts");
    cli.add_argument("--plugin-dirs")
        .flag()
        .help("Print the plugin search directories in lookup order, then exit");
    cli.add_argument("--schema")
        .nargs(argparse::nargs_pattern::any)
        .default_value(std::vector<std::string>{})
        .help("Print config schema (optionally only for the given worker names)");
    cli.add_argument("--tags")
        .flag()
        .help("Enable the tag registry (tags.subscribe/get/source/changed)");
    cli.add_argument("--debug")
        .flag()
        .help("Enable debugger Mobdebug");
    cli.add_argument("--debug-vscode")
        .flag()
        .help("Debugger vscode implementation (json-based Mobdebug extension)");
    cli.add_argument("--debug-host")
        .default_value("127.0.0.1")
        .help("Debugger listen host");
    cli.add_argument("--debug-port")
        .scan<'u', uint16_t>()
        .default_value(uint16_t{8172})
        .help("Debugger listen port");
    std::string epilog =
        "Environment:\n"
        "  NO_COLOR=<any>         Disable ANSI colors in log output\n"
        "  CLICOLOR_FORCE=<any>   Force ANSI colors in log output even when stderr is\n"
        "                         not a terminal; takes precedence over NO_COLOR\n";
    epilog += "\nThe --gui, --gui-no-auto-quit, --gui-record and --gui-replay flags load the\n"
              "radapter_gui plugin; without it they fail at startup.\n";
    cli.add_epilog(epilog);
    try {
        cli.parse_args(args);
    } catch (std::exception& e) {
        std::cerr << "Error: " << e.what() << std::endl;
        std::cerr << cli << std::endl;
        return 1;
    }
    if (cli.is_used("plugin-dirs")) {
        for (auto const& dir: radapter::PluginSearchDirs()) {
            std::cout << dir << '\n';
        }
        return 0;
    }
    // auto-quit on last window close is the default for any --gui* mode;
    // --gui-no-auto-quit opts out
    if (gui && gui->hasApplication() && cli["gui-no-auto-quit"] != true) {
        shutdownOnLastClosed = true;
    }

    std::optional<Listener> listener;
    std::optional<FileWatcher> watcher;

    if (watch_dirs.size()) {
        watcher.emplace();
        listener.emplace();
        for (auto& dir: watch_dirs) {
            auto id = watcher->addWatch(dir, &*listener, true);
            if (id < 0) {
                std::cerr << "# WARN: could not watch: " << dir << ": " << Errors::Log::getLastErrorLog() << std::endl;
            } else {
                std::cerr << "# Watching directory: " << dir << std::endl;
            }
        }
    }

    AppConfig cfg{cli, lua_args, exprs, listener ? &*listener : nullptr, shutdownOnLastClosed, gui};

    if (gui && gui->hasApplication()) {
        std::unique_ptr<AppState> state;
        fut::MoveFunc<bool()> startState;
        startState = [&]() -> bool {
            try {
                state = std::make_unique<AppState>(&cfg);
            } catch (std::exception& e) {
                std::cerr << (g_reloading ? "# Hot reload error: " : "Critical: ") << e.what() << std::endl;
                g_reloading = false;
                state.reset();
                return false;
            }
            gui->attach(state->inst->GetLoop());
            // teardown must not run inside the uv callback that emitted ShutdownDone:
            // defer it to the Qt event loop
            state->onStopped = [&]{
                g_deferred = [&]{
                    bool exec = state->execOnReload;
                    bool reload = state->wantReload;
                    int code = state->inst->ExitCode();
                    gui->detach();
                    state.reset();
                    g_reloading = false;
                    if (exec) {
                        reexec();
                    }
                    if (!reload) {
                        g_exited = true;
                        g_exit_code = code;
                        gui->exit(code);
                        return;
                    }
                    if (!startState()) {
                        g_exited = true;
                        g_exit_code = 1;
                        gui->exit(1);
                        return;
                    }
                    std::cerr << "# Hot reload done." << std::endl;
                };
                gui->schedule(&runDeferred, nullptr);
            };
            return true;
        };
        if (!startState()) {
            return 1;
        }
        if (watcher) {
            watcher->watch();
        }
        auto aboutId = gui->onAboutToQuit([](void*){
            std::cerr << "# About to quit" << std::endl;
        }, nullptr);
        int rc = g_exited ? g_exit_code : gui->exec();
        // exit() returns from exec() before the final deferred deletes are
        // dispatched; flush them while the QCoreApplication is still alive
        gui->flushDeferred();
        gui->disconnect(aboutId);
        if (state) {
            gui->detach();
            state.reset();
        }
        gui->destroyApplication();
        return rc;
    }

    if (watcher) {
        watcher->watch();
    }
    for (;;) {
        std::unique_ptr<AppState> state;
        try {
            state = std::make_unique<AppState>(&cfg);
        } catch (std::exception& e) {
            std::cerr << (g_reloading ? "# Hot reload error: " : "Critical: ") << e.what() << std::endl;
            return 1;
        }
        state->inst->GetLoop()->Run();
        bool exec = state->execOnReload;
        bool reload = state->wantReload;
        int code = state->inst->ExitCode();
        state.reset();
        g_reloading = false;
        if (exec) {
            reexec();
        }
        if (!reload) {
            g_exited = true;
            g_exit_code = code;
            break;
        }
        std::cerr << "# Hot reload done." << std::endl;
    }
    return g_exit_code;
} catch (std::exception& exc) {
    std::cerr << "Critical: " << exc.what() << std::endl;
    return 1;
}
