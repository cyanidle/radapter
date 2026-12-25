#include "modbus_device.hpp"
#include "builtin.hpp"

namespace radapter::modbus
{

struct SlaveConfig : WorkerConfig {
    std::shared_ptr<SlaveDevice> device;
};
DESCRIBE("modbus::SlaveConfig", SlaveConfig, void) {
    PARENT(WorkerConfig);
    MEMBER("device", &_::device);
}

class Slave : public Worker
{
    SlaveConfig config;
    std::shared_ptr<SlaveDevice> device;
    PreparedWrites all;
    vector<PreparedRegister> sortedHolding, sortedCoils, sortedDI, sortedInput;
    map<string, optional<RegValue>> currentState;
    std::shared_ptr<int> alive = std::make_shared<int>(0);

public:
    Slave(SlaveConfig conf, Instance* parent) :
        Worker(parent,
               EnsureName(conf, fmt::format("{}/slave:{}", conf.device->Label(), conf.slave_id)),
               "modbus")
    {
        config = std::move(conf);
        device = config.device;
        device->Claim(this);
        validateRegisters(config.registers);
        all = prepareWrites(config.registers, true);
        sortedHolding = prepareReadableSorted(config.registers.holding, true);
        sortedCoils = prepareReadableSorted(config.registers.coils, true);
        sortedDI = prepareReadableSorted(config.registers.di, true);
        sortedInput = prepareReadableSorted(config.registers.input, true);

        device->SetAddress(uint16_t(config.slave_id));
        auto addRange = [&](vector<PreparedRegister> const& regs, RegisterType bank) {
            if (regs.empty()) {
                return;
            }
            auto lo = regs.front().index;
            auto hi = regs.back().index + regs.back().sizeOf / 2;
            device->DefineBank(bank, uint16_t(lo), uint16_t(hi - lo));
        };
        addRange(sortedHolding, holding);
        addRange(sortedCoils, coil);
        addRange(sortedDI, di);
        addRange(sortedInput, input);

        device->SetOnWritten(
            [this, weak = std::weak_ptr<int>(alive)](RegisterType type, uint16_t address, uint16_t size) {
                if (!weak.lock()) {
                    return;
                }
                onDataWritten(type, address, size);
            });
        device->Start();

        if (TagsEnabled()) {
            vector<string> fields;
            auto addFields = [&](vector<PreparedRegister> const& regs) {
                for (auto& r : regs) fields.push_back(r.key);
            };
            addFields(sortedHolding);
            addFields(sortedCoils);
            addFields(sortedDI);
            addFields(sortedInput);
            AdvertiseFields(fields);
        }
    }

    ~Slave() override {
        cleanup();
    }

    void Destroy() override {
        cleanup();
        Worker::Destroy();
    }

    void cleanup() {
        alive.reset();
        if (device) {
            device->SetOnWritten({});
            device->Unclaim(this);
            device->Close();
        }
    }

    vector<PreparedRegister>* sortedFor(RegisterType type) {
        switch (type) {
        case holding: return &sortedHolding;
        case coil: return &sortedCoils;
        case di: return &sortedDI;
        case input: return &sortedInput;
        }
        return nullptr;
    }

    void onDataWritten(RegisterType type, uint16_t address, uint16_t size) {
        auto* sorted = sortedFor(type);
        if (!sorted) {
            return;
        }
        FlatValue diff;
        auto* L = _Inst->_L;
        uint16_t data[2];
        for (auto& reg: *sorted) {
            if (reg.index + reg.sizeOf / 2 <= int(address)) continue;
            if (reg.index >= int(address) + int(size)) break;
            data[0] = device->GetData(type, uint16_t(reg.index));
            data[1] = 0;
            if (reg.sizeOf == 4) {
                data[1] = device->GetData(type, uint16_t(reg.index + 1));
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
            auto it = all.find(k);
            if (it == all.end()) continue;
            auto& reg = it->second;
            vector<uint16_t> words;
            if (!encodeRegister(reg, v, words)) {
                Warn("could not encode '{}' <= {}", k, valueRepr(v));
                continue;
            }
            if (!device->SetData(reg.mbType, uint16_t(reg.index), words)) {
                Warn("could not set '{}': address out of range", k);
            } else {
                currentState[k] = decodeWords(reg, words);
            }
        }
    }
};

void RegisterSlave(Instance* inst) {
    inst->RegisterWorker<Slave>("ModbusSlave");
    inst->RegisterSchema("ModbusSlave", SchemaFor<SlaveConfig>);
}

}
