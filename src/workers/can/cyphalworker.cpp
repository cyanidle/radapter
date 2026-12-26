#include "can_backend.hpp"
#include "cyphal_helpers.h"
#include <chrono>
#include <cstdlib>
#include <list>
#include "json_view/alloc.hpp"
#include "radapter/loop.hpp"
#include "radapter/utils.hpp"
#include "utils.hpp"

#include "radapter_info.hpp"

#ifdef _MSC_VER
#pragma warning( push )
#pragma warning( disable : 4296 )
#endif

#include "uavcan/node/GetInfo_1_0.h"
#include "uavcan/node/Heartbeat_1_0.h"

#ifdef _MSC_VER
#pragma warning( pop )
#endif

#include "radapter/async_helpers.hpp"

using namespace std::chrono_literals;

namespace radapter::can
{

struct CyphalTopic
{
    string type;
    CanardPortID port;
};

RAD_DESCRIBE(CyphalTopic)
{
    RAD_MEMBER(type);
    RAD_MEMBER(port);
}

struct LocalCyphalService : CyphalTopic
{
    LuaFunction handler;
};

RAD_DESCRIBE(LocalCyphalService)
{
    PARENT(CyphalTopic);
    RAD_MEMBER(handler);
}

struct CyphalNodeInfoVersion
{
    uint8_t major;
    uint8_t minor;
};

RAD_DESCRIBE(CyphalNodeInfoVersion)
{
    RAD_MEMBER(major);
    RAD_MEMBER(minor);
}

struct CyphalNodeInfo
{
    WithDefault<CyphalNodeInfoVersion> protocol_version = CyphalNodeInfoVersion{1, 0};
    WithDefault<CyphalNodeInfoVersion> hardware_version = CyphalNodeInfoVersion{VerMajor, VerMinor};
    WithDefault<CyphalNodeInfoVersion> software_version = CyphalNodeInfoVersion{1, 0};
    WithDefault<uint64_t> software_vcs_revision_id = BuildId ? std::strtoull(BuildId, nullptr, 16) : 0;
    WithDefault<string> unique_id = RandomUuid();
    WithDefault<string> name = "org.radapter";
    WithDefault<std::vector<uint64_t>> software_image_crc;
    WithDefault<string> certificate_of_authenticity;
};

RAD_DESCRIBE(CyphalNodeInfo)
{
    RAD_MEMBER(protocol_version);
    RAD_MEMBER(hardware_version);
    RAD_MEMBER(software_version);
    RAD_MEMBER(software_vcs_revision_id);
    RAD_MEMBER(unique_id);
    RAD_MEMBER(name);
    RAD_MEMBER(software_image_crc);
    RAD_MEMBER(certificate_of_authenticity);
}

struct CyphalConfig : WorkerConfig
{
    WorkerHandle can;
    CanardNodeID node_id;
    WithDefault<unsigned> heartbeat_period = 1000u;
    WithDefault<int> tx_timeout = 200;
    WithDefault<size_t> tx_cap = 100ull;
    WithDefault<std::map<string, CyphalTopic>> subscribe;
    WithDefault<std::map<string, CyphalTopic>> publish;
    WithDefault<CyphalNodeInfo> node_info;
    WithDefault<std::vector<LocalCyphalService>> services;
};

RAD_DESCRIBE(CyphalConfig)
{
    PARENT(WorkerConfig);
    RAD_MEMBER(can);
    RAD_MEMBER(node_id);
    RAD_MEMBER(heartbeat_period);
    RAD_MEMBER(tx_timeout);
    RAD_MEMBER(tx_cap);
    RAD_MEMBER(subscribe);
    RAD_MEMBER(publish);
    RAD_MEMBER(node_info);
    RAD_MEMBER(services);
}

struct RequestParams
{
    string type;
    CanardNodeID server;
    CanardPortID port;
    WithDefault<uint32_t> timeout = 5000u;
};

RAD_DESCRIBE(RequestParams)
{
    RAD_MEMBER(type);
    RAD_MEMBER(server);
    RAD_MEMBER(port);
    RAD_MEMBER(timeout);
}

class CyphalWorker final: public Worker
{
private:
    CyphalConfig config;
    CanardInstance canard;
    CanardTxQueue tx;
    WorkerHandle can;
    Signal<void(BusFrame const&)>::Connection frameConn;
    std::chrono::steady_clock::time_point start;
    Loop::Id heartbeatTimer = 0;
    Loop::Id checkerTimer = 0;
    bool is_fd = false;
    bool in_process_tx = false;
    std::unordered_map<CanardPortID, CanardTransferID> pub_tids;

    struct RxSub : CanardRxSubscription
    {
        const CanardMessageDynamic* dyn;
        string name;
    };

    struct Service : CanardRxSubscription {
        string type_name;
        const CanardMessageDynamic* req_dyn;
        const CanardMessageDynamic* resp_dyn;
        LuaFunction handler;
    };

    struct RequestState {
        fut::Promise<Value> promise;
        std::chrono::milliseconds timeout;
    };

    struct RequestsPort : CanardRxSubscription {
        const CanardMessageDynamic* resp_dyn;
        std::unordered_map<CanardTransferID, RequestState> in_flight;
        CanardTransferID tid = 0;
    };

    std::unordered_map<CanardPortID, RequestsPort> reqs;

    std::list<RxSub> subs_storage;
    std::list<Service> srvs_storage;
    std::vector<uint8_t> tx_buffer;

    struct PubMeta {
        const CanardMessageDynamic* dyn;
        CanardPortID port;
    };
    std::unordered_map<string, PubMeta> pubs;
    Value node_info_resp;
public:
    CyphalWorker(CyphalConfig conf, radapter::Instance* inst) :
        radapter::Worker(inst, EnsureName(conf, fmt::format("cyphal:{}", conf.node_id)), "cyphal")
    {
        config = std::move(conf);
        if (conf.node_id > CANARD_NODE_ID_MAX)
            Raise("Node id is too big: {} (max: {})", conf.node_id, CANARD_NODE_ID_MAX);
        can = config.can;
        if (!canWorker())
            Raise("Cyphal 'can' must be a CAN worker");
        canard = canardInit(CANARD_WRAP(memAllocate), CANARD_WRAP(memFree));
        canard.user_reference = this;
        canard.node_id = config.node_id;
        is_fd = canWorker()->CanFd();
        tx = canardTxInit(config.tx_cap, is_fd ? CANARD_MTU_CAN_FD : CANARD_MTU_CAN_CLASSIC);
        auto* loop = _Inst->GetLoop();
        for (auto& [name, topic]: config.publish.value) {
            const CanardMessageDynamic* dyn = lookup_canard_type(topic.type);
            if (!dyn) {
                Raise("Pub {}: Canard type '{}' not recognized", name, topic.type);
            }
            pubs[name] = PubMeta{dyn, topic.port};
        }

        auto filterList = canWorker()->Filters();
        auto add_filter = [&](CanardFilter current) {
            FilterSpec filter;
            filter.id = current.extended_can_id;
            filter.mask = current.extended_mask;
            filter.match = CanFilterMatch::extended;
            filter.type = CanFrameType::data;
            filterList.push_back(filter);
        };
        for (auto& [name, topic]: config.subscribe.value) {
            const CanardMessageDynamic* dyn = lookup_canard_type(topic.type);
            if (!dyn) {
                Raise("Sub {}: Canard type '{}' not recognized", name, topic.type);
            }
            RxSub* sub = &subs_storage.emplace_back();
            sub->dyn = dyn;
            sub->name = name;
            CanardPortID port_id = topic.port;
            if (!canardRxSubscribe(&canard, CanardTransferKindMessage, port_id, dyn->extent, CANARD_DEFAULT_TRANSFER_ID_TIMEOUT_USEC, sub)) {
                Raise("Could not subscribe to msgs of type({}) on port:{}", topic.type, port_id);
            }
            add_filter(canardMakeFilterForSubject(port_id));
        }
        if (TagsEnabled()) {
            vector<string> fields;
            for (auto& [name, topic]: config.subscribe.value)
                fields.push_back(name);
            AdvertiseFields(fields);
        }
        for (auto& service: config.services.value) {
            auto [req, resp] = lookup_service_types(service.type);
            if (!req || !resp) {
                Raise("Service: Canard service type '{}' not recognized", service.type);
            }
            Service* srv = &srvs_storage.emplace_back();
            srv->type_name = service.type;
            srv->req_dyn = req;
            srv->resp_dyn = resp;
            srv->handler = service.handler;
            CanardPortID port_id = service.port;
            if (!canardRxSubscribe(&canard, CanardTransferKindRequest, port_id, req->extent, CANARD_DEFAULT_TRANSFER_ID_TIMEOUT_USEC, srv)) {
                Raise("Could not subscribe to msgs of type({}) on port:{}", service.type, port_id);
            }
        }
        { // NodeInfo handler
            const CanardMessageDynamic* info_dyn = lookup_canard_type("uavcan.node.GetInfo.Response.1.0");
            if (!info_dyn) {
                Raise("GetInfo response type is not registered");
            }
            Value info{_Inst->_L};
            Dump(config.node_info, info);
            {
                vector<uint8_t> probe(info_dyn->extent);
                size_t probeSize = probe.size();
                info_dyn->serialize(info, probe.data(), probeSize);
            }
            node_info_resp = info;
            auto* info_sub = &subs_storage.emplace_back();
            info_sub->user_reference = (void*)info_dyn;
            if (!canardRxSubscribe(&canard, CanardTransferKindRequest, uavcan_node_GetInfo_1_0_FIXED_PORT_ID_, uavcan_node_GetInfo_Request_1_0_EXTENT_BYTES_, CANARD_DEFAULT_TRANSFER_ID_TIMEOUT_USEC, info_sub)) {
                Raise("Could not subscribe to the GetInfo request port");
            }
        }
        add_filter(canardMakeFilterForServices(config.node_id));
        canWorker()->SetFilters(filterList);

        // a throwing constructor does not run ~CyphalWorker, so everything that
        // outlives `this` (timer callbacks, the frame subscriber) is rolled back
        bool constructed = false;
        defer rollback([&]{
            if (!constructed) {
                stopTimers();
                disconnectFrame();
            }
        });
        start = std::chrono::steady_clock::now();
        checkerTimer = loop->StartTimer(500, [this] {
            checkReqTimeouts();
        }, true);
        heartbeatTimer = loop->StartTimer(config.heartbeat_period.value, [this] {
            heartbeat();
        }, true);
        frameConn = canWorker()->sigGotFrame.connect([this](BusFrame const& frame){
            on_frame(frame);
        });
        constructed = true;
    }

    ~CyphalWorker() override {
        stopTimers();
        disconnectFrame();
    }

    void disconnectFrame() {
        if (frameConn) {
            if (auto* c = canWorker()) {
                c->sigGotFrame.disconnect(frameConn);
            }
            frameConn = {};
        }
    }

    ICanWorker* canWorker() const {
        return dynamic_cast<ICanWorker*>(can.get());
    }

    void Destroy() override {
        stopTimers();
        Worker::Destroy();
    }

    void stopTimers() {
        auto* loop = _Inst->GetLoop();
        if (heartbeatTimer) {
            loop->StopTimer(heartbeatTimer);
            heartbeatTimer = 0;
        }
        if (checkerTimer) {
            loop->StopTimer(checkerTimer);
            checkerTimer = 0;
        }
    }

    void checkReqTimeouts() {
        for (auto& [port_id, port] : reqs) {
            auto& in_flight = port.in_flight;
            for (auto req = in_flight.begin(); req != in_flight.end();) {
                if (req->second.timeout < 500ms) {
                    req = in_flight.erase(req);
                } else {
                    req->second.timeout -= 500ms;
                    ++req;
                }
            }
            if (in_flight.empty()) {
                // Unsubscribe, but keep the port: its transfer-id counter has to
                // keep counting across idle gaps, or the next request reuses an
                // id the server still remembers and gets deduplicated
                canardRxUnsubscribe(&canard, CanardTransferKindResponse, port_id);
            }
        }
    }
    void pushMsg(const CanardTransferMetadata* meta, const CanardMessageDynamic* dyn, Value const& msg) {
        jv::DefaultArena<> arena;
        size_t buf_size = dyn->extent;
        auto* buf = static_cast<uint8_t*>(arena.Allocate(buf_size, 1));
        dyn->serialize(msg, buf, buf_size);
        auto err = canardTxPush(&tx, &canard, micros() + uint64_t(config.tx_timeout.value) * 1000, meta, buf_size, buf);
        if (err == -CANARD_ERROR_INVALID_ARGUMENT) {
            Raise("Could not push msg of type: {}: Invalid Argument", dyn->name_and_ver);
        }
        if (err == -CANARD_ERROR_OUT_OF_MEMORY) {
            Raise("Could not push msg of type: {}: Out of memory", dyn->name_and_ver);
        }
    }
    Value Request(RequestParams params, Value rawMsg, std::optional<LuaFunction> cb) {
        auto [req, resp] = lookup_service_types(params.type);
        if (!req || !resp)
            Raise("Could not find types for service: {}", params.type);

        RequestsPort& port = reqs[params.port];
        auto tid = port.tid++;

        if (!port.resp_dyn) {
            port.resp_dyn = resp;
        } else if (port.resp_dyn != resp) {
            Raise("Cannot have conflicting types for requests on port: {} (was: {}, passed: {})",
                  port.port_id,
                  port.resp_dyn->name_and_ver,
                  resp->name_and_ver);
        }

        if (port.in_flight.find(tid) != port.in_flight.end())
            Raise("Too many requests on port: {}", params.port);

        auto& state = port.in_flight[tid];

        CanardTransferMetadata meta;
        meta.transfer_id = tid;
        meta.port_id = params.port;
        meta.priority = CanardPriorityNominal;
        meta.remote_node_id = params.server;
        meta.transfer_kind = CanardTransferKindRequest;

        if (port.in_flight.size() == 1) {
            // the extent bounds the payload libcanard will accept, so it must be
            // the *response* type's: GetInfo's request extent is zero, and a
            // zero extent truncates the answer to nothing
            if (!canardRxSubscribe(&canard, CanardTransferKindResponse, params.port, resp->extent, CANARD_DEFAULT_TRANSFER_ID_TIMEOUT_USEC, &port)) {
                Raise("Could not subscribe to the responses on port:{}", params.port);
            }
        }

        fut::Future<Value> future = state.promise.GetFuture();
        state.timeout = std::chrono::milliseconds{params.timeout.value};

        pushMsg(&meta, req, rawMsg);
        processTx();

        if (cb) {
            ResolveLuaCallback(this, future, *cb);
            return {};
        } else {
            return MakeLuaPromise(this, future);
        }
    }
    void OnMsg(Value const& raw) override {
        if (!raw.IsMap()) {
            Raise("Cyphal publish expects a map of topic name to message");
        }
        for (auto const& [k, v]: raw.Fields()) {
            auto pit = pubs.find(k);
            if (pit == pubs.end()) {
                Warn("Publisher topic with name {} not registered", k);
                continue;
            }
            auto [dyn, port] = pit->second;
            const CanardTransferMetadata transfer_metadata  = {
                CanardPriorityNominal,
                CanardTransferKindMessage,
                port,
                CANARD_NODE_ID_UNSET,
                pub_tids[port]++,
            };
            try {
                pushMsg(&transfer_metadata, dyn, v);
            } catch (std::exception& e) {
                Error("Could not publish {}: {}", k, e.what());
            }
        }
        processTx();
    }
private:
    void heartbeat() {
        auto uptime = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - start).count();
        uavcan_node_Heartbeat_1_0 test_heartbeat = {};
        test_heartbeat.uptime = static_cast<uint32_t>(uptime);
        test_heartbeat.health = {uavcan_node_Health_1_0_NOMINAL};
        test_heartbeat.mode = {uavcan_node_Mode_1_0_OPERATIONAL};
        const CanardTransferMetadata transfer_metadata  = {
			CanardPriorityNominal,
			CanardTransferKindMessage,
			uavcan_node_Heartbeat_1_0_FIXED_PORT_ID_,
			CANARD_NODE_ID_UNSET,
            pub_tids[uavcan_node_Heartbeat_1_0_FIXED_PORT_ID_]++,
		};
        size_t hbeat_ser_buf_size = uavcan_node_Heartbeat_1_0_SERIALIZATION_BUFFER_SIZE_BYTES_;
        uint8_t hbeat_ser_buf[uavcan_node_Heartbeat_1_0_SERIALIZATION_BUFFER_SIZE_BYTES_];
        uavcan_node_Heartbeat_1_0_serialize_(&test_heartbeat, hbeat_ser_buf, &hbeat_ser_buf_size);
        auto err = canardTxPush(&tx, &canard, micros() + uint64_t(config.tx_timeout.value) * 1000, &transfer_metadata, hbeat_ser_buf_size, hbeat_ser_buf);
        if (err < 0) {
            Error("Could not push heartbeat: {}", int(err));
        }
        processTx();
    }
    static uint64_t micros() {
        auto ts = std::chrono::high_resolution_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::duration<uint64_t, std::micro>>(ts).count();
    }
    void processTx() {
        // SendFrame emits `written` synchronously; a Lua listener publishing from it
        // would reenter here and double-pop the current item
        if (std::exchange(in_process_tx, true)) {
            return;
        }
        defer reset([this]{ in_process_tx = false; });
        auto* ican = canWorker();
        if (!ican) {
            Error("Could not send frame: can is dead");
            return;
        }
        for (const CanardTxQueueItem* ti = NULL; (ti = canardTxPeek(&tx)) != NULL;)
        {
            if (ti->tx_deadline_usec != 0U && ti->tx_deadline_usec <= micros())
            {
                Warn("Dropping expired frame, can id: {:x}", ti->frame.extended_can_id);
            }
            else
            {
                BusFrame frame;
                frame.extended = true;
                frame.id = ti->frame.extended_can_id;
                auto const* payload = static_cast<uint8_t const*>(ti->frame.payload);
                frame.payload.assign(payload, payload + ti->frame.payload_size);
                if (is_fd) {
                    frame.fd = true;
                    frame.brs = true;
                }
                try {
                    ican->SendFrame(frame);
                } catch (std::exception& e) {
                    // keep the item queued; the next processTx() (publish/request/heartbeat) retries
                    Error("Could not write CAN frame: {}", e.what());
                    break;
                }
            }
            canard.memory_free(&canard, canardTxPop(&tx, ti));
        }
    }
    void on_frame(BusFrame const& frame) try {
        CanardFrame rxf;
        rxf.extended_can_id = frame.id;
        rxf.payload = frame.payload.data();
        rxf.payload_size = frame.payload.size();
	    CanardRxTransfer transfer;
        CanardRxSubscription* sub;
        if (!canardRxAccept(&canard, micros(), &rxf, 0, &transfer, reinterpret_cast<CanardRxSubscription**>(&sub))) {
            return;
        }
        // On success libcanard hands the payload over to the application, and
        // canard.h requires it back; one guard covers every branch below,
        // including the early return and any branch added later.
        defer free_payload([this, &transfer]{
            if (transfer.payload) {
                canard.memory_free(&canard, transfer.payload);
            }
        });
        // Only a *request* on the fixed GetInfo port is ours to answer: a
        // response travels on the same port number and belongs to the
        // request/response correlation below, whose subscription has no
        // GetInfo type attached.
        const bool get_info = transfer.metadata.transfer_kind == CanardTransferKindRequest
            && transfer.metadata.port_id == uavcan_node_GetInfo_1_0_FIXED_PORT_ID_;
        if (get_info) {
            auto* resp_dyn = static_cast<const CanardMessageDynamic*>(sub->user_reference);
            auto meta = transfer.metadata;
            meta.transfer_kind = CanardTransferKindResponse;
            pushMsg(&meta, resp_dyn, node_info_resp);
            processTx();
        } else if (transfer.metadata.transfer_kind == CanardTransferKindResponse) {
            auto& meta = transfer.metadata;
            RequestsPort* req_port = static_cast<RequestsPort*>(sub);
            auto curr = req_port->in_flight.find(meta.transfer_id);
            if (curr == req_port->in_flight.end()) {
                // a late answer to a request that already timed out: there is no
                // handler to pull, and in_flight.end() must not be dereferenced
                Error("Could not find response handler for server:{} port:{} transfer_id:{}",
                      meta.remote_node_id, meta.port_id, meta.transfer_id);
                return;
            }
            auto& handler = curr->second;
            auto res = req_port->resp_dyn->deserialize(_Inst->_L, reinterpret_cast<const uint8_t*>(transfer.payload), transfer.payload_size);
            handler.promise(std::move(res));
            req_port->in_flight.erase(curr);
            if (req_port->in_flight.empty())
                canardRxUnsubscribe(&canard, CanardTransferKindResponse, req_port->port_id);
        }  else if (transfer.metadata.transfer_kind == CanardTransferKindRequest) {
            auto* service = static_cast<Service*>(sub);
            auto meta = transfer.metadata;
            Value req = service->req_dyn->deserialize(_Inst->_L, reinterpret_cast<const uint8_t*>(transfer.payload), transfer.payload_size);
            service->handler.Call(vector<Value>{std::move(req)}).AtLastSync([ref = Handle(), service, meta](fut::Result<Value> res){
                auto* self = static_cast<CyphalWorker*>(ref.get());
                if (!self)
                    return;
                self->handleLocalResp(meta, service, res);
            });
        } else {
            auto* rx_sub = static_cast<RxSub*>(sub);
            Value msg = rx_sub->dyn->deserialize(_Inst->_L, reinterpret_cast<const uint8_t*>(transfer.payload), transfer.payload_size);
            SendMsgField(rx_sub->name, msg);
        }
    } catch (std::exception& e) {
        Error("Could not receive frame: {}", e.what());
    }

    void handleLocalResp(CanardTransferMetadata meta, Service* srv, fut::Result<Value> resp) {
        if (!resp) {
            try {
                std::rethrow_exception(resp.get_exception());
            } catch (std::exception& e) {
                Error("Error in service: {} on port: {}. {}", srv->type_name, srv->port_id, e.what());
            }
            return;
        }
        try {
            meta.transfer_kind = CanardTransferKindResponse;
            pushMsg(&meta, srv->resp_dyn, resp.get());
            processTx();
        } catch (std::exception& e) {
            Error("Invalid response for: {} on port: {}. {}", srv->type_name, srv->port_id, e.what());
        }
    }

    void *memAllocate(const size_t amount) {
        return malloc(amount);
    }

    void memFree(void *const pointer) {
        free(pointer);
    }
};

}

namespace radapter::builtin::workers
{

void cyphal(Instance* inst)
{
    inst->RegisterSchema<can::CyphalConfig>("Cyphal");
    inst->RegisterWorker<can::CyphalWorker>("Cyphal", ExtraMethods{
        {"Request", AsExtraMethod<&can::CyphalWorker::Request>}
    });
}

}
