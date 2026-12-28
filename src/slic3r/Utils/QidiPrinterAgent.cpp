#include "QidiPrinterAgent.hpp"
#include "Http.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"

#include "nlohmann/json.hpp"
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <algorithm>
#include <cctype>
#include "libslic3r/Preset.hpp"
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// Check whether any visible, compatible base preset in the collection has the given filament_id.
bool has_visible_base_preset(const PresetCollection& filaments, const std::string& filament_id)
{
    for (const auto& p : filaments.get_presets()) {
        if (p.is_visible && p.is_compatible
            && filaments.get_preset_base(p) == &p
            && p.filament_id == filament_id)
            return true;
    }
    return false;
}

// Find the filament_id of the visible, compatible base preset with the slot's filament name and type, or "" if none.
std::string find_filament_id_by_name(const PresetCollection& filaments, const std::string& filament_name, const std::string& filament_type)
{
    // Numeric-slot firmware reports no name, so nothing can match
    if (filament_name.empty())
        return "";
    for (const auto& p : filaments.get_presets()) {
        if (p.is_visible && p.is_compatible
            && filaments.get_preset_base(p) == &p
            && !p.filament_id.empty()
            && QidiPrinterAgent::preset_matches_slot(p.name, p.config.opt_string("filament_type", 0u), filament_name, filament_type))
            return p.filament_id;
    }
    return "";
}

} // anonymous namespace

const std::string QidiPrinterAgent_VERSION = "0.0.1";

QidiPrinterAgent::QidiPrinterAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir))
{
}

AgentInfo QidiPrinterAgent::get_agent_info_static()
{
    return AgentInfo{QIDI_PRINTER_AGENT_ID, "Qidi", QidiPrinterAgent_VERSION, "Qidi printer agent"};
}

bool QidiPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode /*sync_mode*/)
{
    std::string error;

    // 1. Fetch device info and infer series_id
    std::string series_id;
    {
        MoonrakerDeviceInfo info;
        if (fetch_device_info(device_info.base_url, device_info.api_key, info, error, {})) {
            series_id   = infer_series_id(info.model_id, info.dev_name);
            m_timelapse = info.components.count("timelapse") != 0;
        }
    }
    {
        std::set<std::string> objects;
        if (fetch_object_list(device_info.base_url, device_info.api_key, objects, error, {})) {
            // Klipper keeps config section names as written, so match them case-insensitively
            const auto has_object = [&objects](const std::string& name) {
                return std::any_of(objects.begin(), objects.end(), [&name](const std::string& object) { return boost::iequals(object, name); });
            };
            m_polar_cooler    = has_object("output_pin polar_cooler");
            m_leveling_macros = has_object("gcode_macro G31") && has_object("gcode_macro G32");
        } else {
            BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch object list: " << error;
        }
    }
    if (series_id.empty()) {
        // Fall back to the configured Orca model if Moonraker doesn't expose a usable identifier.
        series_id = infer_series_id(device_info.model_id, device_info.model_name);
    }

    // 2. Fetch filament dictionary
    QidiFilamentDict dict;
    if (!fetch_filament_dict(device_info.base_url, device_info.api_key, dict, error)) {
        BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch filament dict: " << error;
    }

    // 3. Fetch slot info and build AmsTrayData directly
    std::vector<AmsTrayData>   trays;
    std::optional<AmsTrayData> external_spool;
    int                        box_count = 0;
    bool                       slots_ok  = false;
    try {
        slots_ok = fetch_slot_info(device_info.base_url, device_info.api_key, dict, series_id, trays, external_spool, box_count, error);
    } catch (const nlohmann::json::exception& e) {
        // A slot value of an unexpected type fails the sync instead of escaping to the UI
        error = e.what();
    }
    if (!slots_ok) {
        BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch slot info: " << error;
        return false;
    }

    // 4. Build the AMS payload. A Qidi Box is a four-slot box, so it uses the AMS view like the CFS.
    build_ams_payload(box_count, box_count * 4 - 1, trays, external_spool ? &*external_spool : nullptr, DevAmsType::AMS);
    return true;
}

std::string QidiPrinterAgent::build_tool_slot_script(const std::string& ams_mapping, const std::string& ams_mapping2)
{
    // The firmware has value_t0 to value_t15 and slots 0 to 15
    constexpr int slot_count = 16;

    // One entry per filament: its Box slot index, negative when no slot was chosen.
    // The print dialog writes -1 for the external spool too, so ams_mapping2 tells it apart:
    // {"ams_id": 255 or 254, "slot_id": 0} is the external spool, {"ams_id": 255, "slot_id": 255} no choice
    const auto mapping  = nlohmann::json::parse(ams_mapping, nullptr, false);
    const auto mapping2 = nlohmann::json::parse(ams_mapping2, nullptr, false);
    if (!mapping.is_array()) {
        return {};
    }
    auto is_external_spool = [&](int filament) {
        if (!mapping2.is_array() || filament >= int(mapping2.size()) || !mapping2[filament].is_object()) {
            return false;
        }
        const auto ams_id  = mapping2[filament].value("ams_id", nlohmann::json());
        const auto slot_id = mapping2[filament].value("slot_id", nlohmann::json());
        return ams_id.is_number_integer() && devPrinterUtil::IsVirtualSlot(ams_id.get<int>()) && slot_id == 0;
    };

    std::string slot_lines;
    bool        uses_external_spool = false;
    for (int filament = 0; filament < int(mapping.size()) && filament < slot_count; ++filament) {
        if (!mapping[filament].is_number_integer()) {
            continue;
        }
        const int slot = mapping[filament].get<int>();
        if (slot < 0 || slot >= slot_count) {
            // Calibration prints keep the external spool's tray id (254 or 255) in ams_mapping
            uses_external_spool = uses_external_spool || devPrinterUtil::IsVirtualSlot(slot) || is_external_spool(filament);
            continue;
        }
        if (!slot_lines.empty()) {
            slot_lines += '\n';
        }
        // SAVE_VARIABLE reads VALUE as a Python literal, so the slot name keeps its own quotes
        slot_lines += "SAVE_VARIABLE VARIABLE=value_t" + std::to_string(filament) + " VALUE=\"'slot" + std::to_string(slot) + "'\"";
    }
    if (slot_lines.empty() && !uses_external_spool) {
        return {};
    }

    // enable_box is the printer's Use QIDI Box setting. Print start and the T<n> macros read it, and it lasts across prints.
    // As on QIDI's touchscreen, any filament on the external spool turns the Box off; the slots picked for the others are still saved.
    // A printer without a Box offers only the external spool, so it never turns the Box on
    std::string script = std::string("SAVE_VARIABLE VARIABLE=enable_box VALUE=") + (uses_external_spool ? "0" : "1");
    if (!slot_lines.empty()) {
        script += '\n' + slot_lines;
    }
    return script;
}

std::string QidiPrinterAgent::build_print_script(const PrintParams& params, bool has_leveling_macros, bool has_polar_cooler)
{
    std::vector<std::string> lines;
    if (std::string slots = build_tool_slot_script(params.ams_mapping, params.ams_mapping2); !slots.empty())
        lines.push_back(std::move(slots));

    // G31 and G32 choose whether the firmware's G29 builds a new mesh; PRINT_END resets the choice, so it is sent every print
    if (has_leveling_macros)
        lines.push_back(params.task_bed_leveling ? "G31" : "G32");

    // PRINT_START runs the cooler from this saved variable, so it is cleared when the dialog did not offer the cooler
    if (has_polar_cooler) {
        const auto extra = nlohmann::json::parse(params.extra_options, nullptr, false);
        const bool on    = extra.is_object() && extra.contains("polar_cooler") && extra["polar_cooler"] == true;
        lines.push_back(std::string("SAVE_VARIABLE VARIABLE=enable_polar_cooler VALUE=") + (on ? "1" : "0"));
    }

    return boost::algorithm::join(lines, "\n");
}

bool QidiPrinterAgent::is_ready_to_print(const std::string& print_state)
{
    // Klipper keeps the last print's end state until the next print starts
    return print_state == "standby" || print_state == "complete" || print_state == "cancelled" || print_state == "error";
}

int QidiPrinterAgent::connect_printer(const PrinterConnectionParams& params)
{
    // One agent serves every Qidi printer, so the previous printer's capabilities must not carry over
    m_polar_cooler_enabled = false;
    m_polar_cooler         = false;
    m_leveling_macros      = false;
    m_timelapse            = false;
    return MoonrakerPrinterAgent::connect_printer(params);
}

int QidiPrinterAgent::start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    // The script sent before print start would change a print that is already running
    nlohmann::json status;
    std::string    error;
    std::string    message;
    if (!query_printer_status(device_info.base_url, device_info.api_key, status, error, cancel_fn)) {
        if (cancel_fn && cancel_fn())
            return BAMBU_NETWORK_ERR_CANCELED;
        message = (boost::format(_u8L("Failed to read the printer state: %1%")) % error).str();
    } else {
        const std::string state = status.contains("print_stats") && status["print_stats"].is_object() ?
                                      status["print_stats"].value("state", "") :
                                      "";
        if (state.empty())
            message = _u8L("The printer is not ready. Check that Klipper is running.");
        else if (!is_ready_to_print(state))
            // TRN %1% is Klipper's print state, such as "printing" or "paused"
            message = (boost::format(_u8L("The printer is busy (%1%).")) % state).str();
    }
    if (!message.empty()) {
        BOOST_LOG_TRIVIAL(error) << "QidiPrinterAgent::start_local_print: " << message;
        if (update_fn)
            update_fn(PrintingStageERROR, BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED, message);
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    }
    return MoonrakerPrinterAgent::start_local_print(std::move(params), std::move(update_fn), std::move(cancel_fn));
}

std::vector<PrinterSendOption> QidiPrinterAgent::get_send_options(const std::string& /*dev_id*/) const
{
    if (!m_polar_cooler || !m_polar_cooler_enabled)
        return {};
    return {{"polar_cooler", _u8L("Enable Polar Cooler"), _u8L("Run the polar cooler fan during the print."), false}};
}

void QidiPrinterAgent::add_print_capabilities(nlohmann::json& print) const
{
    print["support_timelapse"] = m_timelapse.load();
}

std::optional<bool> QidiPrinterAgent::polar_cooler_setting(const nlohmann::json& stats)
{
    const auto items = stats.find("config_items");
    if (items == stats.end() || !items->is_object())
        return std::nullopt;
    const auto setting = items->find("printing.polar_cooler");
    if (setting == items->end())
        return std::nullopt;
    return *setting == "1";
}

void QidiPrinterAgent::on_proc_stats(const nlohmann::json& stats)
{
    if (const auto enabled = polar_cooler_setting(stats))
        m_polar_cooler_enabled = *enabled;
}

bool QidiPrinterAgent::set_timelapse_enabled(bool enabled, std::string& error, const WasCancelledFn& cancel_fn) const
{
    bool success = false;
    auto http    = Http::post(join_url(device_info.base_url, std::string("/machine/timelapse/settings?enabled=") + (enabled ? "true" : "false")));
    if (!device_info.api_key.empty())
        http.header("X-Api-Key", device_info.api_key);
    http.header("Content-Type", "application/json")
        .set_post_body(std::string("{}"))
        .timeout_connect(5)
        .timeout_max(10)
        .on_progress([&cancel_fn](Http::Progress, bool& cancel) { cancel = cancel_fn && cancel_fn(); })
        .on_complete([&](std::string, unsigned status) {
            success = status == 200;
            if (!success)
                error = "HTTP " + std::to_string(status);
        })
        .on_error([&](std::string, std::string err, unsigned status) { error = status > 0 ? err + " (HTTP " + std::to_string(status) + ")" : err; })
        .perform_sync();
    return success;
}

bool QidiPrinterAgent::print_uploaded_file(const PrintParams& params, const std::string& filename, const WasCancelledFn& cancel_fn)
{
    const std::string script = build_print_script(params, m_leveling_macros, m_polar_cooler);
    if (!script.empty() && !send_gcode_sync(device_info.dev_id, script, cancel_fn)) {
        return false;
    }

    std::string error;
    if (m_timelapse && !set_timelapse_enabled(params.task_record_timelapse, error, cancel_fn)) {
        BOOST_LOG_TRIVIAL(error) << "QidiPrinterAgent::print_uploaded_file: Failed to set timelapse: " << error;
        return false;
    }

    if (cancel_fn && cancel_fn())
        return false;

    // On the X-Max 4 and Q2, Klipper only opens the copy Moonraker's print start makes, so SDCARD_PRINT_FILE can't find the upload
    std::string response;
    return send_jsonrpc_command(device_info.base_url, device_info.api_key, print_start_request(params, filename), response);
}

nlohmann::json QidiPrinterAgent::print_start_request(const PrintParams& params, const std::string& filename)
{
    nlohmann::json request{{"filename", filename}};
    // Qidi's Moonraker prints Metadata/plate_<plateindex>.gcode from a 3MF, defaulting to plate 1
    if (boost::iends_with(filename, ".3mf"))
        request["plateindex"] = std::to_string(params.plate_index);
    return request;
}

bool QidiPrinterAgent::fetch_slot_info(const std::string&          base_url,
                                       const std::string&          api_key,
                                       const QidiFilamentDict&     dict,
                                       const std::string&          series_id,
                                       std::vector<AmsTrayData>&   trays,
                                       std::optional<AmsTrayData>& external_spool,
                                       int&                        box_count,
                                       std::string&                error)
{
    std::string url = join_url(base_url, "/printer/objects/query?save_variables=variables&multi_color_controller=box,extra");
    for (int i = 0; i < 16; ++i) {
        url += "&box_stepper%20slot" + std::to_string(i) + "=runout_button";
    }

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        error = http_error.empty() ? "Connection failed" : http_error;
        return false;
    }

    auto json = nlohmann::json::parse(response_body, nullptr, false, true);
    if (json.is_discarded()) {
        error = "Invalid JSON response";
        return false;
    }

    if (!json.contains("result") || !json["result"].contains("status") || !json["result"]["status"].contains("save_variables") ||
        !json["result"]["status"]["save_variables"].contains("variables")) {
        error = "Unexpected JSON structure";
        return false;
    }

    auto& variables = json["result"]["status"]["save_variables"]["variables"];
    auto& status    = json["result"]["status"];

    box_count = variables.value("box_count", 1);
    if (box_count < 0) {
        box_count = 0;
    }

    const int max_slots = box_count * 4;
    trays.clear();
    trays.reserve(max_slots);

    // Lambda to build setting_id from slot data
    auto build_setting_id = [&](int filament_type_idx, int vendor_type, const std::string& tray_type) {
        const int vendor = (vendor_type == 1) ? 1 : 0;
        if (is_numeric(series_id) && filament_type_idx > 0) {
            return "QD_" + series_id + "_" + std::to_string(vendor) + "_" + std::to_string(filament_type_idx);
        }
        return map_filament_type_to_setting_id(tray_type);
    };

    for (int i = 0; i < max_slots; ++i) {
        AmsTrayData tray;
        tray.slot_index = i;

        // Read slot variables. Newer firmware stores a hex color list and a material id instead of dictionary
        // indexes, and only in the slots it has rewritten, so each slot is checked for both forms.
        const auto color_value    = variables.value("color_slot" + std::to_string(i), nlohmann::json(1));
        const auto filament_value = variables.value("filament_slot" + std::to_string(i), nlohmann::json(1));
        const int color_index     = color_value.is_number() ? color_value.get<int>() : 0;
        const int filament_type   = filament_value.is_number() ? filament_value.get<int>() : 0;
        const int vendor_type     = variables.value("vendor_slot" + std::to_string(i), 0);

        // Check filament presence via runout sensor
        std::string box_stepper_key = "box_stepper slot" + std::to_string(i);
        tray.has_filament = false;
        if (status.contains(box_stepper_key)) {
            auto& box_stepper = status[box_stepper_key];
            if (box_stepper.contains("runout_button") && !box_stepper["runout_button"].is_null()) {
                int runout_button = box_stepper["runout_button"].template get<int>();
                tray.has_filament = (runout_button == 0);
            }
        }

        if (tray.has_filament) {
            // Look up filament type name from dictionary
            std::string filament_name = "PLA";
            auto filament_it = dict.filaments.find(filament_type);
            if (filament_it != dict.filaments.end()) {
                filament_name = filament_it->second;
            }
            // Newer firmware reports the slot's material, vendor and product name in multi_color_controller
            std::string box_filament_name;
            std::string box_filament_type; // Raw type (e.g. "PETG-CF"), before normalize_filament_type
            if (filament_value.is_string()) {
                const std::string field_prefix = "/multi_color_controller/box/box" + std::to_string(i / 4) +
                                                 "_filament_info_" + std::to_string(i % 4) + "_";
                auto box_field = [&](const std::string& field) {
                    const nlohmann::json::json_pointer ptr(field_prefix + field);
                    return status.contains(ptr) && status[ptr].is_string() ? status[ptr].get<std::string>() : std::string();
                };
                const nlohmann::json::json_pointer decoded_type(field_prefix + "filament_type");
                if (status.contains(decoded_type) && status[decoded_type].is_string()) {
                    box_filament_type = status[decoded_type].get<std::string>();
                    filament_name     = box_filament_type;
                }
                const std::string vendor = box_field("vendor_str");
                const std::string product = box_field("filament_str");
                if (!vendor.empty() && !product.empty())
                    box_filament_name = vendor + " " + product; // e.g. "QIDI PETG Tough"
            }
            tray.tray_type     = normalize_filament_type(filament_name);
            tray.tray_info_idx = resolve_filament_id(box_filament_name, box_filament_type, tray.tray_type,
                                                     build_setting_id(filament_type, vendor_type, tray.tray_type));

            // Look up color from dictionary
            auto color_it = dict.colors.find(color_index);
            if (color_value.is_array() && !color_value.empty() && color_value[0].is_string()) {
                tray.tray_color = color_value[0].get<std::string>();
            } else if (color_it != dict.colors.end()) {
                tray.tray_color = color_it->second;
            } else {
                tray.tray_color = "FFFFFFFF";
            }
        }

        trays.push_back(tray);
    }

    // Newer firmware reports the external spool in multi_color_controller's "extra" object; older firmware has
    // none, and its external spool is left as it was
    external_spool.reset();
    if (status.contains(nlohmann::json::json_pointer("/multi_color_controller/extra"))) {
        AmsTrayData   spool;
        ExternalSpool info;
        spool.has_filament = parse_external_spool(status, info);
        if (spool.has_filament) {
            spool.tray_type     = normalize_filament_type(info.type);
            spool.tray_info_idx = resolve_filament_id(info.name, info.type, spool.tray_type, "");
            spool.tray_color    = info.colors.empty() ? "FFFFFFFF" : info.colors.front();
            if (info.colors.size() > 1)
                spool.tray_colors = info.colors;
        }
        external_spool = spool;
    }

    return true;
}

bool QidiPrinterAgent::parse_external_spool(const nlohmann::json& status, ExternalSpool& spool)
{
    const nlohmann::json::json_pointer info_ptr("/multi_color_controller/extra/filament_info");
    if (!status.contains(info_ptr) || !status[info_ptr].is_object())
        return false;
    const auto& info  = status[info_ptr];
    auto        field = [&](const char* key) {
        return info.contains(key) && info[key].is_string() ? boost::trim_copy(info[key].get<std::string>()) : std::string();
    };

    spool      = ExternalSpool{};
    spool.type = field("filament_type");
    if (spool.type.empty())
        return false;
    const std::string vendor  = field("vendor_str");
    const std::string product = field("filament_str");
    if (!vendor.empty() && !product.empty())
        spool.name = vendor + " " + product;
    if (info.contains("color_rgb_str") && info["color_rgb_str"].is_array()) {
        for (const auto& color : info["color_rgb_str"])
            if (color.is_string() && !color.get<std::string>().empty())
                spool.colors.push_back(color.get<std::string>());
    }
    return true;
}

std::string QidiPrinterAgent::resolve_filament_id(const std::string& filament_name,
                                                  const std::string& raw_type,
                                                  const std::string& type,
                                                  const std::string& setting_id) const
{
    auto* bundle = GUI::wxGetApp().preset_bundle;
    if (!bundle)
        return setting_id;
    const std::string id = find_filament_id(bundle->filaments, filament_name, raw_type, type, setting_id);
    return id.empty() ? map_filament_type_to_generic_id(type) : id;
}

std::string QidiPrinterAgent::find_filament_id(const PresetCollection& filaments,
                                               const std::string&      filament_name,
                                               const std::string&      raw_type,
                                               const std::string&      type,
                                               const std::string&      setting_id)
{
    if (auto id = find_filament_id_by_name(filaments, filament_name, raw_type); !id.empty())
        return id;
    if (!setting_id.empty() && has_visible_base_preset(filaments, setting_id))
        return setting_id;
    // The raw type first, so a "PETG-CF" spool picks a carbon-fiber preset over a plain PETG one
    if (!raw_type.empty())
        if (auto id = filaments.filament_id_by_type(raw_type); !id.empty())
            return id;
    return filaments.filament_id_by_type(type);
}

bool QidiPrinterAgent::fetch_filament_dict(const std::string& base_url,
                                           const std::string& api_key,
                                           QidiFilamentDict& dict,
                                           std::string& error) const
{
    std::string url = join_url(base_url, "/server/files/config/officiall_filas_list.cfg");

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        error = http_error.empty() ? "Connection failed" : http_error;
        return false;
    }

    dict.colors.clear();
    dict.filaments.clear();
    parse_ini_section(response_body, "colordict", dict.colors);
    parse_filament_sections(response_body, dict.filaments);

    return !dict.colors.empty();
}

void QidiPrinterAgent::parse_ini_section(const std::string& content, const std::string& section_name, std::map<int, std::string>& result)
{
    std::istringstream stream(content);
    std::string        line;
    bool               in_section     = false;
    std::string        section_header = "[" + section_name + "]";

    while (std::getline(stream, line)) {
        boost::trim(line);
        if (!line.empty() && line[0] == '[') {
            in_section = (line == section_header);
            continue;
        }
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        if (in_section) {
            auto pos = line.find('=');
            if (pos != std::string::npos) {
                std::string key   = line.substr(0, pos);
                std::string value = line.substr(pos + 1);
                boost::trim(key);
                boost::trim(value);
                try {
                    int index     = std::stoi(key);
                    result[index] = value;
                } catch (...) {}
            }
        }
    }
}

void QidiPrinterAgent::parse_filament_sections(const std::string& content, std::map<int, std::string>& result)
{
    std::istringstream stream(content);
    std::string        line;
    int                current_fila_index = -1;

    while (std::getline(stream, line)) {
        boost::trim(line);
        if (!line.empty() && line[0] == '[') {
            current_fila_index = -1;
            if (line.size() > 5 && line.substr(0, 5) == "[fila" && line.back() == ']') {
                std::string num_str = line.substr(5, line.size() - 6);
                try {
                    current_fila_index = std::stoi(num_str);
                } catch (...) {
                    current_fila_index = -1;
                }
            }
            continue;
        }
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        if (current_fila_index > 0) {
            auto pos = line.find('=');
            if (pos != std::string::npos) {
                std::string key   = line.substr(0, pos);
                std::string value = line.substr(pos + 1);
                boost::trim(key);
                boost::trim(value);
                if (key == "filament") {
                    result[current_fila_index] = value;
                }
            }
        }
    }
}

bool QidiPrinterAgent::preset_matches_slot(const std::string& preset_name,
                                           const std::string& preset_type,
                                           const std::string& slot_name,
                                           const std::string& slot_type)
{
    if (slot_name.empty() || slot_type.empty())
        return false;
    // Never sync a preset for a different material, even when the names agree
    if (!boost::iequals(boost::trim_copy(preset_type), boost::trim_copy(slot_type)))
        return false;
    // Drop the "@<printer> <nozzle>" suffix that per-printer system presets carry
    std::string bare = preset_name.substr(0, preset_name.find('@'));
    boost::trim(bare);
    return boost::iequals(bare, boost::trim_copy(slot_name));
}

std::string QidiPrinterAgent::map_filament_type_to_setting_id(const std::string& filament_type)
{
    const std::string upper = trim_and_upper(filament_type);

    if (upper == "PLA") {
        return "QD_1_0_1";
    }
    if (upper == "ABS") {
        return "QD_1_0_11";
    }
    if (upper == "PETG") {
        return "QD_1_0_41";
    }
    if (upper == "TPU") {
        return "QD_1_0_50";
    }
    return "";
}

std::string QidiPrinterAgent::normalize_model_key(std::string value)
{
    boost::algorithm::to_lower(value);
    std::string normalized;
    normalized.reserve(value.size());
    for (unsigned char c : value) {
        if (std::isalnum(c)) {
            normalized.push_back(static_cast<char>(c));
        }
    }
    return normalized;
}

std::string QidiPrinterAgent::infer_series_id(const std::string& model_id, const std::string& dev_name)
{
    std::string source = model_id.empty() ? dev_name : model_id;
    boost::trim(source);
    if (source.empty()) {
        return "";
    }
    if (is_numeric(source)) {
        return source;
    }

    const std::string key = normalize_model_key(source);
    if (key.find("q2") != std::string::npos) {
        return "1";
    }
    if (key.find("xmax") != std::string::npos && key.find("4") != std::string::npos) {
        return "3";
    }
    if ((key.find("xplus") != std::string::npos || key.find("plus") != std::string::npos) && key.find("4") != std::string::npos) {
        return "0";
    }
    return "";
}

std::string QidiPrinterAgent::normalize_filament_type(const std::string& filament_type)
{
    const std::string upper = trim_and_upper(filament_type);

    if (upper.find("PLA") != std::string::npos)
        return "PLA";
    if (upper.find("ABS") != std::string::npos)
        return "ABS";
    if (upper.find("PETG") != std::string::npos)
        return "PETG";
    if (upper.find("TPU") != std::string::npos)
        return "TPU";
    if (upper.find("ASA") != std::string::npos)
        return "ASA";
    if (upper.find("PA") != std::string::npos || upper.find("NYLON") != std::string::npos)
        return "PA";
    if (upper.find("PC") != std::string::npos)
        return "PC";
    if (upper.find("PVA") != std::string::npos)
        return "PVA";

    return upper;
}

} // namespace Slic3r
