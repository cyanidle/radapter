#include <efsw/efsw.hpp>
#include "radapter/radapter.hpp"
#include "radapter/utils.hpp"
#include "radapter/json.hpp"
#include "radapter/loop.hpp"
#include "argparse.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "radapter/gui_driver.hpp"

#ifdef RADAPTER_MUSL
// crtbegin's frame_dummy registers the main image's .eh_frame with libgcc at
// startup, which walks and sorts every FDE. The unwinder finds the same FDEs
// through dl_iterate_phdr, so the registration is pure cost here; --wrap in
// the musl executable link points it at these.
extern "C" {
void __wrap___register_frame_info(void const*, void*) {}
void* __wrap___deregister_frame_info(void const*) { return nullptr; }
}
#endif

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
    fmt::print(stderr, "# Re-exec is not supported on this platform\n");
#else
    auto exe = executablePath();
    std::vector<char*> a;
    for (auto& s : g_argv) a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    fmt::print(stderr, "# Re-exec: {}\n", exe);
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

struct Cli {
    // option storage: argparse writes into the pointers below
    char const* evalValue = nullptr;
    char const* watchValue = nullptr;
    char const* guiRecord = nullptr;
    char const* guiReplay = nullptr;
    char const* preReload = nullptr;
    char const* preScript = nullptr;
    char const* debugHost = "127.0.0.1";
    char const* debugPortValue = nullptr;
    int debugPort = 8172;
    int version = 0;
    int gui = 0;
    int guiNoAutoQuit = 0;
    int reloadExec = 0;
    int pluginDirs = 0;
    int schema = 0;
    int tags = 0;
    int debug = 0;
    int debugVscode = 0;

    Strings eval;
    Strings watchDirs;
    Strings schemaNames;
    Strings luaArgs;
    std::string file;
};

static int OnEval(argparse*, argparse_option const* opt)
{
    auto* cli = reinterpret_cast<Cli*>(opt->data);
    cli->eval.emplace_back(cli->evalValue);
    return 0;
}

static int OnWatchDir(argparse*, argparse_option const* opt)
{
    auto* cli = reinterpret_cast<Cli*>(opt->data);
    cli->watchDirs.emplace_back(cli->watchValue);
    return 0;
}

struct AppConfig {
    Cli const& cli;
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
            if (config->cli.guiRecord) {
                gui->startRecording(inst.get(), config->cli.guiRecord);
                fmt::print(stderr, "# --gui-record: recording to {}\n", config->cli.guiRecord);
            }
        }

        if (config->cli.tags) {
            inst->EnableTags();
        }

        if (config->cli.schema) {
            fmt::print(stderr, "{}\n", JsonOf(inst->GetSchemas(config->cli.schemaNames), true));
            std::exit(0);
        }

        if (config->cli.debug || config->cli.debugVscode) {
            radapter::Instance::DebuggerOpts opts;
            opts.host = config->cli.debugHost;
            opts.port = static_cast<uint16_t>(config->cli.debugPort);
            opts.vscode = config->cli.debugVscode;
            inst->DebuggerConnect(opts);
        }

        inst->RegisterGlobal("args", radapter::BuildCliArgs(inst->LuaState(), config->cli.luaArgs));

        // --pre-script runs before any user script (and re-runs on every reload); local
        // filesystem only, takes no args of its own.
        if (config->cli.preScript) {
            inst->EvalFile(radapter::fs::u8path(config->cli.preScript));
        }

        for (auto& e: config->cli.eval) {
            inst->Eval(e);
        }

        if (!config->cli.file.empty()) {
            auto const& f = config->cli.file;
            bool http = f.rfind("http://", 0) == 0 || f.rfind("https://", 0) == 0;
            if (http) {
                inst->EvalHttp(f);
            } else {
                inst->EvalFile(radapter::fs::u8path(f));
            }
        }

        // --gui-replay: once the event loop is running and windows exist, replay the
        // recorded events then exit. The single-shot fires after eval, inside the loop.
        if (gui && gui->hasApplication()) {
            if (config->cli.guiReplay) {
                auto path = std::string(config->cli.guiReplay);
                loop->StartTimer(1000, [this, gui, path]{
                    auto err = gui->replayFile(inst.get(), path, 1.0);
                    if (!err.empty()) {
                        fmt::print(stderr, "# --gui-replay error: {}\n", err);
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
        if (config->cli.preReload) {
            fmt::print(stderr, "# Pre-reload: {}\n", config->cli.preReload);
            if (int rc = std::system(config->cli.preReload)) {
                fmt::print(stderr, "# Pre-reload command failed (exit {}), keeping current instance\n", rc);
                return false;
            }
        }
        execOnReload = config->cli.reloadExec != 0;
        fmt::print(stderr, "{}\n", execOnReload ? "# Restart..." : "# Hot reload...");
        wantReload = true;
        inst->Shutdown();
        return true;
    }
};

int main (int argc, char **argv) try {
    g_argv.assign(argv, argv + argc);
    bool shutdownOnLastClosed = false;
    bool guiRequested = false;
    bool helpRequested = false;
    for (int i = 1; i < argc; ++i) {
        char const* arg = argv[i];
        if (strcmp(arg, "--") == 0) {
            break;
        }
        // An option's value is not a flag: "-h" there is data.
        if (strcmp(arg, "-e") == 0 || strcmp(arg, "--eval") == 0
            || strcmp(arg, "-w") == 0 || strcmp(arg, "--watch-dir") == 0
            || strcmp(arg, "--pre-reload") == 0 || strcmp(arg, "--pre-script") == 0
            || strcmp(arg, "--debug-host") == 0 || strcmp(arg, "--debug-port") == 0
            || strcmp(arg, "--gui-record") == 0 || strcmp(arg, "--gui-replay") == 0) {
            if (strncmp(arg, "--gui", 5) == 0) {
                guiRequested = true;
            }
            ++i;
            continue;
        }
        if (strncmp(arg, "--gui", 5) == 0) {
            guiRequested = true;
        } else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            helpRequested = true;
        }
    }
    // argparse prints the help and exits before any GUI use; loading the Qt
    // plugin first would make `--gui --help` pay for the whole toolchain.
    radapter::GuiDriver const* gui = nullptr;
    if (guiRequested && !helpRequested) {
        string err;
        auto* handle = radapter::OpenPluginLibrary("radapter_gui", &err);
        if (!handle) {
            fmt::print(stderr, "Error: --gui is unavailable: could not load the radapter_gui plugin:\n{}\n", err);
            return 1;
        }
        using GetDriver = radapter::GuiDriver const*(*)();
        auto getDriver = reinterpret_cast<GetDriver>(
            radapter::PluginLibrarySymbol(handle, "radapter_gui_driver"));
        if (!getDriver || !(gui = getDriver())) {
            fmt::print(stderr, "Error: the radapter_gui plugin does not export radapter_gui_driver\n");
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

    std::string program = args.front();
    auto ver = fmt::format(
        "{}.{}{} ({}+{})",
        radapter::VerMajor,
        radapter::VerMinor,
        radapter::JIT ? "-jit" : "",
        radapter::BuildId,
        radapter::BuildDate);
    Cli cli;
    argparse_option options[] = {
        OPT_HELP(),
        OPT_BOOLEAN('v', "version", &cli.version,
                    "print version information and exit", nullptr, 0, OPT_NONEG),
        OPT_STRING('e', "eval", &cli.evalValue,
                   "Execute expressions from cli", OnEval,
                   reinterpret_cast<intptr_t>(&cli), OPT_NONEG),
        OPT_BOOLEAN(0, "gui", &cli.gui,
                    "Enable native gui mode (quits when the last GUI window is closed)",
                    nullptr, 0, OPT_NONEG),
        OPT_BOOLEAN(0, "gui-no-auto-quit", &cli.guiNoAutoQuit,
                    "Like --gui, but keep running after the last GUI window is closed",
                    nullptr, 0, OPT_NONEG),
        OPT_STRING(0, "gui-record", &cli.guiRecord,
                   "Implies --gui. Record all GUI interactions to a JSON file for later replay",
                   nullptr, 0, OPT_NONEG),
        OPT_STRING(0, "gui-replay", &cli.guiReplay,
                   "Implies --gui. Replay a recorded JSON file of GUI interactions, then exit",
                   nullptr, 0, OPT_NONEG),
        OPT_STRING('w', "watch-dir", &cli.watchValue,
                   "Reload on modified files in <dir> (may be repeated)", OnWatchDir,
                   reinterpret_cast<intptr_t>(&cli), OPT_NONEG),
        OPT_STRING(0, "pre-reload", &cli.preReload,
                   "Shell command to run before each hot reload (e.g. a rebuild); "
                   "the reload is skipped if it exits non-zero",
                   nullptr, 0, OPT_NONEG),
        OPT_STRING(0, "pre-script", &cli.preScript,
                   "Lua file (local filesystem) to run before the main script, on every "
                   "reload; takes no args of its own",
                   nullptr, 0, OPT_NONEG),
        OPT_BOOLEAN('r', "reload-exec", &cli.reloadExec,
                    "On hot reload, re-exec the (rebuilt) binary instead of rebuilding "
                    "the instance in-process (POSIX only); picks up changes baked into "
                    "the executable such as embedded QML/scripts",
                    nullptr, 0, OPT_NONEG),
        OPT_BOOLEAN(0, "plugin-dirs", &cli.pluginDirs,
                    "Print the plugin search directories in lookup order, then exit",
                    nullptr, 0, OPT_NONEG),
        OPT_BOOLEAN(0, "schema", &cli.schema,
                    "Print config schema, optionally only for the given worker names "
                    "(passed as positional arguments), then exit",
                    nullptr, 0, OPT_NONEG),
        OPT_BOOLEAN(0, "tags", &cli.tags,
                    "Enable the tag registry (tags.subscribe/get/source/changed)",
                    nullptr, 0, OPT_NONEG),
        OPT_BOOLEAN(0, "debug", &cli.debug,
                    "Enable debugger Mobdebug", nullptr, 0, OPT_NONEG),
        OPT_BOOLEAN(0, "debug-vscode", &cli.debugVscode,
                    "Debugger vscode implementation (json-based Mobdebug extension)",
                    nullptr, 0, OPT_NONEG),
        OPT_STRING(0, "debug-host", &cli.debugHost,
                   "Debugger listen host (default 127.0.0.1)", nullptr, 0, OPT_NONEG),
        OPT_STRING(0, "debug-port", &cli.debugPortValue,
                   "Debugger listen port (default 8172)", nullptr, 0, OPT_NONEG),
        OPT_END(),
    };
    auto usage = fmt::format("{} [options] [file [args...]]", program);
    char const* usages[] = { usage.c_str(), nullptr };
    auto description = fmt::format(
        "Positional arguments:\n"
        "  file                Execute file\n"
        "  args                Args array to be passed to script\n"
        "\nVersion: {}\n", ver);
    std::string epilog =
        "Environment:\n"
        "  NO_COLOR=<any>         Disable ANSI colors in log output\n"
        "  CLICOLOR_FORCE=<any>   Force ANSI colors in log output even when stderr is\n"
        "                         not a terminal; takes precedence over NO_COLOR\n"
        "\nThe --gui, --gui-no-auto-quit, --gui-record and --gui-replay flags load the\n"
        "radapter_gui plugin; without it they fail at startup.\n";
    argparse parser;
    argparse_init(&parser, options, usages, 0);
    argparse_describe(&parser, description.c_str(), epilog.c_str());
    for (auto const& a: args) {
        if (a.rfind("--schema=", 0) == 0) {
            fmt::print(stderr, "Error: --schema takes no value; pass worker names as positional arguments\n");
            return 1;
        }
    }
    std::vector<char const*> args_ptr;
    args_ptr.reserve(args.size() + 1);
    for (auto const& a: args) {
        args_ptr.push_back(a.c_str());
    }
    args_ptr.push_back(nullptr);
    int positionalCount = argparse_parse(&parser, static_cast<int>(args.size()), args_ptr.data());
    std::vector<std::string> positional;
    positional.reserve(static_cast<size_t>(positionalCount));
    for (int i = 0; i < positionalCount; ++i) {
        positional.emplace_back(parser.out[i]);
    }
    if (cli.version) {
        fmt::print("{}\n", ver);
        return 0;
    }
    if (cli.schema) {
        cli.schemaNames = std::move(positional);
    } else if (!positional.empty()) {
        cli.file = positional.front();
        cli.luaArgs.assign(positional.begin() + 1, positional.end());
    }
    if (cli.debugPortValue) {
        auto const* begin = cli.debugPortValue;
        auto const* end = begin + std::strlen(begin);
        int value = 0;
        auto res = std::from_chars(begin, end, value);
        if (res.ec != std::errc{} || res.ptr != end || value < 0 || value > 65535) {
            fmt::print(stderr, "Error: --debug-port expects a value in 0..65535, got '{}'\n",
                       cli.debugPortValue);
            return 1;
        }
        cli.debugPort = value;
    }
    if (cli.pluginDirs) {
        for (auto const& dir: radapter::PluginSearchDirs()) {
            fmt::print("{}\n", dir);
        }
        return 0;
    }
    // auto-quit on last window close is the default for any --gui* mode;
    // --gui-no-auto-quit opts out
    if (gui && gui->hasApplication() && !cli.guiNoAutoQuit) {
        shutdownOnLastClosed = true;
    }

    std::optional<Listener> listener;
    std::optional<FileWatcher> watcher;

    if (!cli.watchDirs.empty()) {
        watcher.emplace();
        listener.emplace();
        for (auto& dir: cli.watchDirs) {
            auto id = watcher->addWatch(dir, &*listener, true);
            if (id < 0) {
                fmt::print(stderr, "# WARN: could not watch: {}: {}\n", dir, Errors::Log::getLastErrorLog());
            } else {
                fmt::print(stderr, "# Watching directory: {}\n", dir);
            }
        }
    }

    AppConfig cfg{cli, listener ? &*listener : nullptr, shutdownOnLastClosed, gui};

    if (gui && gui->hasApplication()) {
        std::unique_ptr<AppState> state;
        fut::MoveFunc<bool()> startState;
        startState = [&]() -> bool {
            try {
                state = std::make_unique<AppState>(&cfg);
            } catch (std::exception& e) {
                fmt::print(stderr, "{}{}\n", g_reloading ? "# Hot reload error: " : "Critical: ", e.what());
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
                    fmt::print(stderr, "# Hot reload done.\n");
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
            fmt::print(stderr, "# About to quit\n");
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
            fmt::print(stderr, "{}{}\n", g_reloading ? "# Hot reload error: " : "Critical: ", e.what());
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
        fmt::print(stderr, "# Hot reload done.\n");
    }
    return g_exit_code;
} catch (std::exception& exc) {
    fmt::print(stderr, "Critical: {}\n", exc.what());
    return 1;
}
