#pragma once

#include "FilamentSync.hpp"
#include "IPrinterAgent.hpp"
#include "bambu_networking.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;
class ICloudServiceAgent;
class MachineObject;
class Preset;
class PresetBundle;
class PresetCollection;

// Reads the CANVAS filament slots of an Elegoo Centauri Carbon 2 on demand, over LAN, read-only.
class ElegooCC2PrinterAgent final : public IPrinterAgent
{
public:
    enum class Error {
        None,
        Unauthorized,
        HttpError,
        BadSystemInfo,
        NotCC2,
        ConnectFailed,
        Timeout,
        MqttRejected,
        SubscribeRejected,
        RegisterRejected,
        TooManyClients,
        BadResponse,
        NoCanvas,
        NoTarget,  // No CC2 preset, machine or application state to read for
        Exception, // Something threw during the read
    };

    struct SystemInfo
    {
        std::string sn;
        std::string machine_model;
    };

    struct CanvasTray
    {
        int status = 0;
        std::string brand;
        std::string name;
        std::string type;
        std::string color;
        int max_nozzle_temp = 0;
    };

    using CanvasUnit = std::array<CanvasTray, 4>;

    static Error parse_system_info(unsigned http_status, const std::string& body, SystemInfo& out);
    static Error parse_canvas_info(const nlohmann::json& result, std::vector<CanvasUnit>& out);
    static std::vector<std::array<FilamentSync::AmsSlot, 4>> to_ams_slots(const std::vector<CanvasUnit>& units,
                                                                          const PresetCollection& filaments);

    struct Target
    {
        std::string dev_id;
        std::string host;
        std::string http_port;
        std::string token;
    };

    // The vendor model id of the printer preset, or nullopt when the preset has no printer_model to look up.
    static std::optional<std::string> printer_model_id(Preset& printer, PresetBundle* preset_bundle);
    // The printer the preset points at, when it is a CC2 preset whose host is the device dev_id names.
    static std::optional<Target> resolve_target(const DynamicPrintConfig& printer_cfg,
                                                const std::string& model_id,
                                                const std::string& dev_id);
    // Registers client_id with the printer and reads its CANVAS state (method 2005) before the deadline. Without a
    // connected CANVAS it also reads the external spool (method 1061); spool_result stays null when that read fails.
    static Error query_canvas(const std::string& host,
                              const std::string& mqtt_port,
                              const std::string& sn,
                              const std::string& token,
                              const std::string& client_id,
                              std::chrono::steady_clock::time_point deadline,
                              nlohmann::json& canvas_result,
                              nlohmann::json& spool_result);
    // The filament set on the external spool in an answer to 1061; nullopt when it names no type and colour.
    static std::optional<CanvasTray> parse_external_spool(const nlohmann::json& result);
    // Publishes the CANVAS answer into the machine. A printer with no CANVAS unit connected answered too, with an empty
    // list, and then its external spool fills the Ext tray.
    static Error apply_canvas_result(MachineObject& obj,
                                     const nlohmann::json& canvas_result,
                                     const nlohmann::json& spool_result,
                                     const PresetCollection& filaments);
    // Sets the Ext tray to the external spool, or to the machine's empty default without one.
    static void apply_external_spool(MachineObject& obj, const std::optional<CanvasTray>& spool, const PresetCollection& filaments);
    // Publishes a complete CANVAS read into the machine.
    static void apply_snapshot(MachineObject& obj, const std::vector<std::array<FilamentSync::AmsSlot, 4>>& slots);
    static void mark_snapshot_ready(MachineObject& obj);
    // Leaves the trays alone; only the readiness of the snapshot is withdrawn.
    static void mark_snapshot_failed(MachineObject& obj);

    explicit ElegooCC2PrinterAgent(std::string log_dir);

    static AgentInfo get_agent_info_static();
    AgentInfo get_agent_info() override { return get_agent_info_static(); }
    // The MQTT client id for an installation: "orca" and the first six hex digits of install_id, so a
    // restarted Orca reuses its registration on the printer instead of taking one of its four slots.
    // Random when install_id has fewer than six hex digits.
    static std::string client_id_for(const std::string& install_id);

    void set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud) override;
    int send_message(std::string dev_id, std::string json_str, int qos, int flag) override;
    int connect_printer(const PrinterConnectionParams& params) override;
    int disconnect_printer() override;
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override;
    bool start_discovery(bool start, bool sending) override;
    int bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect) override;
    int set_server_callback(OnServerErrFn fn) override;
    std::string get_user_selected_machine() override;
    int set_user_selected_machine(std::string dev_id) override;
    int start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;
    int start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;
    int set_on_ssdp_msg_fn(OnMsgArrivedFn fn) override;
    int set_on_printer_connected_fn(OnPrinterConnectedFn fn) override;
    int set_on_subscribe_failure_fn(GetSubscribeFailureFn fn) override;
    int set_on_message_fn(OnMessageFn fn) override;
    int set_on_user_message_fn(OnMessageFn fn) override;
    int set_on_local_connect_fn(OnLocalConnectedFn fn) override;
    int set_on_local_message_fn(OnMessageFn fn) override;
    int set_queue_on_main_fn(QueueOnMainFn fn) override;

    FilamentSyncMode get_filament_sync_mode() const override { return FilamentSyncMode::pull; }
    // Runs on the GUI thread and returns within about three seconds.
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;
    // The ElegooLink panel, the same page the Device tab shows without printer agents.
    std::string get_printer_web_url(const std::string& dev_id) const override;

private:
    std::mutex m_mutex;
    std::string m_selected_machine;
};

} // namespace Slic3r
