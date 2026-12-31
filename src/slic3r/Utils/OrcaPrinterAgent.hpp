#ifndef __ORCA_PRINTER_AGENT_HPP__
#define __ORCA_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "IPrinterFileOperations.hpp"
#include "ICloudServiceAgent.hpp"
#include "OrcaCloudServiceAgent.hpp"
#include "OrcaMqttConnection.hpp"
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include "bambu_networking.hpp"
#include <string>
#include <mutex>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r { class ICloudServiceAgent; }

namespace Slic3r {

class OrcaCloudServiceAgent;
struct OrcaFileApiAnswer;     // the answer to one HTTP file request, defined in OrcaPrinterAgent.cpp
struct OrcaFileApiTarget;     // where one file request goes, defined in OrcaPrinterAgent.cpp
class CloudPrinterConnection;
class OrcaFileCommandReplies; // the replies awaited for files.* commands, defined in OrcaPrinterAgent.cpp
class OrcaCloudFetchFrames;   // the Cloud's reports of job downloads, defined in OrcaPrinterAgent.cpp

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
    bool get_camera_orientation(bool& flip_horizontal, bool& flip_vertical, int& rotation) const override;
    CameraOrientation get_camera_orientation() const override;
    std::string get_printer_web_url(const std::string& dev_id) const override;
    PrinterFileCapabilities file_capabilities(const std::string& dev_id) const override;
    int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                           PrinterFileListFn callback) override;
    int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                   PrinterFileThumbnailFn callback) override;
    int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                          PrinterFileChunkFn chunk, PrinterFileReadFn done) override;
    int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, PrinterFileDeleteFn callback) override;
    bool supports_files_batch(const std::string& dev_id) const override;
    int delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                             PrinterFileDeleteBatchFn callback) override;
    int get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback) override;
    int get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                        PrinterFileMetadataBatchFn callback) override;
    int read_project_file(const std::string& dev_id, const std::string& rel_path, PrinterProjectFileFn callback) override;
    int move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to, PrinterFileChangeFn callback) override;
    int make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) override;
    int remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) override;

    // Communication
    int send_message(std::string dev_id, std::string json_str, int qos, int flag) override;
    bool supports_command(const std::string& dev_id, const std::string& command) const override;
    bool supports_feature(const std::string& dev_id, const std::string& feature) const override;
    PrinterStorageActions storage_actions(const std::string& dev_id) const override;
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
    // Unimplemented on OrcaSonar: reports a non-success result so callers fall back to
    // start_print() instead of treating the missing send as success.
    int start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    // The G-code's name under the printer's gcodes root, which start_sdcard_print() starts too.
    std::string stored_file_name(const PrintParams& params) const override;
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
    int set_on_relay_error_fn(OnRelayErrorFn fn) override;
    int set_queue_on_main_fn(QueueOnMainFn fn) override;

    int command_ams_refresh_rfid(std::string dev_id, int ams_id, int tray_id, int sequence_id, bool lan_mode) override;
    int command_ams_calibrate(std::string dev_id, int ams_id, int sequence_id, bool lan_mode) override;
    int command_ams_select_tray(std::string dev_id, std::string tray_id, int sequence_id, bool lan_mode) override;
    int command_start_camera(std::string dev_id) override;
    int command_xyz_abs(std::string dev_id, int sequence_id, bool lan_mode) override;
    int command_auto_leveling(std::string dev_id, int sequence_id, bool lan_mode) override;
    int command_go_home(std::string dev_id, bool is_printing, bool supports_mqtt_homing, int sequence_id, bool lan_mode) override;
    int command_set_bed(std::string dev_id, int temp, bool supports_mqtt_bed_ctrl, int sequence_id, bool lan_mode) override;
    int command_set_nozzle(std::string dev_id, int temp, int sequence_id, bool lan_mode) override;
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

    // Extract OrcaSonar's print.ipcam.streams from LAN reports before they
    // are forwarded to the GUI. The getters below then read this agent-owned state.
    void parse_ipcam_info(const std::string& dev_id, const nlohmann::json& envelope);

    // Reads an inbound report for the printer's manifest; true when the agent should request
    // info.get_capabilities now. `now` is the time the report is read.
    bool observe_manifest(const std::string& dev_id, const nlohmann::json& envelope,
                          std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    void note_manifest_requested(const std::string& dev_id,
                                 std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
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

    // The SSDP M-SEARCH for OPCP printers (OPCP 01, M-SEARCH request). protected static for the Probe.
    static std::string build_ssdp_search();

    // Pure reader of one SSDP datagram from `sender_ip`, a search answer or an announcement
    // (OPCP 01, Search response). Fills `machine` with the discovery record when the USN names
    // a device id of the OPCP device type and LOCATION has a numeric port or none. The name and
    // model come from the datagram's identity headers, "orcasonar" when one is missing.
    // protected static for the Probe.
    static bool parse_ssdp_answer(const std::string& datagram, const std::string& sender_ip, nlohmann::json& machine);

    // Pure serializer for PrintParams::ams_mapping2 -> print.gcode_file.filament_mapping.
    // Entries are re-keyed by their array position; {255,255} is dropped. Empty when the
    // input is empty, malformed, or has no usable entries. protected static for the test Probe.
    static nlohmann::json build_filament_mapping(const std::string& ams_mapping2);

    // Pure builders for the two print starts (OPCP 07, Starting a print): print.gcode_file for a plain
    // G-code, and print.project_file for the 1-based `plate` of a sliced project, named by its G-code in
    // the archive. A non-empty mapping is included as filament_mapping and an empty one left out, and the
    // job options' fields are added as they are. protected static for the test Probe.
    static nlohmann::json build_gcode_file_payload(const std::string& sequence_id,
                                                   const std::string& target,
                                                   const nlohmann::json& filament_mapping,
                                                   const nlohmann::json& job_options = nlohmann::json::object());
    static nlohmann::json build_project_file_payload(const std::string& sequence_id, const std::string& file, int plate,
                                                     const nlohmann::json& filament_mapping,
                                                     const nlohmann::json& job_options = nlohmann::json::object());
    // The job options a print carries to the printer `dev_id` (OPCP 07, Job options). protected for the Probe.
    nlohmann::json job_options(const std::string& dev_id, const PrintParams& params) const;

    // The files.* command `command` with its request fields, numbered `sequence_id` (OPCP 07,
    // File commands and transfers). protected static for the Probe.
    static std::string build_files_request(const std::string& sequence_id, const std::string& command,
                                           const nlohmann::json& fields);

    // The parsers below read the answer of a storage operation, the success reply of its files.* command.

    // Pure files.list answer parser ({root, path, entries[], truncated}): fills `files` with the
    // files and directories of the listed directory, a directory marked is_dir. Entries without a
    // usable name are skipped; a missing path falls back to the name and size/modified default to 0.
    // `truncated`, when given, says whether the printer left out entries after the last it sent. Returns false for an answer
    // without an entries array. protected static for the Probe.
    static bool parse_files_list_answer(const nlohmann::json& answer, std::vector<PrinterFileEntry>& files, bool* truncated = nullptr);
    // What a request for a picture or a project's file returns: `not_sent` when it never went out, otherwise by
    // the answer's HTTP `status`. A refusal that asking again would not change, as of a file the printer does
    // not have, is BAMBU_NETWORK_ERR_FILE_NOT_EXIST, unlike a printer that could not be reached or is busy.
    static int small_file_result(int not_sent, unsigned status);
    // Reads `path_and_query` from the file API at `origin`, `range_bytes` at a time: what
    // read_printer_file runs over a LAN session.
    static int read_lan_file_in_ranges(const std::string& origin, const std::string& access_code, const std::string& path_and_query,
                                       std::uint64_t size, const PrinterFileChunkFn& chunk, std::uint64_t range_bytes);
    // The same for a printer reached through the Cloud.
    static int read_cloud_file(const std::shared_ptr<CloudPrinterConnection>& connection, const std::string& path_and_query,
                               const PrinterFileChunkFn& chunk);

    // Pure files.space answer parser: {"free_bytes": <uint64>}. Returns false for a malformed
    // answer, a missing field, or a negative/non-integer value so the upload fails closed
    // instead of treating an unknown space as free. protected static for the Probe.
    static bool parse_files_space_answer(const nlohmann::json& answer, std::uint64_t& free_bytes);

    // Pure POST /files/uploads answer parser: {upload_id, upload_url, expires_at}. Returns
    // false unless upload_id is nonempty and upload_url is on `origin` itself (same scheme,
    // host and port, no user info), because the PUT to it carries the access code.
    // protected static for the Probe.
    static bool parse_upload_create_answer(const std::string& body, const std::string& origin,
                                           std::string& upload_id, std::string& upload_url);

    // Pure resolution of the native upload endpoint, always plain http. `dev_ip`, when set,
    // names the requested printer and wins; the live session is used only when it belongs
    // to `requested_dev_id`. A bare dev_ip takes the session's actual port when the session
    // is the same printer, otherwise the default 8280; an explicit port always stands.
    // protected static for the Probe.
    static bool resolve_upload_origin(const std::string& dev_ip, const std::string& session_dev_id,
                                      const std::string& session_url, const std::string& requested_dev_id,
                                      std::string& origin);

    // Pure files.metadata answer parser. Missing or non-numeric values count as 0; returns
    // false for an answer that is not a JSON object. protected static for the Probe.
    static bool parse_files_metadata_answer(const nlohmann::json& answer, PrinterFileMetadata& meta);

    // Pure files.metadata answer parser for a request with `paths` (OPCP 07, Metadata of several
    // files): fills `outcome` with `request_result`, the reply's top-level result, `results` and
    // `deferred`. False when the reply is not an object or carries no integer result.
    // protected static for the Probe.
    static bool parse_files_metadata_batch_answer(const nlohmann::json& answer, PrinterFileMetadataBatch& outcome);

    // Pure files.delete answer parser for a request with `paths` (OPCP 07, Deleting several
    // files): fills `outcome` from the reply and from the entries `sent` (a failure reply without
    // `failed` deleted nothing, so all entries are failed). False when the reply is malformed.
    // protected static for the Probe.
    static bool parse_files_delete_batch_answer(const nlohmann::json& answer, const std::vector<std::string>& sent,
                                                PrinterFileDeleteOutcome& outcome);

    // Splits `paths` into requests that stay within the protocol's limits: at most `max_entries`
    // and 48 KiB of entries written as JSON strings. protected static for the Probe.
    static std::vector<std::vector<std::string>> split_files_batch(const std::vector<std::string>& paths, std::size_t max_entries);

    // Pure reader of the reply to files.move, files.mkdir or files.rmdir, or nullopt when none came:
    // the printer's result and reason; a reply without an integer result is malformed, and without
    // a reply the request failed on its way. protected static for the Probe.
    static PrinterFileChange read_file_change_reply(const std::optional<nlohmann::json>& reply);

    // Test hook: the ws:// URL connect_printer built for the current LAN session ("" if none).
    std::string lan_connection_target() const;
    // True once the LAN session for dev_id is connected; while it is down, cuts its reconnect
    // backoff short. False on timeout, on cancel, or when the session was closed or now
    // belongs to another printer. protected for the test Probe.
    bool wait_for_lan_session(const std::string& dev_id, std::chrono::seconds limit, OnUpdateStatusFn update_fn,
                              WasCancelledFn cancel_fn);
    // The same for the account's Cloud session, which serves every Cloud printer.
    bool wait_for_cloud_session(std::chrono::seconds limit, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn);
    // How long a printer that downloads a job may go without a word before it is asked for the file.
    std::chrono::milliseconds m_cloud_fetch_silence{30000};
    // Shared post-connect sequence: SUBSCRIBE, then pushing.pushall,
    // info.get_version, info.get_capabilities. Runs identically on LAN and cloud.
    void on_connected(const std::string& dev_id, OrcaMqttConnection* conn, uint64_t generation);
    void dispatch_printer_connected(const std::string& dev_id);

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
    std::string m_lan_access_code; // guarded by state_mutex — the live LAN session's file API X-Api-Key
    CameraStreamMode m_camera_stream_mode = CameraStreamMode::none; // guarded by state_mutex
    std::string m_camera_url; // guarded by state_mutex
    bool m_camera_flip_horizontal = false; // guarded by state_mutex
    bool m_camera_flip_vertical   = false; // guarded by state_mutex
    int  m_camera_rotation        = 0;     // guarded by state_mutex
    bool m_camera_orientation_known = false; // guarded by state_mutex

    // Downloads `path_and_query`, one of OPCP's download requests, from dev_id on a detached worker that
    // holds no `this`: over HTTP from its live LAN session, or on the WebRTC connection to it while it is
    // selected through the Cloud. `done` runs once with the answer on the UI thread (the worker when no
    // queue is set). Returns BAMBU_NETWORK_SUCCESS when it was handed on; otherwise `done` never runs.
    int dispatch_file_request(const std::string& dev_id, const std::string& path_and_query,
                              std::function<void(const OrcaFileApiAnswer&)> done);
    // Fills `target` and `queue` for a file request to dev_id; BAMBU_NETWORK_SUCCESS when the
    // printer can be reached for one.
    int resolve_file_target(const std::string& dev_id, OrcaFileApiTarget& target, QueueOnMainFn& queue);

    // The session that carries dev_id's files.* commands while it is the selected printer: true for its
    // LAN session, false for the account's Cloud session, and nullopt when neither does.
    std::optional<bool> file_command_route(const std::string& dev_id);

    // Runs the files.* command `command` with `fields` for dev_id, on the session that reaches it.
    // `done` runs once, on the UI thread (the waiting worker when no queue is set), with the
    // operation's result (success, ORCA_NETWORK_ERR_REQUEST_FAILED when the printer refused it,
    // BAMBU_NETWORK_ERR_INVALID_RESULT for a malformed reply, or a connection failure when no
    // reply came) and its answer when it succeeded; `what` names the operation in the log.
    // Returns BAMBU_NETWORK_SUCCESS when it was sent; otherwise `done` never runs.
    int dispatch_file_command(const std::string& dev_id, const char* what, const std::string& command, const nlohmann::json& fields,
                              std::function<void(int, std::optional<nlohmann::json>)> done);
    // The same on the given session, waiting for the reply on this thread: the result and the answer.
    std::pair<int, std::optional<nlohmann::json>> run_file_command(const std::string& dev_id, bool is_lan, const char* what,
                                                                   const std::string& command, const nlohmann::json& fields);

    // Runs one files.* command that changes dev_id's `gcodes` root, on the session that reaches it.
    // `callback` runs once, on the UI thread (the waiting worker when no queue is set), with
    // read_file_change_reply's reading of the reply; also when it cannot be sent, with the error this
    // returns.
    int dispatch_file_change(const std::string& dev_id, const char* what, const std::string& command, const nlohmann::json& fields,
                             PrinterFileChangeFn callback);

    // Publishes the files.* command `command` on dev_id's LAN session or the Cloud session, its reply
    // awaited under the device and `sequence_id` it is sent with. Returns route_send's result.
    int send_file_command(const std::string& dev_id, bool is_lan, const std::string& command, const nlohmann::json& fields,
                          std::string& sequence_id);

    // Reads the free space of dev_id's `gcodes` root with files.space, waiting for its LAN session
    // when it is reconnecting. False when there is no session, the command fails or its reply is
    // malformed.
    bool read_free_space(const std::string& dev_id, std::uint64_t& free_bytes, OnUpdateStatusFn update_fn,
                         WasCancelledFn cancel_fn);

    // start_print without letting the printer go at its end.
    int print_through_cloud(PrintParams& params, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn);
    // start_sdcard_print, which also gives the sequence_id its command went out with.
    int start_stored_file(const PrintParams& params, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn,
                          std::string& sequence_id);
    // Has the manifest of a Cloud printer that is not the selected one, waiting for it a while.
    void await_cloud_manifest(const std::string& dev_id, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn);
    // Ends what a job has kept of a Cloud printer that is not the selected one: its subscription and manifest.
    void release_cloud_printer(const std::string& dev_id);
    // Puts the job's file on a printer reached through the Cloud, under the name a LAN upload gives it:
    // uploads it to the Cloud, has the printer download it, and waits until the printer says it has.
    int store_through_cloud(const PrintParams& params, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn);
    // Has the account's Cloud session up and subscribed to dev_id's reports.
    bool watch_cloud_printer(const std::string& dev_id, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn);
    // What a Cloud printer's `gcodes` root holds under `name`; `known` is false when it did not say.
    struct StoredFile
    {
        bool          known    = false;
        bool          exists   = false;
        std::uint64_t size     = 0;
        double        modified = 0.; // the printer's time
    };
    StoredFile read_stored_file(const std::string& dev_id, const std::string& name);

    // Waits until the session `live_session` returns is connected, cutting its reconnect backoff short.
    static bool wait_for_session(const std::function<std::shared_ptr<OrcaMqttConnection>()>& live_session, std::chrono::seconds limit,
                                 const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn);
    // What the account's Cloud session does as it connects and drops.
    OrcaMqttConnection::StateHandler make_cloud_state_handler();

    // Shared with the threads that wait for a files.* reply, so a wait never holds `this`.
    std::shared_ptr<OrcaFileCommandReplies> m_file_replies;
    std::unique_ptr<OrcaCloudFetchFrames>   m_cloud_fetches;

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
    OnRelayErrorFn on_relay_error_fn;
    QueueOnMainFn queue_on_main_fn;
    OnServerErrFn on_server_err_fn;

    mutable std::mutex state_mutex;
};

} // namespace Slic3r

#endif // __ORCA_PRINTER_AGENT_HPP__
