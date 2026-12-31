#include "radapter/can.hpp"
#include "radapter/loop.hpp"
#include "radapter/worker.hpp"
#include "radapter/logs.hpp"
#include <map>
#include <set>

namespace radapter::can {

namespace {

class VirtualCanBackend;

struct VirtualBus {
    std::set<std::weak_ptr<VirtualCanBackend>, std::owner_less<std::weak_ptr<VirtualCanBackend>>> members;
};

std::map<string, VirtualBus>& buses() {
    static std::map<string, VirtualBus> all;
    return all;
}

uint64_t nextBackendId() {
    static uint64_t id = 0;
    return ++id;
}

class VirtualCanBackend final : public CanBackend, public std::enable_shared_from_this<VirtualCanBackend> {
    Loop* loop = nullptr;
    string device;
    bool canFd = false;
    uint64_t id = nextBackendId();
    vector<FilterSpec> filters;
    FrameFn onFrame;
    ErrorFn onError;
    bool closed = false;

public:
    VirtualCanBackend(CanConfig const& config, Loop* loop) :
        loop(loop), device(config.device), canFd(config.can_fd.value)
    {
        filters = FiltersFromConfig(config.filters.value);
    }

    void attach() {
        buses()[device].members.insert(shared_from_this());
    }

    ~VirtualCanBackend() override {
        Close();
    }

    void Send(BusFrame const& frame) override {
        if (closed) {
            Raise("CAN device is closed");
        }
        auto dev = device;
        auto f = frame;
        auto sender = id;
        loop->Post([dev = std::move(dev), f = std::move(f), sender] {
            auto it = buses().find(dev);
            if (it == buses().end()) {
                return;
            }
            vector<std::shared_ptr<VirtualCanBackend>> targets;
            for (auto const& weak: it->second.members) {
                if (auto b = weak.lock()) {
                    targets.push_back(std::move(b));
                }
            }
            for (auto& b: targets) {
                if (b->id == sender || b->closed) {
                    continue;
                }
                if (f.fd && !b->canFd) {
                    continue;
                }
                if (!MatchFilters(b->filters, f)) {
                    continue;
                }
                auto cb = b->onFrame;
                if (cb) {
                    cb(f);
                }
            }
        });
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
        return canFd;
    }

    void Close() override {
        if (closed) {
            return;
        }
        closed = true;
        auto it = buses().find(device);
        if (it != buses().end()) {
            for (auto weak = it->second.members.begin(); weak != it->second.members.end();) {
                auto b = weak->lock();
                if (!b || b.get() == this) {
                    weak = it->second.members.erase(weak);
                } else {
                    ++weak;
                }
            }
            if (it->second.members.empty()) {
                buses().erase(it);
            }
        }
        onFrame = {};
        onError = {};
    }
};

}

std::shared_ptr<CanBackend> openVirtualCan(CanConfig const& config, Loop* loop) {
    auto backend = std::make_shared<VirtualCanBackend>(config, loop);
    backend->attach();
    return backend;
}

}

RADAPTER_BUILTIN_PLUGIN(virtualcan) {
    radapter::can::RegisterCanBackend(radapter, "virtualcan",
        [](radapter::can::CanConfig const& config, radapter::Loop* loop, radapter::Instance*) {
            return radapter::can::openVirtualCan(config, loop);
        });
}
