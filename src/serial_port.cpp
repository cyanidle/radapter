#include "radapter/serial_port.hpp"

#ifdef _WIN32

#include "radapter/loop.hpp"
#include "radapter/logs.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace radapter {

namespace {

string winError(DWORD err) {
    char buf[256] = {};
    auto n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                            nullptr, err, 0, buf, sizeof(buf), nullptr);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        --n;
    }
    return fmt::format("{} (error {})", string_view(buf, n), err);
}

string devicePath(string const& path) {
    if (path.rfind("\\\\.\\", 0) == 0) {
        return path;
    }
    if (path.size() >= 2 && path[1] == ':') {
        return path;
    }
    return "\\\\.\\" + path;
}

HANDLE openSerial(SerialPort::Options const& opts) {
    if (opts.data_bits < 5 || opts.data_bits > 8) {
        Raise("unsupported data bits {}", opts.data_bits);
    }
    DWORD access = 0;
    if (opts.read) access |= GENERIC_READ;
    if (opts.write) access |= GENERIC_WRITE;
    if (!access) {
        Raise("serial port '{}': neither reading nor writing is enabled", opts.path);
    }
    DWORD share = opts.exclusive ? 0 : (FILE_SHARE_READ | FILE_SHARE_WRITE);
    HANDLE h = CreateFileA(devicePath(opts.path).c_str(), access, share, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (opts.exclusive && err == ERROR_SHARING_VIOLATION) {
            Raise("{} is already in use by another process", opts.path);
        }
        Raise("could not open '{}': {}", opts.path, winError(err));
    }
    auto fail = [&](string const& msg, DWORD err) {
        ::CloseHandle(h);
        Raise("{} '{}': {}", msg, opts.path, winError(err));
    };
    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(h, &dcb)) {
        fail("GetCommState", GetLastError());
    }
    dcb.BaudRate = opts.baud;
    dcb.ByteSize = BYTE(opts.data_bits);
    dcb.fBinary = TRUE;
    dcb.fParity = opts.parity != 0;
    switch (opts.parity) {
    case 0: dcb.Parity = NOPARITY; break;
    case 2: dcb.Parity = EVENPARITY; break;
    case 3: dcb.Parity = ODDPARITY; break;
    case 4: dcb.Parity = SPACEPARITY; break;
    case 5: dcb.Parity = MARKPARITY; break;
    default: fail("unsupported parity", ERROR_INVALID_PARAMETER);
    }
    switch (opts.stop_bits) {
    case 1: dcb.StopBits = ONESTOPBIT; break;
    case 2: dcb.StopBits = TWOSTOPBITS; break;
    default: fail("unsupported stop bits", ERROR_INVALID_PARAMETER);
    }
    dcb.fAbortOnError = FALSE;
    switch (opts.flow) {
    case 0:
        dcb.fOutxCtsFlow = FALSE;
        dcb.fRtsControl = RTS_CONTROL_DISABLE;
        dcb.fOutX = FALSE;
        dcb.fInX = FALSE;
        break;
    case 1:
        dcb.fOutxCtsFlow = TRUE;
        dcb.fRtsControl = RTS_CONTROL_HANDSHAKE;
        dcb.fOutX = FALSE;
        dcb.fInX = FALSE;
        break;
    case 2:
        dcb.fOutxCtsFlow = FALSE;
        dcb.fRtsControl = RTS_CONTROL_DISABLE;
        dcb.fOutX = TRUE;
        dcb.fInX = TRUE;
        break;
    default: fail("unsupported flow control", ERROR_INVALID_PARAMETER);
    }
    if (!SetCommState(h, &dcb)) {
        fail("SetCommState", GetLastError());
    }
    COMMTIMEOUTS to{};
    to.ReadIntervalTimeout = 20;
    to.ReadTotalTimeoutConstant = 20;
    to.WriteTotalTimeoutConstant = 2000;
    if (!SetCommTimeouts(h, &to)) {
        fail("SetCommTimeouts", GetLastError());
    }
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return h;
}

}

struct SerialPort::Impl : std::enable_shared_from_this<SerialPort::Impl> {
    Loop* loop = nullptr;
    HANDLE handle = INVALID_HANDLE_VALUE;
    DataFn onData;
    ErrorFn onError;
    bool canRead = true;
    bool canWrite = true;
    std::atomic<bool> closed{false};
    std::thread reader;
    std::thread writer;
    std::mutex queueMutex;
    std::condition_variable queueCv;
    std::deque<string> queue;

    void postFail(string msg) {
        auto self = shared_from_this();
        loop->Post([self, msg = std::move(msg)] {
            if (!self->closed) self->fail(msg);
        });
    }

    void writeLoop() {
        for (;;) {
            string data;
            {
                std::unique_lock lk(queueMutex);
                queueCv.wait(lk, [this] { return closed.load() || !queue.empty(); });
                if (closed) {
                    return;
                }
                data = std::move(queue.front());
                queue.pop_front();
            }
            size_t off = 0;
            while (off < data.size() && !closed) {
                DWORD n = 0;
                if (!WriteFile(handle, data.data() + off, DWORD(data.size() - off), &n, nullptr)) {
                    DWORD err = GetLastError();
                    if (closed || err == ERROR_OPERATION_ABORTED) {
                        return;
                    }
                    postFail(fmt::format("serial write failed: {}", winError(err)));
                    return;
                }
                if (!n) {
                    postFail("serial write failed");
                    return;
                }
                off += n;
            }
        }
    }

    void readLoop() {
        char buf[4096];
        while (!closed) {
            DWORD n = 0;
            if (!ReadFile(handle, buf, sizeof(buf), &n, nullptr)) {
                DWORD err = GetLastError();
                if (err == ERROR_OPERATION_ABORTED || closed) {
                    return;
                }
                string msg = fmt::format("serial read failed: {}", winError(err));
                auto self = shared_from_this();
                loop->Post([self, msg = std::move(msg)] {
                    if (!self->closed) self->fail(msg);
                });
                return;
            }
            if (n == 0) {
                continue;
            }
            string data(buf, n);
            auto self = shared_from_this();
            loop->Post([self, data = std::move(data)] {
                if (!self->closed && self->onData) self->onData(data.data(), data.size());
            });
        }
    }

    void close() {
        if (closed.exchange(true)) {
            return;
        }
        queueCv.notify_all();
        if (handle != INVALID_HANDLE_VALUE) {
            CancelIoEx(handle, nullptr);
        }
        if (reader.joinable()) {
            reader.join();
        }
        if (writer.joinable()) {
            writer.join();
        }
        if (handle != INVALID_HANDLE_VALUE) {
            ::CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
        {
            std::lock_guard lk(queueMutex);
            queue.clear();
        }
        onData = {};
        onError = {};
    }

    void fail(string const& msg) {
        auto cb = std::move(onError);
        close();
        if (cb) {
            cb(msg);
        }
    }
};

SerialPort::SerialPort(Loop* loop, Options const& opts) : impl(std::make_shared<Impl>()) {
    impl->loop = loop;
    impl->canRead = opts.read;
    impl->canWrite = opts.write;
    impl->handle = openSerial(opts);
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
    if (self->canRead && !self->reader.joinable()) {
        self->reader = std::thread([self] {
            self->readLoop();
        });
    }
    if (self->canWrite && !self->writer.joinable()) {
        self->writer = std::thread([self] {
            self->writeLoop();
        });
    }
}

void SerialPort::Write(string_view data) {
    auto self = impl;
    if (self->closed) {
        return;
    }
    if (!self->canWrite) {
        Raise("serial port is not open for writing");
    }
    {
        std::lock_guard lk(self->queueMutex);
        self->queue.emplace_back(data.data(), data.size());
    }
    self->queueCv.notify_one();
}

void SerialPort::Close() {
    if (impl) {
        impl->close();
    }
}

}

#else

#include "radapter/loop.hpp"
#include "radapter/logs.hpp"
#include "utils.hpp"
#include <uv.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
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
    int mode;
    if (opts.read && opts.write) {
        mode = O_RDWR;
    } else if (opts.read) {
        mode = O_RDONLY;
    } else if (opts.write) {
        mode = O_WRONLY;
    } else {
        Raise("serial port '{}': neither reading nor writing is enabled", opts.path);
    }
    int fd = ::open(opts.path.c_str(), mode | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        Raise("could not open '{}': {}", opts.path, std::strerror(errno));
    }
    if (opts.exclusive && ::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int err = errno;
        ::close(fd);
        Raise("{} is already in use by another process ({})", opts.path, std::strerror(err));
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
    tty.c_cflag &= ~static_cast<tcflag_t>(CSIZE);
    switch (opts.data_bits) {
    case 5: tty.c_cflag |= CS5; break;
    case 6: tty.c_cflag |= CS6; break;
    case 7: tty.c_cflag |= CS7; break;
    case 8: tty.c_cflag |= CS8; break;
    default:
        ::close(fd);
        Raise("unsupported data bits {}", opts.data_bits);
    }
    tty.c_cflag &= ~static_cast<tcflag_t>(PARENB | PARODD | CMSPAR);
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
        tty.c_cflag &= ~static_cast<tcflag_t>(CSTOPB);
    } else if (opts.stop_bits == 2) {
        tty.c_cflag |= CSTOPB;
    } else {
        ::close(fd);
        Raise("unsupported stop bits {}", opts.stop_bits);
    }
    tty.c_cflag |= CLOCAL | CREAD;
    if (opts.flow == 1) {
        tty.c_cflag |= CRTSCTS;
        tty.c_iflag &= ~static_cast<tcflag_t>(IXON | IXOFF | IXANY);
    } else if (opts.flow == 2) {
        tty.c_cflag &= ~CRTSCTS;
        tty.c_iflag &= ~static_cast<tcflag_t>(IXANY);
        tty.c_iflag |= IXON | IXOFF;
    } else if (opts.flow == 0) {
        tty.c_cflag &= ~CRTSCTS;
        tty.c_iflag &= ~static_cast<tcflag_t>(IXON | IXOFF | IXANY);
    } else {
        ::close(fd);
        Raise("unsupported flow control {}", opts.flow);
    }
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
    bool canRead = true;
    bool canWrite = true;
    bool closed = false;

    void updatePoll() {
        int events = 0;
        if (canRead) events |= Loop::Read;
        if (canWrite && !pending.empty()) events |= Loop::Write;
        if (pollId) {
            loop->UpdatePoll(pollId, events);
            return;
        }
        if (!events) {
            return;
        }
        pollId = loop->StartPoll(fd, events, [self = shared_from_this()](int, int status, int revents) {
            self->handlePoll(status, revents);
        });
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
            if (n < 0 && detail::IsWouldBlock(errno)) {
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
            if (n < 0 && detail::IsWouldBlock(errno)) {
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
    impl->canRead = opts.read;
    impl->canWrite = opts.write;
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
    self->updatePoll();
}

void SerialPort::Write(string_view data) {
    auto self = impl;
    if (self->closed) {
        return;
    }
    if (!self->canWrite) {
        Raise("serial port is not open for writing");
    }
    self->pending.append(data.data(), data.size());
    self->flush();
}

void SerialPort::Close() {
    if (impl) {
        impl->close();
    }
}

}

#endif
