#pragma once

// Has a Moonraker agent do what it does with a printer's answers, without a connection to one.

#include <atomic>
#include <chrono>
#include <cstdint>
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

    // Points the file API at a printer without the GUI connection setup.
    static void set_file_connection(MoonrakerPrinterAgent& agent, const std::string& base_url, std::string dev_id = "printer",
                                    std::string api_key = {})
    {
        std::lock_guard<std::recursive_mutex> lock(agent.connect_mutex);
        agent.device_info.dev_id   = std::move(dev_id);
        agent.device_info.base_url = base_url;
        agent.device_info.api_key  = std::move(api_key);
    }

    // Ends the connection generation, as a reconnect or disconnect does, without touching the UI.
    static void invalidate_file_connection(MoonrakerPrinterAgent& agent)
    {
        std::lock_guard<std::recursive_mutex> lock(agent.connect_mutex);
        const std::uint64_t generation = ++agent.connect_generation;
        agent.file_generation->store(generation, std::memory_order_release);
    }

    // Waits until every detached file operation has finished, without running queued GUI callbacks.
    static bool wait_for_file_operations(MoonrakerPrinterAgent& agent, std::chrono::milliseconds timeout = std::chrono::seconds(10))
    {
        std::unique_lock<std::mutex> lock(agent.fetch_lifecycle_mutex);
        return agent.fetch_done_cv.wait_for(lock, timeout, [&] { return agent.file_operations_in_flight.load() == 0; });
    }
};

} // namespace Slic3r
