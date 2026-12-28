#pragma once

// Has a Moonraker agent do what it does with a printer's answers, without a connection to one.

#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "slic3r/Utils/CrealityPrintAgent.hpp"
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

    // The agent reads the spools `reads` tells of, for the reports to come. Returns false when it tells of none.
    static bool store_spools(MoonrakerPrinterAgent& agent, const nlohmann::json& reads)
    {
        if (reads.contains("snapmaker_filament_status")) { // As read_filament_systems() does
            std::vector<MoonrakerPrinterAgent::AmsTrayData> trays;
            int max_lane_index = 0;
            if (!MoonrakerPrinterAgent::print_task_config_trays(reads.at("snapmaker_filament_status"), trays, max_lane_index))
                throw std::runtime_error("This test cannot play the snapmaker_filament_status: it tells of no tool");
            agent.build_external_payload(trays, true, &MoonrakerPrinterAgent::resolve_preset_tray_ids);
            return true;
        }
        if (reads.contains("cfs_boxs_info")) { // As CrealityPrintAgent::read_cfs() does
            std::vector<CrealityPrintAgent::CFSSlot> slots;
            int units = 0;
            std::string error;
            if (!CrealityPrintAgent::parse_cfs_response(reads.at("cfs_boxs_info").get<std::string>(), slots, units, error))
                throw std::runtime_error("This test cannot play the cfs_boxs_info: " + error);
            if (units == 0) // The agent then asks for the spools as the Moonraker agent does
                throw std::runtime_error("This test cannot play the cfs_boxs_info: no active box");
            auto trays = CrealityPrintAgent::cfs_trays(slots, units, nullptr);
            // Taken as given here: the app has a preset for each known material.
            for (auto& tray : trays)
                if (!tray.tray_type.empty() && tray.tray_info_idx.empty())
                    tray.tray_info_idx = "stand-in";
            agent.build_ams_payload("CFS", units, units * 4 - 1, trays, true);
            return true;
        }
        return false;
    }
};

} // namespace Slic3r
