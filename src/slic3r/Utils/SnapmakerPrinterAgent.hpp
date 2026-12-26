#pragma once

#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace Slic3r {

class PresetCollection;

class SnapmakerPrinterAgent final : public MoonrakerPrinterAgent
{
public:
    explicit SnapmakerPrinterAgent(std::string log_dir);
    ~SnapmakerPrinterAgent() override { shutdown(); }

    // Public so the tests can check the trays parse_filament_status() returns.
    using MoonrakerPrinterAgent::AmsTrayData;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    int command_start_camera(std::string dev_id) override;
    CameraStreamMode get_camera_stream_mode() const override { return CameraStreamMode::http_snapshot; }
    std::string get_camera_url() const override;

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

    // Combine filament_type + filament_sub_type into a unified type string
    static std::string combine_filament_type(const std::string& type, const std::string& sub_type);

    void start_camera_monitor();
    void on_status_loop_tick(const std::string& dev_id) override;

    std::atomic<int64_t> m_camera_last_fire_ms{0};
};

} // namespace Slic3r
