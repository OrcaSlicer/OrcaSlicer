#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The commands the device layer sends to a printer, one builder per wire message, in the dialect every
// printer agent receives (OPCP 1.1, which is Bambu's MQTT JSON). Each returns the message without
// sending it; `sequence_id` is the number from PrinterSequenceIds. The namespaces mirror the message's
// top-level key. Field names, types and values are the wire contract, so a builder never changes one
// without changing every agent that translates it.
namespace Slic3r::OPCP {

using json = nlohmann::json;

namespace info {
json get_version(int sequence_id);

// The query of info.get_print_history (OPCP 05): the jobs matching each field given, newest
// first, from `offset`, at most `limit`. An empty filter or status list matches every job.
struct PrintHistoryQuery
{
    std::string              filter;
    std::vector<std::string> status;
    std::optional<std::int64_t> since;
    std::optional<std::int64_t> until;
    int offset = 0;
    int limit  = 50;
};

json get_print_history(int sequence_id, const PrintHistoryQuery& query);
// Asks for the newest `limit` jobs of the printer's print history, 1 to 50.
json get_print_history(int sequence_id, int limit);

// Delete jobs from the print history, by ids (1 to 50), by a started_time range, or all.
json delete_print_history(int sequence_id, const std::vector<std::string>& ids);
json delete_print_history_range(int sequence_id, std::optional<std::int64_t> since, std::optional<std::int64_t> until);
json delete_print_history_all(int sequence_id);
} // namespace info

namespace pushing {
json pushall(int sequence_id);
// `command` is "start" or "stop".
json pushing(int sequence_id, const std::string& command);
} // namespace pushing

namespace system {
// Closes the print-error dialog for `print_error` on the printer's screen.
json close_print_error_dialog(int sequence_id, uint32_t print_error);
json ledctrl(int sequence_id, const std::string& led_node, const std::string& led_mode, int on_time, int off_time, int loops, int interval);
// `config`: 0 off, 1 warn, 2 pause the print.
json set_door_stat(int sequence_id, int config);
json print_cache_set(int sequence_id, bool save);
// A command for an extension the manifest lists (OPCP 05, system.ext_cmd). Parameters are copied
// before `name` and `action`, which the protocol reserves.
json ext_cmd(int sequence_id, const std::string& name, const std::string& action,
              const json& params = json::object());
} // namespace system

namespace upgrade {
json upgrade_confirm(int sequence_id);
json consistency_confirm(int sequence_id);
json start(int sequence_id, const std::string& url, const std::string& module, const std::string& version);
} // namespace upgrade

namespace print {
json clean_print_error(int sequence_id, const std::string& subtask_id, uint32_t print_error);
json skip_objects(int sequence_id, const std::vector<int>& object_ids);
json stop(int sequence_id);
json stop_job(int sequence_id, const std::string& job_id);
json pause(int sequence_id);
json resume(int sequence_id);
// Stops the printer at once, ahead of anything queued; a job cannot be resumed afterwards.
json emergency_stop(int sequence_id);
// Turns the stepper motors off, so that no axis stays homed.
json motors_off(int sequence_id);
// Runs `script` on the firmware as a console does; `script` is gcode_script()'s.
json gcode_line(int sequence_id, const std::string& script);
json idle_ignore(int sequence_id, const std::string& error, int type);
// An answer to an HMS error during a job: `command` is "resume", "ignore" or "stop".
json hms_action(int sequence_id, const std::string& command, const std::string& error, const std::string& job_id);
json stop_buzzer(int sequence_id);
json set_nozzle_temp(int sequence_id, int extruder_index, int target_temp);
json refresh_nozzle(int sequence_id);
json nozzle_rack_move(int sequence_id, const std::string& rack_id, const std::string& position);
json nozzle_rack_read(int sequence_id, const std::string& rack_id, std::optional<int> position_id = std::nullopt);
json nozzle_rack_confirm(int sequence_id, const std::string& rack_id, std::optional<int> position_id = std::nullopt);
json set_chamber_temp(int sequence_id, int temp);
json set_filament_box_temp(int sequence_id, int id, int temp);
json select_extruder(int sequence_id, int extruder_index);
json set_extrusion_length(int sequence_id, int extruder_index, int length);
json print_speed(int sequence_id, int level);
// One print option: `key` names it, as in {"sound_enable": false}.
json print_option(int sequence_id, const std::string& key, const json& value);
json print_option_auto_recovery(int sequence_id, int option, bool auto_recovery);
json close_air_filter(int sequence_id);
json ams_user_setting(int sequence_id, bool startup_read_option, bool tray_read_option, bool calibrate_remain_flag);
// `action` is one of "resume", "reset", "pause", "done", "abort".
json ams_control(int sequence_id, const std::string& action);
json auto_stop_ams_dry(int sequence_id);
json ams_reset(int sequence_id);
json ams_filament_drying(int sequence_id,
                         int ams_id,
                         int mode,
                         const std::string& filament,
                         int temp,
                         int duration_hours,
                         bool rotate_tray,
                         int cooling_temp,
                         bool close_power_conflict);
} // namespace print

namespace camera {
json ipcam_record_set(int sequence_id, bool enable);
json ipcam_timelapse(int sequence_id, bool enable);
json ipcam_resolution_set(int sequence_id, const std::string& resolution);
json ipcam_cap_pic_set(int sequence_id, bool enable);
// `storage` names the internal or the external storage of a Bambu printer, and is left out when empty:
// an OPCP printer has one timelapse storage (OPCP 08, Timelapse storage).
json timelapse_storage_check(int sequence_id, const std::string& storage, int total_layer);
json delete_oldest_timelapse(int sequence_id, const std::string& storage, int total_layer);
} // namespace camera

namespace xcam {
// `sensitivity` is left out when empty.
json xcam_control_set(int sequence_id, const std::string& module_name, bool on, const std::string& sensitivity = "");
} // namespace xcam

// A valid OPCP extension name or action: lower-case letters a-z, digits, '_', '-' and '.',
// beginning with a letter or a digit (OPCP 12, The extensions object; OPCP 05, system.ext_cmd).
bool extension_identifier_valid(const std::string& text);

// The G-code lines of `text`, as a person types or pastes them into a console, in the form
// print.gcode_line takes them: each line ends with "\n", whatever line breaks the text had, and blank
// lines are left out. Empty when no line holds a command (OPCP 05, print.gcode_line).
std::string gcode_script(const std::string& text);

// The outcome an OPCP printer's reply reports in its integer `result`: 0 on success, a negative code
// on failure (OPCP 03, Reply fields and Error model). A message without an integer `result`, such as
// a status report, neither succeeded nor failed.
bool reply_succeeded(const json& reply);
// The negative code of a failed reply, -1 for an unrecognized positive result,
// or 0 when the reply did not fail.
int reply_failure(const json& reply);

// An OPCP tool id, "T3", as its tool index 3; -1 for anything else (OPCP 06, Topology).
int tool_index(const json& id);

// Number of characters in `text`: its UTF-8 code points, or the bytes of an invalid sequence.
std::size_t utf8_length(const std::string& text);

// One job of a printer's print history (OPCP 05, info.get_print_history). A value the printer sends as
// null, because it does not know it or the job has not ended, is left empty.
struct PrintJob
{
    std::string                 id;
    std::optional<std::string>  file_name; // relative to the gcodes root
    // "printing", "paused", "completed", "cancelled", "failed" or "interrupted".
    std::string                 status;
    std::int64_t                started_time = 0;
    std::optional<std::int64_t> ended_time;
    std::optional<std::int64_t> duration_seconds;
};

// The jobs of a successful info.get_print_history reply, newest first as the printer lists them, and
// whether the printer left older ones out. A job without an id, with a status the protocol does not
// define or without a start time is left out. False for a reply without a jobs array. When `total`
// is given it receives the reply's `total` (the number of matching jobs), or nullopt when the reply
// carries none.
bool read_print_history(const json& reply, std::vector<PrintJob>& jobs, bool& truncated,
                        std::optional<std::int64_t>* total = nullptr);

// A reply to info.delete_print_history: `result` is 0 on success and negative on failure;
// `failed` holds the ids not known to be deleted (absent on a whole-request refusal and on
// success), `deleted` the jobs a range or all deleted, and `reason` the printer's text.
struct PrintHistoryDeleteOutcome
{
    int                         result   = 0;
    bool                        has_failed = false;
    std::vector<std::string>    failed;
    std::optional<std::int64_t> deleted;
    std::string                 reason;
};

// Reads a reply to info.delete_print_history. False when the reply is not an object or carries no
// integer `result`.
bool read_print_history_delete(const json& reply, PrintHistoryDeleteOutcome& outcome);

// Whether `status` is one of the six statuses info.get_print_history defines.
bool print_history_status_valid(const std::string& status);

} // namespace Slic3r::OPCP
