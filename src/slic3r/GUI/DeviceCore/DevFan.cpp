#include <algorithm>
#include <boost/log/trivial.hpp>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <iterator>
#include <nlohmann/json.hpp>
#include "DevFan.h"
#include "DevExtruderSystem.h"
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <wx/app.h>
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/Utils/PrinterSequenceIds.hpp"
using namespace nlohmann;

void Slic3r::DevFan::converse_to_duct(bool is_suppt_part_fun, bool is_suppt_aux_fun, bool is_suppt_cham_fun)
{
     m_air_duct_data.modes.clear();
     m_air_duct_data.parts.clear();
     m_air_duct_data.curren_mode = -1; // def mode

     if (is_suppt_part_fun) {
         AirParts part_fan;
         part_fan.type        = int(AirDuctType::AIR_FAN_TYPE);
         part_fan.id          = int(AIR_FUN::FAN_COOLING_0_AIRDOOR);
         part_fan.func        = int(AIR_FUN::FAN_COOLING_0_AIRDOOR);
         part_fan.state       = 0;
         part_fan.range_start = 0;
         part_fan.range_end   = 100;
         m_air_duct_data.parts.push_back(part_fan);
     }

     if (is_suppt_aux_fun) {
         AirParts aux_fan;
         aux_fan.type        = int(AirDuctType::AIR_FAN_TYPE);
         aux_fan.id          = int(AIR_FUN::FAN_REMOTE_COOLING_0_IDX);
         aux_fan.func        = int(AIR_FUN::FAN_REMOTE_COOLING_0_IDX);
         aux_fan.state       = 0;
         aux_fan.range_start = 0;
         aux_fan.range_end   = 100;
         m_air_duct_data.parts.push_back(aux_fan);
     }

     if (is_suppt_cham_fun) {
         AirParts chamber_fan;
         chamber_fan.type        = int(AirDuctType::AIR_FAN_TYPE);
         chamber_fan.id          = int(AIR_FUN::FAN_CHAMBER_0_IDX);
         chamber_fan.func        = int(AIR_FUN::FAN_CHAMBER_0_IDX);
         chamber_fan.state       = 0;
         chamber_fan.range_start = 0;
         chamber_fan.range_end   = 100;
         m_air_duct_data.parts.push_back(chamber_fan);
     }
}

bool Slic3r::DevFan::ToolPartFan(int tool) const
{
    if (tool < 0 || static_cast<size_t>(tool) >= m_tool_part_fans.size())
        return true;
    return m_tool_part_fans[static_cast<size_t>(tool)].value_or(true);
}

bool Slic3r::DevFan::CurrentToolPartFan() const
{
    const DevExtderSystem* tools = m_owner ? m_owner->GetExtderSystem() : nullptr;
    return ToolPartFan(tools ? tools->GetCurrentExtderId() : 0);
}

void Slic3r::DevFan::PrepareFanControls()
{
    // Canonical status airflow owns its modes, parts and current mode. Fixed fan controls are
    // composed separately by the fan panel from the manifest/status fan flags and speeds.
    if (m_airflow_reported)
        return;
    converse_to_duct(CurrentToolPartFan(), ManifestAuxFan(), ManifestChamberFan());
}

Slic3r::AirDuctData Slic3r::DevFan::GetFanPanelData() const
{
    AirDuctData data = m_air_duct_data;
    std::vector<AirParts> parts;
    const auto add_fan = [&data, &parts](AIR_FUN fan, int speed) {
        // In steps of 10 %, as the panel shows a speed.
        const int percent = static_cast<int>(std::round(speed / 25.5f)) * 10;
        parts.push_back(AirParts{int(AirDuctType::AIR_FAN_TYPE), fan, fan, percent, 0, 100});
        for (auto& [id, mode] : data.modes)
            mode.ctrl.push_back(fan);
    };
    if (CurrentToolPartFan())
        add_fan(AIR_FUN::FAN_COOLING_0_AIRDOOR, data.fixed_cooling_speed);
    if (ManifestAuxFan())
        add_fan(AIR_FUN::FAN_REMOTE_COOLING_0_IDX, data.fixed_aux_speed);
    if (ManifestChamberFan())
        add_fan(AIR_FUN::FAN_CHAMBER_0_IDX, data.fixed_chamber_speed);
    // Non-standard airflow actuators stay reported as parts beside the fixed fans.
    std::copy_if(data.parts.begin(), data.parts.end(), std::back_inserter(parts),
                 [](const AirParts& part) { return !is_fixed_fan_index(part.id); });
    data.parts = std::move(parts);
    return data;
}

// New protocol
int Slic3r::DevFan::command_control_fan_new(int fan_id, int val)
{
    BOOST_LOG_TRIVIAL(info) << "New protocol of fan setting(set speed), fan_id = " << fan_id;
    if (!m_owner || !is_fixed_fan_index(fan_id)) {
        BOOST_LOG_TRIVIAL(warning) << "MachineObject::command_control_fan_new, refusing non-fixed fan " << fan_id;
        return -1;
    }
    json j;
    j["print"]["command"]     = "set_fan";
    j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
    j["print"]["fan_index"]   = fan_id;

    j["print"]["speed"] = val;
    BOOST_LOG_TRIVIAL(info) << "MachineObject::command_control_fan_val, set the speed of fan, fan_id = " << fan_id;
    return m_owner->publish_json(j);
}


int Slic3r::DevFan::command_handle_response(const json &response)
{
    if (!response.contains("sequence_id")) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ", error reponse.";
        return -1;
    }

    std::string reply = response["sequence_id"].get<std::string>();
    auto        it    = m_callback_list.find(reply);
    if (it != m_callback_list.end()) {
        if (it->second) it->second(response);
        m_callback_list.erase(it);
    }
    return 0;
}

int Slic3r::DevFan::command_control_air_duct(int mode_id, int submode, const CommandCallBack& cb)
{
    BOOST_LOG_TRIVIAL(info) << "MachineObject::command_control_air_duct, set air duct, d = " << mode_id;
    if (!m_owner || !is_support_airduct) {
        BOOST_LOG_TRIVIAL(warning) << "MachineObject::command_control_air_duct, airflow control is not advertised";
        return -1;
    }
    const char* mode = nullptr;
    switch (mode_id) {
    case AIR_DUCT::AIR_DUCT_COOLING_FILT: mode = "cooling"; break;
    case AIR_DUCT::AIR_DUCT_HEATING_INTERNAL_FILT: mode = "heating"; break;
    case AIR_DUCT::AIR_DUCT_EXHAUST: mode = "exhaust"; break;
    case AIR_DUCT::AIR_DUCT_FULL_COOLING: mode = "full_cooling"; break;
    default: break;
    }
    if (!mode) {
        BOOST_LOG_TRIVIAL(warning) << "MachineObject::command_control_air_duct, unknown air duct mode " << mode_id;
        return -1;
    }
    if (m_air_duct_data.modes.count(mode_id) == 0) {
        BOOST_LOG_TRIVIAL(warning) << "MachineObject::command_control_air_duct, mode " << mode_id << " is not advertised";
        return -1;
    }
    if (submode != -1) {
        if (mode_id != AIR_DUCT::AIR_DUCT_COOLING_FILT || !m_air_duct_data.IsSupportCoolingFilter() ||
            (submode != 0 && submode != 1)) {
            BOOST_LOG_TRIVIAL(warning) << "MachineObject::command_control_air_duct, invalid cooling filter request";
            return -1;
        }
    }
    const std::string sequence_id = std::to_string(MachineObject::m_sequence_id++);
    m_callback_list[sequence_id] = cb;
    json j;
    j["print"]["sequence_id"] = sequence_id;
    j["print"]["command"]     = "set_airflow";
    j["print"]["mode"]        = mode;
    if (mode_id == AIR_DUCT::AIR_DUCT_COOLING_FILT && submode >= 0)
        j["print"]["cooling_filter_enabled"] = submode == 1;

    const int rc = m_owner->publish_json(j);
    if (rc != 0)
        m_callback_list.erase(sequence_id);
    return rc;
}

void Slic3r::DevFan::ParseOpcpFan(const json &print_json)
{
    if (print_json.contains("fan_gear")) {
        fan_gear          = print_json["fan_gear"].get<std::uint32_t>();
        big_fan2_speed    = (int) ((fan_gear & 0x00FF0000) >> 16);
        big_fan1_speed    = (int) ((fan_gear & 0x0000FF00) >> 8);
        cooling_fan_speed = (int) ((fan_gear & 0x000000FF) >> 0);
    } else {
        if (print_json.contains("cooling_fan_speed")) {
            cooling_fan_speed = stoi(print_json["cooling_fan_speed"].get<std::string>());
            cooling_fan_speed = round(floor(cooling_fan_speed / float(1.5)) * float(25.5));
        } else {
            cooling_fan_speed = 0;
        }
        if (print_json.contains("big_fan1_speed")) {
            big_fan1_speed = stoi(print_json["big_fan1_speed"].get<std::string>());
            big_fan1_speed = round(floor(big_fan1_speed / float(1.5)) * float(25.5));
        } else {
            big_fan1_speed = 0;
        }
        if (print_json.contains("big_fan2_speed")) {
            big_fan2_speed = stoi(print_json["big_fan2_speed"].get<std::string>());
            big_fan2_speed = round(floor(big_fan2_speed / float(1.5)) * float(25.5));
        } else {
            big_fan2_speed = 0;
        }
    }

    if (print_json.contains("heatbreak_fan_speed")) { heatbreak_fan_speed = stoi(print_json["heatbreak_fan_speed"].get<std::string>()); }

    m_air_duct_data.fixed_cooling_speed = cooling_fan_speed;
    m_air_duct_data.fixed_aux_speed     = big_fan1_speed;
    m_air_duct_data.fixed_chamber_speed = big_fan2_speed;
    m_air_duct_data.fixed_fan_gear      = fan_gear;
}

void Slic3r::DevFan::ParseOpcpAirflow(const json &print_json, bool full_snapshot)
{
    const auto reset_airflow = [this]() {
        m_air_duct_data.modes.clear();
        m_air_duct_data.parts.clear();
        m_air_duct_data.curren_mode = AIR_DUCT_NONE;
        m_air_duct_data.m_sub_mode  = -1;
        m_airflow_reported          = false;
    };

    if (!print_json.is_object()) {
        if (full_snapshot)
            reset_airflow();
        return;
    }
    const auto device_it = print_json.find("device");
    if (device_it == print_json.end() || !device_it->is_object()) {
        if (full_snapshot)
            reset_airflow();
        return;
    }
    const auto airflow_it = device_it->find("airflow");
    if (airflow_it == device_it->end() || !airflow_it->is_object()) {
        if (full_snapshot)
            reset_airflow();
        return;
    }
    const json &airflow = *airflow_it;
    m_airflow_reported  = true;
    if (full_snapshot) {
        m_air_duct_data.modes.clear();
        m_air_duct_data.parts.clear();
        m_air_duct_data.m_sub_mode = -1;
    }

    // Reported airflow state only. Control permission is the manifest's support_airflow_control
    // (and support_cooling_filter), applied by apply_capability_manifest, never telemetry in status.
    m_air_duct_data.curren_mode = AIR_DUCT_NONE;
    if (const auto mode_it = airflow.find("mode"); mode_it != airflow.end() && mode_it->is_string()) {
        const std::string &mode = mode_it->get_ref<const std::string &>();
        if (mode == "cooling")
            m_air_duct_data.curren_mode = AIR_DUCT_COOLING_FILT;
        else if (mode == "heating")
            m_air_duct_data.curren_mode = AIR_DUCT_HEATING_INTERNAL_FILT;
        else if (mode == "exhaust")
            m_air_duct_data.curren_mode = AIR_DUCT_EXHAUST;
        else if (mode == "full_cooling")
            m_air_duct_data.curren_mode = AIR_DUCT_FULL_COOLING;
    }
    if (const auto filter_it = airflow.find("cooling_filter_enabled");
        filter_it != airflow.end() && filter_it->is_boolean())
        m_air_duct_data.m_sub_mode = filter_it->get<bool>() ? 1 : 0;

    const auto mode_from_string = [](const std::string &mode) -> int {
        if (mode == "cooling")
            return AIR_DUCT_COOLING_FILT;
        if (mode == "heating")
            return AIR_DUCT_HEATING_INTERNAL_FILT;
        if (mode == "exhaust")
            return AIR_DUCT_EXHAUST;
        if (mode == "full_cooling")
            return AIR_DUCT_FULL_COOLING;
        return -1;
    };
    const auto function_from_string = [](const std::string &function) -> int {
        if (function == "controller")
            return AIR_FUN::FAN_MC_BOARD_0_IDX;
        if (function == "recirculation")
            return AIR_FUN::FAN_INNNER_LOOP_FAN_0_IDX;
        if (function == "filter")
            return AIR_FUN::AIR_FUN_FILTER;
        if (function == "chamber_damper")
            return AIR_FUN::AIR_FUN_CHAMBER_DAMPER;
        if (function == "recirculation_damper")
            return AIR_FUN::AIR_FUN_RECIRCULATION_DAMPER;
        if (function == "top_damper")
            return AIR_FUN::AIR_FUN_TOP_DAMPER;
        if (function == "other")
            return AIR_FUN::AIR_FUN_OTHER;
        return -1;
    };

    std::map<std::string, int> part_ids;
    if (const auto parts_it = airflow.find("parts"); parts_it != airflow.end() && parts_it->is_array()) {
        m_air_duct_data.parts.clear();
        for (const auto &part_json : *parts_it) {
            if (!part_json.is_object())
                continue;
            const auto id_it = part_json.find("id");
            const auto function_it = part_json.find("function");
            const auto kind_it = part_json.find("kind");
            if (id_it == part_json.end() || !id_it->is_string() ||
                function_it == part_json.end() || !function_it->is_string() ||
                kind_it == part_json.end() || !kind_it->is_string())
                continue;
            const std::string& kind = kind_it->get_ref<const std::string &>();
            if (kind != "fan" && kind != "damper")
                continue;
            const int function = function_from_string(function_it->get_ref<const std::string &>());
            if (function < 0 || is_fixed_fan_index(function))
                continue;
            AirParts part;
            part.type = kind == "damper" ? int(AIR_DOOR_TYPE) : int(AIR_FAN_TYPE);
            part.id   = function;
            part.func = function;
            if (const auto it = part_json.find("state_percent"); it != part_json.end() && it->is_number_integer())
                part.state = it->get<int>();
            if (const auto it = part_json.find("min_percent"); it != part_json.end() && it->is_number_integer())
                part.range_start = it->get<int>();
            if (const auto it = part_json.find("max_percent"); it != part_json.end() && it->is_number_integer())
                part.range_end = it->get<int>();
            m_air_duct_data.parts.push_back(part);
            part_ids[id_it->get<std::string>()] = function;
        }
    }

    if (const auto modes_it = airflow.find("modes"); modes_it != airflow.end() && modes_it->is_array()) {
        m_air_duct_data.modes.clear();
        for (const auto &mode_json : *modes_it) {
            if (!mode_json.is_object())
                continue;
            const auto mode_it = mode_json.find("mode");
            if (mode_it == mode_json.end() || !mode_it->is_string())
                continue;
            const int id = mode_from_string(mode_it->get_ref<const std::string &>());
            if (id < 0)
                continue;
            AirMode mode;
            mode.id = id;
            const auto append_parts = [&mode_json, &part_ids](const char *key, std::vector<int> &out) {
                const auto it = mode_json.find(key);
                if (it == mode_json.end() || !it->is_array())
                    return;
                for (const auto &part_it : *it) {
                    if (!part_it.is_string())
                        continue;
                    const auto mapped = part_ids.find(part_it.get_ref<const std::string &>());
                    if (mapped != part_ids.end() && !is_fixed_fan_index(mapped->second))
                        out.push_back(mapped->second);
                }
            };
            append_parts("manual_parts", mode.ctrl);
            append_parts("off_parts", mode.off);
            m_air_duct_data.modes[id] = mode;
        }
    }
}
