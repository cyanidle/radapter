#pragma once
#include "radapter/common.hpp"
#include <functional>
#include <memory>

namespace radapter {

class Loop;

class RADAPTER_API SerialPort {
public:
    struct Options {
        string path;
        unsigned baud = 115200;
        unsigned data_bits = 8;
        /// QSerialPort::Parity numbering: 0 none, 2 even, 3 odd, 4 space, 5 mark
        unsigned parity = 0;
        unsigned stop_bits = 1;
    };
    using DataFn = std::function<void(char const* data, size_t len)>;
    using ErrorFn = std::function<void(string const& error)>;

    SerialPort(Loop* loop, Options const& opts);
    ~SerialPort();
    SerialPort(SerialPort const&) = delete;
    SerialPort& operator=(SerialPort const&) = delete;

    void Start(DataFn onData, ErrorFn onError);
    void Write(vector<uint8_t> data);
    void Close();

private:
    struct Impl;
    std::shared_ptr<Impl> impl;
};

}
