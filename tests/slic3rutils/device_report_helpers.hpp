#pragma once

// Shared setup helpers for tests that build a canonical device status report (nozzle rack, hotends
// and mounting) directly through the DeviceCore parsers, without a running app.

#include <map>
#include <utility>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <wx/timer.h>

#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/DeviceManager.hpp"

namespace Slic3r::test {

// Sets the rack topology: a direct-connected rack feeds each hotend from its own AMS slot,
// while a shared rack (H2C) takes hotends from either.
inline void set_rack_topology(MachineObject& obj, bool direct, int positions = 5)
{
    nlohmann::json position_list = nlohmann::json::array();
    for (int id = 0; id < positions; ++id)
        position_list.push_back({{"id", id}, {"tools", {"T0"}}});
    nlohmann::json rack = {{"id", "rack0"}, {"kind", direct ? "direct" : "shared"}, {"positions", position_list}};
    obj.GetNozzleSystem()->ParseOpcpRackTopology(nlohmann::json{{"nozzle_racks", nlohmann::json::array({rack})}});
}

inline bool parse_opcp_extruders(MachineObject& obj, int count, int mounted_nozzle)
{
    nlohmann::json info = nlohmann::json::array();
    for (int id = 0; id < count; ++id) {
        const bool mounted = id == 0 && mounted_nozzle >= 0;
        info.push_back({{"id", id},
                        {"temp", 0},
                        {"info", mounted ? 1 << 3 : 0},
                        {"snow", 65535},
                        {"star", 65535},
                        {"spre", 65535},
                        {"hnow", mounted ? mounted_nozzle : 0}});
    }
    return ExtderSystemParser::ParseOpcp(nlohmann::json{{"state", count}, {"info", info}}, obj.GetExtderSystem());
}

// A canonical device.nozzle with one nozzle at each occupied position; `occupied` maps rack
// position to nozzle id, and positions not listed are empty.
inline nlohmann::json opcp_nozzle_report(const std::map<int, int>& occupied)
{
    nlohmann::json info = nlohmann::json::array();
    nlohmann::json positions = nlohmann::json::array();
    for (const auto& [position, nozzle] : occupied) {
        info.push_back({{"id", nozzle},
                        {"diameter", 0.4},
                        {"type", "HS01"},
                        {"home_position", {{"rack_id", "rack0"}, {"position_id", position}}}});
    }
    for (int position = 0; position < 7; ++position) {
        nlohmann::json entry = {{"id", position}, {"occupied", false}, {"connected", true}};
        if (const auto it = occupied.find(position); it != occupied.end()) {
            entry["occupied"]  = true;
            entry["nozzle_id"] = it->second;
        }
        positions.push_back(std::move(entry));
    }
    nlohmann::json rack = {{"id", "rack0"},
                           {"position", "center"},
                           {"state", "idle"},
                           {"calibrated", true},
                           {"positions", positions}};
    return nlohmann::json{{"info", info}, {"racks", nlohmann::json::array({rack})}};
}

inline void parse_device_report(MachineObject& obj, const nlohmann::json& nozzle, int extruder_count, int mounted_nozzle)
{
    REQUIRE(DevNozzleSystemParser::ParseOpcp(nozzle, obj.GetNozzleSystem()));
    REQUIRE(parse_opcp_extruders(obj, extruder_count, mounted_nozzle));
    DevNozzleSystemParser::MountOpcp(obj.GetNozzleSystem(), obj.GetExtderSystem()->GetOpcpMountedNozzles());
}

} // namespace Slic3r::test
