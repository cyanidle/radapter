#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "radapter/backoff.hpp"
#include "radapter/loop.hpp"
#include "radapter/utils.hpp"
#include "builtin.hpp"
#include "lua.hpp"
#include "../wire.hpp"
#include <mosquitto.h>
#include <openssl/ssl.h>
#include <cctype>
#include <map>

namespace radapter::mqtt {

enum PayloadFormat {
    fmt_json,
    fmt_text,
    fmt_bytes,
};

RAD_DESCRIBE(PayloadFormat) {
    MEMBER("json", fmt_json);
    MEMBER("text", fmt_text);
    MEMBER("bytes", fmt_bytes);
}

enum ProtocolVersion {
    protocol_3_1_1,
    protocol_5,
};

RAD_DESCRIBE(ProtocolVersion) {
    MEMBER("3.1.1", protocol_3_1_1);
    MEMBER("5", protocol_5);
}

struct TlsConfig {
    string ca_file;
    optional<string> cert_file;
    optional<string> key_file;
    WithDefault<bool> verify = true;
    optional<string> tls_version;
    optional<string> ciphers;
};

RAD_DESCRIBE(TlsConfig) {
    RAD_MEMBER(ca_file);
    RAD_MEMBER(cert_file);
    RAD_MEMBER(key_file);
    RAD_MEMBER(verify);
    RAD_MEMBER(tls_version);
    RAD_MEMBER(ciphers);
}

struct WillConfig {
    string topic;
    optional<string> payload;
    WithDefault<int> qos = 0;
    WithDefault<bool> retain = false;
};

RAD_DESCRIBE(WillConfig) {
    RAD_MEMBER(topic);
    RAD_MEMBER(payload);
    RAD_MEMBER(qos);
    RAD_MEMBER(retain);
}

struct SubConfig {
    WithDefault<int> qos = 0;
    optional<PayloadFormat> format;
    optional<LuaFunction> handler;
};

RAD_DESCRIBE(SubConfig) {
    RAD_MEMBER(qos);
    RAD_MEMBER(format);
    RAD_MEMBER(handler);
}

struct PubConfig {
    WithDefault<int> qos = 0;
    WithDefault<bool> retain = false;
    optional<PayloadFormat> format;
};

RAD_DESCRIBE(PubConfig) {
    RAD_MEMBER(qos);
    RAD_MEMBER(retain);
    RAD_MEMBER(format);
}

struct ClientConfig : WorkerConfig {
    string url;
    optional<string> client_id;
    optional<string> username;
    optional<string> password;
    WithDefault<unsigned> keep_alive = 60u;
    WithDefault<bool> clean_session = true;
    WithDefault<ProtocolVersion> version = protocol_3_1_1;
    WithDefault<unsigned> reconnect_timeout = 1000u;
    WithDefault<PayloadFormat> format = fmt_json;
    WithDefault<std::map<string, SubConfig>> subs;
    WithDefault<std::map<string, PubConfig>> pubs;
    optional<WillConfig> will;
    optional<TlsConfig> tls;
};

RAD_DESCRIBE(ClientConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(url);
    RAD_MEMBER(client_id);
    RAD_MEMBER(username);
    RAD_MEMBER(password);
    RAD_MEMBER(keep_alive);
    RAD_MEMBER(clean_session);
    RAD_MEMBER(version);
    RAD_MEMBER(reconnect_timeout);
    RAD_MEMBER(format);
    RAD_MEMBER(subs);
    RAD_MEMBER(pubs);
    RAD_MEMBER(will);
    RAD_MEMBER(tls);
}

static string lower(string s) {
    for (auto& c: s) {
        c = char(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

static bool qosValid(int qos) {
    return qos >= 0 && qos <= 2;
}

static vector<uint8_t> encodePayload(PayloadFormat format, Value const& v) {
    switch (format) {
    case fmt_json:
        return wire::Encode(wire::json, std::nullopt, v);
    case fmt_text: {
        if (!v.IsString()) {
            Raise("payload must be a string for format 'text', got a {}", v.TypeName());
        }
        auto sv = v.get<string_view>();
        return vector<uint8_t>(sv.begin(), sv.end());
    }
    case fmt_bytes: {
        if (v.IsBytes()) {
            return v.get<Bytes>().bytes;
        }
        if (v.IsString()) {
            auto sv = v.get<string_view>();
            return vector<uint8_t>(sv.begin(), sv.end());
        }
        Raise("payload must be bytes or a string for format 'bytes', got a {}", v.TypeName());
    }
    }
    Raise("unknown payload format");
}

static std::optional<Value> decodePayload(lua_State* L, PayloadFormat format, string const& data, string& err) {
    switch (format) {
    case fmt_json: {
        vector<uint8_t> bytes(data.begin(), data.end());
        return wire::Decode(L, wire::json, std::nullopt, bytes,
                            [&err](string_view e) { err = string(e); });
    }
    case fmt_text:
        return Value::From(L, string_view(data));
    case fmt_bytes:
        return Value::From(L, Bytes(data.data(), data.size()));
    }
    Raise("unknown payload format");
}

class Client : public Worker {
    ClientConfig config;
    string host;
    uint16_t port = 0;
    bool useTls = false;
    bool stopping = false;
    bool connected = false;
    Loop* loop = nullptr;
    struct mosquitto* mosq = nullptr;
    Loop::Id pollId = 0;
    int pollFd = -1;
    Loop::Id tickId = 0;
    Loop::Id reconnectId = 0;
    Backoff backoff;
    std::map<int, fut::Promise<Value>> pendingPublish;
    std::map<int, fut::Promise<Value>> pendingSubscribe;
    std::map<int, fut::Promise<Value>> pendingUnsubscribe;

    static void onConnectCb(struct mosquitto*, void* obj, int rc) {
        static_cast<Client*>(obj)->onConnect(rc);
    }
    static void onDisconnectCb(struct mosquitto*, void* obj, int rc) {
        static_cast<Client*>(obj)->onDisconnect(rc);
    }
    static void onMessageCb(struct mosquitto*, void* obj, const struct mosquitto_message* msg) {
        static_cast<Client*>(obj)->onMessage(msg);
    }
    static void onPublishCb(struct mosquitto*, void* obj, int mid) {
        static_cast<Client*>(obj)->onPublish(mid);
    }
    static void onSubscribeCb(struct mosquitto*, void* obj, int mid, int count, const int* granted) {
        static_cast<Client*>(obj)->onSubscribe(mid, count, granted);
    }
    static void onUnsubscribeCb(struct mosquitto*, void* obj, int mid) {
        static_cast<Client*>(obj)->onUnsubscribe(mid);
    }
    static void onLogCb(struct mosquitto*, void* obj, int level, const char* str) {
        static_cast<Client*>(obj)->onLog(level, str);
    }

    void emitState(char const* state) {
        auto L = _Inst->_L;
        auto ev = Value::Map(L);
        ev.Set("state", Value::From(L, string_view(state)));
        SendEvent(ev);
    }

    void clearPoll() {
        if (pollId) {
            loop->StopPoll(pollId);
            pollId = 0;
        }
        pollFd = -1;
    }

    void armPoll() {
        int fd = mosquitto_socket(mosq);
        if (fd < 0) {
            clearPoll();
            return;
        }
        int events = Loop::Read;
        if (mosquitto_want_write(mosq)) {
            events |= Loop::Write;
        }
        if (pollId && pollFd == fd) {
            loop->UpdatePoll(pollId, events);
            return;
        }
        clearPoll();
        pollFd = fd;
        pollId = loop->StartPoll(fd, events, [this](int, int status, int revents) {
            onPoll(status, revents);
        });
    }

    void failPending(char const* why) {
        auto fail = [why](std::map<int, fut::Promise<Value>>& m) {
            for (auto& it: m) {
                it.second(std::runtime_error(why));
            }
            m.clear();
        };
        fail(pendingPublish);
        fail(pendingSubscribe);
        fail(pendingUnsubscribe);
    }

    void scheduleReconnect() {
        if (stopping || reconnectId) {
            return;
        }
        auto delay = backoff.Next(config.reconnect_timeout.value);
        Debug("reconnecting to {} in {} ms", config.url, delay);
        reconnectId = loop->StartTimer(delay, [this] {
            reconnectId = 0;
            connectNow();
        });
    }

    void connectNow() {
        if (stopping) {
            return;
        }
        if (reconnectId) {
            loop->StopTimer(reconnectId);
            reconnectId = 0;
        }
        int rc = mosquitto_connect_async(mosq, host.c_str(), int(port), int(config.keep_alive.value));
        if (rc != MOSQ_ERR_SUCCESS) {
            Warn("could not connect to {}: {}", config.url, mosquitto_strerror(rc));
            scheduleReconnect();
            return;
        }
        armPoll();
    }

    void onPoll(int status, int revents) {
        if (stopping) {
            return;
        }
        if (status < 0) {
            Warn("poll failed: {}", status);
            pollId = 0;
            pollFd = -1;
            handleLoopRc(MOSQ_ERR_CONN_LOST);
            return;
        }
        if (revents & Loop::Write) {
            int rc = mosquitto_loop_write(mosq, 1);
            if (rc != MOSQ_ERR_SUCCESS) {
                handleLoopRc(rc);
                return;
            }
        }
        if (revents & Loop::Read) {
            int rc = mosquitto_loop_read(mosq, 1);
            if (rc != MOSQ_ERR_SUCCESS) {
                handleLoopRc(rc);
                return;
            }
        }
        if (stopping) {
            return;
        }
        if (mosquitto_socket(mosq) < 0) {
            clearPoll();
            scheduleReconnect();
            return;
        }
        armPoll();
    }

    void handleLoopRc(int rc) {
        if (stopping) {
            return;
        }
        clearPoll();
        bool was = connected;
        connected = false;
        if (was) {
            failPending("connection lost");
            Warn("disconnected from {} (rc={})", config.url, rc);
            emitState("UnconnectedState");
        } else if (mosquitto_socket(mosq) >= 0) {
            // a socket mosquitto did not close itself (its own errors fire the
            // disconnect callback first); the reconnect closes it on its way in
            Debug("connection to {} lost (rc={})", config.url, rc);
        }
        scheduleReconnect();
    }

    void tick() {
        if (stopping || mosquitto_socket(mosq) < 0) {
            return;
        }
        int rc = mosquitto_loop_misc(mosq);
        if (stopping || mosquitto_socket(mosq) < 0) {
            return;
        }
        if (rc != MOSQ_ERR_SUCCESS && rc != MOSQ_ERR_NO_CONN) {
            handleLoopRc(rc);
            return;
        }
        armPoll();
    }

    void onConnect(int rc) {
        if (stopping) {
            return;
        }
        if (rc != 0) {
            Error("broker refused the connection: {} ({})", mosquitto_connack_string(rc), rc);
            return;
        }
        connected = true;
        backoff.Reset();
        Info("connected to {}", config.url);
        emitState("ConnectedState");
        resubscribe();
    }

    void onDisconnect(int rc) {
        if (stopping) {
            return;
        }
        clearPoll();
        bool was = connected;
        connected = false;
        failPending("connection lost");
        if (was) {
            Warn("disconnected from {} (rc={})", config.url, rc);
            emitState("UnconnectedState");
        } else {
            Debug("connection to {} failed (rc={})", config.url, rc);
        }
        scheduleReconnect();
    }

    void onLog(int level, const char* str) {
        if (!str) {
            return;
        }
        string_view msg(str);
        while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) {
            msg.remove_suffix(1);
        }
        if (msg.empty()) {
            return;
        }
        if (level & MOSQ_LOG_ERR) {
            Error("{}", msg);
        } else if (level & MOSQ_LOG_WARNING) {
            Warn("{}", msg);
        } else if (level & (MOSQ_LOG_NOTICE | MOSQ_LOG_INFO)) {
            Info("{}", msg);
        } else {
            Debug("{}", msg);
        }
    }

    SubConfig const* findSub(string_view topic) const {
        if (auto it = config.subs.value.find(string(topic)); it != config.subs.value.end()) {
            return &it->second;
        }
        auto t = string(topic);
        for (auto const& [filter, sub]: config.subs.value) {
            bool match = false;
            if (mosquitto_topic_matches_sub(filter.c_str(), t.c_str(), &match) == MOSQ_ERR_SUCCESS && match) {
                return &sub;
            }
        }
        return nullptr;
    }

    void onMessage(const struct mosquitto_message* msg) {
        if (stopping || !msg || !msg->topic) {
            return;
        }
        string topic(msg->topic);
        string data;
        if (msg->payload && msg->payloadlen > 0) {
            data.assign(static_cast<char const*>(msg->payload), size_t(msg->payloadlen));
        }
        auto const* sub = findSub(topic);
        auto format = sub && sub->format ? *sub->format : config.format.value;
        string err;
        auto value = decodePayload(_Inst->_L, format, data, err);
        if (!value) {
            Error("could not decode payload of '{}': {}", topic, err);
            return;
        }
        if (sub && sub->handler) {
            auto* inst = _Inst;
            sub->handler->Call({*value}, [inst](std::string_view e) {
                inst->Error("mqtt", "Uncaught error in subscription handler:\n\t{}", e);
            });
        }
        SendMsgField(topic, *value);
    }

    void onPublish(int mid) {
        if (auto it = pendingPublish.find(mid); it != pendingPublish.end()) {
            auto prom = std::move(it->second);
            pendingPublish.erase(it);
            prom(Value::From(_Inst->_L, true));
        }
    }

    void onSubscribe(int mid, int count, const int* granted) {
        if (auto it = pendingSubscribe.find(mid); it != pendingSubscribe.end()) {
            auto prom = std::move(it->second);
            pendingSubscribe.erase(it);
            if (count < 1) {
                prom(std::runtime_error("empty SUBACK"));
            } else if (granted[0] == 0x80) {
                prom(std::runtime_error("subscription refused by broker"));
            } else {
                prom(Value::From(_Inst->_L, granted[0]));
            }
        }
    }

    void onUnsubscribe(int mid) {
        if (auto it = pendingUnsubscribe.find(mid); it != pendingUnsubscribe.end()) {
            auto prom = std::move(it->second);
            pendingUnsubscribe.erase(it);
            prom(Value::From(_Inst->_L, true));
        }
    }

    PayloadFormat publishFormat(string const& topic) const {
        if (auto it = config.pubs.value.find(topic); it != config.pubs.value.end() && it->second.format) {
            return *it->second.format;
        }
        return config.format.value;
    }

    fut::Future<Value> publishInternal(string const& topic, Value const& payload, int qos, bool retain,
                                       std::optional<PayloadFormat> format = std::nullopt) {
        if (!connected) {
            return fut::Rejected<Value>(std::runtime_error("not connected"));
        }
        if (!qosValid(qos)) {
            return fut::Rejected<Value>(std::runtime_error("qos must be 0, 1 or 2"));
        }
        vector<uint8_t> data;
        try {
            data = encodePayload(format ? *format : publishFormat(topic), payload);
        } catch (std::exception& e) {
            return fut::Rejected<Value>(std::runtime_error(e.what()));
        }
        if (mosquitto_pub_topic_check(topic.c_str()) != MOSQ_ERR_SUCCESS) {
            return fut::Rejected<Value>(std::runtime_error(fmt::format("invalid publish topic '{}'", topic)));
        }
        fut::Promise<Value> prom;
        auto future = prom.GetFuture();
        int mid = 0;
        int rc = mosquitto_publish(mosq, &mid, topic.c_str(), int(data.size()),
                                   data.empty() ? nullptr : data.data(), qos, retain);
        if (rc != MOSQ_ERR_SUCCESS) {
            prom(std::runtime_error(mosquitto_strerror(rc)));
            return future;
        }
        if (qos == 0) {
            prom(Value::From(_Inst->_L, true));
            armPoll();
            return future;
        }
        pendingPublish.emplace(mid, std::move(prom));
        armPoll();
        return future;
    }

    fut::Future<Value> subscribeInternal(string const& filter, int qos) {
        if (!connected) {
            return fut::Rejected<Value>(std::runtime_error("not connected"));
        }
        if (!qosValid(qos)) {
            return fut::Rejected<Value>(std::runtime_error("qos must be 0, 1 or 2"));
        }
        fut::Promise<Value> prom;
        auto future = prom.GetFuture();
        int mid = 0;
        int rc = mosquitto_subscribe(mosq, &mid, filter.c_str(), qos);
        if (rc != MOSQ_ERR_SUCCESS) {
            prom(std::runtime_error(mosquitto_strerror(rc)));
            return future;
        }
        pendingSubscribe.emplace(mid, std::move(prom));
        armPoll();
        return future;
    }

    fut::Future<Value> unsubscribeInternal(string const& filter) {
        if (!connected) {
            return fut::Rejected<Value>(std::runtime_error("not connected"));
        }
        fut::Promise<Value> prom;
        auto future = prom.GetFuture();
        int mid = 0;
        int rc = mosquitto_unsubscribe(mosq, &mid, filter.c_str());
        if (rc != MOSQ_ERR_SUCCESS) {
            prom(std::runtime_error(mosquitto_strerror(rc)));
            return future;
        }
        pendingUnsubscribe.emplace(mid, std::move(prom));
        armPoll();
        return future;
    }

    void resubscribe() {
        for (auto const& it: config.subs.value) {
            auto filter = it.first;
            auto f = subscribeInternal(filter, it.second.qos.value);
            f.CatchSync([this, filter](std::exception& e) {
                if (stopping) {
                    return;
                }
                string_view msg(e.what());
                if (msg.find("refused") != string_view::npos) {
                    Error("subscribe '{}' failed: {}", filter, msg);
                } else {
                    Debug("subscribe '{}' failed: {}", filter, msg);
                }
            });
        }
    }

    void publishDefaults(string const& topic, int& qos, bool& retain) const {
        qos = 0;
        retain = false;
        if (auto it = config.pubs.value.find(topic); it != config.pubs.value.end()) {
            qos = it->second.qos.value;
            retain = it->second.retain.value;
        }
    }

    void shutdown() {
        if (stopping) {
            return;
        }
        stopping = true;
        clearPoll();
        if (reconnectId) {
            loop->StopTimer(reconnectId);
            reconnectId = 0;
        }
        if (tickId) {
            loop->StopTimer(tickId);
            tickId = 0;
        }
        failPending("worker shut down");
        if (mosq) {
            if (connected) {
                mosquitto_disconnect(mosq);
                mosquitto_loop_write(mosq, 1);
                connected = false;
            }
            mosquitto_destroy(mosq);
            mosq = nullptr;
        }
        mosquitto_lib_cleanup();
    }

public:
    Client(ClientConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, conf.url), "mqtt")
    {
        config = std::move(conf);
        loop = inst->GetLoop();
        Url url(config.url);
        auto scheme = lower(url.Scheme());
        if (scheme == "tcp" || scheme == "mqtt") {
            useTls = false;
        } else if (scheme == "ssl" || scheme == "mqtts") {
            useTls = true;
        } else {
            Raise("unsupported url scheme '{}' in '{}' (expected tcp://, mqtt://, ssl:// or mqtts://)",
                  scheme, config.url);
        }
        host = url.Host();
        if (host.empty()) {
            Raise("url has no host: '{}'", config.url);
        }
        port = url.Port();
        if (port == 0) {
            port = useTls ? 8883 : 1883;
        }
        if (useTls && !config.tls) {
            Raise("'{}' needs a tls config (at least ca_file)", config.url);
        }
        if (!useTls && config.tls) {
            Raise("tls config given for a plain '{}' url (use ssl:// or mqtts://)", config.url);
        }
        if (config.keep_alive.value != 0 && (config.keep_alive.value < 2 || config.keep_alive.value > 65535)) {
            Raise("keep_alive must be 0 or between 2 and 65535 seconds");
        }
        for (auto const& it: config.pubs.value) {
            if (mosquitto_pub_topic_check(it.first.c_str()) != MOSQ_ERR_SUCCESS) {
                Raise("invalid publish topic '{}'", it.first);
            }
            if (!qosValid(it.second.qos.value)) {
                Raise("pubs['{}'].qos must be 0, 1 or 2", it.first);
            }
        }
        for (auto const& it: config.subs.value) {
            if (mosquitto_sub_topic_check(it.first.c_str()) != MOSQ_ERR_SUCCESS) {
                Raise("invalid topic filter '{}'", it.first);
            }
            if (!qosValid(it.second.qos.value)) {
                Raise("subs['{}'].qos must be 0, 1 or 2", it.first);
            }
        }
        if (config.will) {
            auto const& w = *config.will;
            if (mosquitto_pub_topic_check(w.topic.c_str()) != MOSQ_ERR_SUCCESS) {
                Raise("invalid will topic '{}'", w.topic);
            }
            if (!qosValid(w.qos.value)) {
                Raise("will.qos must be 0, 1 or 2");
            }
        }
        auto clientId = config.client_id ? *config.client_id
                                         : fmt::format("radapter-{}-{}", Name(), RandomUuid().substr(0, 8));
        auto fail = [this](string const& msg) {
            if (mosq) {
                mosquitto_destroy(mosq);
                mosq = nullptr;
            }
            mosquitto_lib_cleanup();
            Raise("{}", msg);
        };
        mosquitto_lib_init();
        mosq = mosquitto_new(clientId.c_str(), config.clean_session.value, this);
        if (!mosq) {
            fail("could not create a mosquitto client");
        }
        mosquitto_log_callback_set(mosq, &Client::onLogCb);
        mosquitto_connect_callback_set(mosq, &Client::onConnectCb);
        mosquitto_disconnect_callback_set(mosq, &Client::onDisconnectCb);
        mosquitto_message_callback_set(mosq, &Client::onMessageCb);
        mosquitto_publish_callback_set(mosq, &Client::onPublishCb);
        mosquitto_subscribe_callback_set(mosq, &Client::onSubscribeCb);
        mosquitto_unsubscribe_callback_set(mosq, &Client::onUnsubscribeCb);
        int rc = mosquitto_int_option(mosq, MOSQ_OPT_PROTOCOL_VERSION,
                                      config.version.value == protocol_5 ? MQTT_PROTOCOL_V5 : MQTT_PROTOCOL_V311);
        if (rc != MOSQ_ERR_SUCCESS) {
            fail(fmt::format("could not select the protocol version: {}", mosquitto_strerror(rc)));
        }
        if (config.username) {
            rc = mosquitto_username_pw_set(mosq, config.username->c_str(),
                                           config.password ? config.password->c_str() : nullptr);
            if (rc != MOSQ_ERR_SUCCESS) {
                fail(fmt::format("could not set credentials: {}", mosquitto_strerror(rc)));
            }
        } else if (config.password) {
            fail("password given without username");
        }
        if (config.will) {
            auto const& w = *config.will;
            auto payload = w.payload.value_or("");
            rc = mosquitto_will_set(mosq, w.topic.c_str(), int(payload.size()),
                                    payload.empty() ? nullptr : payload.data(), w.qos.value, w.retain.value);
            if (rc != MOSQ_ERR_SUCCESS) {
                fail(fmt::format("could not set the will: {}", mosquitto_strerror(rc)));
            }
        }
        if (config.tls) {
            auto const& t = *config.tls;
            rc = mosquitto_tls_set(mosq, t.ca_file.c_str(), nullptr,
                                   t.cert_file ? t.cert_file->c_str() : nullptr,
                                   t.key_file ? t.key_file->c_str() : nullptr, nullptr);
            if (rc != MOSQ_ERR_SUCCESS) {
                fail(fmt::format("tls setup failed: {}", mosquitto_strerror(rc)));
            }
            rc = mosquitto_tls_opts_set(mosq, t.verify.value ? SSL_VERIFY_PEER : SSL_VERIFY_NONE,
                                        t.tls_version ? t.tls_version->c_str() : nullptr,
                                        t.ciphers ? t.ciphers->c_str() : nullptr);
            if (rc != MOSQ_ERR_SUCCESS) {
                fail(fmt::format("tls options failed: {}", mosquitto_strerror(rc)));
            }
            if (!t.verify.value) {
                mosquitto_tls_insecure_set(mosq, true);
            }
        }
        tickId = loop->StartTimer(1000, [this] { tick(); }, true);
        connectNow();
    }

    ~Client() override {
        shutdown();
    }

    void Destroy() override {
        shutdown();
        Worker::Destroy();
    }

    void OnMsg(Value const& raw) override {
        if (!raw.IsMap()) {
            Raise("MqttClient: a message must be a table { [topic] = payload }");
        }
        for (auto const& it: raw.Fields()) {
            auto const& topic = it.first;
            int qos = 0;
            bool retain = false;
            publishDefaults(topic, qos, retain);
            auto f = publishInternal(topic, it.second, qos, retain);
            f.CatchSync([this, topic](std::exception& e) {
                if (!stopping) {
                    Error("publish to '{}' failed: {}", topic, e.what());
                }
            });
        }
    }

    Value Publish(vector<Value> const& args) {
        if (args.size() < 2) {
            Raise("Publish(topic, payload[, opts][, callback]): expected at least 2 arguments");
        }
        auto topic = args[0].get<string>();
        if (mosquitto_pub_topic_check(topic.c_str()) != MOSQ_ERR_SUCCESS) {
            Raise("invalid publish topic '{}'", topic);
        }
        int qos = 0;
        bool retain = false;
        publishDefaults(topic, qos, retain);
        std::optional<PayloadFormat> format;
        LuaFunction cb;
        bool hasCb = false;
        for (size_t i = 2; i < args.size(); ++i) {
            if (args[i].IsFunction()) {
                cb = LuaFunction(args[i]);
                hasCb = true;
            } else if (args[i].IsMap()) {
                for (auto const& opt: args[i].Fields()) {
                    if (opt.first == "qos") {
                        qos = opt.second.get<int>();
                    } else if (opt.first == "retain") {
                        retain = opt.second.get<bool>();
                    } else if (opt.first == "format") {
                        format = ParseAs<PayloadFormat>(opt.second);
                    } else {
                        Raise("Publish(...): unknown option '{}'", opt.first);
                    }
                }
            } else {
                Raise("Publish(...): opts (arg #{}) must be a table or a function", i + 1);
            }
        }
        auto future = publishInternal(topic, args[1], qos, retain, format);
        if (hasCb) {
            ResolveLuaCallback(this, future, cb);
            return {};
        }
        return MakeLuaPromise(this, future);
    }

    Value Subscribe(vector<Value> const& args) {
        if (args.empty()) {
            Raise("Subscribe(filter[, qos][, callback]): expected a topic filter");
        }
        auto filter = args[0].get<string>();
        if (mosquitto_sub_topic_check(filter.c_str()) != MOSQ_ERR_SUCCESS) {
            Raise("invalid topic filter '{}'", filter);
        }
        int qos = 0;
        LuaFunction cb;
        bool hasCb = false;
        for (size_t i = 1; i < args.size(); ++i) {
            if (args[i].IsFunction()) {
                cb = LuaFunction(args[i]);
                hasCb = true;
            } else {
                qos = args[i].get<int>();
            }
        }
        auto future = subscribeInternal(filter, qos);
        if (hasCb) {
            ResolveLuaCallback(this, future, cb);
            return {};
        }
        return MakeLuaPromise(this, future);
    }

    Value Unsubscribe(vector<Value> const& args) {
        if (args.empty()) {
            Raise("Unsubscribe(filter[, callback]): expected a topic filter");
        }
        auto filter = args[0].get<string>();
        LuaFunction cb;
        bool hasCb = false;
        for (size_t i = 1; i < args.size(); ++i) {
            if (args[i].IsFunction()) {
                cb = LuaFunction(args[i]);
                hasCb = true;
            } else {
                Raise("Unsubscribe(...): unexpected argument #{}", i + 1);
            }
        }
        auto future = unsubscribeInternal(filter);
        if (hasCb) {
            ResolveLuaCallback(this, future, cb);
            return {};
        }
        return MakeLuaPromise(this, future);
    }
};

}

void radapter::builtin::workers::mqtt(radapter::Instance* inst) {
    inst->RegisterWorker<mqtt::Client>("MqttClient", {
        {"Publish", AsExtraMethod<&mqtt::Client::Publish>},
        {"Subscribe", AsExtraMethod<&mqtt::Client::Subscribe>},
        {"Unsubscribe", AsExtraMethod<&mqtt::Client::Unsubscribe>},
    });
    inst->RegisterSchema<mqtt::ClientConfig>("MqttClient");
}
