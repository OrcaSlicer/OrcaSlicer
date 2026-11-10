#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;
struct PlatePrintSetup;

struct PrintDeliveryIdentity {
    std::string model;
    std::string nozzle;
    std::string preset;
};

// IDs are the zero-based logical filament IDs emitted as T<n> in the sliced G-code.
// These values come from the selected plate's completed slice, never the live editor.
struct SnapmakerPrintFilament {
    int id = -1;
    int default_toolhead = -1;
    std::string type;
    std::string color;
    double nozzle_diameter = 0.;
    std::string volume_type;
    double temperature = 0.;
    double flow_ratio = 1.;
    double max_volumetric_speed = 0.;
    double used_mm = 0.;
};

enum class PrintDeliveryIssue {
    none,
    // A plate sent to a saved Flashforge printer.
    flashforge_not_connected,
    flashforge_setup_unavailable,
    unknown_destination_model,
    destination_profile_mismatch,
    plate_profile_mismatch,
    editing_profile_mismatch,
    slice_not_ready,
    slice_identity_unavailable,
    slice_profile_mismatch,
    // A Snapmaker U1 print task.
    u1_plate_not_selected,
    u1_slice_unavailable,
    u1_too_many_filaments
};

enum class PrintDeliveryScope { selected_plate, other_plate, all_plates };

// The plate as it will be sent, read after the background process is up to date.
struct PrintDeliveryPlate {
    const PlatePrintSetup& setup;
    PrintDeliveryScope scope = PrintDeliveryScope::selected_plate;
    bool ready_for_print = false;              // PartPlate::is_slice_result_ready_for_print()
    std::map<size_t, double> volumes;          // PrintStatistics::total_volumes_per_extruder
    const DynamicPrintConfig* sliced_config = nullptr; // Print::full_print_config()
    std::vector<int> filament_map;             // Print::get_filament_maps(): 1-based extruder per filament
    std::vector<int> filament_volume_map;      // Print::get_filament_volume_maps()
    std::string gcode_path;                    // the G-code selected for delivery
};

// The plate's saved destination when it is a Flashforge, as the GUI resolves it
// without probing the printer.
struct SavedFlashforgeDestination {
    std::string physical_model;                  // "Flashforge" until the model is confirmed
    bool connection_matches = false;             // the upload connection is this printer's
    const DynamicPrintConfig* profile = nullptr; // its saved printer preset; nullptr when unavailable
};

struct PrintDeliveryPreflight {
    PrintDeliveryIssue issue = PrintDeliveryIssue::none;
    // The Flashforge identities a mismatch message names.
    PrintDeliveryIdentity plate_identity;
    PrintDeliveryIdentity sliced_identity;
    // Filaments a ready slice uses; 0 when unknown. A CC2 print starts
    // remotely only for exactly one (elegoo_print_job_problem).
    int used_filaments = 0;
    // A Snapmaker U1's task filaments, in logical ID order; empty for other hosts.
    std::vector<SnapmakerPrintFilament> u1_filaments;
};

// Decides whether the plate may reach its destination's send dialog and which
// vendor job it carries. `printer` is the editing printer config whose host
// receives the upload. Reads only these facts and the selected G-code footer;
// it never contacts a printer.
PrintDeliveryPreflight preflight_print_delivery(const DynamicPrintConfig& printer, const PrintDeliveryPlate& plate,
                                                const SavedFlashforgeDestination* saved_flashforge);

// The Moonraker connection and printer model that select the U1 print setup.
bool is_snapmaker_u1_printer(const DynamicPrintConfig& config);

// A saved Flashforge accepts plates only when its confirmed model matches its
// saved profile and that profile names a nozzle.
bool flashforge_destination_confirmed(const std::string& physical_model, const DynamicPrintConfig& profile);

} // namespace Slic3r
