#pragma once

#include "libslic3r/NozzleInventory.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <string>
#include <utility>
#include <vector>
#include <wx/string.h>

namespace Slic3r {
class MachineObject;
namespace GUI {
enum class NozzleStatus { nsNormal, nsError, nsUnknown };
struct NozzleConfig {
    wxString diameter;
    NozzleVolumeType volume = nvtStandard;
    NozzleStatus status = NozzleStatus::nsNormal;
    std::vector<std::pair<int, int>> ams_slots;
    bool has_bind_ams = false;
    NozzleConfig() = default;
    NozzleConfig(const wxString &d, NozzleVolumeType v, NozzleStatus s = NozzleStatus::nsNormal)
        : diameter(d), volume(v), status(s) {}
    bool is_empty() const { return diameter.empty(); }
};
// Whether a filament of the project is set to this nozzle in the multi-diameter mode (Studio:
// project_filaments_use_nozzle). Always false outside that mode, where filaments name no nozzle.
bool project_filaments_use_nozzle(const NozzleConfig &nozzle);
enum class MachineSlot { Blank, Hotend, Unknown };
enum class SlotFace { Hotend, Empty, Unknown };
struct MachineNozzleBaseline {
    bool synced = false;
    std::vector<NozzleConfig> configs[2];
};
std::string nozzle_volume_short_string(NozzleVolumeType type);
wxString format_nozzle_spec(const NozzleConfig &config);
std::vector<NozzleConfig> nozzle_configs_of(const ExtruderSlots &slots);
ExtruderSlots nozzle_slots_of(const std::vector<NozzleConfig> &configs);
wxString usable_nozzle_diameter(const wxString &wanted, const std::vector<NozzleConfig> &configs);
ExtruderSlots collect_rack_slots(const MachineObject *machine, int slot_count);
std::vector<MachineSlot> machine_slots(const MachineObject *machine, int extruder);
SlotFace slot_face(const NozzleConfig &config, MachineSlot machine);
MachineNozzleBaseline collect_machine_nozzle_baseline(bool dual);
} // namespace GUI
} // namespace Slic3r

