#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "radapter/json.hpp"
#include "radapter/utils.hpp"
#include "workers/worker_impl.hpp"
#include "instance_impl.hpp"
#include "utils.hpp"
#include <fmt/args.h>
#include "builtin.hpp"
#include "glua/glua.hpp"
#include "lua.hpp"
#include "plugin/static_plugins.hpp"
#include <algorithm>
#include <exception>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#ifdef RADAPTER_MUSL
#include "dlfcn.h"
#include "plugin/plugin_provider.hpp"
#else
#include <dlfcn.h>
#endif
#include <unistd.h>
#endif

using namespace radapter;
using namespace glua;


#ifdef RADAPTER_JIT

static bool is_int(lua_State* L, int idx, lua_Integer& i, lua_Number& n) {
    n = lua_tonumber(L, idx);
    i = lua_tointeger(L, idx);
    if (n == lua_Number(i)) {
        return true;
    } else {
        return false;
    }
}

#endif

void builtin::help::PrintStack(lua_State* L, string msg) {
    auto top = lua_gettop(L);
    for (auto i = 1; i <= top; ++i) {
        lua_pushcfunction(L, protect<api::Format>);
        lua_pushvalue(L, i);
        lua_pcall(L, 1, 1, 0);
        msg += fmt::format("\n{}: {}", i, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    Instance::FromLua(L)->Debug("radapter", "Printing Stack: {}", msg);
}

#ifdef RADAPTER_JIT
#define luaL_tolstring radapter::compat::luaL_tolstring
#endif

Bytes* builtin::help::testBytes(lua_State* L, int idx) {
    return TestBytes(L, idx);
}

static Bytes const& checkBytes(lua_State* L, int idx) {
    if (auto b = builtin::help::testBytes(L, idx)) {
        return *b;
    }
    Raise("arg #{} is not bytes, but a {}", idx, luaL_typename(L, idx));
}

void builtin::help::pushBytes(lua_State* L, Bytes const& bytes) {
    PushBytes(L, bytes);
}

int builtin::api::Bytes(lua_State* L) {
    switch (lua_type(L, 1)) {
    case LUA_TNONE:
    case LUA_TNIL: {
        help::pushBytes(L, radapter::Bytes{});
        break;
    }
    case LUA_TSTRING: {
        size_t len;
        auto s = lua_tolstring(L, 1, &len);
        help::pushBytes(L, radapter::Bytes(s, len));
        break;
    }
    case LUA_TTABLE: {
        vector<uint8_t> b;
        for (int i = 1; ; ++i) {
            lua_rawgeti(L, 1, i);
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                break;
            }
            auto n = lua_tonumber(L, -1);
            auto v = lua_Integer(n);
            if (!lua_isnumber(L, -1) || lua_Number(v) != n || v < 0 || 255 < v) {
                Raise("bytes(): item #{} is not a byte (integer 0-255)", i);
            }
            b.push_back(uint8_t(v));
            lua_pop(L, 1);
        }
        help::pushBytes(L, radapter::Bytes(std::move(b)));
        break;
    }
    case LUA_TUSERDATA: {
        help::pushBytes(L, checkBytes(L, 1));
        break;
    }
    default:
        Raise("bytes(): cannot convert a {}", luaL_typename(L, 1));
    }
    return 1;
}


int builtin::api::Format(lua_State* L) {
    int idx = 2;
    auto top = lua_gettop(L);
    string_view fmt;
    if (top == 1) {
        fmt = "{}";
        idx--;
    } else {
        size_t len;
        auto s = luaL_tolstring(L, 1, &len);
        fmt = {s, len};
        lua_pop(L, 1);
    }
    /// Collect the arguments. `numbers_as_double` forces the float reading of a
    /// number: a LuaJIT number is a double, so an integral value (0.0 from a
    /// telemetry field, say) must still take a float spec like {:.3f}.
    auto collect = [&](bool numbers_as_double) {
        fmt::dynamic_format_arg_store<fmt::format_context> args;
        args.reserve(size_t(top - idx + 1), 0);
        for (int i = idx; i <= top; ++i) {
            switch (lua_type(L, i)) {
            case LUA_TBOOLEAN: {
                args.push_back(lua_toboolean(L, i) != 0);
                break;
            }
            case LUA_TNUMBER: {
                if (numbers_as_double) {
                    args.push_back(lua_tonumber(L, i));
                    break;
                }
#ifdef RADAPTER_JIT
                lua_Integer i2;
                lua_Number n2;
                if (is_int(L, i, i2, n2)) {
                    args.push_back(i2);
                } else {
                    args.push_back(n2);
                }
#else
                if (lua_isinteger(L, i)) {
                    args.push_back(lua_tointeger(L, i));
                } else {
                    args.push_back(lua_tonumber(L, i));
                }
#endif
                break;
            }
            case LUA_TSTRING: {
                size_t len;
                auto s = lua_tolstring(L, i, &len);
                args.push_back(string_view{s, len});
                break;
            }
            case LUA_TTABLE: {
                args.push_back(JsonOf(Value(L, i)));
                break;
            }
            case LUA_TFUNCTION: {
                args.push_back("<func>");
                break;
            }
            case LUA_TTHREAD: {
                args.push_back("<thread>");
                break;
            }
            case LUA_TUSERDATA:
            case LUA_TLIGHTUSERDATA: {
                size_t len;
                auto s = luaL_tolstring(L, i, &len);
                args.push_back(string{s, len});
                lua_pop(L, 1);
                break;
            }
            default:
                args.push_back("<nil>");
            }
        }
        return args;
    };

    std::string str;
    try {
        auto args = collect(false);
        str = fmt::vformat(fmt, args);
    } catch (fmt::format_error&) {
        // the integer reading was rejected by the spec — read the numbers as the
        // doubles they are in Lua and let a genuinely bad spec raise
        auto args = collect(true);
        str = fmt::vformat(fmt, args);
    }
    lua_pushlstring(L, str.data(), str.size());
    return 1;
}

void builtin::help::PushPathPart(lua_State* L, string_view part) {
    auto n = tryInt(part);
    if (n < 0) {
        lua_pushlstring(L, part.data(), part.size());
    } else {
        lua_pushinteger(L, n);
    }
}

// get(table, "deep:nested:key", sep = ':') -> nil/value
int builtin::api::Get(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TSTRING);
    auto sep = builtin::help::Sep(L, 3, 3, "get");

    lua_pushvalue(L, 1);
    auto k = builtin::help::toSV(L, 2);
    if (k.empty() || k == sep) {
        lua_pushvalue(L, 1);
        return 1;
    }
    size_t pos = 0;
    while(true) {
        auto ptr = k.find(sep, pos);
        if (ptr) {
            string_view part = k.substr(pos, ptr - pos);
            builtin::help::PushPathPart(L, part);
            if (!lua_istable(L, -2)) {
                lua_pop(L, 2);
                lua_pushnil(L);
                return 1;
            }
            lua_rawget(L, -2);
            if (lua_isnil(L, -1)) {
                return 1;
            }
            lua_remove(L, -2);
            if (ptr == string_view::npos) {
                return 1;
            }
        }
        pos = ptr + sep.size();
    }
}

// get(table, "deep:nested:key", val, sep = ':') -> table
int builtin::api::Set(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TSTRING);
    luaL_checkany(L, 3);
    auto sep = help::Sep(L, 4, 4, "set");

    lua_pushvalue(L, 1);
    auto k = help::toSV(L, 2);
    if (k.empty() || k == sep) {
        lua_pushvalue(L, 1);
        return 1;
    }
    size_t pos = 0;
    while(true) {
        auto ptr = k.find(sep, pos);
        if (ptr) {
            string_view part = k.substr(pos, ptr - pos);
            builtin::help::PushPathPart(L, part);
            if (ptr == string_view::npos) {
                lua_pushvalue(L, 3);
                lua_rawset(L, -3);
                lua_pushvalue(L, 1);
                return 1;
            } else {
                lua_rawget(L, -2);
                auto t = lua_type(L, -1);
                if (t != LUA_TTABLE) {
                    lua_pop(L, 1);
                    lua_newtable(L);
                    builtin::help::PushPathPart(L, part);
                    lua_pushvalue(L, -2);
                    lua_rawset(L, -4);
                }
                lua_remove(L, -2);
            }
        }
        pos = ptr + sep.size();
    }
}

struct LuaTimer {
    Instance* inst = nullptr;
    Loop::Id id = 0;
    int ref = LUA_NOREF;
    bool single = false;
};

static void stopLuaTimer(lua_State* L, LuaTimer* t) {
    if (t->id) {
        // GC during lua_close runs after the loop is gone; its timers died with it
        if (auto* loop = t->inst->GetLoop()) {
            loop->StopTimer(t->id);
            t->inst->_GetPrivate()->luaTimers.erase(t->id);
        }
        t->id = 0;
    }
    if (t->ref != LUA_NOREF) {
        luaL_unref(L, LUA_REGISTRYINDEX, t->ref);
        t->ref = LUA_NOREF;
    }
}

static int stopTimer(lua_State* L) {
    auto* t = static_cast<LuaTimer*>(luaL_checkudata(L, 1, "_each_timer"));
    stopLuaTimer(L, t);
    return 0;
}

static int gcTimer(lua_State* L) {
    auto* t = static_cast<LuaTimer*>(luaL_checkudata(L, 1, "_each_timer"));
    stopLuaTimer(L, t);
    t->~LuaTimer();
    return 0;
}

[[maybe_unused]]
static int timer(lua_State* L, bool oneshot) {
    luaL_checktype(L, 1, LUA_TNUMBER);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    auto period = lua_tointeger(L, 1);
    if (period < 0) {
        luaL_error(L, "each(): Negative period passed: %I", period);
    }
    auto* inst = Instance::FromLua(L);
    auto* ud = lua_udata(L, sizeof(LuaTimer));
    auto* t = new (ud) LuaTimer;
    t->inst = inst;
    t->single = oneshot;
    if (luaL_newmetatable(L, "_each_timer")) {
        luaL_Reg funcs[] = {
            {"Stop", stopTimer},
            {"__gc", gcTimer},
            {nullptr, nullptr},
        };
        lua_pushvalue(L, -1);
        lua_setfield(L, -2, "__index");
        luaL_setfuncs(L, funcs, 0);
    }
    lua_setmetatable(L, -2);
    lua_pushvalue(L, -1);
    t->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    if (inst->_GetPrivate()->shutdown) {
        return 1;
    }
    auto func = LuaFunction(L, 2);
    auto* loop = inst->GetLoop();
    auto id = loop->StartTimer(uint64_t(period), [inst, t, f = std::move(func)]() mutable {
        f.Call({}, [inst](std::string_view err) {
            inst->Error("timers", "Uncaught error:\n\t{}", err);
        });
        if (t->single && t->id) {
            inst->_GetPrivate()->luaTimers.erase(t->id);
            if (t->ref != LUA_NOREF) {
                luaL_unref(f._L, LUA_REGISTRYINDEX, t->ref);
                t->ref = LUA_NOREF;
            }
            t->id = 0;
        }
    }, !oneshot);
    t->id = id;
    inst->_GetPrivate()->luaTimers.insert(id);
    return 1;
}

int builtin::api::Each(lua_State* L) {
    return timer(L, false);
}

int builtin::api::After(lua_State* L) {
    return timer(L, true);
}

string_view builtin::help::toSV(lua_State* L, int idx) noexcept {
    size_t len;
    auto s = luaL_tolstring(L, idx, &len);
    lua_pop(L, 1);
    return {s, len};
}

int builtin::api::json_decode(lua_State* L) {
    size_t len;
    auto* str = luaL_checklstring(L, 1, &len);
    PushValue(L, ParseJson(L, string_view(str, len)));
    return 1;
}

int builtin::api::json_encode(lua_State* L) {
    bool pretty = false;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "pretty");
        pretty = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    } else if (!lua_isnoneornil(L, 2)) {
        Raise("json_encode: opts (arg #2) must be a table");
    }
    auto enc = JsonOf(Value(L, 1), pretty);
    lua_pushlstring(L, enc.data(), enc.size());
    return 1;
}

static char exitMarker;

bool builtin::help::isExitMarker(lua_State* L, int idx)
{
    return lua_type(L, idx) == LUA_TLIGHTUSERDATA && lua_touserdata(L, idx) == &exitMarker;
}

void builtin::help::pushExitMarker(lua_State* L)
{
    lua_pushlightuserdata(L, &exitMarker);
}

int builtin::traceback(lua_State* L) noexcept {
    if (help::isExitMarker(L, 1)) {
        lua_pushvalue(L, 1);
        return 1;
    }
    auto msg = std::string(help::toSV(L, 1));
    luaL_traceback(L, L, msg.c_str(), 1);
    return 1;
}

int builtin::api::ExitNative(lua_State* L) {
    auto* inst = Instance::FromLua(L);
    inst->SetExitCode(int(luaL_checkinteger(L, 1)));
    inst->GetLoop()->Post([inst]{
        inst->Shutdown();
    });
    help::pushExitMarker(L);
    return lua_error(L);
}

template<typename Fn>
inline void iterateTable(lua_State* L, Fn&& f) {
    assert(lua_type(L, -1) == LUA_TTABLE);
    lua_pushnil(L);
    while(lua_next(L, -2)) {
        auto was = lua_gettop(L);
        bool contin = true;
        if constexpr (std::is_invocable_r_v<void, Fn>) {
            f();
        } else {
            contin = f();
        }
        auto now = lua_gettop(L);
        if (was != now) {
            Raise("After calling an iterator function =>"
                      " stack is not of the same size (was: {} != now: {})",
                      was, now);
        }
        if (!contin) {
            lua_pop(L, 2);
            return;
        }
        lua_pop(L, 1);
    }
}

vector<Value> builtin::help::toArgs(lua_State* L, int start = 1) {
    vector<Value> args;
    auto top = lua_gettop(L);
    args.reserve(size_t(std::max(0, top - start + 1)));
    for (auto i = start; i <= top; ++i) {
        args.emplace_back(L, i);
    }
    return args;
}

Value builtin::help::FromWorker(lua_State* L, Worker* w) {
    return WorkerToLua(L, w);
}

Worker* builtin::help::ToWorker(Value const& v) {
    return WorkerFromLua(v);
}


struct ExtraHelper {
    ExtraFunctionPtr func;
};
DESCRIBE("radapter::ExtraHelper", ExtraHelper, void) {}

static int wrapFunc(lua_State* L) {
    auto args = builtin::help::toArgs(L, 1);
    auto res = (*glua::CheckUData<ExtraHelper>(L, lua_upvalueindex(1)).func)(Instance::FromLua(L), args);
    PushValue(L, res);
    return 1;
}

void radapter::PushFunction(lua_State* L, ExtraFunction func) {
    glua::Push(L, ExtraHelper{std::make_shared<ExtraFunction>(std::move(func))});
    lua_pushcclosure(L, builtin::protect<wrapFunc>, 1);
}

string_view builtin::help::Sep(lua_State* L, int idx, int argNum, const char* fname) {
    if (idx > lua_gettop(L) || lua_type(L, idx) == LUA_TNIL) {
        return ":";
    }
    luaL_checktype(L, idx, LUA_TSTRING);
    auto sep = toSV(L, idx);
    if (sep.empty()) {
        luaL_error(L, "empty 'sep' parameter #%d passed to %s()", argNum, fname);
    }
    return sep;
}

static thread_local string pluginError;

void radapter::PluginError(string msg) {
    pluginError = std::move(msg);
}

string radapter::PluginTakeError() {
    return std::exchange(pluginError, string{});
}

int radapter::RunPluginEntry(Instance* inst, PluginInit init, Value const* args, size_t argc, int ver_minor) noexcept
{
    if (inst->PluginCompatabilityVersion() != ver_minor) {
        PluginError("built for a different radapter version");
        return RadapterPluginVersionMismatch;
    }
    try {
        vector<Value> list;
        if (argc) {
            list.assign(args, args + argc);
        }
        init(inst, list);
        return 0;
    } catch (std::exception& e) {
        PluginError(e.what());
        return RadapterPluginFailed;
    }
}

namespace {

int loadStaticPlugin(Instance* self, string const& name,
    radapter::detail::StaticPluginRecord const* plugin, vector<Value> const& args)
{
    auto* d = self->_GetPrivate();
    if (plugin->meta.arch != Arch) {
        Raise("Could not load {} => plugin '{}' (category '{}') is built for {}, runtime is {}",
            name, plugin->meta.name, plugin->meta.category, plugin->meta.arch, Arch);
    }
    if (plugin->meta.minor_version != self->PluginCompatabilityVersion()) {
        Raise("Could not load {} => plugin '{}' (category '{}') is built for radapter ABI minor {}, runtime is {}",
            name, plugin->meta.name, plugin->meta.category,
            plugin->meta.minor_version, self->PluginCompatabilityVersion());
    }
    string key = "static:" + plugin->meta.name;
    if (d->loadedPlugins.count(key)) {
        Raise("Plugin: {} already loaded", name);
    }
    PluginTakeError();
    int rc = plugin->entry(self, args.data(), args.size());
    if (rc != 0) {
        auto msg = PluginTakeError();
        Raise("Could not load {} => {}", name, msg.empty() ? string("plugin failed to initialize") : msg);
    }
    d->loadedPlugins.insert(key);
    self->Debug("plugin", "initialized {}", plugin->meta.name);
    return 0;
}

}

#if defined(RADAPTER_STATIC) && !defined(RADAPTER_MUSL)

int builtin::api::LoadPlugin(lua_State *L)
{
    size_t len;
    auto* _name = luaL_checklstring(L, 1, &len);
    string name(_name, len);
    auto args = help::toArgs(L, 2);
    auto* self = Instance::FromLua(L);
    self->Debug("plugin", "load_plugin('{}')", name);
    auto const* plugin = detail::FindStaticPlugin(name);
    if (!plugin) {
        Raise("Could not load {} => no plugin of that name is linked into this executable", name);
    }
    return loadStaticPlugin(self, name, plugin, args);
}

void* radapter::OpenPluginLibrary(string const& name, string* error)
{
    auto const* plugin = detail::FindStaticPlugin(name);
    if (!plugin) {
        if (error) {
            *error = fmt::format("no plugin named '{}' is linked into this executable", name);
        }
        return nullptr;
    }
    return const_cast<detail::StaticPluginRecord*>(plugin);
}

void* radapter::PluginLibrarySymbol(void* handle, char const* name)
{
    if (!handle || !name) {
        return nullptr;
    }
    auto const* plugin = static_cast<detail::StaticPluginRecord const*>(handle);
    return detail::FindStaticPluginSymbol(plugin->meta.name, name);
}

#else

namespace {

#ifdef _WIN32
constexpr char const* libPrefix = "";
constexpr char const* libSuffix = ".dll";

void* openLib(string const& path, string& err) {
    auto* h = LoadLibraryA(path.c_str());
    if (!h) {
        err = fmt::format("LoadLibrary failed: error {}", DWORD(GetLastError()));
    }
    return h;
}

void* libSymbol(void* handle, char const* name) {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle), name));
}
#else
constexpr char const* libPrefix = "lib";
constexpr char const* libSuffix = ".so";

void* openLib(string const& path, string& err) {
    auto* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        auto* e = dlerror();
        err = e ? string(e) : string("dlopen failed");
    }
    return h;
}

void* libSymbol(void* handle, char const* name) {
    return dlsym(handle, name);
}
#endif

string canonicalKey(string const& path) {
    std::error_code ec;
    auto full = fs::weakly_canonical(path, ec);
    return ec ? path : full.string();
}

vector<string> metadataNamedFiles(string const& name)
{
    vector<string> files;
    for (auto const& dir: PluginSearchDirs()) {
        std::error_code ec;
        fs::directory_iterator it(dir, ec);
        if (ec) {
            continue;
        }
        vector<fs::path> entries;
        for (auto const& entry: it) {
            if (entry.is_regular_file(ec)) {
                entries.push_back(entry.path());
            }
        }
        std::sort(entries.begin(), entries.end());
        for (auto const& file: entries) {
            if (file.extension() != radapter::detail::PluginLibrarySuffix()) {
                continue;
            }
            radapter::PluginMeta meta;
            if (!radapter::TryReadPluginMeta(file.string(), &meta)
                || meta.name != name || meta.arch != radapter::Arch
                || meta.minor_version != radapter::VerMinor) {
                continue;
            }
            files.push_back(file.string());
        }
    }
    return files;
}

vector<string> candidateFiles(string const& path)
{
    vector<string> candidates;
    bool shortName = !path.empty() && path.find('/') == string::npos && path.find('\\') == string::npos;
    if (shortName) {
        for (auto const& dir: PluginSearchDirs()) {
            candidates.push_back((fs::path(dir) / path).string());
        }
        // last resort: let the dynamic loader's own paths resolve the bare name
        candidates.push_back(path);
    } else {
        candidates.push_back(path);
    }
    vector<string> files;
    for (auto const& candidate: candidates) {
        fs::path p(candidate);
        if (p.filename().string().find('.') == string::npos) {
            files.push_back((p.parent_path() / (string(libPrefix) + p.filename().string() + libSuffix)).string());
        } else {
            files.push_back(candidate);
        }
    }
    return files;
}

}

void* radapter::OpenPluginLibrary(string const& name, string* error)
{
    if (auto const* plugin = detail::FindStaticPlugin(name)) {
        return const_cast<detail::StaticPluginRecord*>(plugin);
    }
#ifdef RADAPTER_MUSL
    RegisterExeSymbols();
#endif
    vector<string> errors;
    auto tryFiles = [&](vector<string> const& files) -> void* {
        for (auto const& file: files) {
            string err;
            if (auto* h = openLib(file, err)) {
                return h;
            }
            errors.push_back(fmt::format("{} => {}", file, err));
        }
        return nullptr;
    };
    if (void* h = tryFiles(candidateFiles(name))) {
        return h;
    }
    bool shortName = !name.empty() && name.find('/') == string::npos && name.find('\\') == string::npos;
    if (shortName) {
        if (void* h = tryFiles(metadataNamedFiles(name))) {
            return h;
        }
    }
    if (error) {
        *error = fmt::format("{}", fmt::join(errors, "\n"));
    }
    return nullptr;
}

void* radapter::PluginLibrarySymbol(void* handle, char const* name)
{
    if (!handle || !name) {
        return nullptr;
    }
    if (void* symbol = detail::FindStaticPluginSymbolByHandle(handle, name)) {
        return symbol;
    }
    return libSymbol(handle, name);
}

int builtin::api::LoadPlugin(lua_State *L)
{
#ifdef RADAPTER_MUSL
    RegisterExeSymbols();
#endif
    size_t len;
    auto* _path = luaL_checklstring(L, 1, &len);
    string path(_path, len);
    auto args = help::toArgs(L, 2);
    auto* self = Instance::FromLua(L);
    if (auto const* plugin = detail::FindStaticPlugin(path)) {
        self->Debug("plugin", "load_plugin('{}')", path);
        return loadStaticPlugin(self, path, plugin, args);
    }
    auto* d = self->_GetPrivate();
    vector<string> candidates;
    bool shortName = !path.empty() && path.find('/') == string::npos && path.find('\\') == string::npos;
    if (shortName) {
        for (auto const& dir: PluginSearchDirs()) {
            candidates.push_back((fs::path(dir) / path).string());
        }
        // last resort: let the dynamic loader's own paths resolve the bare name
        candidates.push_back(path);
    } else {
        candidates.push_back(path);
    }
    self->Debug("plugin", "load_plugin('{}'): {} candidate(s)", path, candidates.size());
    struct Attempt {
        string file;
        string shown;
    };
    auto makeAttempts = [](vector<string> const& names) {
        vector<Attempt> attempts;
        for (auto const& candidate: names) {
            Attempt att{candidate, candidate};
            fs::path p(candidate);
            if (p.filename().string().find('.') == string::npos) {
                att.file = (p.parent_path() / (string(libPrefix) + p.filename().string() + libSuffix)).string();
            }
            attempts.push_back(att);
        }
        return attempts;
    };
    void* handle = nullptr;
    string loaded;
    string key;
    vector<string> errors;
    auto tryAttempts = [&](vector<Attempt> const& attempts) {
        // a plugin is already loaded when any of its file names resolves to a loaded one
        for (auto const& att: attempts) {
            if (d->loadedPlugins.count(canonicalKey(att.file))) {
                Raise("Plugin: {} already loaded", att.shown);
            }
        }
        for (auto const& att: attempts) {
            std::error_code ec;
            if (fs::is_regular_file(att.file, ec)) {
                radapter::PluginMeta meta;
                string metaErr;
                if (!TryReadPluginMeta(att.file, &meta, &metaErr)) {
                    Raise("Could not load {} => {}", path, metaErr);
                }
                if (meta.arch != Arch) {
                    Raise("Could not load {} => plugin '{}' (category '{}') is built for {}, runtime is {}",
                        path, meta.name, meta.category, meta.arch, Arch);
                }
                if (meta.minor_version != self->PluginCompatabilityVersion()) {
                    Raise("Could not load {} => plugin '{}' (category '{}') is built for radapter ABI minor {}, runtime is {}",
                        path, meta.name, meta.category,
                        meta.minor_version, self->PluginCompatabilityVersion());
                }
            }
            string err;
            handle = openLib(att.file, err);
            if (!handle) {
                self->Debug("plugin", "  {}: {}", att.file, err);
                errors.push_back(fmt::format("{} => {}", att.shown, err));
                continue;
            }
            self->Debug("plugin", "  {}: loaded", att.file);
            loaded = att.shown;
            key = canonicalKey(att.file);
            break;
        }
    };
    tryAttempts(makeAttempts(candidates));
    if (!handle && shortName) {
        tryAttempts(makeAttempts(metadataNamedFiles(path)));
    }
    if (!handle) {
        Raise("Could not load {} => {}", path, fmt::join(errors, "\n"));
    }
    // never dlclose a handle here: the dynamic loader may have returned an
    // already-loaded library (same soname), and unloading it would run that
    // library's destructors under the running process
    auto* metaSym = libSymbol(handle, "radapter_plugin_meta");
    if (!metaSym) {
        Raise("Could not load {} => {} does not export radapter_plugin_meta", path, loaded);
    }
    radapter::PluginMeta meta;
    std::string metaErr;
    if (!ParsePluginMetaBlob(reinterpret_cast<char const*>(metaSym), &meta, &metaErr)) {
        Raise("Could not load {} => {} carries invalid plugin metadata: {}", path, loaded, metaErr);
    }
    if (meta.arch != Arch) {
        Raise("Could not load {} => plugin '{}' (category '{}') is built for {}, runtime is {}",
            path, meta.name, meta.category, meta.arch, Arch);
    }
    if (meta.minor_version != self->PluginCompatabilityVersion()) {
        Raise("Could not load {} => plugin '{}' (category '{}') is built for radapter ABI minor {}, runtime is {}",
            path, meta.name, meta.category,
            meta.minor_version, self->PluginCompatabilityVersion());
    }
    using Entry = int(*)(Instance*, Value const*, size_t);
    auto entry = reinterpret_cast<Entry>(libSymbol(handle, "radapter_plugin_entry"));
    if (!entry) {
        Raise("Could not load {} => {} does not export radapter_plugin_entry", path, loaded);
    }
    PluginTakeError();
    int rc = entry(self, args.data(), args.size());
    if (rc != 0) {
        auto msg = PluginTakeError();
        if (rc == RadapterPluginVersionMismatch) {
            Raise("Could not load {} => {}", path, msg.empty() ? string("version mismatch") : msg);
        }
        Raise("Could not load {} => {}", path, msg.empty() ? string("plugin failed to initialize") : msg);
    }
    d->loadedPlugins.insert(key);
    self->Debug("plugin", "initialized {}", loaded);
    return 0;
}

#endif

static void pushPluginMeta(lua_State* L, radapter::PluginMeta const& meta)
{
    lua_newtable(L);
    lua_pushlstring(L, meta.name.data(), meta.name.size());
    lua_setfield(L, -2, "name");
    lua_pushlstring(L, meta.category.data(), meta.category.size());
    lua_setfield(L, -2, "category");
    lua_pushlstring(L, meta.arch.data(), meta.arch.size());
    lua_setfield(L, -2, "arch");
    lua_pushinteger(L, lua_Integer(meta.minor_version));
    lua_setfield(L, -2, "minor_version");
}

int builtin::api::FindPlugin(lua_State* L)
{
    auto category = help::toSV(L, 1);
    string_view name;
    if (lua_gettop(L) >= 2 && !lua_isnil(L, 2)) {
        name = help::toSV(L, 2);
    }
    auto* inst = Instance::FromLua(L);
    auto path = radapter::FindPlugin(radapter::PluginLogToInstance(inst), category, name);
    if (path.empty()) {
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, path.data(), path.size());
    }
    return 1;
}

int builtin::api::PluginInfo(lua_State* L)
{
    auto path = string(help::toSV(L, 1));
    if (auto const* plugin = detail::FindStaticPlugin(path)) {
        pushPluginMeta(L, plugin->meta);
        return 1;
    }
#if defined(RADAPTER_STATIC) && !defined(RADAPTER_MUSL)
    Raise("plugin_meta: no plugin named '{}' is linked into this executable", path);
#else
    auto meta = ReadPluginMeta(path);
    pushPluginMeta(L, meta);
#endif
    return 1;
}

namespace radapter::builtin::workers
{

static InitSystem _all[] = {
    test, modbus, websocket,
    redis, sql, serial, can,
    cyphal, process, stdio, local, mqtt, http,
    httpserver, qmlpage, net
};

InitSystem* all = _all;
size_t count = std::size(_all);

}
