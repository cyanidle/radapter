#include "radapter/radapter.hpp"
#include "builtin.hpp"
#include "../binary_worker.hpp"
#include "radapter/serial_port.hpp"
#include <memory>

namespace radapter::serial
{

enum class SerialParity {
    no,
    even,
    odd,
    space,
    mark,
};

RAD_DESCRIBE(SerialParity) {
    MEMBER("no", _::no);
    MEMBER("even", _::even);
    MEMBER("odd", _::odd);
    MEMBER("space", _::space);
    MEMBER("mark", _::mark);
}

enum class SerialStopBits {
    one,
    one_and_half,
    two,
};

RAD_DESCRIBE(SerialStopBits) {
    MEMBER("1", _::one);
    MEMBER("1.5", _::one_and_half);
    MEMBER("2", _::two);
}

enum class SerialFlowControl {
    no,
    hardware,
    software,
};

RAD_DESCRIBE(SerialFlowControl) {
    MEMBER("no", _::no);
    MEMBER("hardware", _::hardware);
    MEMBER("software", _::software);
}

enum class SerialOpenMode {
    read,
    write,
    read_write,
};

RAD_DESCRIBE(SerialOpenMode) {
    MEMBER("read", _::read);
    MEMBER("r", _::read);
    MEMBER("write", _::write);
    MEMBER("w", _::write);
    MEMBER("read_write", _::read_write);
    MEMBER("rw", _::read_write);
}

struct SerialConfig : BinaryConfig
{
    string port;
    uint32_t baud;

    WithDefault<uint16_t> data_bits = uint16_t(8);
    WithDefault<SerialParity> parity = SerialParity::no;
    WithDefault<SerialStopBits> stop_bits = SerialStopBits::one;
    WithDefault<SerialFlowControl> flow_control = SerialFlowControl::no;
    WithDefault<SerialOpenMode> open_mode = SerialOpenMode::read_write;
    WithDefault<bool> exclusive = true;
};

RAD_DESCRIBE(SerialConfig) {
    PARENT(BinaryConfig);
    RAD_MEMBER(port);
    RAD_MEMBER(baud);
    RAD_MEMBER(data_bits);
    RAD_MEMBER(parity);
    RAD_MEMBER(stop_bits);
    RAD_MEMBER(flow_control);
    RAD_MEMBER(open_mode);
    RAD_MEMBER(exclusive);
}

static unsigned parityValue(SerialParity p) {
    switch (p) {
    case SerialParity::no: return 0;
    case SerialParity::even: return 2;
    case SerialParity::odd: return 3;
    case SerialParity::space: return 4;
    case SerialParity::mark: return 5;
    }
    Raise("unsupported parity");
}

static unsigned stopBitsValue(SerialStopBits s) {
    switch (s) {
    case SerialStopBits::one: return 1;
    case SerialStopBits::two: return 2;
    case SerialStopBits::one_and_half: Raise("1.5 stop bits are not supported");
    }
    Raise("unsupported stop bits");
}

static unsigned flowValue(SerialFlowControl f) {
    switch (f) {
    case SerialFlowControl::no: return 0;
    case SerialFlowControl::hardware: return 1;
    case SerialFlowControl::software: return 2;
    }
    Raise("unsupported flow control");
}

class SerialWorker final : public BinaryWorker
{
    SerialConfig config;
    std::unique_ptr<SerialPort> port;
    vector<uint8_t> buffer;
public:
    SerialWorker(SerialConfig conf, Instance* inst) :
        BinaryWorker(EnsureName(conf, conf.port), inst, "serial")
    {
        config = std::move(conf);
        SerialPort::Options opts;
        opts.path = config.port;
        opts.baud = config.baud;
        opts.data_bits = config.data_bits.value;
        opts.parity = parityValue(config.parity.value);
        opts.stop_bits = stopBitsValue(config.stop_bits.value);
        opts.flow = flowValue(config.flow_control.value);
        opts.read = config.open_mode.value != SerialOpenMode::write;
        opts.write = config.open_mode.value != SerialOpenMode::read;
        opts.exclusive = config.exclusive.value;
        port = std::make_unique<SerialPort>(_Inst->GetLoop(), opts);
        port->Start(
            [this](char const* data, size_t len) {
                buffer.insert(buffer.end(), data, data + len);
                ReceiveBinary(buffer);
            },
            [this](string const& err) {
                Error("serial error: {}", err);
            });
    }

    void Destroy() override {
        // the worker object itself is deleted on a later loop turn; release the
        // exclusive port now so a destroy-then-open of the same device works
        port->Close();
        Worker::Destroy();
    }

    void SendBinary(string_view buff) override {
        port->Write(buff);
    }
};

}

namespace radapter::builtin::workers
{

void serial(Instance* inst) {
    using namespace radapter::serial;
    inst->RegisterWorker<SerialWorker>("Serial");
    inst->RegisterSchema<SerialConfig>("Serial");
}

}
