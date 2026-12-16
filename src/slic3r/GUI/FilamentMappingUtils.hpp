#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectTask.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevFilaSwitch.h"
#include "DeviceCore/ToolDisplayOrder.hpp"

namespace Slic3r {
namespace GUI {

// An unknown switch output is treated as potentially connected until the device reports it.
inline bool switch_blocks_external_spool(MachineObject* obj, int tool)
{
    if (!obj || !obj->GetFilaSwitch() || !obj->GetFilaSwitch()->IsInstalled())
        return false;
    const auto a = obj->GetFilaSwitch()->GetOutA_ExtruderId();
    const auto b = obj->GetFilaSwitch()->GetOutB_ExtruderId();
    return !a || !b || *a == tool || *b == tool;
}

// True when the normalized ams_mapping2 carries any entry the agent's serializer
// would put on the wire: every integer pair except the {255,255} unmatched
// sentinel, external slots ({255,0}/{254,0}) included. This mirrors
// OrcaPrinterAgent::build_filament_mapping exactly, so the GUI gate and the
// agent gate agree; a mismatch lets an entry reach the agent and be refused late
// with a generic publish error instead of the designed message.
inline bool has_engaged_filament_mapping(const std::string& ams_mapping2)
{
    const nlohmann::json mapping = nlohmann::json::parse(ams_mapping2, nullptr, false);
    if (mapping.is_discarded() || !mapping.is_array())
        return false;
    for (const auto& entry : mapping) {
        if (!entry.is_object())
            continue;
        const auto ams_id_it  = entry.find("ams_id");
        const auto slot_id_it = entry.find("slot_id");
        if (ams_id_it == entry.end() || slot_id_it == entry.end())
            continue;
        if (!ams_id_it->is_number_integer() || !slot_id_it->is_number_integer())
            continue;
        if (ams_id_it->get<int>() == 255 && slot_id_it->get<int>() == 255)
            continue; // unmatched/unused sentinel: the serializer drops it
        return true;
    }
    return false;
}

// A device with no AMS units has a single source: the external spool. OrcaSlicer's
// auto-mapping force-selects it for every filament (DevMapping.cpp), but that is not
// a lane choice: keep it out of the send gate and off print.gcode_file.
inline void drop_forced_external_selection(bool device_has_ams, std::string& ams_mapping2)
{
    if (!device_has_ams)
        ams_mapping2.clear();
}

// The device tool of each of a printer preset's logical tools: its physical_extruder_map, completed
// for its nozzle count.
inline std::vector<int> device_tool_map(const DynamicPrintConfig& config)
{
    const auto* nozzles = config.option<ConfigOptionFloats>("nozzle_diameter");
    return effective_physical_extruder_map(config.option<ConfigOptionInts>("physical_extruder_map"),
                                           nozzles ? static_cast<int>(nozzles->values.size()) : 0)
        .values;
}

// The tool of a printer with `tool_count` tools that prints filament `filament_id` (0-based): tool 0
// on a one-tool printer, else the filament's logical tool in the 1-based `filament_map` routed
// through `tool_map` (device_tool_map). -1 when that names no tool the printer has.
inline int filament_device_tool(const std::vector<int>& filament_map, const std::vector<int>& tool_map, int filament_id, int tool_count)
{
    if (tool_count == 1)
        return 0;
    const int tool = resolve_filament_device_id(filament_id, filament_map, tool_map);
    return tool >= 0 && tool < tool_count ? tool : -1;
}

// Whether automatic mapping offers a tool's external spool beside the units that feed it. Bambu offers
// it only to a tool no AMS feeds; an OPCP printer feeds a filament from any slot that reaches its tool,
// the tool's spool holder included (OPCP 06, Per-print filament mapping).
inline bool auto_mapping_offers_external_spool(const MachineObject* obj, bool tool_has_ams)
{
    return !tool_has_ams || (obj && obj->is_opcp());
}

// Whether the manual slot picker offers each filament only the slots that reach its tool. Bambu's
// one- and two-tool printers keep their left and right panels; an OPCP printer filters at every tool
// count, since a unit's lanes may reach different tools, and one that reports a single tool, more
// than 15 included, prints with tool 0 (OPCP 06, Units and Slot identity).
inline bool manual_mapping_filters_by_tool(const MachineObject* obj, int tool_count, std::size_t display_nozzle_count)
{
    return (obj && obj->is_opcp()) || tool_count > 2 || display_nozzle_count > 2;
}

// A user changes the per-filament slot assignment only when the picked AMS/slot
// address differs from the one currently shown. The tray index is topology
// dependent (AMS count/order), so it must not decide this. Opening the picker or
// re-clicking the current slot is not a change; changing back is still a change
// relative to the current target.
inline bool manual_mapping_selection_changed(const FilamentInfo& current,
                                             const std::string& ams_id,
                                             const std::string& slot_id)
{
    return current.ams_id != ams_id || current.slot_id != slot_id;
}

// The per-print mapping capability is advertised per transport: LAN puts the map
// on print.gcode_file.filament_mapping, Cloud on print.project_file. Accept either
// at the GUI gate; the transport agent enforces the one it actually sends.
inline bool printer_supports_per_print_mapping(const MachineObject* obj)
{
    return obj && (obj->printer_supports_feature("filament_mapping") ||
                   obj->printer_supports_feature("project_file_mapping"));
}

// Whether the printer takes a mapping on the transport this print goes by: filament_mapping
// for a LAN start, project_file_mapping for a Cloud one.
inline bool printer_takes_mapping_on_its_transport(const MachineObject* obj)
{
    return obj && obj->printer_supports_feature(obj->is_lan_mode_printer() ? "filament_mapping" : "project_file_mapping");
}

// Whether an OPCP start carries the print dialog's mapping even when the user picked no slot: the
// printer reports a box and takes a mapping on this transport (OPCP 06, What the Slicer sends).
// Otherwise the start goes unmapped and the tool numbers decide.
inline bool sends_automatic_filament_mapping(MachineObject* obj)
{
    return obj && obj->printer_uses_filament_mapping() && obj->HasAms() && printer_takes_mapping_on_its_transport(obj);
}

// A used filament with no target would be silently dropped from the wire
// mapping, so the print must be refused rather than run the wrong material.
// m_ams_mapping_result carries exactly the filaments the slice uses.
inline bool has_used_filament_without_target(const std::vector<FilamentInfo>& result)
{
    for (const auto& f : result) {
        if (f.get_ams_id() < 0 || f.get_slot_id() < 0)
            return true;
    }
    return false;
}

// True when at least one used filament already has a target. The used-unmapped
// refusal applies to a partially mapped print; a print with no mapping at all
// is handled by the existing all-invalid send-path flow.
inline bool has_any_mapped_target(const std::vector<FilamentInfo>& result)
{
    for (const auto& f : result) {
        if (f.get_ams_id() >= 0 && f.get_slot_id() >= 0)
            return true;
    }
    return false;
}


// Refusal reason for a printer agent that serializes lane selection into
// print.gcode_file's per-print filament_mapping field.
enum class MappingSendError {
    none,        // no refusal; ams_mapping2 is normalized for send
    unsupported, // a mapping is engaged but the connector did not advertise it
    incomplete,  // a used filament has no target while others do
};

// Applies the send-time mapping policy and normalizes ams_mapping2 in place.
// Agents that do not speak filament_mapping keep their legacy payload untouched.
// An OPCP start carries the mapping the print dialog shows, automatic or picked
// (OPCP 06, What the Slicer sends): one entry per used filament, never a map that
// covers only some of them, and nothing to a printer with no box. When the printer
// does not take a mapping on this transport, an automatic mapping is dropped and the
// start goes unmapped, while a slot the user picked is refused rather than silently
// dropped. `has_user_selection` says whether the user picked a different slot for at
// least one filament.
inline MappingSendError prepare_filament_mapping_for_send(MachineObject* obj,
                                                          std::string& ams_mapping2,
                                                          const std::vector<FilamentInfo>& mapping_result,
                                                          bool has_user_selection = true)
{
    if (!obj || !obj->printer_uses_filament_mapping())
        return MappingSendError::none;

    // A device with no AMS units has one source per tool, its external spool:
    // auto-mapping force-selects it, which is not a lane choice. Drop it before
    // the capability gate so it cannot refuse a print nobody mapped.
    drop_forced_external_selection(obj->HasAms(), ams_mapping2);

    if (!has_user_selection && (ams_mapping2.empty() || !printer_takes_mapping_on_its_transport(obj))) {
        // Clear the whole serialized map instead of emitting sentinel entries: an
        // empty string is what makes the agent omit the field, not an array that
        // happens to contain only {255,255}.
        ams_mapping2.clear();
        return MappingSendError::none;
    }

    if (!printer_supports_per_print_mapping(obj) && has_engaged_filament_mapping(ams_mapping2))
        return MappingSendError::unsupported;
    if (has_any_mapped_target(mapping_result) && has_used_filament_without_target(mapping_result))
        return MappingSendError::incomplete;
    return MappingSendError::none;
}

} // namespace GUI
} // namespace Slic3r
