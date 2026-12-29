#ifndef RADAPTER_WORKER_H
#define RADAPTER_WORKER_H

#include "logs.hpp"
#include "radapter/config.hpp"
#include "radapter/plugin_meta.hpp"
#include "radapter/signal.hpp"
#include <atomic>
#include <memory>
#include <vector>

struct lua_State;

namespace fut
{
template<typename T> struct Future;
template<typename T> struct SharedPromise;
}

namespace radapter
{

struct WorkerImpl;
class Instance;
class Worker;

using ExtraMethod = Value(*)(Worker*, vector<Value> const&);
using ExtraMethods = std::map<string, ExtraMethod>;

struct RADAPTER_API WorkerConfig {
    optional<string> name;
    optional<string> category;

    bool generated_name = false;
};

RAD_DESCRIBE(WorkerConfig) {
    RAD_MEMBER(name);
    RAD_MEMBER(category);
}

template<typename C>
C& EnsureName(C& conf, string_view def) {
    if (!conf.name || conf.name->empty()) {
        conf.name = string(def);
        conf.generated_name = true;
    }
    return conf;
}

struct WorkerToken {
    std::atomic<Worker*> ptr{nullptr};
};

class RADAPTER_API WorkerHandle {
public:
    WorkerHandle() = default;
    WorkerHandle(Worker* w);
    Worker* get() const { return token ? token->ptr.load(std::memory_order_acquire) : nullptr; }
    Worker* data() const { return get(); }
    explicit operator bool() const { return get() != nullptr; }
    Worker* operator->() const { return get(); }
    Worker& operator*() const { return *get(); }
    bool operator==(Worker const* w) const { return get() == w; }
    bool operator!=(Worker const* w) const { return get() != w; }
private:
    std::shared_ptr<WorkerToken> token;
};

class RADAPTER_API Worker {
public:
    Instance* _Inst = nullptr;
    WorkerImpl* _Impl = nullptr;
    string _Name;
    string _Category;
    string _LogCat;
    string _Origin; // "file:line" of the creating Lua call, or "<CPP>"
    int _luaSelfRef = -1; // Lua registry ref to this worker's userdata (LUA_NOREF); set by push_worker

    Worker(Instance* parent, const char* category);
    Worker(Instance* parent, WorkerConfig const& conf, const char* category);

    string Name() const {
        return _Name;
    }

    bool TagsEnabled() const;
    void AdvertiseFields(vector<string> const& fields);

    void Log(LogLevel lvl, fmt::string_view fmt, fmt::format_args args);

    template<typename...Args>
    void Debug(fmt::format_string<Args...> fmt, Args&&...a) {
        Log(debug, fmt, fmt::make_format_args(a...));
    }
    template<typename...Args>
    void Info(fmt::format_string<Args...> fmt, Args&&...a) {
        Log(info, fmt, fmt::make_format_args(a...));
    }
    template<typename...Args>
    void Warn(fmt::format_string<Args...> fmt, Args&&...a) {
        Log(warn, fmt, fmt::make_format_args(a...));
    }
    template<typename...Args>
    void Error(fmt::format_string<Args...> fmt, Args&&...a) {
        Log(error, fmt, fmt::make_format_args(a...));
    }

    lua_State* LuaState() const;

    virtual void OnMsg(Value const& msg) = 0;
    virtual void Destroy();

    // Asynchronously shut this worker down: triggers Destroy() and completes when
    // the worker has been deleted (which a worker may defer for async cleanup).
    fut::Future<void> shutdown();

    void SendMsg(Value const& msg);
    void SendMsgField(string key, Value const& msg);
    void SendEvent(Value const& msg);
    void SendEventField(string key, Value const& data);
    void ShutdownDone();

    Signal<void(Value const&)> sigSendMsg;
    Signal<void(Value const&)> sigSendEvent;
    Signal<void()> sigShutdownDone;

    WorkerHandle Handle() const;
    std::shared_ptr<WorkerToken> _token;
    // a worker is not deletable while its constructor is on the stack: an awaiting
    // constructor (a Qt call, an async device) can be reached by a shutdown that
    // arrives during the park
    bool _constructing = true;
    bool _deleteDeferred = false;
    bool _deleteScheduled = false;
    std::vector<fut::SharedPromise<void>> _deleteWaiters;
    Signal<void()>::Connection _shutdownConn;

    void _FinishConstruction();

    virtual ~Worker();
protected:
    Value CurrentSender();
};

void RADAPTER_API PluginError(string msg);
string RADAPTER_API PluginTakeError();

// Worker userdata <-> Worker* across the Lua boundary, for code that walks a
// generic Value (the Qt bridge, external plugins).
RADAPTER_API Worker* WorkerFromLua(Value const& v);
RADAPTER_API Value WorkerToLua(lua_State* L, Worker* w);

using PluginInit = void(*)(Instance*, vector<Value> const&);
int RADAPTER_API RunPluginEntry(Instance* inst, PluginInit init, Value const* args, size_t argc, int ver_minor) noexcept;

/// Registry of named factories that plugins add to (workers, SQL/CAN backends, ...).
template<typename Factory>
class FactoryRegistry {
public:
    explicit FactoryRegistry(string kind) : kind(std::move(kind)) {}

    void Register(string_view name, Factory factory) {
        auto inserted = entries.emplace(string(name), std::move(factory)).second;
        if (!inserted) {
            Raise("{} '{}' is already registered", kind, name);
        }
    }
    Factory const* Find(string_view name) const {
        auto it = entries.find(name);
        return it == entries.end() ? nullptr : &it->second;
    }
    vector<string> Names() const {
        vector<string> names;
        names.reserve(entries.size());
        for (auto const& entry: entries) {
            names.push_back(entry.first);
        }
        return names;
    }

private:
    string kind;
    map<string, Factory, std::less<>> entries;
};

}

#define RadapterPluginVersionMismatch 1
#define RadapterPluginFailed 2

#if defined(_WIN32)
#  define RADAPTER_PLUGIN_META_SECTION
#else
#  define RADAPTER_PLUGIN_META_SECTION __attribute__((section(".radapter_plugin"), used))
#endif

#define RADAPTER_PLUGIN_META_JSON(name, category) \
    "{\"format\":" RADAPTER_PLUGIN_META_FORMAT_STR \
    ",\"name\":\"" name "\"" \
    ",\"category\":\"" category "\"" \
    ",\"arch\":\"" RADAPTER_ARCH_STR "\"" \
    ",\"minor_version\":" RADAPTER_VER_MINOR_STR "}"

#if defined(RADAPTER_STATIC_PLUGIN)
// Compiled into the executable (RADAPTER_STATIC_PLUGINS): several plugins share
// the one binary, so there are no `radapter_plugin_meta`/`radapter_plugin_entry`
// symbols — a static registration object puts the plugin in the SDK registry.
#define RADAPTER_PLUGIN_CATEGORY(plugin, name, category) \
    static void plugin##_radapterPluginInit(radapter::Instance* radapter, std::vector<radapter::Value> const& args); \
    namespace { \
        int plugin##_radapterPluginEntry(radapter::Instance* inst, radapter::Value const* args, size_t argc) \
        { \
            return radapter::RunPluginEntry(inst, &plugin##_radapterPluginInit, args, argc, radapter::VerMinor); \
        } \
        radapter::StaticPluginRegistration const plugin##_radapterPluginRegistration( \
            RADAPTER_PLUGIN_MARKER RADAPTER_PLUGIN_META_JSON(name, category), \
            &plugin##_radapterPluginEntry); \
    } \
    static void plugin##_radapterPluginInit(radapter::Instance* radapter, [[maybe_unused]] std::vector<radapter::Value> const& args)
#else
#define RADAPTER_PLUGIN_CATEGORY(plugin, name, category) \
    extern "C" RADAPTER_PLUGIN_EXPORT RADAPTER_PLUGIN_META_SECTION \
    char const radapter_plugin_meta[] = \
        RADAPTER_PLUGIN_MARKER RADAPTER_PLUGIN_META_JSON(name, category); \
    static void plugin##_radapterPluginInit(radapter::Instance* radapter, std::vector<radapter::Value> const& args); \
    extern "C" RADAPTER_PLUGIN_EXPORT int radapter_plugin_entry(radapter::Instance* inst, radapter::Value const* args, size_t argc) \
    { \
        return radapter::RunPluginEntry(inst, &plugin##_radapterPluginInit, args, argc, radapter::VerMinor); \
    } \
    static void plugin##_radapterPluginInit(radapter::Instance* radapter, [[maybe_unused]] std::vector<radapter::Value> const& args)
#endif

// Generic worker plugins (the stock ros/test plugins, custom ones) use the
// default `radapter` category; the GUI plugin and SQL backends name `gui` and
// `sql` through RADAPTER_PLUGIN_CATEGORY.
#define RADAPTER_PLUGIN(plugin, name) RADAPTER_PLUGIN_CATEGORY(plugin, name, "radapter")

// A plugin linked into the SDK and initialized during Instance construction.
#define RADAPTER_BUILTIN_PLUGIN(name) \
    void radapter_builtin_plugin_##name(radapter::Instance* radapter, [[maybe_unused]] radapter::vector<radapter::Value> const& args)

#endif //RADAPTER_WORKER_H
