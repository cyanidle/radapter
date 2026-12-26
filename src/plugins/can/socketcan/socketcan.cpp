#include "radapter/can.hpp"
#include "utils.hpp"
#include "radapter/loop.hpp"
#include "radapter/radapter.hpp"
#include "radapter/logs.hpp"

#if defined(__linux__)
#include <cerrno>
#include <cstring>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace radapter::can {

namespace {

#if defined(__linux__)

class SocketCanBackend final : public CanBackend, public std::enable_shared_from_this<SocketCanBackend> {
    Loop* loop = nullptr;
    Instance* inst = nullptr;
    string device;
    int fd = -1;
    Loop::Id pollId = 0;
    bool canFd = false;
    vector<FilterSpec> filters;
    FrameFn onFrame;
    ErrorFn onError;

public:
    SocketCanBackend(CanConfig const& config, Loop* loop, Instance* inst) :
        loop(loop), inst(inst), device(config.device), canFd(config.can_fd.value)
    {
        filters = FiltersFromConfig(config.filters.value);
        if (config.bitrate) {
            inst->Debug("can", "{}: bitrate is configured on the interface, ignoring {}", device, *config.bitrate);
        }
        if (config.data_bitrate) {
            inst->Debug("can", "{}: data_bitrate is not applied, ignoring {}", device, *config.data_bitrate);
        }
        fd = ::socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, CAN_RAW);
        if (fd < 0) {
            Raise("Could not open CAN socket for '{}': {}", device, std::strerror(errno));
        }
        auto fail = [this](string const& msg) {
            closeSocket();
            Raise("{}", msg);
        };
        struct ifreq ifr{};
        std::strncpy(ifr.ifr_name, device.c_str(), IFNAMSIZ - 1);
        if (::ioctl(fd, SIOCGIFINDEX, &ifr) < 0) {
            fail(fmt::format("Could not find CAN interface '{}': {}", device, std::strerror(errno)));
        }
        sockaddr_can addr{};
        addr.can_family = AF_CAN;
        addr.can_ifindex = ifr.ifr_ifindex;
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            fail(fmt::format("Could not bind CAN interface '{}': {}", device, std::strerror(errno)));
        }
        if (canFd) {
            int one = 1;
            if (::setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &one, sizeof(one)) < 0) {
                fail(fmt::format("Could not enable CAN FD on '{}': {}", device, std::strerror(errno)));
            }
        }
        if (!filters.empty()) {
            try {
                applyKernelFilters();
            } catch (std::exception& e) {
                fail(e.what());
            }
        }
    }

    void start() {
        pollId = loop->StartPoll(fd, Loop::Read, [self = shared_from_this()](int, int status, int) {
            self->onReadable(status);
        });
    }

    ~SocketCanBackend() override {
        Close();
    }

    void Send(BusFrame const& frame) override {
        if (fd < 0) {
            Raise("CAN device is closed");
        }
        canid_t id = canid_t(frame.id) & (frame.extended ? CAN_EFF_MASK : CAN_SFF_MASK);
        if (frame.extended) id |= CAN_EFF_FLAG;
        if (frame.type == CanRxFrameType::request) id |= CAN_RTR_FLAG;
        if (frame.type == CanRxFrameType::error) id |= CAN_ERR_FLAG;
        if (frame.fd) {
            canfd_frame cf{};
            cf.can_id = id;
            cf.len = uint8_t(std::min<size_t>(frame.payload.size(), CANFD_MAX_DLEN));
            cf.flags = frame.brs ? CANFD_BRS : 0;
            std::memcpy(cf.data, frame.payload.data(), cf.len);
            auto n = ::write(fd, &cf, CANFD_MTU);
            if (n != CANFD_MTU) {
                Raise("Could not write frame: {}", n < 0 ? std::strerror(errno) : "short write");
            }
        } else {
            can_frame cf{};
            cf.can_id = id;
            cf.can_dlc = uint8_t(std::min<size_t>(frame.payload.size(), CAN_MAX_DLEN));
            std::memcpy(cf.data, frame.payload.data(), cf.can_dlc);
            auto n = ::write(fd, &cf, CAN_MTU);
            if (n != CAN_MTU) {
                Raise("Could not write frame: {}", n < 0 ? std::strerror(errno) : "short write");
            }
        }
    }

    void SetFilters(vector<FilterSpec> const& newFilters) override {
        filters = newFilters;
        try {
            applyKernelFilters();
        } catch (std::exception& e) {
            reportError(e.what());
        }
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
        return canFd;
    }

    void Close() override {
        closeSocket();
        onFrame = {};
        onError = {};
    }

private:
    void closeSocket() {
        if (pollId) {
            loop->StopPoll(pollId);
            pollId = 0;
        }
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }

    void applyKernelFilters() {
        if (fd < 0) {
            return;
        }
        bool anyError = false;
        vector<can_filter> kf;
        for (auto const& fl: filters) {
            if (fl.type == CanFrameType::error) {
                anyError = true;
                break;
            }
            auto add = [&](bool extended) {
                can_filter f{};
                canid_t mask = canid_t(fl.mask) & CAN_EFF_MASK;
                canid_t id = canid_t(fl.id) & canid_t(fl.mask) & CAN_EFF_MASK;
                mask |= CAN_RTR_FLAG;
                if (fl.type == CanFrameType::request) {
                    id |= CAN_RTR_FLAG;
                }
                mask |= CAN_EFF_FLAG;
                if (extended) {
                    id |= CAN_EFF_FLAG;
                }
                f.can_id = id;
                f.can_mask = mask;
                kf.push_back(f);
            };
            if (fl.match == CanFilterMatch::normal) {
                add(false);
            } else if (fl.match == CanFilterMatch::extended) {
                add(true);
            } else {
                add(false);
                add(true);
            }
        }
        if (anyError) {
            can_filter all{};
            ::setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FILTER, &all, sizeof(all));
            can_err_mask_t errMask = CAN_ERR_MASK;
            ::setsockopt(fd, SOL_CAN_RAW, CAN_RAW_ERR_FILTER, &errMask, sizeof(errMask));
            return;
        }
        if (kf.empty()) {
            can_filter all{};
            if (::setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FILTER, &all, sizeof(all)) < 0) {
                Raise("Could not set CAN filters: {}", std::strerror(errno));
            }
            return;
        }
        if (::setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FILTER, kf.data(), static_cast<socklen_t>(kf.size() * sizeof(can_filter))) < 0) {
            Raise("Could not set CAN filters: {}", std::strerror(errno));
        }
    }

    void onReadable(int status) {
        if (status < 0) {
            reportError("CAN socket poll failed");
            return;
        }
        while (fd >= 0) {
            alignas(8) uint8_t buf[sizeof(canfd_frame)]{};
            auto n = ::read(fd, buf, sizeof(buf));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (detail::IsWouldBlock(errno)) {
                    return;
                }
                reportError(fmt::format("CAN read failed: {}", std::strerror(errno)));
                closeSocket();
                return;
            }
            if (n == 0) {
                return;
            }
            BusFrame f;
            if (n == CANFD_MTU) {
                auto const* cf = reinterpret_cast<canfd_frame const*>(buf);
                f.id = cf->can_id & (cf->can_id & CAN_EFF_FLAG ? CAN_EFF_MASK : CAN_SFF_MASK);
                f.extended = (cf->can_id & CAN_EFF_FLAG) != 0;
                f.fd = true;
                f.brs = (cf->flags & CANFD_BRS) != 0;
                f.payload.assign(cf->data, cf->data + std::min<int>(cf->len, CANFD_MAX_DLEN));
            } else if (n == CAN_MTU) {
                auto const* cf = reinterpret_cast<can_frame const*>(buf);
                f.id = cf->can_id & (cf->can_id & CAN_EFF_FLAG ? CAN_EFF_MASK : CAN_SFF_MASK);
                f.extended = (cf->can_id & CAN_EFF_FLAG) != 0;
                if (cf->can_id & CAN_ERR_FLAG) {
                    f.type = CanRxFrameType::error;
                } else if (cf->can_id & CAN_RTR_FLAG) {
                    f.type = CanRxFrameType::request;
                }
                f.payload.assign(cf->data, cf->data + std::min<int>(cf->can_dlc, CAN_MAX_DLEN));
            } else {
                continue;
            }
            if (!MatchFilters(filters, f)) {
                continue;
            }
            auto cb = onFrame;
            if (cb) {
                cb(f);
            }
        }
    }

    void reportError(string const& msg) {
        auto cb = onError;
        if (cb) {
            cb(msg);
        }
    }
};

#endif

}

std::shared_ptr<CanBackend> openSocketCan(CanConfig const& config, Loop* loop, Instance* inst) {
#if defined(__linux__)
    auto backend = std::make_shared<SocketCanBackend>(config, loop, inst);
    backend->start();
    return backend;
#else
    (void)config;
    (void)loop;
    (void)inst;
    Raise("CAN plugin 'socketcan' is only supported on Linux");
#endif
}

}

RADAPTER_BUILTIN_PLUGIN(socketcan) {
    radapter::can::RegisterCanBackend(radapter, "socketcan",
        [](radapter::can::CanConfig const& config, radapter::Loop* loop, radapter::Instance* inst) {
            return radapter::can::openSocketCan(config, loop, inst);
        });
}
