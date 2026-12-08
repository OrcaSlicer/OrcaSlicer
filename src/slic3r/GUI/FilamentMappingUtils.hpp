#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "libslic3r/ProjectTask.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevFilaSwitch.h"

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
// `has_user_selection` says whether the user actually picked a different slot for
// at least one filament. For the filament_mapping dialect, no user choice means the
// printer's own tool assignment is authoritative: the serialized map is cleared so
// print.gcode_file carries no filament_mapping at all, and no mapping-only gate may
// refuse that default send. Once a slot was changed, the selections are sent and the
// existing unsupported/incomplete guards still apply.
inline MappingSendError prepare_filament_mapping_for_send(MachineObject* obj,
                                                          std::string& ams_mapping2,
                                                          const std::vector<FilamentInfo>& mapping_result,
                                                          bool has_user_selection = true)
{
    if (!obj || !obj->printer_uses_filament_mapping())
        return MappingSendError::none;

    if (!has_user_selection) {
        // Clear the whole serialized map instead of emitting sentinel entries: an
        // empty string is what makes the agent omit the field, not an array that
        // happens to contain only {255,255}.
        ams_mapping2.clear();
        return MappingSendError::none;
    }

    // A device with no AMS units has one source, the external spool:
    // auto-mapping force-selects it, which is not a lane choice. Drop it before
    // the capability gate so it cannot refuse a print nobody mapped.
    drop_forced_external_selection(obj->HasAms(), ams_mapping2);

    if (!printer_supports_per_print_mapping(obj) && has_engaged_filament_mapping(ams_mapping2))
        return MappingSendError::unsupported;
    if (has_any_mapped_target(mapping_result) && has_used_filament_without_target(mapping_result))
        return MappingSendError::incomplete;
    return MappingSendError::none;
}

} // namespace GUI
} // namespace Slic3r
