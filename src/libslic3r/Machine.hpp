#pragma once

namespace Slic3r {

class ConfigBase;

// The printer family a print is made for. Shared code should ask the machine what it does
// rather than who made it, through the questions below.
enum class MachineFamily : unsigned char { Generic, Bambu };

// What a family of printers does, one row per family in machine_traits(). A trait becomes a printer
// option of its own only once a second family needs it.
struct MachineTraits
{
    // The slicer groups the filaments onto the printer's nozzles, so that filament_map says which tool
    // prints each filament. Only Bambu's multi-nozzle printers need it: filament_map_assigns_tools()
    // already covers one tool with a nozzle rack and a printer that takes a filament_mapping.
    bool groups_filaments_onto_nozzles;
    // The firmware selects a hotend from an explicit index, so the hotend placeholders hold a nozzle id
    // only under a dynamic nozzle map and -1 otherwise; elsewhere they hold the extruder id.
    bool selects_hotend_by_nozzle_group;
    // The timelapse path runs even when time_lapse_gcode is empty, and at a layer start it retracts
    // first; elsewhere the option's text is inserted as it is.
    bool always_runs_timelapse_gcode;
    // A first-layer scanner the print can switch on with scan_first_layer.
    bool has_first_layer_scanner;
    // A spaghetti detector, switched on at the start; switching it off at the end also tells the
    // camera the last layer is finished.
    bool has_spaghetti_detector;
    // Several bed plate types without support_multi_bed_types being set.
    bool always_has_multiple_bed_types;
    // Its nozzles are a left and a right one, each with its own diameter and flow settings, rather than
    // numbered tools.
    bool has_left_and_right_nozzles;
    // Material changes always use the Type 1 wipe tower, whatever wipe_tower_type says.
    bool always_uses_type1_wipe_tower;
    // Objects are always labelled so the printer can skip them, whatever exclude_object says.
    bool always_labels_objects;
    // After the machine start G-code, the slicer runs the first filament's start G-code, marks it (;VT),
    // sets its pressure advance, and waits for its first-layer nozzle temperature.
    bool starts_first_filament_after_machine_start;
};

inline const MachineTraits &machine_traits(MachineFamily family)
{
    static constexpr MachineTraits generic{false, false, false, false, false, false, false, false, false, false};
    static constexpr MachineTraits bambu{true, true, true, true, true, true, true, true, true, true};
    return family == MachineFamily::Bambu ? bambu : generic;
}

struct Machine
{
    MachineFamily family = MachineFamily::Generic;

    // The one rule for which family a config is for: its machine_family when the profile sets one,
    // else a printer_model starting with "Bambu Lab" is a Bambu printer and anything else (an empty
    // or missing model included) is generic.
    static Machine resolve(const ConfigBase &config);

    // Bridge for callers that still decide the family as a single Bambu flag.
    static Machine from_bambu_flag(bool is_bambu) { return Machine{is_bambu ? MachineFamily::Bambu : MachineFamily::Generic}; }

    bool is_bambu() const { return family == MachineFamily::Bambu; }
    const MachineTraits &traits() const { return machine_traits(family); }

    bool groups_filaments_onto_nozzles() const { return traits().groups_filaments_onto_nozzles; }
    bool selects_hotend_by_nozzle_group() const { return traits().selects_hotend_by_nozzle_group; }
    bool always_runs_timelapse_gcode() const { return traits().always_runs_timelapse_gcode; }
    bool has_first_layer_scanner() const { return traits().has_first_layer_scanner; }
    bool has_spaghetti_detector() const { return traits().has_spaghetti_detector; }
    bool always_has_multiple_bed_types() const { return traits().always_has_multiple_bed_types; }
    bool has_left_and_right_nozzles() const { return traits().has_left_and_right_nozzles; }
    bool always_uses_type1_wipe_tower() const { return traits().always_uses_type1_wipe_tower; }
    bool always_labels_objects() const { return traits().always_labels_objects; }
    bool starts_first_filament_after_machine_start() const { return traits().starts_first_filament_after_machine_start; }
    // Several bed plate types: by family, or because the printer config sets support_multi_bed_types.
    bool has_multiple_bed_types(const ConfigBase &printer_config) const;

    bool operator==(const Machine &rhs) const { return family == rhs.family; }
    bool operator!=(const Machine &rhs) const { return !(*this == rhs); }
};

} // namespace Slic3r
