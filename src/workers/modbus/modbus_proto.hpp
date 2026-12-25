#pragma once
#include "modbus_settings.hpp"

#define LIGHTMODBUS_FULL
#define LIGHTMODBUS_DEBUG
#include <lightmodbus/lightmodbus.h>

namespace radapter::modbus {

struct QuerySpec {
    bool write = false;
    RegisterType bank = holding;
    uint16_t index = 0;
    uint16_t count = 0;
    vector<uint16_t> words;
    uint8_t slave = 0;
    uint16_t transaction = 0;
};

struct ModbusResponse {
    vector<uint16_t> values;
    string exception;
    string error;

    bool ok() const { return exception.empty() && error.empty(); }
};

class MasterProto {
public:
    MasterProto();
    ~MasterProto();
    MasterProto(MasterProto const&) = delete;
    MasterProto& operator=(MasterProto const&) = delete;

    vector<uint8_t> build(QuerySpec const& query, bool tcp);
    ModbusResponse parse(QuerySpec const& query, vector<uint8_t> const& request,
                         uint8_t const* response, size_t length, bool tcp);

private:
    ModbusMaster mb{};
};

class SlaveProto {
public:
    SlaveProto();
    ~SlaveProto();
    SlaveProto(SlaveProto const&) = delete;
    SlaveProto& operator=(SlaveProto const&) = delete;

    void setAddress(uint8_t address) { this->address = address; }
    void defineBank(RegisterType bank, uint16_t base, uint16_t count);
    bool setData(RegisterType bank, uint16_t address, vector<uint16_t> const& words);
    uint16_t getData(RegisterType bank, uint16_t address) const;

    struct Written {
        bool valid = false;
        RegisterType bank = holding;
        uint16_t address = 0;
        uint16_t count = 0;
    };

    vector<uint8_t> handleTcp(uint8_t const* frame, size_t length);
    vector<uint8_t> handleRtu(uint8_t const* frame, size_t length);
    Written lastWritten;

private:
    struct Bank {
        bool defined = false;
        uint16_t base = 0;
        vector<uint16_t> words;
    };

    Bank* bankOf(RegisterType bank);
    Bank const* bankOf(RegisterType bank) const;
    Bank* bankOf(ModbusDataType type);
    void detectWritten(uint8_t const* pdu, size_t pduLength);
    static ModbusError registerCb(ModbusSlave const* slave, ModbusRegisterCallbackArgs const* args,
                                  ModbusRegisterCallbackResult* out);

    ModbusSlave mb{};
    uint8_t address = 0;
    Bank banks[4]{};
};

}
