#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r {

struct DevAgentListEntry
{
    size_t index;  // position in the input list
    bool   usable; // the printer can be selected
};

// Orders printers for a list that mixes several printer agents: the preferred agent's printers first,
// then each other registered agent in registration order, then printers of unknown agents. The
// order inside one agent is kept. A printer is usable when it belongs to the preferred agent, or, when
// all_usable is set (cross-agent selection), to any registered agent: a printer of an unknown agent never
// is. With all_usable, a printer that names no agent belongs to the preferred agent, as printers saved
// before they were split by agent do; without it, it is one of an unknown agent.
inline std::vector<DevAgentListEntry> order_printers_by_agent(const std::vector<std::string>& agent_ids,
                                                              const std::string&              preferred_agent_id,
                                                              const std::vector<std::string>& registration_order,
                                                              bool                            all_usable)
{
    auto rank = [&](const std::string& id) -> size_t {
        if (id == preferred_agent_id)
            return 0;
        auto it = std::find(registration_order.begin(), registration_order.end(), id);
        return 1 + static_cast<size_t>(it - registration_order.begin());
    };

    auto owner = [&](size_t i) -> const std::string& {
        return agent_ids[i].empty() && all_usable ? preferred_agent_id : agent_ids[i];
    };

    std::vector<DevAgentListEntry> result;
    result.reserve(agent_ids.size());
    auto registered = [&](const std::string& id) {
        return std::find(registration_order.begin(), registration_order.end(), id) != registration_order.end();
    };
    for (size_t i = 0; i < agent_ids.size(); ++i) {
        const std::string& id = owner(i);
        result.push_back({i, all_usable ? !id.empty() && registered(id) : id == preferred_agent_id});
    }
    std::stable_sort(result.begin(), result.end(), [&](const DevAgentListEntry& a, const DevAgentListEntry& b) {
        return rank(owner(a.index)) < rank(owner(b.index));
    });
    return result;
}

// True when the printer preset and the connected printer name different printer agents.
inline bool printer_agent_mismatch(const std::string& preset_agent_id, const std::string& printer_agent_id)
{
    return !preset_agent_id.empty() && !printer_agent_id.empty() && preset_agent_id != printer_agent_id;
}

} // namespace Slic3r
