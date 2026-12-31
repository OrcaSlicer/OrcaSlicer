#pragma once

#include <string>

#include "slic3r/Utils/PrintRequest.hpp"

namespace Slic3r {

// The public `PrintParams` class of the printer agent API. Its fields and their values are a contract
// with published plugins, so they do not follow changes to PrintRequest.
struct PythonPrintParams
{
    std::string dev_id;
    std::string task_name;
    std::string project_name;
    std::string preset_name;
    std::string filename;
    std::string config_filename;
    int         plate_index = 0;
    std::string ftp_folder;
    std::string ftp_file;
    std::string ftp_file_md5;
    std::string nozzle_mapping;
    std::string ams_mapping;
    std::string ams_mapping2;
    std::string ams_mapping_info;
    std::string nozzles_info;
    std::string connection_type;
    std::string comments;
    int         origin_profile_id = 0;
    int         stl_design_id = 0;
    std::string origin_model_id;
    std::string print_type;
    std::string dst_file;
    std::string dev_name;
    std::string dev_ip;
    bool        use_ssl_for_ftp = false;
    bool        use_ssl_for_mqtt = false;
    std::string username;
    std::string password;
    bool        task_bed_leveling = false;
    bool        task_flow_cali = false;
    bool        task_vibration_cali = false;
    bool        task_layer_inspect = false;
    bool        task_record_timelapse = false;
    bool        task_use_ams = false;
    std::string task_bed_type;
    std::string extra_options;
    int         auto_bed_leveling = 0;
    int         auto_flow_cali = 0;
    int         auto_offset_cali = 0;
    bool        task_ext_change_assist = false;
    bool        try_emmc_print = false;
};

PythonPrintParams to_python(const PrintRequest& request);

} // namespace Slic3r
