#include "modbus_proto.hpp"

namespace radapter::modbus {

namespace {

struct ParseCtx {
    uint16_t base = 0;
    vector<uint16_t>* values = nullptr;
    bool exception = false;
    uint8_t code = 0;
};

ModbusError masterDataCb(ModbusMaster const* master, ModbusDataCallbackArgs const* args) {
    auto* ctx = static_cast<ParseCtx*>(modbusMasterGetUserPointer(master));
    if (args->index >= ctx->base && size_t(args->index - ctx->base) < ctx->values->size()) {
        (*ctx->values)[args->index - ctx->base] = args->value;
    }
    return MODBUS_OK;
}

ModbusError masterExceptionCb(ModbusMaster const* master, uint8_t, uint8_t, ModbusExceptionCode code) {
    auto* ctx = static_cast<ParseCtx*>(modbusMasterGetUserPointer(master));
    ctx->exception = true;
    ctx->code = uint8_t(code);
    return MODBUS_OK;
}

string describeError(ModbusErrorInfo err) {
    return fmt::format("{}: {}", modbusErrorSourceStr(modbusGetErrorSource(err)),
                       modbusErrorStr(modbusGetErrorCode(err)));
}

int bankIndex(RegisterType bank) {
    switch (bank) {
    case holding: return 0;
    case coil: return 1;
    case di: return 2;
    case input: return 3;
    }
    return -1;
}

} // namespace

MasterProto::MasterProto() {
    auto err = modbusMasterInit(&mb, masterDataCb, masterExceptionCb, modbusDefaultAllocator,
                                modbusMasterDefaultFunctions, modbusMasterDefaultFunctionCount);
    if (!modbusIsOk(err)) {
        Raise("modbusMasterInit failed: {}", describeError(err));
    }
}

MasterProto::~MasterProto() {
    modbusMasterDestroy(&mb);
}

vector<uint8_t> MasterProto::build(QuerySpec const& q, bool tcp) {
    ModbusErrorInfo err{MODBUS_ERROR_SOURCE_GENERAL, MODBUS_OK};
    auto s = q.slave;
    if (!q.write) {
        switch (q.bank) {
        case coil:
            err = tcp ? modbusBuildRequest01TCP(&mb, q.transaction, s, q.index, q.count)
                      : modbusBuildRequest01RTU(&mb, s, q.index, q.count);
            break;
        case di:
            err = tcp ? modbusBuildRequest02TCP(&mb, q.transaction, s, q.index, q.count)
                      : modbusBuildRequest02RTU(&mb, s, q.index, q.count);
            break;
        case holding:
            err = tcp ? modbusBuildRequest03TCP(&mb, q.transaction, s, q.index, q.count)
                      : modbusBuildRequest03RTU(&mb, s, q.index, q.count);
            break;
        case input:
            err = tcp ? modbusBuildRequest04TCP(&mb, q.transaction, s, q.index, q.count)
                      : modbusBuildRequest04RTU(&mb, s, q.index, q.count);
            break;
        }
    } else if (q.bank == coil) {
        if (q.words.size() == 1) {
            err = tcp ? modbusBuildRequest05TCP(&mb, q.transaction, s, q.index, q.words[0])
                      : modbusBuildRequest05RTU(&mb, s, q.index, q.words[0]);
        } else {
            vector<uint8_t> bits(modbusBitsToBytes(uint16_t(q.words.size())), 0);
            for (size_t i = 0; i < q.words.size(); ++i) {
                modbusMaskWrite(bits.data(), uint16_t(i), q.words[i] != 0);
            }
            auto count = uint16_t(q.words.size());
            err = tcp ? modbusBuildRequest15TCP(&mb, q.transaction, s, q.index, count, bits.data())
                      : modbusBuildRequest15RTU(&mb, s, q.index, count, bits.data());
        }
    } else {
        if (q.words.size() == 1) {
            err = tcp ? modbusBuildRequest06TCP(&mb, q.transaction, s, q.index, q.words[0])
                      : modbusBuildRequest06RTU(&mb, s, q.index, q.words[0]);
        } else {
            auto count = uint16_t(q.words.size());
            err = tcp ? modbusBuildRequest16TCP(&mb, q.transaction, s, q.index, count, q.words.data())
                      : modbusBuildRequest16RTU(&mb, s, q.index, count, q.words.data());
        }
    }
    if (!modbusIsOk(err)) {
        Raise("Could not build modbus request: {}", describeError(err));
    }
    auto* data = modbusMasterGetRequest(&mb);
    auto length = modbusMasterGetRequestLength(&mb);
    return vector<uint8_t>(data, data + length);
}

ModbusResponse MasterProto::parse(QuerySpec const& q, vector<uint8_t> const& request,
                                  uint8_t const* response, size_t length, bool tcp)
{
    ParseCtx ctx;
    ctx.base = q.index;
    vector<uint16_t> values(q.write ? 0 : q.count, 0);
    ctx.values = &values;
    modbusMasterSetUserPointer(&mb, &ctx);
    ModbusErrorInfo err = tcp
        ? modbusParseResponseTCP(&mb, request.data(), uint16_t(request.size()),
                                 response, uint16_t(length))
        : modbusParseResponseRTU(&mb, request.data(), uint16_t(request.size()),
                                 response, uint16_t(length));
    ModbusResponse out;
    if (ctx.exception) {
        out.exception = fmt::format("Modbus exception: {} ({})",
            modbusExceptionCodeStr(ModbusExceptionCode(ctx.code)), int(ctx.code));
        return out;
    }
    if (!modbusIsOk(err)) {
        out.error = describeError(err);
        return out;
    }
    out.values = std::move(values);
    return out;
}

SlaveProto::SlaveProto() {
    auto err = modbusSlaveInit(&mb, registerCb, nullptr, modbusDefaultAllocator,
                               modbusSlaveDefaultFunctions, modbusSlaveDefaultFunctionCount);
    if (!modbusIsOk(err)) {
        Raise("modbusSlaveInit failed: {}", describeError(err));
    }
    modbusSlaveSetUserPointer(&mb, this);
}

SlaveProto::~SlaveProto() {
    modbusSlaveDestroy(&mb);
}

void SlaveProto::defineBank(RegisterType bank, uint16_t base, uint16_t count) {
    auto* b = bankOf(bank);
    if (!b) {
        Raise("modbus: invalid register bank");
    }
    b->defined = true;
    b->base = base;
    b->words.assign(count, 0);
}

bool SlaveProto::setData(RegisterType bank, uint16_t address, vector<uint16_t> const& words) {
    auto* b = bankOf(bank);
    if (!b || !b->defined) {
        return false;
    }
    if (address < b->base || size_t(address - b->base) + words.size() > b->words.size()) {
        return false;
    }
    std::copy(words.begin(), words.end(), b->words.begin() + (address - b->base));
    return true;
}

uint16_t SlaveProto::getData(RegisterType bank, uint16_t address) const {
    auto const* b = bankOf(bank);
    if (!b || !b->defined || address < b->base || size_t(address - b->base) >= b->words.size()) {
        Raise("modbus: register {} is out of the configured range", address);
    }
    return b->words[address - b->base];
}

SlaveProto::Bank* SlaveProto::bankOf(RegisterType bank) {
    auto idx = bankIndex(bank);
    return idx < 0 ? nullptr : &banks[idx];
}

SlaveProto::Bank const* SlaveProto::bankOf(RegisterType bank) const {
    auto idx = bankIndex(bank);
    return idx < 0 ? nullptr : &banks[idx];
}

SlaveProto::Bank* SlaveProto::bankOf(ModbusDataType type) {
    switch (type) {
    case MODBUS_HOLDING_REGISTER: return bankOf(holding);
    case MODBUS_COIL: return bankOf(coil);
    case MODBUS_DISCRETE_INPUT: return bankOf(di);
    case MODBUS_INPUT_REGISTER: return bankOf(input);
    }
    return nullptr;
}

ModbusError SlaveProto::registerCb(ModbusSlave const* slave, ModbusRegisterCallbackArgs const* args,
                                   ModbusRegisterCallbackResult* out)
{
    auto* self = static_cast<SlaveProto*>(modbusSlaveGetUserPointer(slave));
    out->exceptionCode = MODBUS_EXCEP_NONE;
    out->value = 0;
    auto* bank = self->bankOf(args->type);
    if (!bank || !bank->defined
        || args->index < bank->base
        || size_t(args->index - bank->base) >= bank->words.size()) {
        out->exceptionCode = MODBUS_EXCEP_ILLEGAL_ADDRESS;
        return MODBUS_OK;
    }
    auto& word = bank->words[args->index - bank->base];
    switch (args->query) {
    case MODBUS_REGQ_R_CHECK:
    case MODBUS_REGQ_W_CHECK:
        break;
    case MODBUS_REGQ_R:
        out->value = word;
        break;
    case MODBUS_REGQ_W:
        word = args->value;
        break;
    }
    return MODBUS_OK;
}

void SlaveProto::detectWritten(uint8_t const* pdu, size_t pduLength) {
    if (pduLength < 5) {
        return;
    }
    uint16_t index = modbusRBE(pdu + 1);
    switch (pdu[0]) {
    case 5:
        lastWritten = {true, coil, index, 1};
        break;
    case 6:
        lastWritten = {true, holding, index, 1};
        break;
    case 15:
        if (pduLength >= 7) {
            lastWritten = {true, coil, index, modbusRBE(pdu + 3)};
        }
        break;
    case 16:
        if (pduLength >= 7) {
            lastWritten = {true, holding, index, modbusRBE(pdu + 3)};
        }
        break;
    default:
        break;
    }
}

vector<uint8_t> SlaveProto::handleTcp(uint8_t const* frame, size_t length) {
    lastWritten = {};
    uint8_t const* pdu = nullptr;
    uint16_t pduLength = 0;
    uint16_t transaction = 0;
    uint8_t unit = 0;
    if (modbusUnpackTCP(frame, uint16_t(length), &pdu, &pduLength, &transaction, &unit) != MODBUS_OK) {
        return {};
    }
    if (unit != address && unit != 0) {
        return {};
    }
    auto err = modbusParseRequestTCP(&mb, frame, uint16_t(length));
    if (!modbusIsOk(err)) {
        return {};
    }
    bool applied = !mb.response.length || !(mb.response.pdu[0] & 0x80);
    if (applied) {
        detectWritten(pdu, pduLength);
    }
    if (!mb.response.length) {
        return {};
    }
    return vector<uint8_t>(mb.response.data, mb.response.data + mb.response.length);
}

vector<uint8_t> SlaveProto::handleRtu(uint8_t const* frame, size_t length) {
    lastWritten = {};
    uint8_t const* pdu = nullptr;
    uint16_t pduLength = 0;
    uint8_t requestAddress = 0;
    if (modbusUnpackRTU(frame, uint16_t(length), 1, &pdu, &pduLength, &requestAddress) != MODBUS_OK) {
        return {};
    }
    auto err = modbusParseRequestRTU(&mb, address, frame, uint16_t(length));
    if (!modbusIsOk(err)) {
        return {};
    }
    bool applied = !mb.response.length || !(mb.response.pdu[0] & 0x80);
    if (applied) {
        detectWritten(pdu, pduLength);
    }
    if (!mb.response.length) {
        return {};
    }
    return vector<uint8_t>(mb.response.data, mb.response.data + mb.response.length);
}

}
