#include "SnapmakerPrinterAgent.hpp"
#include "DeviceJson.hpp"

#include <boost/format.hpp>
#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include "nlohmann/json.hpp"
#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <vector>
#include <string>
#include "libslic3r/Preset.hpp"
#include <cstddef>
#include <utility>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <functional>
#include <iomanip>
#include <sstream>
#include <ios>
#include <cstdint>
#include <algorithm>
#include <cctype>
#include "PrintHost.hpp"

namespace Slic3r {

namespace {

constexpr const char* SNAPMAKER_AGENT_VERSION = "0.0.1";

// Ranks a candidate that declares no usable colour behind every candidate that does, while
// still leaving it ahead of no match at all. The largest real distance is 3 * 255^2 = 195075.
constexpr unsigned int UNRANKED_COLOR_DISTANCE = 0xfffffffeu;

// filament_vendor of the presets Orca ships in OrcaFilamentLibrary, set in that library's own
// filament/base/fdm_filament_common.json, so every "Generic ..." preset inherits it.
constexpr const char* GENERIC_FILAMENT_VENDOR = "Generic";

// Safely access a parallel array by index, returning a fallback if out of bounds.
template<typename T>
T safe_at(const std::vector<T>& vec, int index, const T& fallback)
{
    return (index >= 0 && index < static_cast<int>(vec.size())) ? vec[index] : fallback;
}

// Parse the RRGGBB part of a colour into 0xRRGGBB, skipping a leading '#' and
// dropping any alpha channel. Returns false rather than letting std::stoul throw
// on an empty or malformed value.
bool parse_rgb(const std::string& value, unsigned int& out)
{
    const size_t hash_pos = value.find('#');
    std::string  digits   = value.substr(hash_pos != std::string::npos ? hash_pos + 1 : 0);
    if (digits.size() > 6)
        digits.resize(6);
    if (digits.size() != 6)
        return false;
    for (char c : digits) {
        if (!std::isxdigit(static_cast<unsigned char>(c)))
            return false;
    }
    out = static_cast<unsigned int>(std::stoul(digits, nullptr, 16));
    return true;
}

// Case-insensitive whole-word search. The needle must not be flanked by alphanumeric
// characters, so "CF" matches "PETG-CF" and "PLA CF" but not "Scaffold" or "CF10".
bool contains_word_ci(const std::string& haystack, const std::string& needle)
{
    if (needle.empty() || needle.size() > haystack.size())
        return false;

    const auto equal_ci = [](unsigned char a, unsigned char b) { return std::toupper(a) == std::toupper(b); };
    const auto is_word  = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };

    for (auto it = haystack.begin(); it != haystack.end(); ++it) {
        it = std::search(it, haystack.end(), needle.begin(), needle.end(), equal_ci);
        if (it == haystack.end())
            return false;

        const auto after    = it + static_cast<std::string::difference_type>(needle.size());
        const bool left_ok  = it == haystack.begin() || !is_word(*(it - 1));
        const bool right_ok = after == haystack.end() || !is_word(*after);
        if (left_ok && right_ok)
            return true;
    }
    return false;
}

// A tag reports the fibre loading in its sub type ("CF10", "GF30"), while the material types in
// MaterialType::all() and the profile names only ever say CF or GF. Expects upper case input.
std::string normalize_fibre_sub_type(const std::string& sub)
{
    for (const char* fibre : {"CF", "GF"}) {
        const std::string prefix = fibre;
        if (sub.size() >= prefix.size() && sub.compare(0, prefix.size(), prefix) == 0 &&
            std::all_of(sub.begin() + static_cast<std::string::difference_type>(prefix.size()), sub.end(),
                        [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }))
            return prefix;
    }
    return sub;
}

// Like contains_word_ci, but a trailing digit run belongs to the same word, so a CF sub type
// matches a "PA12-CF10" preset as well as "PA12-CF". A trailing letter does not: "CFX" is
// a different product.
bool contains_sub_type_ci(const std::string& haystack, const std::string& needle)
{
    if (needle.empty() || needle.size() > haystack.size())
        return false;

    const auto equal_ci = [](unsigned char a, unsigned char b) { return std::toupper(a) == std::toupper(b); };
    const auto is_word  = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };

    for (auto it = haystack.begin(); it != haystack.end(); ++it) {
        it = std::search(it, haystack.end(), needle.begin(), needle.end(), equal_ci);
        if (it == haystack.end())
            return false;

        auto after = it + static_cast<std::string::difference_type>(needle.size());
        while (after != haystack.end() && std::isdigit(static_cast<unsigned char>(*after)) != 0)
            ++after;

        const bool left_ok  = it == haystack.begin() || !is_word(*(it - 1));
        const bool right_ok = after == haystack.end() || !is_word(*after);
        if (left_ok && right_ok)
            return true;
    }
    return false;
}

// Tags written by older tools (or as a workaround) carry the full product name in the vendor
// field, e.g. vendor "Anycubic PLA Basic" with an empty sub type, while profiles may use either
// "Anycubic" or "Anycubic PLA Basic". Treat the vendors as matching when they are equal or when
// either contains the other as whole words, ignoring case.
bool vendor_matches(const std::string& tag_vendor, const std::string& profile_vendor)
{
    if (tag_vendor.empty() || profile_vendor.empty())
        return false;
    return contains_word_ci(tag_vendor, profile_vendor) || contains_word_ci(profile_vendor, tag_vendor);
}
// Rank the visible, compatible base presets of one filament type by colour distance, preferring a
// name that carries the spool's sub type. Candidates are limited to vendor_filter, which nothing
// matches when it is empty; tag_vendor is the tag's own vendor field, which a legacy tag uses to
// name the variant.
std::string closest_preset_by_colour(const PresetCollection& filaments, const std::string& vendor_filter,
                                     const std::string& tag_vendor, const std::string& filament_type,
                                     const std::string& sub_wanted, unsigned int target_color_value)
{
    std::string  best_match_id       = "";
    unsigned int best_color_distance = 0xffffffffu;
    bool         best_matches_sub    = false;

    for (const auto& p : filaments.get_presets()) {
        // Only a base preset can be loaded: sync_ams_list() resolves a filament_id to the first
        // base preset carrying it, so a derived copy never loads and could outrank its parent.
        if (p.is_visible && p.is_compatible && filaments.get_preset_base(p) == &p && !p.filament_id.empty() &&
            vendor_matches(vendor_filter, p.config.opt_string("filament_vendor", 0u)) &&
            p.config.opt_string("filament_type", 0u) == filament_type) {
            // A profile that specifies no colour, or one that cannot be parsed, is unranked: it
            // is kept as a last resort rather than scored as black, which would otherwise let a
            // colourless profile win every dark spool and beat profiles that do declare a colour.
            std::string  p_color       = p.config.opt_string("default_filament_colour", 0u);
            unsigned int p_color_value = 0;
            unsigned int distance      = UNRANKED_COLOR_DISTANCE;
            if (parse_rgb(p_color, p_color_value)) {
                // Euclidean colour distance in RGB space
                const int dr = ((target_color_value & 0xff) - (p_color_value & 0xff));
                const int dg = (((target_color_value >> 8) & 0xff) - ((p_color_value >> 8) & 0xff));
                const int db = (((target_color_value >> 16) & 0xff) - ((p_color_value >> 16) & 0xff));
                distance      = static_cast<unsigned int>(dr * dr + dg * dg + db * db);
            }

            // Variants (Matte, Silk, Basic, Eco, ...) are not filament_type values -- the
            // profiles carry them in the preset name, so "Snapmaker PLA Matte" and
            // "Snapmaker PLA Basic" are both vendor Snapmaker, type PLA. Prefer a candidate
            // whose name mentions the spool's sub type, and rank by colour within that
            // preference, so a matte spool stops resolving to whichever variant happens to
            // sit nearest in colour.
            // A profile's own filament_subtype counts too. When the tag has no sub type, a
            // legacy tag may still name the variant in its vendor field ("Anycubic PLA Silk"),
            // so look for the profile's subtype, or the whole tag vendor, there instead.
            const std::string p_sub = p.config.has("filament_subtype") ? p.config.opt_string("filament_subtype", 0u) : std::string();
            const bool matches_sub  = !sub_wanted.empty() ?
                                          (contains_sub_type_ci(p.name, sub_wanted) || contains_sub_type_ci(p_sub, sub_wanted)) :
                                          (contains_word_ci(tag_vendor, p_sub) || contains_word_ci(p.name, tag_vendor) ||
                                           contains_word_ci(tag_vendor, p.name));
            if (best_matches_sub && !matches_sub)
                continue;

            if ((matches_sub && !best_matches_sub) || distance < best_color_distance) {
                best_color_distance = distance;
                best_match_id       = p.filament_id;
                best_matches_sub    = matches_sub;
            }
        }
    }
    return best_match_id;
}

} // anonymous namespace

std::string SnapmakerPrinterAgent::find_closest_color_preset_by_vendor_and_type(const PresetCollection& filaments,
                                                                                const std::string&      vendor_name,
                                                                                const std::string&      filament_type,
                                                                                const std::string&      sub_type,
                                                                                const std::string&      color_rgba)
{
    // The printer returns RGBA in the format RRGGBBAA, but profiles store color as #RRGGBB,
    // so we must remove # and ignore alpha channel for distance calculation.
    // An unusable colour cannot rank candidates; leave the match to the type-only lookup.
    unsigned int target_color_value = 0;
    if (!parse_rgb(color_rgba, target_color_value))
        return {};

    const std::string sub_wanted = normalize_fibre_sub_type(trim_and_upper(sub_type));

    // The spool's own vendor first, with the sub type as a preference. A tag that reports no
    // vendor matches no profile's filament_vendor, so such a spool finds nothing in this pass.
    const std::string vendor_match = closest_preset_by_colour(filaments, vendor_name, vendor_name, filament_type,
                                                              sub_wanted, target_color_value);
    if (!vendor_match.empty())
        return vendor_match;

    // Orca ships no preset for this spool's vendor, so fall back to its own Generic presets: they
    // cover the sub types the U1 sees (Generic PLA Silk @U1, Generic PLA High Speed @U1,
    // Generic PETG HF @U1) and carry no other brand's temperatures or flow. That beats another
    // brand's preset of the same finish, and it beats the caller's fallback,
    // filament_id_by_type(), which takes the first visible preset of the type whatever its vendor
    // and finish.
    return closest_preset_by_colour(filaments, GENERIC_FILAMENT_VENDOR, vendor_name, filament_type, sub_wanted,
                                    target_color_value);
}

std::string SnapmakerProtocol::render_map_table(const std::vector<int>& filament_map_1based)
{
    std::string map_table = "[";
    bool        first = true;
    for (size_t i = 0; i < filament_map_1based.size(); ++i) {
        // Unassigned filaments are omitted; the device keeps its default mapping for them.
        if (filament_map_1based[i] <= 0)
            continue;
        if (!first) map_table += ", ";
        map_table += "[" + std::to_string(i) + ", " + std::to_string(filament_map_1based[i] - 1) + "]";
        first = false;
    }
    map_table += "]";
    return map_table;
}

std::string SnapmakerProtocol::build_start_script(const std::string& filename, const std::vector<int>& filament_map_1based)
{
    // The firmware reads an absent BED_LEVEL as off; the touchscreen default is on.
    return "SDCARD_PRINT_FILE_WITH_PARAMETERS FILENAME=\"" + filename + "\" MAP_TABLE=\"" +
           render_map_table(filament_map_1based) + "\" BED_LEVEL=\"1\"";
}

namespace {
// The firmware parses these as Python literals: "[a, b, c]", strings single-quoted.
template<class T, class Fmt> std::string render_list(const std::vector<T>& values, Fmt fmt)
{
    std::string out = "[";
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) out += ", ";
        out += fmt(values[i]);
    }
    return out + "]";
}

// Trailing zeros trimmed as the screen renders them: "220.0", "0.42", "0.966".
std::string render_double(double v)
{
    std::string out = (boost::format("%.6f") % v).str();
    const size_t dot = out.find('.');
    if (dot != std::string::npos) {
        size_t last = out.find_last_not_of('0');
        if (last == dot) ++last; // keep exactly one decimal, matching "220.0"
        out.erase(last + 1);
    }
    return out;
}

std::string quoted_param(const std::string& key, const std::string& value) { return " " + key + "=\"" + value + "\""; }
} // namespace

std::string SnapmakerProtocol::build_start_script(const std::string& filename, const DevicePrintJobInfo& job)
{
    // Options are always stated, even when "0": the firmware reads an absent parameter as off.
    std::string script = "SDCARD_PRINT_FILE_WITH_PARAMETERS";
    script += quoted_param("FILENAME", filename);
    script += quoted_param("MAP_TABLE", render_map_table(job.filament_map_1based));
    script += quoted_param("BED_LEVEL", job.option_on("bed_leveling") ? "1" : "0");
    script += quoted_param("TIME_LAPSE_CAMERA", job.option_on("time_lapse") ? "1" : "0");

    // Only tools this plate uses are calibrated.
    const bool flow = job.option_on("flow_calibrate");
    script += quoted_param("FLOW_CALIBRATE", flow ? "1" : "0");
    script += quoted_param("FLOW_CALIBRATE_EXTRUDERS",
                           render_list(flow ? job.used_physical_tools : std::vector<int>{},
                                       [](int v) { return std::to_string(v); }));
    // End-of-print unloading is left to the printer's own setting.
    script += quoted_param("END_UNLOAD_FILAMENT",
                           render_list(std::vector<int>(job.nozzle_diameter.size(), 0),
                                       [](int v) { return std::to_string(v); }));

    // The firmware calibrates flow under the plate's conditions.
    script += quoted_param("LINE_WIDTH", render_double(job.line_width));
    script += quoted_param("LAYER_HEIGHT", render_double(job.layer_height));
    script += quoted_param("OUTER_WALL_SPEED", render_double(job.outer_wall_speed));

    // Per physical tool.
    script += quoted_param("NOZZLE_DIAMETER_LIST", render_list(job.nozzle_diameter, render_double));
    // Per logical filament.
    script += quoted_param("NOZZLE_TEMP", render_list(job.nozzle_temp, render_double));
    script += quoted_param("FILAMENT_TYPE", render_list(job.filament_type,
                                                        [](const std::string& v) { return "'" + v + "'"; }));
    script += quoted_param("FILAMENT_FLOW_RATIO", render_list(job.flow_ratio, render_double));
    script += quoted_param("FILAMENT_DIAMETER", render_list(job.filament_diameter, render_double));
    script += quoted_param("FILAMENT_USED_G", render_list(job.used_g, render_double));
    script += quoted_param("FILAMENT_USED_MM", render_list(job.used_mm, render_double));
    return script;
}

SnapmakerPrinterAgent::SnapmakerPrinterAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir)) {}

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

std::string SnapmakerPrinterAgent::combine_filament_type(const std::string& type, const std::string& sub_type)
{
    const std::string base = trim_and_upper(type);
    const std::string sub  = trim_and_upper(sub_type);

    if (base.empty())
        return "PLA";

    if (sub.empty() || sub == "NONE")
        return base;

    // Only CF and GF are material types, whatever fibre loading the tag reports ("CF10"); skip
    // the suffix when the base already carries it.
    const std::string fibre = normalize_fibre_sub_type(sub);
    if (fibre == "CF" || fibre == "GF") {
        const std::string suffix     = "-" + fibre;
        const bool        has_suffix = base.size() >= suffix.size() &&
                                base.compare(base.size() - suffix.size(), suffix.size(), suffix) == 0;
        return has_suffix ? base : base + suffix;
    }

    // Every other sub type is a finish or a brand name, not a material type.
    return base;
}

std::string SnapmakerProtocol::card_uid_hex(const nlohmann::json& nfc_slot)
{
    const auto it = nfc_slot.find("CARD_UID");
    if (it == nfc_slot.end() || (!it->is_array() && !it->is_number_integer()))
        return std::string();

    std::ostringstream uid;
    uid << std::hex << std::uppercase << std::setfill('0');
    if (it->is_array()) {
        for (const auto& byte : *it) {
            if (!byte.is_number_integer())
                return std::string();
            uid << std::setw(2) << (byte.get<uint64_t>() & 0xFF);
        }
    } else {
        uid << std::setw(16) << it->get<uint64_t>();
    }

    // An all-zero id means no tag.
    std::string text = uid.str();
    if (text.size() < 16)
        text.insert(0, 16 - text.size(), '0');
    return text.find_first_not_of('0') == std::string::npos ? std::string() : text;
}

bool SnapmakerPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode /*sync_mode*/)
{
    if (!ensure_device_info(dev_id))
        return false;

    // A printer fed by AFC lists its lanes in lane_data. With no filament in them, the stock status below may still
    // know the spool of each toolhead.
    if (fetch_afc_filament_info())
        return true;

    // Not the status stream's copy, which outlives a lost connection: a sync with the printer off has to fail
    nlohmann::json json;
    std::string    error;
    if (!get_json(join_url(device_info.base_url, "/printer/objects/query?print_task_config&filament_detect"), device_info.api_key, {}, json,
                  error)) {
        BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::fetch_filament_info: HTTP request failed: " << error;
        return false;
    }
    if (!json.contains("result") || !json["result"].contains("status")) {
        BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::fetch_filament_info: Invalid JSON response";
        return false;
    }
    return apply_filament_status(json["result"]["status"]);
}

void SnapmakerPrinterAgent::refresh_filament_info(const nlohmann::json& lane_data)
{
    if (apply_lane_filament_info(lane_data))
        return;
    // Called once the status stream reported the trays
    if (const nlohmann::json status = cached_objects(filament_objects()); !status.is_null())
        apply_filament_status(status);
}

void SnapmakerPrinterAgent::on_status_stream_connected()
{
    // A restarted printer, or another U1 on the same agent, has not been asked for the camera picture yet
    m_camera_requested = {};
}

bool SnapmakerPrinterAgent::apply_filament_status(const nlohmann::json& status)
{
    auto*                    bundle = GUI::wxGetApp().preset_bundle;
    std::vector<AmsTrayData> trays;
    if (!parse_filament_status(status, bundle ? &bundle->filaments : nullptr, trays))
        return false;

    const int slot_count = static_cast<int>(trays.size());
    build_ams_payload(slot_count, slot_count - 1, trays, nullptr, DevAmsType::TOOLCHANGER);
    return true;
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
            tray.slot_index     = i;
            tray.slot           = i;
            tray.extruder_index = i;
            tray.virtual_tool   = i;
            tray.has_filament   = filament_exist[i];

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

            // Extract NFC data if available; a tagged slot is authoritative.
            if (nfc_info.is_array() && i < static_cast<int>(nfc_info.size()) && nfc_info[i].is_object()) {
                auto& nfc_slot = nfc_info[i];
                tray.bed_temp  = safe_json_int(nfc_slot, "BED_TEMP");
                // build_ams_payload publishes this as `nozzle_temp_max`, and FIRST_LAYER_TEMP is 0 for external tags.
                tray.nozzle_temp = safe_json_int(nfc_slot, "HOTEND_MAX_TEMP");
                tray.tag_uid     = SnapmakerProtocol::card_uid_hex(nfc_slot);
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

bool SnapmakerPrinterAgent::push_filament_info(std::string dev_id, const FilamentSlotInfo& info)
{
    if (afc_active())
        return MoonrakerPrinterAgent::push_filament_info(dev_id, info);
    if (!ensure_device_info(dev_id))
        return false;

    // Every parameter is mandatory: omitting one errors yet partially applies, so empty values
    // are sent quoted. Sub-type and vendor may contain spaces.
    auto quoted = [](std::string v) {
        v.erase(std::remove(v.begin(), v.end(), '"'), v.end());
        return "\"" + v + "\"";
    };
    std::string color = info.color_rgba.empty() ? "FFFFFFFF" : info.color_rgba;
    std::string script = "SET_PRINT_FILAMENT_CONFIG CONFIG_EXTRUDER=" + std::to_string(info.slot) +
                         " FILAMENT_TYPE=" + info.type +
                         " FILAMENT_SUBTYPE=" + quoted(info.sub_type) +
                         " FILAMENT_COLOR_RGBA=" + color +
                         " VENDOR=" + quoted(info.vendor) + " SAVE=1";

    if (!send_gcode_sync(dev_id, script))
        return false;
    BOOST_LOG_TRIVIAL(info) << "SnapmakerPrinterAgent::push_filament_info ok: " << script;
    return true;
}

// One agent instance addresses one bound device, so the stash is not keyed by dev_id.
bool SnapmakerPrinterAgent::send_filament_mapping(const std::string& /*dev_id*/, const std::vector<int>& tool_to_slot)
{
    m_pending_filament_map = tool_to_slot;
    return true;
}

bool SnapmakerPrinterAgent::print_uploaded_file(const PrintParams& params, const std::string& filename)
{
    if (m_pending_filament_map.empty())
        return MoonrakerPrinterAgent::print_uploaded_file(params, filename);
    return send_gcode_sync(device_info.dev_id, SnapmakerProtocol::build_start_script(filename, std::exchange(m_pending_filament_map, {})));
}

} // namespace Slic3r
