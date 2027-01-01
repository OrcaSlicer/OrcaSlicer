#ifndef __NETWORK_Agent_HPP__
#define __NETWORK_Agent_HPP__

#include "CloudProvider.hpp"
#include "bambu_networking.hpp"

#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/ProjectTask.hpp"
#include "ICloudServiceAgent.hpp"
#include "IPrinterAgent.hpp"
#include "IPrinterFileOperations.hpp"
#include "IPrinterUploadSession.hpp"
#include "PrinterTransport.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <atomic>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

class IPrinterAgent;

// Forward declaration
class BBLNetworkPlugin;

// The NetworkAgent class
using PrinterAgentResolver = std::function<std::shared_ptr<IPrinterAgent>(const std::string& agent_id)>;

class NetworkAgent
{
public:
    // Static utility methods - delegate to BBLNetworkPlugin
    static std::string get_libpath_in_current_directory(std::string library_name);
    static std::string get_versioned_library_path(const std::string& version);
    static bool versioned_library_exists(const std::string& version);
    static bool legacy_library_exists();
    static void remove_legacy_library();
    static std::vector<std::string> scan_plugin_versions();
    static int initialize_network_module(bool using_backup = false, const std::string& version = "");
    static int unload_network_module();
    static bool is_network_module_loaded();
#if defined(_MSC_VER) || defined(_WIN32)
    static HMODULE get_bambu_source_entry();
#else
    static void* get_bambu_source_entry();
#endif
    static std::string get_version();
    static void* get_network_function(const char* name);

    static NetworkLibraryLoadError get_load_error();
    static void clear_load_error();
    static void set_load_error(const std::string& message, const std::string& technical_details, const std::string& attempted_path);

    // Sub-agent composition constructor (uses injected sub-agents)
    NetworkAgent(std::shared_ptr<ICloudServiceAgent> cloud_agent,
                 std::shared_ptr<IPrinterAgent> printer_agent);

    ~NetworkAgent();

    // Sub-agent accessors
    std::shared_ptr<ICloudServiceAgent> get_cloud_agent(const std::string& provider = ORCA_CLOUD_PROVIDER) const;
    std::shared_ptr<IPrinterAgent> get_printer_agent() const { return m_printer_agent; }
    // The live agent's id as it was when the agent was set, without asking the agent again.
    const std::string& get_printer_agent_id() const { return m_printer_agent_id; }
    std::uint64_t get_user_machine_list_generation() const { return m_user_machine_list_generation.load(); }

    // Shared agent management
    void add_cloud_agent(const std::string& provider, std::shared_ptr<ICloudServiceAgent> agent);
    void set_printer_agent(std::shared_ptr<IPrinterAgent> printer_agent);

    void set_printer_agent_resolver(PrinterAgentResolver resolver) { m_printer_agent_resolver = std::move(resolver); }
    void set_on_printer_agent_changed_fn(std::function<void()> fn) { m_on_printer_agent_changed = std::move(fn); }
    // The live agent when its id matches, else the resolver's result, else nullptr.
    std::shared_ptr<IPrinterAgent> agent_for(const std::string& agent_id) const;
    // Swaps the live agent to the one with this id. False, with nothing changed, when it can't be resolved.
    bool make_agent_live(const std::string& agent_id);
    // Tells the application the live agent changed, for a caller that set it with set_printer_agent().
    void notify_printer_agent_changed();
    int set_queue_on_main_fn(QueueOnMainFn fn, const std::string& provider = ORCA_CLOUD_PROVIDER);

    // Get underlying agent handle from BBLNetworkPlugin
    void* get_network_agent();

    // Cloud agent methods
    // These methods will be forwarded to all cloud agents
    int init_log();
    int set_config_dir(std::string config_dir);
    int set_cert_file(std::string folder, std::string filename);
    int set_country_code(std::string country_code);
    int start();
    int set_on_server_connected_fn(AppOnServerConnectedFn fn);
    int set_on_http_error_fn(AppOnHttpErrorFn fn);
    int set_get_country_code_fn(GetCountryCodeFn fn);
    int connect_server();
    int refresh_connection(const std::string& provider = "");

    int change_user(std::string user_info, const std::string& provider = ORCA_CLOUD_PROVIDER);
    bool is_user_login(const std::string& provider = ORCA_CLOUD_PROVIDER);
    int user_logout(bool request = false, const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string get_user_id(const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string get_user_name(const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string get_user_avatar(const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string get_user_nickname(const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string build_login_cmd(const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string build_logout_cmd(const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string build_login_info(const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string get_cloud_service_host(const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string get_cloud_login_url(const std::string& language = "", const std::string& provider = ORCA_CLOUD_PROVIDER);
    bool is_server_connected(const std::string& provider = ORCA_CLOUD_PROVIDER);

    void enable_multi_machine(bool enable, const std::string& provider = ORCA_CLOUD_PROVIDER);

    // Profile synchronization methods
    // NOTE: this should always call only OrcaCloud
    int get_user_presets(std::map<std::string, std::map<std::string, std::string>>* user_presets, const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string request_setting_id(std::string name, std::map<std::string, std::string>* values_map, unsigned int* http_code, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int put_setting(std::string setting_id, std::string name, std::map<std::string, std::string>* values_map, unsigned int* http_code, const std::string& provider = ORCA_CLOUD_PROVIDER, bool force = false);
    int get_setting_list(std::string bundle_version, ProgressFn pro_fn = nullptr, WasCancelledFn cancel_fn = nullptr, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_setting_list2(std::string bundle_version, CheckFn chk_fn, ProgressFn pro_fn = nullptr, WasCancelledFn cancel_fn = nullptr, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int delete_setting(std::string setting_id, const std::string& provider = ORCA_CLOUD_PROVIDER);

    int get_my_message(int type, int after, int limit, unsigned int* http_code, std::string* http_body, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int check_user_task_report(int* task_id, bool* printable, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_user_print_info(unsigned int* http_code, std::string* http_body, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_user_tasks(TaskQueryParams params, std::string* http_body, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_printer_firmware(std::string dev_id, unsigned* http_code, std::string* http_body, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_task_plate_index(std::string task_id, int* plate_index, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_user_info(int* identifier, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_subtask_info(std::string subtask_id, std::string* task_json, unsigned int* http_code, std::string* http_body, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_slice_info(std::string project_id, std::string profile_id, int plate_index, std::string* slice_json, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int query_bind_status(std::vector<std::string> query_list, unsigned int* http_code, std::string* http_body, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int modify_printer_name(std::string dev_id, std::string dev_name, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_camera_url(std::string dev_id, std::function<void(std::string)> callback, const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::shared_ptr<CloudPrinterConnection> get_printer_connection(const std::string& dev_id, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_design_staffpick(int offset, int limit, std::function<void(std::string)> callback, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int start_publish(PublishParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, std::string* out, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_model_publish_url(std::string* url, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_subtask(BBLModelTask* task, OnGetSubTaskFn getsub_fn, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_model_mall_home_url(std::string* url, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_model_mall_detail_url(std::string* url, std::string id, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_my_profile(std::string token, unsigned int* http_code, std::string* http_body, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_my_token(std::string ticket, unsigned int* http_code, std::string* http_body, const std::string& provider = ORCA_CLOUD_PROVIDER);
    // Orca: telemetry only exists on the BBL cloud agent (Orca cloud has no track events).
    int track_enable(bool enable);
    int track_remove_files();
    int track_event(std::string evt_key, std::string content, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int track_header(std::string header, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int track_update_property(std::string name, std::string value, std::string type = "string", const std::string& provider = ORCA_CLOUD_PROVIDER);
    int track_get_property(std::string name, std::string& value, std::string type = "string", const std::string& provider = ORCA_CLOUD_PROVIDER);
    int put_model_mall_rating(int design_id, int score, std::string content, std::vector<std::string> images, unsigned int &http_code, std::string &http_error, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_oss_config(std::string &config, std::string country_code, unsigned int &http_code, std::string &http_error, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int put_rating_picture_oss(std::string &config, std::string &pic_oss_path, std::string model_id, int profile_id, unsigned int &http_code, std::string &http_error, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_model_mall_rating_result(int job_id, std::string &rating_result, unsigned int &http_code, std::string &http_error, const std::string& provider = ORCA_CLOUD_PROVIDER);
    bool get_track_enable() { return enable_track; }
    int get_mw_user_preference(std::function<void(std::string)> callback, const std::string& provider = ORCA_CLOUD_PROVIDER);
    int get_mw_user_4ulist(int seed, int limit, std::function<void(std::string)> callback, const std::string& provider = ORCA_CLOUD_PROVIDER);

    // Printer agent methods
    // Discovery runs on every printer agent that scans the LAN, not only the live one. Each
    // agent reports under its own id, through queue_on_main_fn and its own session, so an
    // event from an agent that has since been stopped is dropped.
    using DiscoveryFn = std::function<void(const std::string& agent_id, std::string payload)>;
    int set_on_discovery_fn(DiscoveryFn fn);
    // Make `candidates` (normally every registered agent) the set that discovers: each agent that
    // scans and is not in `disabled_agent_ids`, plus the live agent, which reports its configured
    // host. Starts the agents that join and stops the ones that leave; the rest keep running.
    // Without `every_agent` (printer agents off) only the live agent discovers: when `live_scan` says
    // its background scan runs, or once a picker has asked. When another agent goes live, the old
    // one's scan is left running with its events dropped, and it reports again once it is live again.
    void sync_discovery(const std::vector<std::shared_ptr<IPrinterAgent>>& candidates,
                        const std::set<std::string>&                       disabled_agent_ids,
                        bool                                               every_agent = true,
                        bool                                               live_scan   = true);
    // Stop every discovering agent except `except_agent_id` and drop its callback.
    void stop_all_discovery(const std::string& except_agent_id = std::string());
    // Count the live agent as discovering even if its scan is disabled, while a picker asks for
    // devices. Takes effect at the next sync_discovery().
    void set_live_discovery_requested(bool requested) { m_live_discovery_requested = requested; }
    // Stop one agent's discovery, for an agent about to be torn down.
    void stop_discovery(const std::string& agent_id);
    bool is_discovering(const std::string& agent_id) const;
    int set_on_printer_connected_fn(OnPrinterConnectedFn fn);
    int set_on_subscribe_failure_fn(GetSubscribeFailureFn fn);
    int set_on_message_fn(OnMessageFn fn);
    int set_on_user_message_fn(OnMessageFn fn);
    int set_on_local_connect_fn(OnLocalConnectedFn fn);
    int set_on_local_message_fn(OnMessageFn fn);
    int set_on_relay_error_fn(OnRelayErrorFn fn);
    int set_server_callback(OnServerErrFn fn);
    int send_message(std::string dev_id, std::string json_str, int qos, int flag);
    bool owns_agent(const std::string& expected_agent_id) const;
    bool supports_command(const std::string& expected_agent_id, const std::string& dev_id, const std::string& command) const;
    bool supports_feature(const std::string& expected_agent_id, const std::string& dev_id, const std::string& feature) const;
    std::string access_code(const std::string& expected_agent_id, const std::string& dev_id) const;
    void clear_access_code(const std::string& expected_agent_id, const std::string& dev_id);
    PrinterStorageActions storage_actions(const std::string& dev_id) const;
    // Optional transport operations, forwarded to the live agent; defaults without one.
    PrinterEndpointPlan plan_endpoint(const PrinterTransportContext& context, PrinterEndpointUse use);
    std::shared_ptr<IPrinterUploadSession> create_upload_session(const PrinterTransportContext& context);
    std::function<bool()> make_internal_upload_probe(const PrinterTransportContext& context);
    bool uses_status_tunnel() const;
    // Seeds the owning printer agent's trusted model identity from a known/discovered model.
    bool set_device_identity(const std::string& expected_agent_id, const std::string& dev_id,
                             const std::string& reported_model);
    int command_ams_refresh_rfid(std::string dev_id, int ams_id, int slot_id, int sequence_id, bool lan_mode);
    int command_get_auto_nozzle_mapping(std::string dev_id, const nlohmann::json& request, int sequence_id, bool lan_mode);
    int command_ams_switch_firmware(std::string dev_id, int firmware_idx, int sequence_id, bool lan_mode, nlohmann::json* out_request = nullptr);
    int command_ack_proceed(std::string dev_id, const nlohmann::json& proceed, bool lan_mode);
    int command_dont_remind_next_time(std::string dev_id, const nlohmann::json& mqtt_guard_json, bool lan_mode);
    bool supports_ams_slot_refresh() const;
    int command_ams_calibrate(std::string dev_id, int ams_id, int sequence_id, bool lan_mode);
    int command_ams_select_tray(std::string dev_id, std::string tray_id, int sequence_id, bool lan_mode);
    int command_start_camera(std::string dev_id);
    int command_xyz_abs(std::string dev_id, int sequence_id, bool lan_mode);
    int command_auto_leveling(std::string dev_id, int sequence_id, bool lan_mode);
    int command_go_home(std::string dev_id, bool is_printing, bool supports_mqtt_homing, int sequence_id, bool lan_mode);
    int command_set_bed(std::string dev_id, int temp, bool supports_mqtt_bed_ctrl, int sequence_id, bool lan_mode);
    int command_set_nozzle(std::string dev_id, int temp, int sequence_id, bool lan_mode);
    int command_axis_control(std::string dev_id, std::string axis, double unit, double input_val, int speed,
                              bool is_core_xy, bool supports_mqtt_axis_control, int sequence_id, bool lan_mode);
    int connect_printer(const PrinterConnectionParams& params);
    int disconnect_printer();
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag);
    std::string default_lan_username() const;
    int check_cert();
    void install_device_cert(std::string dev_id, bool lan_only);
    bool start_discovery(bool start, bool sending);
    int ping_bind(std::string ping_code);
    int bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect);
    int bind(std::string dev_ip, std::string dev_id, std::string dev_model, std::string sec_link, std::string timezone, bool improved, OnUpdateStatusFn update_fn);
    int unbind(std::string dev_id);
    std::string get_user_selected_machine();
    int set_user_selected_machine(std::string dev_id);
    int start_subscribe(std::string module);
    int stop_subscribe(std::string module);
    int add_subscribe(std::vector<std::string> dev_list);
    int del_subscribe(std::vector<std::string> dev_list);
    int start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn);
    int start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn);
    int start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn);
    // The printer agent's IPrinterAgent::stored_file_name(); params.project_name without one.
    std::string stored_file_name(const PrintParams& params) const;
    int start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn);
    int start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn);
    FilamentSyncMode get_filament_sync_mode() const;
    bool requires_upload_check() const;
    bool needs_status_pull_before_ready() const;
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull);
    std::vector<MachineTopology::MaterialUnit> material_units() const;
    CameraStreamMode get_camera_stream_mode() const;
    std::string get_local_camera_stream_url() const;
    bool owns_virtual_camera_stream(const std::string& dev_id, const std::string& service_url) const;
    bool get_camera_orientation(bool& flip_horizontal, bool& flip_vertical, int& rotation) const;
    std::vector<CameraInfo> get_cameras() const;
    int get_selected_camera_index() const;
    bool select_camera(int index);
    std::string to_orca_filament_id(const std::string& printer_filament_id) const;
    std::string from_orca_filament_id(const std::string& orca_filament_id) const;
    int request_bind_ticket(std::string* ticket);
    int get_hms_snapshot(std::string dev_id, std::string file_name, std::function<void(std::string, int)> callback);
    PrinterFileCapabilities file_capabilities(const std::string& dev_id) const;
    PrinterFileConnectionInfo printer_file_connection_info(const std::string& dev_id) const;
    void prepare_printer_file_connection(const std::string& dev_id, bool enabled,
                                         PrinterFileConnectionInfoFn done,
                                         PrinterFileConnectionErrorFn on_failure);
    PrinterFileRetry retry_printer_file_connection(const std::string& dev_id);
    void reset_printer_file_connection(const std::string& dev_id);
    int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset, PrinterFileListFn callback);
    int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& storage,
                           const std::string& path, std::size_t offset, PrinterFileListFn callback);
    int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path, PrinterFileThumbnailFn callback);
    int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                                   const std::string& thumbnail, PrinterFileThumbnailFn callback);
    int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                          PrinterFileChunkFn chunk, PrinterFileReadFn done);
    int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                          std::uint64_t size, PrinterFileChunkFn chunk, PrinterFileReadFn done);
    int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, PrinterFileDeleteFn callback);
    int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                            PrinterFileDeleteFn callback);
    bool supports_files_batch(const std::string& dev_id) const;
    int delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                             PrinterFileDeleteBatchFn callback);
    int delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<PrinterFileIdentifier>& files,
                             PrinterFileDeleteBatchFn callback);
    int get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback);
    int get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                        PrinterFileMetadataBatchFn callback);
    int fetch_printer_model_archive(const std::string& dev_id, const std::string& path,
                                    const std::vector<std::string>& plate_thumbnails,
                                    PrinterFileModelArchiveFn callback);
    int read_project_file(const std::string& dev_id, const std::string& rel_path, PrinterProjectFileFn callback);
    int move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to, PrinterFileChangeFn callback);
    int make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback);
    int remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback);
    // The picture of the running job, whose status names the file `gcode_file` and the plate `plate`. A
    // project's is that of the plate that runs, from the project the job was started from: the picture of the
    // stored file shows the first plate it has G-code for, and the file may have been replaced since.
    int get_running_job_picture(const std::string& dev_id, const std::string& gcode_file, int plate, PrinterFileThumbnailFn callback);

private:
    struct PrinterCallbacks {
        OnPrinterConnectedFn on_printer_connected_fn = nullptr;
        GetSubscribeFailureFn on_subscribe_failure_fn = nullptr;
        OnMessageFn on_message_fn = nullptr;
        OnMessageFn on_user_message_fn = nullptr;
        OnLocalConnectedFn on_local_connect_fn = nullptr;
        OnMessageFn on_local_message_fn = nullptr;
        OnRelayErrorFn on_relay_error_fn = nullptr;
        QueueOnMainFn queue_on_main_fn = nullptr;
        OnServerErrFn on_server_err_fn = nullptr;
    };

    struct DiscoveryEntry {
        std::shared_ptr<IPrinterAgent> agent;
        // Callbacks hold it weakly; replacing or dropping it invalidates everything already queued.
        std::shared_ptr<int> session;
        // Started as the live agent with printer agents off: an agent switch detaches it instead of stopping it.
        bool live_only{false};
    };
    // The scans an agent switch left running with printer agents off, by agent id.
    std::map<std::string, std::weak_ptr<IPrinterAgent>> m_left_running;

    void apply_printer_callbacks(const std::shared_ptr<IPrinterAgent>& printer_agent,
                                 const PrinterCallbacks& callbacks);
    void apply_discovery_callback(const std::string& agent_id, DiscoveryEntry& entry);
    static void stop_left_running(const std::weak_ptr<IPrinterAgent>& agent);
    void stop_discovery_entry(DiscoveryEntry& entry);
    std::map<std::string, DiscoveryEntry> m_discovery;
    DiscoveryFn m_discovery_fn;
    bool m_live_discovery_requested = false;
    PrinterCallbacks m_printer_callbacks;
    bool enable_track = false;

    // Sub-agent composition
    // We support dynamic switching of printer agents (e.g. for different printer types), but the cloud agent is fixed at construction since
    // it's tied to the user's cloud account OrcaCloudServiceAgent is designed to be the primary cloud agent, but we support the possibility
    // of adding third-party cloud agents (e.g. BBLCloudServiceAgent) and delegating calls to them as needed
    std::map<std::string, std::shared_ptr<ICloudServiceAgent>> m_cloud_agents;
    std::shared_ptr<IPrinterAgent> m_printer_agent;
    std::string m_printer_agent_id;
    PrinterAgentResolver m_printer_agent_resolver;
    std::function<void()> m_on_printer_agent_changed;
    std::atomic<std::uint64_t> m_user_machine_list_generation{0};
};

}

#endif
