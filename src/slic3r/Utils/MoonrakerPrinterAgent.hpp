#ifndef __MOONRAKER_PRINTER_AGENT_HPP__
#define __MOONRAKER_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "IPrinterFileOperations.hpp"
#include "MoonrakerOpcp.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"

#include <cstddef>
#include <functional>
#include <future>
#include <chrono>
#include <cstdint>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <condition_variable>
#include <deque>
#include <utility>

#include <nlohmann/json.hpp>
#include <vector>

namespace Slic3r {
class AppConfig;
class ICloudServiceAgent;
class MachineObject;
class PresetBundle;
class PresetCollection;
}

namespace Slic3r {

class Http;

struct MoonrakerWebcamSelection
{
    std::string      url;
    CameraStreamMode mode = CameraStreamMode::none;
    std::string      name;
    std::string      error;  // set when no selectable webcam was found
};

// Selects a webcam from a parsed /server/webcams/list response (the top-level JSON or its
// "result" value). Returns true and fills url/mode/name on success; on failure returns
// false and sets error.
bool moonraker_parse_webcam_list(const nlohmann::json& response, const std::string& base_url,
                                 MoonrakerWebcamSelection& out);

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
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;
    // Subscription when the Device page drives the printer (use_printer_agents), otherwise pull.
    FilamentSyncMode get_filament_sync_mode() const override;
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
    // Whether the agent takes this command ("print.set_filament_box_temp") at all, whatever the printer has.
    bool supports_command(const std::string& /*dev_id*/, const std::string& command) const override
    {
        return (command == "print.set_filament_box_temp" && !filament_box_heaters().empty()) ||
               MoonrakerOpcp::supports_command(command);
    }
    // "printer_identity": this is the connected printer, and it has told what it is, so that a manifest without a
    // model means that it has none.
    bool supports_feature(const std::string& dev_id, const std::string& feature) const override;
    // Those of `names` that `status` holds, or null when it lacks one that `available` lists or holds none of them. An empty
    // `available` (the object list could not be read) asks only for what `status` holds.
    static nlohmann::json pick_objects(const nlohmann::json& status, const std::set<std::string>& available, const std::set<std::string>& names);

    // Printer file operations over Moonraker's HTTP file API.
    PrinterFileCapabilities file_capabilities(const std::string& dev_id) const override;
    PrinterStorageActions  storage_actions(const std::string& dev_id) const override;
    int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                           PrinterFileListFn callback) override;
    int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                   PrinterFileThumbnailFn callback) override;
    int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                          PrinterFileChunkFn chunk, PrinterFileReadFn done) override;
    int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                            PrinterFileDeleteFn callback) override;
    int get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback) override;
    int move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to,
                          PrinterFileChangeFn callback) override;
    int make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) override;
    int remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) override;

    // Called by the fetch-thread RAII guard when a background filament fetch finishes.
    // Serialized with the reservation so shutdown()'s wait cannot miss the transition to 0.
    void release_fetch_slot() noexcept;
    // Called by the file-worker RAII guard when a detached file operation finishes.
    // Serialized with the reservation so shutdown()'s wait cannot miss the transition to 0.
    void release_file_operation_slot() noexcept;
    // Runs work(apply_inline) inline for pull mode and hands the device over, or on a detached worker for
    // subscription mode after reserving the in-flight slot shutdown waits on. Returns false for a mismatched mode.
    // Everything a read asks the printer belongs in `work`, so that it counts for the connection of its start.
    // `started`, when given, tells whether the work was handed to the worker (not merely dropped as already busy).
    bool dispatch_filament_fetch(FilamentSyncMode sync_mode, std::function<bool(bool)> work, bool* started = nullptr);

    // JSON helper methods
    static std::string safe_json_string(const nlohmann::json& obj, const char* key);
    static int safe_json_int(const nlohmann::json& obj, const char* key);
    static std::string safe_array_string(const nlohmann::json& arr, int idx);
    static int safe_array_int(const nlohmann::json& arr, int idx);

protected:
    struct ConnectionSettings
    {
        std::string dev_id;
        std::string base_url;
        std::string api_key;
        bool        use_ssl = false;
        std::string ca_file;
    };
    // GETs the lane_data database item, giving up once `cancelled` returns true. `lane_data` is null when the printer has
    // none, as without AFC; false, also with null, when it could not be read.
    bool fetch_lane_data(const ConnectionSettings&    connection,
                         const std::function<bool()>& cancelled,
                         nlohmann::json&              lane_data) const;

    struct MoonrakerDeviceInfo
    {
        std::string dev_id;
        std::string dev_ip;
        std::string port;
        std::string api_key;
        std::string base_url;
        // Derived from the selected Orca preset, not from the printer. It may be used for internal
        // decisions such as Qidi's filament series, but must never be reported as the printer's model.
        std::string model_id;
        std::string model_name;
        std::string model_code; // firmware model code stored on the printer record, if known ("F012")
        std::string dev_name;
        std::string version;
        std::string klippy_state;
        // The model the printer reported in /server/info. Empty when the printer reported none.
        std::string advertised_model;
        // True once /server/info has been read for this connection, so an empty advertised_model
        // means "the printer did not advertise a model" instead of "not queried yet".
        bool        identity_fetched = false;
        bool        use_ssl = false;
        std::string ca_file;
        // The connection is the selected preset's printer. False for a printer connected on the Device page
        // under another agent's preset: model_name is then that preset's, so the printer is not announced.
        bool        preset_host = true;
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

    // How long a command may take. Http takes whole seconds, and 0 as no limit.
    struct CommandTimings
    {
        std::chrono::seconds connect{5};
        std::chrono::seconds total{10};
    } command_timings;

    // How a command sent to the printer ended
    struct Outcome
    {
        enum { accepted, refused, unreachable } kind = unreachable; // Accepted also when the printer has it but gave no answer
        std::string reason; // Why it was not accepted
    };
    using OnOutcomeFn = std::function<void(const Outcome&)>;

    using AmsTrayData = MoonrakerOpcp::AmsTrayData;

    // Turns a lane_data response into one tray per lane. The preset of a lane without a filament_id is found by its
    // material among `filaments` when given. False when the response lists no lane.
    static bool parse_lane_data(const nlohmann::json& json, const PresetCollection* filaments, std::vector<AmsTrayData>& trays, int& max_lane_index);
    // The lanes of a lane_data answer when one of them holds filament, which then describe the printer's filament
    static bool lane_filament_trays(const nlohmann::json& lane_data, const PresetCollection* filaments, std::vector<AmsTrayData>& lanes, int& max_lane_index);
    // Keeps the extruder of each lane for material_units(), which reports no unit without lanes.
    void store_lane_extruders(const std::vector<AmsTrayData>& lanes);

    // A slot reported its filament level, so status reports keep the level display on
    std::atomic<bool> reports_filament_level{false};

    // Stores the slots a filament read found, as `ams_count` boxes of four of this model, for the reports to come.
    // It does nothing once the agent has turned to another printer since the read began.
    // apply_inline: a pull, on the main thread, whose slots dispatch_filament_fetch() hands to the device. When false
    // they are stored through queue_on_main_fn, and a report follows.
    //
    // resolve_tray_ids: optional hook that runs before they are stored, on the main thread.
    // Agents that would otherwise resolve tray_info_idx against GUI-owned preset state on a
    // background fetch thread must do it here to avoid racing the GUI. It must not capture
    // `this` (it may outlive the agent). The second argument, when non-null, is the
    // external spool, so its preset id can be resolved on the main thread too.
    using ResolveAmsTrayIdsFn = std::function<void(std::vector<AmsTrayData>&, AmsTrayData* external_spool)>;
    // An external spool, when given, is on the holder of the tool it feeds, so the print
    // dialog can map filaments to it. Without one, the holder is reported with unknown contents.
    void build_ams_payload(const std::string& model, int ams_count, int max_lane_index, const std::vector<AmsTrayData>& trays,
                           bool apply_inline = false, ResolveAmsTrayIdsFn resolve_tray_ids = {},
                           const AmsTrayData* external_spool = nullptr);

    // One box per extruder (best effort, for lane_data-based filament changers such as AFC), ordered by
    // extruder id. Same threading contract as build_ams_payload (apply_inline / resolve_tray_ids above).
    void build_ams_payload_grouped(const std::string& model, const std::vector<AmsTrayData>& trays, bool apply_inline = false,
                                   ResolveAmsTrayIdsFn resolve_tray_ids = {});

    // Every tray is the spool on the holder of its own extruder (tray.extruder_id) and there is no
    // box, for a printer that tells of each toolhead whether a spool is loaded. Same threading contract as
    // build_ams_payload.
    void build_external_payload(const std::vector<AmsTrayData>& trays, bool apply_inline = false,
                                ResolveAmsTrayIdsFn resolve_tray_ids = {});
    // Pick the filament_id of the closest visible base preset for a spool's vendor, type, sub type
    // and colour.
    static std::string find_closest_color_preset_by_vendor_and_type(const PresetCollection& filaments,
                                                                    const std::string&      vendor_name,
                                                                    const std::string&      filament_type,
                                                                    const std::string&      sub_type,
                                                                    const std::string&      color_rgba);
    // Combine filament_type + filament_sub_type into a unified type string.
    static std::string combine_filament_type(const std::string& type, const std::string& sub_type);
    // Reads the filament from the systems Moonraker knows, stores what the first of them has, and returns whether
    // there was one. The work of dispatch_filament_fetch().
    bool read_filament_systems(bool apply_inline, const std::function<bool()>& cancelled = {});
    // The system that writes Moonraker's lane data, told by its Klipper object; empty when the printer lists none of them.
    std::string lane_system() const;
    // Notes that the printer answered a request, be it with an error
    void note_answer(bool answered) const
    {
        if (answered)
            m_answered.store(true);
    }
    // Name shown for a filament unit, or empty to use its default name
    virtual std::string ams_unit_name(int /*ams_id*/) const { return {}; }
    // Whether the printer answers Moonraker's /server/files/directory for the gcodes root.
    // A printer that accepts uploads without implementing the directory listing cannot
    // report free space, and must not be published as having no storage at all.
    virtual bool queries_free_space() const { return true; }
    // The Klipper object (full name) the Device tab switches as the chamber light: an LED ("led chamber") or an output
    // pin ("output_pin caselight"); empty for none
    virtual std::string chamber_light() const { return {}; }
    // The Klipper object (full name) that reads the chamber temperature; a sensor named otherwise is looked for when absent
    virtual std::string chamber_sensor() const { return "temperature_sensor chamber"; }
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
    // A new status stream connection is about to subscribe; stream thread only
    virtual void on_status_stream_connected() {}
    // The status stream's copy of those of `names` the printer has, or null until it reported each of them
    nlohmann::json cached_objects(const std::set<std::string>& names) const;
    // The heaters of the printer's chamber and filament boxes, which the Device tab sets while the printer has them. The
    // chamber's min_temp is read from the printer.
    virtual DeviceHeater              chamber_heater() const { return {}; }
    virtual std::vector<DeviceHeater> filament_box_heaters() const { return {}; }

    // Methods that derived classes may need to override or access
    virtual bool init_device_info(const PrinterConnectionParams& params);
    void init_device_model(const std::string& dev_id, const AppConfig* app_config, PresetBundle& preset_bundle);
    // An override must give up its request once `cancelled` returns true, or the destructor waits out its timeout
    virtual bool fetch_device_info(const ConnectionSettings&    connection,
                                   MoonrakerDeviceInfo&         info,
                                   std::string&                 error,
                                   const std::function<bool()>& cancelled) const;
    // Starts the print of a file already uploaded to the gcodes root
    virtual bool print_uploaded_file(const PrintParams& params, const std::string& filename);
    // The device manager's device with this id, null when it has none. For the main thread.
    virtual MachineObject* find_device(const std::string& dev_id) const;
    // Whether the printer prints a .gcode.3mf bundle as is (its use_3mf option)
    virtual bool accepts_3mf() const;
    ConnectionSettings get_connection_settings() const;
    // Copy of the mutable connection state, taken under connect_mutex. Background threads
    // must use this instead of reading device_info directly.
    MoonrakerDeviceInfo snapshot_device_info() const;
    static void configure_http(Http& http, const ConnectionSettings& connection);
    // The connection is copied when the stream starts, so changes apply to the next start.
    void start_status_stream(const std::string& dev_id, ConnectionSettings connection);
    void stop_status_stream();

    // State access for derived classes
    mutable std::recursive_mutex       state_mutex;
    // The Device tab's toolhead switch, reported in the status
    mutable MoonrakerToolSelectTracker tool_select_tracker;
    mutable std::recursive_mutex payload_mutex;
    // Merges Moonraker printer objects into the printer's state.
    void update_status_cache(const nlohmann::json& updates);
    // The legacy status report; payload_mutex held
    nlohmann::json build_print_payload_locked() const;
    // Starts reading the printed file's thumbnail on a task of its own when the file changed, or when a new job starts;
    // stream thread only
    void follow_job_thumbnail(const std::string& base_url, const std::string& api_key);
    // Forgets the printed file's thumbnail; only while the status stream is stopped
    void clear_job_thumbnail();
    // Shared with the callbacks of the requests the agent does not wait for, which can end after it: a callback runs
    // only while the agent is alive and on the connection its request was sent on
    struct CallbackGuard
    {
        std::mutex mutex;
        bool       alive = true;
    };
    std::shared_ptr<CallbackGuard> callback_guard = std::make_shared<CallbackGuard>();
    void wait_for_running_callback() const;

    // Detached fetch and file-operation threads hold a raw `this`; shutdown() waits for both to reach 0.
    std::atomic<int> filament_fetch_in_flight{0};
    std::atomic<int> file_operations_in_flight{0};

    // Idempotent teardown; must be called from the most-derived destructor.
    void shutdown();
    std::atomic<bool> shutting_down{false};

    // Serializes the shutting_down check with the in-flight reservation.
    std::mutex fetch_lifecycle_mutex;
    std::condition_variable fetch_done_cv;  // notified when filament_fetch_in_flight reaches 0

    // Helpers
    bool        is_numeric(const std::string& value);
    std::string normalize_base_url(bool use_ssl, const std::string& host, const std::string& port);
    std::string sanitize_filename(const std::string& filename);
    static std::string join_url(const std::string& base_url, const std::string& path);
    bool send_gcode_sync(const std::string& dev_id, const std::string& gcode) const;
    // Posts the request to /printer/print/start
    bool send_jsonrpc_command(const ConnectionSettings& connection, const nlohmann::json& request, std::string& response) const;

    // Trim whitespace and convert to uppercase
    static std::string trim_and_upper(const std::string& input);

    // Map filament type to OrcaFilamentLibrary preset ID for AMS sync compatibility
    static std::string map_filament_type_to_generic_id(const std::string& filament_type);

    // The tray ids fetch_filament_info resolves from the presets on the main thread, as
    // build_ams_payload's resolve_tray_ids.
    static void resolve_preset_tray_ids(std::vector<AmsTrayData>& trays, AmsTrayData* external_spool = nullptr);

    // The trays fetch_print_task_config_data reads from a print_task_config and filament_detect
    // status. Returns false when the status has no print_task_config or it reports no slots.
    static bool print_task_config_trays(const nlohmann::json& status, std::vector<AmsTrayData>& trays, int& max_lane_index);

    // The printer objects a status is built from, given the ones the printer lists and what its config
    // makes of them. An empty list stands for one that could not be read.
    static std::set<std::string> status_objects(const std::set<std::string>& available, const MoonrakerOpcp::PrinterConfig& config);

    // Asks for a report. It is built when the main thread delivers it, so an older one never follows a newer
    // one. Not to be called with payload_mutex held: without a main thread the report is delivered at once.
    void dispatch_status(const std::string& dev_id) { dispatch_status(dev_id, m_report_gate->generation.load()); }
    // The same, for work that began in this generation: nothing is sent once the agent has turned to another printer.
    void dispatch_status(const std::string& dev_id, uint64_t generation);

    // Send a G-code script via Moonraker (/printer/gcode/script)
    bool send_gcode(const std::string& dev_id, const std::string& gcode) const;
    bool send_gcode(const std::string& dev_id, const std::string& gcode,
                    const ConnectionSettings& connection) const;
    Outcome post_print_action(const std::string& action, const ConnectionSettings& connection) const;

    bool send_ws_rpc(const std::string& method, const nlohmann::json& params);

    virtual void on_status_loop_tick(const std::string& dev_id) {}

    // Queue work that may use agent state. The command worker is joined during
    // destruction, so queued commands cannot outlive the agent. A disconnect and a new
    // connection drop what is still queued, except a command with `on_shutdown`, which runs in
    // its place when the agent shuts down first.
    void enqueue_command(std::function<void()> fn, std::function<void()> on_shutdown = {});
    // Also read by the const get_printer_web_url().
    mutable std::recursive_mutex connect_mutex;

private:
    friend struct MoonrakerPrinterAgentTestAccess;

    int handle_request(const std::string& dev_id, const std::string& json_str);
    bool fetch_job_thumbnail(const std::string& base_url, const std::string& filename, const std::string& api_key,
                             uint64_t generation);

    struct FileApiReply
    {
        unsigned    status = 0;
        bool        transport_error = false;
        bool        cancelled = false;
        std::string body;
        std::string error;
    };
    // One request of Moonraker's HTTP file API, with the connection's TLS settings and API key.
    static FileApiReply file_api_request(const ConnectionSettings& connection, const std::string& method,
                                         const std::string& url, const std::string& json_body, long timeout_max,
                                         std::size_t max_bytes = 0, const std::string& range = {},
                                         const std::function<bool()>& cancelled = {});
    static int         file_api_result(const FileApiReply& reply);
    static std::string file_api_reason(const FileApiReply& reply);

    // The main-thread dispatcher for file callbacks. A worker keeps only a weak reference to it, so
    // clearing or replacing the dispatcher revokes what the worker can use; taking the callback and
    // calling it are separate so no mutex is held while consumer code runs.
    struct FileDispatcher
    {
        explicit FileDispatcher(QueueOnMainFn fn_to_run) : fn(std::move(fn_to_run)) {}
        bool take(QueueOnMainFn& out) const
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!fn)
                return false;
            out = fn;
            return true;
        }
        bool active() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return static_cast<bool>(fn);
        }
        void clear()
        {
            QueueOnMainFn old;
            {
                std::lock_guard<std::mutex> lock(mutex);
                old = std::move(fn);
            }
        }
        mutable std::mutex mutex;
        QueueOnMainFn      fn;
    };
    struct FileCallbackRoute
    {
        std::weak_ptr<FileDispatcher> dispatcher;
        bool                          had_dispatcher = false;
    };
    FileCallbackRoute file_callback_route() const;
    static void       deliver_file_callback(const FileCallbackRoute& route, std::function<void()> fn);
    // The connection settings and the generation of the connection they belong to.
    ConnectionSettings connection_snapshot(std::uint64_t& generation) const;
    // Runs detached work for one file operation, counted by shutdown() unless the agent is going away.
    bool start_file_operation(std::uint64_t generation, std::function<void(const std::function<bool()>&)> work);
    int                dispatch_file_change(const std::string& dev_id, const std::string& method,
                                            const std::string& path, const nlohmann::json& body,
                                            PrinterFileChangeFn callback);

    // GETs a Moonraker endpoint and parses its JSON answer, giving up once `cancelled` returns true. `http_status`, when
    // given, is set to the status of the answer, or 0 without one.
    bool get_json(const ConnectionSettings&    connection,
                  const std::string&           url,
                  const std::function<bool()>& cancelled,
                  nlohmann::json&              json,
                  std::string&                 error,
                  unsigned*                    http_status = nullptr) const;
    bool fetch_object_list(const ConnectionSettings&    connection,
                           std::set<std::string>&       objects,
                           std::string&                 error,
                           const std::function<bool()>& cancelled) const;
    bool fetch_config(const ConnectionSettings&    connection,
                      nlohmann::json&              settings,
                      std::string&                 error,
                      const std::function<bool()>& cancelled) const;
    // Re-reads the printer's objects and config, which change when Klipper restarts, and returns whether both were
    // read. What cannot be read stays as it was.
    bool refresh_config(const ConnectionSettings& connection, const std::function<bool()>& cancelled);
    // chamber_heater() with the lowest target read from the printer
    DeviceHeater connected_chamber_heater() const;
    bool fetch_has_free_storage(const ConnectionSettings&    connection,
                                bool&                        has_free,
                                std::string&                 error,
                                const std::function<bool()>& cancelled) const;
    bool query_printer_status(const ConnectionSettings&    connection,
                              nlohmann::json&              status,
                              std::string&                 error,
                              const std::function<bool()>& cancelled) const;
    // The POST of a command, for the caller to perform. `on_outcome` runs once, on the thread that performs it.
    static Http command_request(const ConnectionSettings& connection, const CommandTimings& timings, const std::string& path,
                                const nlohmann::json& body, OnOutcomeFn on_outcome);
    // `on_outcome` may run after the agent is gone.
    void send_gcode_async(const ConnectionSettings& connection, const std::string& gcode, OnOutcomeFn on_outcome) const;

    void announce_printhost_device();
    void dispatch_local_connect(int state, const std::string& dev_id, const std::string& msg);
    void dispatch_printer_connected(const std::string& dev_id);

    // What work queued for the main thread captures instead of `this`, so that it does nothing once the agent is gone
    // or has turned to another printer. The mutex is taken before payload_mutex, never after it.
    struct ReportGate
    {
        explicit ReportGate(MoonrakerPrinterAgent* agent) : agent(agent) {}
        // With the mutex held: whether work queued in this generation still counts
        bool lets_in(uint64_t queued_in) const { return agent != nullptr && generation.load() == queued_in; }

        std::mutex             mutex;
        MoonrakerPrinterAgent* agent;         // Null once the agent shuts down
        std::atomic<uint64_t>  generation{0}; // Raised whenever m_printer is another printer's, and by a disconnect
    };

    // Self-contained snapshot of the message callbacks. Async completions capture this
    // by value so they never dereference `this` after the agent may have been destroyed.
    struct MessageRouter
    {
        OnMessageFn   local_fn;
        OnMessageFn   cloud_fn;
        QueueOnMainFn queue_fn;
        std::string   dev_id;

        void deliver(std::string payload) const;
    };

    MessageRouter make_message_router(const std::string& dev_id) const;
    // Has the main thread build messages about the printer and deliver them, unless the agent is gone by then or has
    // turned to another printer. Work that may outlive the agent can call it.
    using BuildMessagesFn = std::function<std::vector<std::string>(MoonrakerPrinterAgent&)>;
    static void queue_messages(MessageRouter router, std::shared_ptr<ReportGate> gate, uint64_t generation, BuildMessagesFn build);
    // Joins a stream stopped from its own callback, so a new stream can start without waiting on it under connect_mutex
    void join_stopped_status_stream();
    void run_status_stream(std::string dev_id, ConnectionSettings connection, StatusStreamTimings timings);
    void handle_ws_message(std::string dev_id, std::string payload, ConnectionSettings connection);
    void send_heartbeat_if_due(const std::string& dev_id, std::chrono::milliseconds interval);
    // Re-reads whether the gcodes root has free space, and returns whether the answer changed
    bool refresh_storage(const ConnectionSettings& connection);
    // Klipper went away, most often to restart. So a printer whose state is known is reported as while Klipper starts, and
    // as unreachable only when Klipper `stays_away`. Reported once, that stays until Klipper answers.
    void klipper_is_away(bool stays_away);
    // Has the stream ask for the config and the subscription again, later each time.
    void retry_subscription();
    // Stores what a filament read found, as `arrange` orders it, once its preset ids are resolved on the main thread
    using ArrangeSlotsFn = std::function<MoonrakerOpcp::Slots(std::vector<AmsTrayData>)>;
    void commit_slots(bool apply_inline, std::vector<AmsTrayData> trays, std::optional<AmsTrayData> external_spool,
                      ResolveAmsTrayIdsFn resolve_tray_ids, ArrangeSlotsFn arrange);
    // Ends a pull: when the printer answered or its filament was found, puts its version, model and state in the device
    // before the caller reads them there. Returns `found`. For the main thread, with no lock held.
    bool finish_pull(bool found);
    // The printer objects to query and subscribe to, including agent-defined lights, sensors, heaters and filament objects
    std::set<std::string> selected_status_objects() const;
    // Capabilities with the agent's heater range; payload_mutex held
    nlohmann::json build_capabilities_locked() const;
    // The manifest when it is not the last one sent, then the status. Whoever builds a report delivers it.
    std::vector<std::string> build_report();
    // A text of Klipper's print_stats, empty when there is none. With payload_mutex held.
    std::string print_stats_text(const char* key) const;

    // File upload
    virtual bool upload_gcode(const std::string& local_path, const std::string& filename,
                      const std::string& directory, const std::string& base_url, const std::string& api_key,
                      OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn);

    // Connection thread management
    void perform_connection_async(const std::string& dev_id,
                                   ConnectionSettings connection,
                                   uint64_t generation);

    void refresh_webcam_info();
    bool fetch_webcam_info(const ConnectionSettings& connection, uint64_t generation);

    // System-specific filament fetch methods
    bool fetch_hh_filament_info(const ConnectionSettings& connection, std::vector<AmsTrayData>& trays, int& max_lane_index);
    bool fetch_moonraker_filament_data(const ConnectionSettings& connection, std::vector<AmsTrayData>& trays, int& max_lane_index,
                                       const std::function<bool()>& cancelled = {}, bool* read_failed = nullptr);
    // Creality Hi exposes CFS slots as a Moonraker box printer object.
    bool fetch_creality_cfs_data(const ConnectionSettings& connection, std::vector<AmsTrayData>& trays, int& max_lane_index);
    // Snapmaker/maker firmware reports one direct spool per physical extruder in print_task_config.
    bool fetch_print_task_config_data(const ConnectionSettings& connection, std::vector<AmsTrayData>& trays, int& max_lane_index);
    // Lane name -> toolhead index, read from the AFC printer objects (the lane_data database has no
    // extruder field). Returns false when AFC is not present or the objects cannot be read.
    bool fetch_afc_lane_extruders(const ConnectionSettings& connection, std::map<std::string, int>& lane_extruder);
    // Gate -> toolhead index, read from the Happy Hare mmu_machine units (gate ranges) and each
    // unit's configured extruder_name. Returns false when Happy Hare is not present.
    bool fetch_hh_gate_extruders(const ConnectionSettings& connection, std::map<int, int>& gate_extruder);
    // Read the extruder_name of the [mmu_unit <name>] section from a configfile.config map and map
    // it to a toolhead index. Missing section/setting falls back to the main extruder (Happy Hare's
    // own default).
    static int hh_unit_extruder_from_config(const nlohmann::json& sections, const std::string& unit_name);
    // GET a Moonraker path with the connection's API key and TLS settings and parse the JSON body.
    bool http_get_json(const ConnectionSettings& connection, const std::string& path, nlohmann::json& out) const;

    // Accepts either a JSON number or a numeric string (AFC reports some fields as strings).
    static int safe_json_int_flexible(const nlohmann::json& obj, const char* key, int default_value);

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
    std::shared_ptr<FileDispatcher> file_dispatcher; // guarded by state_mutex

    bool filaments_changed = false; // a filament object changed and is not re-read yet; stream thread only
    uint64_t filaments_changed_seq = 0; // bumped with it, so a read in flight does not clear a newer change
    // Reads the thumbnail URL and estimated print time of a file in the gcodes root into job_thumbnail_url and
    // job_estimated_time; false when its metadata could not be read
    std::future<bool>  job_thumbnail_task;    // the read of job_thumbnail_pending, waited for when the stream ends
    std::string        job_thumbnail_pending; // stream thread only, as the six below
    uint64_t           job_thumbnail_pending_generation = 0;
    std::string        job_thumbnail_state;   // the print state the thumbnail was last followed at
    std::string        job_thumbnail_seen_file;
    std::string        job_thumbnail_file;    // the file job_thumbnail_url is for
    std::string        job_thumbnail_failed; // the file whose metadata read failed, tried again at job_thumbnail_retry
    std::chrono::steady_clock::time_point job_thumbnail_retry;
    std::atomic<uint64_t> job_thumbnail_generation{0}; // bumped when the job changes, dropping an in-flight read's result
    std::string        job_thumbnail_url; // guarded by payload_mutex, as the one below
    std::optional<double> job_estimated_time; // the printed file's estimated print time in seconds, from its metadata

    mutable std::mutex      camera_mutex;
    std::vector<CameraInfo> cameras;               // guarded by camera_mutex, as the two below
    int                     selected_camera_index = 0;
    std::string             selected_camera_uid;   // the user's choice, kept across connections

    nlohmann::json     status_cache;
    mutable std::mutex lane_extruder_indices_mutex;
    std::vector<int>   lane_extruder_indices; // From the last lane_data read; empty when another source supplied the filaments

    // All guarded by payload_mutex. A connection to another printer starts with new ones.
    MoonrakerOpcp::PrinterState m_printer;
    nlohmann::json              m_settings;          // The printer's configfile.settings, null until they were read
    nlohmann::json              m_sent_capabilities; // Of the last manifest, null before the first
    bool                        m_printer_there = false; // Whether it answers: its readings set it, a lost connection clears it
    std::string                 m_identified_device; // The device whose printer has told what it is, empty before that

    std::shared_ptr<ReportGate> m_report_gate = std::make_shared<ReportGate>(this);
    // The generation in which a filament read began, taken before it looks at the connection. One for each mode, as the
    // last background read may still be under way when the app starts to pull.
    uint64_t                  m_pull_generation  = 0; // For the main thread
    uint64_t                  m_fetch_generation = 0; // For the one background read
    mutable std::atomic<bool> m_answered{false};      // Whether the printer answered anything since the last read began
    // Next time the status loop may look the webcam up again (steady_clock ms).
    std::atomic<uint64_t> webcam_info_next_attempt_ms{0};

    static constexpr uint64_t WEBCAM_INFO_REFRESH_INTERVAL_MS = 30000;
    static constexpr uint64_t WEBCAM_INFO_FAILURE_BACKOFF_MS  = 60000;

    std::atomic<int>       next_jsonrpc_id{2};
    std::atomic<bool>      sync_subscription{false}; // Snapshotted from use_printer_agents on the GUI thread

    std::atomic<bool>   ws_stop{false};
    std::atomic<bool>   ws_reconnect_requested{false};  // Flag to trigger reconnection
    std::atomic<uint64_t> ws_last_emit_ms{0};
    std::thread         ws_thread;

    // Guards ws_thread and ws_abort. ws_abort posts to the stream's io_context, cancelling the
    // reconnect wait and interrupting whatever connection attempt is running, so stop is prompt
    // even when the stream thread is blocked on connect, TLS, or a read.
    std::mutex            ws_abort_mutex;
    std::function<void()> ws_abort;  // guarded by ws_abort_mutex

    // AMS/filament refresh cadence, independent of telemetry dispatch so a steady
    // stream of status updates can't starve it (ws_last_emit_ms is reset by those).
    static constexpr uint64_t AMS_REFRESH_INTERVAL_MS = 10000;
    std::atomic<uint64_t> ams_last_fetch_ms{0};

    // Throttling configuration for WebSocket updates
    // Critical changes (state transitions) dispatch immediately; telemetry is throttled
    static constexpr uint64_t STATUS_UPDATE_INTERVAL_MS = 1000;  // 1 update/sec for telemetry
    std::atomic<uint64_t> ws_last_dispatch_ms{0};
    std::string last_print_state;  // Track state for immediate dispatch on change

    // What the stream's connection missed because Klipper was away or still starting, and has to ask for again.
    // Only the stream thread uses these.
    bool               m_config_unread         = false; // Or the object list
    int                m_refused_subscriptions = 0;     // Of this connection, since the last one accepted
    int                m_subscribe_retries     = 0;
    std::optional<int> m_subscribe_in; // The wait before the next try, as a multiple of reconnect_delay. For the stream loop

    // Connection thread management
    std::atomic<uint64_t>  connect_generation{0};
    // Shared with queued file callbacks, so they can drop work from a connection that was replaced
    // or shut down without reading the agent.
    std::shared_ptr<std::atomic<uint64_t>> file_generation = std::make_shared<std::atomic<uint64_t>>(0);
    std::thread            connect_thread;

    struct QueuedCommand
    {
        std::function<void()> run;
        std::function<void()> on_shutdown; // Only a command that outlives its connection has it
    };
    void run_command_worker();
    void drop_queued_commands();
    std::thread cmd_thread;
    std::deque<QueuedCommand> cmd_queue;
    std::mutex cmd_mutex;
    std::condition_variable cmd_cv;
    bool cmd_stop = false;
};

} // namespace Slic3r

#endif
