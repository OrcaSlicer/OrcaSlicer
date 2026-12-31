#pragma once

#include <string>

#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"

namespace Slic3r {

// Identifies the printer a preset's print_host names, so a later edit can tell whether the host
// changed. Empty when the preset names no host. The access code only counts for the Moonraker
// agent, the only one that takes it from the preset.
inline std::string preset_host_target(const std::string& agent_id, const std::string& host, const std::string& port,
                                      const std::string& access_code)
{
    if (host.empty())
        return {};
    std::string target = agent_id + '|' + MachineObject::dev_id_from_address(host, port);
    if (agent_id == MOONRAKER_PRINTER_AGENT_ID)
        target += '|' + access_code;
    return target;
}

} // namespace Slic3r
