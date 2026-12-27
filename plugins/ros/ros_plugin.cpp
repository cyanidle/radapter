#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "radapter/loop.hpp"
#include "rclcpp/rclcpp.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <list>
#include <memory_resource>
#include <mutex>
#include <unordered_map>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>
#include <rosidl_typesupport_introspection_cpp/service_introspection.hpp>
#include <rosidl_typesupport_introspection_cpp/field_types.hpp>

#include "ros_conversions.hpp"

using namespace radapter;

namespace ros2
{

struct PluginSettings
{
    radapter::WithDefault<bool> auto_init_logging = true;
    std::optional<size_t> domain_id;
    radapter::WithDefault<std::vector<std::string>> argv;
};

RAD_DESCRIBE(PluginSettings) {
    RAD_MEMBER(auto_init_logging);
    RAD_MEMBER(domain_id);
    RAD_MEMBER(argv);
}

class RosState;

using TS = const rosidl_message_type_support_t*;
using SrvTS = std::pair<TS, TS>;

static thread_local RosState* _t_state;

class RosState
{
public:
    RosState(Instance* parent) : inst(parent) {
    }

    Instance* inst;
    rclcpp::executors::SingleThreadedExecutor::SharedPtr executor;
    rclcpp::Context::SharedPtr context;
    std::thread thread;
    std::unordered_map<std::string, std::shared_ptr<rcpputils::SharedLibrary>> libcache;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);

    void start() {
        thread = std::thread([this]{
            _t_state = this;
            executor->spin();
            _t_state = nullptr;
        });
    }

    ~RosState() {
        alive->store(false);
        context->shutdown("Shutdown");
        if (thread.joinable())
            thread.join();
    }

    static void logging_handler(
        const rcutils_log_location_t * location,
        int severity,
        const char * name,
        rcutils_time_point_value_t timestamp,
        const char * format,
        va_list * args)
    {
        if (!_t_state)
        {
            rcutils_logging_console_output_handler(location, severity, name, timestamp, format, args);
            return;
        }
        char buffer[2048];
        int sz = vsnprintf(buffer, sizeof(buffer), format, *args);
        auto msg = std::string_view{buffer, (size_t)sz};
        LogLevel level = LogLevel::error;
        switch (severity) {
        case RCUTILS_LOG_SEVERITY_DEBUG: level = LogLevel::debug; break;
        case RCUTILS_LOG_SEVERITY_INFO: level = LogLevel::info; break;
        case RCUTILS_LOG_SEVERITY_WARN: level = LogLevel::warn; break;
        case RCUTILS_LOG_SEVERITY_ERROR: level = LogLevel::error; break;
        case RCUTILS_LOG_SEVERITY_FATAL: level = LogLevel::error; break;
        }
        auto* inst = _t_state->inst;
        auto alive = _t_state->alive;
        auto category = std::string{"ros2:"} + name;
        auto text = std::string{msg};
        inst->GetLoop()->Post([inst, alive, level, category = std::move(category), text = std::move(text)]{
            if (!alive->load()) {
                return;
            }
            inst->Log(level, category.c_str(), "{}", fmt::make_format_args(text));
        });
    }

    TS get_typesupport(bool is_introspect, const std::string& package, const std::string& subfolder, const std::string& msg_name) {
        auto impl = is_introspect ? "_introspection" : "";
        std::string library_name = rcpputils::get_platform_library_name(fmt::format("{}__rosidl_typesupport{}_cpp", package, impl));
        auto it = libcache.find(library_name);
        if (it == libcache.end())
        {
            it = libcache.emplace(std::pair{library_name, std::make_shared<rcpputils::SharedLibrary>(library_name)}).first;
        }
        auto& shared_library = it->second;
        std::string symbol_name = fmt::format(
            "rosidl_typesupport{}_cpp__get_message_type_support_handle__{}__{}__{}", impl, package, subfolder, msg_name);
        if (!shared_library->has_symbol(symbol_name)) {
            Raise("Symbol not found: " + symbol_name);
        }
        using GetMsgTSFunc = TS (*)();
        auto get_ts_func = reinterpret_cast<GetMsgTSFunc>(shared_library->get_symbol(symbol_name));
        return get_ts_func();
    }

    static std::pair<std::string, std::string> split_name(std::string const& full_name, char const* kind) {
        auto first = full_name.find('/');
        auto second = first == std::string::npos ? first : full_name.find('/', first + 1);
        if (first == std::string::npos || second == std::string::npos
            || full_name.find('/', second + 1) != std::string::npos
            || second - first - 1 != std::string_view(kind).size()
            || full_name.compare(first + 1, second - first - 1, kind) != 0
            || first == 0 || second == full_name.size() - 1)
        {
            Raise("Invalid {} name: {}", kind, full_name);
        }
        return { full_name.substr(0, first), full_name.substr(second + 1) };
    }

    TS get_msg_typesupport(bool is_introspection, std::string const& full_name) {
        auto [pkg, msg] = split_name(full_name, "msg");
        return get_typesupport(is_introspection, pkg, "msg", msg);
    }

    SrvTS get_srv_typesupport(bool is_introspection, std::string const& full_name) {
        auto [pkg, srv] = split_name(full_name, "srv");
        auto req = get_typesupport(is_introspection, pkg, "srv", srv + "_Request");
        auto res = get_typesupport(is_introspection, pkg, "srv", srv + "_Response");
        return {req, res};
    }
};

static std::mutex g_states_mut;
static std::unordered_map<Instance*, std::shared_ptr<RosState>> g_states;

static std::shared_ptr<RosState> StateFor(Instance* inst) {
    std::lock_guard lock(g_states_mut);
    auto it = g_states.find(inst);
    return it == g_states.end() ? nullptr : it->second;
}

// Anchors the ROS state to the instance lifetime: the worker is deleted by ~Instance
// even when the instance never goes through Shutdown, releasing the executor thread
// before the loop and the Lua state are torn down.
class StateKeeper final : public radapter::Worker {
    std::weak_ptr<RosState> m_state;
public:
    StateKeeper(Instance* inst, std::shared_ptr<RosState> state) :
        Worker(inst, "ros2_state"),
        m_state(state)
    {
    }
    ~StateKeeper() override {
        if (auto state = m_state.lock()) {
            std::lock_guard lock(g_states_mut);
            auto it = g_states.find(_Inst);
            if (it != g_states.end() && it->second == state) {
                g_states.erase(it);
            }
        }
    }
    void OnMsg(Value const&) override {
    }
};

using MessageMembers = rosidl_typesupport_introspection_cpp::MessageMembers;
using MessageMember = rosidl_typesupport_introspection_cpp::MessageMember;

struct Pub {
    std::string type;
    WithDefault<unsigned> qos = 10u;
};

RAD_DESCRIBE(Pub)
{
    RAD_MEMBER(type);
    RAD_MEMBER(qos);
}

struct Sub : Pub {
    std::optional<LuaFunction> handler;
};

RAD_DESCRIBE(Sub)
{
    PARENT(Pub);
    RAD_MEMBER(handler);
}

struct Client {
    std::string type;
};

RAD_DESCRIBE(Client)
{
    RAD_MEMBER(type);
};

struct Config
{
    std::string name;
    std::optional<std::string> namespace_;
    WithDefault<std::map<std::string, Sub>> subs;
    WithDefault<std::map<std::string, Pub>> pubs;
    WithDefault<std::map<std::string, Client>> clients;
};

RAD_DESCRIBE(Config) {
    RAD_MEMBER(name);
    MEMBER("namespace", &_::namespace_);
    RAD_MEMBER(subs);
    RAD_MEMBER(pubs);
    RAD_MEMBER(clients);
}

static void* make_ros_msg(jv::Arena& arena, const MessageMembers* members) {
    void* ros_msg = arena.Allocate(members->size_of_);
    if (members->init_function)
        members->init_function(ros_msg, rosidl_runtime_cpp::MessageInitialization::ALL);
    return ros_msg;
}

class NodeWorker final : public radapter::Worker {

    Config m_config;
    std::shared_ptr<RosState> m_state;
    rclcpp::Node::SharedPtr m_node;
    std::vector<rclcpp::GenericSubscription::SharedPtr> m_subs;

    struct PubState {
        rclcpp::GenericPublisher::SharedPtr pub;
        const rosidl_message_type_support_t* ts;
        const rosidl_message_type_support_t* its;
    };
    std::unordered_map<std::string, PubState> m_pubs;

    struct ClientState {
        rclcpp::GenericClient::SharedPtr client;
        SrvTS ts;
        SrvTS its;
    };
    std::unordered_map<std::string, ClientState> m_clients;
    rclcpp::TimerBase::SharedPtr m_poller;

    struct PendingState {
        rclcpp::GenericClient::FutureAndRequestId fut;
        fut::Promise<Value> recv;
        ClientState* client;
    };

    std::list<PendingState> m_pending;
public:
    ~NodeWorker() {
        m_state->executor->remove_node(m_node, true);
    }
    NodeWorker(Config config, Instance* inst) :
        Worker(inst, "ros2"),
        m_config(std::move(config))
    {
        m_state = StateFor(inst);
        if (!m_state) {
            Raise("ROS2 plugin is not initialized");
        }
        rclcpp::NodeOptions opts;
        opts.context(m_state->context);
        if (m_config.namespace_) {
            m_node = std::make_shared<rclcpp::Node>(m_config.name, m_config.namespace_.value(), opts);
        } else {
            m_node = std::make_shared<rclcpp::Node>(m_config.name, opts);
        }
        auto* loop = _Inst->GetLoop();
        auto alive = m_state->alive;
        for (auto& [topic, sub]: m_config.subs.value) {
            auto ts = m_state->get_msg_typesupport(false, sub.type);
            auto its = m_state->get_msg_typesupport(true, sub.type);
            auto handle = Handle();
            m_subs.emplace_back(
                m_node->create_generic_subscription(topic, sub.type, rclcpp::QoS(sub.qos),
                [topic = topic, ts, its, its_handle = handle, loop, alive](rclcpp::SerializedMessage msg) {
                    loop->Post([topic, ts, its, its_handle, alive, msg = std::move(msg)]() mutable {
                        if (!alive->load()) {
                            return;
                        }
                        auto* w = static_cast<NodeWorker*>(its_handle.get());
                        if (!w) {
                            return;
                        }
                        try {
                            rclcpp::SerializationBase serialization_engine(ts);
                            const auto* members = static_cast<const MessageMembers*>(its->data);
                            jv::DefaultArena<> arena;
                            void* ros_msg = make_ros_msg(arena, members);
                            serialization_engine.deserialize_message(&msg, ros_msg);
                            Value value = ros_to_value(w->_Inst->_L, ros_msg, members);
                            members->fini_function(ros_msg);
                            auto it = w->m_config.subs.value.find(topic);
                            if (it != w->m_config.subs.value.end() && it->second.handler) {
                                auto* inst = w->_Inst;
                                it->second.handler->Call({value}, [inst](std::string_view err) {
                                    inst->Error("ros", "Uncaught error:\n\t{}", err);
                                });
                            }
                            w->SendMsgField(topic, value);
                        } catch (std::exception& e) {
                            w->Error("While deserializing msg from topic: {} -> {}", topic, e.what());
                        }
                    });
                }));
        }
        for (auto& [topic, pub]: m_config.pubs.value) {
            auto ts = m_state->get_msg_typesupport(false, pub.type);
            auto its = m_state->get_msg_typesupport(true, pub.type);
            auto gpub = m_node->create_generic_publisher(topic, pub.type, rclcpp::QoS(pub.qos));
            m_pubs[topic] = PubState{gpub, ts, its};
        }
        for (auto& [service, client]: m_config.clients.value) {
            auto ts = m_state->get_srv_typesupport(false, client.type);
            auto its = m_state->get_srv_typesupport(true, client.type);
            auto gclient = m_node->create_generic_client(service, client.type); //qos?
            m_clients[service] = ClientState{gclient, ts, its};
        }
        m_state->executor->add_node(m_node, true);
        auto handle = Handle();
        m_poller = m_node->create_wall_timer(
            std::chrono::milliseconds(5),
            [handle, loop, alive]{
                if (!alive->load()) {
                    return;
                }
                loop->Post([handle]{
                    if (auto* w = static_cast<NodeWorker*>(handle.get())) {
                        w->pollFutures();
                    }
                });
            }
        );
        if (TagsEnabled()) {
            vector<string> fields;
            for (auto& [topic, sub]: m_config.subs.value)
                fields.push_back(topic);
            AdvertiseFields(fields);
        }
    }
    void OnMsg(Value const& raw) override {
        for (auto const& [topic, v]: raw.Fields()) {
            auto p = m_pubs.find(topic);
            if (p == m_pubs.end())
            {
                Warn("Publisher topic with name {} not registered", topic);
                continue;
            }
            auto& [pub, ts, its] = p->second;
            rclcpp::SerializedMessage serialized;
            const auto* members = static_cast<const MessageMembers*>(its->data);
            rclcpp::SerializationBase serialization_engine(ts);
            jv::DefaultArena<> arena;
            void* ros_msg = make_ros_msg(arena, members);
            value_to_ros(ros_msg, v, members);
            serialization_engine.serialize_message(ros_msg, &serialized);
            members->fini_function(ros_msg);
            pub->publish(serialized);
        }
    }
    void pollFutures() {
        if (m_pending.empty()) return;

        auto it = m_pending.begin();
        while (it != m_pending.end()) {
            if (it->fut.wait_for(std::chrono::microseconds{0}) != std::future_status::ready)
            {
                it++;
                continue;
            }
            auto& [_, ts, its] = *it->client;
            try {
                std::shared_ptr<void> ros_msg = it->fut.get();
                Value value = ros_to_value(_Inst->_L, ros_msg.get(), static_cast<const MessageMembers*>(its.second->data));
                it->recv(std::move(value));
            } catch (...) {
                it->recv(std::current_exception());
            }
            it = m_pending.erase(it);
        }
    }
    Value Request(std::string clientName, Value data, std::optional<LuaFunction> cb)
    {
        fut::Promise<Value> prom;
        fut::Future<Value> future = prom.GetFuture();
        auto it = m_clients.find(clientName);
        if (it == m_clients.end())
            Raise("Unknown client: {}", clientName);
        auto& [client, ts, its] = it->second;
        const auto* members = static_cast<const MessageMembers*>(its.first->data);
        jv::DefaultArena<> arena;
        void* ros_msg = make_ros_msg(arena, members);
        value_to_ros(ros_msg, data, members);
        auto req = client->async_send_request(ros_msg);
        m_pending.emplace_back(PendingState{std::move(req), std::move(prom), &it->second});
        members->fini_function(ros_msg);
        if (cb) {
            ResolveLuaCallback(this, future, *cb);
            return {};
        } else {
            return MakeLuaPromise(this, future);
        }
    }
};


} //ros2

using namespace ros2;

RADAPTER_PLUGIN(Ros2, "radapter.plugins.Test") {
    radapter->Info("ros2", "Initializing ROS");
    radapter->RegisterWorker<NodeWorker>("ROS2", {
        {"Request", AsExtraMethod<&NodeWorker::Request>}
    });
    radapter->RegisterSchema<Config>("ROS2");

    ros2::PluginSettings settings;
    {
        auto conf = args.empty() || args[0].IsNil() ? Value::Map(radapter->_L) : args[0];
        Parse(settings, conf);
    }

    rclcpp::InitOptions init_options;
    init_options.shutdown_on_signal = false;
    init_options.auto_initialize_logging(settings.auto_init_logging);
    if (settings.domain_id) {
        init_options.set_domain_id(*settings.domain_id);
    } else {
        init_options.use_default_domain_id();
    }
    std::vector<char*> argv;
    for (auto& v: settings.argv.value) {
        argv.push_back(v.data());
    }

    auto state = std::make_shared<RosState>(radapter);
    state->context = std::make_shared<rclcpp::Context>();
    state->context->init(argv.size(), argv.data(), init_options);
    auto exec_opts = rclcpp::ExecutorOptions{};
    exec_opts.context = state->context;
    state->executor = std::make_shared<rclcpp::executors::SingleThreadedExecutor>(std::move(exec_opts));
    rcutils_logging_set_output_handler(RosState::logging_handler);
    state->start();
    {
        std::lock_guard lock(ros2::g_states_mut);
        ros2::g_states[radapter] = state;
    }
    new ros2::StateKeeper(radapter, state);
    radapter->sigShutdownDone.connect([radapter]{
        std::lock_guard lock(ros2::g_states_mut);
        ros2::g_states.erase(radapter);
    });
}
