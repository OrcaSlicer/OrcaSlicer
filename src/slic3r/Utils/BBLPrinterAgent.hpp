#ifndef __BBL_PRINTER_AGENT_HPP__
#define __BBL_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "IPrinterFileOperations.hpp"
#include "PrinterTransport.hpp"
#include "IPrinterUploadSession.hpp"
#include "bambu_networking.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>
#include <vector>

namespace Slic3r { class ICloudServiceAgent; class AppConfig; class BBLPrinterTransport; }

namespace Slic3r {

// Translates one Bambu printer session's vendor payloads into Orca Printing Communication
// Protocol (OPCP) envelopes. State is keyed by device, connection generation and transport.
// Full snapshots and deltas are reconstructed from the vendor representation before the
// canonical projection is built; raw packed vendor keys never leave this boundary.
class BambuToOpcpAdapter {
public:
    struct IngestResult {
        int                      status             = 0;      // 0 processed, -1 rejected status diff
        bool                     accepted           = true;
        bool                     needs_pushall      = false;  // rate-limited recovery request
        std::uint64_t            session_generation = 0;      // active session generation for these envelopes
        std::vector<std::string> envelopes;                  // ordered canonical OPCP JSON envelopes
    };

    struct OutgoingContext {
        bool                       has_topology             = false;
        bool                       per_tool_known           = false;
        bool                       per_tool_commands        = false;
        bool                       cooling_filter_supported = false;
        std::size_t                tool_count               = 0;  // 0 until the printer has reported
        std::map<int, std::string> unit_models;               // ams_id -> manifest model
        std::map<int, int>         unit_lane_counts;          // ams_id -> manifest lane_count
        std::set<int>              rack_holder_ids;           // reported additional external holder ids (241-255)
    };

    BambuToOpcpAdapter();
    ~BambuToOpcpAdapter();

    BambuToOpcpAdapter(const BambuToOpcpAdapter&)            = delete;
    BambuToOpcpAdapter& operator=(const BambuToOpcpAdapter&) = delete;

    // expected_generation == 0 accepts the current session; a nonzero value drops a callback
    // from an older connection generation without mutating the active session.
    IngestResult ingest(const std::string& dev_id, const std::string& transport, const std::string& message,
                        std::uint64_t expected_generation = 0);

    // Session lifecycle: reconnect, disconnect/removal, selection and route changes forget the
    // session's reconstructed state and manifests. begin_connection returns the generation owned
    // by the new session.
    std::uint64_t begin_connection(const std::string& dev_id, const std::string& transport);
    std::uint64_t begin_cloud_connection(const std::string& dev_id);
    void end_connection(const std::string& dev_id = {});
    void end_transport_connection(const std::string& transport);
    void end_connection_if_transport(const std::string& dev_id, const std::string& transport,
                                     std::uint64_t expected_generation = 0);
    void reset_all();
    void select_machine(const std::string& dev_id);
    std::uint64_t session_generation(const std::string& dev_id) const;
    // Trusted discovery/connection identity; used to resolve the installed model profile.
    void set_device_identity(const std::string& dev_id, const std::string& reported_model);

    // Inspection helpers for the translation boundary and its tests.
    std::optional<nlohmann::json> merged_raw_state(const std::string& dev_id) const;
    std::optional<nlohmann::json> active_raw_state() const;
    std::optional<nlohmann::json> device_profile_print(const std::string& dev_id) const;
    std::optional<nlohmann::json> projected_status(const std::string& dev_id) const;
    std::optional<nlohmann::json> manifest(const std::string& dev_id) const;
    OutgoingContext outgoing_context(const std::string& dev_id) const;

    struct State;

private:
    std::unique_ptr<State> m_state;
};

// The primitive operations of the BBL model-archive fetch sequence, injected so the sequence can
// be exercised without a live file session.
struct BBLModelArchivePrimitives
{
    std::function<int(const std::string& path, PrinterFileMetadataFn callback)> metadata;
    std::function<int(const std::string& path, const std::vector<std::string>& plate_thumbnails,
                      PrinterFileModelArchiveFn callback)> archive;
    std::function<int(PrinterFileRoot root, const PrinterFileIdentifier& file, std::uint64_t size,
                      PrinterFileChunkFn chunk, PrinterFileReadFn done)> read;
};

/**
 * BBLPrinterAgent - BBL DLL wrapper implementation of IPrinterAgent.
 *
 * Delegates all printer operations to the proprietary BBL network DLL
 * through function pointers obtained from BBLNetworkPlugin singleton.
 */
class BBLPrinterAgent : public IPrinterAgent {
public:
    BBLPrinterAgent();
    ~BBLPrinterAgent() override;

    // Cloud Agent Dependency (not used by BBL - tokens managed internally)
    void set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud) override;

    // ========================================================================
    // IPrinterAgent Interface Implementation
    // ========================================================================

    // Communication
    int send_message(std::string dev_id, std::string json_str, int qos, int flag) override;
    int command_ams_refresh_rfid(std::string dev_id, int ams_id, int slot_id, int sequence_id, bool lan_mode) override;
    int command_get_auto_nozzle_mapping(std::string dev_id, const nlohmann::json& request, int sequence_id, bool lan_mode) override;
    int command_ams_switch_firmware(std::string dev_id, int firmware_idx, int sequence_id, bool lan_mode, nlohmann::json* out_request = nullptr) override;
    int command_ack_proceed(std::string dev_id, const nlohmann::json& proceed, bool lan_mode) override;
    int command_dont_remind_next_time(std::string dev_id, const nlohmann::json& mqtt_guard_json, bool lan_mode) override;
    int command_ams_calibrate(std::string dev_id, int ams_id, int sequence_id, bool lan_mode) override;
    int command_ams_select_tray(std::string dev_id, std::string tray_id, int sequence_id, bool lan_mode) override;
    int command_axis_control(std::string dev_id, std::string axis, double unit, double input_val, int speed,
                              bool is_core_xy, bool supports_mqtt_axis_control, int sequence_id, bool lan_mode) override;
    std::string default_lan_username() const override { return "bblp"; }
    int connect_printer(const PrinterConnectionParams& params) override;
    int disconnect_printer() override;
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override;

    // Certificates
    int check_cert() override;
    void install_device_cert(std::string dev_id, bool lan_only) override;

    // Discovery
    bool start_discovery(bool start, bool sending) override;
    bool discovers_on_lan() const override;

    // Binding
    int ping_bind(std::string ping_code) override;
    int bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect) override;
    int bind(std::string dev_ip, std::string dev_id, std::string dev_model, std::string sec_link, std::string timezone, bool improved, OnUpdateStatusFn update_fn) override;
    int unbind(std::string dev_id) override;
    int request_bind_ticket(std::string* ticket) override;
    int get_hms_snapshot(std::string dev_id, std::string file_name, std::function<void(std::string, int)> callback) override;
    int set_server_callback(OnServerErrFn fn) override;

    // Bambu's legacy HMS/action catalogues and downloads stay inside this agent:
    // serial-prefix selection, language-specific file names, the endpoint, the
    // writable-cache/bundled-resource migration, images, action buttons, wiki
    // links and internal-error suppression.
    void initialize_error_lookup(const std::string& dev_id, const std::string& model_id,
                                 const std::string& locale, bool allow_network) override;
    std::optional<PrinterErrorInfo> lookup_error(const PrinterErrorQuery& query) const override;

    // The Bambu plug-in is the source of this agent's online catalogues and images, so
    // its installed_networking preference narrows the global policy. The predicate is
    // separate from the wxGetApp lookup so the policy stays explicit and reusable.
    bool allows_diagnostic_network(const std::string& dev_id) const override;
    static bool network_plugin_enabled(const AppConfig* config);

    // Bambu's disable_emmc_print preference: only the literal "0" or "false" allows printing from
    // internal storage when a configuration is supplied. The native print parameter is set only
    // through this adapter.
    bool allows_internal_storage_print(const std::string& dev_id, const AppConfig* config) const override;
    void apply_internal_storage_print(PrintParams& params, bool enabled) const noexcept override;

    // Machine Selection
    std::string get_user_selected_machine() override;
    int set_user_selected_machine(std::string dev_id) override;

    // Subscriptions
    int start_subscribe(std::string module) override;
    int stop_subscribe(std::string module) override;
    int add_subscribe(std::vector<std::string> dev_list) override;
    int del_subscribe(std::vector<std::string> dev_list) override;

    /**
     * Get agent information.
     *
     * @return AgentInfo struct containing agent identification and descriptive information
     */
     static AgentInfo get_agent_info_static();
     AgentInfo get_agent_info() override { return get_agent_info_static(); }
     std::vector<int> tool_display_order(const std::string&, int tool_count) const override
     {
         return tool_count == 2 ? std::vector<int>{1, 0} : std::vector<int>{};
     }

    // Print Job Operations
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

    // Private camera state for the device layer, read from the cached vendor status without
    // exposing vendor transport fields in canonical status.
    CameraStreamMode get_camera_stream_mode() const override;
    std::string get_camera_url() const override;
    bool get_camera_orientation(bool& flip_horizontal, bool& flip_vertical, int& rotation) const override;
    CameraOrientation get_camera_orientation() const override;
    bool owns_virtual_camera_stream(const std::string& dev_id, const std::string& service_url) const override;

    // Printer-storage operations, served internally by the private Bambu file session.
    PrinterFileCapabilities file_capabilities(const std::string& dev_id) const override;
    PrinterFileConnectionInfo printer_file_connection_info(const std::string& dev_id) const override;
    void prepare_printer_file_connection(const std::string& dev_id, bool enabled,
                                         PrinterFileConnectionInfoFn done,
                                         PrinterFileConnectionErrorFn on_failure) override;
    PrinterFileRetry retry_printer_file_connection(const std::string& dev_id) override;
    void reset_printer_file_connection(const std::string& dev_id) override;
    int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                           PrinterFileListFn callback) override;
    int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& storage,
                           const std::string& path, std::size_t offset, PrinterFileListFn callback) override;
    int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                   PrinterFileThumbnailFn callback) override;
    int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                                   const std::string& thumbnail, PrinterFileThumbnailFn callback) override;
    int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                          PrinterFileChunkFn chunk, PrinterFileReadFn done) override;
    int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                          std::uint64_t size, PrinterFileChunkFn chunk, PrinterFileReadFn done) override;
    int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                            PrinterFileDeleteFn callback) override;
    int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                            PrinterFileDeleteFn callback) override;
    bool supports_files_batch(const std::string& dev_id) const override;
    int delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                             PrinterFileDeleteBatchFn callback) override;
    int delete_printer_files(const std::string& dev_id, PrinterFileRoot root,
                             const std::vector<PrinterFileIdentifier>& files,
                             PrinterFileDeleteBatchFn callback) override;
    int get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback) override;
    int get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root,
                                        const std::vector<std::string>& paths, PrinterFileMetadataBatchFn callback) override;
    int fetch_printer_model_archive(PrinterModelArchiveRequest request,
                                    PrinterFileCancelledFn cancelled,
                                    PrinterFileModelArchiveFn done) override;
    // Runs the model-archive fetch sequence over the supplied primitive operations: metadata for
    // plate thumbnail keys (failure still fetches the lightweight archive without keys), the
    // lightweight archive, and a full read only when the archive reports
    // ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED. The request lives unchanged in shared state; the
    // cancellation predicate may be polled from a worker thread.
    static int fetch_printer_model_archive_sequence(PrinterModelArchiveRequest request,
                                                    PrinterFileCancelledFn cancelled,
                                                    PrinterFileModelArchiveFn done,
                                                    BBLModelArchivePrimitives primitives);
    int read_project_file(const std::string& dev_id, const std::string& rel_path, PrinterProjectFileFn callback) override;
    int move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to,
                          PrinterFileChangeFn callback) override;
    int make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) override;
    int remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) override;
    PrinterStorageActions storage_actions(const std::string& dev_id) const override;
    PrinterEndpointPlan plan_endpoint(const PrinterTransportContext& context, PrinterEndpointUse use) override;
    std::shared_ptr<IPrinterUploadSession> create_upload_session(const PrinterTransportContext& context) override;
    std::function<bool()> make_internal_upload_probe(const PrinterTransportContext& context) override;
    bool uses_status_tunnel() const override;

    // The conversion to Bambu's own commands has no form for these two.
    bool supports_command(const std::string& /*dev_id*/, const std::string& command) const override
    {
        return command != "print.emergency_stop" && command != "print.motors_off";
    }
    bool supports_feature(const std::string& dev_id, const std::string& feature) const override;
    std::string access_code(const std::string& dev_id) const override;
    void clear_access_code(const std::string& dev_id) override;
    int set_queue_on_main_fn(QueueOnMainFn fn) override;
    FilamentSyncMode get_filament_sync_mode() const override;

    // Bambu's own catalog ids. Orca content-addresses every system filament, Bambu's included;
    // the printer, the AMS and Bambu's cloud know only Bambu's ids, so this agent translates at
    // the boundary through resources/printers/bambu_filament_ids.json (generated by
    // scripts/update_bambu_filament_ids.py). An id without a map row is returned as it is.
    std::string to_orca_filament_id(const std::string& printer_filament_id) const override;
    std::string from_orca_filament_id(const std::string& orca_filament_id) const override;
    // The same translation for Bambu-keyed data (filaments_color_codes.json) read while another
    // agent, or none, is live.
    static std::string bambu_filament_id(const std::string& orca_filament_id);

    // Compatibility helper for the tests and legacy callers: rewrites Bambu filament ids in a
    // JSON document, and canonicalizes Bambu status/reply envelopes into native OPCP. Text that
    // does not parse, or contains none of the keys and no known Bambu fields, is returned unchanged.
    static std::string to_orca_payload(std::string json_text);
    // Stateless compatibility translation of an outgoing OPCP payload to Bambu wire form: shapes
    // the deterministic command fields (AMS load/slot, calibration rows and top-level flow
    // calibration), strips negative table-row cali_idx values and rewrites Orca filament ids to
    // Bambu ids, but does not resolve missing tray ids that need printer topology; use
    // prepare_outgoing_payload on the send path for that. Text that does not parse or needs no change
    // is returned identical. Taken by value: most outbound traffic carries no filament id and is
    // moved straight back out.
    static std::string from_orca_payload(std::string json_text);
    // Translates and validates an outgoing OPCP payload for the addressed printer, using its
    // session topology where a canonical command omits BBL-specific calibration addresses.
    // Returns 0 when json_text is ready to send, or a negative status if required context is missing
    // and the payload must not be sent.
    int prepare_outgoing_payload(const std::string& dev_id, std::string& json_text) const;

    // Turns the slot numbers of a print start, OPCP slot keys, into the tray ids Bambu's plug-in and
    // firmware expect. Returns a negative value and leaves `params` unchanged when a slot's tray id
    // cannot be told from what the printer reported, so that a print never starts from the wrong slot.
    int prepare_print_mapping(PrintParams& params) const;

    // The per-session vendor-to-OPCP translation boundary and its lifecycle entry points.
    std::shared_ptr<BambuToOpcpAdapter> opcp_adapter() const { return m_opcp_adapter; }
    BambuToOpcpAdapter::IngestResult ingest_opcp(const std::string& dev_id, const std::string& transport, std::string json_text,
                                                std::uint64_t expected_generation = 0);
    std::vector<std::string> to_opcp_envelopes(const std::string& dev_id, const std::string& transport, std::string json_text);
    void reset_opcp_session(const std::string& dev_id = {});
    // Seeds the adapter with the trusted model identity from discovery/connection setup.
    void set_device_identity(const std::string& dev_id, const std::string& reported_model) override;

    // Per-agent callback ownership and ordering state shared with the plugin wrappers.
    struct CallbackOwnership;

    // The plug-in checks LAN MQTT and FTPS certificates against <cert folder>/printer.cer. A printer
    // behind a proxy with its own CA (the "HTTPS CA File" of the connect dialog) needs that CA there
    // too. Writes out_dir/printer.cer as bundled_dir/printer.cer plus the certificates of every file
    // in extra_cas that holds only CA certificates, copies the other files of bundled_dir, and
    // returns out_dir. Files are replaced in one step, and only when their content changes.
    // Returns bundled_dir when no extra CA is usable or out_dir cannot be written.
    static std::string cert_dir_with_cas(const std::string& bundled_dir, const std::string& out_dir, const std::set<std::string>& extra_cas);
    // Sets the CA file the plug-in's cert folder trusts for dev_id; an empty ca_file removes it.
    static void trust_ca_file(const std::string& dev_id, const std::string& ca_file);

private:
    // why: the lan/cloud DECISION stays machine-side; keep this mechanical branch in sync with publish_json.
    int publish(const std::string& dev_id, const nlohmann::json& j, bool lan_mode, int qos = 0);

    struct BblErrorLookupState;
    struct FileSessionState;
    void install_cloud_message_callback();
    void install_local_message_callback();
    void install_local_connect_callback();
    void install_connected_callback();
    void install_ssdp_callback();

    std::unique_ptr<BblErrorLookupState> m_error_lookup;
    std::shared_ptr<BambuToOpcpAdapter>  m_opcp_adapter;
    std::shared_ptr<CallbackOwnership>   m_callback_ownership;
    std::shared_ptr<BBLPrinterTransport> m_transport;
    std::shared_ptr<FileSessionState>    m_file_state;
    std::shared_ptr<int>                 m_life_token;
};

} // namespace Slic3r

#endif // __BBL_PRINTER_AGENT_HPP__
