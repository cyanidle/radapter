#include "modbus_device.hpp"
#include "builtin.hpp"
#include "radapter/loop.hpp"
#include "radapter/backoff.hpp"
#include "radapter/serial_port.hpp"
#include "lua.hpp"
#include "../../uv.hpp"
#include <uv.h>
#include <algorithm>
#include <deque>
#include <map>
#include <set>

namespace radapter::modbus {

namespace {

uint16_t be16(char const* p) {
    return uint16_t((uint8_t(p[0]) << 8) | uint8_t(p[1]));
}

SerialPort::Options serialOptions(RtuDevice const& rtu) {
    SerialPort::Options o;
    o.path = rtu.port;
    o.baud = rtu.baud.value;
    o.data_bits = rtu.data_bits.value;
    o.parity = rtu.parity.value;
    o.stop_bits = rtu.stop_bits.value;
    o.exclusive = rtu.exclusive.value;
    return o;
}

} // namespace

struct MasterDevice::Impl : std::enable_shared_from_this<MasterDevice::Impl> {
    struct ResolveCtx {
        uv_getaddrinfo_t req{};
        std::shared_ptr<Impl> impl;
    };
    struct WriteCtx {
        uv_write_t req{};
        vector<uint8_t> data;
        uv_buf_t buf{};
        std::shared_ptr<Impl> impl;
    };

    Instance* inst = nullptr;
    Loop* loop = nullptr;
    Device config;
    string label;
    bool isTcp = false;

    string host;
    uint16_t port = 0;
    uv::Handle<uv_tcp_t, Impl>* tcp = nullptr;
    uv_connect_t connectReq{};
    uv_getaddrinfo_t* dnsReq = nullptr;
    addrinfo* addrs = nullptr;
    addrinfo* nextAddr = nullptr;
    char rbuf[65536]{};

    RtuDevice rtu{};
    std::unique_ptr<SerialPort> serial;

    bool started = false;
    bool connected = false;
    bool busy = false;
    string recv;
    Request current;
    QuerySpec spec;
    vector<uint8_t> frame;
    uint16_t nextTxn = 0;

    Loop::Id gapTimer = 0;
    Loop::Id reconnectTimer = 0;
    Backoff backoff;
    Loop::Id responseTimer = 0;
    Loop::Id silenceTimer = 0;

    std::deque<Request> reads;
    std::deque<Request> writes;

    MasterDevice::SubId nextSub = 1;
    std::map<MasterDevice::SubId, StateFn> subs;

    MasterProto proto;

    void stopTimer(Loop::Id& id) {
        if (id) {
            loop->StopTimer(id);
            id = 0;
        }
    }

    void subscribe(MasterDevice::SubId id, StateFn cb) {
        subs.emplace(id, std::move(cb));
    }

    void unsubscribe(MasterDevice::SubId id) {
        subs.erase(id);
        if (subs.empty() && started) {
            close();
        }
    }

    void notify(bool state) {
        vector<StateFn> copy;
        copy.reserve(subs.size());
        for (auto& [id, fn]: subs) {
            copy.push_back(fn);
        }
        for (auto& fn: copy) {
            fn(state);
        }
    }

    string describe(Request const& req, string const& msg) const {
        auto start = unsigned(req.unit.start);
        auto len = req.unit.valueCount();
        return fmt::format("{}: error in slave_id({}), registers({}-{}) => {}",
                           label, req.slave_id, start, start + len - 1, msg);
    }

    void execute(Request req) {
        bool write = req.write;
        auto& q = write ? writes : reads;
        auto& max = write ? config.max_write_queue : config.max_read_queue;
        auto& overflow = write ? config.on_write_overflow : config.on_read_overflow;
        if (q.size() >= size_t(max.value)) {
            inst->Warn("modbus", "{}: {} overflow", label, write ? "write" : "read");
            if (overflow.value == pop_first) {
                auto dropped = std::move(q.front());
                q.pop_front();
                if (dropped.cb) dropped.cb(DataUnit{}, std::make_exception_ptr(Err("Removed from queue")));
            } else if (overflow.value == pop_last) {
                auto dropped = std::move(q.back());
                q.pop_back();
                if (dropped.cb) dropped.cb(DataUnit{}, std::make_exception_ptr(Err("Removed from queue")));
            }
        }
        q.push_back(std::move(req));
    }

    void start() {
        if (started) return;
        started = true;
        loop->Post([self = shared_from_this()] {
            if (self->started) {
                self->doConnect();
            }
        });
    }

    void doConnect() {
        if (!started || connected) return;
        inst->Info("modbus", "{}: connecting...", label);
        if (!isTcp) {
            try {
                serial = std::make_unique<SerialPort>(loop, serialOptions(rtu));
                serial->Start(
                    [self = shared_from_this()](char const* data, size_t len) {
                        self->onSerialBytes(data, len);
                    },
                    [self = shared_from_this()](string const& err) {
                        self->disconnect(fmt::format("serial error: {}", err));
                    });
            } catch (std::exception& e) {
                serial.reset();
                inst->Warn("modbus", "{}: could not open: {}", label, e.what());
                scheduleReconnect();
                return;
            }
            setConnected();
            return;
        }
        if (dnsReq) return;
        auto* ctx = new ResolveCtx;
        ctx->impl = shared_from_this();
        ctx->req.data = ctx;
        dnsReq = &ctx->req;
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        auto portStr = std::to_string(port);
        int rc = uv_getaddrinfo(UvLoop(loop), &ctx->req, &onResolve, host.c_str(), portStr.c_str(), &hints);
        if (rc < 0) {
            dnsReq = nullptr;
            delete ctx;
            failConnect(uv_strerror(rc));
        }
    }

    static void onResolve(uv_getaddrinfo_t* req, int status, addrinfo* res) {
        auto* ctx = static_cast<ResolveCtx*>(req->data);
        auto impl = std::move(ctx->impl);
        bool current = impl->dnsReq == req;
        if (current) {
            impl->dnsReq = nullptr;
        }
        delete ctx;
        if (!current || !impl->started || impl->connected) {
            if (res) uv_freeaddrinfo(res);
            return;
        }
        if (status < 0) {
            if (res) uv_freeaddrinfo(res);
            impl->failConnect(uv_strerror(status));
            return;
        }
        impl->addrs = res;
        impl->nextAddr = res;
        impl->tryNextAddr();
    }

    void failConnect(string const& msg) {
        inst->Warn("modbus", "{}: connection failed: {}", label, msg);
        if (started) {
            scheduleReconnect();
        }
    }

    void closeTcp() {
        if (tcp) {
            tcp->Close();
            tcp = nullptr;
        }
    }

    void tryNextAddr() {
        closeTcp();
        while (nextAddr) {
            addrinfo* ai = nextAddr;
            nextAddr = ai->ai_next;
            if (ai->ai_family != AF_INET && ai->ai_family != AF_INET6) {
                continue;
            }
            tcp = new uv::Handle<uv_tcp_t, Impl>(shared_from_this());
            if (uv_tcp_init(UvLoop(loop), tcp->get()) < 0) {
                delete tcp;
                tcp = nullptr;
                continue;
            }
            connectReq.data = this;
            int rc = uv_tcp_connect(&connectReq, tcp->get(), ai->ai_addr, &onTcpConnect);
            if (rc == 0) {
                return;
            }
            closeTcp();
        }
        if (addrs) {
            uv_freeaddrinfo(addrs);
            addrs = nullptr;
            nextAddr = nullptr;
        }
        failConnect("no reachable address");
    }

    static void onTcpConnect(uv_connect_t* req, int status) {
        auto* h = uv::Handle<uv_tcp_t, Impl>::From(reinterpret_cast<uv_tcp_t*>(req->handle));
        auto impl = h->owner;
        if (impl->tcp != h) {
            return;
        }
        if (status < 0) {
            impl->closeTcp();
            if (impl->addrs && impl->nextAddr) {
                impl->tryNextAddr();
                return;
            }
            if (impl->addrs) {
                uv_freeaddrinfo(impl->addrs);
                impl->addrs = nullptr;
            }
            if (impl->started) {
                impl->failConnect(uv_strerror(status));
            }
            return;
        }
        if (impl->addrs) {
            uv_freeaddrinfo(impl->addrs);
            impl->addrs = nullptr;
            impl->nextAddr = nullptr;
        }
        uv_tcp_nodelay(h->get(), 1);
        int rc = uv_read_start(reinterpret_cast<uv_stream_t*>(h->get()), &onTcpAlloc, &onTcpRead);
        if (rc < 0) {
            impl->closeTcp();
            impl->failConnect(uv_strerror(rc));
            return;
        }
        impl->setConnected();
    }

    static void onTcpAlloc(uv_handle_t* h, size_t, uv_buf_t* buf) {
        auto* handle = uv::Handle<uv_tcp_t, Impl>::From(reinterpret_cast<uv_tcp_t*>(h));
        buf->base = handle->owner->rbuf;
        buf->len = sizeof(handle->owner->rbuf);
    }

    static void onTcpRead(uv_stream_t* stream, ssize_t nread, uv_buf_t const* buf) {
        auto* h = uv::Handle<uv_tcp_t, Impl>::From(reinterpret_cast<uv_tcp_t*>(stream));
        auto impl = h->owner;
        if (impl->tcp != h) {
            return;
        }
        if (nread > 0) {
            try {
                impl->onTcpBytes(buf->base, size_t(nread));
            } catch (std::exception& e) {
                impl->disconnect(e.what());
            }
            return;
        }
        if (nread == 0) {
            return;
        }
        impl->disconnect(nread == UV_EOF ? string{} : string(uv_strerror(int(nread))));
    }

    static void onTcpWrite(uv_write_t* req, int status) {
        auto* ctx = static_cast<WriteCtx*>(req->data);
        auto impl = std::move(ctx->impl);
        delete ctx;
        if (status < 0 && impl->connected && impl->tcp) {
            impl->disconnect(uv_strerror(status));
        }
    }

    void setConnected() {
        connected = true;
        backoff.Reset();
        inst->Info("modbus", "{}: connected", label);
        gapTimer = loop->StartTimer(config.frame_gap, [self = shared_from_this()] {
            self->pump();
        }, true);
        notify(true);
    }

    void scheduleReconnect() {
        if (reconnectTimer || !started) {
            return;
        }
        reconnectTimer = loop->StartTimer(backoff.Next(config.reconnect_timeout_ms.value), [self = shared_from_this()] {
            self->reconnectTimer = 0;
            self->doConnect();
        });
    }

    void pump() {
        if (!started || !connected || busy) {
            return;
        }
        if (writes.empty() && reads.empty()) {
            return;
        }
        Request req;
        bool write = false;
        if (!writes.empty()) {
            req = std::move(writes.front());
            writes.pop_front();
            write = true;
        } else {
            req = std::move(reads.front());
            reads.pop_front();
        }
        startRequest(std::move(req), write);
    }

    void startRequest(Request req, bool write) {
        QuerySpec q;
        q.write = write;
        q.bank = req.unit.type;
        q.index = req.unit.start;
        q.count = req.unit.valueCount();
        if (write) {
            q.words = req.unit.values;
        }
        q.slave = uint8_t(req.slave_id);
        q.transaction = ++nextTxn;
        vector<uint8_t> built;
        try {
            built = proto.build(q, isTcp);
        } catch (std::exception& e) {
            if (req.cb) {
                req.cb(DataUnit{}, std::make_exception_ptr(Err("{}", describe(req, e.what()))));
            }
            return;
        }
        busy = true;
        current = std::move(req);
        spec = std::move(q);
        frame = std::move(built);
        stopTimer(silenceTimer);
        recv.clear();
        responseTimer = loop->StartTimer(current.timeout, [self = shared_from_this()] {
            self->responseTimer = 0;
            self->failCurrent("Response timeout");
        });
        if (isTcp) {
            sendTcp();
        } else {
            sendSerial();
        }
    }

    void failCurrent(string const& msg) {
        if (!busy) {
            return;
        }
        auto exc = std::make_exception_ptr(Err("{}", describe(current, msg)));
        finish(DataUnit{}, std::move(exc));
    }

    void finish(DataUnit unit, std::exception_ptr exc) {
        if (!busy) {
            return;
        }
        stopTimer(responseTimer);
        stopTimer(silenceTimer);
        auto req = std::move(current);
        current = Request{};
        busy = false;
        spec = {};
        frame.clear();
        recv.clear();
        if (req.cb) {
            req.cb(std::move(unit), std::move(exc));
        }
    }

    void completeResponse(ModbusResponse& resp) {
        if (!resp.ok()) {
            failCurrent(resp.exception.empty() ? resp.error : resp.exception);
            return;
        }
        DataUnit reply = current.unit;
        if (!spec.write) {
            reply.values = std::move(resp.values);
        }
        finish(std::move(reply), {});
    }

    void sendTcp() {
        if (!tcp) {
            failCurrent("Could not send: not connected");
            return;
        }
        auto* ctx = new WriteCtx;
        ctx->impl = shared_from_this();
        ctx->data = frame;
        ctx->buf = uv_buf_init(reinterpret_cast<char*>(ctx->data.data()), unsigned(ctx->data.size()));
        ctx->req.data = ctx;
        int rc = uv_write(&ctx->req, reinterpret_cast<uv_stream_t*>(tcp->get()), &ctx->buf, 1, &onTcpWrite);
        if (rc < 0) {
            delete ctx;
            failCurrent(fmt::format("Could not send: {}", uv_strerror(rc)));
        }
    }

    void sendSerial() {
        if (!serial) {
            failCurrent("Could not send: not connected");
            return;
        }
        serial->Write(frame);
    }

    void onSerialBytes(char const* data, size_t len) {
        if (!busy) {
            recv.clear();
            return;
        }
        recv.append(data, len);
        stopTimer(silenceTimer);
        silenceTimer = loop->StartTimer(config.frame_gap, [self = shared_from_this()] {
            self->silenceTimer = 0;
            self->onRtuFrame();
        });
    }

    void onRtuFrame() {
        if (!busy || !connected) {
            recv.clear();
            return;
        }
        string data = std::move(recv);
        recv.clear();
        ModbusResponse resp;
        try {
            resp = proto.parse(spec, frame, reinterpret_cast<uint8_t const*>(data.data()), data.size(), false);
        } catch (std::exception& e) {
            failCurrent(e.what());
            return;
        }
        completeResponse(resp);
    }

    void onTcpBytes(char const* data, size_t len) {
        recv.append(data, len);
        for (;;) {
            if (!connected) {
                return;
            }
            if (recv.size() < 6) {
                return;
            }
            uint16_t plen = be16(recv.data() + 4);
            if (plen < 2 || plen > 254) {
                disconnect(fmt::format("bad MBAP length {}", plen));
                return;
            }
            size_t total = size_t(plen) + 6;
            if (recv.size() < total) {
                return;
            }
            string data = recv.substr(0, total);
            recv.erase(0, total);
            onTcpFrame(data);
        }
    }

    void onTcpFrame(string const& data) {
        if (!busy || data.size() < 8) {
            return;
        }
        if (be16(data.data()) != spec.transaction) {
            return;
        }
        ModbusResponse resp;
        try {
            resp = proto.parse(spec, frame, reinterpret_cast<uint8_t const*>(data.data()), data.size(), true);
        } catch (std::exception& e) {
            failCurrent(e.what());
            return;
        }
        completeResponse(resp);
    }

    void disconnect(string const& reason) {
        bool was = connected;
        connected = false;
        stopTimer(gapTimer);
        stopTimer(responseTimer);
        stopTimer(silenceTimer);
        if (serial) {
            serial->Close();
            serial.reset();
        }
        closeTcp();
        recv.clear();

        std::exception_ptr exc;
        Request failed;
        if (busy) {
            failed = std::move(current);
            current = Request{};
            busy = false;
            spec = {};
            frame.clear();
            exc = std::make_exception_ptr(Err("{}", describe(failed, reason.empty() ? "disconnected" : reason)));
        }
        if (was) {
            if (reason.empty()) {
                inst->Warn("modbus", "{}: disconnected", label);
            } else {
                inst->Warn("modbus", "{}: disconnected: {}", label, reason);
            }
            notify(false);
        } else if (!reason.empty()) {
            inst->Warn("modbus", "{}: connection failed: {}", label, reason);
        }
        if (started) {
            scheduleReconnect();
        }
        if (failed.cb) {
            failed.cb(DataUnit{}, exc);
        }
    }

    void close() {
        bool active = started || connected || busy || tcp || serial || dnsReq || addrs
            || gapTimer || reconnectTimer || responseTimer || silenceTimer;
        if (!active) {
            return;
        }
        started = false;
        connected = false;
        stopTimer(gapTimer);
        stopTimer(reconnectTimer);
        stopTimer(responseTimer);
        stopTimer(silenceTimer);
        if (dnsReq) {
            uv_cancel(reinterpret_cast<uv_req_t*>(dnsReq));
            dnsReq = nullptr;
        }
        if (addrs) {
            uv_freeaddrinfo(addrs);
            addrs = nullptr;
            nextAddr = nullptr;
        }
        if (serial) {
            serial->Close();
            serial.reset();
        }
        closeTcp();
        recv.clear();

        auto exc = std::make_exception_ptr(Err("device is closed"));
        Request failed;
        if (busy) {
            failed = std::move(current);
            current = Request{};
            busy = false;
            spec = {};
            frame.clear();
        }
        std::deque<Request> queued;
        queued.swap(reads);
        for (auto& r: writes) {
            queued.push_back(std::move(r));
        }
        writes.clear();
        if (failed.cb) {
            failed.cb(DataUnit{}, exc);
        }
        for (auto& r: queued) {
            if (r.cb) r.cb(DataUnit{}, exc);
        }
    }
};

MasterDevice::MasterDevice(Instance* inst, TcpDevice const& cfg) : impl(std::make_shared<Impl>()) {
    impl->inst = inst;
    impl->loop = inst->GetLoop();
    impl->config = static_cast<Device const&>(cfg);
    impl->isTcp = true;
    impl->host = cfg.host;
    impl->port = cfg.port;
    impl->label = fmt::format("Device({}/{})", fmt::format("{}:{}", cfg.host, cfg.port), cfg.name.value);
}

MasterDevice::MasterDevice(Instance* inst, RtuDevice const& cfg) : impl(std::make_shared<Impl>()) {
    impl->inst = inst;
    impl->loop = inst->GetLoop();
    impl->config = static_cast<Device const&>(cfg);
    impl->isTcp = false;
    impl->rtu = cfg;
    impl->label = fmt::format("Device({}/{})", cfg.port, cfg.name.value);
}

MasterDevice::~MasterDevice() {
    impl->close();
}

string const& MasterDevice::Label() const {
    return impl->label;
}

bool MasterDevice::IsConnected() const {
    return impl->connected;
}

MasterDevice::SubId MasterDevice::Subscribe(StateFn cb) {
    auto id = impl->nextSub++;
    impl->subscribe(id, std::move(cb));
    return id;
}

void MasterDevice::Unsubscribe(SubId id) {
    impl->unsubscribe(id);
}

void MasterDevice::Start() {
    impl->start();
}

void MasterDevice::Execute(Request req) {
    impl->execute(std::move(req));
}

void MasterDevice::Close() {
    impl->close();
}

struct SlaveDevice::Impl : std::enable_shared_from_this<SlaveDevice::Impl> {
    struct Conn {
        Impl* dev = nullptr;
        uv::Handle<uv_tcp_t, Conn>* h = nullptr;
        string buf;
        char rbuf[8192]{};
    };
    struct ConnWrite {
        uv_write_t req{};
        vector<uint8_t> data;
        uv_buf_t buf{};
        std::shared_ptr<Impl> impl;
        Conn* conn = nullptr;
    };

    Instance* inst = nullptr;
    Loop* loop = nullptr;
    Device config;
    string label;
    bool isTcp = false;
    string host;
    uint16_t port = 0;
    RtuDevice rtu{};

    uv::Handle<uv_tcp_t, Impl>* listener = nullptr;
    std::set<Conn*> conns;

    std::unique_ptr<SerialPort> serial;
    string recv;

    bool started = false;
    Loop::Id reconnectTimer = 0;
    Backoff backoff;
    Loop::Id silenceTimer = 0;
    Worker* claimer = nullptr;
    SlaveProto proto;
    WrittenFn onWritten;

    void stopTimer(Loop::Id& id) {
        if (id) {
            loop->StopTimer(id);
            id = 0;
        }
    }

    void claim(Worker* by) {
        if (claimer) {
            Raise("{}: already claimed by '{}' (created at {})",
                  label, claimer->_Name, claimer->_Origin);
        }
        claimer = by;
    }

    void unclaim(Worker* by) {
        if (claimer == by) {
            claimer = nullptr;
        }
    }

    void start() {
        if (started) {
            return;
        }
        started = true;
        doListen();
    }

    void scheduleReconnect() {
        if (reconnectTimer || !started) {
            return;
        }
        reconnectTimer = loop->StartTimer(backoff.Next(config.reconnect_timeout_ms.value), [self = shared_from_this()] {
            self->reconnectTimer = 0;
            self->doListen();
        });
    }

    void doListen() {
        if (!started || listener || serial) {
            return;
        }
        if (!isTcp) {
            try {
                serial = std::make_unique<SerialPort>(loop, serialOptions(rtu));
                serial->Start(
                    [self = shared_from_this()](char const* data, size_t len) {
                        self->onSerialBytes(data, len);
                    },
                    [self = shared_from_this()](string const& err) {
                        self->serialError(err);
                    });
            } catch (std::exception& e) {
                serial.reset();
                inst->Warn("modbus", "{}: could not start: {}", label, e.what());
                scheduleReconnect();
                return;
            }
            backoff.Reset();
            inst->Info("modbus", "{}: listening", label);
            return;
        }
        sockaddr_storage ss{};
        sockaddr_in a4{};
        sockaddr_in6 a6{};
        if (host.empty() || host == "0.0.0.0") {
            uv_ip4_addr("0.0.0.0", port, &a4);
            std::memcpy(&ss, &a4, sizeof(a4));
        } else if (uv_ip4_addr(host.c_str(), port, &a4) == 0) {
            std::memcpy(&ss, &a4, sizeof(a4));
        } else if (uv_ip6_addr(host.c_str(), port, &a6) == 0) {
            std::memcpy(&ss, &a6, sizeof(a6));
        } else {
            addrinfo hints{};
            hints.ai_flags = AI_PASSIVE;
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo* res = nullptr;
            auto portStr = std::to_string(port);
            int grc = getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res);
            if (grc != 0 || !res) {
                inst->Warn("modbus", "{}: could not start: {}", label, gai_strerror(grc));
                scheduleReconnect();
                return;
            }
            std::memcpy(&ss, res->ai_addr, res->ai_addrlen);
            uv_freeaddrinfo(res);
        }
        auto* lh = new uv::Handle<uv_tcp_t, Impl>(shared_from_this());
        int rc = uv_tcp_init(UvLoop(loop), lh->get());
        if (rc < 0) {
            delete lh;
            inst->Warn("modbus", "{}: could not start: {}", label, uv_strerror(rc));
            scheduleReconnect();
            return;
        }
        listener = lh;
        rc = uv_tcp_bind(lh->get(), reinterpret_cast<sockaddr*>(&ss), 0);
        if (rc < 0) {
            inst->Warn("modbus", "{}: could not start: {}", label, uv_strerror(rc));
            listener->Close();
            listener = nullptr;
            scheduleReconnect();
            return;
        }
        rc = uv_listen(reinterpret_cast<uv_stream_t*>(lh->get()), 128, &onConnection);
        if (rc < 0) {
            inst->Warn("modbus", "{}: could not start: {}", label, uv_strerror(rc));
            listener->Close();
            listener = nullptr;
            scheduleReconnect();
            return;
        }
        backoff.Reset();
        inst->Info("modbus", "{}: listening", label);
    }

    static void onConnection(uv_stream_t* server, int status) {
        auto* lh = uv::Handle<uv_tcp_t, Impl>::From(reinterpret_cast<uv_tcp_t*>(server));
        auto impl = lh->owner;
        if (impl->listener != lh) {
            return;
        }
        if (status < 0) {
            impl->inst->Warn("modbus", "{}: accept error: {}", impl->label, uv_strerror(status));
            return;
        }
        auto conn = std::make_shared<Conn>();
        conn->dev = impl.get();
        conn->h = new uv::Handle<uv_tcp_t, Conn>(conn);
        int rc = uv_tcp_init(UvLoop(impl->loop), conn->h->get());
        if (rc < 0) {
            delete conn->h;
            conn->h = nullptr;
            impl->inst->Warn("modbus", "{}: accept error: {}", impl->label, uv_strerror(rc));
            return;
        }
        rc = uv_accept(server, reinterpret_cast<uv_stream_t*>(conn->h->get()));
        if (rc < 0) {
            conn->h->Close();
            conn->h = nullptr;
            return;
        }
        uv_tcp_nodelay(conn->h->get(), 1);
        impl->conns.insert(conn.get());
        rc = uv_read_start(reinterpret_cast<uv_stream_t*>(conn->h->get()), &onConnAlloc, &onConnRead);
        if (rc < 0) {
            impl->dropConn(conn.get());
        }
    }

    static void onConnAlloc(uv_handle_t* h, size_t, uv_buf_t* buf) {
        auto* handle = uv::Handle<uv_tcp_t, Conn>::From(reinterpret_cast<uv_tcp_t*>(h));
        auto conn = handle->owner;
        buf->base = conn->rbuf;
        buf->len = sizeof(conn->rbuf);
    }

    static void onConnRead(uv_stream_t* stream, ssize_t nread, uv_buf_t const* buf) {
        auto* h = uv::Handle<uv_tcp_t, Conn>::From(reinterpret_cast<uv_tcp_t*>(stream));
        auto conn = h->owner;
        auto* dev = conn->dev;
        if (!dev || conn->h != h) {
            return;
        }
        if (nread > 0) {
            conn->buf.append(buf->base, size_t(nread));
            try {
                dev->onConnBytes(conn.get());
            } catch (std::exception& e) {
                dev->inst->Warn("modbus", "{}: {}", dev->label, e.what());
                dev->dropConn(conn.get());
            }
            return;
        }
        if (nread == 0) {
            return;
        }
        dev->dropConn(conn.get());
    }

    static void onConnWrite(uv_write_t* req, int status) {
        auto* w = static_cast<ConnWrite*>(req->data);
        auto impl = std::move(w->impl);
        Conn* conn = w->conn;
        delete w;
        if (status < 0 && impl->conns.count(conn)) {
            impl->dropConn(conn);
        }
    }

    void dropConn(Conn* conn) {
        if (!conns.erase(conn)) {
            return;
        }
        conn->dev = nullptr;
        conn->buf.clear();
        if (conn->h) {
            conn->h->Close();
            conn->h = nullptr;
        }
    }

    void sendConn(Conn* conn, vector<uint8_t> data) {
        if (!conn->h) {
            return;
        }
        auto* w = new ConnWrite;
        w->impl = shared_from_this();
        w->conn = conn;
        w->data = std::move(data);
        w->buf = uv_buf_init(reinterpret_cast<char*>(w->data.data()), unsigned(w->data.size()));
        w->req.data = w;
        int rc = uv_write(&w->req, reinterpret_cast<uv_stream_t*>(conn->h->get()), &w->buf, 1, &onConnWrite);
        if (rc < 0) {
            delete w;
            dropConn(conn);
        }
    }

    void notifyWritten() {
        if (!proto.lastWritten.valid) {
            return;
        }
        auto w = proto.lastWritten;
        proto.lastWritten = {};
        if (onWritten) {
            onWritten(w.bank, w.address, w.count);
        }
    }

    void onConnBytes(Conn* conn) {
        for (;;) {
            if (!conn->dev) {
                return;
            }
            if (conn->buf.size() < 6) {
                return;
            }
            uint16_t plen = be16(conn->buf.data() + 4);
            if (plen < 2 || plen > 254) {
                dropConn(conn);
                return;
            }
            size_t total = size_t(plen) + 6;
            if (conn->buf.size() < total) {
                return;
            }
            string data = conn->buf.substr(0, total);
            conn->buf.erase(0, total);
            auto resp = proto.handleTcp(reinterpret_cast<uint8_t const*>(data.data()), data.size());
            notifyWritten();
            if (!conn->dev) {
                return;
            }
            if (!resp.empty()) {
                sendConn(conn, std::move(resp));
            }
        }
    }

    void serialError(string const& msg) {
        inst->Warn("modbus", "{}: {}", label, msg);
        stopTimer(silenceTimer);
        if (serial) {
            serial->Close();
            serial.reset();
        }
        recv.clear();
        scheduleReconnect();
    }

    void onSerialBytes(char const* data, size_t len) {
        recv.append(data, len);
        stopTimer(silenceTimer);
        silenceTimer = loop->StartTimer(config.frame_gap, [self = shared_from_this()] {
            self->silenceTimer = 0;
            self->onRtuFrame();
        });
    }

    void onRtuFrame() {
        if (recv.empty()) {
            return;
        }
        string data = std::move(recv);
        recv.clear();
        auto resp = proto.handleRtu(reinterpret_cast<uint8_t const*>(data.data()), data.size());
        notifyWritten();
        if (!serial || resp.empty()) {
            return;
        }
        serial->Write(std::move(resp));
    }

    void close() {
        bool active = started || listener || !conns.empty() || serial || reconnectTimer || silenceTimer;
        if (!active) {
            return;
        }
        started = false;
        stopTimer(reconnectTimer);
        stopTimer(silenceTimer);
        if (listener) {
            listener->Close();
            listener = nullptr;
        }
        auto copy = conns;
        conns.clear();
        for (auto* c: copy) {
            c->dev = nullptr;
            c->buf.clear();
            if (c->h) {
                c->h->Close();
                c->h = nullptr;
            }
        }
        if (serial) {
            serial->Close();
            serial.reset();
        }
        recv.clear();
    }
};

SlaveDevice::SlaveDevice(Instance* inst, TcpDevice const& cfg) : impl(std::make_shared<Impl>()) {
    impl->inst = inst;
    impl->loop = inst->GetLoop();
    impl->config = static_cast<Device const&>(cfg);
    impl->isTcp = true;
    impl->host = cfg.host;
    impl->port = cfg.port;
    impl->label = fmt::format("SlaveDevice({}/{})", fmt::format("{}:{}", cfg.host, cfg.port), cfg.name.value);
}

SlaveDevice::SlaveDevice(Instance* inst, RtuDevice const& cfg) : impl(std::make_shared<Impl>()) {
    impl->inst = inst;
    impl->loop = inst->GetLoop();
    impl->config = static_cast<Device const&>(cfg);
    impl->isTcp = false;
    impl->rtu = cfg;
    impl->label = fmt::format("SlaveDevice({}/{})", cfg.port, cfg.name.value);
}

SlaveDevice::~SlaveDevice() {
    impl->close();
}

string const& SlaveDevice::Label() const {
    return impl->label;
}

void SlaveDevice::Start() {
    impl->start();
}

void SlaveDevice::Close() {
    impl->close();
}

void SlaveDevice::Claim(Worker* by) {
    impl->claim(by);
}

void SlaveDevice::Unclaim(Worker* by) {
    impl->unclaim(by);
}

void SlaveDevice::SetAddress(uint16_t address) {
    impl->proto.setAddress(uint8_t(address));
}

void SlaveDevice::DefineBank(RegisterType bank, uint16_t base, uint16_t count) {
    impl->proto.defineBank(bank, base, count);
}

bool SlaveDevice::SetData(RegisterType bank, uint16_t address, vector<uint16_t> const& words) {
    return impl->proto.setData(bank, address, words);
}

uint16_t SlaveDevice::GetData(RegisterType bank, uint16_t address) const {
    return impl->proto.getData(bank, address);
}

void SlaveDevice::SetOnWritten(WrittenFn cb) {
    impl->onWritten = std::move(cb);
}

static constexpr char MasterDeviceMeta[] = "radapter.modbus.MasterDevice";
static constexpr char SlaveDeviceMeta[] = "radapter.modbus.SlaveDevice";

Value PushDevice(lua_State* L, std::shared_ptr<MasterDevice> dev) {
    LuaUserData ud;
    return ud.Create(L, MasterDeviceMeta, std::move(dev));
}

Value PushDevice(lua_State* L, std::shared_ptr<SlaveDevice> dev) {
    LuaUserData ud;
    return ud.Create(L, SlaveDeviceMeta, std::move(dev));
}

template<typename T>
static std::shared_ptr<T> deviceFromValue(Value const& conf, char const* meta, TraceFrame const& frame) {
    if (!conf.IsValid() || conf.GetType() != Value::Type::UserData) {
        Raise("{}: expected a modbus device, got {}", frame, TypeNameOf(conf));
    }
    auto* L = conf.Lua();
    if (!lua_checkstack(L, 1)) {
        Raise("{}: no Lua stack space", frame);
    }
    conf.Push(L);
    auto* p = static_cast<std::shared_ptr<T>*>(luaL_testudata(L, -1, meta));
    lua_pop(L, 1);
    if (!p || !*p) {
        Raise("{}: expected a modbus device, got another userdata", frame);
    }
    return *p;
}

void Parse(std::shared_ptr<MasterDevice>& out, Value const& conf, TraceFrame const& frame) {
    out = deviceFromValue<MasterDevice>(conf, MasterDeviceMeta, frame);
}

void Parse(std::shared_ptr<SlaveDevice>& out, Value const& conf, TraceFrame const& frame) {
    out = deviceFromValue<SlaveDevice>(conf, SlaveDeviceMeta, frame);
}

void Dump(std::shared_ptr<MasterDevice> const& in, Value& out) {
    if (!in) {
        out = Value(out.Lua());
        return;
    }
    out = PushDevice(out.Lua(), in);
}

void Dump(std::shared_ptr<SlaveDevice> const& in, Value& out) {
    if (!in) {
        out = Value(out.Lua());
        return;
    }
    out = PushDevice(out.Lua(), in);
}

void PopulateSchema(std::shared_ptr<MasterDevice>&, Value& schema) {
    schema = Value::From(schema.Lua(), "radapter::modbus::MasterDevice");
}

void PopulateSchema(std::shared_ptr<SlaveDevice>&, Value& schema) {
    schema = Value::From(schema.Lua(), "radapter::modbus::SlaveDevice");
}

}
