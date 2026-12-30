#include <efsw/efsw.hpp>
#include "radapter/radapter.hpp"
#include "radapter/utils.hpp"
#include "radapter/json.hpp"
#include "radapter/loop.hpp"
#include <argparse/argparse.hpp>
#include <fmt/ranges.h>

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
    bool gui = false;
    bool guiNoAutoQuit = false;
    bool reloadExec = false;
    bool pluginDirs = false;
    bool definitions = false;
    bool schema = false;
    bool tags = false;
    bool debug = false;
    bool debugVscode = false;
    std::string guiRecord;
    std::string guiReplay;
    std::string guiPlugin;
    std::string preReload;
    std::string preScript;
    std::string debugHost = "127.0.0.1";
    int debugPort = 8172;
    std::optional<radapter::LogLevel> logLevel;

    Strings eval;
    Strings watchDirs;
    Strings schemaNames;
    Strings luaArgs;
    std::string file;
};

struct AppConfig {
    Cli const& cli;
    Listener* listener;
    bool shutdownOnLastClosed;
    radapter::GuiDriver const* gui = nullptr;
};

static void printAboutToQuit(void*)
{
    fmt::print(stderr, "# About to quit\n");
}

struct QtGuard {
    radapter::GuiDriver const* gui = nullptr;
    ~QtGuard() {
        if (gui) {
            gui->destroyApplication();
        }
    }
};

class AppState {
public:
    std::unique_ptr<radapter::Instance> inst;
    const AppConfig* config;
    Listener* listener;
    bool sigint = false;
    bool sigterm = false;
    bool wantReload = false;
    bool execOnReload = false;
    bool immediateExit = false;
    int immediateCode = 0;
    unsigned lastWindowClosedId = 0;

    static void onLastWindowClosed(void* ctx) {
        auto* self = static_cast<AppState*>(ctx);
        self->inst->Shutdown();
    }

    static void onReplayDone(void* ctx, string const& err) {
        auto* self = static_cast<AppState*>(ctx);
        if (!err.empty()) {
            fmt::print(stderr, "# --gui-replay error: {}\n", err);
        }
        self->inst->Shutdown();
    }

    AppState(const AppConfig* _config) : config(_config), listener(_config->listener) {
        inst = std::make_unique<radapter::Instance>();
        inst->SetLogLevel(config->cli.logLevel.value_or(radapter::DefaultLogLevel));
        auto* loop = inst->GetLoop();
        inst->sigShutdownDone.connect([this]{
            inst->GetLoop()->Stop();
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
                lastWindowClosedId = gui->onLastWindowClosed(
                    inst.get(), &AppState::onLastWindowClosed, this);
            }
        }

        // --gui-record: start recording before user code runs (so windows created
        // during eval are captured) and save on any exit path.
        if (gui && gui->hasApplication()) {
            if (!config->cli.guiRecord.empty()) {
                gui->startRecording(inst.get(), config->cli.guiRecord);
                fmt::print(stderr, "# --gui-record: recording to {}\n", config->cli.guiRecord);
            }
        }

        if (config->cli.tags) {
            inst->EnableTags();
        }

        if (config->cli.schema) {
            fmt::print(stderr, "{}\n", JsonOf(inst->GetSchemas(config->cli.schemaNames), true));
            immediateExit = true;
            return;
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
        if (!config->cli.preScript.empty()) {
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
            if (!config->cli.guiReplay.empty()) {
                auto path = config->cli.guiReplay;
                loop->StartTimer(1000, [this, gui, path]{
                    gui->replayFile(inst.get(), path, 1.0, &AppState::onReplayDone, this);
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
        if (!config->cli.preReload.empty()) {
            fmt::print(stderr, "# Pre-reload: {}\n", config->cli.preReload);
            if (int rc = std::system(config->cli.preReload.c_str())) {
                fmt::print(stderr, "# Pre-reload command failed (exit {}), keeping current instance\n", rc);
                return false;
            }
        }
        execOnReload = config->cli.reloadExec;
        fmt::print(stderr, "{}\n", execOnReload ? "# Restart..." : "# Hot reload...");
        wantReload = true;
        inst->Shutdown();
        return true;
    }
};

// One Instance at a time, rebuilt on hot reload. Runs on the thread that owns the
// uv loop: the main thread, or the engine thread in --gui mode.
static int RunEngine(AppConfig const& cfg, bool& execRequested)
{
    bool guiMode = cfg.gui && cfg.gui->hasApplication();
    bool aboutToQuitHooked = false;
    for (;;) {
        std::unique_ptr<AppState> state;
        try {
            state = std::make_unique<AppState>(&cfg);
        } catch (std::exception& e) {
            fmt::print(stderr, "{}{}\n", g_reloading ? "# Hot reload error: " : "Critical: ", e.what());
            g_reloading = false;
            return 1;
        }
        if (state->immediateExit) {
            return 0;
        }
        if (guiMode && !aboutToQuitHooked) {
            cfg.gui->onAboutToQuit(&printAboutToQuit, nullptr);
            aboutToQuitHooked = true;
        }
        state->inst->GetLoop()->Run();
        bool reload = state->wantReload;
        execRequested = state->execOnReload;
        int code = state->inst->ExitCode();
        state.reset();
        g_reloading = false;
        if (execRequested || !reload) {
            return code;
        }
        fmt::print(stderr, "# Hot reload done.\n");
    }
}

static std::string VersionString()
{
    return fmt::format("{}.{}{} ({}+{})", radapter::VerMajor, radapter::VerMinor,
                       radapter::JIT ? "-jit" : "", radapter::BuildId, radapter::BuildDate);
}

// The whole CLI: argparse owns the table and the --help/--version actions, main only
// sees the parsed values. Qt is created from these flags afterwards, so an option value
// that reads "--gui" is data, not a flag.
static std::optional<Cli> ParseCli(int argc, char** argv)
{
    argparse::ArgumentParser program(argv[0], VersionString());
    program.add_description("radapter: Lua-scripted industrial integration runtime");
    program.add_epilog(
        "Environment:\n"
        "  NO_COLOR=<any>         Disable ANSI colors in log output\n"
        "  CLICOLOR_FORCE=<any>   Force ANSI colors in log output even when stderr is\n"
        "                         not a terminal; takes precedence over NO_COLOR\n"
        "\nThe --gui, --gui-no-auto-quit, --gui-record and --gui-replay flags load the\n"
        "first working Qt GUI plugin (radapter_qt5 or radapter_qt6); --gui-plugin\n"
        "<name> selects one by name. Without a GUI plugin they fail at startup.");

    Cli cli;
    program.add_argument("-e", "--eval").append().metavar("<lua>").store_into(cli.eval)
        .help("execute expressions from cli (may be repeated)");
    program.add_argument("--gui").store_into(cli.gui)
        .help("enable native gui mode (quits when the last GUI window is closed)");
    program.add_argument("--gui-no-auto-quit").store_into(cli.guiNoAutoQuit)
        .help("like --gui, but keep running after the last GUI window is closed");
    program.add_argument("--gui-plugin").metavar("<name>").store_into(cli.guiPlugin)
        .help("implies --gui; load the named gui plugin (for example radapter_qt5 or "
              "radapter_qt6) instead of the first one that loads");
    program.add_argument("--gui-record").metavar("<path>").store_into(cli.guiRecord)
        .help("implies --gui; record all GUI interactions to a JSON file for later replay");
    program.add_argument("--gui-replay").metavar("<path>").store_into(cli.guiReplay)
        .help("implies --gui; replay a recorded JSON file of GUI interactions, then exit");
    program.add_argument("-w", "--watch-dir").append().metavar("<dir>").store_into(cli.watchDirs)
        .help("reload on modified files in <dir> (may be repeated)");
    program.add_argument("--pre-reload").metavar("<cmd>").store_into(cli.preReload)
        .help("shell command to run before each hot reload (e.g. a rebuild); the reload "
              "is skipped if it exits non-zero");
    program.add_argument("--pre-script").metavar("<file>").store_into(cli.preScript)
        .help("Lua file (local filesystem) to run before the main script, on every reload");
    program.add_argument("-r", "--reload-exec").store_into(cli.reloadExec)
        .help("on hot reload, re-exec the (rebuilt) binary instead of rebuilding the "
              "instance in-process (POSIX only)");
    program.add_argument("--plugin-dirs").store_into(cli.pluginDirs)
        .help("print the plugin search directories in lookup order, then exit");
    program.add_argument("--definitions").store_into(cli.definitions)
        .help("print the Lua API type definitions (definitions.lua) to stdout, then exit");
    program.add_argument("--schema").store_into(cli.schema)
        .help("print config schema, optionally only for the given worker names "
              "(passed as positional arguments), then exit");
    program.add_argument("--tags").store_into(cli.tags)
        .help("enable the tag registry (tags.subscribe/get/source/changed)");
    program.add_argument("--log-level").metavar("<level>")
        .help("log level: D/I/W/E or debug/info/warn/error (the names log.set_level takes); "
              "default info");
    program.add_argument("--debug").store_into(cli.debug)
        .help("enable the debugger (Mobdebug)");
    program.add_argument("--debug-vscode").store_into(cli.debugVscode)
        .help("debugger vscode implementation (json-based Mobdebug extension)");
    program.add_argument("--debug-host").default_value(std::string("127.0.0.1"))
        .metavar("<host>").store_into(cli.debugHost)
        .help("debugger listen host (default 127.0.0.1)");
    program.add_argument("--debug-port").default_value(8172)
        .metavar("<port>").store_into(cli.debugPort)
        .help("debugger listen port (default 8172)");
    program.add_argument("file").nargs(0, 1).store_into(cli.file)
        .help("script to execute");
    program.add_argument("args").remaining().store_into(cli.luaArgs)
        .help("arguments for the script (key=value becomes args.key)");

    // argparse has no "--" terminator: split it out here, so everything after it
    // stays positional (the script and its arguments), as in any getopt-style CLI
    std::vector<std::string> tokens;
    std::vector<std::string> tail;
    bool literal = false;
    for (int i = 0; i < argc; ++i) {
        if (literal) {
            tail.emplace_back(argv[i]);
        } else if (i > 0 && std::strcmp(argv[i], "--") == 0) {
            literal = true;
        } else {
            tokens.emplace_back(argv[i]);
        }
    }
    try {
        program.parse_args(tokens);
    } catch (std::exception const& e) {
        fmt::print(stderr, "error: {}\n\n{}", e.what(), program.help().str());
        return std::nullopt;
    }
    if (cli.debugPort < 0 || cli.debugPort > 65535) {
        fmt::print(stderr, "error: --debug-port expects a value in 0..65535, got {}\n",
                   cli.debugPort);
        return std::nullopt;
    }
    if (auto lvl = program.present<std::string>("--log-level")) {
        radapter::LogLevel parsed;
        if (!describe::name_to_enum(*lvl, parsed)) {
            fmt::print(stderr, "error: --log-level expects one of [{}], got '{}'\n",
                       fmt::join(describe::enum_names<radapter::LogLevel>(), ", "), *lvl);
            return std::nullopt;
        }
        cli.logLevel = parsed;
    }
    for (auto& t : tail) {
        if (cli.file.empty()) {
            cli.file = std::move(t);
        } else {
            cli.luaArgs.push_back(std::move(t));
        }
    }
    return cli;
}

int main (int argc, char **argv) try {
    g_argv.assign(argv, argv + argc);
    auto parsed = ParseCli(argc, argv);
    if (!parsed) {
        return 1;
    }
    Cli cli = std::move(*parsed);
    if (cli.pluginDirs) {
        for (auto const& dir: radapter::PluginSearchDirs()) {
            fmt::print("{}\n", dir);
        }
        return 0;
    }
    if (cli.definitions) {
        fmt::print("{}", radapter::Definitions());
        return 0;
    }
    QtGuard qtGuard;
    radapter::GuiDriver const* gui = nullptr;
    if (cli.gui || cli.guiNoAutoQuit || !cli.guiPlugin.empty()
        || !cli.guiRecord.empty() || !cli.guiReplay.empty()) {
        auto log = radapter::PluginLogToStderr(cli.logLevel.value_or(radapter::DefaultLogLevel));
        auto candidates = radapter::FindPlugins(log, "gui", cli.guiPlugin);
        if (candidates.empty()) {
            if (!cli.guiPlugin.empty()) {
                fmt::print(stderr, "Error: --gui is unavailable: no radapter plugin of type 'gui' "
                    "is named '{}' (compiled-in plugins and {})\n",
                    cli.guiPlugin, fmt::join(radapter::PluginSearchDirs(), ", "));
            } else {
                fmt::print(stderr, "Error: --gui is unavailable: no radapter plugin of type 'gui' was found "
                    "(compiled-in plugins and {})\n", fmt::join(radapter::PluginSearchDirs(), ", "));
            }
            return 1;
        }
        using GetDriver = radapter::GuiDriver const*(*)();
        vector<string> failures;
        for (auto const& candidate: candidates) {
            string err;
            auto* handle = radapter::OpenPluginLibrary(candidate, &err);
            if (!handle) {
                log(radapter::debug, fmt::format("  {}: {}", candidate, err));
                failures.push_back(fmt::format("{}:\n{}", candidate, err));
                continue;
            }
            auto getDriver = reinterpret_cast<GetDriver>(
                radapter::PluginLibrarySymbol(handle, "radapter_gui_driver"));
            if (!getDriver || !(gui = getDriver())) {
                log(radapter::debug, fmt::format("  {}: no radapter_gui_driver", candidate));
                failures.push_back(fmt::format("{}: does not export radapter_gui_driver", candidate));
                continue;
            }
            log(radapter::debug, fmt::format("  {}: gui driver loaded", candidate));
            break;
        }
        if (!gui) {
            fmt::print(stderr, "Error: --gui is unavailable: could not load a gui plugin:\n{}\n",
                fmt::join(failures, "\n"));
            return 1;
        }
        gui->initApplication(argc, argv);
        qtGuard.gui = gui;
    }
    if (cli.schema) {
        if (!cli.file.empty()) {
            cli.schemaNames.push_back(std::move(cli.file));
        }
        cli.schemaNames.insert(cli.schemaNames.end(), cli.luaArgs.begin(), cli.luaArgs.end());
    }
    // auto-quit on last window close is the default for any --gui* mode;
    // --gui-no-auto-quit opts out
    bool guiMode = gui != nullptr;
    bool shutdownOnLastClosed = guiMode && !cli.guiNoAutoQuit;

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
    if (watcher) {
        watcher->watch();
    }
    int code = 0;
    bool execRequested = false;
    if (!guiMode) {
        code = RunEngine(cfg, execRequested);
        if (execRequested) {
            reexec();
            return 1;
        }
        return code;
    }
    // --gui: the Qt event loop owns the main thread, the engine gets its own and
    // asks the loop to quit once the last instance is gone
    std::thread engine([&]{
        code = RunEngine(cfg, execRequested);
        gui->exit(code);
    });
    gui->startLoop();
    engine.join();
    if (execRequested) {
        gui->destroyApplication();
        qtGuard.gui = nullptr;
        reexec();
        return 1;
    }
    return code;
} catch (std::exception& exc) {
    fmt::print(stderr, "Critical: {}\n", exc.what());
    return 1;
}
