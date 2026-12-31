#include "radapter/can.hpp"
#include "radapter/loop.hpp"
#include "radapter/logs.hpp"
#include "radapter/radapter.hpp"
#include "radapter/serial_port.hpp"
#include "radapter/worker.hpp"

#include <algorithm>
#include <deque>
#include <optional>

namespace radapter::can {

namespace {

constexpr uint64_t CommandTimeoutMs = 500;
constexpr int MaxClassicPayload = 8;

struct BitrateCode {
    char code;
    uint32_t bitrate;
};

constexpr BitrateCode NominalCodes[] = {
    {'0', 10000},
    {'1', 20000},
    {'2', 50000},
    {'3', 100000},
    {'4', 125000},
    {'5', 250000},
    {'6', 500000},
    {'7', 800000},
    {'8', 1000000},
    {'9', 83333},
    {'A', 75000},
    {'B', 62500},
    {'C', 33333},
    {'D', 5000},
};

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

std::optional<uint32_t> hexValue(std::string_view text) {
    if (text.empty()) return std::nullopt;
    uint32_t value = 0;
    for (char c: text) {
        const int digit = hexValue(c);
        if (digit < 0) return std::nullopt;
        value = (value << 4) | uint32_t(digit);
    }
    return value;
}

std::string hexDigits(uint32_t value, int digits) {
    static char const digits_[] = "0123456789ABCDEF";
    std::string out(size_t(digits), '0');
    for (int i = digits - 1; i >= 0; --i) {
        out[size_t(i)] = digits_[value & 0xF];
        value >>= 4;
    }
    return out;
}

std::string toHex(std::vector<uint8_t> const& data) {
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b: data) {
        out += hexDigits(b >> 4, 1);
        out += hexDigits(b & 0xF, 1);
    }
    return out;
}

std::optional<char> nominalCode(uint32_t bitrate) {
    for (auto const& entry: NominalCodes) {
        const uint32_t candidate = entry.bitrate;
        const uint32_t tolerance = std::max<uint32_t>(1, candidate / 500);
        if (bitrate >= candidate - tolerance && bitrate <= candidate + tolerance) {
            return entry.code;
        }
    }
    return std::nullopt;
}

std::string encode(BusFrame const& frame, string& error) {
    error.clear();
    if (frame.fd || frame.brs) {
        error = "CAN FD frames are not supported by the slcan backend";
        return {};
    }
    const bool remote = frame.type == CanRxFrameType::request;
    if (!remote && frame.type != CanRxFrameType::data) {
        error = "only data and remote request frames can be sent over SLCAN";
        return {};
    }
    const uint32_t maxId = frame.extended ? 0x1fffffffU : 0x7ffU;
    if (frame.id > maxId) {
        error = fmt::format("Frame id 0x{:x} does not fit the {} identifier format",
            frame.id, frame.extended ? "extended" : "standard");
        return {};
    }
    if (frame.payload.size() > size_t(MaxClassicPayload)) {
        error = fmt::format("Classic CAN frames carry at most {} bytes, got {}",
            MaxClassicPayload, frame.payload.size());
        return {};
    }
    char type = remote ? 'r' : 't';
    if (frame.extended) {
        type = char(type - 'a' + 'A');
    }
    std::string command;
    command.reserve(1 + 8 + 1 + 2 * MaxClassicPayload + 1);
    command += type;
    command += hexDigits(frame.id, frame.extended ? 8 : 3);
    command += char('0' + frame.payload.size());
    if (!remote) {
        command += toHex(frame.payload);
    }
    command += '\r';
    return command;
}

std::optional<BusFrame> parse(std::string_view line) {
    if (line.size() < 5) return std::nullopt;
    const char type = line[0];
    const bool remote = type == 'r' || type == 'R';
    const bool extended = type == 'T' || type == 'R';
    if (!remote && type != 't' && type != 'T') return std::nullopt;
    const size_t idDigits = extended ? 8 : 3;
    if (line.size() < 1 + idDigits + 1) return std::nullopt;
    const auto id = hexValue(line.substr(1, idDigits));
    if (!id || *id > (extended ? 0x1fffffffU : 0x7ffU)) return std::nullopt;
    const int dlcDigit = hexValue(line[1 + idDigits]);
    if (dlcDigit < 0 || dlcDigit > MaxClassicPayload) return std::nullopt;
    const size_t length = size_t(dlcDigit);
    const std::string_view data = line.substr(2 + idDigits);
    BusFrame frame;
    frame.id = *id;
    frame.extended = extended;
    frame.type = remote ? CanRxFrameType::request : CanRxFrameType::data;
    if (remote) {
        if (!data.empty()) return std::nullopt;
        frame.payload.assign(length, 0);
    } else {
        if (data.size() != length * 2) return std::nullopt;
        frame.payload.resize(length);
        for (size_t i = 0; i < length; ++i) {
            const int hi = hexValue(data[i * 2]);
            const int lo = hexValue(data[i * 2 + 1]);
            if (hi < 0 || lo < 0) return std::nullopt;
            frame.payload[i] = uint8_t(hi << 4 | lo);
        }
    }
    return frame;
}

class SlcanBackend final : public CanBackend, public std::enable_shared_from_this<SlcanBackend> {
    struct Command {
        std::string text;
        std::string what;
    };

    Loop* loop = nullptr;
    Instance* inst = nullptr;
    string device;
    vector<FilterSpec> filters;
    FrameFn onFrame;
    ErrorFn onError;

    std::unique_ptr<SerialPort> port;
    std::string buffer;
    std::deque<Command> initQueue;
    std::deque<BusFrame> txQueue;
    Command inFlight;
    bool commandInFlight = false;
    bool initInFlight = false;
    bool ready = false;
    bool failed = false;
    bool closed = false;
    bool fdWarned = false;
    string failure;
    Loop::Id timeoutId = 0;

public:
    SlcanBackend(CanConfig const& config, Loop* loop, Instance* inst) :
        loop(loop), inst(inst), device(config.device)
    {
        if (config.can_fd.value) {
            Raise("CAN plugin 'slcan' supports classic CAN only: open the worker without can_fd = true");
        }
        if (config.data_bitrate) {
            inst->Debug("can", "{}: data_bitrate is not applied, ignoring {}", device, *config.data_bitrate);
        }
        filters = FiltersFromConfig(config.filters.value);

        addInitCommand("C\r", "SLCAN close command");
        addInitCommand("H0\r", "ASCII framing command");
        addInitCommand("M0\r", "normal mode command");
        addInitCommand("A0\r", "auto retransmission command");
        if (config.bitrate) {
            const uint32_t bitrate = uint32_t(*config.bitrate);
            auto code = nominalCode(bitrate);
            if (!code) {
                Raise("{} bit/s has no SLCAN bitrate code (S0-SD cover 10000, 20000, 50000, 100000, "
                    "125000, 250000, 500000, 800000, 1000000, 83333, 75000, 62500, 33333, 5000)",
                    bitrate);
            }
            addInitCommand(std::string("S") + *code + "\r", std::string("nominal bitrate command S") + *code);
        }
        addInitCommand("O\r", "open command");

        SerialPort::Options opts;
        opts.path = device;
        opts.baud = 115200;
        opts.read = true;
        opts.write = true;
        port = std::make_unique<SerialPort>(loop, opts);
    }

    ~SlcanBackend() override {
        Close();
    }

    void start() {
        port->Start(
            [self = shared_from_this()](char const* data, size_t len) {
                self->onData(data, len);
            },
            [self = shared_from_this()](string const& err) {
                self->fail("serial port error: " + err);
            });
        pump();
    }

    void Send(BusFrame const& frame) override {
        if (closed) {
            Raise("CAN device is closed");
        }
        if (failed) {
            Raise("{}: {}", device, failure);
        }
        txQueue.push_back(frame);
        pump();
    }

    void SetFilters(vector<FilterSpec> const& newFilters) override {
        filters = newFilters;
    }

    vector<FilterSpec> const& Filters() const override {
        return filters;
    }

    void SetOnFrame(FrameFn fn) override {
        onFrame = std::move(fn);
    }

    void SetOnError(ErrorFn fn) override {
        onError = std::move(fn);
    }

    bool CanFd() const override {
        return false;
    }

    void Close() override {
        if (closed) return;
        if (ready && port && !failed) {
            port->Write("C\r");
        }
        closed = true;
        commandInFlight = false;
        initInFlight = false;
        initQueue.clear();
        txQueue.clear();
        stopTimeout();
        closePort();
        buffer.clear();
        onFrame = {};
        onError = {};
    }

private:
    void addInitCommand(std::string text, std::string what) {
        initQueue.push_back(Command{std::move(text), std::move(what)});
    }

    void pump() {
        if (closed || failed || commandInFlight) return;
        if (!initQueue.empty()) {
            inFlight = std::move(initQueue.front());
            initQueue.pop_front();
            initInFlight = true;
            send(inFlight.text);
            armTimeout();
            return;
        }
        while (ready && !txQueue.empty() && !closed && !failed) {
            auto frame = txQueue.front();
            txQueue.pop_front();
            string error;
            auto text = encode(frame, error);
            if (text.empty()) {
                reportError(error);
                continue;
            }
            inFlight = Command{text, "frame transmission"};
            initInFlight = false;
            send(inFlight.text);
            armTimeout();
            return;
        }
    }

    void armTimeout() {
        timeoutId = loop->StartTimer(CommandTimeoutMs, [self = shared_from_this()] {
            self->onTimeout();
        });
    }

    void onTimeout() {
        timeoutId = 0;
        if (initInFlight) {
            fail(device + " did not answer the " + inFlight.what + " - is the SLCAN adapter running?");
            return;
        }
        commandInFlight = false;
        reportError(device + ": the frame transmission got no reply");
        pump();
    }

    void send(std::string const& text) {
        commandInFlight = true;
        port->Write(text);
    }

    void stopTimeout() {
        if (timeoutId) {
            loop->StopTimer(timeoutId);
            timeoutId = 0;
        }
    }

    void onData(char const* data, size_t len) {
        auto guard = shared_from_this();
        buffer.append(data, len);
        if (buffer.size() > 16384) {
            fail(device + ": the SLCAN adapter sent more than 16384 bytes without a CR");
            return;
        }
        for (;;) {
            if (closed || failed) return;
            while (!buffer.empty() && uint8_t(buffer[0]) == 0x07) {
                buffer.erase(0, 1);
                commandReply(false);
                if (closed || failed) return;
            }
            auto cr = buffer.find('\r');
            if (cr == std::string::npos) return;
            auto line = buffer.substr(0, cr);
            buffer.erase(0, cr + 1);
            if (line.empty()) {
                commandReply(true);
            } else {
                handleLine(line);
            }
            if (closed || failed) return;
        }
    }

    void handleLine(std::string const& line) {
        auto parsed = parse(line);
        if (!parsed) {
            if (!fdWarned && !line.empty() && (line[0] == 'd' || line[0] == 'D' || line[0] == 'b' || line[0] == 'B')) {
                fdWarned = true;
                if (inst) {
                    inst->Warn("can", "{}: dropping CAN FD frames - the slcan backend is classic CAN only", device);
                }
                return;
            }
            if (inst) {
                inst->Warn("can", "{}: ignoring unparsable reply '{}'", device, line);
            }
            return;
        }
        if (!MatchFilters(filters, *parsed)) return;
        auto cb = onFrame;
        if (cb) {
            cb(*parsed);
        }
    }

    void commandReply(bool ok) {
        if (!commandInFlight) {
            if (inst) {
                inst->Warn("can", "{}: unexpected {} from the SLCAN device",
                    device, ok ? "acknowledgement (a late reply?)" : "failure reply");
            }
            return;
        }
        stopTimeout();
        commandInFlight = false;
        if (!ok) {
            if (initInFlight) {
                fail(device + " rejected the " + inFlight.what);
                return;
            }
            reportError(device + ": frame was not transmitted (no acknowledgement on the bus)");
            pump();
            return;
        }
        initInFlight = false;
        if (!ready && initQueue.empty()) {
            ready = true;
        }
        pump();
    }

    void reportError(string const& msg) {
        auto cb = onError;
        if (cb) {
            cb(msg);
        }
    }

    void closePort() {
        if (port) {
            port->Close();
            port.reset();
        }
    }

    void fail(string const& msg) {
        if (failed || closed) return;
        failed = true;
        failure = msg;
        initQueue.clear();
        txQueue.clear();
        commandInFlight = false;
        initInFlight = false;
        stopTimeout();
        closePort();
        reportError(msg);
    }
};

}

std::shared_ptr<CanBackend> openSlcan(CanConfig const& config, Loop* loop, Instance* inst) {
    auto backend = std::make_shared<SlcanBackend>(config, loop, inst);
    backend->start();
    return backend;
}

}

RADAPTER_BUILTIN_PLUGIN(slcan) {
    radapter::can::RegisterCanBackend(radapter, "slcan",
        [](radapter::can::CanConfig const& config, radapter::Loop* loop, radapter::Instance* inst) {
            return radapter::can::openSlcan(config, loop, inst);
        });
}
