#pragma once

namespace Slic3r {

// The printer family a print is made for. Shared code should ask the machine what it does
// rather than who made it, through the questions below. Each answers by family for now.
enum class MachineFamily : unsigned char { Generic, Bambu };

struct Machine
{
    MachineFamily family = MachineFamily::Generic;

    // Bridge for callers that still decide the family as a single Bambu flag.
    static Machine from_bambu_flag(bool is_bambu) { return Machine{is_bambu ? MachineFamily::Bambu : MachineFamily::Generic}; }

    bool is_bambu() const { return family == MachineFamily::Bambu; }

    // On a multi-nozzle printer, which nozzle prints a filament comes from filament_map and the
    // slicer's nozzle grouping.
    bool groups_filaments_onto_nozzles() const { return is_bambu(); }

    bool operator==(const Machine &rhs) const { return family == rhs.family; }
    bool operator!=(const Machine &rhs) const { return !(*this == rhs); }
};

} // namespace Slic3r
