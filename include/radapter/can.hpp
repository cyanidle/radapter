#pragma once
#include "radapter/common.hpp"
#include "radapter/worker.hpp"
#include <future/move_func.hpp>
#include <functional>
#include <memory>

namespace radapter {

class Loop;

namespace can {

enum class CanFrameType
{
    data,
    request,
    error,
};

RAD_DESCRIBE(CanFrameType) {
    RAD_ENUM(data);
    RAD_ENUM(request);
    RAD_ENUM(error);
}

enum class CanRxFrameType
{
    data,
    request,
    error,
    unknown,
    invalid,
};

RAD_DESCRIBE(CanRxFrameType) {
    RAD_ENUM(data);
    RAD_ENUM(request);
    RAD_ENUM(error);
    RAD_ENUM(unknown);
    RAD_ENUM(invalid);
}

struct CanFrame {
    Value frame_id;
    Value payload;
    WithDefault<bool> extended_id = false;
    WithDefault<bool> can_fd = false;
    WithDefault<bool> bitrate_switch = false;
    WithDefault<CanRxFrameType> frame_type = CanRxFrameType::data;
};

RAD_DESCRIBE(CanFrame) {
    RAD_MEMBER(frame_id);
    RAD_MEMBER(payload);
    RAD_MEMBER(extended_id);
    RAD_MEMBER(can_fd);
    RAD_MEMBER(bitrate_switch);
    RAD_MEMBER(frame_type);
}

enum class CanFilterMatch
{
    normal,
    extended,
    both,
};

RAD_DESCRIBE(CanFilterMatch) {
    RAD_ENUM(both);
    RAD_ENUM(normal);
    RAD_ENUM(extended);
}

struct CanFilter {
    WithDefault<CanFilterMatch> match = CanFilterMatch::both;
    WithDefault<CanFrameType> type = CanFrameType::data;
    int64_t id;
    int64_t mask;
};

RAD_DESCRIBE(CanFilter) {
    RAD_MEMBER(match);
    RAD_MEMBER(type);
    RAD_MEMBER(id);
    RAD_MEMBER(mask);
}

struct CanConfig : WorkerConfig {
    string plugin;
    string device;
    WithDefault<std::vector<CanFilter>> filters;
    std::optional<uint64_t> bitrate;
    WithDefault<bool> can_fd = false;
    std::optional<uint64_t> data_bitrate;
};

RAD_DESCRIBE(CanConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(plugin);
    RAD_MEMBER(device);
    RAD_MEMBER(filters);
    RAD_MEMBER(bitrate);
    RAD_MEMBER(can_fd);
    RAD_MEMBER(data_bitrate);
}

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

class RADAPTER_API CanBackend {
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

using CanBackendFactory = fut::MoveFunc<std::shared_ptr<CanBackend>(CanConfig const&, Loop*, Instance*)>;

bool RADAPTER_API MatchFilters(vector<FilterSpec> const& filters, BusFrame const& frame);
vector<FilterSpec> RADAPTER_API FiltersFromConfig(vector<CanFilter> const& filters);

void RADAPTER_API RegisterCanBackend(Instance* inst, string_view name, CanBackendFactory factory);
std::shared_ptr<CanBackend> RADAPTER_API OpenCanBackend(Instance* inst, CanConfig const& config, Loop* loop);
vector<string> RADAPTER_API CanBackendNames(Instance* inst);

}

}
