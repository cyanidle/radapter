#include <efsw/efsw.hpp>
#include "radapter/radapter.hpp"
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

#ifdef RADAPTER_GUI
#include <QCoreApplication>
#include <QApplication>
#include <QGuiApplication>
#include <QTimer>
#include <QSocketNotifier>
#include <QJsonDocument>
#include <QFile>
#include <uv.h>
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

// Runs before any user code so scripts see `args` already split and cannot re-run it.
static radapter::Value buildCliArgs(radapter::Instance* inst, Strings const& tokens) {
    auto L = inst->LuaState();
    auto args = radapter::Value::Map(L);
    for (auto const& token: tokens) {
        auto eq = token.find('=');
        bool named = eq != std::string::npos && eq > 0;
        for (size_t i = 0; named && i < eq; ++i) {
            auto c = token[i];
            named = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                || c == '_' || c == '-';
        }
        if (named) {
            args.Set(std::string_view(token.data(), eq),
                     radapter::Value::From(L, std::string_view(token.data() + eq + 1, token.size() - eq - 1)));
        } else {
            args.Append(radapter::Value::From(L, std::string_view(token)));
        }
    }
    return args;
}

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

#ifdef RADAPTER_GUI
// Drives the instance's libuv loop from the Qt event loop while the remaining Qt
// workers still need QCoreApplication. The backend fd wakes on uv events; a Qt
// timer reproduces uv_backend_timeout for uv timers.
class UvPump : public QObject {
public:
    void attach(radapter::Loop* l) {
        loop = l;
        timer = new QTimer(this);
        timer->setSingleShot(true);
        QObject::connect(timer, &QTimer::timeout, this, [this]{ run(); });
        int fd = uv_backend_fd(loop->Handle());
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
        int timeout = uv_backend_timeout(loop->Handle());
        if (timeout < 0) {
            timer->stop();
        } else {
            timer->start(timeout);
        }
    }
    radapter::Loop* loop = nullptr;
    QTimer* timer = nullptr;
    QSocketNotifier* notifier = nullptr;
    bool poll = false;
};
#endif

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
    fut::MoveFunc<void()> onStopped;
#ifdef RADAPTER_GUI
    QObject qtContext;
#endif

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

#ifdef RADAPTER_GUI
        if (auto* gapp = qobject_cast<QGuiApplication*>(qApp); gapp && config->shutdownOnLastClosed) {
            QObject::connect(gapp, &QGuiApplication::lastWindowClosed, &qtContext, [inst=inst.get()]{
                inst->Shutdown();
            });
        }
#endif

#ifdef RADAPTER_GUI
        if (qobject_cast<QGuiApplication*>(qApp)) {
            inst->EnableGui();
        }
#endif

        // --gui-record: start recording before user code runs (so windows created
        // during eval are captured) and save on any exit path.
        if constexpr (radapter::GUI) {
#ifdef RADAPTER_GUI
            if (auto recPath = config->cli.present<std::string>("gui-record")) {
                auto path = QString::fromStdString(*recPath);
                radapter::gui::StartRecording(inst.get());
                std::cerr << "# --gui-record: recording to " << *recPath << std::endl;

                auto saveRec = [this, path, saved = std::make_shared<bool>(false)] {
                    if (*saved) return;
                    *saved = true;
                    try {
                        auto evs = radapter::gui::StopRecording(inst.get());
                        auto data = QJsonDocument::fromVariant(evs).toJson(QJsonDocument::Indented);
                        QFile f(path);
                        if (!f.open(QIODevice::WriteOnly))
                            radapter::Raise("QML_Tester: cannot write '{}'", path.toStdString());
                        f.write(data);
                    } catch (std::exception& e) {
                        std::cerr << "# --gui-record: save error: " << e.what() << std::endl;
                    }
                };
                inst->sigShutdownRequest.connect(saveRec);
                QObject::connect(qApp, &QCoreApplication::aboutToQuit, &qtContext, saveRec);
            }
#endif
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

        inst->RegisterGlobal("args", buildCliArgs(inst.get(), config->lua_args));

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
        if constexpr (radapter::GUI) {
#ifdef RADAPTER_GUI
            if (auto replayPath = config->cli.present<std::string>("gui-replay")) {
                auto path = QString::fromStdString(*replayPath);
                loop->StartTimer(1000, [this, path]{
                    try {
                        radapter::gui::ReplayFile(path, 1.0);
                    } catch (std::exception& e) {
                        std::cerr << "# --gui-replay error: " << e.what() << std::endl;
                    }
                    inst->Shutdown();
                });
            }
#endif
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
#ifdef RADAPTER_GUI
    std::unique_ptr<QCoreApplication> app;
    for (auto it = argv; it != argv + argc; ++it) {
        if (strncmp(*it, "--gui", 5) == 0) {
            auto gapp = new QApplication(argc, argv);
            gapp->setQuitOnLastWindowClosed(false);
            app.reset(gapp);
            break;
        }
    }
#endif
#ifdef RADAPTER_GUI
    if (!app) {
        app.reset(new QCoreApplication(argc, argv));
    }
    // QtQuick.Dialogs' fallback file dialog persists its state via QSettings, which warns
    // unless the application identity is set — give it one so the GUI runs noise-free
    QCoreApplication::setOrganizationName("radapter");
    QCoreApplication::setOrganizationDomain("radapter.local");
    QCoreApplication::setApplicationName("radapter");
    std::vector<std::string> args;
    for (auto a: app->arguments()) {
        args.push_back(a.toStdString());
    }
#else
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
#endif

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
    if constexpr (!radapter::GUI) {
        epilog += "\nThis is a headless build: the --gui, --gui-no-auto-quit, --gui-record,\n"
                  "and --gui-replay flags are accepted but rejected at startup (RADAPTER_GUI\n"
                  "was OFF, or the Qt GUI development packages were missing, at configure\n"
                  "time).\n";
    }
    cli.add_epilog(epilog);
    try {
        cli.parse_args(args);
    } catch (std::exception& e) {
        std::cerr << "Error: " << e.what() << std::endl;
        std::cerr << cli << std::endl;
        return 1;
    }
    if constexpr (!radapter::GUI) {
        for (auto flag : {"gui", "gui-no-auto-quit", "gui-record", "gui-replay"}) {
            if (cli.is_used(flag)) {
                std::cerr << "Error: --" << flag << " is unavailable: this radapter build is "
                          "headless (RADAPTER_GUI was OFF, or the Qt GUI development packages "
                          "were missing, at configure time). Rebuild with -DRADAPTER_GUI=ON to "
                          "require GUI support." << std::endl;
                return 1;
            }
        }
    }
#ifdef RADAPTER_GUI
        // auto-quit on last window close is the default for any --gui* mode;
        // --gui-no-auto-quit opts out
        if (cli["gui-no-auto-quit"] != true) {
            if (auto* guiApp = qobject_cast<QGuiApplication*>(app.get())) {
                shutdownOnLastClosed = true;
            }
        }
#endif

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

    AppConfig cfg{cli, lua_args, exprs, listener ? &*listener : nullptr, shutdownOnLastClosed};

#ifdef RADAPTER_GUI
    if (qobject_cast<QGuiApplication*>(app.get())) {
        UvPump pump;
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
            pump.attach(state->inst->GetLoop());
            // teardown must not run inside the uv callback that emitted ShutdownDone:
            // defer it to the Qt event loop
            state->onStopped = [&]{
                QTimer::singleShot(0, app.get(), [&]{
                    bool exec = state->execOnReload;
                    bool reload = state->wantReload;
                    int code = state->inst->ExitCode();
                    pump.detach();
                    state.reset();
                    g_reloading = false;
                    if (exec) {
                        reexec();
                    }
                    if (!reload) {
                        g_exited = true;
                        g_exit_code = code;
                        app->exit(code);
                        return;
                    }
                    if (!startState()) {
                        g_exited = true;
                        g_exit_code = 1;
                        app->exit(1);
                        return;
                    }
                    std::cerr << "# Hot reload done." << std::endl;
                });
            };
            return true;
        };
        if (!startState()) {
            return 1;
        }
        if (watcher) {
            watcher->watch();
        }
        QObject::connect(qApp, &QCoreApplication::aboutToQuit, &state->qtContext, []{
            std::cerr << "# About to quit" << std::endl;
        });
        int rc = g_exited ? g_exit_code : app->exec();
        // quit() returns from exec() before the final deferred deletes are
        // dispatched; flush them while the QCoreApplication is still alive
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        if (state) {
            pump.detach();
            state.reset();
        }
        return rc;
    }
#endif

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
