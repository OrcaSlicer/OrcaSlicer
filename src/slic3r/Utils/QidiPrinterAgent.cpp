#include "QidiPrinterAgent.hpp"
#include "Http.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include "nlohmann/json.hpp"
#include <atomic>
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/log/trivial.hpp>
#include <cctype>
#include <cmath>
#include "libslic3r/Preset.hpp"
#include <cstddef>
#include <exception>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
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

// RAII release of the in-flight fetch slot; movable so a failed thread start still releases it.
struct InFlightGuard
{
    MoonrakerPrinterAgent* owner;
    explicit InFlightGuard(MoonrakerPrinterAgent& o) noexcept : owner(&o) {}
    InFlightGuard(InFlightGuard&& other) noexcept : owner(other.owner) { other.owner = nullptr; }
    InFlightGuard(const InFlightGuard&) = delete;
    InFlightGuard& operator=(const InFlightGuard&) = delete;
    InFlightGuard& operator=(InFlightGuard&&) = delete;
    ~InFlightGuard() { if (owner) owner->release_fetch_slot(); }
};

// nlohmann::json::value() returns the default only when the key is absent; a present but
// null/wrong-typed value throws. Firmware JSON is untrusted, so read defensively.
int read_int_or(const nlohmann::json& obj, const std::string& key, int fallback)
{
    auto it = obj.find(key);
    if (it == obj.end()) {
        return fallback;
    }
    if (it->is_number_integer()) {
        return it->get<int>();
    }
    // Firmware may report an integral field as a JSON float (e.g. 2.0). Accept it only when it
    // has no fractional part, so a genuinely fractional value falls back instead of truncating.
    if (it->is_number_float()) {
        const double value = it->get<double>();
        if (value == std::floor(value)) {
            return static_cast<int>(value);
        }
    }
    return fallback;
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

FilamentSyncMode QidiPrinterAgent::get_filament_sync_mode() const
{
    if (GUI::wxGetApp().app_config->get_bool("use_printer_agents"))
        return FilamentSyncMode::subscription;
    return FilamentSyncMode::pull;
}

bool QidiPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode)
{
    if (sync_mode != get_filament_sync_mode())
        return false;

    // Snapshot what the fetch needs; a reconnect can rewrite device_info meanwhile.
    ConnectionSettings connection = get_connection_settings();
    std::string        model_id;
    std::string        model_name;
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        model_id   = device_info.model_id;
        model_name = device_info.model_name;
    }

    // One implementation for both modes; only where it runs differs. pull is the documented
    // blocking contract (the GUI thread reads DevFilaSystem right after the call), so it runs
    // on the caller with the payload applied inline. subscription runs on a background thread
    // so the status loop is not stalled, and the payload is marshalled back to the main thread.
    auto work = [this, connection = std::move(connection), model_id, model_name](bool apply_inline) -> bool {
        try {
            std::string error;

            // 1. Fetch device info and infer series_id
            std::string series_id;
            {
                MoonrakerDeviceInfo info;
                if (fetch_device_info(connection, info, error, {})) {
                    series_id = infer_series_id(info.model_id, info.dev_name);
                }
            }
            if (series_id.empty()) {
                // Fall back to the configured Orca model if Moonraker doesn't expose a usable identifier.
                series_id = infer_series_id(model_id, model_name);
            }

            // 2. Fetch filament dictionary
            QidiFilamentDict dict;
            if (!fetch_filament_dict(connection, dict, error)) {
                BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch filament dict: " << error;
            }

            // 3. Fetch slot info and build AmsTrayData directly
            std::vector<AmsTrayData> trays;
            int box_count = 0;
            std::map<int, BoxSlotFilament> slot_filaments;
            if (!fetch_slot_info(connection, dict, series_id, trays, box_count, slot_filaments, error)) {
                BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch slot info: " << error;
                return false;
            }

            // 4. Build the AMS payload, resolving preset-dependent ids on the main thread.
            auto resolve_ids = [slot_filaments = std::move(slot_filaments)](std::vector<AmsTrayData>& resolved_trays) {
                auto* bundle = GUI::wxGetApp().preset_bundle;
                if (!bundle) {
                    return; // keep the Qidi-specific ids computed from device data
                }
                // Try the preset named after the slot's filament, then the Qidi-specific setting ID; fall back to visible preset by type
                for (auto& tray : resolved_trays) {
                    if (!tray.has_filament) {
                        continue;
                    }
                    if (auto it = slot_filaments.find(tray.slot_index); it != slot_filaments.end()) {
                        if (auto id = find_filament_id_by_name(bundle->filaments, it->second.name, it->second.type); !id.empty()) {
                            tray.tray_info_idx = id;
                            continue;
                        }
                    }
                    if (!tray.tray_info_idx.empty() && has_visible_base_preset(bundle->filaments, tray.tray_info_idx)) {
                        continue;
                    }
                    tray.tray_info_idx = bundle->filaments.filament_id_by_type(tray.tray_type);
                    if (tray.tray_info_idx.empty())
                        tray.tray_info_idx = map_filament_type_to_generic_id(tray.tray_type);
                }
            };
            build_ams_payload(box_count, box_count * 4 - 1, trays, apply_inline, resolve_ids);
            return true;
        } catch (const std::exception& e) {
            // why: an exception escaping a detached thread is std::terminate, and firmware
            // JSON is untrusted; mirror run_command_worker and swallow it here.
            BOOST_LOG_TRIVIAL(error) << "QidiPrinterAgent::fetch_filament_info: unhandled exception: " << e.what();
            return false;
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "QidiPrinterAgent::fetch_filament_info: unhandled exception";
            return false;
        }
    };

    if (sync_mode == FilamentSyncMode::pull) {
        return work(/*apply_inline=*/true);
    }

    // Subscription: fire-and-forget. A `true` return means the refresh was scheduled (or is
    // already running), not that DevFilaSystem has been updated. Reserve under the same mutex
    // shutdown() uses, so the flag and the count can't race.
    {
        std::lock_guard<std::mutex> lock(fetch_lifecycle_mutex);
        if (shutting_down.load())
            return false;
        if (filament_fetch_in_flight.load() > 0)
            return true; // a fetch is already running; don't pile on
        filament_fetch_in_flight.fetch_add(1, std::memory_order_relaxed);
    }

    InFlightGuard guard{*this};
    std::thread([work = std::move(work), guard = std::move(guard)]() mutable {
        work(/*apply_inline=*/false);
    }).detach();
    return true;
}

bool QidiPrinterAgent::apply_box_mapping(const PrintParams& params) const
{
    // enable_box mirrors task_use_ams: engage the multi-color box only when this
    // job actually routes filament through it. (See qidi-ams-findings.md §2/§8.3 —
    // if firmware treats enable_box as "a box exists" rather than "use it this job",
    // switch this gate to HasAms()/box_count instead.)
    const int         enable = params.task_use_ams ? 1 : 0;
    const std::string dev_id = get_connection_settings().dev_id;

    // Build one gcode/script request instead of N blocking HTTP calls: apply_box_mapping
    // runs on the caller's (GUI) thread before the print starts, so per-tool round trips
    // would freeze the UI.
    std::string script = "SAVE_VARIABLE VARIABLE=enable_box VALUE=" + std::to_string(enable);

    // When the box isn't used this job, leave the existing value_t<tool> slot
    // assignments untouched (enable_box=0 is enough to disengage it).
    if (enable) {
        if (params.ams_mapping.empty()) {
            BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::apply_box_mapping: enable_box set but ams_mapping is empty";
        } else {
            // ams_mapping (v0) is a JSON array indexed by filament/tool; each value is the
            // physical box slot (-1 = unmapped). Mirror it onto value_t<tool>.
            auto mapping = nlohmann::json::parse(params.ams_mapping, nullptr, /*allow_exceptions*/ false);
            if (mapping.is_discarded() || !mapping.is_array()) {
                BOOST_LOG_TRIVIAL(error) << "QidiPrinterAgent::apply_box_mapping: invalid ams_mapping: " << params.ams_mapping;
                return false;
            }
            if (const std::string slots = build_tool_slot_script(params.ams_mapping); !slots.empty()) {
                script += "\n" + slots;
            }
        }
    }

    if (!send_gcode(dev_id, script)) {
        BOOST_LOG_TRIVIAL(error) << "QidiPrinterAgent::apply_box_mapping: failed to send box mapping";
        return false;
    }
    return true;
}

std::string QidiPrinterAgent::build_tool_slot_script(const std::string& ams_mapping)
{
    // The firmware has value_t0 to value_t15 and slots 0 to 15
    constexpr int slot_count = 16;

    // One entry per filament: its Box slot index, negative when no slot was chosen
    const auto  mapping = nlohmann::json::parse(ams_mapping, nullptr, false);
    std::string script;
    if (!mapping.is_array()) {
        return script;
    }
    for (int filament = 0; filament < int(mapping.size()) && filament < slot_count; ++filament) {
        if (!mapping[filament].is_number_integer()) {
            continue;
        }
        const int slot = mapping[filament].get<int>();
        if (slot < 0 || slot >= slot_count) {
            continue;
        }
        if (!script.empty()) {
            script += '\n';
        }
        // SAVE_VARIABLE reads VALUE as a Python literal, so the slot name keeps its own quotes
        script += "SAVE_VARIABLE VARIABLE=value_t" + std::to_string(filament) + " VALUE=\"'slot" + std::to_string(slot) + "'\"";
    }
    return script;
}

bool QidiPrinterAgent::print_uploaded_file(const PrintParams& params, const std::string& filename)
{
    if (!apply_box_mapping(params)) {
        return false;
    }

    // On the X-Max 4 and Q2, Klipper only opens the copy Moonraker's print start makes, so SDCARD_PRINT_FILE can't find the upload
    std::string response;
    return send_jsonrpc_command(get_connection_settings(), print_start_request(params, filename), response);
}

nlohmann::json QidiPrinterAgent::print_start_request(const PrintParams& params, const std::string& filename)
{
    nlohmann::json request{{"filename", filename}};
    // Qidi's Moonraker prints Metadata/plate_<plateindex>.gcode from a 3MF, defaulting to plate 1
    if (boost::iends_with(filename, ".3mf"))
        request["plateindex"] = std::to_string(params.plate_index);
    return request;
}

bool QidiPrinterAgent::fetch_slot_info(const ConnectionSettings& connection,
                                       const QidiFilamentDict&   dict,
                                       const std::string&        series_id,
                                       std::vector<AmsTrayData>& trays,
                                       int&                      box_count,
                                       std::map<int, BoxSlotFilament>& slot_filaments,
                                       std::string&              error)
{
    std::string url = join_url(connection.base_url, "/printer/objects/query?save_variables=variables&multi_color_controller=box");
    for (int i = 0; i < 16; ++i) {
        url += "&box_stepper%20slot" + std::to_string(i) + "=runout_button";
    }

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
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

    nlohmann::json status;
    nlohmann::json variables;
    if (!parse_slot_response(response_body, status, variables, error))
        return false;

    box_count = read_int_or(variables, "box_count", 1);
    if (box_count < 0) {
        box_count = 0;
    }

    const int max_slots = box_count * 4;
    trays.clear();
    trays.reserve(max_slots);
    slot_filaments.clear();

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
        const std::string color_key      = "color_slot" + std::to_string(i);
        const std::string filament_key   = "filament_slot" + std::to_string(i);
        const auto        color_value    = variables.value(color_key, nlohmann::json(1));
        const auto        filament_value = variables.value(filament_key, nlohmann::json(1));
        const int color_index     = color_value.is_number() ? read_int_or(variables, color_key, 1) : 0;
        const int filament_type   = filament_value.is_number() ? read_int_or(variables, filament_key, 1) : 0;
        const int vendor_type     = read_int_or(variables, "vendor_slot" + std::to_string(i), 0);

        // Check filament presence via runout sensor
        std::string box_stepper_key = "box_stepper slot" + std::to_string(i);
        tray.has_filament = false;
        if (status.contains(box_stepper_key)) {
            auto& box_stepper = status[box_stepper_key];
            if (box_stepper.contains("runout_button") && !box_stepper["runout_button"].is_null()) {
                const int runout_button = read_int_or(box_stepper, "runout_button", 0);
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
            tray.tray_type = normalize_filament_type(filament_name);

            // Qidi-specific setting id derived from device data only; the preset-dependent
            // fallback runs on the main thread in the resolve hook passed to build_ams_payload.
            tray.tray_info_idx = build_setting_id(filament_type, vendor_type, tray.tray_type);
            if (!box_filament_name.empty())
                slot_filaments[i] = BoxSlotFilament{box_filament_name, box_filament_type};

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

    return true;
}

bool QidiPrinterAgent::parse_slot_response(const std::string& response_body,
                                           nlohmann::json&    status,
                                           nlohmann::json&    variables,
                                           std::string&       error)
{
    auto json = nlohmann::json::parse(response_body, nullptr, false, true);
    if (json.is_discarded()) {
        error = "Invalid JSON response";
        return false;
    }

    if (!json.is_object() || !json.contains("result") || !json["result"].is_object() || !json["result"].contains("status") ||
        !json["result"]["status"].is_object() || !json["result"]["status"].contains("save_variables") ||
        !json["result"]["status"]["save_variables"].is_object() || !json["result"]["status"]["save_variables"].contains("variables") ||
        !json["result"]["status"]["save_variables"]["variables"].is_object()) {
        // why: Qidi firmware may send null here, but json::value() throws for it.
        error = "Unexpected JSON structure: save_variables.variables must be an object";
        return false;
    }

    status    = json["result"]["status"];
    variables = status["save_variables"]["variables"];
    return true;
}

bool QidiPrinterAgent::fetch_filament_dict(const ConnectionSettings& connection,
                                           QidiFilamentDict& dict,
                                           std::string& error) const
{
    std::string url = join_url(connection.base_url, "/server/files/config/officiall_filas_list.cfg");

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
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
