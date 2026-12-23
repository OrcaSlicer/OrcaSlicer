#ifndef __MOONRAKER_PRINTER_AGENT_HPP__
#define __MOONRAKER_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "MoonrakerFilamentSources.hpp"
#include "bambu_networking.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"

#include <functional>
#include <chrono>
#include <cstdint>
#include <atomic>
#include <memory>
#include <mutex>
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
}

namespace Slic3r {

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

    // Pull-mode agent (on-demand filament sync)
    FilamentSyncMode get_filament_sync_mode() const override { return FilamentSyncMode::pull; }
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;

    // JSON helper methods
    static std::string safe_json_string(const nlohmann::json& obj, const char* key);
    static int safe_json_int(const nlohmann::json& obj, const char* key);
    static std::string safe_array_string(const nlohmann::json& arr, int idx);
    static int safe_array_int(const nlohmann::json& arr, int idx);

protected:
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
    } ws_timings;

    // Tray data for AMS payload building
    struct AmsTrayData {
        int         slot_index = 0;      // 0-based slot index
        bool        has_filament = false;
        std::string tray_type;           // Material type (e.g., "PLA", "ASA")
        std::string tray_color;          // Raw color (#RRGGBB, 0xRRGGBB, or RRGGBBAA)
        std::vector<std::string> tray_colors; // Optional: every color of a multi-color spool, in order (same formats).
                                              // Used when it holds two or more; otherwise tray_color is the only one.
        bool        colors_gradient = false;  // With tray_colors: blend them as a gradient instead of drawing segments
        std::string tray_info_idx;       // Filament ID (optional)
        int         bed_temp = 0;        // Optional
        int         nozzle_temp = 0;     // Optional
        int         remain = -1;         // Filament left, 0..100; -1 when the printer does not report it
    };

    // Build ams JSON and call parser. An external spool, when given, becomes the printer's external
    // spool (vt_slot), so the print dialog can map filaments to it; without one the external spool is left as it is.
    // `ams_type` picks how the device page draws each unit; an AMS-Lite unit shows no filament level.
    void build_ams_payload(int ams_count, int max_lane_index, const std::vector<AmsTrayData>& trays,
                           const AmsTrayData* external_spool = nullptr, DevAmsType ams_type = DevAmsType::AMS_LITE);
    // What the printer reports about its filament slots, not yet matched to presets
    struct FilamentReading
    {
        MoonrakerFilamentSource  source = MoonrakerFilamentSource::None;
        std::vector<AmsTrayData> trays;
        int                      max_lane_index = 0;
    };
    // fetch_filament_info() in two steps: the network requests, which use nothing but `device` and so
    // may run on any thread, then the preset matching and the device page, on the main thread.
    static FilamentReading read_filament_slots(const MoonrakerDeviceInfo& device);
    bool                   apply_filament_slots(FilamentReading reading);
    // A copy of device_info for work on another thread
    MoonrakerDeviceInfo device_snapshot() const;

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
    // Starts the print of a file already uploaded to the gcodes root
    virtual bool print_uploaded_file(const PrintParams& params, const std::string& filename);
    // Whether the printer prints a .gcode.3mf bundle as is (its use_3mf option)
    virtual bool accepts_3mf() const;
    void start_status_stream(const std::string& dev_id, const std::string& base_url, const std::string& api_key);
    void stop_status_stream();

    // State access for derived classes
    mutable std::recursive_mutex       state_mutex;

    // Helpers
    bool        is_numeric(const std::string& value);
    std::string normalize_base_url(bool use_ssl, const std::string& host, const std::string& port);
    std::string sanitize_filename(const std::string& filename);
    static std::string join_url(const std::string& base_url, const std::string& path);
    bool send_gcode_sync(const std::string& dev_id, const std::string& gcode) const;
    // Posts the request to /printer/print/start
    bool send_jsonrpc_command(const std::string& base_url, const std::string& api_key,
                              const nlohmann::json& request, std::string& response) const;

    // Trim whitespace and convert to uppercase
    static std::string trim_and_upper(const std::string& input);

    // Map filament type to OrcaFilamentLibrary preset ID for AMS sync compatibility
    static std::string map_filament_type_to_generic_id(const std::string& filament_type);

    // Moonraker answers a script only once it has run, so a script that moves filament needs a
    // longer `timeout_max_s` than the default, or it is reported failed while still running.
    // `on_result` runs on the request's thread, and not at all once the agent is gone.
    void send_gcode_async(const std::string& dev_id, const std::string& gcode,
                          std::function<void(bool)> on_result = {}, long timeout_max_s = 10) const;

    // Requests are not waited for when the agent is destroyed, so what they call back goes through
    // here: the result runs `fn` only while the agent lives, and holds off its destruction meanwhile.
    template<class Fn> auto while_alive(Fn fn) const
    {
        return [lifetime = lifetime, fn = std::move(fn)](auto... args) mutable {
            std::lock_guard<std::recursive_mutex> lock(lifetime->mutex);
            if (lifetime->alive)
                fn(args...);
        };
    }
    // Drops every pending while_alive() call. A derived class whose own members those calls use must
    // call this in its destructor.
    void end_callbacks();
    // Runs `fn` on the main thread, unless the agent is gone by then. Does nothing for an agent that
    // is not the active one. Safe to call from any thread.
    void run_on_main(std::function<void()> fn) const;

    // Moonraker's raw reply for the printer objects named in `objects` ("box&print_stats"); empty
    // when it gives none.
    static std::string query_objects(const MoonrakerDeviceInfo& device, const std::string& objects);

    // Called once the connection to the printer is up.
    virtual void on_printer_connected(const std::string& /*dev_id*/) {}

private:
    int handle_request(const std::string& dev_id, const std::string& json_str);
    int send_version_info(const std::string& dev_id);
    int send_access_code(const std::string& dev_id);

    // GETs a Moonraker endpoint and parses its JSON answer, giving up once `cancelled` returns true
    bool get_json(const std::string&           url,
                  const std::string&           api_key,
                  const std::function<bool()>& cancelled,
                  nlohmann::json&              json,
                  std::string&                 error) const;
    bool fetch_object_list(const std::string& base_url, const std::string& api_key, std::set<std::string>& objects, std::string& error) const;
    bool fetch_has_free_storage(const std::string& base_url, const std::string& api_key, bool& has_free, std::string& error) const;
    bool query_printer_status(const std::string&           base_url,
                              const std::string&           api_key,
                              nlohmann::json&              status,
                              std::string&                 error,
                              const std::function<bool()>& cancelled) const;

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
    void update_status_cache(const nlohmann::json& updates);
    nlohmann::json build_print_payload_locked() const;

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
    static bool fetch_hh_filament_info(const MoonrakerDeviceInfo& device, std::vector<AmsTrayData>& trays, int& max_lane_index);
    static bool fetch_moonraker_filament_data(const MoonrakerDeviceInfo& device, std::vector<AmsTrayData>& trays, int& max_lane_index);
    static bool fetch_creality_cfs_data(const MoonrakerDeviceInfo& device, std::vector<AmsTrayData>& trays, int& max_lane_index);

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

    std::atomic<int>       next_jsonrpc_id{1};
    std::set<std::string>  available_objects;  // Track for feature detection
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
    std::thread            connect_thread;
    mutable std::recursive_mutex connect_mutex; // Also read by the const get_printer_web_url()

    // Shared with the while_alive() callbacks, which may outlive the agent
    struct Lifetime
    {
        std::recursive_mutex mutex;
        bool                 alive = true;
    };
    std::shared_ptr<Lifetime> lifetime = std::make_shared<Lifetime>();
};

} // namespace Slic3r

#endif
