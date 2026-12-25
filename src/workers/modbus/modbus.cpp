#include "modbus_device.hpp"
#include "builtin.hpp"
#include "radapter/loop.hpp"
#include <unordered_map>

namespace radapter::modbus
{

class Master : public Worker
{
    MasterConfig config;
    std::shared_ptr<MasterDevice> device;
    PreparedReads reads;
    PreparedWrites writable;
    struct InFlight {
        DataUnit unit;
        unsigned retriesLeft{};
    };
    std::unordered_map<string, InFlight> inFlight;
    map<string, optional<RegValue>> currentState;
    Loop* loop = nullptr;
    Loop::Id pollTimer = 0;
    bool connected = false;
    MasterDevice::SubId stateSub = 0;
    std::shared_ptr<int> alive = std::make_shared<int>(0);

public:
    Master(MasterConfig conf, Instance* parent) :
        Worker(parent,
               EnsureName(conf, fmt::format("{}/slave:{}", conf.device->Label(), conf.slave_id)),
               "modbus")
    {
        config = std::move(conf);
        device = config.device;
        loop = _Inst->GetLoop();
        validateRegisters(config.registers);
        if (config.queries) {
            reads = prepareManualReads(config.registers, *config.queries);
        } else {
            reads = prepareReads(config.registers);
        }
        writable = prepareWrites(config.registers);
        if (TagsEnabled()) {
            vector<string> fields;
            for (auto& merged : reads)
                for (auto& reg : merged.regs)
                    fields.push_back(reg.key);
            AdvertiseFields(fields);
        }
        stateSub = device->Subscribe([this, weak = std::weak_ptr<int>(alive)](bool state) {
            if (!weak.lock()) {
                return;
            }
            onConnectionState(state);
        });
        device->Start();
        loop->Post([this, weak = std::weak_ptr<int>(alive)] {
            if (!weak.lock()) {
                return;
            }
            onConnectionState(device->IsConnected());
        });
    }

    ~Master() override {
        cleanup();
    }

    void Destroy() override {
        cleanup();
        Worker::Destroy();
    }

    void cleanup() {
        alive.reset();
        stopPolling();
        if (device && stateSub) {
            device->Unsubscribe(stateSub);
            stateSub = 0;
        }
    }

    void onConnectionState(bool state) {
        if (state == connected) {
            return;
        }
        connected = state;
        if (state) {
            startPolling();
            emit SendEvent(connectionEvent("ConnectedState"));
        } else {
            stopPolling();
            emit SendEvent(connectionEvent("UnconnectedState"));
        }
    }

    Value connectionEvent(string_view state) const {
        auto* L = _Inst->_L;
        auto event = Value::Map(L);
        event.Set("state", Value::From(L, state));
        return event;
    }

    void startPolling() {
        if (pollTimer) {
            return;
        }
        pollTimer = loop->StartTimer(config.poll_rate, [this, weak = std::weak_ptr<int>(alive)] {
            if (!weak.lock()) {
                return;
            }
            poll();
        }, true);
    }

    void stopPolling() {
        if (pollTimer) {
            loop->StopTimer(pollTimer);
            pollTimer = 0;
        }
    }

    void poll() {
        for (auto& merged: reads) {
            Request req;
            req.slave_id = config.slave_id;
            req.timeout = config.response_time;
            req.unit = merged.unit;
            req.cb = [this, weak = std::weak_ptr<int>(alive), src = &merged](
                DataUnit result, std::exception_ptr except) {
                if (!weak.lock()) {
                    return;
                }
                if (except) {
                    try {
                        std::rethrow_exception(except);
                    } catch (std::exception& e) {
                        Error("Error reading: {}", e.what());
                        return;
                    }
                }
                parsePoll(*src, result);
            };
            device->Execute(std::move(req));
        }
    }

    void parsePoll(MergedRead const& read, DataUnit const& resp) {
        uint16_t data[2];
        FlatValue diff;
        auto* L = _Inst->_L;
        for (auto& reg: read.regs) {
            data[0] = resp.value(uint16_t(reg.index - int(resp.start)));
            data[1] = 0;
            if (reg.sizeOf == 4) {
                data[1] = resp.value(uint16_t(reg.index + 1 - int(resp.start)));
            }
            auto value = decodeRegister(reg, data);
            auto& current = currentState[reg.key];
            if (!current || *current != value) {
                current = value;
                diff.push_back({reg.key, value.toLua(L)});
            }
        }
        if (!diff.empty()) {
            Value unflat;
            Unflatten(unflat, diff);
            emit SendMsg(unflat);
        }
    }

    void OnMsg(Value const& raw) override {
        FlatValue flat;
        Flatten(flat, raw);
        for (auto& [k, v]: flat) {
            if (!v.IsValid() || v.IsNil()) continue;
            auto it = writable.find(k);
            if (it == writable.end()) continue;
            auto& reg = it->second;
            if (reg.validator) {
                try {
                    auto res = Await(reg.validator->Call({}));
                    if (!(res.IsBool() && res.get<bool>())) {
                        Debug("Writing {} with => {} failed validation", k, valueRepr(v));
                        continue;
                    }
                } catch (std::exception& e) {
                    Warn("Error calling validator for {}: {}", k, e.what());
                    continue;
                }
            }
            vector<uint16_t> words;
            if (!encodeRegister(reg, v, words)) {
                Warn("could not encode '{}' <= {}", k, valueRepr(v));
                continue;
            }
            DataUnit unit;
            unit.type = reg.mbType;
            unit.start = uint16_t(reg.index);
            unit.values = words;
            inFlight[k] = InFlight{unit, config.write_retries};
            write(unit, &reg, v);
        }
    }

    void write(DataUnit unit, PreparedWriteRegister const* reg, Value v) {
        Request req;
        req.slave_id = config.slave_id;
        req.write = true;
        req.timeout = config.response_time;
        req.unit = unit;
        req.cb = [this, weak = std::weak_ptr<int>(alive), reg, v = reg->writeOnly ? v : Value{}](
            DataUnit, std::exception_ptr except) mutable {
            if (!weak.lock()) {
                return;
            }
            if (except) {
                try {
                    std::rethrow_exception(except);
                } catch (std::exception& e) {
                    Warn("error writing '{}': {}", reg->key, e.what());
                    retry(reg, std::move(v));
                }
            } else {
                ok(reg, std::move(v));
            }
        };
        device->Execute(std::move(req));
    }

    void retry(PreparedWriteRegister const* reg, Value v) {
        Info("retrying '{}'", reg->key);
        auto it = inFlight.find(reg->key);
        if (it == inFlight.end()) {
            Error("inflight record for '{}' lost", reg->key);
            return;
        }
        if (it->second.retriesLeft == 0) {
            Error("could not write '{}' for {} times", reg->key, config.write_retries.value);
            return;
        }
        it->second.retriesLeft--;
        write(it->second.unit, reg, std::move(v));
    }

    void ok(PreparedWriteRegister const* reg, Value v) {
        if (reg->writeOnly) {
            FlatValue diff{{reg->key, v}};
            Value unflat;
            Unflatten(unflat, diff);
            emit SendMsg(unflat);
        }
        inFlight.erase(reg->key);
    }
};

}

template<typename Device, typename T>
static radapter::Value makeDevice(radapter::Instance* inst, radapter::vector<radapter::Value> const& args) {
    using namespace radapter;
    if (args.empty()) Raise("device config expected");
    T dev;
    Parse(dev, args[0]);
    return modbus::PushDevice(inst->_L, std::make_shared<Device>(inst, dev));
}

void radapter::builtin::workers::modbus(Instance* inst) {
    inst->RegisterFunc("TcpModbusDevice", makeDevice<modbus::MasterDevice, modbus::TcpDevice>);
    inst->RegisterSchema("TcpModbusDevice", SchemaFor<modbus::TcpDevice>);

    inst->RegisterFunc("RtuModbusDevice", makeDevice<modbus::MasterDevice, modbus::RtuDevice>);
    inst->RegisterSchema("RtuModbusDevice", SchemaFor<modbus::RtuDevice>);

    inst->RegisterFunc("TcpModbusServer", makeDevice<modbus::SlaveDevice, modbus::TcpDevice>);
    inst->RegisterSchema("TcpModbusServer", SchemaFor<modbus::TcpDevice>);

    inst->RegisterFunc("RtuModbusServer", makeDevice<modbus::SlaveDevice, modbus::RtuDevice>);
    inst->RegisterSchema("RtuModbusServer", SchemaFor<modbus::RtuDevice>);

    inst->RegisterWorker<modbus::Master>("ModbusMaster");
    inst->RegisterSchema("ModbusMaster", SchemaFor<modbus::MasterConfig>);

    modbus::RegisterSlave(inst);
}
