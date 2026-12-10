#include "ExtruderHelpers.hpp"

#include "DeviceManager.hpp"
#include "DeviceCore/DevNozzleSystem.h"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "DeviceCore/DevManager.h"
#include "I18N.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "wxExtensions.hpp"

#include <algorithm>
#include <cmath>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/NozzleInventory.hpp>
#include <libslic3r/Config.hpp>
#include <cstddef>
#include <optional>
#include <string>
#include <wx/string.h>
#include <vector>

namespace Slic3r::GUI {
std::string nozzle_volume_short_string(NozzleVolumeType type)
{
    switch (type) {
    case nvtStandard: return "Std";
    case nvtHighFlow: return "HF";
    case nvtTPU285: return "TPU285";
    case nvtTPUHighFlow: return "TPU HF";
    case nvtE3DHighFlow: return "E3D HF";
    case nvtExtraHighFlow: return "XHF";
    default: return "";
    }
}
wxString format_nozzle_spec(const NozzleConfig &config)
{
    if (config.is_empty()) return _L("Empty");
    return config.diameter + " mm " + _L(get_nozzle_volume_type_string(config.volume));
}
std::vector<NozzleConfig> nozzle_configs_of(const ExtruderSlots &slots)
{
    std::vector<NozzleConfig> configs;
    for (const auto &slot : slots) {
        const auto status = slot.status == NozzleSlotStatus::Error ? NozzleStatus::nsError :
                            slot.status == NozzleSlotStatus::Unknown ? NozzleStatus::nsUnknown : NozzleStatus::nsNormal;
        configs.emplace_back(from_u8(slot.diameter), slot.volume_type, status);
    }
    return configs;
}
ExtruderSlots nozzle_slots_of(const std::vector<NozzleConfig> &configs)
{
    ExtruderSlots slots;
    for (const auto &config : configs) {
        const auto status = config.status == NozzleStatus::nsError ? NozzleSlotStatus::Error :
                            config.status == NozzleStatus::nsUnknown ? NozzleSlotStatus::Unknown :
                            config.is_empty() ? NozzleSlotStatus::Empty : NozzleSlotStatus::Normal;
        slots.push_back({into_u8(config.diameter), config.volume, status});
    }
    return slots;
}
bool project_filaments_use_nozzle(const NozzleConfig &nozzle)
{
    const PresetBundle *bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr || !multi_nozzle_diameter_mode_enabled(bundle->project_config)) return false;
    const auto *diameters = bundle->project_config.option<ConfigOptionStrings>("filament_diameter_map");
    const auto *volumes   = bundle->project_config.option<ConfigOptionInts>("filament_volume_map");
    if (diameters == nullptr) return false;
    const std::string wanted = into_u8(nozzle.diameter);
    for (size_t i = 0; i < diameters->values.size(); ++i) {
        if (bundle->is_mixed_filament(i) || diameters->values[i] != wanted) continue;
        const NozzleVolumeType volume = volumes && i < volumes->values.size() ? NozzleVolumeType(volumes->values[i]) : nvtStandard;
        if (volume == nozzle.volume) return true;
    }
    return false;
}
wxString usable_nozzle_diameter(const wxString &wanted, const std::vector<NozzleConfig> &configs)
{
    const auto has = [&](const wxString &diameter) {
        return std::any_of(configs.begin(), configs.end(), [&](const NozzleConfig &config) { return config.diameter == diameter; });
    };
    if (has(wanted)) return wanted;
    // BS keeps the selected diameter while installed, otherwise prefers these standard sizes.
    for (const wxString &diameter : {wxString("0.4"), wxString("0.2"), wxString("0.6"), wxString("0.8")})
        if (has(diameter)) return diameter;
    for (const auto &config : configs)
        if (!config.is_empty()) return config.diameter;
    return wanted;
}
ExtruderSlots collect_rack_slots(const MachineObject *machine, int slot_count)
{
    if (!machine || !machine->GetNozzleSystem() || slot_count <= 1) return {};
    const auto &system = *machine->GetNozzleSystem();
    ExtruderSlots slots(slot_count);
    auto place = [&](int id, const DevNozzle &nozzle) {
        if (id < 0 || id >= slot_count || !nozzle.IsPresent()) return;
        NozzleSlot slot;
        slot.status = nozzle.IsUnknown() ? NozzleSlotStatus::Unknown :
                      nozzle.IsAbnormal() ? NozzleSlotStatus::Error : NozzleSlotStatus::Normal;
        if (std::isfinite(nozzle.GetNozzleDiameter()) && nozzle.GetNozzleDiameter() > 0)
            slot.diameter = float_to_string_decimal_point(nozzle.GetNozzleDiameter(), 1);
        else if (slot.status == NozzleSlotStatus::Normal) slot = {};
        slot.volume_type = DevNozzle::ToNozzleVolumeType(nozzle.GetNozzleFlowType());
        slots[id] = slot;
    };
    // Orca's device protocol has six rack positions 0..5 and the mounted nozzle.
    // The mounted rack nozzle replaces its original position during a tool swap.
    for (const auto &[id, nozzle] : system.GetRackNozzles()) place(nozzle.GetAddrId().value_or(id), nozzle);
    for (const auto &[id, nozzle] : system.GetExtNozzles()) {
        int slot = 0;
        if (nozzle.GetAddrId()) slot = *nozzle.GetAddrId();
        else {
            const auto source = system.GetReplaceNozzleSrc();
            if (source && *source >= 0x10 && *source - 0x10 < slot_count) slot = *source - 0x10;
            else {
                const auto free = std::find_if(slots.begin(), slots.end(), [](const NozzleSlot &entry) { return entry.empty(); });
                slot = free == slots.end() ? 0 : int(free - slots.begin());
            }
        }
        place(slot, nozzle);
    }
    return slots;
}
std::vector<MachineSlot> machine_slots(const MachineObject *machine, int extruder)
{
    if (extruder != 0) return {};
    const auto &inventory = wxGetApp().preset_bundle->nozzle_inventory;
    const auto slots = collect_rack_slots(machine, int(inventory.slots(0).size()));
    std::vector<MachineSlot> result;
    for (const auto &slot : slots)
        result.push_back(slot.status == NozzleSlotStatus::Unknown ? MachineSlot::Unknown :
                         slot.empty() || slot.status == NozzleSlotStatus::Error ? MachineSlot::Blank : MachineSlot::Hotend);
    return result;
}
SlotFace slot_face(const NozzleConfig &config, MachineSlot machine)
{
    if (config.status == NozzleStatus::nsUnknown) return SlotFace::Unknown;
    if (!config.is_empty()) return SlotFace::Hotend;
    if (machine == MachineSlot::Unknown) return SlotFace::Unknown;
    return SlotFace::Empty;
}
MachineNozzleBaseline collect_machine_nozzle_baseline(bool dual)
{
    MachineNozzleBaseline baseline;
    if (dual) return baseline;
    auto *manager = wxGetApp().getDeviceManager();
    auto *machine = manager ? manager->get_selected_machine() : nullptr;
    auto *bundle = wxGetApp().preset_bundle;
    if (!machine || !machine->is_online() || !machine->is_info_ready() ||
        !bundle->nozzle_inventory.active() ||
        bundle->printers.get_edited_preset().config.opt_string("printer_model") != machine->get_show_printer_type()) return baseline;
    baseline.configs[0] = nozzle_configs_of(collect_rack_slots(machine, int(bundle->nozzle_inventory.slots(0).size())));
    baseline.synced = !baseline.configs[0].empty();
    return baseline;
}
} // namespace Slic3r::GUI

