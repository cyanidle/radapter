#pragma once
#include "radapter/common.hpp"
#include "future/move_func.hpp"
#include <memory>

namespace radapter {

class Loop;

class RADAPTER_API SerialPort {
public:
    struct Options {
        string path;
        unsigned baud = 115200;
        unsigned data_bits = 8;
        /// 0 none, 2 even, 3 odd, 4 space, 5 mark
        unsigned parity = 0;
        unsigned stop_bits = 1;
        /// 0 none, 1 hardware (RTS/CTS), 2 software (XON/XOFF)
        unsigned flow = 0;
        bool read = true;
        bool write = true;
        /// refuse a port another process or worker holds open (flock on POSIX)
        bool exclusive = true;
    };
    using DataFn = fut::MoveFunc<void(char const* data, size_t len)>;
    using ErrorFn = fut::MoveFunc<void(string const& error)>;

    SerialPort(Loop* loop, Options const& opts);
    ~SerialPort();
    SerialPort(SerialPort const&) = delete;
    SerialPort& operator=(SerialPort const&) = delete;

    void Start(DataFn onData, ErrorFn onError);
    void Write(string_view data);
    void Write(vector<uint8_t> const& data) {
        Write(string_view(reinterpret_cast<char const*>(data.data()), data.size()));
    }
    void Close();

private:
    struct Impl;
    std::shared_ptr<Impl> impl;
};

}
