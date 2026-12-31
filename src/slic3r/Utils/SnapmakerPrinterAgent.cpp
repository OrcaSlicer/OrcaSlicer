#include "SnapmakerPrinterAgent.hpp"
#include "AgentResult.hpp"
#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "NetworkTypes.hpp"

#include "libslic3r/Preset.hpp"
#include "nlohmann/json.hpp"
#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

constexpr const char* SNAPMAKER_AGENT_VERSION = "0.0.1";

template<typename T>
T safe_at(const std::vector<T>& vec, int index, const T& fallback)
{
    return (index >= 0 && index < static_cast<int>(vec.size())) ? vec[index] : fallback;
}

} // anonymous namespace

SnapmakerPrinterAgent::SnapmakerPrinterAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir)) {}

AgentResult SnapmakerPrinterAgent::command_start_camera(std::string dev_id)
{
    (void) dev_id;
    // The Device tab opened the camera: keep the stock picture current while it is shown
    m_camera_watched = std::chrono::steady_clock::now().time_since_epoch().count();
    return {};
}

AgentInfo SnapmakerPrinterAgent::get_agent_info_static()
{
    return AgentInfo{SNAPMAKER_PRINTER_AGENT_ID, "Snapmaker", SNAPMAKER_AGENT_VERSION, "Snapmaker printer agent"};
}

std::vector<CameraInfo> SnapmakerPrinterAgent::fetch_cameras(const std::string&           base_url,
                                                             const std::string&           api_key,
                                                             const std::function<bool()>& cancelled) const
{
    return with_stock_camera(MoonrakerPrinterAgent::fetch_cameras(base_url, api_key, cancelled), join_url(base_url, STOCK_CAMERA_PATH));
}

std::vector<CameraInfo> SnapmakerPrinterAgent::with_stock_camera(std::vector<CameraInfo> listed, const std::string& stock_url)
{
    if (listed.empty()) {
        listed.push_back({"Camera", STOCK_CAMERA_UID, CameraStreamMode::http_snapshot, stock_url, {}});
    }
    return listed;
}

std::string SnapmakerPrinterAgent::get_camera_url() const
{
    // The Device tab asks for the URL on every update while it shows the printer
    m_camera_watched = std::chrono::steady_clock::now().time_since_epoch().count();
    return MoonrakerPrinterAgent::get_camera_url();
}

bool SnapmakerPrinterAgent::camera_request_due(std::chrono::steady_clock::time_point now,
                                               std::chrono::steady_clock::time_point last_watched,
                                               std::chrono::steady_clock::time_point last_request)
{
    // The firmware stops renewing the picture about a minute after the last request
    constexpr std::chrono::seconds watching{10};
    constexpr std::chrono::seconds keepalive{50};
    return now - last_watched <= watching && (last_request == std::chrono::steady_clock::time_point{} || now - last_request >= keepalive);
}

std::vector<nlohmann::json> SnapmakerPrinterAgent::take_ws_requests()
{
    if (get_camera_stream_mode() != CameraStreamMode::http_snapshot ||
        !boost::algorithm::ends_with(MoonrakerPrinterAgent::get_camera_url(), STOCK_CAMERA_PATH)) {
        return {};
    }
    const auto now     = std::chrono::steady_clock::now();
    const auto watched = std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(m_camera_watched.load()));
    if (!camera_request_due(now, watched, m_camera_requested)) {
        return {};
    }
    m_camera_requested = now;
    // Registered for websocket clients only, not over HTTP
    return {{{"method", "camera.start_monitor"}, {"params", {{"domain", "lan"}, {"interval", 0}}}}};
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

void SnapmakerPrinterAgent::on_status_stream_connected()
{
    // A restarted printer, or another U1 on the same agent, has not been asked for the camera picture yet
    m_camera_requested = {};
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
            tray.extruder_id  = i;
            tray.has_filament = filament_exist[i];

            if (!tray.has_filament) {
                trays.emplace_back(std::move(tray));
                continue;
            }

            tray.tray_color = safe_at(filament_color, i, empty_str);
            if (tray.tray_color.empty())
                tray.tray_color = default_color;

            // A loaded head that reports NONE or no type names neither a material nor a preset, so the sync
            // keeps the project filament in that position.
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
                // Reported as `nozzle_temp_max`, and FIRST_LAYER_TEMP is 0 for external tags.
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
