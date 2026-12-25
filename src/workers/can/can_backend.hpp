#pragma once

#include "canframe.hpp"
#include "radapter/common.hpp"
#include <functional>
#include <memory>

namespace radapter {

class Loop;

namespace can {

struct BusFrame {
    uint32_t id = 0;
    bool extended = false;
    bool fd = false;
    bool brs = false;
    CanRxFrameType type = CanRxFrameType::data;
    vector<uint8_t> payload;
};

struct FilterSpec {
    CanFilterMatch match = CanFilterMatch::both;
    CanFrameType type = CanFrameType::data;
    uint32_t id = 0;
    uint32_t mask = 0;
};

class CanBackend {
public:
    using FrameFn = std::function<void(BusFrame const&)>;
    using ErrorFn = std::function<void(string const&)>;

    virtual ~CanBackend() = default;

    virtual void Send(BusFrame const& frame) = 0;
    virtual void SetFilters(vector<FilterSpec> const& filters) = 0;
    virtual vector<FilterSpec> const& Filters() const = 0;
    virtual void SetOnFrame(FrameFn fn) = 0;
    virtual void SetOnError(ErrorFn fn) = 0;
    virtual bool CanFd() const = 0;
    virtual void Close() = 0;
};

bool MatchFilters(vector<FilterSpec> const& filters, BusFrame const& frame);
vector<FilterSpec> FiltersFromConfig(vector<CanFilter> const& filters);

std::shared_ptr<CanBackend> OpenCanBackend(CanConfig const& config, Loop* loop, Instance* inst);
vector<string> CanBackendPlugins();

class ICanWorker : public Worker
{
    Q_OBJECT
public:
    using Worker::Worker;

    virtual bool CanFd() const = 0;
    virtual void SendFrame(BusFrame const& frame) = 0;
    virtual void SetFilters(vector<FilterSpec> const& filters) = 0;
    virtual vector<FilterSpec> const& Filters() const = 0;
signals:
    void gotFrame(BusFrame const& frame);
};

}

}

Q_DECLARE_METATYPE(radapter::can::BusFrame)
