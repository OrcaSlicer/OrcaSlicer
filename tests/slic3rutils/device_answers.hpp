#pragma once

// What the device layer answers for one printer, as one JSON value in two parts. "kind" is what it
// takes the printer for, the helpers that follow from that, and the answers it derives from the data
// by rules that depend on the kind: an agent that starts delivering OPCP changes these on purpose. "model" is what the printer is and has: units, slots, spools, tools,
// nozzles, firmware, feature flags, storage, the nozzle rack, the extension tool, the filament switch,
// the print stage and the camera. A converter must leave "model" as it was.

#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtensionTool.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevFilaSwitch.h"
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/DeviceCore/DevStorage.h"
#include "slic3r/GUI/DeviceManager.hpp"

namespace Slic3r::GUI::test {

inline nlohmann::json device_answers(MachineObject& obj)
{
    using nlohmann::json;
    json  result;
    json& kind                   = result["kind"];
    kind["is_opcp"]              = obj.is_opcp();
    kind["is_bbl_agent_printer"] = obj.is_bbl_agent_printer();
    kind["knows_own_agent"]      = obj.knows_own_agent();

    json& helpers                              = kind["helpers"];
    helpers["offers_part_skip"]                = obj.offers_part_skip();
    helpers["offers_tool_switch"]              = obj.offers_tool_switch();
    helpers["allows_slot_edit_while_printing"] = obj.allows_slot_edit_while_printing();
    helpers["supports_extrusion_cali"]         = obj.supports_extrusion_cali();
    helpers["selects_pa_entry"]                = obj.selects_pa_entry();
    helpers["is_nozzle_flow_type_supported"]   = obj.is_nozzle_flow_type_supported();
    helpers["shows_chamber_temp"]              = obj.shows_chamber_temp();
    helpers["offers_camera_recording"]         = obj.offers_camera_recording();
    helpers["checks_timelapse_storage"]        = obj.checks_timelapse_storage(true);
    helpers["printer_uses_filament_mapping"]   = obj.printer_uses_filament_mapping();
    helpers["can_skip_air_purification"]       = obj.can_skip_air_purification();
    helpers["reports_tool_block"]              = obj.reports_tool_block();
    helpers["probed_when_silent"]              = obj.probed_when_silent();
    helpers["job_blocks_tool_switch"]          = obj.job_blocks_tool_switch();

    // Answers derived from the data by rules that depend on the kind; the data they rest on is in
    // "model".
    json& derived = kind["derived"];

    json& answers            = result["model"];
    const int tool_count     = obj.GetExtderSystem()->GetTotalExtderCount();
    answers["tools"]["count"] = tool_count;
    json& display_order       = derived["tool_display_order"];
    display_order             = json::array();
    for (int i = 0; i < tool_count; ++i)
        display_order.push_back(obj.device_tool_for_display_index(i));

    json& nozzles = answers["nozzles"];
    nozzles       = json::array();
    json& nozzle_mapping = derived["nozzle_extruders"];
    nozzle_mapping       = json::object();
    for (const auto& [id, nozzle] : obj.GetNozzleSystem()->GetExtNozzles()) {
        nozzles.push_back(id);
        nozzle_mapping[std::to_string(id)] = {{"logic_extruder", nozzle.GetLogicExtruderId()}, {"extruder", nozzle.GetExtruderId()}};
    }

    json& units  = answers["units"];
    units        = json::array();
    json& drying = derived["unit_drying"];
    drying       = json::object();
    for (const auto& [id, unit] : obj.GetFilaSystem()->GetAmsList()) {
        json trays = json::array();
        for (const auto& [tray_id, tray] : unit->GetTrays())
            trays.push_back(tray_id);
        units.push_back({{"id", id},
                         {"type", static_cast<int>(unit->GetAmsType())},
                         {"slot_count", unit->GetSlotCount()},
                         {"trays", trays},
                         {"extruder", unit->GetExtruderId()},
                         {"bound_extruders", unit->GetBindedExtruderSet()}});
        drying[id] = {{"remote_dry", unit->IsSupportRemoteDry(&obj)}, {"can_stop_drying", unit->CanStopDrying(&obj)}};
    }

    json& index_map = derived["tray_index_map"];
    index_map       = json::object();
    for (const auto& [index, slot] : obj.GetFilaSystem()->GetTrayIndexMap())
        index_map[std::to_string(index)] = {slot.first, slot.second};

    json& spools       = answers["external_spools"];
    spools             = json::array();
    json& placeholders = derived["external_spool_placeholders"];
    placeholders       = json::object();
    for (const DevAmsTray& tray : obj.vt_slot) {
        spools.push_back({{"id", tray.id}, {"type", tray.m_fila_type}});
        placeholders[tray.id] = tray.is_slot_placeholder;
    }

    // Which slot ids count as external spools: the selected preset's rule, not the printer's data.
    json& virtual_ids = derived["virtual_slot_ids"];
    virtual_ids       = json::array();
    for (int id = 0; id <= 255; ++id)
        if (devPrinterUtil::IsVirtualSlot(id))
            virtual_ids.push_back(id);

    json& firmware = answers["firmware"];
    firmware       = json::object();
    for (const auto& [name, info] : obj.module_vers)
        firmware[name] = {{"sw_ver", info.sw_ver}, {"hw_ver", info.hw_ver}, {"visible", info.visible}};

    json& flags = answers["flags"];
    flags["is_support_1080dpi"] = obj.is_support_1080dpi;
    flags["is_support_agora"] = obj.is_support_agora;
    flags["is_support_air_print_detection"] = obj.is_support_air_print_detection;
    flags["is_support_airprinting_detection"] = obj.is_support_airprinting_detection;
    flags["is_support_ams_humidity"] = obj.is_support_ams_humidity;
    flags["is_support_auto_recovery_step_loss"] = obj.is_support_auto_recovery_step_loss;
    flags["is_support_brtc"] = obj.is_support_brtc;
    flags["is_support_build_plate_marker_detect"] = obj.is_support_build_plate_marker_detect;
    flags["is_support_check_track_switch_match_slice_printer"] = obj.is_support_check_track_switch_match_slice_printer;
    flags["is_support_cloud_print_only"] = obj.is_support_cloud_print_only;
    flags["is_support_command_ams_switch"] = obj.is_support_command_ams_switch;
    flags["is_support_command_calibration"] = obj.is_support_command_calibration();
    flags["is_support_door_open_check"] = obj.support_door_open_check();
    flags["is_support_ext_change_assist"] = obj.is_support_ext_change_assist;
    flags["is_support_ext_change_assist_old"] = obj.is_support_ext_change_assist_old;
    flags["is_support_fila_change_abort"] = obj.is_support_fila_change_abort;
    flags["is_support_filament_32_colors"] = obj.is_support_filament_32_colors;
    flags["is_support_filament_backup"] = obj.is_support_filament_backup;
    flags["is_support_filament_manual_multi_color"] = obj.is_support_filament_manual_multi_color;
    flags["is_support_filament_setting_inprinting"] = obj.is_support_filament_setting_inprinting;
    flags["is_support_filament_tangle_detect"] = obj.is_support_filament_tangle_detect;
    flags["is_support_files_batch"] = obj.is_support_files_batch;
    flags["is_support_flow_calibration"] = obj.is_support_flow_calibration;
    flags["is_support_idelheadingprotect_detection"] = obj.is_support_idelheadingprotect_detection;
    flags["is_support_internal_timelapse"] = obj.is_support_internal_timelapse;
    flags["is_support_layer_num"] = obj.is_support_layer_num;
    flags["is_support_motor_noise_cali"] = obj.is_support_motor_noise_cali;
    flags["is_support_mqtt_alive"] = obj.is_support_mqtt_alive;
    flags["is_support_new_auto_cali_method"] = obj.is_support_new_auto_cali_method;
    flags["is_support_nozzle_blob_detection"] = obj.is_support_nozzle_blob_detection;
    flags["is_support_nozzleclumping_detection"] = obj.is_support_nozzleclumping_detection;
    flags["is_support_pa_calibration"] = obj.is_support_pa_calibration;
    flags["is_support_pa_mode"] = obj.is_support_pa_mode;
    flags["is_support_partskip"] = obj.is_support_partskip;
    flags["is_support_print_history_delete"] = obj.is_support_print_history_delete;
    flags["is_support_print_with_emmc"] = obj.is_support_print_with_emmc;
    flags["is_support_prompt_sound"] = obj.is_support_prompt_sound;
    flags["is_support_purgechutepileup_detection"] = obj.is_support_purgechutepileup_detection;
    flags["is_support_refresh_nozzle"] = obj.is_support_refresh_nozzle;
    flags["is_support_remote_dry"] = obj.is_support_remote_dry;
    flags["is_support_send_to_sdcard"] = obj.is_support_send_to_sdcard;
    flags["is_support_skip_objects"] = obj.is_support_skip_objects;
    flags["is_support_spaghetti_detection"] = obj.is_support_spaghetti_detection;
    flags["is_support_timelapse"] = obj.is_support_timelapse;
    flags["is_support_tunnel_mqtt"] = obj.is_support_tunnel_mqtt;
    flags["is_support_update_remain"] = obj.is_support_update_remain;
    flags["is_support_upgrade_kit"] = obj.is_support_upgrade_kit;
    flags["is_support_user_preset"] = obj.is_support_user_preset;
    flags["is_support_wait_sending_finish"] = obj.is_support_wait_sending_finish;
    flags["m_support_mqtt_axis_control"] = obj.m_support_mqtt_axis_control;
    flags["m_support_mqtt_bet_ctrl"] = obj.m_support_mqtt_bet_ctrl;
    flags["m_support_mqtt_homing"] = obj.m_support_mqtt_homing;
    // Not a bool: 0 no bed levelling switch, 1 on or off, 2 auto, on or off.
    flags["is_support_bed_leveling"] = obj.is_support_bed_leveling;

    answers["storage"] = static_cast<int>(obj.GetStorage()->get_sdcard_state());

    json& rack = answers["nozzle_rack"];
    rack       = json::object();
    if (const std::shared_ptr<DevNozzleRack> nozzle_rack = obj.GetNozzleSystem()->GetNozzleRack()) {
        json rack_nozzles = json::array();
        for (const auto& [id, nozzle] : nozzle_rack->GetRackNozzles())
            rack_nozzles.push_back(id);
        rack = {{"supported", nozzle_rack->IsSupported()},
                {"status", static_cast<int>(nozzle_rack->GetStatus())},
                {"position", static_cast<int>(nozzle_rack->GetPosition())},
                {"nozzles", rack_nozzles}};
    }

    const std::shared_ptr<DevExtensionTool> extension_tool = obj.GetExtensionTool().lock();
    answers["extension_tool"] = extension_tool ? json{{"mounted", extension_tool->IsMounted()}} : json(nullptr);

    const auto slot_json = [](const std::optional<DevAmsSlotId>& slot) {
        return slot ? json{slot->first, slot->second} : json(nullptr);
    };
    const auto id_json = [](const std::optional<int>& id) { return id ? json(*id) : json(nullptr); };
    const DevFilaSwitch* fila_switch = obj.GetFilaSwitch();
    answers["filament_switch"] = {{"installed", fila_switch->IsInstalled()},
                                  {"in_a", slot_json(fila_switch->GetInA_SlotId())},
                                  {"in_b", slot_json(fila_switch->GetInB_SlotId())},
                                  {"out_a", id_json(fila_switch->GetOutA_ExtruderId())},
                                  {"out_b", id_json(fila_switch->GetOutB_ExtruderId())}};

    answers["print"] = {{"status", obj.print_status},
                        {"mc_print_stage", obj.mc_print_stage},
                        {"gcode_file", obj.m_gcode_file},
                        {"stage_curr", obj.stage_curr},
                        {"stage_list", obj.stage_list_info}};
    // Reported values that only the kind helpers read, so a conversion that drops one shows here.
    answers["reported"] = {{"cali_version", obj.cali_version},
                           {"chamber_temp_reported", obj.chamber_temp_reported},
                           {"is_enable_np", obj.is_enable_np}};
    answers["camera"] = {{"has_ipcam", obj.has_ipcam},
                         {"liveview_local", static_cast<int>(obj.liveview_local)},
                         {"tutk_state", obj.tutk_state}};

    return result;
}

} // namespace Slic3r::GUI::test
