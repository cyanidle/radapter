#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "lua.hpp"
#include <clocale>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <curl/curl.h>
#include <thread>
#include "embed/embedded.hpp"
#include "fmt/compile.h"
#include "glua/glua.hpp"
#include "instance_impl.hpp"
#include "pretty.hpp"
#include "radapter/utils.hpp"

namespace radapter {

static int _dummy;
static void* instKey = &_dummy;

static void luaShutdown(lua_State* L, optional<unsigned> timeout) {
    Instance::FromLua(L)->Shutdown(timeout ? *timeout : 5000);
}

static void luaReload(lua_State* L) {
    Instance::FromLua(L)->RequestReload();
}

int Instance::Impl::onShutdown(lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    Instance::FromLua(L)->d->shutdownHandlers.emplace_back(L, 1);
    return 0;
}

// workers["unique-name"] -> the worker object with that name, or nil
static int workers_index(lua_State* L) {
    auto* inst = Instance::FromLua(L);
    auto* w = inst->GetWorker(string_view(luaL_checkstring(L, 2)));
    if (!w || w->_luaSelfRef == LUA_NOREF) {
        lua_pushnil(L);
        return 1;
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, w->_luaSelfRef);
    return 1;
}

extern "C" {
int luaopen_lfs(lua_State *L);
int luaopen_socket_core(lua_State *L);
}

static int load_embedded_module(lua_State* L);

// Register a module loader in package.preload so require(name) works lazily,
// without eagerly running the module at startup.
static void set_preload(lua_State* L, const char* name, lua_CFunction openf) {
    lua_getglobal(L, "package");
    lua_getfield(L, -1, "preload");
    lua_pushcfunction(L, openf);
    lua_setfield(L, -2, name);
    lua_pop(L, 2);
}

static std::atomic<unsigned> _curr_id = 0;

static int _gen_id(lua_State* L) {
    lua_pushinteger(L, _curr_id.fetch_add(1, std::memory_order_relaxed));
    return 1;
}

// schema()                  -> table of every worker's config schema (as --schema prints)
// schema("RedisCache")       -> that worker's schema, or nil
// schema("RedisCache","Sql") -> map of just the named workers' schemas
static int lua_schema(lua_State* L) {
    vector<string> only;
    for (int i = 1, n = lua_gettop(L); i <= n; ++i) {
        if (lua_type(L, i) == LUA_TSTRING) only.emplace_back(lua_tostring(L, i));
    }
    auto res = Instance::FromLua(L)->GetSchemas(only);
    if (only.size() == 1) {
        PushValue(L, res.Get(only.front()));
    } else {
        PushValue(L, res);
    }
    return 1;
}

// raise the message captured as upvalue 1 (used for both __call and __index)
static int unavailableError(lua_State* L) {
    return luaL_error(L, "%s", lua_tostring(L, lua_upvalueindex(1)));
}

// register a global stub that raises `msg` on any call or index, so a feature used
// before it is enabled reports the cause instead of a nil call/index error
static void registerUnavailable(lua_State* L, const char* name, const char* msg) {
    lua_newtable(L);                                  // stub
    lua_newtable(L);                                  // metatable
    lua_pushstring(L, msg);
    lua_pushcclosure(L, unavailableError, 1);         // closure capturing msg
    lua_pushvalue(L, -1);                             // use it for both metamethods
    lua_setfield(L, -3, "__index");
    lua_setfield(L, -2, "__call");
    lua_setmetatable(L, -2);
    lua_setglobal(L, name);
}

static void emitDoneWhenIdle(Instance* inst)
{
    auto* d = inst->_GetPrivate();
    if (std::exchange(d->shutdownIdleArmed, true)) {
        return;
    }
    if (d->shutdownTimer) {
        d->loop->StopTimer(d->shutdownTimer);
        d->shutdownTimer = 0;
    }
    inst->Fibers()->Stop(d->shutdownTimeout);
    if (!std::exchange(d->shutdownDone, true)) {
        inst->ShutdownDone();
    }
}

Instance::Instance() :
    d(new Impl)
{
    d->self = this;
    // Lua converts numbers through the C library (snprintf/strtod), so a comma
    // LC_NUMERIC from the environment would turn tostring(0.5) into "0,5" and leak
    // into every protocol string a script builds. Lua's reference semantics are the
    // C locale; pin LC_NUMERIC to it.
    setlocale(LC_NUMERIC, "C");
    auto L = _L = luaL_newstate();
    lua_gc(L, LUA_GCSTOP, 0);
    defer _restart([&]{
        lua_gc(L, LUA_GCRESTART, 0);
    });

    luaL_openlibs(L);

    lua_pushlightuserdata(L, instKey);
    lua_pushlightuserdata(L, this);
    lua_rawset(L, LUA_REGISTRYINDEX);

    lua_newtable(L);
    lua_pushinteger(L, debug);
    lua_pushcclosure(L, builtin::protect<Impl::luaLog>, 1);
    lua_setfield(L, -2, "debug");
    lua_pushinteger(L, info);
    lua_pushcclosure(L, builtin::protect<Impl::luaLog>, 1);
    lua_setfield(L, -2, "info");
    lua_pushinteger(L, warn);
    lua_pushcclosure(L, builtin::protect<Impl::luaLog>, 1);
    lua_setfield(L, -2, "warn");
    lua_pushinteger(L, error);
    lua_pushcclosure(L, builtin::protect<Impl::luaLog>, 1);
    lua_setfield(L, -2, "error");
    lua_pushcfunction(L, builtin::protect<Impl::log_handler>);
    lua_setfield(L, -2, "set_handler");
    lua_pushcfunction(L, builtin::protect<Impl::log_level>);
    lua_setfield(L, -2, "set_level");

    lua_newtable(L); //log. metatable
    lua_pushinteger(L, info);
    lua_pushcclosure(L, builtin::protect<Impl::log__call>, 1);
    lua_setfield(L, -2, "__call");
    lua_setmetatable(L, -2);

    lua_setglobal(L, "log");

    lua_register(L, "next_id", _gen_id);
    lua_register(L, "json_decode", builtin::protect<builtin::api::json_decode>);
    lua_register(L, "json_encode", builtin::protect<builtin::api::json_encode>);

    d->loop = std::make_unique<Loop>();
    d->httpAlive->loop = d->loop.get();
    d->fibers = std::make_unique<FiberPool>(this);
    lua_register(L, "__await_native", builtin::protect<builtin::api::AwaitNative>);
    lua_register(L, "__spawn_native", builtin::protect<builtin::api::SpawnNative>);
    lua_register(L, "__exit_native", builtin::protect<builtin::api::ExitNative>);
    builtin::help::pushExitMarker(L);
    lua_setglobal(L, "__exit_marker");

    lua_register(L, "shutdown", glua::Wrap<luaShutdown>);
    lua_register(L, "reload", glua::Wrap<luaReload>);
    lua_register(L, "on_shutdown", builtin::protect<Impl::onShutdown>);
    lua_register(L, "fmt", builtin::protect<builtin::api::Format>);
    lua_register(L, "bytes", builtin::protect<builtin::api::Bytes>);
    lua_register(L, "each", builtin::protect<builtin::api::Each>);
    lua_register(L, "after", builtin::protect<builtin::api::After>);
    lua_register(L, "get", builtin::protect<builtin::api::Get>);
    lua_register(L, "set", builtin::protect<builtin::api::Set>);
    lua_register(L, "schema", builtin::protect<lua_schema>);
    lua_register(L, "load_plugin", builtin::protect<builtin::api::LoadPlugin>);
    lua_register(L, "find_plugin", builtin::protect<builtin::api::FindPlugin>);
    lua_register(L, "plugin_meta", builtin::protect<builtin::api::PluginInfo>);

    lua_newtable(L);
    lua_newtable(L); // metatable
    lua_pushcfunction(L, builtin::protect<workers_index>);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    lua_setglobal(L, "workers");

    radapter::compat::prequiref(L, "lfs", luaopen_lfs, 0);
    lua_pop(L, 1);
    LoadEmbeddedFile("builtins");
    LoadEmbeddedFile("async");

    set_preload(L, "socket.core", luaopen_socket_core);
    set_preload(L, "socket", builtin::protect<load_embedded_module>);

    for (size_t i{}; i < builtin::plugins::selectedCount; ++i) {
        auto const& plugin = builtin::plugins::selected[i];
        if (RunPluginEntry(this, plugin.init, nullptr, 0, VerMinor) != 0) {
            auto msg = PluginTakeError();
            Raise("Plugin '{}' failed: {}", plugin.name, msg.empty() ? string("initialization failed") : msg);
        }
    }

    for (size_t i{}; i < builtin::workers::count; ++i) {
        builtin::workers::all[i](this);
    }

    // Globals that only exist once a feature is enabled (QML -> the gui plugin in
    // --gui mode, tags -> EnableTags via --tags) get an erroring stub so that using
    // them otherwise reports the cause instead of a bare "attempt to call/index a
    // nil value". The real value overwrites the stub when the feature is enabled.
    registerUnavailable(L, "QML", "QML worker is unavailable: run with --gui (needs the radapter_gui plugin)");
    registerUnavailable(L, "QML_Tester", "QML_Tester is unavailable: run with --gui (needs the radapter_gui plugin)");
    registerUnavailable(L, "tags", "tag API is unavailable: run with --tags");

    lua_pushboolean(L, false);
    lua_setglobal(L, "RADAPTER_GUI");
}

static int load_embedded_module(lua_State* L) {
    const char* mod = lua_tostring(L, 1);
    std::string name = mod ;//std::string("__builtin_") + mod;
    auto resource = fmt::format("scripts/{}.lua", mod);
    auto src = embedded::Find(resource);
    lua_pushcfunction(L, builtin::traceback);
    auto msgh = lua_gettop(L);
    auto status = luaL_loadbufferx(L, src.data(), src.size(), name.c_str(), radapter::JIT || radapter::Cross ? "t" : "b");
    if (status != LUA_OK) {
        Raise("Could not compile {}: {}", name, builtin::help::toSV(L));
    }
    status = lua_pcall(L, 0, 1, msgh);
    if (status != LUA_OK) {
        Raise("Could not load {}: {}", name, builtin::help::toSV(L));
    }
    return 1;
}

void Instance::LoadEmbeddedFile(string name, int opts)
{
    compat::prequiref(_L, name.c_str(), builtin::protect<load_embedded_module>, opts & LoadEmbedGlobal ? 1 : 0);
    if (!(opts & LoadEmbedNoPop)) {
        lua_pop(_L, 1);
    }
}

optional<fs::path> Instance::CurrentFile()
{
    return d->currentFile;
}

string Instance::CurrentScriptSource()
{
    auto* L = d->currentCaller;
    if (!L) {
        if (auto* fiber = Fiber::Current()) {
            L = fiber->LuaState();
        }
    }
    if (!L) {
        return {};
    }
    lua_Debug ar;
    for (int level = 0; lua_getstack(L, level, &ar); ++level) {
        if (!lua_getinfo(L, "Sl", &ar) || ar.currentline <= 0) {
            continue;
        }
        if (ar.source && ar.source[0] == '@') {
            return string(ar.source + 1);
        }
    }
    return {};
}

string Instance::ScriptBaseUrl() const
{
    return d->scriptBaseUrl;
}

Instance *Instance::FromLua(lua_State *L)
{
    lua_pushlightuserdata(L, instKey);
    lua_rawget(L, LUA_REGISTRYINDEX);
    auto res = lua_touserdata(L, -1);
    lua_pop(L, 1);
    return static_cast<Instance*>(res);
}

Value Instance::GetSchemas(vector<string> const& only)
{
    auto L = _L;
    auto res = Value::Map(L);
    for (auto& [k, gen]: d->schemas) {
        if (!only.empty() && std::find(only.begin(), only.end(), k) == only.end()) {
            continue;
        }
        res.Set(k, gen(L));
    }
    return res;
}

vector<Worker*> Instance::GetWorkers()
{
    return vector<Worker*>(d->workers.begin(), d->workers.end());
}

Worker* Instance::GetWorker(string_view name)
{
    for (auto* w: d->workers) {
        if (w->_Name == name) {
            return w;
        }
    }
    return nullptr;
}

std::runtime_error detail::doErr(fmt::string_view fmt, fmt::format_args args)
{
    return std::runtime_error(fmt::vformat(fmt, args));
}

void detail::doRaise(fmt::string_view fmt, fmt::format_args args)
{
    throw doErr(fmt, args);
}

void Instance::SetLogLevel(LogLevel lvl)
{
    d->globalLevel = lvl;
}

void Instance::SetLogLevel(string_view category, LogLevel lvl)
{
    d->perCat[string{category}] = lvl;
}

void Instance::Log(LogLevel lvl, const char *cat, fmt::string_view fmt, fmt::format_args args) try
{
    if (d->globalLevel > lvl) return;
    // cat may carry the worker name appended as "category/name" - filter by category alone
    auto baseCat = string_view{cat};
    baseCat = baseCat.substr(0, baseCat.find('/'));
    auto it = d->perCat.find(baseCat);
    if (it != d->perCat.end() && it->second > lvl) {
        return;
    }
    string_view name;
    if (!describe::enum_to_name(lvl, name)) {
        name = "<inval>";
    }
    auto dt = std::chrono::system_clock::now();
    auto c = string_view(cat);
    if (c.size() > d->logCatLen) {
        d->logCatLen = unsigned(c.size());
    }

    auto msg = fmt::vformat(fmt, args);
    std::string_view shown = msg;
    std::string pretty;
    auto const color = ColorizeLogs();
    if (auto styled = PrettyTraceback(msg, color)) {
        pretty = std::move(*styled);
        shown = pretty;
    }
    char stampBuf[40];
    auto tt = std::chrono::system_clock::to_time_t(dt);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(dt.time_since_epoch()).count() % 1000;
    if (ms < 0) ms += 1000;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    std::snprintf(stampBuf, sizeof(stampBuf), "%04d-%02d-%02dT%02d:%02d:%02d.%03lld",
        tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
        static_cast<long long>(ms));
    string_view stamp = stampBuf;
    fmt::print(stderr,
        FMT_COMPILE("{}|{}|{:>{}}| {}\n"),
        fmt::styled(stamp, MetadataStyle(color)),
        fmt::styled(name, LevelStyle(lvl, color)),
        fmt::styled(cat, MetadataStyle(color)),
        d->logCatLen, shown);
    ::fflush(stderr);

    if (d->luaLogHandler != LUA_NOREF && !d->insideLogHandler) {
        auto L = _L;
        lua_rawgeti(L, LUA_REGISTRYINDEX, d->luaLogHandler);
        LuaFunction handler(L, ConsumeTop);
        auto record = Value::Map(L);
        record.Set("level", Value::From(L, string_view(name)));
        record.Set("timestamp", Value::From(L, static_cast<int64_t>(tt)));
        record.Set("msg", Value::From(L, string_view(msg)));
        record.Set("category", Value::From(L, string_view(cat)));
        d->insideLogHandler = true;
        auto cleanup = [this]{
            d->insideLogHandler = false;
        };
        Fibers()->Run([drop = defer{cleanup}, self = std::move(handler), record, inst = this](Fiber*) {
            self.Call({record}, [inst](std::string_view err) {
                inst->Error("log handler", "Uncaught error:\n\t{}", err);
            });
        });
    }
} catch (std::exception& e) {
    fprintf(stderr, "Error in Log(): %s\n", e.what());
}

void Instance::RegisterSchema(const char *name, ExtraSchema schemaGen)
{
    d->schemas[name] = schemaGen;
}

struct FetchState {
    string body;
    string err;
    long status = 0;
};

static size_t fetchWrite(char* ptr, size_t size, size_t nmemb, void* userdata)
{
    auto* st = static_cast<FetchState*>(userdata);
    st->body.append(ptr, size * nmemb);
    return size * nmemb;
}

static fut::Future<string> httpGet(Instance* inst, string const& url, int timeoutMs = 30000)
{
    auto alive = inst->_GetPrivate()->httpAlive;
    fut::Promise<string> prom;
    auto fut = prom.GetFuture();
    std::thread([alive, prom = std::move(prom), url, timeoutMs]() mutable {
        FetchState st;
        CURL* easy = curl_easy_init();
        if (!easy) {
            st.err = "curl_easy_init failed";
        } else {
            char errbuf[CURL_ERROR_SIZE]{};
            curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
            curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, long(timeoutMs));
            curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, errbuf);
            curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &fetchWrite);
            curl_easy_setopt(easy, CURLOPT_WRITEDATA, &st);
            auto rc = curl_easy_perform(easy);
            if (rc != CURLE_OK) {
                st.err = errbuf[0] ? string(errbuf) : string(curl_easy_strerror(rc));
            } else {
                curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &st.status);
            }
            curl_easy_cleanup(easy);
        }
        std::lock_guard lk(alive->mx);
        if (!alive->alive) {
            return;
        }
        alive->loop->Post([prom = std::move(prom), st = std::move(st)]() mutable {
            if (!st.err.empty()) {
                prom(std::runtime_error(st.err));
            } else if (st.status < 200 || st.status >= 300) {
                prom(std::runtime_error(fmt::format("HTTP {}", st.status)));
            } else {
                prom(std::move(st.body));
            }
        });
    }).detach();
    return fut;
}

// package.searchers entry (installed only in HTTP mode): map a module name to a relative
// path and fetch it against the running script's base URL. Returns the loaded chunk on a
// hit, or an error string so `require` keeps trying the remaining searchers.
static int httpSearcher(lua_State* L)
{
    auto* inst = Instance::FromLua(L);
    auto const& base = inst->_GetPrivate()->scriptBaseUrl;
    if (base.empty()) {
        lua_pushstring(L, "\n\tno http base url");
        return 1;
    }
    string rel = luaL_checkstring(L, 1);
    for (auto& c: rel) {
        if (c == '.') c = '/';
    }
    rel += ".lua";
    auto url = Url::Resolve(Url(base), rel).String();

    string body;
    try {
        auto fut = httpGet(inst, url);
        body = Await(std::move(fut));
    } catch (std::exception& e) {
        lua_pushfstring(L, "\n\tno http '%s' (%s)", url.c_str(), e.what());
        return 1;
    }
    auto chunk = "@" + url;
    if (luaL_loadbufferx(L, body.data(), body.size(), chunk.c_str(), "t") != LUA_OK) {
        return lua_error(L);
    }
    lua_pushstring(L, url.c_str()); // loader arg (module "filename")
    return 2;
}

// Insert httpSearcher into package.searchers (5.4) / package.loaders (LuaJIT) at index 2,
// right after the preload searcher so preloaded modules (e.g. socket) still win, but
// everything else is tried over HTTP before the filesystem searchers.
static void installHttpSearcher(lua_State* L)
{
    lua_getglobal(L, "package");
    lua_getfield(L, -1, "searchers");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, -1, "loaders");
    }
    if (!lua_istable(L, -1)) {
        Raise("could not install http searcher: package.searchers missing");
    }
#ifdef RADAPTER_JIT
    int len = int(lua_objlen(L, -1));
#else
    int len = int(lua_rawlen(L, -1));
#endif
    for (int i = len; i >= 2; --i) {
        lua_rawgeti(L, -1, i);
        lua_rawseti(L, -2, i + 1);
    }
    lua_pushcfunction(L, httpSearcher);
    lua_rawseti(L, -2, 2);
    lua_pop(L, 2);
}

static void runChunkOnFiber(lua_State* L, string what)
{
    LuaFunction chunk(L, ConsumeTop);
    chunk.Call({}, [what = std::move(what)](std::string_view err) {
        Raise("{} error:\n\t{}", what, err);
    });
}

void Instance::EvalHttp(string const& url)
{
    Fibers()->Run([this, url](Fiber*) {
        string body;
        try {
            auto fut = httpGet(this, url);
            body = Await(std::move(fut));
        } catch (std::exception& e) {
            Error("radapter", "Could not fetch script {}: {}", url, e.what());
            Shutdown();
            return;
        }
        auto L = _L;
        d->scriptBaseUrl = url;
        installHttpSearcher(L);

        auto dir = Url::Resolve(Url(url), ".").String();
        RegisterGlobal("SCRIPT_PATH", Value::From(L, string_view(url)));
        RegisterGlobal("SCRIPT_DIR", Value::From(L, string_view(dir)));

        try {
            auto chunk = "@" + url;
            if (luaL_loadbufferx(L, body.data(), body.size(), chunk.c_str(), "t") != LUA_OK) {
                Raise("Error loading {}: {}", url, builtin::help::toSV(L));
            }
            runChunkOnFiber(L, std::move(chunk));
        } catch (std::exception& e) {
            Error("radapter", "EvalHttp: {}", e.what());
            Shutdown();
        }
    });
}

void Instance::EvalFile(fs::path path)
{
    path = fs::absolute(fs::weakly_canonical(path));

    auto L = _L;
    auto was = std::move(d->currentFile);
    defer revert([&]{
        d->currentFile = std::move(was);
    });
    d->currentFile = path;
    auto pstr = path.u8string();
    auto load = luaL_loadfile(L, string(pstr).c_str());
    if (load != LUA_OK) {
        Raise("Error loading file {}: {}", pstr, builtin::help::toSV(L));
    }

    auto dir = path.parent_path();
    // let `require` find modules sitting next to the script (absolute, so it holds
    // regardless of cwd or when the require runs). Prepend once.
    {
        auto entry = fmt::format("{0}/?.lua;{0}/?/init.lua;", dir.u8string());
        lua_getglobal(L, "package");
        lua_getfield(L, -1, "path");
        std::string cur = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
        lua_pop(L, 1);
        if (cur.compare(0, entry.size(), entry) != 0) {
            lua_pushstring(L, (entry + cur).c_str());
            lua_setfield(L, -2, "path");
        }
        lua_pop(L, 1);
    }

    auto dstr = dir.u8string();
    RegisterGlobal("SCRIPT_PATH", Value::From(L, string_view(pstr)));
    RegisterGlobal("SCRIPT_DIR", Value::From(L, string_view(dstr)));

    runChunkOnFiber(L, string(pstr));
}

void Instance::Eval(string_view code, string_view chunk)
{
    auto L = _L;
    RegisterGlobal("SCRIPT_PATH", Value(L));
    RegisterGlobal("SCRIPT_DIR", Value(L));

    auto load = luaL_loadbufferx(L, code.data(), code.size(), string{chunk}.c_str(), "t");
    if (load != LUA_OK) {
        Raise("Error loading code: {}", builtin::help::toSV(L));
    }
    runChunkOnFiber(L, string{chunk});
}

void Instance::RequestReload()
{
    // Defer so the calling Lua frame unwinds before the host tears this instance down.
    d->loop->Post([this]{ ReloadRequest(); });
}

void Instance::Shutdown(unsigned int timeout)
{
    if (d->shutdown) {
        return;
    }
    d->shutdown = true;
    d->shutdownTimeout = timeout;
    Warn("radapter", "Shutting down...");
    for (auto& fn : d->shutdownHandlers) {
        try {
            fn.Call({}, [inst = this](std::string_view err) {
                inst->Error("on_shutdown", "Uncaught error:\n\t{}", err);
            });
        } catch (ForcedShutdown const&) {
            // a handler may request exit (os.exit); the sequence still has to finish
        }
    }
    d->shutdownHandlers.clear();
    for (auto id: d->luaTimers) {
        d->loop->StopTimer(id);
    }
    d->luaTimers.clear();
    ShutdownRequest();
    d->shutdownTimer = d->loop->StartTimer(timeout, [this]{
        d->shutdownTimer = 0;
        if (!std::exchange(d->shutdownDone, true)) {
            ShutdownDone();
        }
    });
    if (d->workers.empty()) {
        d->loop->Post([this]{
            emitDoneWhenIdle(this);
        });
    }
}

lua_State *Instance::LuaState()
{
    return _L;
}

void Instance::SetExitCode(int code)
{
    d->exitCode = code;
}

int Instance::ExitCode() const
{
    return d->exitCode;
}

FiberPool* Instance::Fibers()
{
    return d->fibers.get();
}

Loop* Instance::GetLoop()
{
    return d->loop.get();
}

void Instance::_scheduleWorkerDelete(Worker* w)
{
    if (!w) {
        return;
    }
    if (w->_constructing) {
        // the factory flushes this once the constructor has returned
        w->_deleteDeferred = true;
        return;
    }
    if (std::exchange(w->_deleteScheduled, true)) {
        return;
    }
    // a posted delete runs after the current callback returns, like deleteLater did;
    // a worker that outlives this (instance teardown) is deleted by ~Instance
    d->loop->Post([this, w]{
        auto waiters = std::move(w->_deleteWaiters);
        w->_deleteWaiters.clear();
        delete w;
        if (!waiters.empty()) {
            // resolve on the next tick: the continuation may resume a fiber or
            // trigger more shutdowns, which must not run while a worker is mid-deletion
            d->loop->Post([waiters = std::move(waiters)]() mutable {
                for (auto& p: waiters) {
                    p();
                }
            });
        }
    });
}

void Instance::_workerDestroyed(Worker* w)
{
    d->workers.erase(w);
    if (d->workers.empty() && d->shutdown && d->loop) {
        // deferred: the fiber pool must not be stopped inside ~Worker, while a
        // half-destroyed worker may still receive signals from its children
        d->loop->Post([this]{ emitDoneWhenIdle(this); });
    }
}

Instance::~Instance()
{
    sigDestroying();
    {
        std::lock_guard lk(d->httpAlive->mx);
        d->httpAlive->alive = false;
    }
    d->shutdownHandlers.clear();
    // queued entries (e.g. spawn) hold Lua handles and promises that settle into
    // Lua when they are destroyed; drop them here while the state and the fiber
    // pool are still alive
    d->loop->ClearPosted();
    auto temp = d->workers; // modified due to deletion of each entry
    for (auto* w: temp) {
        delete w;
    }
    luaL_unref(_L, LUA_REGISTRYINDEX, d->luaLogHandler);
    d->luaLogHandler = LUA_NOREF;
    // the tag registry holds LuaFunctions whose destructors luaL_unref into L, so it
    // must be torn down before lua_close (else it unrefs into a freed state -> crash)
    d->tagRegistry.reset();
    // fibers hold refs to their Lua threads: release them before lua_close (the pool
    // unwinds whatever is still suspended, so nothing outlives the state)
    d->fibers.reset();
    // pending loop callbacks and timers may hold Lua values
    d->loop.reset();
    lua_close(_L);
    _L = nullptr;
    sigDestroyed();
}

void Instance::RegisterGlobal(const char *name, const Value &value)
{
    auto L = _L;
    PushValue(L, value);
    lua_setglobal(L, name);
}

void Instance::RegisterFunc(const char* name, ExtraFunction func)
{
    PushFunction(_L, std::move(func));
    lua_setglobal(_L, name);
}

int Instance::PluginCompatabilityVersion() const
{
    return VerMinor;
}

}
