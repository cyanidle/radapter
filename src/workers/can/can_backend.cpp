#include "can_backend.hpp"
#include "instance_impl.hpp"
#include "radapter/logs.hpp"

namespace radapter::can {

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

void RegisterCanBackend(Instance* inst, string_view name, CanBackendFactory factory) {
    inst->_GetPrivate()->canBackends.Register(name, std::move(factory));
}

vector<string> CanBackendNames(Instance* inst) {
    return inst->_GetPrivate()->canBackends.Names();
}

std::shared_ptr<CanBackend> OpenCanBackend(Instance* inst, CanConfig const& config, Loop* loop) {
    auto const* factory = inst->_GetPrivate()->canBackends.Find(config.plugin);
    if (!factory) {
        Raise("Could not create CAN worker: unknown plugin '{}'.\nAvailable plugins: [{}]",
              config.plugin, fmt::join(CanBackendNames(inst), ", "));
    }
    return (*factory)(config, loop, inst);
}

}
