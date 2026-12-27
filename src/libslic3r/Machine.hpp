#pragma once

namespace Slic3r {

// The printer family a print is made for. Shared code should ask the machine what it does
// rather than who made it. The questions below answer by family.
enum class MachineFamily : unsigned char { Generic, Bambu };

struct Machine
{
    MachineFamily family = MachineFamily::Generic;

    // Bridge for callers that still decide the family as a single Bambu flag.
    static Machine from_bambu_flag(bool is_bambu) { return Machine{is_bambu ? MachineFamily::Bambu : MachineFamily::Generic}; }

    bool is_bambu() const { return family == MachineFamily::Bambu; }

    // Whether the slicer groups the filaments onto the printer's nozzles, so that filament_map says which
    // tool prints each filament. It reads the Bambu family because only Bambu's multi-nozzle printers need
    // it: filament_map_assigns_tools() already covers one tool with a nozzle rack and a printer that takes
    // a filament_mapping. When another printer needs it, it becomes a printer profile setting, as other
    // fixed hardware facts are, and stops depending on the vendor.
    bool groups_filaments_onto_nozzles() const { return is_bambu(); }

    bool operator==(const Machine &rhs) const { return family == rhs.family; }
    bool operator!=(const Machine &rhs) const { return !(*this == rhs); }
};

} // namespace Slic3r
