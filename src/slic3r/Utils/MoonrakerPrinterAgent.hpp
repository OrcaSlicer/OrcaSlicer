#ifndef __MOONRAKER_PRINTER_AGENT_HPP__
#define __MOONRAKER_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"

#include <functional>
#include <future>
#include <chrono>
#include <cstdint>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>
#include <vector>

namespace Slic3r {
class AppConfig;
class ICloudServiceAgent;
class PresetBundle;
class PresetCollection;
}

namespace Slic3r {

// The Device tab's toolhead switch (T<n>): the status report shows the toolhead switching while the G-code runs, and
// the toolhead selector unlocks once it ends, whether it worked or not. Thread-safe.
class MoonrakerToolSelectTracker
{
public:
    // A switch starts; returns the request to finish
    uint64_t start();
    // The request ended; a request another one has superseded changes nothing
    void finish(uint64_t request, bool success);
    // ES_SWITCHING while the latest request runs, ES_SWITCHING_FAILED once after it failed, ES_IDLE otherwise
    DevExtderSwitchState next_state();
    // Forgets the switch of a printer the agent left; its request finishes nothing
    void reset();

private:
    std::mutex m_mutex;
    uint64_t   m_latest  = 0;
    bool       m_running = false;
    bool       m_failed  = false;
};

// One reported slot, before build_ams_payload turns it into a device-model tray.
struct MoonrakerAmsTrayData {
    int         slot_index = 0;      // 0-based index in the agent's slot order
    bool        has_filament = false;
    std::string tray_type;           // Material type (e.g., "PLA", "ASA")
    std::string tray_color;          // Raw color (#RRGGBB, 0xRRGGBB, or RRGGBBAA)
    std::vector<std::string> tray_colors; // Optional: every color of a multi-color spool, in order (same formats).
                                          // Used when it holds two or more; otherwise tray_color is the only one.
    bool        colors_gradient = false;  // With tray_colors: blend them as a gradient instead of drawing segments
    std::string tray_info_idx;       // Filament ID (optional)
    int         bed_temp = 0;        // Optional
    int         nozzle_temp = 0;     // Optional
    int         extruder_index = -1; // 0-based printer extruder the slot feeds, -1 when not reported
    int         remain = -1;         // Filament left, 0..100; -1 when the printer does not report it
    std::string tag_uid;             // Non-empty for NFC/RFID-tagged slots, which are never pushed
    std::string slot_name;           // Printer's slot name (AFC lane key, e.g. "lane1"); "" = none
    std::string unit;                // Changer unit's stable id ("Turtle_1"); "" = flat
    std::string unit_label;          // Unit display name; falls back to the id
    std::string head;                // Klipper extruder fed ("extruder1"); "" = unknown
    int         slot = 0;            // Position within its unit
    int         virtual_tool = -1;   // T<n> currently mapped to the slot; -1 = unknown
};

// Orca: filament-changer dialects a Moonraker printer reports slots in, and the g-code each takes.
// AFC addresses lanes by name, Happy Hare gates by index; neither carries vendor or sub-type.
namespace MoonrakerFilamentDialect {
enum class Dialect { none, afc_lane_data, happy_hare };
bool        dialect_supports_push(Dialect dialect);
std::string dialect_name(Dialect dialect);
int extruder_index_from_name(const std::string& name); // "extruder" -> 0, "extruder2" -> 2, else -1
std::vector<std::string> afc_push_scripts(const IPrinterAgent::FilamentSlotInfo& info);
std::string              happy_hare_push_script(const IPrinterAgent::FilamentSlotInfo& info);
// Print-start scripts: reset the map, assign each used tool, then SD start. tool_to_slot_1based:
// index = 0-based tool, value = 1-based slot, 0 = unassigned. Empty when a used AFC slot has no name.
// The *_mapping_script forms stop before the SD start, for a caller that starts the print itself.
std::string afc_mapping_script(const std::vector<int>& tool_to_slot_1based, const std::vector<std::string>& slot_names);
std::string happy_hare_mapping_script(const std::vector<int>& tool_to_slot_1based);
std::string afc_mapping_start_script(const std::string& filename, const std::vector<int>& tool_to_slot_1based,
                                     const std::vector<std::string>& slot_names);
std::string happy_hare_mapping_start_script(const std::string& filename, const std::vector<int>& tool_to_slot_1based);
// SD start with OPENACE_MAP="[[sliced,virtual],...]" (0-based); no reset, the job map ends with the job.
std::string openace_mapping_start_script(const std::string& filename, const std::vector<int>& tool_to_slot_1based);
// Highest T<n> + 1 in /printer/gcode/help; not the count, since toolchanger T0..T3 have no help
// text and are not listed. 0 = none found.
int tool_count_from_gcode_help(const nlohmann::json& help);
// Every lane names its unit and its slot in that unit, so no AFC_stepper query is needed.
bool lane_data_has_topology(const nlohmann::json& lanes);
// Fills in the unit, slot and extruder a lane_data entry leaves out or blank from its AFC_stepper status object.
void complete_lane_data(nlohmann::json& lanes, const nlohmann::json& status);
// One lane_data entry ("lane" = virtual tool, "unit", optional "unit_name", "slot", "extruder_index" or "extruder"), a
// record defined together with the AFC developers; false when it has no lane index. tray_info_idx is the entry's own
// filament_id, left to the caller when it has none.
bool read_lane_data_entry(const std::string& key, const nlohmann::json& lane, MoonrakerAmsTrayData& tray);
// Pairs of lane names that claim the same unit and slot, in lane order.
std::vector<std::pair<std::string, std::string>> duplicate_unit_slots(const std::vector<MoonrakerAmsTrayData>& trays);
} // namespace MoonrakerFilamentDialect

class MoonrakerPrinterAgent : public IPrinterAgent
{
public:
    explicit MoonrakerPrinterAgent(std::string log_dir);
    ~MoonrakerPrinterAgent() override;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    // Cloud Agent Dependency
    void set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud) override;

    // Communication
    int send_message(std::string dev_id, std::string json_str, int qos, int flag) override;
    int connect_printer(const PrinterConnectionParams& params) override;
    int disconnect_printer() override;
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override;

    // Discovery
    bool start_discovery(bool start, bool sending) override;

    // Binding
    int bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect) override;
    int set_server_callback(OnServerErrFn fn) override;

    // Machine Selection
    std::string get_user_selected_machine() override;
    int set_user_selected_machine(std::string dev_id) override;
    // Uses the connected printer's host, scheme and port, if configured.
    std::string get_printer_web_url(const std::string& dev_id) const override;

    // Print Job Operations
    bool supports_upload_directories() const override { return true; }
    // The real upload goes over HTTP and reports a wrong address or API key itself
    bool requires_upload_check() const override { return false; }
    int start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;
    int start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;

    // Callbacks
    int set_on_ssdp_msg_fn(OnMsgArrivedFn fn) override;
    int set_on_printer_connected_fn(OnPrinterConnectedFn fn) override;
    int set_on_subscribe_failure_fn(GetSubscribeFailureFn fn) override;
    int set_on_message_fn(OnMessageFn fn) override;
    int set_on_user_message_fn(OnMessageFn fn) override;
    int set_on_local_connect_fn(OnLocalConnectedFn fn) override;
    int set_on_local_message_fn(OnMessageFn fn) override;
    int set_queue_on_main_fn(QueueOnMainFn fn) override;

    // Pull-mode agent (on-demand filament sync)
    FilamentSyncMode get_filament_sync_mode() const override { return FilamentSyncMode::pull; }
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;
    // Writes use the dialect the last fetch read.
    bool supports_filament_push() const override;
    bool push_filament_info(std::string dev_id, const FilamentSlotInfo& info) override;
    // AFC and Happy Hare take the map before the print starts.
    bool supports_print_time_mapping() const override;
    bool send_filament_mapping(const std::string& dev_id, const std::vector<int>& tool_to_slot) override;
    bool bind_device_connection(const std::string& dev_id, const std::string& address, const std::string& access_code, bool use_ssl) override;
    std::vector<MachineTopology::MaterialUnit> material_units() const override;

    // The cameras found at connection: every enabled webcam Moonraker lists that the player can open. The getters
    // below describe the selected one, the first unless the user picked another.
    CameraStreamMode        get_camera_stream_mode() const override;
    std::string             get_camera_url() const override;
    CameraOrientation       get_camera_orientation() const override;
    std::vector<CameraInfo> get_cameras() const override;
    int                     get_selected_camera_index() const override;
    bool                    select_camera(int index) override;

    // Every enabled webcam of a /server/webcams/list answer the player can open, in Moonraker's order: its MJPEG or
    // RTSP stream when the player can open it, else its snapshot. Relative URLs are resolved against the origin of
    // base_url, as the web frontends do. Only http, https, rtsp and rtsps URLs are taken. Its flip_horizontal,
    // flip_vertical and rotation give the orientation. A webcam without a name has an empty one, for the Device tab to
    // number; one without a uid is known by its name, or by its position when it has neither.
    static std::vector<CameraInfo> parse_webcams(const nlohmann::json& webcams, const std::string& base_url);
    // The most toolheads the status report lists
    static constexpr int MAX_TOOLHEADS = DevAgentToolheads::MAX_TOOLHEADS;
    // The cached extruder objects ("extruder", "extruder1", ...) by their index, in order, at most MAX_TOOLHEADS
    static std::vector<std::pair<int, const nlohmann::json*>> collect_extruder_status(const nlohmann::json& status);
    // The status report MachineObject parses, from the cached Moonraker objects
    // chamber_light: the Klipper object (LED or output pin) shown as the chamber light, or empty for none;
    // chamber_sensor: the Klipper object whose temperature is the chamber's, or empty for none;
    // estimated_time: the slicer's estimate of the printed file's print time in seconds, from its metadata, if known
    static nlohmann::json build_print_payload(const nlohmann::json&        status,
                                              const std::set<std::string>& objects,
                                              bool                         has_storage,
                                              const std::string&           chamber_light  = {},
                                              const std::string&           chamber_sensor = {},
                                              MoonrakerToolSelectTracker*  tool_select    = nullptr,
                                              std::optional<double>        estimated_time = std::nullopt);
    // A Klipper heater whose target temperature the Device tab sets
    struct DeviceHeater
    {
        std::string object;       // Klipper object (full name, "heater_generic chamber"), or empty for none
        int         max_temp = 0; // the highest target it takes
        int         min_temp = 0; // the lowest target it takes, besides the 0 that turns it off
        std::string gcode;        // sets it when followed by the target ("M141 S"), or empty for SET_HEATER_TEMPERATURE
    };
    // The status report's "filament_box_heaters" from the cached Klipper heaters: those the printer has, each with its
    // index in `heaters` as id. `status` keeps the last values of a heater that is gone, so `objects`, the printer's
    // current ones, decides; an empty `objects` (the object list could not be read) leaves it to `status`.
    static nlohmann::json filament_box_report(const nlohmann::json&            status,
                                              const std::set<std::string>&     objects,
                                              const std::vector<DeviceHeater>& heaters);
    // The status report's fields that show the chamber's target temperature and let the Device tab set it, or that stop it
    // while the printer does not have the heater. Empty for an agent without one.
    static nlohmann::json chamber_heater_report(const nlohmann::json& status, const std::set<std::string>& objects, const DeviceHeater& heater);
    // The lowest target besides 0 that Klipper takes for a heater, from configfile's "settings": the higher of min_temp and
    // the target_min_temp of Qidi's Klipper, never below 0. 0 when they are not there.
    static int heater_min_target(const nlohmann::json& settings, const std::string& object);
    // The speed factor (percent) M220 sets for a Device tab speed level (1 silent .. 4 ludicrous), and back
    static int speed_percent_for_level(int level);
    // The object among a printer's Klipper objects that reads the chamber temperature: `preferred` when the printer has
    // it, else the first temperature sensor, temperature fan or generic heater with "chamber" in its name; empty for none
    static std::string find_chamber_sensor(const std::set<std::string>& objects, const std::string& preferred);
    static int speed_level_for_factor(double speed_factor);
    // The URL of the largest thumbnail in a /server/files/metadata answer for a file in the gcodes root, or empty
    static std::string thumbnail_url(const nlohmann::json& metadata, const std::string& base_url, const std::string& filename);
    // Those of `names` that `status` holds, or null when it lacks one that `available` lists or holds none of them. An empty
    // `available` (the object list could not be read) asks only for what `status` holds.
    static nlohmann::json pick_objects(const nlohmann::json& status, const std::set<std::string>& available, const std::set<std::string>& names);

    // JSON helper methods
    static std::string safe_json_string(const nlohmann::json& obj, const char* key);
    static int safe_json_int(const nlohmann::json& obj, const char* key);
    static std::string safe_array_string(const nlohmann::json& arr, int idx);
    static int safe_array_int(const nlohmann::json& arr, int idx);

protected:
    // Reads the filament slots from a lane_data answer alone. False, with no lane extruders kept, when no lane there holds
    // filament.
    bool apply_lane_filament_info(const nlohmann::json& lane_data);
    // GETs the lane_data database item, giving up once `cancelled` returns true. `lane_data` is null when the printer has
    // none, as without AFC; false, also with null, when it could not be read.
    bool fetch_lane_data(const std::string&           base_url,
                         const std::string&           api_key,
                         const std::function<bool()>& cancelled,
                         nlohmann::json&              lane_data) const;
    // AFC owns the slots of any printer it runs on, so agents that read their vendor's own slots try
    // it first. GETs lane_data and applies it as apply_lane_filament_info() does.
    bool fetch_afc_filament_info();
    bool afc_active() const { return m_filament_dialect == MoonrakerFilamentDialect::Dialect::afc_lane_data; }
    // Sends the changer map that send_filament_mapping() stashed; true when none was stashed.
    bool send_changer_map();
    // Cleared by each print start so a stale mapping cannot leak into a later job.
    std::vector<int> m_pending_filament_map;

    struct MoonrakerDeviceInfo
    {
        std::string dev_id;
        std::string dev_ip;
        std::string port;
        std::string api_key;
        std::string base_url;
        std::string model_id;
        std::string model_name;
        std::string model_code; // firmware model code stored on the printer record, if known ("F012")
        std::string dev_name;
        std::string version;
        std::string klippy_state;
        bool        use_ssl = false;
    } device_info;

    // Copied when the stream starts, so changes apply to the next start_status_stream(). A connection's retries read
    // reconnect_delay directly.
    struct StatusStreamTimings
    {
        std::chrono::milliseconds handshake{std::chrono::seconds(10)};      // Opening and closing handshakes
        std::chrono::milliseconds close{std::chrono::seconds(1)};           // Wait for the close frame's answer before dropping the socket
        std::chrono::milliseconds idle{std::chrono::seconds(30)};           // Silence before giving up, with a ping every half of it
        std::chrono::milliseconds heartbeat{std::chrono::seconds(10)};      // Silence before the cached status is sent again
        std::chrono::milliseconds reconnect_delay{std::chrono::seconds(1)}; // First wait, doubling per consecutive failure up to 32x
        std::chrono::milliseconds storage_check{std::chrono::seconds(30)};  // How often the free space of the gcodes root is re-read
        std::chrono::milliseconds filament_retry{std::chrono::seconds(10)}; // Wait before a failed lane_data read is tried again
    } ws_timings;

    using AmsTrayData = MoonrakerAmsTrayData;

    // Turns a lane_data response into one tray per lane. The preset of a lane without a filament_id is found by its
    // material among `filaments` when given. False when the response lists no lane.
    static bool parse_lane_data(const nlohmann::json& json, const PresetCollection* filaments, std::vector<AmsTrayData>& trays, int& max_lane_index);
    // The lanes of a lane_data answer when one of them holds filament, which then describe the printer's filament
    static bool lane_filament_trays(const nlohmann::json& lane_data, const PresetCollection* filaments, std::vector<AmsTrayData>& lanes, int& max_lane_index);
    // Keeps the extruder of each lane for material_units(), which reports no unit without lanes.
    void store_lane_extruders(const std::vector<AmsTrayData>& lanes);

    // Build ams JSON and call parser. An external spool, when given, becomes the printer's external
    // spool (vt_slot), so the print dialog can map filaments to it; without one the external spool is left as it is.
    // `ams_type` picks how the device page draws each unit; an AMS-Lite unit shows no filament level. A TOOLCHANGER unit
    // holds one slot, so ams_count is the slot count; every other unit holds four.
    void build_ams_payload(int ams_count, int max_lane_index, const std::vector<AmsTrayData>& trays,
                           const AmsTrayData* external_spool = nullptr, DevAmsType ams_type = DevAmsType::AMS_LITE);
    // Name shown for a filament unit, or empty for the default name of its `ams_type`
    virtual std::string ams_unit_name(int /*ams_id*/) const { return {}; }
    // A slot reported its filament level, so status reports keep the level display on
    std::atomic<bool> reports_filament_level{false};
    // Whether the printer answers Moonraker's /server/files/directory for the gcodes root.
    // A printer that accepts uploads without implementing the directory listing cannot
    // report free space, and must not be published as having no storage at all.
    virtual bool queries_free_space() const { return true; }

    // Methods that derived classes may need to override or access
    virtual bool init_device_info(const std::string& dev_id, const std::string& dev_ip, const std::string& username, const std::string& password, bool use_ssl, const std::string& port);
    void init_device_model(const std::string& dev_id, const AppConfig* app_config, PresetBundle& preset_bundle);
    // An override must give up its request once `cancelled` returns true, or the destructor waits out its timeout
    virtual bool fetch_device_info(const std::string&           base_url,
                                   const std::string&           api_key,
                                   MoonrakerDeviceInfo&         info,
                                   std::string&                 error,
                                   const std::function<bool()>& cancelled) const;
    // The printer's cameras, read once per connection; an override must give up once `cancelled` returns true
    virtual std::vector<CameraInfo> fetch_cameras(const std::string&           base_url,
                                                  const std::string&           api_key,
                                                  const std::function<bool()>& cancelled) const;
    // Takes the cameras a connection found, keeping the user's camera selected when it is among them
    void set_cameras(std::vector<CameraInfo> found);
    // JSON-RPC requests (method and params) to send over the status websocket now. Asked after every message the stream
    // reads, which is at least every second while Moonraker sends its notify_proc_stat_update.
    virtual std::vector<nlohmann::json> take_ws_requests() { return {}; }
    // Klipper objects that describe the loaded filament: subscribed, and a change re-reads the filament info
    virtual std::set<std::string> filament_objects() const { return {}; }
    // Re-reads the filament info after a filament object changed, on the UI thread, from `lane_data` (read by the status
    // stream, null when the printer has none) and the status stream's cache. Never asks the printer.
    virtual void refresh_filament_info(const nlohmann::json& /*lane_data*/) {}
    // A new status stream connection is about to subscribe; stream thread only
    virtual void on_status_stream_connected() {}
    // The status stream's copy of those of `names` the printer has, or null until it reported each of them
    nlohmann::json cached_objects(const std::set<std::string>& names) const;
    // The Klipper object (full name) the Device tab switches as the chamber light: an LED ("led chamber") or an output
    // pin ("output_pin caselight"); empty for none
    virtual std::string chamber_light() const { return {}; }
    // The Klipper object (full name) that reads the chamber temperature; a sensor named otherwise is looked for when absent
    virtual std::string chamber_sensor() const { return "temperature_sensor chamber"; }
    // The heaters of the printer's chamber and filament boxes, which the Device tab sets while the printer has them. The
    // chamber's min_temp is read from the printer.
    virtual DeviceHeater              chamber_heater() const { return {}; }
    virtual std::vector<DeviceHeater> filament_box_heaters() const { return {}; }
    // Sets the target of a heater the Device tab controls; refused unless 0 or min_temp..max_temp
    int set_device_heater(const std::string& dev_id, const DeviceHeater& heater, const nlohmann::json& temp);
    // Starts the print of a file already uploaded to the gcodes root
    virtual bool print_uploaded_file(const PrintParams& params, const std::string& filename);
    // Whether the printer prints a .gcode.3mf bundle as is (its use_3mf option)
    virtual bool accepts_3mf() const;
    void start_status_stream(const std::string& dev_id, const std::string& base_url, const std::string& api_key);
    void stop_status_stream();

    // Rebuilds device_info from the MachineObject when dev_id was never bound via
    // bind_device_connection(). No-op if already current.
    bool ensure_device_info(const std::string& dev_id);

    // State access for derived classes
    mutable std::recursive_mutex       state_mutex;
    // The Device tab's toolhead switch, reported in the status
    mutable MoonrakerToolSelectTracker tool_select_tracker;

    mutable std::recursive_mutex payload_mutex;
    void update_status_cache(const nlohmann::json& updates);
    // The status report; payload_mutex held
    nlohmann::json build_print_payload_locked() const;
    // Starts reading the printed file's thumbnail on a task of its own when the file changed, or when a new job starts;
    // stream thread only
    void follow_job_thumbnail(const std::string& base_url, const std::string& api_key);
    // Forgets the printed file's thumbnail; only while the status stream is stopped
    void clear_job_thumbnail();

    // Helpers
    bool        is_numeric(const std::string& value);
    std::string normalize_base_url(bool use_ssl, const std::string& host, const std::string& port);
    std::string sanitize_filename(const std::string& filename);
    std::string join_url(const std::string& base_url, const std::string& path) const;
    bool send_gcode_sync(const std::string& dev_id, const std::string& gcode) const;
    // Posts the request to /printer/print/start
    bool send_jsonrpc_command(const std::string& base_url, const std::string& api_key,
                              const nlohmann::json& request, std::string& response) const;

    // Trim whitespace and convert to uppercase
    static std::string trim_and_upper(const std::string& input);

    // Map filament type to OrcaFilamentLibrary preset ID for AMS sync compatibility
    static std::string map_filament_type_to_generic_id(const std::string& filament_type);

    // Blocking GET of a raw body; false on any non-200. Gives up once `cancelled` returns true. `http_status`, when given,
    // is set to the status of the answer, or 0 without one.
    bool fetch_body(const std::string&           url,
                    const std::string&           api_key,
                    std::string&                 response_body,
                    std::string&                 error,
                    const std::function<bool()>& cancelled   = {},
                    unsigned*                    http_status = nullptr) const;
    // The same for an endpoint that answers JSON, parsed
    bool get_json(const std::string&           url,
                  const std::string&           api_key,
                  const std::function<bool()>& cancelled,
                  nlohmann::json&              json,
                  std::string&                 error,
                  unsigned*                    http_status = nullptr) const;

private:
    int handle_request(const std::string& dev_id, const std::string& json_str);
    int send_version_info(const std::string& dev_id);
    int send_access_code(const std::string& dev_id);

    bool fetch_object_list(const std::string& base_url, const std::string& api_key, std::set<std::string>& objects, std::string& error) const;
    // Older AFC leaves a lane's unit, slot and extruder to its AFC_stepper object; asks for those lane_data lacks.
    void complete_afc_lane_data(const std::string&           base_url,
                                const std::string&           api_key,
                                const std::function<bool()>& cancelled,
                                nlohmann::json&              lane_data) const;
    // Reads the lowest target of the chamber heater, which stays 0 when the printer does not tell
    void refresh_chamber_min_temp(const std::string& base_url, const std::string& api_key);
    // chamber_heater() with the lowest target read from the printer
    DeviceHeater connected_chamber_heater() const;
    bool fetch_has_free_storage(const std::string&           base_url,
                                const std::string&           api_key,
                                bool&                        has_free,
                                std::string&                 error,
                                const std::function<bool()>& cancelled) const;
    bool fetch_tool_count(const std::string& base_url, const std::string& api_key, int& tool_count, std::string& error) const;
    // Refreshes m_tool_count from the printer's T<n> macros.
    void probe_tool_count();
    bool query_printer_status(const std::string&           base_url,
                              const std::string&           api_key,
                              nlohmann::json&              status,
                              std::string&                 error,
                              const std::function<bool()>& cancelled) const;
    void send_gcode_async(const std::string& dev_id, const std::string& gcode,
                          std::function<void(bool)> on_result = {}, long timeout_max_s = 10) const;

    void announce_printhost_device();
    void dispatch_local_connect(int state, const std::string& dev_id, const std::string& msg);
    void dispatch_printer_connected(const std::string& dev_id);
    void dispatch_message(const std::string& dev_id, const std::string& payload);
    // Joins a stream stopped from its own callback, so a new stream can start without waiting on it under connect_mutex
    void join_stopped_status_stream();
    void run_status_stream(std::string dev_id, std::string base_url, std::string api_key, StatusStreamTimings timings);
    void handle_ws_message(const std::string& dev_id, const std::string& payload);
    void send_heartbeat_if_due(const std::string& dev_id, std::chrono::milliseconds interval);
    void dispatch_status(const std::string& dev_id);
    // Re-reads whether the gcodes root has free space, and returns whether the answer changed
    bool refresh_storage(const std::string& base_url, const std::string& api_key);

    // Print control helpers
    int pause_print(const std::string& dev_id);
    int resume_print(const std::string& dev_id);
    int cancel_print(const std::string& dev_id);

    // File upload
    virtual bool upload_gcode(const std::string& local_path, const std::string& filename,
                      const std::string& directory, const std::string& base_url, const std::string& api_key,
                      OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn);

    // Connection thread management
    void perform_connection_async(const std::string& dev_id,
                                   const std::string& base_url,
                                   const std::string& api_key,
                                   uint64_t generation);

    // System-specific filament fetch methods
    bool fetch_hh_filament_info(std::vector<AmsTrayData>& trays, int& max_lane_index);
    bool fetch_moonraker_filament_data(std::vector<AmsTrayData>& trays, int& max_lane_index);
    void publish_afc_lanes(const std::vector<AmsTrayData>& lanes, int max_lane_index);
    bool fetch_creality_cfs_data(std::vector<AmsTrayData>& trays, int& max_lane_index);
    // Dialect of the last successful fetch; published with the slots so a send can re-confirm it.
    MoonrakerFilamentDialect::Dialect m_filament_dialect = MoonrakerFilamentDialect::Dialect::none;
    // AFC lane names by slot index, from the last AFC read; SET_MAP addresses lanes by name.
    std::vector<std::string> m_lane_names;
    // Logical tools registered at the last fetch (0 = not probed).
    int m_tool_count = 0;

    static std::string normalize_color_value(const std::string& color);

    std::string                        ssdp_announced_host;
    std::string                        ssdp_announced_id;
    std::shared_ptr<ICloudServiceAgent> m_cloud_agent;
    std::string                        selected_machine;

    OnMsgArrivedFn       on_ssdp_msg_fn;
    OnPrinterConnectedFn on_printer_connected_fn;
    GetSubscribeFailureFn on_subscribe_failure_fn;
    OnMessageFn          on_message_fn;
    OnMessageFn          on_user_message_fn;
    OnLocalConnectedFn   on_local_connect_fn;
    OnMessageFn          on_local_message_fn;
    QueueOnMainFn        queue_on_main_fn;
    OnServerErrFn        on_server_err_fn;

    // Reads lane_data on the stream thread, then has the live agent re-read its filament info with it on the UI thread,
    // where the Device tab reads it. False when lane_data could not be read, which leaves the filament info as it is.
    bool refresh_filaments_on_main(const std::string& dev_id, const std::string& base_url, const std::string& api_key);
    bool filaments_changed = false; // a filament object changed and is not re-read yet; stream thread only
    // Reads the thumbnail URL and estimated print time of a file in the gcodes root into job_thumbnail_url and
    // job_estimated_time; false when its metadata could not be read
    bool fetch_job_thumbnail(const std::string& base_url, const std::string& filename, const std::string& api_key);
    std::future<bool>  job_thumbnail_task;    // the read of job_thumbnail_pending, waited for when the stream ends
    std::string        job_thumbnail_pending; // stream thread only, as the five below
    std::string        job_thumbnail_state;   // the print state the thumbnail was last followed at
    bool               job_thumbnail_new_job = false; // a job started: its thumbnail is read again, whatever its name
    std::string        job_thumbnail_file;    // the file job_thumbnail_url is for
    std::string        job_thumbnail_failed; // the file whose metadata read failed, tried again at job_thumbnail_retry
    std::chrono::steady_clock::time_point job_thumbnail_retry;
    std::string        job_thumbnail_url; // guarded by payload_mutex, as the one below
    std::optional<double> job_estimated_time; // the printed file's estimated print time in seconds, from its metadata

    mutable std::mutex      camera_mutex;
    std::vector<CameraInfo> cameras;               // guarded by camera_mutex, as the two below
    int                     selected_camera_index = 0;
    std::string             selected_camera_uid;   // the user's choice, kept across connections

    nlohmann::json     status_cache;

    mutable std::mutex lane_extruder_indices_mutex;
    std::vector<int>   lane_extruder_indices; // From the last lane_data read; empty when another source supplied the filaments

    std::atomic<int>       next_jsonrpc_id{1};
    std::set<std::string>  available_objects;  // Track for feature detection
    int                    chamber_min_temp = 0; // The chamber heater's lowest target, read once per connection; guarded by payload_mutex
    std::atomic<bool>      has_storage{false}; // The gcodes root has free space

    std::atomic<bool>   ws_stop{false};
    std::atomic<bool>   ws_reconnect_requested{false};  // Flag to trigger reconnection
    std::atomic<uint64_t> ws_last_emit_ms{0};
    std::thread         ws_thread;
    std::mutex          ws_abort_mutex; // Guards ws_thread and ws_abort
    std::function<void()> ws_abort; // Interrupts whatever the stream thread is waiting on, from any thread

    // Throttling configuration for WebSocket updates
    // Critical changes (state transitions) dispatch immediately; telemetry is throttled
    static constexpr uint64_t STATUS_UPDATE_INTERVAL_MS = 1000;  // 1 update/sec for telemetry
    std::atomic<uint64_t> ws_last_dispatch_ms{0};
    std::string last_print_state;  // Track state for immediate dispatch on change

    // Connection thread management
    std::atomic<uint64_t>  connect_generation{0};
    // Shared with the callbacks of the requests the agent does not wait for, which can end after it: a callback runs
    // only while the agent is alive and on the connection its request was sent on
    struct CallbackGuard
    {
        std::mutex mutex;
        bool       alive = true;
    };
    std::shared_ptr<CallbackGuard> callback_guard = std::make_shared<CallbackGuard>();
    // Waits for a callback already running, so that none runs for the connection just left
    void wait_for_running_callback() const;
    std::thread            connect_thread;
    mutable std::recursive_mutex connect_mutex; // Also read by the const get_printer_web_url()
};

} // namespace Slic3r

#endif
