#ifndef __BBL_PRINTER_AGENT_HPP__
#define __BBL_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "bambu_networking.hpp"
#include <functional>
#include <optional>
#include <string>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>
#include <vector>

namespace Slic3r { class ICloudServiceAgent; class AppConfig; }

namespace Slic3r {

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

    // Rewrite every string under "tray_info_idx", "filament_id" or "filamentId", at any depth,
    // in a JSON document (an MQTT payload or PrintParams::ams_mapping_info). Text that does not
    // parse, or contains none of the keys, is returned unchanged.
    // Taken by value: most outbound traffic carries no filament id and is moved straight back out.
    static std::string to_orca_payload(std::string json_text);
    static std::string from_orca_payload(std::string json_text);

    // Wraps a message callback the way the plug-in's messages reach the app: every message passes
    // through the agent's inbound translation before `fn` sees it. A null fn is a deregistration
    // (GUI_App.cpp's shutdown and NetworkAgent::apply_printer_callbacks clear callbacks with {}) and
    // stays null rather than becoming a live wrapper around an empty target.
    static OnMessageFn wrap_inbound(OnMessageFn fn);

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
    int publish(const std::string& dev_id, const nlohmann::json& j, bool lan_mode);

    struct BblErrorLookupState;
    std::unique_ptr<BblErrorLookupState> m_error_lookup;
};

} // namespace Slic3r

#endif // __BBL_PRINTER_AGENT_HPP__
