#ifndef __MOONRAKER_PRINTER_AGENT_HPP__
#define __MOONRAKER_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "bambu_networking.hpp"

#include <functional>
#include <chrono>
#include <cstdint>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <condition_variable>
#include <deque>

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

bool moonraker_is_light_name(const std::string& name);
// Direction encoded by a light name: +1 turns on, -1 turns off, 0 is an ambiguous toggle.
// e.g. LIGHT_ON -> +1, LIGHT_OFF -> -1, LIGHT -> 0.
int moonraker_light_name_direction(const std::string& name);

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

class MoonrakerWebsocket
{
public:
    enum class ReadResult
    {
        message,
        timeout,
        closed,
        error,
    };

    MoonrakerWebsocket(bool secure, std::string api_key, std::string ca_file);
    ~MoonrakerWebsocket();

    void connect(const std::string& host, const std::string& port, std::chrono::seconds timeout);
    void tls_handshake(const std::string& host);
    void handshake(const std::string& host, const std::string& target);
    void text(bool enabled);
    void write(const std::string& body);
    ReadResult read(std::string& payload, std::string& error_message);
    void close();
    void expires_after(std::chrono::seconds timeout);
    void abort();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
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
    CameraStreamMode get_camera_stream_mode() const override;
    std::string get_camera_url() const override;

    // Called by the fetch-thread RAII guard when a background filament fetch finishes.
    // Serialized with the reservation so shutdown()'s wait cannot miss the transition to 0.
    void release_fetch_slot() noexcept;
    // Runs work(apply_inline) inline for pull mode, or on a detached worker for subscription mode
    // after reserving the in-flight slot shutdown waits on. Returns false for a mismatched mode.
    bool dispatch_filament_fetch(FilamentSyncMode sync_mode, std::function<bool(bool)> work);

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
        std::string dev_name;
        std::string version;
        std::string klippy_state;
        // The model the printer reported in /server/info. Empty when the printer reported none.
        std::string advertised_model;
        // True once /server/info has been read for this connection, so an empty advertised_model
        // means "the printer did not advertise a model" instead of "not queried yet".
        bool        identity_fetched = false;
        float       nozzle_diameter = 0.0f;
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
    } ws_timings;

    // Tray data for AMS payload building
    struct AmsTrayData {
        int         slot_index = 0;      // 0-based slot index
        int         extruder_id = 0;     // Extruder this lane feeds (AFC extruder_index); 0 when unknown
        bool        has_filament = false;
        std::string tray_type;           // Material type (e.g., "PLA", "ASA")
        std::string tray_color;          // Raw color (#RRGGBB, 0xRRGGBB, or RRGGBBAA)
        std::vector<std::string> tray_colors; // Optional: every color of a multi-color spool, in order (same formats).
                                              // Used when it holds two or more; otherwise tray_color is the only one.
        bool        colors_gradient = false;  // With tray_colors: blend them as a gradient instead of drawing segments
        std::string tray_info_idx;       // Filament ID (optional)
        std::string filament_vendor;     // Optional: vendor reported with the spool, for preset matching
        std::string filament_sub_type;   // Optional: raw sub type reported with the spool
        int         bed_temp = 0;        // Optional
        int         nozzle_temp = 0;     // Optional
    };

    // Build ams JSON and call parser.
    // apply_inline: when true the MachineObject mutation runs on the calling thread, which
    // must therefore be the main thread; when false it is deferred through queue_on_main_fn.
    // Pull-mode fetches run synchronously on the GUI thread and are read back immediately, so
    // they pass true to avoid the deferred mutation landing after the caller's read.
    //
    // resolve_tray_ids: optional hook that runs as part of the commit, i.e. on the main thread.
    // Agents that would otherwise resolve tray_info_idx against GUI-owned preset state on a
    // background fetch thread must do it here to avoid racing the GUI. It must not capture
    // `this` (the commit may outlive the agent). The second argument, when non-null, is the
    // external spool the payload will publish, so its preset id can be resolved on the main thread too.
    using ResolveAmsTrayIdsFn = std::function<void(std::vector<AmsTrayData>&, AmsTrayData* external_spool)>;
    // Runs a payload builder on the main thread (inline or queued per apply_inline) with the
    // device identity, extruder status and storage snapshotted up front.
    using SubmitAmsPayloadFn = std::function<void(const std::string& dev_id, const std::string& advertised_model,
                                                  bool identity_fetched, const std::map<int, nlohmann::json>& extruder_status,
                                                  bool has_storage)>;
    void run_ams_payload_commit(bool apply_inline, SubmitAmsPayloadFn commit);
    // An external spool, when given, becomes the printer's external spool (vt_slot), so the print
    // dialog can map filaments to it; without one the external spool is left as it is.
    void build_ams_payload(int ams_count, int max_lane_index, const std::vector<AmsTrayData>& trays, bool apply_inline = false,
                           ResolveAmsTrayIdsFn resolve_tray_ids = {}, const AmsTrayData* external_spool = nullptr);

    // Build ams JSON with one box per extruder (best effort, for lane_data-based filament
    // changers such as AFC) and call the parser. Boxes are ordered by extruder id.
    // Same threading contract as build_ams_payload (apply_inline / resolve_tray_ids above).
    void build_ams_payload_grouped(const std::vector<AmsTrayData>& trays, bool apply_inline = false,
                                   ResolveAmsTrayIdsFn resolve_tray_ids = {});

    // Publish every tray as the external spool of its own extruder (tray.extruder_id) and no AMS
    // unit, for a printer whose spools are all direct toolhead holders. Same threading contract as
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
    // Name shown for a filament unit, or empty to use its default name
    virtual std::string ams_unit_name(int /*ams_id*/) const { return {}; }
    // Whether the printer answers Moonraker's /server/files/directory for the gcodes root.
    // A printer that accepts uploads without implementing the directory listing cannot
    // report free space, and must not be published as having no storage at all.
    virtual bool queries_free_space() const { return true; }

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
    // Whether the printer prints a .gcode.3mf bundle as is (its use_3mf option)
    virtual bool accepts_3mf() const;
    ConnectionSettings get_connection_settings() const;
    // Copy of the mutable connection state, taken under connect_mutex. Background threads
    // must use this instead of reading device_info directly.
    MoonrakerDeviceInfo snapshot_device_info() const;
    void configure_http(Http& http, const ConnectionSettings& connection) const;
    static float parse_nozzle_diameter(const nlohmann::json& response);
    // The connection is copied when the stream starts, so changes apply to the next start.
    void start_status_stream(const std::string& dev_id, ConnectionSettings connection);
    void stop_status_stream();

    // State access for derived classes
    mutable std::recursive_mutex       state_mutex;

    // Detached fetch threads hold a raw `this`; shutdown() waits for this to reach 0.
    std::atomic<int> filament_fetch_in_flight{0};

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
    std::string join_url(const std::string& base_url, const std::string& path) const;
    bool send_gcode_sync(const std::string& dev_id, const std::string& gcode) const;
    // Posts the request to /printer/print/start
    bool send_jsonrpc_command(const ConnectionSettings& connection, const nlohmann::json& request, std::string& response) const;

    // Trim whitespace and convert to uppercase
    static std::string trim_and_upper(const std::string& input);

    // Map filament type to OrcaFilamentLibrary preset ID for AMS sync compatibility
    static std::string map_filament_type_to_generic_id(const std::string& filament_type);

    // The tray ids fetch_filament_info resolves from the presets on the main thread, as the
    // payload commit's resolve_tray_ids.
    static void resolve_preset_tray_ids(std::vector<AmsTrayData>& trays, AmsTrayData* external_spool = nullptr);

    // The trays fetch_print_task_config_data reads from a print_task_config and filament_detect
    // status. Returns false when the status has no print_task_config or it reports no slots.
    static bool print_task_config_trays(const nlohmann::json& status, std::vector<AmsTrayData>& trays, int& max_lane_index);

    // The BBL-format unit list build_ams_payload hands the parser, with the bits that say which
    // units and trays are present.
    struct AmsPayload
    {
        nlohmann::json ams_array       = nlohmann::json::array();
        unsigned long  ams_exist_bits  = 0;
        unsigned long  tray_exist_bits = 0;
    };
    static AmsPayload make_ams_payload(int ams_count, int max_lane_index, const std::vector<AmsTrayData>& trays,
                                       const std::vector<std::string>& unit_names);

    // The external spools build_external_payload hands submit_ams_payload: each tray as the
    // external spool of its own extruder.
    static nlohmann::json make_external_slots(const std::vector<AmsTrayData>& trays);

    // The latest external-slot report (canonical vir_slot entries) the filament sync published.
    // The full push_status snapshot carries it so reported unknown/empty holders persist across
    // telemetry pushes instead of being replaced by topology placeholders.
    struct ExternalSlotReport
    {
        mutable std::mutex mutex;
        nlohmann::json     slots;
        bool               reported = false;

        void set(const nlohmann::json& value)
        {
            std::lock_guard<std::mutex> lock(mutex);
            slots    = value;
            reported = true;
        }
        bool copy(nlohmann::json& out) const
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!reported)
                return false;
            out = slots;
            return true;
        }
        void clear()
        {
            std::lock_guard<std::mutex> lock(mutex);
            slots    = nlohmann::json();
            reported = false;
        }
    };
    void record_external_slot_report(const nlohmann::json& external_slots);

    // What submit_ams_payload does to the printer once it has found it: the units through the
    // parser, the external spools, a spool holder per extruder, and the pull-mode readiness state.
    static void apply_ams_payload(MachineObject* obj, const std::string& advertised_model, bool identity_fetched,
                                  const std::map<int, nlohmann::json>& extruder_status, bool has_storage,
                                  const nlohmann::json& ams_array, unsigned long ams_exist_bits, unsigned long tray_exist_bits,
                                  const nlohmann::json& external_slots = nlohmann::json());

    // Merges Moonraker printer objects into the status cache, and sends the status message built from it.
    void update_status_cache(const nlohmann::json& updates);
    void dispatch_status(const std::string& dev_id);
    // Snapshot Moonraker "extruder"/"extruderN" status objects from the cache, keyed by extruder id.
    std::map<int, nlohmann::json> collect_extruder_status() const;

    // Send a G-code script via Moonraker (/printer/gcode/script)
    bool send_gcode(const std::string& dev_id, const std::string& gcode) const;
    bool send_gcode(const std::string& dev_id, const std::string& gcode,
                    const ConnectionSettings& connection) const;
    bool post_print_action(const std::string& action) const;
    bool post_print_action(const std::string& action,
                           const ConnectionSettings& connection) const;

    bool send_ws_rpc(const std::string& method, const nlohmann::json& params);

    virtual void on_status_loop_tick(const std::string& dev_id) {}

    // Queue work that may use agent state. The command worker is joined during
    // destruction, so queued commands cannot outlive the agent.
    void enqueue_command(std::function<void()> fn);
    // Also read by the const get_printer_web_url().
    mutable std::recursive_mutex connect_mutex;

private:
    int handle_request(const std::string& dev_id, const std::string& json_str);
    int send_version_info(const std::string& dev_id);
    int send_access_code(const std::string& dev_id, const std::string& sequence_id);

    // GETs a Moonraker endpoint and parses its JSON answer, giving up once `cancelled` returns true
    bool get_json(const ConnectionSettings&    connection,
                  const std::string&           url,
                  const std::function<bool()>& cancelled,
                  nlohmann::json&              json,
                  std::string&                 error) const;
    bool fetch_object_list(const ConnectionSettings& connection, std::set<std::string>& objects, std::string& error) const;
    bool fetch_has_free_storage(const ConnectionSettings& connection, bool& has_free, std::string& error) const;
    bool query_printer_status(const ConnectionSettings&    connection,
                              nlohmann::json&              status,
                              std::string&                 error,
                              const std::function<bool()>& cancelled) const;
    void send_gcode_async(const std::string& dev_id, const std::string& gcode,
                          std::function<void(bool)> on_result = {}) const;

    void announce_printhost_device();
    void dispatch_local_connect(int state, const std::string& dev_id, const std::string& msg);
    void dispatch_printer_connected(const std::string& dev_id);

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
    void dispatch_message(const std::string& dev_id, const std::string& payload);
    // Joins a stream stopped from its own callback, so a new stream can start without waiting on it under connect_mutex
    void join_stopped_status_stream();
    void run_status_stream(std::string dev_id, ConnectionSettings connection, StatusStreamTimings timings);
    void handle_ws_message(std::string dev_id, std::string payload, ConnectionSettings connection);
    void send_heartbeat_if_due(const std::string& dev_id, std::chrono::milliseconds interval);
    void refresh_thumbnail_url(const ConnectionSettings& connection);
    // Re-reads whether the gcodes root has free space, and returns whether the answer changed
    bool refresh_storage(const ConnectionSettings& connection);
    nlohmann::json build_print_payload_locked() const;

    // File upload
    virtual bool upload_gcode(const std::string& local_path, const std::string& filename,
                      const std::string& directory, const std::string& base_url, const std::string& api_key,
                      OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn);

    // Connection thread management
    void perform_connection_async(const std::string& dev_id,
                                   ConnectionSettings connection,
                                   uint64_t generation);

    void refresh_webcam_info() const;
    bool fetch_webcam_info(const ConnectionSettings& connection, uint64_t generation) const;

    // System-specific filament fetch methods
    bool fetch_hh_filament_info(const ConnectionSettings& connection, std::vector<AmsTrayData>& trays, int& max_lane_index);
    bool fetch_moonraker_filament_data(const ConnectionSettings& connection, std::vector<AmsTrayData>& trays, int& max_lane_index);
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

    // Build one BBL tray JSON object. An external holder keeps its reported state: no filament is
    // an empty holder and unresolved material data is unknown, neither a synthetic placeholder.
    static nlohmann::json make_ams_tray_json(const std::string& tray_id, const AmsTrayData& tray, bool external = false);

    // Wrap the AMS boxes into the payload ParseV1_0 understands and apply the pull-mode
    // readiness state (printer_type, push counters, storage, module versions). Runs on the main
    // thread as part of a build_ams_payload commit; static so the commit never captures `this`,
    // with the advertised identity, storage state and extruder status snapshotted by value.
    static void submit_ams_payload(const std::string& dev_id, const std::string& advertised_model, bool identity_fetched,
                                   const std::map<int, nlohmann::json>& extruder_status, bool has_storage,
                                   const nlohmann::json& ams_array, unsigned long ams_exist_bits, unsigned long tray_exist_bits,
                                   const nlohmann::json& external_slots = nlohmann::json());

    // Accepts either a JSON number or a numeric string (AFC reports some fields as strings).
    static int safe_json_int_flexible(const nlohmann::json& obj, const char* key, int default_value);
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

    mutable std::recursive_mutex payload_mutex;
    nlohmann::json     status_cache;
    // Shared with in-flight payload commits, which may outlive the agent, and read under
    // payload_mutex by build_print_payload_locked() (its own mutex guards the latest report).
    std::shared_ptr<ExternalSlotReport> external_slot_report = std::make_shared<ExternalSlotReport>();
    // note: guarded by payload_mutex; filled by refresh_thumbnail_url(), empty url = looked up, none found
    std::string        thumbnail_filename;
    std::string        thumbnail_url;
    mutable std::string        webcam_stream_url;
    mutable CameraStreamMode   webcam_stream_mode = CameraStreamMode::none;
    // Next time the status loop may look the webcam up again (steady_clock ms).
    mutable std::atomic<uint64_t> webcam_info_next_attempt_ms{0};
    unsigned            thumbnail_lookup_attempts = 0;

    static constexpr uint64_t WEBCAM_INFO_REFRESH_INTERVAL_MS = 30000;
    static constexpr uint64_t WEBCAM_INFO_FAILURE_BACKOFF_MS  = 60000;

    std::atomic<int>       next_jsonrpc_id{1};
    std::set<std::string>  available_objects;  // Track for feature detection
    bool                   assumed_light_on = false;
    std::atomic<bool>      has_storage{false}; // The gcodes root has free space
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

    // Connection thread management
    std::atomic<uint64_t>  connect_generation{0};
    std::thread            connect_thread;

    // Orders GUI-thread applications of the printer's advertised model and invalidates those queued
    // for a connection that has since been replaced or for an agent that has been destroyed.
    std::shared_ptr<std::atomic<uint64_t>> model_apply_generation = std::make_shared<std::atomic<uint64_t>>(0);

    void run_command_worker();
    std::thread cmd_thread;
    std::deque<std::function<void()>> cmd_queue;
    std::mutex cmd_mutex;
    std::condition_variable cmd_cv;
    bool cmd_stop = false;
};

} // namespace Slic3r

#endif
