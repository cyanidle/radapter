#include "can_backend.hpp"
#include "radapter/logs.hpp"

namespace radapter::can {

std::shared_ptr<CanBackend> openSocketCan(CanConfig const& config, Loop* loop, Instance* inst);
std::shared_ptr<CanBackend> openVirtualCan(CanConfig const& config, Loop* loop, Instance* inst);

bool MatchFilters(vector<FilterSpec> const& filters, BusFrame const& frame) {
    if (filters.empty()) {
        return true;
    }
    for (auto const& f: filters) {
        if (f.type == CanFrameType::data && frame.type != CanRxFrameType::data) continue;
        if (f.type == CanFrameType::request && frame.type != CanRxFrameType::request) continue;
        if (f.type == CanFrameType::error && frame.type != CanRxFrameType::error) continue;
        if (f.match == CanFilterMatch::normal && frame.extended) continue;
        if (f.match == CanFilterMatch::extended && !frame.extended) continue;
        if ((frame.id & f.mask) != (f.id & f.mask)) continue;
        return true;
    }
    return false;
}

vector<FilterSpec> FiltersFromConfig(vector<CanFilter> const& filters) {
    vector<FilterSpec> out;
    out.reserve(filters.size());
    for (auto const& f: filters) {
        FilterSpec spec;
        spec.match = f.match.value;
        spec.type = f.type.value;
        spec.id = uint32_t(f.id);
        spec.mask = uint32_t(f.mask);
        out.push_back(spec);
    }
    return out;
}

vector<string> CanBackendPlugins() {
#if defined(__linux__)
    return {"socketcan", "virtualcan"};
#else
    return {"virtualcan"};
#endif
}

std::shared_ptr<CanBackend> OpenCanBackend(CanConfig const& config, Loop* loop, Instance* inst) {
    if (config.plugin == "virtualcan") {
        return openVirtualCan(config, loop, inst);
    }
    if (config.plugin == "socketcan") {
        return openSocketCan(config, loop, inst);
    }
    Raise("Could not create CAN worker: unknown plugin '{}'.\nAvailable plugins: [{}]",
          config.plugin, fmt::join(CanBackendPlugins(), ", "));
}

}
