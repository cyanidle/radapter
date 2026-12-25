#include "serial_port.hpp"

#ifdef _WIN32

#include "radapter/logs.hpp"

namespace radapter {

struct SerialPort::Impl {};

SerialPort::SerialPort(Loop*, Options const&) {
    Raise("serial port is not supported on Windows");
}

SerialPort::~SerialPort() = default;

void SerialPort::Start(DataFn, ErrorFn) {}

void SerialPort::Write(vector<uint8_t>) {}

void SerialPort::Close() {}

}

#else

#include "radapter/loop.hpp"
#include "radapter/logs.hpp"
#include <uv.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

namespace radapter {

namespace {

int serialSpeed(unsigned baud) {
    switch (baud) {
    case 300: return B300;
    case 600: return B600;
    case 1200: return B1200;
    case 2400: return B2400;
    case 4800: return B4800;
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
#ifdef B230400
    case 230400: return B230400;
#endif
#ifdef B460800
    case 460800: return B460800;
#endif
#ifdef B921600
    case 921600: return B921600;
#endif
    default: return 0;
    }
}

int openSerial(SerialPort::Options const& opts) {
    int fd = ::open(opts.path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        Raise("could not open '{}': {}", opts.path, std::strerror(errno));
    }
    struct termios tty{};
    if (tcgetattr(fd, &tty) != 0) {
        string err = std::strerror(errno);
        ::close(fd);
        Raise("tcgetattr '{}': {}", opts.path, err);
    }
    cfmakeraw(&tty);
    int speed = serialSpeed(opts.baud);
    if (!speed) {
        ::close(fd);
        Raise("unsupported baud rate {}", opts.baud);
    }
    cfsetispeed(&tty, speed_t(speed));
    cfsetospeed(&tty, speed_t(speed));
    tty.c_cflag &= ~CSIZE;
    switch (opts.data_bits) {
    case 5: tty.c_cflag |= CS5; break;
    case 6: tty.c_cflag |= CS6; break;
    case 7: tty.c_cflag |= CS7; break;
    case 8: tty.c_cflag |= CS8; break;
    default:
        ::close(fd);
        Raise("unsupported data bits {}", opts.data_bits);
    }
    tty.c_cflag &= ~(PARENB | PARODD | CMSPAR);
    switch (opts.parity) {
    case 0: break;
    case 2: tty.c_cflag |= PARENB; break;
    case 3: tty.c_cflag |= PARENB | PARODD; break;
    case 4: tty.c_cflag |= PARENB | CMSPAR; break;
    case 5: tty.c_cflag |= PARENB | PARODD | CMSPAR; break;
    default:
        ::close(fd);
        Raise("unsupported parity {}", opts.parity);
    }
    if (opts.stop_bits == 1) {
        tty.c_cflag &= ~CSTOPB;
    } else if (opts.stop_bits == 2) {
        tty.c_cflag |= CSTOPB;
    } else {
        ::close(fd);
        Raise("unsupported stop bits {}", opts.stop_bits);
    }
    tty.c_cflag |= CLOCAL | CREAD;
    tty.c_cflag &= ~CRTSCTS;
    tty.c_iflag &= ~(IXON | IXOFF | IXANY);
    tty.c_lflag = 0;
    tty.c_oflag = 0;
    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;
    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        string err = std::strerror(errno);
        ::close(fd);
        Raise("tcsetattr '{}': {}", opts.path, err);
    }
    tcflush(fd, TCIOFLUSH);
    return fd;
}

} // namespace

struct SerialPort::Impl : std::enable_shared_from_this<SerialPort::Impl> {
    Loop* loop = nullptr;
    int fd = -1;
    Loop::Id pollId = 0;
    string pending;
    DataFn onData;
    ErrorFn onError;
    bool closed = false;

    void updatePoll() {
        if (pollId) {
            loop->UpdatePoll(pollId, Loop::Read | (pending.empty() ? 0 : Loop::Write));
        }
    }

    void flush() {
        while (!pending.empty() && fd >= 0) {
            auto n = ::write(fd, pending.data(), pending.size());
            if (n > 0) {
                pending.erase(0, size_t(n));
                continue;
            }
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            }
            fail(fmt::format("serial write failed: {}", std::strerror(errno)));
            return;
        }
        updatePoll();
    }

    void read() {
        char buf[4096];
        for (;;) {
            if (fd < 0) {
                return;
            }
            auto n = ::read(fd, buf, sizeof(buf));
            if (n > 0) {
                if (onData) {
                    onData(buf, size_t(n));
                }
                continue;
            }
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                return;
            }
            if (n == 0) {
                return;
            }
            fail(fmt::format("serial read failed: {}", std::strerror(errno)));
            return;
        }
    }

    void handlePoll(int status, int revents) {
        auto self = shared_from_this();
        try {
            if (status < 0) {
                fail(fmt::format("serial poll failed: {}", uv_strerror(status)));
                return;
            }
            if (revents & Loop::Write) {
                flush();
                if (closed) {
                    return;
                }
            }
            if (revents & Loop::Read) {
                read();
            }
        } catch (std::exception& e) {
            fail(e.what());
        }
    }

    void close() {
        if (closed) {
            return;
        }
        closed = true;
        if (pollId) {
            loop->StopPoll(pollId);
            pollId = 0;
        }
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
        pending.clear();
        onData = {};
        onError = {};
    }

    void fail(string const& msg) {
        auto self = shared_from_this();
        auto cb = std::move(onError);
        close();
        if (cb) {
            cb(msg);
        }
    }
};

SerialPort::SerialPort(Loop* loop, Options const& opts) : impl(std::make_shared<Impl>()) {
    impl->loop = loop;
    impl->fd = openSerial(opts);
}

SerialPort::~SerialPort() {
    Close();
}

void SerialPort::Start(DataFn onData, ErrorFn onError) {
    auto self = impl;
    if (self->closed) {
        return;
    }
    self->onData = std::move(onData);
    self->onError = std::move(onError);
    if (self->pollId) {
        return;
    }
    self->pollId = self->loop->StartPoll(self->fd, Loop::Read | (self->pending.empty() ? 0 : Loop::Write),
        [self](int, int status, int revents) {
            self->handlePoll(status, revents);
        });
}

void SerialPort::Write(vector<uint8_t> data) {
    auto self = impl;
    if (self->closed) {
        return;
    }
    self->pending.append(reinterpret_cast<char const*>(data.data()), data.size());
    self->flush();
}

void SerialPort::Close() {
    if (impl) {
        impl->close();
    }
}

}

#endif
