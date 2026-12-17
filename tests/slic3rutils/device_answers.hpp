#pragma once

// What the device layer answers for one printer, as one JSON value: the helpers screens ask, the
// units and their slots, the external spools and the tools. A test stores it for a recorded
// report, so a change to how the device layer decides any of these shows up as a changed answer.

#include <string>

#include <nlohmann/json.hpp>

#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/DeviceManager.hpp"

namespace Slic3r::GUI::test {

inline nlohmann::json device_answers(MachineObject& obj)
{
    using nlohmann::json;
    json answers;
    answers["is_opcp"]              = obj.is_opcp();
    answers["is_bbl_agent_printer"] = obj.is_bbl_agent_printer();
    answers["knows_own_agent"]      = obj.knows_own_agent();

    json& helpers                              = answers["helpers"];
    helpers["offers_part_skip"]                = obj.offers_part_skip();
    helpers["offers_tool_switch"]              = obj.offers_tool_switch();
    helpers["allows_slot_edit_while_printing"] = obj.allows_slot_edit_while_printing();
    helpers["supports_extrusion_cali"]         = obj.supports_extrusion_cali();
    helpers["selects_pa_entry"]                = obj.selects_pa_entry();
    helpers["is_nozzle_flow_type_supported"]   = obj.is_nozzle_flow_type_supported();
    helpers["shows_chamber_temp"]              = obj.shows_chamber_temp();
    helpers["offers_camera_recording"]         = obj.offers_camera_recording();
    helpers["checks_timelapse_storage"]        = obj.checks_timelapse_storage(true);
    helpers["printer_uses_filament_mapping"]   = obj.printer_uses_filament_mapping();
    helpers["can_skip_air_purification"]       = obj.can_skip_air_purification();
    helpers["reports_tool_block"]              = obj.reports_tool_block();
    helpers["probed_when_silent"]              = obj.probed_when_silent();
    helpers["job_blocks_tool_switch"]          = obj.job_blocks_tool_switch();

    const int tool_count     = obj.GetExtderSystem()->GetTotalExtderCount();
    answers["tools"]["count"] = tool_count;
    json& display_order       = answers["tools"]["display_order"];
    display_order             = json::array();
    for (int i = 0; i < tool_count; ++i)
        display_order.push_back(obj.device_tool_for_display_index(i));

    json& nozzles = answers["nozzles"];
    nozzles       = json::array();
    for (const auto& [id, nozzle] : obj.GetNozzleSystem()->GetExtNozzles())
        nozzles.push_back({{"id", id}, {"logic_extruder", nozzle.GetLogicExtruderId()}, {"extruder", nozzle.GetExtruderId()}});

    json& units = answers["units"];
    units       = json::array();
    for (const auto& [id, unit] : obj.GetFilaSystem()->GetAmsList()) {
        json trays = json::array();
        for (const auto& [tray_id, tray] : unit->GetTrays())
            trays.push_back(tray_id);
        units.push_back({{"id", id},
                         {"type", static_cast<int>(unit->GetAmsType())},
                         {"slot_count", unit->GetSlotCount()},
                         {"trays", trays},
                         {"extruder", unit->GetExtruderId()},
                         {"bound_extruders", unit->GetBindedExtruderSet()},
                         {"remote_dry", unit->IsSupportRemoteDry(&obj)},
                         {"can_stop_drying", unit->CanStopDrying(&obj)}});
    }

    json& index_map = answers["tray_index_map"];
    index_map       = json::object();
    for (const auto& [index, slot] : obj.GetFilaSystem()->GetTrayIndexMap())
        index_map[std::to_string(index)] = {slot.first, slot.second};

    json& spools = answers["external_spools"];
    spools       = json::array();
    for (const DevAmsTray& tray : obj.vt_slot)
        spools.push_back({{"id", tray.id}, {"type", tray.m_fila_type}, {"placeholder", tray.is_slot_placeholder}});

    json& virtual_ids = answers["virtual_slot_ids"];
    virtual_ids       = json::array();
    for (int id = 0; id <= 255; ++id)
        if (devPrinterUtil::IsVirtualSlot(id))
            virtual_ids.push_back(id);

    return answers;
}

} // namespace Slic3r::GUI::test
