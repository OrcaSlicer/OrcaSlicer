#include "OPCPCommands.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace Slic3r::OPCP {

namespace {

// {"<ns>": {"command": ..., "sequence_id": "<n>"}}, the shape every command starts from.
json command(const char* ns, const std::string& name, int sequence_id)
{
    json j;
    j[ns]["command"]     = name;
    j[ns]["sequence_id"] = std::to_string(sequence_id);
    return j;
}

} // namespace

namespace info {
json get_version(int sequence_id) { return command("info", "get_version", sequence_id); }

json get_print_history(int sequence_id, const PrintHistoryQuery& query)
{
    json j = command("info", "get_print_history", sequence_id);
    if (!query.filter.empty())
        j["info"]["filter"] = query.filter;
    if (!query.status.empty())
        j["info"]["status"] = query.status;
    if (query.since)
        j["info"]["since"] = *query.since;
    if (query.until)
        j["info"]["until"] = *query.until;
    if (query.offset > 0)
        j["info"]["offset"] = query.offset;
    j["info"]["limit"] = std::clamp(query.limit, 1, 50);
    return j;
}

json get_print_history(int sequence_id, int limit)
{
    PrintHistoryQuery query;
    query.limit = limit;
    return get_print_history(sequence_id, query);
}

json delete_print_history(int sequence_id, const std::vector<std::string>& ids)
{
    json j         = command("info", "delete_print_history", sequence_id);
    j["info"]["ids"] = ids;
    return j;
}

json delete_print_history_range(int sequence_id, std::optional<std::int64_t> since, std::optional<std::int64_t> until)
{
    json j = command("info", "delete_print_history", sequence_id);
    if (since)
        j["info"]["since"] = *since;
    if (until)
        j["info"]["until"] = *until;
    return j;
}

json delete_print_history_all(int sequence_id)
{
    json j           = command("info", "delete_print_history", sequence_id);
    j["info"]["all"] = true;
    return j;
}
} // namespace info

namespace pushing {
json pushall(int sequence_id)
{
    json j                      = command("pushing", "pushall", sequence_id);
    j["pushing"]["version"]     = 1;
    j["pushing"]["push_target"] = 1;
    return j;
}

json pushing(int sequence_id, const std::string& command) { return Slic3r::OPCP::command("pushing", command, sequence_id); }
} // namespace pushing

namespace system {
json close_print_error_dialog(int sequence_id, uint32_t print_error)
{
    json j                = command("system", "uiop", sequence_id);
    j["system"]["name"]   = "print_error";
    j["system"]["action"] = "close";
    j["system"]["source"] = 1; // 0 the printer's screen, 1 the slicer
    j["system"]["type"]   = "dialog";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%08X", static_cast<unsigned>(print_error));
    j["system"]["err"] = std::string(buf);
    return j;
}

json ledctrl(int sequence_id, const std::string& led_node, const std::string& led_mode, int on_time, int off_time, int loops, int interval)
{
    json j                       = command("system", "ledctrl", sequence_id);
    j["system"]["led_node"]      = led_node;
    j["system"]["led_mode"]      = led_mode;
    j["system"]["led_on_time"]   = on_time;
    j["system"]["led_off_time"]  = off_time;
    j["system"]["loop_times"]    = loops;
    j["system"]["interval_time"] = interval;
    return j;
}

json set_door_stat(int sequence_id, int config)
{
    json j                = command("system", "set_door_stat", sequence_id);
    j["system"]["config"] = config;
    return j;
}

json print_cache_set(int sequence_id, bool save)
{
    json j                = command("system", "print_cache_set", sequence_id);
    j["system"]["config"] = save;
    return j;
}

json ext_cmd(int sequence_id, const std::string& name, const std::string& action, const json& params)
{
    json j         = command("system", "ext_cmd", sequence_id);
    json extension = params.is_object() ? params : json::object();
    extension["name"]   = name;
    extension["action"] = action;
    j["system"]["extension"] = std::move(extension);
    return j;
}
} // namespace system

namespace upgrade {
namespace {
json from_slicer(const char* name, int sequence_id)
{
    json j                 = command("upgrade", name, sequence_id);
    j["upgrade"]["src_id"] = 1; // 1 for the slicer
    return j;
}
} // namespace

json upgrade_confirm(int sequence_id) { return from_slicer("upgrade_confirm", sequence_id); }
json consistency_confirm(int sequence_id) { return from_slicer("consistency_confirm", sequence_id); }

json start(int sequence_id, const std::string& url, const std::string& module, const std::string& version)
{
    json j                  = from_slicer("start", sequence_id);
    j["upgrade"]["url"]     = url;
    j["upgrade"]["module"]  = module;
    j["upgrade"]["version"] = version;
    return j;
}
} // namespace upgrade

namespace print {
namespace {
json with_param(const char* name, int sequence_id, const std::string& param)
{
    json j              = command("print", name, sequence_id);
    j["print"]["param"] = param;
    return j;
}
} // namespace

json clean_print_error(int sequence_id, const std::string& subtask_id, uint32_t print_error)
{
    json j                    = command("print", "clean_print_error", sequence_id);
    j["print"]["subtask_id"]  = subtask_id;
    j["print"]["print_error"] = print_error;
    return j;
}

json skip_objects(int sequence_id, const std::vector<int>& object_ids)
{
    json j                 = command("print", "skip_objects", sequence_id);
    j["print"]["obj_list"] = object_ids;
    return j;
}

json stop(int sequence_id) { return with_param("stop", sequence_id, ""); }

json stop_job(int sequence_id, const std::string& job_id)
{
    json j               = stop(sequence_id);
    j["print"]["job_id"] = job_id;
    return j;
}

json pause(int sequence_id) { return with_param("pause", sequence_id, ""); }
json resume(int sequence_id) { return with_param("resume", sequence_id, ""); }
json emergency_stop(int sequence_id) { return command("print", "emergency_stop", sequence_id); }
json motors_off(int sequence_id) { return command("print", "motors_off", sequence_id); }
json gcode_line(int sequence_id, const std::string& script) { return with_param("gcode_line", sequence_id, script); }

json idle_ignore(int sequence_id, const std::string& error, int type)
{
    json j             = command("print", "idle_ignore", sequence_id);
    j["print"]["err"]  = error;
    j["print"]["type"] = type;
    return j;
}

json hms_action(int sequence_id, const std::string& command, const std::string& error, const std::string& job_id)
{
    json j               = with_param(command.c_str(), sequence_id, "reserve");
    j["print"]["err"]    = error;
    j["print"]["job_id"] = job_id;
    return j;
}

json stop_buzzer(int sequence_id)
{
    json j             = command("print", "buzzer_ctrl", sequence_id);
    j["print"]["mode"] = 0;
    return j;
}

json set_nozzle_temp(int sequence_id, int extruder_index, int target_temp)
{
    json j                       = command("print", "set_nozzle_temp", sequence_id);
    j["print"]["extruder_index"] = extruder_index;
    j["print"]["target_temp"]    = target_temp;
    return j;
}

json refresh_nozzle(int sequence_id) { return command("print", "refresh_nozzle", sequence_id); }

json nozzle_rack_move(int sequence_id, const std::string& rack_id, const std::string& position)
{
    json j                 = command("print", "nozzle_rack_move", sequence_id);
    j["print"]["rack_id"] = rack_id;
    j["print"]["position"] = position;
    return j;
}

json nozzle_rack_read(int sequence_id, const std::string& rack_id, std::optional<int> position_id)
{
    json j                 = command("print", "nozzle_rack_read", sequence_id);
    j["print"]["rack_id"] = rack_id;
    if (position_id)
        j["print"]["position_id"] = *position_id;
    return j;
}

json nozzle_rack_confirm(int sequence_id, const std::string& rack_id, std::optional<int> position_id)
{
    json j                 = command("print", "nozzle_rack_confirm", sequence_id);
    j["print"]["rack_id"] = rack_id;
    if (position_id)
        j["print"]["position_id"] = *position_id;
    return j;
}

json set_chamber_temp(int sequence_id, int temp)
{
    json j                = command("print", "set_ctt", sequence_id);
    j["print"]["ctt_val"] = temp;
    return j;
}

json set_filament_box_temp(int sequence_id, int id, int temp)
{
    json j             = command("print", "set_filament_box_temp", sequence_id);
    j["print"]["id"]   = id;
    j["print"]["temp"] = temp;
    return j;
}

json select_extruder(int sequence_id, int extruder_index)
{
    json j                       = command("print", "select_extruder", sequence_id);
    j["print"]["extruder_index"] = extruder_index;
    return j;
}

json set_extrusion_length(int sequence_id, int extruder_index, int length)
{
    json j                       = command("print", "set_extrusion_length", sequence_id);
    j["print"]["extruder_index"] = extruder_index;
    j["print"]["length"]         = length;
    return j;
}

json print_speed(int sequence_id, int level) { return with_param("print_speed", sequence_id, std::to_string(level)); }

json print_option(int sequence_id, const std::string& key, const json& value)
{
    json j          = command("print", "print_option", sequence_id);
    j["print"][key] = value;
    return j;
}

json print_option_auto_recovery(int sequence_id, int option, bool auto_recovery)
{
    json j               = print_option(sequence_id, "auto_recovery", auto_recovery);
    j["print"]["option"] = option;
    return j;
}

json close_air_filter(int sequence_id) { return command("print", "close_air_filt", sequence_id); }

json ams_user_setting(int sequence_id, bool startup_read_option, bool tray_read_option, bool calibrate_remain_flag)
{
    json j                              = command("print", "ams_user_setting", sequence_id);
    j["print"]["ams_id"]                = -1; // every unit
    j["print"]["startup_read_option"]   = startup_read_option;
    j["print"]["tray_read_option"]      = tray_read_option;
    j["print"]["calibrate_remain_flag"] = calibrate_remain_flag;
    return j;
}

json ams_control(int sequence_id, const std::string& action) { return with_param("ams_control", sequence_id, action); }
json auto_stop_ams_dry(int sequence_id) { return command("print", "auto_stop_ams_dry", sequence_id); }
json ams_reset(int sequence_id) { return command("print", "ams_reset", sequence_id); }

json ams_filament_drying(int sequence_id,
                         int ams_id,
                         int mode,
                         const std::string& filament,
                         int temp,
                         int duration_hours,
                         bool rotate_tray,
                         int cooling_temp,
                         bool close_power_conflict)
{
    json j                             = command("print", "ams_filament_drying", sequence_id);
    j["print"]["ams_id"]               = ams_id;
    j["print"]["mode"]                 = mode;
    j["print"]["filament"]             = filament;
    j["print"]["temp"]                 = temp;
    j["print"]["duration"]             = duration_hours;
    j["print"]["humidity"]             = 0;
    j["print"]["rotate_tray"]          = rotate_tray;
    j["print"]["cooling_temp"]         = cooling_temp;
    j["print"]["close_power_conflict"] = close_power_conflict;
    return j;
}
} // namespace print

namespace camera {
namespace {
json control(const char* name, int sequence_id, bool enable)
{
    json j                 = command("camera", name, sequence_id);
    j["camera"]["control"] = enable ? "enable" : "disable";
    return j;
}
} // namespace

json ipcam_record_set(int sequence_id, bool enable) { return control("ipcam_record_set", sequence_id, enable); }
json ipcam_timelapse(int sequence_id, bool enable) { return control("ipcam_timelapse", sequence_id, enable); }
json ipcam_cap_pic_set(int sequence_id, bool enable) { return control("ipcam_cap_pic_set", sequence_id, enable); }

json ipcam_resolution_set(int sequence_id, const std::string& resolution)
{
    json j                    = command("camera", "ipcam_resolution_set", sequence_id);
    j["camera"]["resolution"] = resolution;
    return j;
}

json timelapse_storage_check(int sequence_id, const std::string& storage, int total_layer)
{
    json j                     = command("camera", "ipcam_get_media_info", sequence_id);
    j["camera"]["sub_command"] = "is_timelapse_storage_enough";
    if (!storage.empty())
        j["camera"]["storage"] = storage;
    j["camera"]["total_layer"] = total_layer;
    return j;
}

json delete_oldest_timelapse(int sequence_id, const std::string& storage, int total_layer)
{
    json j = command("camera", "ipcam_delete_oldest_timelapse", sequence_id);
    if (!storage.empty())
        j["camera"]["storage"] = storage;
    j["camera"]["total_layer"] = total_layer;
    return j;
}
} // namespace camera

namespace xcam {
json xcam_control_set(int sequence_id, const std::string& module_name, bool on, const std::string& sensitivity)
{
    json j                   = command("xcam", "xcam_control_set", sequence_id);
    j["xcam"]["module_name"] = module_name;
    j["xcam"]["control"]     = on;
    j["xcam"]["enable"]      = on;   // older firmware reads this
    j["xcam"]["print_halt"]  = true; // older firmware reads this
    if (!sensitivity.empty())
        j["xcam"]["halt_print_sensitivity"] = sensitivity;
    return j;
}
} // namespace xcam

bool extension_identifier_valid(const std::string& text)
{
    if (text.empty())
        return false;
    const auto first = static_cast<unsigned char>(text.front());
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9')))
        return false;
    for (const char c : text) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
            return false;
    }
    return true;
}

std::string gcode_script(const std::string& text)
{
    std::string script;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find_first_of("\r\n", start);
        if (end == std::string::npos)
            end = text.size();
        const std::string line = text.substr(start, end - start);
        if (line.find_first_not_of(" \t") != std::string::npos)
            script += line + "\n";
        // "\r\n" is one break.
        start = end + (text.compare(end, 2, "\r\n") == 0 ? 2 : 1);
    }
    return script;
}

bool reply_succeeded(const json& reply)
{
    const auto it = reply.find("result");
    return it != reply.end() && it->is_number_integer() && *it == 0;
}

int reply_failure(const json& reply)
{
    const auto it = reply.find("result");
    if (it == reply.end() || !it->is_number_integer())
        return 0;
    if (it->is_number_unsigned())
        return it->get<std::uint64_t>() == 0 ? 0 : -1;
    const auto result = it->get<std::int64_t>();
    if (result > 0 || result < std::numeric_limits<int>::min())
        return -1;
    return static_cast<int>(result);
}

int tool_index(const json& id)
{
    if (!id.is_string())
        return -1;
    const std::string text = id.get<std::string>();
    if (text.size() < 2 || text[0] != 'T')
        return -1;
    int tool = -1;
    const auto result = std::from_chars(text.data() + 1, text.data() + text.size(), tool);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() && tool >= 0 ? tool : -1;
}

std::size_t utf8_length(const std::string& text)
{
    std::size_t count = 0;
    for (const unsigned char c : text)
        if ((c & 0xC0) != 0x80)
            ++count;
    return count;
}

bool print_history_status_valid(const std::string& status)
{
    return status == "printing" || status == "paused" || status == "completed" || status == "cancelled" ||
           status == "failed" || status == "interrupted";
}

bool read_print_history(const json& reply, std::vector<PrintJob>& jobs, bool& truncated, std::optional<std::int64_t>* total)
{
    jobs.clear();
    truncated = false;
    if (total)
        *total = std::nullopt;
    if (!reply.is_object())
        return false;
    const auto jobs_it = reply.find("jobs");
    if (jobs_it == reply.end() || !jobs_it->is_array())
        return false;
    if (total) {
        const auto total_it = reply.find("total");
        if (total_it != reply.end() && total_it->is_number_integer()) {
            const std::int64_t value = total_it->get<std::int64_t>();
            if (value >= 0)
                *total = value;
        }
    }
    static const std::vector<std::string> statuses = {"printing", "paused", "completed", "cancelled", "failed", "interrupted"};
    const auto seconds = [](const json& job, const char* key) -> std::optional<std::int64_t> {
        const auto it = job.find(key);
        if (it == job.end() || !it->is_number_integer())
            return std::nullopt;
        return it->get<std::int64_t>();
    };
    for (const json& item : *jobs_it) {
        if (!item.is_object())
            continue;
        const auto id_it     = item.find("id");
        const auto status_it = item.find("status");
        PrintJob   job;
        job.id     = id_it != item.end() && id_it->is_string() ? id_it->get<std::string>() : std::string();
        job.status = status_it != item.end() && status_it->is_string() ? status_it->get<std::string>() : std::string();
        const std::optional<std::int64_t> started = seconds(item, "started_time");
        if (job.id.empty() || utf8_length(job.id) > 64 || !started ||
            std::find(statuses.begin(), statuses.end(), job.status) == statuses.end())
            continue;
        job.started_time = *started;
        if (const auto name_it = item.find("file_name"); name_it != item.end() && name_it->is_string())
            job.file_name = name_it->get<std::string>();
        job.ended_time       = seconds(item, "ended_time");
        job.duration_seconds = seconds(item, "duration_seconds");
        jobs.push_back(std::move(job));
    }
    const auto truncated_it = reply.find("truncated");
    truncated               = truncated_it != reply.end() && truncated_it->is_boolean() && truncated_it->get<bool>();
    return true;
}

bool read_print_history_delete(const json& reply, PrintHistoryDeleteOutcome& outcome)
{
    outcome = PrintHistoryDeleteOutcome{};
    if (!reply.is_object())
        return false;
    const auto result_it = reply.find("result");
    if (result_it == reply.end() || !result_it->is_number_integer())
        return false;
    outcome.result = reply_failure(reply);
    if (const auto failed_it = reply.find("failed"); failed_it != reply.end()) {
        if (!failed_it->is_array())
            return false;
        outcome.has_failed = true;
        for (const json& item : *failed_it) {
            if (!item.is_string())
                return false;
            outcome.failed.push_back(item.get<std::string>());
        }
    }
    if (const auto deleted_it = reply.find("deleted"); deleted_it != reply.end()) {
        if (!deleted_it->is_number_integer())
            return false;
        const std::int64_t value = deleted_it->get<std::int64_t>();
        if (value >= 0)
            outcome.deleted = value;
    }
    if (const auto reason_it = reply.find("reason"); reason_it != reply.end() && reason_it->is_string())
        outcome.reason = reason_it->get<std::string>();
    return true;
}

} // namespace Slic3r::OPCP
