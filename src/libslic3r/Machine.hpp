#pragma once

namespace Slic3r {

class ConfigBase;

// The printer family a print is made for. Shared code should ask the machine what it does
// rather than who made it. The questions below answer by family.
enum class MachineFamily : unsigned char { Generic, Bambu };

struct Machine
{
    MachineFamily family = MachineFamily::Generic;

    // The one rule for which family a config is for: a printer_model starting with "Bambu Lab" is a
    // Bambu printer, anything else (an empty or missing model included) is generic.
    static Machine resolve(const ConfigBase &config);

    // Bridge for callers that still decide the family as a single Bambu flag.
    static Machine from_bambu_flag(bool is_bambu) { return Machine{is_bambu ? MachineFamily::Bambu : MachineFamily::Generic}; }

    bool is_bambu() const { return family == MachineFamily::Bambu; }

    // Whether the slicer groups the filaments onto the printer's nozzles, so that filament_map says which
    // tool prints each filament. It reads the Bambu family because only Bambu's multi-nozzle printers need
    // it: filament_map_assigns_tools() already covers one tool with a nozzle rack and a printer that takes
    // a filament_mapping. When another printer needs it, it becomes a printer profile setting, as other
    // fixed hardware facts are, and stops depending on the vendor.
    bool groups_filaments_onto_nozzles() const { return is_bambu(); }
    // The firmware selects a hotend from an explicit index, so the hotend placeholders hold a nozzle id
    // only under a dynamic nozzle map and -1 otherwise; elsewhere they hold the extruder id.
    bool selects_hotend_by_nozzle_group() const { return is_bambu(); }
    // The timelapse path runs even when time_lapse_gcode is empty, and at a layer start it retracts
    // first; elsewhere the option's text is inserted as it is.
    bool always_runs_timelapse_gcode() const { return is_bambu(); }
    // A first-layer scanner the print can switch on with scan_first_layer.
    bool has_first_layer_scanner() const { return is_bambu(); }
    // A spaghetti detector, switched on at the start; switching it off at the end also tells the
    // camera the last layer is finished.
    bool has_spaghetti_detector() const { return is_bambu(); }
    // Several bed plate types without support_multi_bed_types being set.
    bool always_has_multiple_bed_types() const { return is_bambu(); }

    bool operator==(const Machine &rhs) const { return family == rhs.family; }
    bool operator!=(const Machine &rhs) const { return !(*this == rhs); }
};

} // namespace Slic3r
