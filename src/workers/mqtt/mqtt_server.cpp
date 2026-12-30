#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "radapter/loop.hpp"
#include "radapter/utils.hpp"
#include "builtin.hpp"
#include "common.hpp"
#include "../../uv.hpp"
#include <async_mqtt/protocol/rv_connection.hpp>
#include <async_mqtt/protocol/event/event_variant.hpp>
#include <async_mqtt/protocol/packet/packet_variant.hpp>
#include <mosquitto.h>
#include <uv.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <sstream>

namespace radapter::mqtt {

struct ServerConfig : WorkerConfig {
    WithDefault<unsigned> port = 1883u;
    WithDefault<string> host = "0.0.0.0";
    WithDefault<std::map<string, string>> users;
    WithDefault<unsigned> max_clients = 0u;
    WithDefault<PayloadFormat> format = fmt_json;
    WithDefault<std::map<string, PubConfig>> pubs;
};

RAD_DESCRIBE(ServerConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(port);
    RAD_MEMBER(host);
    RAD_MEMBER(users);
    RAD_MEMBER(max_clients);
    RAD_MEMBER(format);
    RAD_MEMBER(pubs);
}

namespace {

using namespace async_mqtt;

constexpr size_t maxOutBytes = 4 * 1024 * 1024;
constexpr unsigned connectTimeoutMs = 10000;

bool topicMatches(string const& filter, string const& topic) {
    bool res = false;
    return mosquitto_topic_matches_sub(filter.c_str(), topic.c_str(), &res) == MOSQ_ERR_SUCCESS && res;
}

template<typename Code>
Code grantedCode(int qos) {
    if constexpr (std::is_same_v<Code, suback_reason_code>) {
        switch (qos) {
        case 0: return suback_reason_code::granted_qos_0;
        case 1: return suback_reason_code::granted_qos_1;
        case 2: return suback_reason_code::granted_qos_2;
        default: return suback_reason_code::topic_filter_invalid;
        }
    } else {
        switch (qos) {
        case 0: return suback_return_code::success_maximum_qos_0;
        case 1: return suback_return_code::success_maximum_qos_1;
        case 2: return suback_return_code::success_maximum_qos_2;
        default: return suback_return_code::failure;
        }
    }
}

qos toQos(int q) {
    switch (q) {
    case 0: return qos::at_most_once;
    case 1: return qos::at_least_once;
    default: return qos::exactly_once;
    }
}

class Server : public Worker {
    struct Conn;
    using ConnHandle = uv::Handle<uv_tcp_t, Conn>;
    struct State {
        Server* self = nullptr;
    };
    using ListenHandle = uv::Handle<uv_tcp_t, State>;

    struct Retained {
        string payload;
        int qos = 0;
    };

    struct Conn {
        Server* self = nullptr;
        string id;
        string clientId;
        bool connected = false;
        bool cleanDisconnect = false;
        bool wantClose = false;
        bool finalized = false;
        bool writing = false;
        bool protocolError = false;
        vector<uint8_t> out;
        char rbuf[65536]{};
        ConnHandle* h = nullptr;
        rv_connection<role::server> proto{protocol_version::undetermined};
        std::optional<will> willMsg;
        std::map<string, int> subs;
        Loop::Id timerId = 0;
        bool connectTimer = false;

        static void alloc(uv_handle_t* raw, size_t, uv_buf_t* buf) {
            auto* conn = ConnHandle::From(reinterpret_cast<uv_tcp_t*>(raw))->owner.get();
            buf->base = conn->rbuf;
            buf->len = sizeof(conn->rbuf);
        }

        static void onRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
            auto* h = ConnHandle::From(reinterpret_cast<uv_tcp_t*>(stream));
            auto conn = h->owner;
            auto* self = conn->self;
            if (nread > 0) {
                if (self) self->readConn(conn, buf->base, size_t(nread));
                return;
            }
            if (nread == 0) {
                return;
            }
            if (self) {
                self->finalizeConn(conn);
            } else if (conn->h) {
                conn->h->Close();
                conn->h = nullptr;
            }
        }
    };

    using ConnPtr = std::shared_ptr<Conn>;

    struct WriteReq {
        uv_write_t req{};
        vector<uint8_t> data;
        ConnPtr conn;
    };

    ServerConfig config;
    Loop* loop = nullptr;
    std::shared_ptr<State> state;
    ListenHandle* listener = nullptr;
    std::map<Conn*, ConnPtr> conns;
    std::map<string, std::map<Conn*, int>> subIndex;
    std::map<string, Retained> retained;
    unsigned counter = 0;
    bool stopping = false;

    static void onWrite(uv_write_t* req, int status) {
        auto* w = static_cast<WriteReq*>(req->data);
        auto conn = w->conn;
        delete w;
        conn->writing = false;
        auto* self = conn->self;
        if (!self) {
            return;
        }
        if (status < 0) {
            self->finalizeConn(conn);
            return;
        }
        self->flush(conn);
    }

    void flush(ConnPtr const& conn) {
        if (conn->finalized || conn->writing) {
            return;
        }
        if (conn->out.empty() || !conn->h) {
            if (conn->wantClose) {
                finalizeConn(conn);
            }
            return;
        }
        auto* w = new WriteReq;
        w->data.swap(conn->out);
        w->conn = conn;
        w->req.data = w;
        conn->writing = true;
        uv_buf_t b = uv_buf_init(reinterpret_cast<char*>(w->data.data()), unsigned(w->data.size()));
        int rc = uv_write(&w->req, reinterpret_cast<uv_stream_t*>(conn->h->get()), &b, 1, &Server::onWrite);
        if (rc < 0) {
            Warn("write error: {}", uv_strerror(rc));
            conn->writing = false;
            delete w;
            finalizeConn(conn);
        }
    }

    void closeAfterFlush(ConnPtr const& conn) {
        if (conn->wantClose || conn->finalized) {
            return;
        }
        conn->wantClose = true;
        flush(conn);
    }

    void stopTimer(ConnPtr const& conn) {
        if (conn->timerId) {
            loop->StopTimer(conn->timerId);
            conn->timerId = 0;
        }
        conn->connectTimer = false;
    }

    void finalizeConn(ConnPtr const& conn) {
        if (conn->finalized) {
            return;
        }
        conn->finalized = true;
        stopTimer(conn);
        if (conn->h) {
            conn->h->Close();
            conn->h = nullptr;
        }
        conns.erase(conn.get());
        for (auto const& it: conn->subs) {
            auto sit = subIndex.find(it.first);
            if (sit == subIndex.end()) {
                continue;
            }
            sit->second.erase(conn.get());
            if (sit->second.empty()) {
                subIndex.erase(sit);
            }
        }
        conn->subs.clear();
        bool wasConnected = conn->connected;
        auto willMsg = std::move(conn->willMsg);
        conn->willMsg.reset();
        if (wasConnected && willMsg && !conn->cleanDisconnect) {
            route(willMsg->topic(), willMsg->message(), int(willMsg->get_qos()),
                  willMsg->get_retain() == pub::retain::yes);
        }
        if (wasConnected) {
            auto L = _Inst->_L;
            auto ev = Value::Map(L);
            ev.Set("disconnected", Value::From(L, conn->clientId));
            SendEvent(ev);
        }
        conn->connected = false;
    }

    void enqueue(ConnPtr const& conn, packet_variant const& pkt) {
        if (conn->finalized) {
            return;
        }
        for (auto const& b: pkt.const_buffer_sequence()) {
            auto p = static_cast<uint8_t const*>(b.data());
            conn->out.insert(conn->out.end(), p, p + b.size());
        }
        if (conn->out.size() > maxOutBytes) {
            Warn("client {}: send queue over {} bytes, closing", conn->id, maxOutBytes);
            finalizeConn(conn);
            return;
        }
        flush(conn);
    }

    template<typename Packet>
    void sendPacket(ConnPtr const& conn, Packet&& pkt) {
        if (!conn || conn->finalized) {
            return;
        }
        auto evs = conn->proto.send(std::forward<Packet>(pkt));
        onEvents(conn, std::move(evs));
    }

    void onTimer(ConnPtr const& conn, event::timer const& t) {
        if (t.get_kind() != timer_kind::pingreq_recv) {
            return;
        }
        stopTimer(conn);
        if (t.get_op() == timer_op::cancel) {
            return;
        }
        auto ms = t.get_ms();
        if (!ms || ms->count() <= 0) {
            return;
        }
        conn->timerId = loop->StartTimer(static_cast<unsigned>(ms->count()), [this, conn] {
            conn->timerId = 0;
            if (conn->finalized) {
                return;
            }
            auto evs = conn->proto.notify_timer_fired(timer_kind::pingreq_recv);
            onEvents(conn, std::move(evs));
        });
    }

    void onEvents(ConnPtr const& conn, vector<event_variant> evs) {
        for (auto& ev: evs) {
            if (conn->finalized) {
                break;
            }
            if (is_error(ev)) {
                auto const& ec = std::get<error_code>(ev);
                Warn("client {}: protocol error: {}", conn->id, ec.message());
                conn->protocolError = true;
                continue;
            }
            if (auto* se = std::get_if<event::send>(&ev)) {
                enqueue(conn, se->get());
            } else if (auto* pr = std::get_if<event::packet_received>(&ev)) {
                onPacket(conn, pr->get());
            } else if (auto* t = std::get_if<event::timer>(&ev)) {
                onTimer(conn, *t);
            } else if (std::get_if<event::close>(&ev)) {
                closeAfterFlush(conn);
            }
        }
        if (conn->protocolError && !conn->wantClose && !conn->finalized) {
            closeAfterFlush(conn);
        }
    }

    void deliver(ConnPtr const& conn, string const& topic, string const& payload, int q, bool retainFlag) {
        if (!conn || conn->finalized || !conn->connected) {
            return;
        }
        auto opts = pub::opts{toQos(q)} | (retainFlag ? pub::retain::yes : pub::retain::no);
        auto ver = conn->proto.get_protocol_version();
        if (ver == protocol_version::v3_1_1) {
            if (q > 0) {
                auto pid = conn->proto.acquire_unique_packet_id();
                if (!pid) {
                    Warn("client {}: no free packet id", conn->id);
                    return;
                }
                sendPacket(conn, v3_1_1::publish_packet{*pid, topic, payload, opts});
            } else {
                sendPacket(conn, v3_1_1::publish_packet{topic, payload, opts});
            }
        } else if (ver == protocol_version::v5) {
            if (q > 0) {
                auto pid = conn->proto.acquire_unique_packet_id();
                if (!pid) {
                    Warn("client {}: no free packet id", conn->id);
                    return;
                }
                sendPacket(conn, v5::publish_packet{*pid, topic, payload, opts, {}});
            } else {
                sendPacket(conn, v5::publish_packet{topic, payload, opts, {}});
            }
        }
    }

    void route(string const& topic, string const& payload, int q, bool retainFlag) {
        if (retainFlag) {
            if (payload.empty()) {
                retained.erase(topic);
            } else {
                retained[topic] = Retained{payload, q};
            }
        }
        std::map<Conn*, int> best;
        for (auto const& [filter, subs]: subIndex) {
            if (!topicMatches(filter, topic)) {
                continue;
            }
            for (auto const& [conn, sq]: subs) {
                auto it = best.find(conn);
                if (it == best.end()) {
                    best[conn] = sq;
                } else if (sq > it->second) {
                    it->second = sq;
                }
            }
        }
        for (auto const& [conn, sq]: best) {
            auto it = conns.find(conn);
            if (it == conns.end()) {
                continue;
            }
            deliver(it->second, topic, payload, (std::min)(q, sq), false);
        }
    }

    void emitClientEvent(char const* key, ConnPtr const& conn) {
        auto L = _Inst->_L;
        auto ev = Value::Map(L);
        ev.Set(key, Value::From(L, conn->clientId));
        SendEvent(ev);
    }

    void rejectConnect(ConnPtr const& conn, connect_return_code v3code, connect_reason_code v5code) {
        if (conn->proto.get_protocol_version() == protocol_version::v3_1_1) {
            sendPacket(conn, v3_1_1::connack_packet{false, v3code});
        } else {
            sendPacket(conn, v5::connack_packet{false, v5code, {}});
        }
        closeAfterFlush(conn);
    }

    template<typename Pkt>
    void onConnect(ConnPtr const& conn, Pkt const& p) {
        constexpr bool isV5 = std::is_same_v<Pkt, v5::connect_packet>;
        if (conn->connectTimer) {
            stopTimer(conn);
        }
        if (conn->connected) {
            Warn("client {}: duplicate CONNECT", conn->id);
            closeAfterFlush(conn);
            return;
        }
        bool authOk = config.users.value.empty();
        if (!authOk) {
            auto user = p.user_name();
            auto pass = p.password();
            if (user && pass) {
                auto it = config.users.value.find(*user);
                authOk = it != config.users.value.end() && it->second == *pass;
            }
        }
        if (!authOk) {
            Warn("client {}: authentication failed", conn->id);
            rejectConnect(conn, connect_return_code::bad_user_name_or_password,
                          connect_reason_code::bad_user_name_or_password);
            return;
        }
        if (config.max_clients.value > 0 && conns.size() > config.max_clients.value) {
            Warn("client {}: too many clients", conn->id);
            rejectConnect(conn, connect_return_code::server_unavailable, connect_reason_code::server_busy);
            return;
        }
        string clientId = p.client_id();
        bool assignedId = false;
        if (clientId.empty()) {
            bool clean = false;
            if constexpr (isV5) {
                clean = p.clean_start();
            } else {
                clean = p.clean_session();
            }
            if (!isV5 && !clean) {
                rejectConnect(conn, connect_return_code::identifier_rejected,
                              connect_reason_code::client_identifier_not_valid);
                return;
            }
            clientId = RandomUuid();
            assignedId = true;
        }
        vector<ConnPtr> stale;
        for (auto& it: conns) {
            auto& other = it.second;
            if (other != conn && other->connected && other->clientId == clientId) {
                stale.push_back(other);
            }
        }
        for (auto& other: stale) {
            other->cleanDisconnect = true;
            closeAfterFlush(other);
        }
        conn->clientId = clientId;
        conn->willMsg = p.get_will();
        conn->connected = true;
        if constexpr (isV5) {
            properties props;
            if (assignedId) {
                props.emplace_back(property::assigned_client_identifier{clientId});
            }
            sendPacket(conn, v5::connack_packet{false, connect_reason_code::success, std::move(props)});
        } else {
            sendPacket(conn, v3_1_1::connack_packet{false, connect_return_code::accepted});
        }
        Info("client '{}' connected (session '{}')", clientId, conn->id);
        emitClientEvent("connected", conn);
    }

    template<typename Pkt>
    void onSubscribe(ConnPtr const& conn, Pkt const& p) {
        constexpr bool isV5 = std::is_same_v<Pkt, v5::subscribe_packet>;
        using Code = std::conditional_t<isV5, suback_reason_code, suback_return_code>;
        struct Granted {
            string filter;
            int qos = 0;
        };
        vector<Code> codes;
        vector<Granted> granted;
        for (auto const& e: p.entries()) {
            string filter = e.topic();
            int q = int(e.opts().get_qos());
            bool valid = q >= 0 && q <= 2
                && e.all_topic().rfind("$share/", 0) != 0
                && mosquitto_sub_topic_check(filter.c_str()) == MOSQ_ERR_SUCCESS;
            if (!valid) {
                if constexpr (isV5) {
                    codes.push_back(suback_reason_code::topic_filter_invalid);
                } else {
                    codes.push_back(suback_return_code::failure);
                }
                continue;
            }
            conn->subs[filter] = q;
            subIndex[filter][conn.get()] = q;
            codes.push_back(grantedCode<Code>(q));
            granted.push_back(Granted{filter, q});
        }
        if constexpr (isV5) {
            sendPacket(conn, v5::suback_packet{p.packet_id(), codes, {}});
        } else {
            sendPacket(conn, v3_1_1::suback_packet{p.packet_id(), codes});
        }
        for (auto const& g: granted) {
            for (auto const& [topic, r]: retained) {
                if (!topicMatches(g.filter, topic)) {
                    continue;
                }
                deliver(conn, topic, r.payload, (std::min)(g.qos, r.qos), true);
            }
        }
    }

    template<typename Pkt>
    void onUnsubscribe(ConnPtr const& conn, Pkt const& p) {
        constexpr bool isV5 = std::is_same_v<Pkt, v5::unsubscribe_packet>;
        vector<unsuback_reason_code> codes;
        for (auto const& e: p.entries()) {
            string filter = e.topic();
            bool existed = conn->subs.erase(filter) > 0;
            if (existed) {
                auto sit = subIndex.find(filter);
                if (sit != subIndex.end()) {
                    sit->second.erase(conn.get());
                    if (sit->second.empty()) {
                        subIndex.erase(sit);
                    }
                }
            }
            if constexpr (isV5) {
                codes.push_back(existed ? unsuback_reason_code::success
                                        : unsuback_reason_code::no_subscription_existed);
            }
        }
        if constexpr (isV5) {
            sendPacket(conn, v5::unsuback_packet{p.packet_id(), codes, {}});
        } else {
            sendPacket(conn, v3_1_1::unsuback_packet{p.packet_id()});
        }
    }

    template<typename Pkt>
    void onPublish(ConnPtr const& conn, Pkt const& p) {
        string topic = p.topic();
        string payload = p.payload();
        int q = int(p.opts().get_qos());
        bool retainFlag = p.opts().get_retain() == pub::retain::yes;
        if (mosquitto_pub_topic_check(topic.c_str()) != MOSQ_ERR_SUCCESS) {
            Warn("client {}: invalid publish topic '{}'", conn->id, topic);
            closeAfterFlush(conn);
            return;
        }
        route(topic, payload, q, retainFlag);
        string err;
        auto value = decodePayload(_Inst->_L, payloadFormat(topic), payload, err);
        if (!value) {
            Error("could not decode payload of '{}': {}", topic, err);
            return;
        }
        SendMsgField(topic, *value);
    }

    void handleDisconnect(ConnPtr const& conn, bool publishWill) {
        conn->cleanDisconnect = !publishWill;
        closeAfterFlush(conn);
    }

    void onPacket(ConnPtr const& conn, packet_variant const& pkt) {
        pkt.visit(overload{
            [&](v3_1_1::connect_packet const& p) { onConnect(conn, p); },
            [&](v5::connect_packet const& p) { onConnect(conn, p); },
            [&](v3_1_1::subscribe_packet const& p) { onSubscribe(conn, p); },
            [&](v5::subscribe_packet const& p) { onSubscribe(conn, p); },
            [&](v3_1_1::unsubscribe_packet const& p) { onUnsubscribe(conn, p); },
            [&](v5::unsubscribe_packet const& p) { onUnsubscribe(conn, p); },
            [&](v3_1_1::publish_packet const& p) { onPublish(conn, p); },
            [&](v5::publish_packet const& p) { onPublish(conn, p); },
            [&](v3_1_1::disconnect_packet const&) { handleDisconnect(conn, false); },
            [&](v5::disconnect_packet const& p) {
                handleDisconnect(conn, p.code() == disconnect_reason_code::disconnect_with_will_message);
            },
            [&](auto const&) {}
        });
    }

    void readConn(ConnPtr const& conn, char const* data, size_t len) {
        if (conn->finalized) {
            return;
        }
        string chunk(data, len);
        std::istringstream is(chunk);
        while (!conn->finalized && !conn->wantClose && is.rdbuf()->in_avail() > 0) {
            auto evs = conn->proto.recv(is);
            onEvents(conn, std::move(evs));
        }
    }

    PayloadFormat payloadFormat(string const& topic) const {
        if (auto it = config.pubs.value.find(topic); it != config.pubs.value.end() && it->second.format) {
            return *it->second.format;
        }
        return config.format.value;
    }

    void publishDefaults(string const& topic, int& q, bool& retainFlag) const {
        q = 0;
        retainFlag = false;
        if (auto it = config.pubs.value.find(topic); it != config.pubs.value.end()) {
            q = it->second.qos.value;
            retainFlag = it->second.retain.value;
        }
    }

    static void onConnection(uv_stream_t* server, int status) {
        auto* lh = ListenHandle::From(reinterpret_cast<uv_tcp_t*>(server));
        auto st = lh->owner;
        auto* self = st->self;
        if (!self) {
            return;
        }
        if (status < 0) {
            self->Warn("accept error: {}", uv_strerror(status));
            return;
        }
        auto conn = std::make_shared<Conn>();
        conn->self = self;
        conn->id = std::to_string(++self->counter);
        conn->proto.set_auto_pub_response(true);
        conn->proto.set_auto_ping_response(true);
        conn->h = new ConnHandle(conn);
        int rc = uv_tcp_init(UvLoop(self->loop), conn->h->get());
        if (rc < 0) {
            delete conn->h;
            conn->h = nullptr;
            self->Warn("accept error: {}", uv_strerror(rc));
            return;
        }
        rc = uv_accept(server, reinterpret_cast<uv_stream_t*>(conn->h->get()));
        if (rc < 0) {
            conn->h->Close();
            conn->h = nullptr;
            return;
        }
        uv_tcp_nodelay(conn->h->get(), 1);
        self->conns[conn.get()] = conn;
        rc = uv_read_start(reinterpret_cast<uv_stream_t*>(conn->h->get()), &Conn::alloc, &Conn::onRead);
        if (rc < 0) {
            self->finalizeConn(conn);
            return;
        }
        conn->connectTimer = true;
        conn->timerId = self->loop->StartTimer(connectTimeoutMs, [conn] {
            conn->timerId = 0;
            conn->connectTimer = false;
            if (conn->finalized || conn->connected || !conn->self) {
                return;
            }
            conn->self->Warn("client {}: no CONNECT within {} ms", conn->id, connectTimeoutMs);
            conn->self->finalizeConn(conn);
        });
    }

    void listen() {
        sockaddr_storage ss{};
        sockaddr_in a4{};
        sockaddr_in6 a6{};
        auto host = config.host.value;
        auto port = config.port.value;
        if (host.empty() || host == "0.0.0.0") {
            uv_ip4_addr("0.0.0.0", int(port), &a4);
            std::memcpy(&ss, &a4, sizeof(a4));
        } else if (uv_ip4_addr(host.c_str(), int(port), &a4) == 0) {
            std::memcpy(&ss, &a4, sizeof(a4));
        } else if (uv_ip6_addr(host.c_str(), int(port), &a6) == 0) {
            std::memcpy(&ss, &a6, sizeof(a6));
        } else {
            Raise("invalid host '{}'", host);
        }
        state = std::make_shared<State>();
        state->self = this;
        listener = new ListenHandle(state);
        int rc = uv_tcp_init(UvLoop(loop), listener->get());
        if (rc < 0) {
            listener->Close();
            listener = nullptr;
            Raise("could not listen on {}:{}: {}", host, port, uv_strerror(rc));
        }
        rc = uv_tcp_bind(listener->get(), reinterpret_cast<sockaddr*>(&ss), 0);
        if (rc < 0) {
            listener->Close();
            listener = nullptr;
            Raise("could not bind {}:{}: {}", host, port, uv_strerror(rc));
        }
        rc = uv_listen(reinterpret_cast<uv_stream_t*>(listener->get()), 128, &Server::onConnection);
        if (rc < 0) {
            listener->Close();
            listener = nullptr;
            Raise("could not listen on {}:{}: {}", host, port, uv_strerror(rc));
        }
        Info("listening on {}:{}", host, port);
    }

    void shutdown() {
        if (stopping) {
            return;
        }
        stopping = true;
        if (listener) {
            listener->Close();
            listener = nullptr;
        }
        if (state) {
            state->self = nullptr;
        }
        auto copy = std::move(conns);
        conns.clear();
        subIndex.clear();
        retained.clear();
        for (auto& it: copy) {
            auto& conn = it.second;
            conn->self = nullptr;
            conn->finalized = true;
            conn->connected = false;
            if (conn->timerId) {
                loop->StopTimer(conn->timerId);
                conn->timerId = 0;
            }
            if (conn->h) {
                conn->h->Close();
                conn->h = nullptr;
            }
        }
    }

public:
    Server(ServerConfig conf, Instance* inst):
        Worker(inst, EnsureName(conf, fmt::format("mqtt-server-{}", conf.port.value)), "mqtt")
    {
        config = std::move(conf);
        loop = inst->GetLoop();
        if (config.port.value == 0 || config.port.value > 65535) {
            Raise("port must be between 1 and 65535");
        }
        for (auto const& it: config.pubs.value) {
            if (mosquitto_pub_topic_check(it.first.c_str()) != MOSQ_ERR_SUCCESS) {
                Raise("invalid publish topic '{}'", it.first);
            }
            if (!qosValid(it.second.qos.value)) {
                Raise("pubs['{}'].qos must be 0, 1 or 2", it.first);
            }
        }
        listen();
    }

    ~Server() override {
        shutdown();
    }

    void Destroy() override {
        shutdown();
        Worker::Destroy();
    }

    void OnMsg(Value const& raw) override {
        if (!raw.IsMap()) {
            Raise("MqttServer: a message must be a table { [topic] = payload }");
        }
        for (auto const& it: raw.Fields()) {
            string topic = it.first;
            int q = 0;
            bool retainFlag = false;
            publishDefaults(topic, q, retainFlag);
            try {
                if (mosquitto_pub_topic_check(topic.c_str()) != MOSQ_ERR_SUCCESS) {
                    Raise("invalid publish topic '{}'", topic);
                }
                auto data = encodePayload(payloadFormat(topic), it.second);
                string payload(data.begin(), data.end());
                route(topic, payload, q, retainFlag);
            } catch (std::exception& e) {
                if (!stopping) {
                    Error("publish to '{}' failed: {}", topic, e.what());
                }
            }
        }
    }

    Value Publish(vector<Value> const& args) {
        auto call = parsePublishCall(args);
        int q = 0;
        bool retainFlag = false;
        publishDefaults(call.topic, q, retainFlag);
        if (call.qos) {
            q = *call.qos;
        }
        if (call.retain) {
            retainFlag = *call.retain;
        }
        if (!qosValid(q)) {
            Raise("qos must be 0, 1 or 2");
        }
        vector<uint8_t> data;
        try {
            data = encodePayload(call.format ? *call.format : payloadFormat(call.topic), call.payload);
        } catch (std::exception& e) {
            Raise("{}", e.what());
        }
        string payload(data.begin(), data.end());
        route(call.topic, payload, q, retainFlag);
        fut::Promise<Value> prom;
        auto future = prom.GetFuture();
        prom(Value::From(_Inst->_L, true));
        if (call.callback) {
            ResolveLuaCallback(this, future, *call.callback);
            return {};
        }
        return MakeLuaPromise(this, future);
    }

    Value Clients() {
        auto L = _Inst->_L;
        auto res = Value::List(L);
        for (auto const& it: conns) {
            if (it.second->connected) {
                res.Append(Value::From(L, it.second->clientId));
            }
        }
        return res;
    }
};

}

void RegisterMqttServer(Instance* inst) {
    inst->RegisterWorker<Server>("MqttServer", {
        {"Publish", AsExtraMethod<&Server::Publish>},
        {"Clients", AsExtraMethod<&Server::Clients>},
    });
    inst->RegisterSchema<ServerConfig>("MqttServer");
}

}
