#include "radapter/worker.hpp"
#include "radapter/async_helpers.hpp"
#include "instance_impl.hpp"
#include "glua/glua.hpp"
#include "worker_impl.hpp"
#include "builtin.hpp"
#include "radapter/tags.hpp"

namespace radapter
{

static bool isNameChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
}

static string sanitizeName(string const& s) {
    string out;
    for (auto c : s) {
        if (isNameChar(c)) out += c;
        else if (!out.empty() && out.back() != '_') out += '_';
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? string("worker") : out;
}

static bool isValidWorkerName(string const& name) {
    if (name.empty()) return false;
    for (auto c : name) {
        if (!isNameChar(c)) return false;
    }
    return true;
}

static string luaOrigin(lua_State* L) {
    if (!L) return "<CPP>";
    lua_Debug ar;
    for (int lvl = 0; lua_getstack(L, lvl, &ar); ++lvl) {
        if (lua_getinfo(L, "Sl", &ar) && ar.currentline > 0) {
            return fmt::format("{}:{}", ar.short_src, ar.currentline);
        }
    }
    return "<CPP>";
}

WorkerHandle::WorkerHandle(Worker* w) :
    token(w ? w->_token : nullptr)
{
}

Worker::Worker(Instance *parent, const char *category) :
    Worker(parent, WorkerConfig{}, category)
{
}

Worker::Worker(Instance *parent, WorkerConfig const& conf, const char *category) :
    _Category(conf.category && !conf.category->empty() ? *conf.category : category)
{
    _Inst = parent;
    _token = std::make_shared<WorkerToken>();
    _token->ptr.store(this, std::memory_order_release);

    auto taken = [parent](string const& n) {
        return parent->GetWorker(n) != nullptr;
    };
    string name = conf.name.value_or(string{});
    bool autoNamed = conf.generated_name;
    if (name.empty()) {
        name = _Category;
        autoNamed = true;
    }
    if (autoNamed) {
        name = sanitizeName(name);
    } else if (!isValidWorkerName(name)) {
        Raise("Worker name '{}' must be alphanumeric, dots, or underscores only", name);
    }
    if (taken(name)) {
        if (!autoNamed) {
            Raise("Worker name '{}' is already taken", name);
        }
        string candidate;
        int n = 2;
        do {
            candidate = name + "." + std::to_string(n++);
        } while (taken(candidate));
        name = candidate;
    }
    _Name = name;
    _LogCat = _Name == _Category ? _Category : _Category + "/" + _Name;
    auto& catLen = parent->_GetPrivate()->logCatLen;
    if (_LogCat.size() > catLen) catLen = unsigned(_LogCat.size());
    auto* caller = parent->_GetPrivate()->currentCaller;
    _Origin = luaOrigin(caller ? caller : parent->_L);
    // connected only once construction cannot fail anymore: a throwing constructor
    // does not run ~Worker, so an early connection would stay dangling
    _shutdownConn = parent->sigShutdownRequest.connect([this]{ Destroy(); });
    sigShutdownDone.connect([this]{ _Inst->_scheduleWorkerDelete(this); });
    parent->_GetPrivate()->workers.insert(this);
}

bool Worker::TagsEnabled() const {
    return _Inst->_GetPrivate()->tagRegistry != nullptr;
}

void Worker::AdvertiseFields(vector<string> const& fields) {
    if (auto* reg = _Inst->_GetPrivate()->tagRegistry.get()) {
        reg->Advertise(this, fields);
    }
}

void Worker::Log(LogLevel lvl, fmt::string_view fmt, fmt::format_args args)
{
    _Inst->Log(lvl, _LogCat.c_str(), fmt, args);
}

lua_State *Worker::LuaState() const
{
    return _Inst->_L;
}

Value Worker::CurrentSender()
{
    return _Impl ? _Impl->currentSender : Value{};
}

void Worker::SendMsg(Value const& msg) {
    sigSendMsg(msg);
}

void Worker::SendMsgField(string key, Value const& data) {
    auto msg = Value::Map(_Inst->_L);
    msg.Set(key, data);
    sigSendMsg(msg);
}

void Worker::SendEvent(Value const& msg) {
    sigSendEvent(msg);
}

void Worker::SendEventField(string key, Value const& data) {
    auto msg = Value::Map(_Inst->_L);
    msg.Set(key, data);
    sigSendEvent(msg);
}

void Worker::ShutdownDone() {
    sigShutdownDone();
}

WorkerHandle Worker::Handle() const {
    return WorkerHandle(const_cast<Worker*>(this));
}

void Worker::Destroy() {
    ShutdownDone();
}

fut::Future<void> Worker::shutdown() {
    fut::SharedPromise<void> promise;
    auto future = promise.GetFuture();
    // complete once the worker is actually gone: Destroy() emits ShutdownDone
    // (possibly deferred for async cleanup), which schedules the delete, whose
    // completion resolves the promise. So await(worker:shutdown()) guarantees
    // the worker has been freed, not merely stopped.
    _deleteWaiters.push_back(promise);
    Destroy();
    return future;
}

void Worker::_FinishConstruction()
{
    _constructing = false;
    if (std::exchange(_deleteDeferred, false)) {
        _Inst->_scheduleWorkerDelete(this);
    }
}

Worker::~Worker()
{
    if (_Inst) {
        _Inst->sigShutdownRequest.disconnect(_shutdownConn);
        if (_luaSelfRef != LUA_NOREF && _Inst->_L) {
            luaL_unref(_Inst->_L, LUA_REGISTRYINDEX, _luaSelfRef);
        }
        _luaSelfRef = LUA_NOREF;
    }
    if (_token) {
        _token->ptr.store(nullptr, std::memory_order_release);
    }
    if (_Inst) {
        _Inst->_workerDestroyed(this);
    }
}

struct FactoryContext {
    string name;
    Factory factory;
    ExtraMethods methods;
};
DESCRIBE("radapter::FactoryContext", FactoryContext, void) {}

static int get_listeners(lua_State* L) {
    auto* cls = lua_tostring(L, lua_upvalueindex(1));
    auto* ud = static_cast<WorkerImpl*>(luaL_checkudata(L, 1, cls));
    Push(L, ud->listeners);
    return 1;
}


static int worker_destroy(lua_State* L) {
    auto* cls = lua_tostring(L, lua_upvalueindex(1));
    auto* ud = static_cast<WorkerImpl*>(luaL_checkudata(L, 1, cls));
    auto w = ud->self.data();
    if (!w) {
        Raise("worker not usable");
    }
    w->Destroy();
    w->_Inst->_scheduleWorkerDelete(w);
    w = nullptr;
    return 0;
}

static int worker_shutdown(lua_State* L) {
    auto* cls = lua_tostring(L, lua_upvalueindex(1));
    auto* ud = static_cast<WorkerImpl*>(luaL_checkudata(L, 1, cls));
    auto w = ud->self.data();
    if (!w) {
        Raise("worker not usable");
    }
    auto fut = w->shutdown().ThenSync([]() -> Value { return {}; });
    PushValue(L, MakeLuaPromise(w, fut));
    return 1;
}

static int worker_call(lua_State* L) {
    auto* cls = lua_tostring(L, lua_upvalueindex(1));
    auto* ud = static_cast<WorkerImpl*>(luaL_checkudata(L, 1, cls));
    auto w = ud->self.data();
    if (!w) {
        Raise("worker not usable");
    }
    auto was = ud->currentSender;
    defer revert([&]{
        ud->currentSender = was;
    });
    ud->currentSender = Value(L, 3);
    w->OnMsg(Value(L, 2));
    return 1;
}

static int call_extra(lua_State* L) {
    auto* cls = lua_tostring(L, lua_upvalueindex(1));
    auto* ud = static_cast<WorkerImpl*>(luaL_checkudata(L, 1, cls));
    auto w = ud->self.data();
    if (!w) {
        Raise("worker not usable");
    }
    auto* method = reinterpret_cast<ExtraMethod>(lua_touserdata(L, lua_upvalueindex(2)));
    PushValue(L, method(w, builtin::help::toArgs(L, 2)));
    return 1;
}

struct radWorkerEvents {
    LuaUserData worker;

    LuaValue get_listeners() {
        return static_cast<WorkerImpl*>(worker.UnsafeData())->evListeners;
    }
};

RAD_DESCRIBE(radWorkerEvents) {
    RAD_MEMBER(get_listeners);
}

static Worker* checkWorker(lua_State* L) {
    auto* ud = static_cast<WorkerImpl*>(lua_touserdata(L, 1));
    auto w = ud->self.data();
    if (!w) {
        Raise("worker not usable");
    }
    return w;
}

static int worker_index(lua_State* L) {
    constexpr string_view events = "events";
    constexpr string_view name = "name";
    constexpr string_view origin = "origin";
    auto key = lua_type(L, 2) == LUA_TSTRING ? string_view{lua_tostring(L, 2)} : string_view{};
    if (key == events) {
        glua::Push(L, radWorkerEvents{LuaUserData(L, 1)});
    } else if (key == name) {
        auto n = checkWorker(L)->Name();
        lua_pushlstring(L, n.data(), n.size());
    } else if (key == origin) {
        auto& o = checkWorker(L)->_Origin;
        lua_pushlstring(L, o.data(), o.size());
    } else {
        lua_rawget(L, lua_upvalueindex(1));
    }
    return 1;
}

static void worker_notify(WorkerImpl* impl, Value const& msg, bool is_event) {
    if (!msg.IsValid()) return;
    auto* w = impl->self.data();
    if (!w) {
        if (!std::exchange(impl->dropLogged, true)) {
            Instance::FromLua(impl->L)->Warn("worker", "Dropped a notification for an already destroyed worker");
        }
        return;
    }
    if (auto* reg = w->_Inst->_GetPrivate()->tagRegistry.get()) {
        if (is_event) reg->onWorkerEvent(w, msg);
        else          reg->onWorkerMsg(w, msg);
    }
    auto listeners = is_event ? impl->evListeners : impl->listeners;
    LuaValue workerObj(listeners._L, RegistryRef, impl->workerSelfRef);
    try {
        LuaFunction::Global(w->_Inst->_L, "call_all")
            .Call({listeners, msg, workerObj},
                [w = WorkerHandle(w)](std::string_view err) {
                    if (w)
                        w->Error("Could not notify listeners: {}", err);
                });
    } catch (ForcedShutdown const&) {
        // a listener may request exit; teardown unwinds still have to propagate
        auto* fiber = Fiber::Current();
        if (!fiber || fiber->Unwinding())
            throw;
    }
}

static int worker_tostring(lua_State* L) {
    auto* impl = static_cast<WorkerImpl*>(lua_touserdata(L, 1));
    auto cls = lua_tostring(L, lua_upvalueindex(1));
    auto* w = impl ? impl->self.data() : nullptr;
    if (!w) {
        lua_pushfstring(L, "%s(destroyed)", cls);
    } else if (auto name = w->Name(); !name.empty()) {
        lua_pushfstring(L, "%s(%p, \"%s\")", cls, (void*)w, name.c_str());
    } else {
        lua_pushfstring(L, "%s(%p)", cls, (void*)w);
    }
    return 1;
}

static void push_worker(lua_State* L, Instance* inst, const char* clsname, Worker* w, ExtraMethods const& methods)
{
    lua_pushstring(L, clsname);
    auto clsIdx = lua_gettop(L);

    auto* ud = lua_udata(L, sizeof(WorkerImpl));
    // L may be a (collectable) coroutine: keep the main state for later use
    auto* mainL = inst->_L;
    auto* impl = new (ud) WorkerImpl{mainL};

    impl->self = w;
    w->_Impl = impl;

    lua_pushvalue(L, -1); // prevent gc, while actual worker is alive
    auto workerSelfRef = luaL_ref(L, LUA_REGISTRYINDEX);
    w->_luaSelfRef = workerSelfRef;
    impl->workerSelfRef = workerSelfRef;

    lua_createtable(L, 0, 0); //subs
    impl->listeners = LuaValue(L, ConsumeTop);
    lua_createtable(L, 0, 0); //evSubs
    impl->evListeners = LuaValue(L, ConsumeTop);

    impl->eventConn = w->sigSendEvent.connect([=](Value const& msg){
        worker_notify(impl, msg, true);
    });
    impl->msgConn = w->sigSendMsg.connect([=](Value const& msg){
        worker_notify(impl, msg, false);
    });

    if (luaL_newmetatable(L, clsname)) {

        lua_pushlightuserdata(L, &builtin::workers::Marker);
        lua_setfield(L, -2, "__marker");

        lua_pushvalue(L, clsIdx);
        lua_pushcclosure(L, worker_tostring, 1);
        lua_setfield(L, -2, "__tostring");

        lua_pushvalue(L, clsIdx);
        lua_pushcclosure(L, builtin::protect<worker_destroy>, 1);
        lua_setfield(L, -2, "destroy");

        lua_pushvalue(L, clsIdx);
        lua_pushcclosure(L, builtin::protect<worker_shutdown>, 1);
        lua_setfield(L, -2, "shutdown");

        lua_pushvalue(L, clsIdx);
        lua_pushcclosure(L, builtin::protect<get_listeners>, 1);
        lua_setfield(L, -2, "get_listeners");

        lua_pushvalue(L, clsIdx);
        lua_pushcclosure(L, builtin::protect<worker_call>, 1);
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, "__call");
        lua_setfield(L, -2, "call");

        for (auto const& [name, method] : methods) {
            lua_pushlstring(L, name.data(), name.size());
            static_assert(sizeof(void*) >= sizeof(method));
            lua_pushvalue(L, clsIdx);
            lua_pushlightuserdata(L, reinterpret_cast<void*>(method));
            lua_pushcclosure(L, builtin::protect<call_extra>, 2);
            lua_settable(L, -3);
        }

        lua_pushcfunction(L, glua::dtor_for<WorkerImpl>);
        lua_setfield(L, -2, "__gc");
        lua_pushvalue(L, -1);
        lua_pushcclosure(L, builtin::protect<worker_index>, 1);
        lua_setfield(L, -2, "__index");
    }
    lua_setmetatable(L, -2);
    lua_insert(L, -2);
    lua_pop(L, 1);
    inst->WorkerCreated(w);
}

static int workerFactory(lua_State* L) {
    auto* ctx = static_cast<FactoryContext*>(lua_touserdata(L, lua_upvalueindex(1)));
    auto ctorArgs = builtin::help::toArgs(L, 1);
    auto* inst = Instance::FromLua(L);
    auto* d = inst->_GetPrivate();
    auto was = std::exchange(d->currentCaller, L);
    defer revert([&]{
        d->currentCaller = was;
    });
    auto* w = ctx->factory(ctorArgs, inst);
    // a constructor may await: a shutdown that arrives during that park must not
    // delete the worker before push_worker has wrapped it
    defer finish([w]{ w->_FinishConstruction(); });
    push_worker(L, inst, ctx->name.c_str(), w, ctx->methods);
    return 1;
}

void Instance::RegisterWorker(const char* name, Factory factory, ExtraMethods const& extra)
{
    auto L = _L;
    glua::Push(L, FactoryContext{name, factory, extra});
    lua_pushcclosure(L, builtin::protect<workerFactory>, 1);
    lua_setglobal(L, name);
}

Value WorkerToLua(lua_State* L, Worker* w)
{
    if (!w || w->_luaSelfRef == LUA_NOREF) {
        return Value::From(L, nullptr);
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, w->_luaSelfRef);
    return Value(L, ConsumeTop);
}

Worker* WorkerFromLua(Value const& v)
{
    if (!v.IsValid() || v.IsNil()) {
        return nullptr;
    }
    auto* L = v.Lua();
    if (!lua_checkstack(L, 3)) {
        Raise("WorkerFromLua: no Lua stack space");
    }
    v.Push(L);
    auto idx = lua_gettop(L);
    auto isWorker = lua_getmetatable(L, idx);
    if (isWorker) {
        lua_getfield(L, -1, "__marker");
        isWorker = lua_type(L, -1) == LUA_TLIGHTUSERDATA
            && lua_touserdata(L, -1) == &builtin::workers::Marker;
        lua_pop(L, 2);
    }
    Worker* res = nullptr;
    if (isWorker) {
        auto* impl = static_cast<WorkerImpl*>(lua_touserdata(L, idx));
        res = impl->self.data();
    }
    lua_pop(L, 1);
    return res;
}

} //radapter
