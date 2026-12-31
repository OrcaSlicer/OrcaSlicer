#include "PythonPrintParams.hpp"

#include <cstddef>
#include <utility>

#include <nlohmann/json.hpp>

#include "slic3r/Utils/PrintRequest.hpp"

namespace Slic3r {

namespace {

bool is_spool_holder(int slot_key) { return slot_key >= 241 && slot_key <= 255; }

// The documented tray index: the lanes of the four-lane units counted through, or an AMS HT's own id.
int tray_index(int slot_key)
{
    if (slot_key < 0 || is_spool_holder(slot_key))
        return slot_key;
    const int ams_id = slot_key >> 8;
    return ams_id >= 128 ? ams_id : 4 * ams_id + (slot_key & 0xFF);
}

} // namespace

PythonPrintParams to_python(const PrintRequest& request)
{
    PythonPrintParams params;
    params.dev_id           = request.dev_id;
    params.dev_name         = request.dev_name;
    params.project_name     = request.job_name;
    params.filename         = request.local_file;
    params.config_filename  = request.config_file;
    params.dst_file         = request.stored_file;
    params.ftp_folder       = request.target_folder;
    params.plate_index      = request.plate;
    params.dev_ip           = request.access.ip;
    params.username         = request.access.user;
    params.password         = request.access.password;
    params.use_ssl_for_ftp  = request.access.tls_files;
    params.use_ssl_for_mqtt = request.access.tls_messages;
    if (request.connection != PrinterConnection::Unknown)
        params.connection_type = request.connection == PrinterConnection::Lan ? "lan" : "cloud";

    if (request.options) {
        const JobOptions& options = *request.options;
        if (request.action == JobAction::Print)
            params.print_type = request.origin == JobOrigin::PrinterStorage ? "from_sdcard_view" : "from_normal";
        params.task_record_timelapse  = options.timelapse;
        params.task_ext_change_assist = options.external_change_assist;
        params.auto_bed_leveling      = options.bed_leveling;
        params.auto_flow_cali         = options.flow_calibration;
        params.auto_offset_cali       = options.nozzle_offset_calibration;
    }

    const BambuJobExtras& extras = request.bambu;
    params.preset_name         = extras.preset_name;
    params.comments            = extras.comments;
    params.task_bed_type       = extras.bed_type;
    params.nozzle_mapping      = extras.nozzle_mapping;
    params.nozzles_info        = extras.nozzles_info;
    params.origin_profile_id   = extras.origin_profile_id;
    params.stl_design_id       = extras.stl_design_id;
    params.origin_model_id     = extras.origin_model_id;
    params.task_bed_leveling   = extras.bed_leveling;
    params.task_flow_cali      = extras.flow_cali;
    params.task_vibration_cali = extras.vibration_cali;
    params.task_layer_inspect  = extras.layer_inspect;
    params.task_use_ams        = extras.use_ams;
    params.try_emmc_print      = extras.try_emmc;

    if (request.filaments.empty())
        return params;

    nlohmann::json trays = nlohmann::json::array();
    nlohmann::json info  = nlohmann::json::array();
    for (std::size_t i = 0; i < request.filaments.size(); ++i) {
        const FilamentAssignment& filament = request.filaments[i];
        const int                 key      = filament_slot_key(request, i);
        trays.push_back(is_spool_holder(key) ? -1 : tray_index(key));
        nlohmann::json item{{"ams", tray_index(key)},
                            {"targetColor", filament.target_color},
                            {"filamentId", filament.filament_id},
                            {"filamentType", filament.type}};
        if (filament.source_color)
            item["sourceColor"] = *filament.source_color;
        if (filament.nozzle_id)
            item["nozzleId"] = *filament.nozzle_id;
        info.push_back(std::move(item));
    }
    params.ams_mapping  = trays.dump();
    params.ams_mapping2 = filament_slots_json(request.filaments);
    if (request.origin == JobOrigin::SlicedPlate)
        params.ams_mapping_info = info.dump();
    return params;
}

} // namespace Slic3r
