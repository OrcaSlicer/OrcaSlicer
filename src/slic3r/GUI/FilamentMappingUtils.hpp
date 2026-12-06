#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "libslic3r/ProjectTask.hpp"
#include "slic3r/Utils/SeMmLaneMapping.hpp"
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

// True when the normalized ams_mapping2 carries any entry the serializer would
// put on the wire: every integer pair except the {255,255} unmatched sentinel,
// external slots ({255,0}/{254,0}) included. This mirrors
// OrcaPrinterAgent::build_filament_mapping exactly. It is not a tool map: a
// printer that only advertises tool_mapping still refuses this selection in the
// agent, because an AMS slot is not a printer tool.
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
        // Compare without narrowing: a malformed value that does not fit an int
        // must be left for the agent's fail-closed validation, not throw here.
        auto is_255 = [](const nlohmann::json& value) {
            if (value.is_number_unsigned())
                return value.get<std::uint64_t>() == 255;
            return value.get<std::int64_t>() == 255;
        };
        if (is_255(*ams_id_it) && is_255(*slot_id_it))
            continue; // unmatched/unused sentinel: the serializer drops it
        return true;
    }
    return false;
}

// A device with no AMS units can be a single-tool printer whose automatic
// mapping force-selects the one external spool for every filament
// (DevMapping.cpp). That is not a lane choice, so legacy SEMM behavior clears
// it before the capability gate. A toolchanger (or unknown topology) may have
// intentional per-tool external selections, so its caller passes
// `preserve_external` when filament_mapping is advertised and keeps them.
inline void drop_forced_external_selection(bool device_has_ams, bool preserve_external,
                                           std::string& ams_mapping2)
{
    if (!device_has_ams && !preserve_external)
        ams_mapping2.clear();
}

// A filament is mapped only when both addresses are present and are not the
// canonical {255,255} unmatched sentinel. The sentinel is what the agent
// serializer drops, so counting it as a target would hide a used filament that
// is actually unmapped. The external-spool pair {255,0} is a real target.
inline bool filament_has_mapped_target(const FilamentInfo& filament)
{
    const int ams_id  = filament.get_ams_id();
    const int slot_id = filament.get_slot_id();
    if (ams_id < 0 || slot_id < 0)
        return false;
    return !(ams_id == 255 && slot_id == 255);
}

// A used filament with no target would be silently dropped from the wire
// mapping, so the print must be refused rather than run the wrong material.
// m_ams_mapping_result carries exactly the filaments the slice uses.
inline bool has_used_filament_without_target(const std::vector<FilamentInfo>& result)
{
    for (const auto& f : result) {
        if (!filament_has_mapped_target(f))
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
        if (filament_has_mapped_target(f))
            return true;
    }
    return false;
}


// A lane selection is an AMS mapping. On a positively established one-tool
// (SEMM) topology the dialog may offer the lane selection when either contract
// is advertised; the agent encodes it as tool_mapping using the confirmed
// AMS-slot-n -> T<n> assumption. On a toolchanger, and on unknown topology, the
// lane selection needs the slot contract (filament_mapping); the tool dropdown
// is a separate choice governed by tool_mapping alone. Unknown topology is never
// treated as SEMM.
inline bool accepts_print_mapping(bool filament_mapping, bool tool_mapping, bool single_tool_topology)
{
    return single_tool_topology ? (filament_mapping || tool_mapping) : filament_mapping;
}

// Refusal reason for a printer agent that serializes lane selection into
// print.gcode_file's per-print mapping field.
enum class MappingSendError {
    none,        // no refusal; ams_mapping2 is normalized for send
    unsupported, // a lane selection is engaged but cannot be encoded for this printer
    incomplete,  // a used filament has no target while others do
};

// Applies the send-time AMS selection policy and normalizes ams_mapping2 in
// place. Agents that do not speak either mapping contract keep their legacy
// payload untouched. A selection the agent cannot encode exactly is refused
// here as far as the shared rules allow, so the user sees it before upload; the
// agent remains the final defensive gate.
inline MappingSendError prepare_filament_mapping_for_send(MachineObject* obj,
                                                          std::string& ams_mapping2,
                                                          const std::vector<FilamentInfo>& mapping_result)
{
    if (!obj || !obj->printer_uses_filament_mapping())
        return MappingSendError::none;

    // A device with no AMS units can auto-fill its single external spool. That
    // is a forced SEMM selection, not a lane choice. A toolchanger or unknown
    // topology with filament_mapping may have intentional per-tool external
    // selections, so keep them.
    const bool filament_mapping = obj->printer_supports_feature("filament_mapping");
    const bool tool_mapping     = obj->printer_supports_feature("tool_mapping");
    const bool single_tool      = obj->printer_supports_feature("single_tool_topology");
    drop_forced_external_selection(obj->HasAms(), /*preserve_external=*/!single_tool && filament_mapping,
                                   ams_mapping2);

    const bool engaged = has_engaged_filament_mapping(ams_mapping2);

    if (!accepts_print_mapping(filament_mapping, tool_mapping, single_tool) && engaged)
        return MappingSendError::unsupported;

    // A SEMM connector encodes the lane selection as tool_mapping, so validate
    // the exact lane->tool translation here. External-spool, multi-box and
    // malformed selections would otherwise pass this gate and fail only after
    // upload.
    if (single_tool && tool_mapping && !ams_mapping2.empty() && !parse_se_mm_lane_mapping(ams_mapping2).ok)
        return MappingSendError::unsupported;

    if (has_any_mapped_target(mapping_result) && has_used_filament_without_target(mapping_result))
        return MappingSendError::incomplete;
    return MappingSendError::none;
}

} // namespace GUI
} // namespace Slic3r
