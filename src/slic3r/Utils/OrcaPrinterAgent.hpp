#ifndef __ORCA_PRINTER_AGENT_HPP__
#define __ORCA_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "ICloudServiceAgent.hpp"
#include "OrcaCloudServiceAgent.hpp"
#include "OrcaMqttConnection.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include "bambu_networking.hpp"
#include <nlohmann/json.hpp>
#include <string>
#include <mutex>
#include <memory>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Slic3r { class ICloudServiceAgent; }

namespace Slic3r {

class OrcaCloudServiceAgent;

/**
 * OrcaPrinterAgent - OrcaSonar MQTT printer agent.
 *
 * LAN and cloud commands use the same OrcaSonar protocol payloads; only the
 * MQTT connection selected by route_send() differs.
 */
class OrcaPrinterAgent : public IPrinterAgent
{
public:
    explicit OrcaPrinterAgent(std::string log_dir);
    ~OrcaPrinterAgent() override;

    // ========================================================================
    // IPrinterAgent Interface Implementation
    // ========================================================================

    void set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud) override;
    CameraStreamMode get_camera_stream_mode() const override;
    std::string get_camera_url() const override;
    int list_printer_files(const std::string& dev_id, PrinterFileListFn callback) override;
    int get_printer_file_thumbnail(const std::string& dev_id, const std::string& path, PrinterFileThumbnailFn callback) override;
    int delete_printer_file(const std::string& dev_id, const std::string& path, PrinterFileDeleteFn callback) override;
    int get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback) override;

    // Communication
    int send_message(std::string dev_id, std::string json_str, int qos, int flag) override;
    bool supports_command(const std::string& dev_id, const std::string& command) const override;
    bool supports_feature(const std::string& dev_id, const std::string& feature) const override;
    std::vector<int> printer_tool_ids(const std::string& dev_id) const override;
    bool uses_filament_mapping() const override { return true; }
    int connect_printer(const PrinterConnectionParams& params) override;
    int disconnect_printer() override;
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override;

    // Discovery
    bool start_discovery(bool start, bool sending) override;
    bool discovers_on_lan() const override { return true; }

    // Binding
    int bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect) override;
    // OrcaSonar is paired out of band (orcasonar setup on the printer), so there is no
    // in-app binding and no Cloud ticket. Both report failure instead of the interface
    // default's silent success, which produced a sign-in URL with an empty ticket.
    int bind(std::string dev_ip, std::string dev_id, std::string dev_model, std::string sec_link,
             std::string timezone, bool improved, OnUpdateStatusFn update_fn) override;
    int request_bind_ticket(std::string* ticket) override;
    int set_server_callback(OnServerErrFn fn) override;

    // Machine Selection
    std::string get_user_selected_machine() override;
    int set_user_selected_machine(std::string dev_id) override;
    int unbind(std::string dev_id) override;

    /**
     * Get agent information.
     *
     * @return AgentInfo struct containing agent identification and descriptive information
     */
    static AgentInfo get_agent_info_static();
    AgentInfo get_agent_info() override { return get_agent_info_static(); }

    // Print Job Operations
    int start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_print(PrintParams params, const PrintToolMapping& tool_mapping,
                    OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    // Unimplemented on OrcaSonar: reports a non-success result so callers fall back to
    // start_print() instead of treating the missing send as success.
    int start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_local_print_with_record(PrintParams params, const PrintToolMapping& tool_mapping,
                                      OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;
    int start_local_print(PrintParams params, const PrintToolMapping& tool_mapping,
                          OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;
    int start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;
    int start_sdcard_print(PrintParams params, const PrintToolMapping& tool_mapping,
                           OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;

    // Callbacks
    int set_on_ssdp_msg_fn(OnMsgArrivedFn fn) override;
    int set_on_printer_connected_fn(OnPrinterConnectedFn fn) override;
    int set_on_subscribe_failure_fn(GetSubscribeFailureFn fn) override;
    int set_on_message_fn(OnMessageFn fn) override;
    int set_on_user_message_fn(OnMessageFn fn) override;
    int set_on_local_connect_fn(OnLocalConnectedFn fn) override;
    int set_on_local_message_fn(OnMessageFn fn) override;
    int set_queue_on_main_fn(QueueOnMainFn fn) override;

    int command_ams_refresh_rfid(std::string dev_id, int ams_id, int tray_id, int sequence_id, bool lan_mode) override;
    int command_ams_calibrate(std::string dev_id, int ams_id, int sequence_id, bool lan_mode) override;
    int command_ams_select_tray(std::string dev_id, std::string tray_id, int sequence_id, bool lan_mode) override;
    int command_start_camera(std::string dev_id) override;
    int command_xyz_abs(std::string dev_id, int sequence_id, bool lan_mode) override;
    int command_auto_leveling(std::string dev_id, int sequence_id, bool lan_mode) override;
    int command_go_home(std::string dev_id, bool is_printing, bool supports_mqtt_homing, int sequence_id, bool lan_mode) override;
    int command_set_bed(std::string dev_id, int temp, bool supports_mqtt_bed_ctrl, int sequence_id, bool lan_mode) override;
    int command_axis_control(std::string dev_id,
                             std::string axis,
                             double unit,
                             double input_val,
                             int speed,
                             bool is_core_xy,
                             bool supports_mqtt_axis_control,
                             int sequence_id,
                             bool lan_mode) override;

    // Test-only: drive emit_connect_sequence directly (no socket).
    void run_connect_sequence_for_test(const std::string& dev_id)
    {
        emit_connect_sequence(dev_id, [](const std::string&) {}, [](const std::string&) {});
    }

    // Test-only: advance the LAN connection epoch without a connect/disconnect cycle.
    void bump_lan_generation_for_test() { ++m_lan_generation; }
    // Test-only: the same for the (independent) cloud selection epoch.
    void bump_cloud_generation_for_test() { ++m_cloud_generation; }

    FilamentSyncMode get_filament_sync_mode() const override { return FilamentSyncMode::subscription; }

protected:
    // Forward one inbound printer message to on_message_fn or on_local_message_fn (marshalled onto the UI
    // thread via queue_on_main_fn when set). Body of every connection's MessageHandler.
    void deliver_to_sink(const std::string& dev_id, const std::string& payload, bool local);

    // Extract OrcaSonar's print.ipcam.stream_mode from LAN reports before they
    // are forwarded to the GUI. The getters below then read this agent-owned state.
    void parse_ipcam_info(const std::string& dev_id, const std::string& payload);

    // Orca-dialect -> Bambu-dialect compatibility shim for inbound reports: the single
    // place Orca Protocol JSON is rewritten into the shapes MachineObject::parse_json
    // already handles, so parse_json needs no Orca-specific changes. Self-contained
    // (its cache is a function-local static) and deletable together with its call site
    // once parse_json reads the Orca dialect natively. See the definition for the
    // per-rule detail. Returns the payload unchanged when no rule applies.
    std::string merge_capabilities(const std::string& dev_id, const std::string& payload);
    void forget_device_capabilities(const std::string& dev_id);
    int prepare_outgoing_request(const std::string& dev_id, const std::string& payload,
                                 std::string& command, std::string& prepared) const;

    // Report the asynchronous LAN connection state using the same callback contract as
    // the other printer agents. The transport result cannot be returned by
    // connect_printer(), which only starts the worker.
    void dispatch_local_connect(int state, const std::string& dev_id, const std::string& message);

    // The LAN inbound-message handler for one connection generation: forwards to
    // deliver_to_sink only while `generation` is still the live epoch.
    std::function<void(const std::string&, const std::string&)> make_lan_message_handler(uint64_t generation);

    // Pure LAN-address parsing + client-id. protected static so the test Probe reaches them.
    // When `explicit_port` is non-null it reports whether the input carried a port of
    // its own; otherwise `port` falls back to OrcaSonar's default 8280.
    static bool parse_lan_endpoint(const std::string& dev_ip, std::string& host, std::string& port,
                                   bool* explicit_port = nullptr);
    static std::string make_lan_client_id(const std::string& dev_id);

    // Pure serializer for PrintParams::ams_mapping2 -> print.gcode_file.filament_mapping.
    // Entries are re-keyed by their array position; {255,255} is dropped. Empty when the
    // input is empty, malformed, or has no usable entries. protected static for the test Probe.
    static nlohmann::json build_filament_mapping(const std::string& ams_mapping2);

    // Outcome of turning a per-job tool map into the Orca tool_mapping contract.
    // `ok` is false when the request cannot be represented exactly: an address
    // outside 0..255 or a duplicate source. Such a map must be refused, never
    // partly sent. `mapping` is empty when ok is false or nothing was requested.
    struct ToolMappingResult {
        nlohmann::json mapping = nlohmann::json::array();
        bool           ok      = true;
        std::string    error;
    };

    // Serialize an explicit per-job T<n> -> T<m> map. It is never derived from
    // ams_mapping2: a slot address is not a printer tool. protected static for the Probe.
    static ToolMappingResult build_tool_mapping(const PrintToolMapping& requested);

    // Legacy SEMM lane translation: array position i (logical T<i>) maps to the
    // selected AMS slot id, which the connector treats as printer T<slot>. Only
    // valid for a positively established one-tool topology; refuses an external
    // spool or entries spanning more than one box rather than guessing.
    // protected static for the Probe.
    static ToolMappingResult build_tool_mapping_from_ams_mapping(const std::string& ams_mapping2);

    // Pure builder for the print.gcode_file command payload. Each non-empty map
    // is emitted independently; an empty one is omitted so the payload is
    // byte-identical to an unmapped print. Callers refuse a request that engages
    // both contracts. protected static for the test Probe.
    static nlohmann::json build_gcode_file_payload(const std::string& sequence_id,
                                                   const std::string& target,
                                                   const nlohmann::json& filament_mapping,
                                                   const nlohmann::json& tool_mapping = nlohmann::json());

    // Pure JSON -> entries normalization for the files.list MQTT reply
    // ({"files":{...,"entries":[{name,path,is_dir,size,modified}]}}). Directory
    // entries and entries without a usable name are skipped; a missing path falls
    // back to the name and size/modified default to 0. protected static for the Probe.
    static std::vector<PrinterFileEntry> parse_files_list_reply(const std::string& payload);

    // Pure GET /files/space reply parser: {"free_bytes": <uint64>}. Returns false for
    // a malformed body, a missing field, or a negative/non-integer value so the
    // upload fails closed instead of treating an unknown space as free. protected
    // static for the Probe.
    static bool parse_files_space_reply(const std::string& payload, std::uint64_t& free_bytes);

    // Pure resolution of the native upload endpoint. `dev_ip`, when set, names the
    // requested printer and wins; the live session is used only when it belongs to
    // `requested_dev_id`. Scheme policy: a matching wss session rejects an explicit
    // http target; otherwise an explicit http(s) scheme wins, a matching session
    // contributes its own MQTT scheme, and a pre-connect target uses
    // `pre_connect_use_ssl` (the MQTT flag). A bare dev_ip takes the session's
    // actual port when the session is the same printer, otherwise the default 8280.
    // protected static for the Probe.
    static bool resolve_upload_origin(const std::string& dev_ip, bool pre_connect_use_ssl,
                                      const std::string& session_dev_id, const std::string& session_url,
                                      const std::string& requested_dev_id, std::string& origin);

    // Pure JSON -> metadata normalization for the files.metadata MQTT reply. Missing
    // or malformed fields default to 0. protected static for the Probe.
    static PrinterFileMetadata parse_files_metadata_reply(const std::string& payload);

    // Pure JSON -> image-bytes extraction for the files.thumbnails MQTT reply
    // ({"files":{...,"items":[{path,data|state,...}]}}). Returns decoded image bytes
    // for `path`, or empty when the path has no thumbnail, an error state, or is
    // absent. protected static for the test Probe.
    static std::string parse_files_thumbnail_reply(const std::string& payload, const std::string& path);

    // Dispatch one files.* command (list/metadata/delete) over the LAN MQTT
    // connection and route its reply, matched by sequence_id, into `complete`.
    // `complete` runs once on the UI thread (or the calling thread when no queue is
    // set) with the raw reply payload on success, or an empty string on
    // failure/timeout. Returns whether the request was dispatched.
    int send_files_request(const std::string& dev_id, const std::string& command, nlohmann::json fields,
                           std::function<void(int result, const std::string& payload)> complete);

    // Consume an inbound report that answers a pending files.* request. Returns true
    // when it matched, so the caller does not forward it to the machine-state sink.
    bool try_consume_files_reply(const std::string& dev_id, const std::string& payload);

    // Test hook: the ws:// URL connect_printer built for the current LAN session ("" if none).
    std::string lan_connection_target() const;
    // True once the LAN session for dev_id is connected; while it is down, cuts its reconnect
    // backoff short. False on timeout, on cancel, or when the session was closed or now
    // belongs to another printer. protected for the test Probe.
    bool wait_for_lan_session(const std::string& dev_id, std::chrono::seconds limit, OnUpdateStatusFn update_fn,
                              WasCancelledFn cancel_fn);
    // Shared post-connect sequence: SUBSCRIBE, then pushing.pushall,
    // info.get_version, info.get_capabilities. Runs identically on LAN and cloud.
    void on_connected(const std::string& dev_id, OrcaMqttConnection* conn, uint64_t generation);

    // The post-connect command sequence, factored behind a seam so a test can
    // observe the SUBSCRIBE + 3 request payloads without a live OrcaMqttConnection.
    virtual void emit_connect_sequence(const std::string& dev_id,
                                       std::function<void(const std::string&)> subscribe,
                                       std::function<void(const std::string&)> request);
    static std::string seq(int n); // decimal string in the OrcaSlicer 20000..29999 band
    static std::string build_pushall(const std::string& sequence_id);
    static std::string build_get_version(const std::string& sequence_id);
    static std::string build_get_capabilities(const std::string& sequence_id);

private:
    class OrcaSonarDiscovery;

    std::string log_dir;
    std::string selected_machine;

    enum CurrentConn { NONE, CLOUD, LAN };
    static const char* connection_type_name(CurrentConn connection);

    // The transport for the printer currently selected by the UI.  LAN and
    // cloud sessions have separate connection objects, so this is selection
    // state rather than an inference from whichever socket happens to exist.
    CurrentConn m_current_connection = NONE;

    std::shared_ptr<ICloudServiceAgent> m_cloud_agent;
    std::shared_ptr<OrcaMqttConnection> lan_mqtt_connection;

    // Two independent epochs: a cloud (de)selection must not fence the live LAN
    // feed, and vice versa. Each transport's connect thread and inbound handler
    // compare against their own counter only.
    std::atomic<uint64_t> m_lan_generation{0};
    std::atomic<uint64_t> m_cloud_generation{0};

    // The short-lived threads that run the blocking initial connect for the current
    // LAN / cloud session. Joined members (never detached) so they cannot outlive
    // *this or the connection they hold a raw pointer to.
    std::thread m_lan_connect_thread;
    std::thread m_cloud_connect_thread;

    std::unique_ptr<OrcaSonarDiscovery> m_discovery;

    std::string m_lan_dev_id; // guarded by state_mutex
    std::string m_lan_url;    // guarded by state_mutex — the Config.url of the live LAN session
    bool m_lan_use_ssl = false; // guarded by state_mutex
    std::string m_lan_ca_file; // guarded by state_mutex
    CameraStreamMode m_camera_stream_mode = CameraStreamMode::none; // guarded by state_mutex
    std::string m_camera_url; // guarded by state_mutex

    // Pending files.* MQTT replies, keyed by sequence_id. The registry is
    // heap-owned so a timeout watchdog can outlive the agent without touching
    // `this`; each entry carries its own one-shot guard.
    struct FilesReply {
        std::string                                     device_id;
        std::function<void(int, const std::string&)>    complete;
        std::shared_ptr<std::atomic<bool>>              fired = std::make_shared<std::atomic<bool>>(false);
    };
    struct FilesReplyRegistry {
        std::mutex                                  mutex;
        std::unordered_map<std::string, FilesReply> entries;
    };
    std::shared_ptr<FilesReplyRegistry> m_files_replies = std::make_shared<FilesReplyRegistry>();

    OrcaCloudServiceAgent* get_orca_cloud_agent();

    OrcaMqttConnection* get_appropriate_mqtt_connection(bool is_lan = true);
    static bool parse_nonnegative_command_id(const std::string& value, int& result);

    // Route one command payload to device/<dev_id>/request on the LAN or the shared
    // cloud connection. The uniform send path for both send_message* overrides.
    int route_send(bool is_lan, const std::string& dev_id, const std::string& json_str);

    // Callbacks
    OnMsgArrivedFn on_ssdp_msg_fn;
    OnPrinterConnectedFn on_printer_connected_fn;
    GetSubscribeFailureFn on_subscribe_failure_fn;
    OnMessageFn on_message_fn;
    OnMessageFn on_user_message_fn;
    OnLocalConnectedFn on_local_connect_fn;
    OnMessageFn on_local_message_fn;
    QueueOnMainFn queue_on_main_fn;
    OnServerErrFn on_server_err_fn;

    mutable std::mutex state_mutex;
};

} // namespace Slic3r

#endif // __ORCA_PRINTER_AGENT_HPP__
