#ifndef RADAPTER_HPP
#define RADAPTER_HPP

#include <QObject>
#include <QVariant>
#include "logs.hpp"
#include "radapter/worker.hpp"
#include "glua/glua.hpp"
#include "fibers.hpp"
#include "radapter/config.hpp"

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
// Faithful Lua 5.2+ luaL_tolstring for LuaJIT/5.1 (which lacks it): honors __tostring,
// formats primitives, and PUSHES the result (callers pop it) — unlike lua_tolstring,
// which pushes nothing and ignores non-scalars.
RADAPTER_API const char* luaL_tolstring(lua_State *L, int idx, size_t *len);
}

/// QVariant tree conversion (maps, lists, scalars, bytes) for the remaining Qt-facing code
QVariant RADAPTER_API ToQVariant(Value const& v);
Value RADAPTER_API FromQVariant(lua_State* L, QVariant const& v);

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

    operator QVariantList() {
        QVariantList res;
        res.reserve(int(args.size()));
        for (auto& v: args) {
            res.append(ToQVariant(v));
        }
        return res;
    }

    operator QVariant() {
        if (args.empty())
            Raise("Expected at least 1 argument");
        return ToQVariant(args[0]);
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

// Adapts a worker member function to an ExtraMethod. Each parameter is parsed
// positionally from the Lua call arguments (args[i] -> param i via Parse). A
// single-parameter method returning QVariant is the escape hatch: it receives the
// whole argument list through WorkerArguments' implicit conversion.

template<auto f>
Value AsExtraMethod(Worker* w, vector<Value> const& argList) {
    return detail::InvokeExtraMethod(w, f, WorkerArguments{argList});
}

/// Push `func` as a Lua callable: arguments arrive as a vector<Value>, the result
/// is pushed back as a Value.
void RADAPTER_API PushFunction(lua_State* L, ExtraFunction func);

class TagRegistry;
class FiberPool;
class Loop;

class RADAPTER_API Instance : public QObject
{
    Q_OBJECT
public:
    struct Impl;
    lua_State* _L = nullptr;
    explicit Instance(QObject* parent = nullptr);
    virtual ~Instance() override;

    operator lua_State*() const { return _L; }

    void RegisterGlobal(const char* name, Value const& value);
    void RegisterFunc(const char* name, ExtraFunction func);

    FiberPool* Fibers();
    Loop* GetLoop();

    void EnableGui();
    void EnableTags();
    // the tag registry, or nullptr when --tags was not enabled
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

    // schemas of all registered workers, or only the named ones when `only` is non-empty
    Value GetSchemas(vector<string> const& only = {});
    QSet<Worker*> GetWorkers();
    Worker* GetWorker(QString const& name);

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
    // Fetch a script over HTTP(S) and run it. While it runs, `require` also resolves
    // modules by relative HTTP path against this script's URL (tried before the
    // filesystem searchers).
    void EvalHttp(QString const& url);
    void Eval(string_view code, string_view chunk = "<eval>");

    // Ask the host to hot-reload (re-create this instance). A no-op unless the host
    // (app/main.cpp) is wired to act on ReloadRequest. Deferred: the current Lua call
    // returns first. Backs the Lua global `reload()`.
    void RequestReload();

    lua_State* LuaState();
    static Instance* FromLua(lua_State* L);

    // Process exit code reported once Shutdown() completes; set by Lua's os.exit().
    void SetExitCode(int code);
    int ExitCode() const;

    Impl* _GetPrivate() {
        return d.get();
    }
public slots:
    void Shutdown(unsigned timeout = 5000);
signals:
    void ShutdownRequest();
    void WorkerCreated(Worker* worker);
    void ShutdownDone();
    void ReloadRequest();
private:
    QScopedPointer<Impl> d;
};

template<typename T>
struct KeyVal {
    string key;
    T value;
};
using FlatMap = vector<KeyVal<QVariant>>;
void RADAPTER_API Flatten(FlatMap& out, QVariant const& input);
void RADAPTER_API Unflatten(QVariant& out, FlatMap const& flat);
//! @return amount of affected keys
size_t RADAPTER_API MergePatch(QVariant& out, QVariant const& patch, QVariant* diff = nullptr);

// The same over Value trees: keys joined as "a:b:[0]:c", values are Lua handles
using FlatValue = vector<KeyVal<Value>>;
void RADAPTER_API Flatten(FlatValue& out, Value const& input);
void RADAPTER_API Unflatten(Value& out, FlatValue const& flat);
//! @return amount of affected keys
size_t RADAPTER_API MergePatch(Value& out, Value const& patch, Value* diff = nullptr);

namespace gui
{
// Only available in GUI builds
RADAPTER_API void StartRecording(Instance* inst);
RADAPTER_API QVariantList StopRecording(Instance* inst);
RADAPTER_API void ReplayFile(QString const& path, double speed);
RADAPTER_API void RecordNote(radapter::Instance* inst, QVariant const& data);
}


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
    if constexpr (sizeof...(Args) == 1 && std::is_same_v<std::decay_t<R>, QVariant>) {
        return FromQVariant(L, (self->*method)(args));
    } else if constexpr (std::is_same_v<decltype(method), Value(Cls::*)(vector<Value> const&)>) {
        return (self->*method)(args.args);
    } else if constexpr (std::is_void_v<R>) {
        (self->*method)(ParseAs<std::decay_t<Args>>(ArgAt(args, Is), TraceFrame(Is, root))...);
        return Value{L};
    } else if constexpr (std::is_same_v<std::decay_t<R>, QVariant>) {
        return FromQVariant(L, (self->*method)(ParseAs<std::decay_t<Args>>(ArgAt(args, Is), TraceFrame(Is, root))...));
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
