#ifndef RADAPTER_HPP
#define RADAPTER_HPP

#include "logs.hpp"
#include "radapter/signal.hpp"
#include "radapter/worker.hpp"
#include "glua/glua.hpp"
#include "fibers.hpp"
#include "radapter/config.hpp"

#ifdef RADAPTER_GUI
#include <QVariant>
#endif

struct lua_State;
typedef int(*lua_CFunction)(lua_State*);

namespace radapter
{

template<typename Fn> struct defer {
    Fn f;
    defer(Fn f) : f(std::move(f)) {}
    ~defer() noexcept(false) {f();}
};
template<typename T> defer(T) -> defer<T>;

namespace compat {
int RADAPTER_API lua_absindex(lua_State *L, int i);
int RADAPTER_API luaL_getsubtable(lua_State *L, int i, const char *name);
void RADAPTER_API luaL_requiref(lua_State *L, const char *modname, lua_CFunction openf, int glb);
void RADAPTER_API prequiref(lua_State *L, const char *modname, lua_CFunction openf, int glb);
RADAPTER_API const char* luaL_tolstring(lua_State *L, int idx, size_t *len);

inline void rawgeti(lua_State* L, int idx, lua_Integer n) {
#ifdef RADAPTER_JIT
    lua_rawgeti(L, idx, static_cast<int>(n));
#else
    lua_rawgeti(L, idx, n);
#endif
}
inline void rawseti(lua_State* L, int idx, lua_Integer n) {
#ifdef RADAPTER_JIT
    lua_rawseti(L, idx, static_cast<int>(n));
#else
    lua_rawseti(L, idx, n);
#endif
}
}

#ifdef RADAPTER_GUI
QVariant RADAPTER_API ToQVariant(Value const& v);
Value RADAPTER_API FromQVariant(lua_State* L, QVariant const& v);
#endif

struct WorkerArguments;

namespace detail {
template<typename R, typename Cls, typename...Args>
static Value InvokeExtraMethod(Worker* self, R(Cls::*method)(Args...), WorkerArguments&& args);
}

class Instance;
using Factory = Worker*(*)(vector<Value> const&, Instance*);
using ExtraSchema = Value(*)(lua_State*);

template<typename T>
Value SchemaFor(lua_State* L) {
    T val{};
    Value res{L};
    PopulateSchema(val, res);
    return res;
}

struct WorkerArguments
{
    vector<Value> args;

    operator vector<Value>() { return std::move(args); }

    operator Value() {
        if (args.empty())
            Raise("Expected at least 1 argument");
        return args[0];
    }

    template<typename T>
    operator T() {
        return ParseAs<T>(Value(*this));
    }
};

template<typename T>
using if_valid_worker = std::enable_if_t<
    std::is_constructible_v<T, WorkerArguments, Instance*>
    && std::is_base_of_v<Worker, T>,
    int>;

template<typename T>
Worker* FactoryFor(vector<Value> const& args, Instance* parent) {
    return new T{WorkerArguments{args}, parent};
}

template<auto f>
Value AsExtraMethod(Worker* w, vector<Value> const& argList) {
    return detail::InvokeExtraMethod(w, f, WorkerArguments{argList});
}

void RADAPTER_API PushFunction(lua_State* L, ExtraFunction func);

class TagRegistry;
struct FiberPool;
class Loop;

class RADAPTER_API Instance
{
public:
    struct Impl;
    lua_State* _L = nullptr;
    explicit Instance();
    virtual ~Instance();

    Instance(Instance const&) = delete;
    Instance& operator=(Instance const&) = delete;

    operator lua_State*() const { return _L; }

    void RegisterGlobal(const char* name, Value const& value);
    void RegisterFunc(const char* name, ExtraFunction func);

    FiberPool* Fibers();
    Loop* GetLoop();

    void EnableGui();
    void EnableTags();
    TagRegistry* Tags() const;

    void RegisterWorker(const char* name, Factory factory, ExtraMethods const& extra = {});

    template<typename T, if_valid_worker<T> = 1>
    void RegisterWorker(const char* name, ExtraMethods const& extra = {}) {
        RegisterWorker(name, FactoryFor<T>, extra);
    }

    void RegisterSchema(const char* name, ExtraSchema schemaGen);
    template<typename T>
    void RegisterSchema(const char* name) {
        RegisterSchema(name, SchemaFor<T>);
    }

    Value GetSchemas(vector<string> const& only = {});
    vector<Worker*> GetWorkers();
    Worker* GetWorker(string_view name);

    void Log(LogLevel lvl, const char *cat, fmt::string_view fmt, fmt::format_args args);
    template<typename...Args>
    void Debug(const char* cat, fmt::format_string<Args...> fmt, Args&&...a) {
        Log(debug, cat, fmt, fmt::make_format_args(a...));
    }
    template<typename...Args>
    void Info(const char* cat, fmt::format_string<Args...> fmt, Args&&...a) {
        Log(info, cat, fmt, fmt::make_format_args(a...));
    }
    template<typename...Args>
    void Warn(const char* cat, fmt::format_string<Args...> fmt, Args&&...a) {
        Log(warn, cat, fmt, fmt::make_format_args(a...));
    }
    template<typename...Args>
    void Error(const char* cat, fmt::format_string<Args...> fmt, Args&&...a) {
        Log(error, cat, fmt, fmt::make_format_args(a...));
    }

    struct DebuggerOpts {
        string host = "127.0.0.1";
        uint16_t port = 8172;
        bool vscode = {false};
    };
    void DebuggerConnect(DebuggerOpts opts);

    enum LoadEmbedOpts {
        LoadEmbedGlobal = 1,
        LoadEmbedNoPop = 1,
    };

    void LoadEmbeddedFile(string name, int opts = 0);

    optional<fs::path> CurrentFile();

    void EvalFile(fs::path path);
    void EvalHttp(string const& url);
    void Eval(string_view code, string_view chunk = "<eval>");

    void RequestReload();

    lua_State* LuaState();
    static Instance* FromLua(lua_State* L);

    void SetExitCode(int code);
    int ExitCode() const;

    int PluginCompatabilityVersion() const;

    Impl* _GetPrivate() {
        return d.get();
    }

    void Shutdown(unsigned timeout = 5000);

    void _scheduleWorkerDelete(Worker* w);
    void _workerDestroyed(Worker* w);

    Signal<void()> sigShutdownRequest;
    Signal<void(Worker*)> sigWorkerCreated;
    Signal<void()> sigShutdownDone;
    Signal<void()> sigReloadRequest;

    void ShutdownRequest() { sigShutdownRequest(); }
    void WorkerCreated(Worker* w) { sigWorkerCreated(w); }
    void ShutdownDone() { sigShutdownDone(); }
    void ReloadRequest() { sigReloadRequest(); }
private:
    std::unique_ptr<Impl> d;
};

template<typename T>
struct KeyVal {
    string key;
    T value;
};
using FlatValue = vector<KeyVal<Value>>;
void RADAPTER_API Flatten(FlatValue& out, Value const& input);
void RADAPTER_API Unflatten(Value& out, FlatValue const& flat);
size_t RADAPTER_API MergePatch(Value& out, Value const& patch, Value* diff = nullptr);

#ifdef RADAPTER_GUI
namespace gui
{
RADAPTER_API void StartRecording(Instance* inst);
RADAPTER_API QVariantList StopRecording(Instance* inst);
RADAPTER_API void ReplayFile(QString const& path, double speed);
RADAPTER_API void RecordNote(radapter::Instance* inst, QVariant const& data);
}
#endif

namespace detail {

inline Value ArgAt(WorkerArguments const& args, size_t i) {
    return i < args.args.size() ? args.args[i] : Value{};
}

template<typename R, typename Cls, typename...Args, size_t...Is>
static Value DoInvokeExtraMethod(Worker* _self, R(Cls::*method)(Args...), WorkerArguments& args, std::index_sequence<Is...>)
{
    Cls* self = static_cast<Cls*>(_self);
    auto* L = _self->LuaState();
    TraceFrame root;
    if constexpr (std::is_same_v<decltype(method), Value(Cls::*)(vector<Value> const&)>) {
        return (self->*method)(args.args);
    } else if constexpr (std::is_void_v<R>) {
        (self->*method)(ParseAs<std::decay_t<Args>>(ArgAt(args, Is), TraceFrame(Is, root))...);
        return Value{L};
    } else if constexpr (std::is_same_v<std::decay_t<R>, Value>) {
        return (self->*method)(ParseAs<std::decay_t<Args>>(ArgAt(args, Is), TraceFrame(Is, root))...);
    } else {
        R ret = (self->*method)(ParseAs<std::decay_t<Args>>(ArgAt(args, Is), TraceFrame(Is, root))...);
        Value out{L};
        Dump(ret, out);
        return out;
    }
}

template<typename R, typename Cls, typename...Args>
static Value InvokeExtraMethod(Worker* _self, R(Cls::*method)(Args...), WorkerArguments&& args)
{
    return DoInvokeExtraMethod(_self, method, args, std::make_index_sequence<sizeof...(Args)>{});
}

}

}

#endif //RADAPTER_HPP
