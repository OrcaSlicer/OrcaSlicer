#include "SnapmakerPrinterAgent.hpp"
#include "Http.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"

#include "nlohmann/json.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

namespace Slic3r {

namespace {

constexpr const char* SNAPMAKER_AGENT_VERSION = "0.0.1";
constexpr int64_t     CAMERA_REFRESH_INTERVAL_MS = 300'000;

int64_t now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // anonymous namespace

SnapmakerPrinterAgent::SnapmakerPrinterAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir)) {}

void SnapmakerPrinterAgent::start_camera_monitor()
{
    enqueue_command([this] {
        send_ws_rpc("camera.start_monitor",
                    {{"domain", "lan"}, {"interval", 0}, {"expect_pw", false}});
    });
    m_camera_last_fire_ms.store(now_ms());
}

void SnapmakerPrinterAgent::on_status_loop_tick(const std::string& dev_id)
{
    (void) dev_id;
    const int64_t last = m_camera_last_fire_ms.load();
    if (last == 0 || now_ms() - last >= CAMERA_REFRESH_INTERVAL_MS) {
        start_camera_monitor();
    }
}

int SnapmakerPrinterAgent::command_start_camera(std::string dev_id)
{
    (void) dev_id;
    start_camera_monitor();
    return BAMBU_NETWORK_SUCCESS;
}

AgentInfo SnapmakerPrinterAgent::get_agent_info_static()
{
    return AgentInfo{SNAPMAKER_PRINTER_AGENT_ID, "Snapmaker", SNAPMAKER_AGENT_VERSION, "Snapmaker printer agent"};
}

std::string SnapmakerPrinterAgent::find_closest_color_preset_by_vendor_and_type(
    const PresetCollection& filaments, const std::string& vendor_name, const std::string& filament_type,
    const std::string& sub_type, const std::string& color_rgba)
{
    return MoonrakerPrinterAgent::find_closest_color_preset_by_vendor_and_type(filaments, vendor_name, filament_type, sub_type,
                                                                              color_rgba);
}

std::string SnapmakerPrinterAgent::combine_filament_type(const std::string& type, const std::string& sub_type)
{
    return MoonrakerPrinterAgent::combine_filament_type(type, sub_type);
}

std::string SnapmakerPrinterAgent::get_camera_url() const
{
    return join_url(get_connection_settings().base_url, "/server/files/camera/monitor.jpg");
}

} // namespace Slic3r
