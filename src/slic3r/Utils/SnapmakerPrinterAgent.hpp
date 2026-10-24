#pragma once

#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "PrintHost.hpp"
#include "bambu_networking.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace Slic3r {

class PresetCollection;

// Snapmaker's SDCARD_PRINT_FILE_WITH_PARAMETERS start macro, as the touchscreen issues it. Both the
// agent and print-host send paths render it here so they cannot drift apart.
namespace SnapmakerProtocol {
// MAP_TABLE wire format: "[[0, 2], [1, 1], ...]", 0-based (filament, tool) pairs over all filaments.
std::string render_map_table(const std::vector<int>& filament_map_1based);

// filename may be PRINT_HOST_UPLOADED_FILENAME_PLACEHOLDER when the stored name is not known yet.
// Always sends BED_LEVEL: the firmware reads an absent parameter as off.
std::string build_start_script(const std::string& filename, const std::vector<int>& filament_map_1based);

// Every parameter a touchscreen start sends. NOZZLE_TEMP/FILAMENT_*/USED_* are per logical filament;
// NOZZLE_DIAMETER_LIST/FLOW_CALIBRATE_EXTRUDERS/END_UNLOAD_FILAMENT are per physical tool.
std::string build_start_script(const std::string& filename, const DevicePrintJobInfo& job);

// CARD_UID as a 16-hex-digit tag id. The U1 sends an array of tag bytes for a tagged spool and the
// number 0 otherwise; returns "" when there is no tag or the shape is unknown.
std::string card_uid_hex(const nlohmann::json& nfc_slot);
} // namespace SnapmakerProtocol

class SnapmakerPrinterAgent final : public MoonrakerPrinterAgent
{
public:
    explicit SnapmakerPrinterAgent(std::string log_dir);
    ~SnapmakerPrinterAgent() override = default;

    // Public so the tests can check the trays parse_filament_status() returns.
    using MoonrakerPrinterAgent::AmsTrayData;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;

    // Pick the filament_id of the closest visible base preset for a spool's vendor, type, sub type
    // and colour. Static so the matcher can be exercised without a printer.
    static std::string find_closest_color_preset_by_vendor_and_type(const PresetCollection& filaments,
                                                                    const std::string&      vendor_name,
                                                                    const std::string&      filament_type,
                                                                    const std::string&      sub_type,
                                                                    const std::string&      color_rgba);

    // Turn the `result.status` object of a print_task_config + filament_detect query into one tray
    // per toolhead. Presets are matched against `filaments` when given. Returns false when the
    // status has no usable print_task_config.
    static bool parse_filament_status(const nlohmann::json&     status,
                                      const PresetCollection*   filaments,
                                      std::vector<AmsTrayData>& trays);

    bool supports_filament_push() const override { return true; }
    bool push_filament_info(std::string dev_id, const FilamentSlotInfo& info) override;

    // The mapping is stashed and delivered on the print-start call.
    bool supports_print_time_mapping() const override { return true; }
    bool send_filament_mapping(const std::string& dev_id, const std::vector<int>& tool_to_slot) override;

    // Combine filament_type + filament_sub_type into a unified type string
    static std::string combine_filament_type(const std::string& type, const std::string& sub_type);

    // Records that the Device tab is showing the camera, which keeps the stock firmware's picture current
    std::string get_camera_url() const override;

    // The stock firmware's camera picture, which it renews only while asked to
    static constexpr const char* STOCK_CAMERA_PATH = "/server/files/camera/monitor.jpg";
    // The uid the stock camera is remembered by in the camera picker
    static constexpr const char* STOCK_CAMERA_UID = "snapmaker-stock-camera";
    // The Klipper LED the Device tab switches as the chamber light
    static constexpr const char* CHAMBER_LIGHT = "led cavity_led";
    // `listed` (the webcams Moonraker lists, such as the Extended firmware's USB cameras), or the stock firmware's
    // camera picture at `stock_url` when it lists none. Static so the choice can be checked without a printer.
    static std::vector<CameraInfo> with_stock_camera(std::vector<CameraInfo> listed, const std::string& stock_url);
    // Whether camera.start_monitor is due: the Device tab showed the camera within the last 10 s and the last request
    // is at least 50 s old. Static so the schedule can be checked without a printer.
    static bool camera_request_due(std::chrono::steady_clock::time_point now,
                                   std::chrono::steady_clock::time_point last_watched,
                                   std::chrono::steady_clock::time_point last_request);

protected:
    std::string                 chamber_light() const override { return CHAMBER_LIGHT; }
    std::string                 chamber_sensor() const override { return "temperature_sensor cavity"; }
    std::set<std::string>       filament_objects() const override { return {"print_task_config", "filament_detect"}; }
    std::vector<CameraInfo>     fetch_cameras(const std::string& base_url, const std::string& api_key,
                                              const std::function<bool()>& cancelled) const override;
    std::vector<nlohmann::json> take_ws_requests() override;
    void                        refresh_filament_info(const nlohmann::json& lane_data) override;
    void                        on_status_stream_connected() override;

    // Starts the print with the stashed filament map, if one was sent
    bool print_uploaded_file(const PrintParams& params, const std::string& filename) override;

private:
    // Shows the trays of a print_task_config + filament_detect status; false when it has no usable print_task_config
    bool apply_filament_status(const nlohmann::json& status);

    mutable std::atomic<std::chrono::steady_clock::rep> m_camera_watched{0};
    std::chrono::steady_clock::time_point               m_camera_requested{}; // the status stream's thread only

    // Cleared by print_uploaded_file() so a stale mapping cannot leak into a later job.
    std::vector<int> m_pending_filament_map;
};

} // namespace Slic3r
