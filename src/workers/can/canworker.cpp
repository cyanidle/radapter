#include <radapter/radapter.hpp>
#include <radapter/logs.hpp>
#include <builtin.hpp>

#include "can_backend.hpp"

namespace radapter::can
{

static int payloadByte(Value const& value)
{
    if (!value.IsNumber()) {
        Raise("CAN payload byte must be an integer in 0-255, got a {}", value.TypeName());
    }
    auto num = value.get<int>();
    if (num < 0 || num > 0xff) {
        Raise("CAN payload byte must be an integer in 0-255, got {}", num);
    }
    return num;
}

static vector<uint8_t> payloadBytes(Value const& value)
{
    if (!value.IsValid() || value.IsNil()) {
        return {};
    }
    if (value.IsMap()) {
        auto fields = value.Fields();
        if (fields.empty()) {
            return {};
        }
        vector<string> keys;
        for (auto const& entry: fields) keys.push_back(entry.first);
        Raise("CAN payload must be a string, bytes, a byte value (0-255) or an array of byte values, got a map with keys [{}]",
            fmt::join(keys, ", "));
    }
    if (value.IsBytes()) {
        auto b = value.get<Bytes>();
        return vector<uint8_t>(b.data(), b.data() + b.size());
    }
    if (value.IsString()) {
        auto s = value.get<string_view>();
        return vector<uint8_t>(s.begin(), s.end());
    }
    if (value.IsList()) {
        vector<uint8_t> bytes;
        for (auto const& item: value.Items()) {
            bytes.push_back(static_cast<uint8_t>(payloadByte(item)));
        }
        return bytes;
    }
    if (value.IsNumber()) {
        return vector<uint8_t>{static_cast<uint8_t>(payloadByte(value))};
    }
    Raise("CAN payload must be a string, bytes, a byte value (0-255) or an array of byte values, got a {}",
        value.TypeName());
}

static uint32_t parseFrameId(Value const& value, bool& ok)
{
    ok = false;
    if (value.IsString()) {
        auto s = value.get<string_view>();
        if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            s.remove_prefix(2);
        }
        if (s.empty()) {
            return 0;
        }
        uint64_t id = 0;
        for (char c: s) {
            unsigned d = 0;
            if (c >= '0' && c <= '9') d = unsigned(c - '0');
            else if (c >= 'a' && c <= 'f') d = unsigned(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = unsigned(c - 'A' + 10);
            else return 0;
            id = (id << 4) | d;
            if (id > 0xFFFFFFFFull) {
                return 0;
            }
        }
        ok = true;
        return uint32_t(id);
    }
    if (value.IsNumber()) {
        ok = true;
        return value.get<uint32_t>();
    }
    return 0;
}

class CanWorker final : public ICanWorker
{
    Q_OBJECT

    CanConfig config;
    std::shared_ptr<CanBackend> bus;
public:
    CanWorker(CanConfig conf, radapter::Instance* inst) :
        ICanWorker(inst, EnsureName(conf, fmt::format("{}:{}", conf.plugin, conf.device)), "can")
    {
        config = std::move(conf);
        bus = OpenCanBackend(config, _Inst->GetLoop(), _Inst);
        bus->SetOnFrame([this](BusFrame const& frame) {
            onFrame(frame);
        });
        bus->SetOnError([this](string const& err) {
            onError(err);
        });
        emitState("ConnectedState");
    }

    ~CanWorker() override {
        closeBus();
    }

    void Destroy() override {
        closeBus();
        ICanWorker::Destroy();
    }

    bool CanFd() const override {
        return bus && bus->CanFd();
    }

    void SendFrame(BusFrame const& frame) override {
        if (!bus) {
            Raise("CAN device is closed");
        }
        bus->Send(frame);
    }

    void SetFilters(vector<FilterSpec> const& filters) override {
        if (bus) {
            bus->SetFilters(filters);
        }
    }

    vector<FilterSpec> const& Filters() const override {
        static const vector<FilterSpec> none;
        return bus ? bus->Filters() : none;
    }

    void OnMsg(Value const& _msg) override {
        CanFrame msg;
        Parse(msg, _msg);
        if (msg.bitrate_switch && !msg.can_fd) {
            Raise("CAN bitrate_switch requires can_fd on the same frame");
        }
        if (msg.can_fd && !CanFd()) {
            Raise("CAN FD frames require the worker to be opened with can_fd = true");
        }
        BusFrame frame;
        bool ok = false;
        uint32_t id = parseFrameId(msg.frame_id, ok);
        if (!ok) {
            Raise("frame_id should be a string (hex base16) or number");
        }
        uint32_t maxId = msg.extended_id.value ? 0x1FFFFFFFu : 0x7FFu;
        if (id > maxId) {
            Raise("frame_id 0x{:x} does not fit a {} frame (max 0x{:x})",
                id, msg.extended_id.value ? "extended" : "standard", maxId);
        }
        frame.payload = payloadBytes(msg.payload);
        size_t maxPayload = msg.can_fd.value ? 64u : 8u;
        if (frame.payload.size() > maxPayload) {
            Raise("CAN payload is too large: {} bytes ({} frame max {})",
                frame.payload.size(), msg.can_fd.value ? "FD" : "classic", maxPayload);
        }
        switch (msg.frame_type.value) {
        case CanRxFrameType::data:
            frame.type = CanRxFrameType::data;
            break;
        case CanRxFrameType::request:
            frame.type = CanRxFrameType::request;
            break;
        default: {
            Value name{_Inst->_L};
            Dump(msg.frame_type.value, name);
            Raise("CAN frame_type '{}' cannot be sent: only 'data' and 'request' frames are writable",
                name.get<string>());
        }
        }
        frame.id = id;
        frame.extended = msg.extended_id.value;
        frame.fd = msg.can_fd.value;
        frame.brs = msg.bitrate_switch.value;
        SendFrame(frame);
        emit SendEventField("written", Value::From(_Inst->_L, int64_t(1)));
        emit SendEventField("flushed", Value::From(_Inst->_L, true));
    }
private:
    void closeBus() {
        if (!bus) {
            return;
        }
        auto b = std::move(bus);
        b->Close();
        emitState("UnconnectedState");
    }

    void emitState(string_view state) {
        Info("State changed: {}", state);
        emit SendEventField("state", Value::From(_Inst->_L, state));
    }

    void onError(string const& err) {
        Error("Error: {}", err);
        emit SendEventField("error", Value::From(_Inst->_L, err));
    }

    void onFrame(BusFrame const& frame) {
        emit gotFrame(frame);
        auto* L = _Inst->_L;
        auto msg = Value::Map(L);
        msg.Set("extended_id", Value::From(L, frame.extended));
        msg.Set("can_fd", Value::From(L, frame.fd));
        msg.Set("bitrate_switch", Value::From(L, frame.brs));
        Value frame_type{L};
        Dump(frame.type, frame_type);
        msg.Set("frame_type", frame_type);
        msg.Set("frame_id", Value::From(L, uint32_t(frame.id)));
        auto payload = frame.payload.empty() ? Bytes() : Bytes(frame.payload.data(), frame.payload.size());
        msg.Set("payload", Value::From(L, payload));
        emit SendMsg(msg);
    }
};

}

namespace radapter::builtin {


void workers::can(Instance* inst)
{
    inst->RegisterWorker<can::CanWorker>("CAN");
    inst->RegisterSchema<can::CanConfig>("CAN");
}

}


#include "canworker.moc"
