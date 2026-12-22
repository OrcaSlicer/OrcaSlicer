#include "SnapmakerPrinterAgent.hpp"
#include "Http.hpp"
#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"

#include "libslic3r/Preset.hpp"
#include "nlohmann/json.hpp"
#include <boost/log/trivial.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

constexpr const char* SNAPMAKER_AGENT_VERSION = "0.0.1";
constexpr int64_t     CAMERA_REFRESH_INTERVAL_MS = 300'000;

template<typename T>
T safe_at(const std::vector<T>& vec, int index, const T& fallback)
{
    return (index >= 0 && index < static_cast<int>(vec.size())) ? vec[index] : fallback;
}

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

bool SnapmakerPrinterAgent::parse_filament_status(const nlohmann::json&     status,
                                                  const PresetCollection*   filaments,
                                                  std::vector<AmsTrayData>& trays)
{
    trays.clear();
    if (!status.is_object() || !status.contains("print_task_config") || !status["print_task_config"].is_object()) {
        BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::parse_filament_status: Missing print_task_config in response";
        return false;
    }

    // value() throws when a field holds the wrong type; a printer that reports one must not
    // abort the sync with an exception.
    try {
        const auto& ptc = status["print_task_config"];

        // Read parallel arrays from print_task_config
        auto filament_exist    = ptc.value("filament_exist", std::vector<bool>{});
        auto filament_type     = ptc.value("filament_type", std::vector<std::string>{});
        auto filament_sub_type = ptc.value("filament_sub_type", std::vector<std::string>{});
        auto filament_color    = ptc.value("filament_color_rgba", std::vector<std::string>{});
        auto filament_vendor   = ptc.value("filament_vendor", std::vector<std::string>{});

        const int slot_count = static_cast<int>(filament_exist.size());
        if (slot_count == 0) {
            BOOST_LOG_TRIVIAL(info) << "SnapmakerPrinterAgent::parse_filament_status: No filament slots reported";
            return false;
        }

        // Read NFC filament_detect data for temperature info (optional)
        nlohmann::json nfc_info;
        if (status.contains("filament_detect") && status["filament_detect"].is_object() &&
            status["filament_detect"].contains("info")) {
            nfc_info = status["filament_detect"]["info"];
        }

        // Every colour of a multi-colour spool (optional), per head, e.g.
        // {"nums": 2, "alpha": 255, "mode": 0, "colors": ["FF0000", "0000FF"]}
        const nlohmann::json color_multi = ptc.value("filament_color_multi", nlohmann::json::array());

        static const std::string empty_str;
        static const std::string default_color = "FFFFFFFF";

        trays.reserve(slot_count);

        for (int i = 0; i < slot_count; ++i) {
            AmsTrayData tray;
            tray.slot_index   = i;
            tray.has_filament = filament_exist[i];

            if (!tray.has_filament) {
                trays.emplace_back(std::move(tray));
                continue;
            }

            tray.tray_color = safe_at(filament_color, i, empty_str);
            if (tray.tray_color.empty())
                tray.tray_color = default_color;

            // A loaded head that reports NONE or no type names no preset, so build_ams_payload marks it
            // as a placeholder and the sync keeps the project filament in that position.
            const std::string raw_type = safe_at(filament_type, i, empty_str);
            const std::string upper    = trim_and_upper(raw_type);
            if (upper.empty() || upper == "NONE") {
                trays.emplace_back(std::move(tray));
                continue;
            }

            const std::string raw_sub_type = safe_at(filament_sub_type, i, empty_str);
            tray.tray_type = combine_filament_type(raw_type, raw_sub_type);

            if (color_multi.is_array() && i < static_cast<int>(color_multi.size()) && color_multi[i].is_object()) {
                // The colors are optional: a malformed record leaves this slot with its single
                // color rather than failing the whole sync.
                try {
                    const auto& multi = color_multi[i];
                    if (multi.contains("colors") && multi["colors"].is_array()) {
                        const auto& colors = multi["colors"];
                        // Use no more colors than the record says it holds
                        size_t count = colors.size();
                        if (multi.contains("nums") && multi["nums"].is_number_integer())
                            count = std::min(count, static_cast<size_t>(std::max(multi["nums"].get<int>(), 0)));

                        // RRGGBB colors with one alpha for the spool
                        const int alpha = multi.contains("alpha") && multi["alpha"].is_number() ?
                                              static_cast<int>(std::clamp(multi["alpha"].get<double>(), 0.0, 255.0)) :
                                              255;
                        char alpha_hex[3];
                        std::snprintf(alpha_hex, sizeof(alpha_hex), "%02X", static_cast<unsigned>(alpha));

                        std::vector<std::string> tray_colors;
                        for (size_t c = 0; c < count; ++c) {
                            if (!colors[c].is_string())
                                continue;
                            std::string value = colors[c].get<std::string>();
                            tray_colors.push_back(value.size() == 6 ? value + alpha_hex : value);
                        }
                        if (tray_colors.size() > 1) {
                            tray.tray_colors = std::move(tray_colors);
                            // Mode 0 = co-extruded (segments), other modes = gradient
                            tray.colors_gradient = safe_json_int(multi, "mode") != 0;
                        }
                    }
                } catch (const nlohmann::json::exception& e) {
                    tray.tray_colors.clear();
                    tray.colors_gradient = false;
                    BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::parse_filament_status: Ignoring malformed "
                                                  "filament_color_multi for slot " << i << ": " << e.what();
                }
            }

            // Try to find a matching preset for this filament based on vendor, type and color.
            // If not found, default to traditional search by type only or generic type mapping.
            if (filaments) {
                std::string vendor   = safe_at(filament_vendor, i, empty_str);
                std::string sub_type = raw_sub_type;
                if (trim_and_upper(sub_type) == "NONE")
                    sub_type.clear();
                std::string filament_id = find_closest_color_preset_by_vendor_and_type(*filaments, vendor, tray.tray_type,
                                                                                       sub_type, tray.tray_color);

                if (!filament_id.empty()) {
                    tray.tray_info_idx = filament_id;
                    BOOST_LOG_TRIVIAL(warning) << "Filament sync: Found profile for slot " << i << ": "
                                               << filament_id;
                } else {
                    tray.tray_info_idx = filaments->filament_id_by_type(tray.tray_type);
                    if (tray.tray_info_idx.empty())
                        tray.tray_info_idx = map_filament_type_to_generic_id(tray.tray_type);
                }
            } else {
                tray.tray_info_idx = map_filament_type_to_generic_id(tray.tray_type);
            }

            // Extract NFC temperature data if available
            if (nfc_info.is_array() && i < static_cast<int>(nfc_info.size()) && nfc_info[i].is_object()) {
                auto& nfc_slot = nfc_info[i];
                tray.bed_temp  = safe_json_int(nfc_slot, "BED_TEMP");
                // build_ams_payload publishes this as `nozzle_temp_max`, and FIRST_LAYER_TEMP is 0 for external tags.
                tray.nozzle_temp = safe_json_int(nfc_slot, "HOTEND_MAX_TEMP");
            }

            trays.emplace_back(std::move(tray));
        }
        return true;
    } catch (const nlohmann::json::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::parse_filament_status: Malformed print_task_config: " << e.what();
        trays.clear();
        return false;
    }
}

} // namespace Slic3r
