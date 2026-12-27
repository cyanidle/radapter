#include "gui_state.hpp"
#include <QObject>
#include <unordered_map>

namespace radapter::gui {

namespace {
std::unordered_map<Instance*, InstanceGuiState> states;
}

static void dropGuiState(Instance* inst)
{
    auto it = states.find(inst);
    if (it == states.end()) {
        return;
    }
    if (it->second.recordFilter) {
        delete it->second.recordFilter.data();
    }
    states.erase(it);
}

InstanceGuiState& GuiState(Instance* inst)
{
    auto [it, inserted] = states.try_emplace(inst);
    if (inserted) {
        // the state owns Qt objects tied to this instance; drop them with it
        inst->sigDestroyed.connect([inst]{ dropGuiState(inst); });
    }
    return it->second;
}

}
