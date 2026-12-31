#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

// What a print job asks of a printer, in Orca's own terms. Each agent converts it to its printer's protocol.

enum class JobOrigin { SlicedPlate, Calibration, PrinterStorage };
enum class JobAction { Print, Store, ConnectionCheck };
enum class PrinterConnection { Unknown, Lan, Cloud };

// How a print reaches the printer. The job picks the path, and the agent carries it out.
enum class JobPath {
    Lan,
    Cloud,
    LanWithRecord, // over the LAN, with the cloud keeping a record of the print
    LanThenCloud,  // LanWithRecord first, Cloud when that fails
};

struct FilamentSlot
{
    int                ams_id  = -1;
    int                slot_id = -1;
    std::optional<int> tool; // the tool that prints the filament, where the printer is told
};

struct FilamentAssignment
{
    std::optional<FilamentSlot> slot; // empty: not mapped
    std::string                 filament_id;
    std::string                 type;
    std::string                 target_color;
    std::optional<std::string>  source_color;
    std::optional<int>          nozzle_id;
};

struct JobOptions
{
    bool timelapse              = false;
    bool timelapse_internal     = false;
    bool external_change_assist = false;
    int  bed_leveling           = 0;
    int  flow_calibration       = 0;
    int  nozzle_offset_calibration = 0;
    int  pressure_advance_mode  = -1; // -1: the printer has no such option
};

struct PrinterAccess
{
    std::string ip;
    std::string user;
    std::string password;
    bool        tls_files    = false;
    bool        tls_messages = false;
};

// Read by the Bambu agent and by Python agents, which receive Bambu's parameters.
struct BambuJobExtras
{
    std::string preset_name;
    std::string comments;
    std::string bed_type;
    std::string nozzle_mapping;
    std::string nozzles_info;
    int         origin_profile_id = 0;
    int         stl_design_id     = 0;
    std::string origin_model_id;
    bool        bed_leveling   = false;
    bool        flow_cali      = false;
    bool        vibration_cali = false;
    bool        layer_inspect  = false;
    bool        use_ams        = false;
    bool        try_emmc       = false;
};

struct PrintRequest
{
    std::string dev_id;
    std::string dev_name;

    JobOrigin         origin     = JobOrigin::SlicedPlate;
    JobAction         action     = JobAction::Print;
    PrinterConnection connection = PrinterConnection::Unknown;
    JobPath           path       = JobPath::Lan; // read by print() only

    std::string local_file;
    std::string config_file;
    std::string stored_file; // the file on the printer, for JobOrigin::PrinterStorage
    std::string job_name;
    std::string target_folder;
    int         plate = 0; // from 1; 0: not given

    PrinterAccess access;

    std::vector<FilamentAssignment> filaments; // by project filament; empty: no mapping is sent
    // The slot key of each filament where it differs from its slot, as on the multi-machine page.
    std::vector<int> old_slot_keys;

    std::optional<JobOptions> options; // empty: the printer's own settings apply
    BambuJobExtras            bambu;
};

// The key of filament `index`'s slot (see opcp_slot_key()), -1 when it has none.
int filament_slot_key(const PrintRequest& request, std::size_t index);

// [{"ams_id", "slot_id"[, "extruder_id"]}, ...]; 255/255 for a filament without a slot. Empty without a mapping.
std::string filament_slots_json(const std::vector<FilamentAssignment>& filaments);

// "lan" or "cloud", as a printer reports how it is connected; anything else is Unknown.
PrinterConnection printer_connection(const std::string& type);

} // namespace Slic3r
