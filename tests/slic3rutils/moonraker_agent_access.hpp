#pragma once

// Has a Moonraker agent do what it does with a printer's answers, without a connection to one.

#include <mutex>
#include <set>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "slic3r/Utils/MoonrakerOpcp.hpp"
#include "slic3r/Utils/MoonrakerPrinterAgent.hpp"

namespace Slic3r {

struct MoonrakerPrinterAgentTestAccess
{
    // The printer has these objects and this config.
    static void describe(MoonrakerPrinterAgent& agent, std::set<std::string> objects, nlohmann::json settings)
    {
        agent.m_printer.available = std::move(objects);
        agent.m_settings          = std::move(settings);
        agent.m_printer.config    = MoonrakerOpcp::read_config(agent.m_settings, agent.m_printer.available);
    }

    // The printer sends these readings, and the agent reports them.
    static void report(MoonrakerPrinterAgent& agent, const std::string& dev_id, const nlohmann::json& status)
    {
        agent.update_status_cache(status);
        agent.dispatch_status(dev_id);
    }

    // The OPCP status report the agent would push for its state.
    static nlohmann::json opcp_status(const MoonrakerPrinterAgent& agent)
    {
        std::lock_guard<std::recursive_mutex> lock(agent.payload_mutex);
        return MoonrakerOpcp::status(agent.m_printer)["print"];
    }
};

} // namespace Slic3r
