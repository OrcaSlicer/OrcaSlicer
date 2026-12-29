#include "MoonrakerOpcp.hpp"
#include "IPrinterAgent.hpp" // CameraStreamMode

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Preset.hpp" // UNKNOWN_FILAMENT_ID
#include "slic3r/GUI/DeviceCore/DevDefs.h" // VIRTUAL_TRAY_MAIN_ID

namespace Slic3r::MoonrakerOpcp {
namespace {

using nlohmann::json;

constexpr int speed_levels[] = {50, 100, 124, 166}; // Silent, Standard, Sport and Ludicrous, in percent.

std::string lower(std::string_view text)
{
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return out;
}

// How an owner's name is compared: ignoring case, `_` and `-`.
std::string squash(std::string_view name)
{
    std::string out = lower(name);
    out.erase(std::remove_if(out.begin(), out.end(), [](char c) { return c == '_' || c == '-'; }), out.end());
    return out;
}

// An object or section such as "fan_generic Aux_Fan": the type in lower case, the name squashed.
struct ObjectName {
    std::string type;
    std::string name;
};

ObjectName split(const std::string& object)
{
    const size_t space = object.find(' ');
    if (space == std::string::npos)
        return {lower(object), {}};
    return {lower(std::string_view(object).substr(0, space)), squash(std::string_view(object).substr(space + 1))};
}

const json* find_section(const json& settings, const std::string& name)
{
    if (!settings.is_object())
        return nullptr;
    const std::string wanted = lower(name);
    auto              found  = settings.find(wanted);
    // A raw config keeps the owner's spelling.
    for (auto it = settings.begin(); found == settings.end() && it != settings.end(); ++it)
        if (lower(it.key()) == wanted)
            found = it;
    return found != settings.end() && found->is_object() ? &*found : nullptr;
}

// A number, or the text a raw config holds. Anything else, or a value no setting could have, is none.
std::optional<double> read_number(const json* section, const char* key)
{
    if (section == nullptr || !section->contains(key))
        return std::nullopt;
    const json& value  = (*section)[key];
    double      parsed = 0;
    if (value.is_number())
        parsed = value.get<double>();
    else if (!value.is_string() || !try_parse_double_decimal_point(value.get_ref<const std::string&>(), parsed))
        return std::nullopt;
    if (!(std::abs(parsed) <= 1e6))
        return std::nullopt;
    return parsed;
}

std::optional<int> max_temp(const json* section)
{
    const std::optional<double> value = read_number(section, "max_temp");
    return value ? std::optional<int>(static_cast<int>(std::lround(*value))) : std::nullopt;
}

// "extruder" is 0 and "extruderN" is N; "extruder_stepper x" is no tool.
std::optional<int> klipper_number(const std::string& object)
{
    constexpr std::string_view prefix = "extruder";
    const std::string          name   = lower(object);
    if (name.compare(0, prefix.size(), prefix) != 0)
        return std::nullopt;
    if (name.size() == prefix.size())
        return 0;
    const char* end    = name.data() + name.size();
    unsigned    parsed = 0;
    const auto  result = std::from_chars(name.data() + prefix.size(), end, parsed);
    if (result.ec != std::errc() || result.ptr != end)
        return std::nullopt;
    return static_cast<int>(parsed);
}

// The first object of this type, or of either type a fan can be set through, with one of the names.
std::string find_fan(const std::set<std::string>& objects, std::initializer_list<std::string> names,
                     std::string_view only_type = {})
{
    for (const std::string& wanted : names)
        for (const std::string& object : objects) {
            const ObjectName parts    = split(object);
            const bool       settable = only_type.empty() ? parts.type == "fan_generic" || parts.type == "output_pin" :
                                                            parts.type == only_type;
            if (settable && parts.name == wanted)
                return object;
        }
    return {};
}

std::string find_part_fan(const std::set<std::string>& objects, int tool)
{
    const std::string n      = std::to_string(tool);
    const std::string before = "t" + n;
    // The tool's own fan first, so that it wins over one that serves every tool.
    std::string fan = find_fan(objects, {"e" + n + "fan", before + "partcoolingfan", before + "partfan", before + "coolingfan",
                                         "partcoolingfan" + before, "partfan" + before, "coolingfan" + before});
    if (!fan.empty())
        return fan;
    for (const std::string& object : objects)
        if (lower(object) == "fan")
            return object;
    fan = find_fan(objects, {"partcoolingfan", "partfan", "coolingfan"});
    // Creality numbers its pins; other vendors number fan_generic fans with other meanings.
    return fan.empty() ? find_fan(objects, {"fan0"}, "output_pin") : fan;
}

void read_fans(PrinterConfig& config, const std::set<std::string>& objects)
{
    for (Tool& tool : config.tools)
        tool.part_fan = find_part_fan(objects, tool.number);

    config.aux_fan = find_fan(objects, {"auxfan", "auxiliaryfan", "auxiliarycoolingfan"});
    if (config.aux_fan.empty())
        config.aux_fan = find_fan(objects, {"fan2"}, "output_pin");
    config.chamber_fan = find_fan(objects, {"chamberfan", "exhaustfan", "chambercirculationfan"});
    if (config.chamber_fan.empty())
        config.chamber_fan = find_fan(objects, {"fan1"}, "output_pin");

    for (const std::string& object : objects) {
        const ObjectName parts = split(object);
        if (lower(object) == "fan" || (parts.type == "gcode_macro" && parts.name == "m106"))
            config.has_m106 = true;
    }
}

void read_chamber(PrinterConfig& config, const json& settings, const std::set<std::string>& objects)
{
    std::string sensor, cavity, temperature_fan;
    for (const std::string& object : objects) {
        const ObjectName parts   = split(object);
        const bool       chamber = parts.name.find("chamber") != std::string::npos;
        if (parts.type == "heater_generic" && chamber && config.chamber_heater.empty())
            config.chamber_heater = object;
        // Qidi's thermistor that protects the heater does not measure the chamber.
        else if (parts.type == "temperature_sensor" && chamber && parts.name.find("protection") == std::string::npos && sensor.empty())
            sensor = object;
        else if (parts.type == "temperature_sensor" && parts.name == "cavity")
            cavity = object; // Snapmaker's name for it
        else if (parts.type == "temperature_fan" && chamber && temperature_fan.empty())
            temperature_fan = object;
    }
    for (const std::string& found : {sensor, cavity, temperature_fan, config.chamber_heater})
        if (!found.empty()) {
            config.chamber_sensor = found;
            break;
        }
    if (!config.chamber_heater.empty())
        config.chamber_max_temp = max_temp(find_section(settings, config.chamber_heater));
}

// SET_CTT is the owner's macro, or native to a vendor's chamber heater module.
bool has_set_ctt(const json& settings, const std::set<std::string>& objects)
{
    const auto is_set_ctt = [](const std::string& object) {
        const ObjectName parts = split(object);
        return parts.type == "gcode_macro" && parts.name == "setctt";
    };
    if (std::any_of(objects.begin(), objects.end(), is_set_ctt))
        return true;
    if (!settings.is_object())
        return false;
    for (const auto& item : settings.items()) {
        const std::string type = split(item.key()).type;
        if (is_set_ctt(item.key()) || type == "heater_air" || type == "heater_feng" || type == "set_ctt")
            return true;
    }
    return false;
}

// Every reading goes through these: Klipper sends null for what it does not know.
const json* member(const json* parent, const std::string& key)
{
    if (parent == nullptr || !parent->is_object())
        return nullptr;
    const auto found = parent->find(key);
    return found == parent->end() ? nullptr : &*found;
}

std::optional<double> number(const json* parent, const char* key)
{
    const json* value = member(parent, key);
    if (value == nullptr || !value->is_number())
        return std::nullopt;
    const double out = value->get<double>();
    return std::abs(out) <= 1e9 ? std::optional<double>(out) : std::nullopt;
}

std::optional<std::string> text(const json* parent, const char* key)
{
    const json* value = member(parent, key);
    return value != nullptr && value->is_string() ? std::optional<std::string>(value->get<std::string>()) : std::nullopt;
}

int rounded(double value, int max) { return static_cast<int>(std::clamp(value + 0.5, 0., static_cast<double>(max))); }

// The OPCP tool Klipper has selected, -1 when it does not say.
int current_tool(const PrinterState& state)
{
    const std::optional<std::string> extruder = text(member(&state.objects, "toolhead"), "extruder");
    for (size_t i = 0; extruder && i < state.config.tools.size(); ++i)
        if (state.config.tools[i].extruder == *extruder)
            return static_cast<int>(i);
    return -1;
}

void add_job(json& print, const PrinterState& state)
{
    const json* stats = member(&state.objects, "print_stats");

    const std::optional<double> progress = number(member(&state.objects, "virtual_sdcard"), "progress");
    if (progress && *progress >= 0.)
        print["print_percent"] = rounded(*progress * 100., 100);
    // Below 2 % the file progress is too early to estimate from, though the slicer estimate with M73 progress is used.
    const std::optional<double> elapsed = number(stats, "print_duration");
    int                         minutes = 0;
    if (elapsed && *elapsed >= 0. && progress && *progress >= 0.) {
        if (*progress >= 1.0) {
            minutes = 0;
        } else if (*elapsed > 0.0) {
            const std::optional<double> display_progress = number(member(&state.objects, "display_status"), "progress");
            if (state.estimated_time && std::isfinite(*state.estimated_time) && *state.estimated_time > 0.0 &&
                display_progress && std::isfinite(*display_progress) && *display_progress >= 0.0) {
                minutes = static_cast<int>(std::clamp(*state.estimated_time * (1. - std::clamp(*display_progress, 0., 1.)) / 60., 0., 1e9));
            } else if (*progress >= 0.02) {
                minutes = static_cast<int>(std::clamp(*elapsed * (1. - *progress) / *progress / 60., 0., 1e9));
            }
        }
    }
    print["print_remain_time"] = minutes;

    const json* info = member(stats, "info");
    if (const auto layer = number(info, "current_layer"))
        print["layer_num"] = static_cast<int>(*layer);
    if (const auto layers = number(info, "total_layer"))
        print["total_layer_num"] = static_cast<int>(*layers);

    if (const auto filename = text(stats, "filename"))
        print["gcode_file"] = print["subtask_name"] = print["task_id"] = *filename;
    print["thumbnail_url"] = state.thumbnail_url;
}

void add_temperature(json& print, const json* heater, const char* current, const char* target)
{
    if (const auto value = number(heater, "temperature"))
        print[current] = *value;
    if (const auto value = number(heater, "target"))
        print[target] = *value;
}

void add_temperatures(json& print, const PrinterState& state)
{
    const PrinterConfig& config = state.config;
    add_temperature(print, member(&state.objects, config.tools.empty() ? "extruder" : config.tools.front().extruder), "nozzle_temper",
                    "nozzle_target_temper");
    add_temperature(print, member(&state.objects, "heater_bed"), "bed_temper", "bed_target_temper");
    if (const auto value = number(member(&state.objects, config.chamber_sensor), "temperature"))
        print["chamber_temper"] = *value;
    if (const auto value = number(member(&state.objects, config.chamber_heater), "target"))
        print["ctt"] = *value;

    const size_t             current = static_cast<size_t>(std::max(current_tool(state), 0));
    const std::optional<int> nozzle  = current < config.tools.size() ? config.tools[current].max_temp : std::nullopt;
    print["nozzle_temp_range"]       = nozzle ? json{0, *nozzle} : json{100, 370};
    print["bed_temp_range"]          = json{0, config.bed_max_temp.value_or(120)};
}

// 0 to 255: a fan reports its speed, an output_pin its value.
std::optional<int> fan_pwm(const PrinterState& state, const std::string& object)
{
    const json* fan = member(&state.objects, object);
    for (const char* key : {"speed", "value", "power"})
        if (const auto value = number(fan, key))
            return rounded(*value <= 1. ? *value * 255. : *value, 255);
    return std::nullopt;
}

void add_speed_and_fans(json& print, const PrinterState& state)
{
    if (const auto factor = number(member(&state.objects, "gcode_move"), "speed_factor")) {
        const int percent = rounded(*factor * 100., 100000);
        print["spd_mag"]  = percent;
        for (int i = 0; i < 4; ++i)
            if (percent == speed_levels[i])
                print["spd_lvl"] = i + 1;
    }

    const size_t current = static_cast<size_t>(std::max(current_tool(state), 0));
    const auto   part    = current < state.config.tools.size() ? fan_pwm(state, state.config.tools[current].part_fan) : std::nullopt;
    const auto   aux     = fan_pwm(state, state.config.aux_fan);
    const auto   chamber = fan_pwm(state, state.config.chamber_fan);
    if (part || aux || chamber)
        print["fan_gear"] = part.value_or(0) | aux.value_or(0) << 8 | chamber.value_or(0) << 16;
}

// The OPCP tool of a Klipper extruder, -1 when there is none. Without a config, tool 0 is Klipper's first extruder.
int tool_of_extruder(const PrinterConfig& config, int extruder)
{
    return config.tools.empty() && extruder == 0 ? 0 : opcp_tool(config, extruder);
}

// The spool holder of an OPCP tool, when the printer says anything about it.
const AmsTrayData* holder(const PrinterState& state, size_t tool)
{
    if (!state.slots)
        return nullptr;
    for (const AmsTrayData& spool : state.slots->holders)
        if (tool_of_extruder(state.config, spool.extruder_id) == static_cast<int>(tool))
            return &spool;
    return nullptr;
}

// OPCP holds 15 tools; a printer with more reports tool 0 alone.
size_t reported_tools(const PrinterConfig& config) { return config.tools.size() > 15 ? 1 : config.tools.size(); }

bool has_diameter(const Tool& tool) { return tool.nozzle_diameter && *tool.nozzle_diameter > 0.f; }

bool has_bed_leveling(const PrinterState& state)
{
    return state.available.count("bed_mesh") != 0 || state.available.count("probe") != 0;
}

// device.extruder and device.nozzle, once every reported tool's diameter and readings and the current tool are known.
void add_tools(json& print, const PrinterState& state)
{
    const size_t count   = reported_tools(state.config);
    const int    current = count == 1 ? 0 : current_tool(state);
    if (count == 0 || current < 0)
        return;

    json tools = json::array(), nozzles = json::array();
    for (size_t i = 0; i < count; ++i) {
        const Tool& tool     = state.config.tools[i];
        const json* readings = member(&state.objects, tool.extruder);
        const auto  now      = number(readings, "temperature");
        const auto  target   = number(readings, "target");
        if (!has_diameter(tool) || !now || !target)
            return;
        const int id = static_cast<int>(i);
        int info = 1 << 3; // A nozzle is mounted.
        // Bit 16 says the printer knows whether filament is in the tool, bit 1 that it is.
        if (const AmsTrayData* spool = holder(state, i); spool != nullptr && state.slots->tells_filament_present)
            info |= 1 << 16 | (spool->has_filament ? 1 << 1 : 0);
        tools.push_back({{"id", id},
                         {"temp", rounded(*now, 65535) | static_cast<uint32_t>(rounded(*target, 65535)) << 16},
                         {"info", info},
                         {"snow", 65535},  // No slot.
                         {"star", 65535},
                         {"spre", 65535},
                         {"hnow", id}});
        // Rounded so that a float 0.4 is reported as 0.4.
        nozzles.push_back({{"id", id}, {"diameter", std::round(*tool.nozzle_diameter * 1000.) / 1000.}, {"type", "N/A"}});
    }
    print["device"]["extruder"] = {{"state", static_cast<int>(count) | current << 4 | current << 8}, {"info", std::move(tools)}};
    print["device"]["nozzle"]   = {{"info", std::move(nozzles)}};
}

// All zeros is an unknown colour. On a spool without a name they would say that the slot is empty, so that one is black.
std::string spool_color(const std::string& color, bool named)
{
    const std::string value = normalize_color_value(color);
    return value == "00000000" && !named ? "000000FF" : value;
}

// A tray of a unit or a spool holder; an empty one has OPCP's empty form.
json tray_json(const std::string& id, const AmsTrayData& tray)
{
    json out = {{"id", id},          {"tag_uid", "0000000000000000"}, {"tray_type", ""}, {"tray_info_idx", ""},
                {"tray_color", "00000000"}, {"nozzle_temp_min", "0"},     {"nozzle_temp_max", "0"}};
    if (!tray.has_filament)
        return out;

    const std::string preset = tray.tray_info_idx == UNKNOWN_FILAMENT_ID ? std::string() : tray.tray_info_idx;
    const bool        named  = !tray.tray_type.empty() || !preset.empty();
    const std::string color  = spool_color(tray.tray_color, named);
    out["tray_type"]        = tray.tray_type;
    out["tray_info_idx"]    = preset;
    out["tray_color"]       = color;
    const bool multi        = tray.tray_colors.size() > 1;
    json       cols         = json::array();
    if (multi)
        for (const std::string& each : tray.tray_colors)
            cols.push_back(spool_color(each, named));
    else
        cols.push_back(color);
    out["cols"]  = std::move(cols);
    out["ctype"] = multi && tray.colors_gradient ? 0 : 1; // 0 gradient, 1 solid or segments
    if (tray.nozzle_temp > 0)
        out["nozzle_temp_max"] = std::to_string(tray.nozzle_temp);
    if (tray.bed_temp > 0)
        out["bed_temp"] = std::to_string(tray.bed_temp);
    if (tray.remain >= 0 && tray.remain <= 100) {
        out["remain"]          = tray.remain;
        out["remain_measured"] = true;
    }
    return out;
}

// The slot group, always whole: every unit, and one spool holder per tool. A holder whose spool the printer does not
// name has its id alone, OPCP's form for unknown contents, so that a print can still be mapped to it.
void add_slots(json& print, const PrinterState& state)
{
    // While the tools are held back only tool 0's holder is sent: the app marks holders up to its tool count.
    const size_t tools   = print.contains("device") ? reported_tools(state.config) : 1;
    json         holders = json::array();
    bool         has_level = false;
    for (size_t i = 0; i < tools; ++i) {
        const std::string  id    = std::to_string(VIRTUAL_TRAY_MAIN_ID - static_cast<int>(i));
        const AmsTrayData* spool = holder(state, i);
        if (spool != nullptr && spool->has_filament && spool->remain >= 0 && spool->remain <= 100)
            has_level = true;
        holders.push_back(spool != nullptr ? tray_json(id, *spool) : json{{"id", id}});
    }
    print["vir_slot"] = std::move(holders);

    json units = json::array();
    for (size_t i = 0; state.slots && i < state.slots->units.size(); ++i) {
        const SlotUnit& unit = state.slots->units[i];
        // A printer reported as single-tool lists only the units that reach tool 0.
        if (state.config.tools.size() > 15 &&
            std::find(unit.feeds.begin(), unit.feeds.end(), state.config.tools.front().number) == unit.feeds.end())
            continue;
        json trays = json::array();
        for (size_t slot = 0; slot < unit.trays.size(); ++slot) {
            const AmsTrayData& tray = unit.trays[slot];
            if (tray.has_filament && tray.remain >= 0 && tray.remain <= 100)
                has_level = true;
            trays.push_back(tray_json(std::to_string(slot), tray));
        }
        units.push_back({{"id", std::to_string(i)}, {"tray", std::move(trays)}});
    }
    print["ams"] = {{"ams", std::move(units)}, {"calibrate_remain_flag", has_level}};
}

// Whether a query key is one of OPCP 08's credential names, or has one as a part.
bool is_credential_key(std::string_view key)
{
    static const std::set<std::string_view> names = {"token", "apitoken", "accesstoken", "authtoken", "key", "apikey", "authkey",
        "accesskey", "pass", "pwd", "password", "passwd", "secret", "auth", "code", "accesscode", "sid", "sig", "signature",
        "session", "sessionid", "bearer", "credential", "credentials"};
    const std::string low = lower(key);
    if (names.count(low) != 0)
        return true;
    constexpr const char* alphanumeric = "abcdefghijklmnopqrstuvwxyz0123456789";
    for (size_t start = low.find_first_of(alphanumeric); start != std::string::npos;) {
        const size_t end = low.find_first_not_of(alphanumeric, start);
        if (names.count(std::string_view(low).substr(start, end - start)) != 0)
            return true;
        start = low.find_first_of(alphanumeric, end);
    }
    return false;
}

bool has_credential_query(const std::string& url)
{
    const std::string_view address = std::string_view(url).substr(0, url.find('#'));
    for (size_t at = address.find('?'); at != std::string_view::npos; at = address.find('&', at + 1)) {
        const std::string_view pair = address.substr(at + 1);
        if (is_credential_key(pair.substr(0, pair.find_first_of("=&"))))
            return true;
    }
    return false;
}

// A URL every client of the printer may read and open: absolute, without a credential, and not the printer's own host.
bool shareable_url(const std::string& url)
{
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos)
        return false;
    const size_t      start     = scheme + 3;
    const std::string authority = lower(std::string_view(url).substr(start, url.find_first_of("/?#", start) - start));
    if (authority.find('@') != std::string::npos || has_credential_query(url))
        return false;
    const std::string host = !authority.empty() && authority.front() == '[' ? authority.substr(0, authority.find(']') + 1) :
                                                                            authority.substr(0, authority.find(':'));
    return !host.empty() && host != "localhost" && host.compare(0, 4, "127.") != 0 && host != "0.0.0.0" && host != "[::1]" &&
           host != "[::]";
}

void add_camera(json& print, const PrinterState& state)
{
    const char* mode = state.webcam_mode == CameraStreamMode::http          ? "http" :
                       state.webcam_mode == CameraStreamMode::http_snapshot ? "http_snapshot" :
                       state.webcam_mode == CameraStreamMode::rtsp          ? "rtsp" :
                                                                              nullptr;
    json streams = json::array();
    if (mode != nullptr && shareable_url(state.webcam_url))
        streams.push_back({{"mode", mode}, {"url", state.webcam_url}});
    print["ipcam"] = {{"ipcam_dev", state.webcam_url.empty() ? "0" : "1"}, {"streams", std::move(streams)}};
}

// 1 when the macro's name says on, -1 when it says off, 0 for one that toggles or does not say.
int light_name_direction(const std::string& name)
{
    const std::string low = lower(name);
    const auto        has_suffix = [&low](std::string_view suffix) {
        return low.size() >= suffix.size() && low.compare(low.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    const bool off = has_suffix("_off") || has_suffix("_disable") || has_suffix("_stop") || has_suffix("_close");
    const bool on  = has_suffix("_on") || has_suffix("_enable") || has_suffix("_start") || has_suffix("_open");
    return on == off ? 0 : on ? 1 : -1;
}

// Whether a name from the printer stays one word in G-code.
bool is_gcode_word(const std::string& name)
{
    return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
    });
}

// The first light among the objects with this prefix, in the list's order: FLASHLIGHT before MODLELIGHT.
std::string find_light(const std::set<std::string>& objects, std::string_view prefix, std::optional<int> direction = std::nullopt)
{
    for (const std::string& object : objects) {
        if (object.compare(0, prefix.size(), prefix) != 0)
            continue;
        const std::string name = object.substr(prefix.size());
        if (is_gcode_word(name) && is_light_name(name) && (!direction || light_name_direction(name) == *direction))
            return name;
    }
    return {};
}

// OPCP holds 64 box slots in all; a unit left without any is left out.
void add_unit(Slots& slots, SlotUnit unit)
{
    size_t room = 64;
    for (const SlotUnit& other : slots.units)
        room -= other.trays.size();
    if (unit.trays.size() > room)
        unit.trays.resize(room);
    if (!unit.trays.empty())
        slots.units.push_back(std::move(unit));
}

// A flag the printer's description does not settle is left out.
json capability_flags(const PrinterState& state)
{
    const PrinterConfig& config = state.config;
    json flags = {{"support_send_to_sd", true}, {"support_filament_slots", false}, {"support_fms", false},
                  {"support_filament_mapping", false}};
    if (!config.tools.empty())
        flags["support_tool_select"] = reported_tools(config) > 1;
    if (!state.available.empty()) {
        flags["support_bed_leveling"] = has_bed_leveling(state) ? 1 : 0;
        flags["support_chamber"]      = !config.chamber_sensor.empty();
        flags["support_aux_fan"]      = !config.aux_fan.empty();
        flags["support_chamber_fan"]  = !config.chamber_fan.empty();
    }
    // Without SET_CTT the target is set by the heater's name, which must then fit into G-code.
    const std::string& heater = config.chamber_heater;
    if (!heater.empty() && config.chamber_max_temp && (config.has_set_ctt || is_gcode_word(heater.substr(heater.find(' ') + 1))))
        flags["support_chamber_temp_edit"] = {{"min", 0}, {"max", *config.chamber_max_temp}};
    return flags;
}

// The hardware, so every tool and unit, also of a printer whose status is cut to tool 0.
json topology(const PrinterState& state)
{
    const PrinterConfig& config = state.config;
    json                 out    = json::object();
    if (!config.tools.empty() && std::all_of(config.tools.begin(), config.tools.end(), has_diameter)) {
        json tools = json::array();
        for (size_t i = 0; i < config.tools.size(); ++i)
            tools.push_back({{"id", "T" + std::to_string(i)}, {"part_fan", !config.tools[i].part_fan.empty()}});
        out["tools"] = std::move(tools);
    }

    // A unit's id is its place in the list, as in status.
    json units = json::array();
    for (size_t i = 0; state.slots && i < state.slots->units.size(); ++i) {
        const SlotUnit& unit  = state.slots->units[i];
        json            feeds = json::array();
        for (const int extruder : unit.feeds)
            if (const int tool = tool_of_extruder(config, extruder); tool >= 0)
                feeds.push_back("T" + std::to_string(tool));
        json entry = {{"ams_id", i}, {"lane_count", unit.trays.size()}, {"feeds", std::move(feeds)}, {"dryer", false}, {"rfid", false}};
        if (!unit.model.empty())
            entry["model"] = unit.model;
        if (!unit.name.empty())
            entry["unit_name"] = unit.name;
        units.push_back(std::move(entry));
    }
    out["material_units"] = std::move(units);
    return out;
}

// The head of a successful info reply; without a sequence_id when no request asked for it.
json info_message(const char* command, const std::string& sequence_id)
{
    json info = {{"command", command}, {"result", 0}};
    if (!sequence_id.empty())
        info["sequence_id"] = sequence_id;
    return info;
}

// The commands. `body` is the request's object for its namespace.

Action act(Action::Kind kind, std::string script = {})
{
    Action action;
    action.kind   = kind;
    action.script = std::move(script);
    return action;
}

Action run(std::string script) { return act(Action::Kind::gcode, std::move(script)); }
Action invalid() { return act(Action::Kind::invalid); }

Action refuse(std::string reason)
{
    Action action = act(Action::Kind::refuse);
    action.reason = std::move(reason);
    return action;
}

std::optional<int64_t> integer_field(const json& body, const char* key)
{
    const json* value = member(&body, key);
    return value != nullptr && value->is_number_integer() ? std::optional<int64_t>(value->get<int64_t>()) : std::nullopt;
}

// Any number, also one that is out of range: the command refuses it then.
std::optional<double> number_field(const json& body, const char* key)
{
    const json* value = member(&body, key);
    return value != nullptr && value->is_number() ? std::optional<double>(value->get<double>()) : std::nullopt;
}

// False for NaN too.
bool within(double value, double min, double max) { return value >= min && value <= max; }

// With a dot in every locale; a negative precision gives the shortest spelling.
std::string decimal(double value, int precision = -1) { return float_to_string_decimal_point(value, precision, precision < 0); }

// The tool a command names, when the printer has it. Without a config, tool 0 is Klipper's first extruder.
std::optional<Tool> named_tool(const PrinterConfig& config, int64_t index)
{
    if (config.tools.empty())
        return index == 0 ? std::optional<Tool>(Tool{"extruder"}) : std::nullopt;
    if (index < 0 || index >= static_cast<int64_t>(reported_tools(config)))
        return std::nullopt;
    return config.tools[static_cast<size_t>(index)];
}

// The only tool there is, else the one Klipper has selected; -1 when it does not say.
int active_tool(const PrinterState& state) { return state.config.tools.size() > 1 ? current_tool(state) : 0; }

std::string job_state(const PrinterState& state)
{
    return gcode_state(text(member(&state.objects, "print_stats"), "state").value_or(""));
}

// The name of an object such as "fan_generic aux_fan", empty when it cannot go into G-code.
std::string plain_name(const std::string& object)
{
    const std::string name = object.substr(object.find(' ') + 1);
    return is_gcode_word(name) ? name : std::string();
}

Action set_fan(const PrinterState& state, const json& body)
{
    const auto index = integer_field(body, "fan_index");
    const auto speed = integer_field(body, "speed");
    if (!index || !speed)
        return invalid();
    if (*speed < 0 || *speed > 100)
        return refuse("fan speed out of range");

    const PrinterConfig& config = state.config;
    std::string          object;
    if (*index == 1) {
        // M106 sets the fan of the tool that is current when Klipper runs it.
        if (config.has_m106)
            return run("M106 S" + std::to_string((*speed * 255 + 50) / 100));
        const int current = active_tool(state);
        if (current >= 0 && static_cast<size_t>(current) < config.tools.size())
            object = config.tools[static_cast<size_t>(current)].part_fan;
    } else if (*index == 2) {
        object = config.aux_fan;
    } else if (*index == 3) {
        object = config.chamber_fan;
    }

    const std::string name = plain_name(object);
    if (name.empty())
        return refuse("no fan " + std::to_string(*index) + " to set");
    if (split(object).type != "output_pin")
        return run("SET_FAN_SPEED FAN=" + name + " SPEED=" + decimal(*speed / 100., 3));
    const auto scale = config.pin_scale.find(object);
    return run("SET_PIN PIN=" + name + " VALUE=" + decimal(*speed * (scale == config.pin_scale.end() ? 1. : scale->second) / 100., 3));
}

Action print_speed(const PrinterState&, const json& body)
{
    const auto level = text(&body, "param");
    if (!level)
        return invalid();
    for (int i = 0; i < 4; ++i)
        if (*level == std::to_string(i + 1))
            return run("M220 S" + std::to_string(speed_levels[i]));
    return refuse("unknown speed level");
}

Action set_chamber_target(const PrinterState& state, const json& body)
{
    const auto target = number_field(body, "ctt_val");
    if (!target)
        return invalid();
    const PrinterConfig& config = state.config;
    if (config.chamber_heater.empty())
        return refuse("no chamber heater");
    if (!within(*target, 0, config.chamber_max_temp.value_or(1000)))
        return refuse("chamber target out of range");

    const std::string heater = plain_name(config.chamber_heater);
    if (!config.has_set_ctt && heater.empty())
        return refuse("the chamber heater cannot be named in G-code");
    Action action = run((config.has_set_ctt ? std::string("SET_CTT") : "SET_HEATER_TEMPERATURE HEATER=" + heater) +
                        " TARGET=" + decimal(*target, 1));
    action.refused_result = -1;
    return action;
}

Action set_extrusion_length(const PrinterState& state, const json& body)
{
    const auto index  = integer_field(body, "extruder_index");
    const auto length = number_field(body, "length");
    if (!index || !length)
        return invalid();
    if (job_state(state) == "RUNNING")
        return refuse("cannot extrude while printing");
    const std::optional<Tool> tool = named_tool(state.config, *index);
    if (!tool)
        return refuse("no such tool");
    if (*index != active_tool(state))
        return refuse("not the current tool");
    const json* can_extrude = member(member(&state.objects, tool->extruder), "can_extrude");
    if (can_extrude != nullptr && *can_extrude == false)
        return refuse("the nozzle is too cold to extrude");
    // Unread limits are left to Klipper.
    const double max = state.config.tools.empty() ? 1e9 : tool->max_extrude_only_distance;
    if (!within(*length, -max, max))
        return refuse("extrusion length out of range");

    const std::string restore = "RESTORE_GCODE_STATE NAME=orca_extrude";
    Action            action  = run("SAVE_GCODE_STATE NAME=orca_extrude\nM83\nG1 E" + decimal(*length, 3) + " F300\n" + restore);
    action.recover            = restore;
    return action;
}

Action motors_off(const PrinterState& state, const json&)
{
    const std::string job = job_state(state);
    if (job == "RUNNING" || job == "PAUSE")
        return refuse("cannot turn the motors off during a job");
    return run("M84");
}

Action set_heater(const std::string& heater, double target, int max_temp)
{
    if (!within(target, 0, max_temp))
        return refuse("temperature out of range");
    return run("SET_HEATER_TEMPERATURE HEATER=" + heater + " TARGET=" + decimal(target));
}

Action set_bed_temp(const PrinterState& state, const json& body)
{
    const auto target = number_field(body, "temp");
    return target ? set_heater("heater_bed", *target, state.config.bed_max_temp.value_or(1000)) : invalid();
}

Action set_nozzle_temp(const PrinterState& state, const json& body)
{
    const auto target = number_field(body, "target_temp");
    const auto index  = integer_field(body, "extruder_index");
    if (!target || (!index && member(&body, "extruder_index") != nullptr))
        return invalid();
    const std::optional<Tool> tool = named_tool(state.config, index.value_or(0));
    return tool ? set_heater(tool->extruder, *target, tool->max_temp.value_or(1000)) : refuse("no such tool");
}

Action select_extruder(const PrinterState& state, const json& body)
{
    const auto index = integer_field(body, "extruder_index");
    if (!index)
        return invalid();
    if (job_state(state) == "RUNNING")
        return refuse("cannot switch tools while printing");
    const std::optional<Tool> tool = named_tool(state.config, *index);
    if (!tool || reported_tools(state.config) < 2)
        return refuse("no tool to switch to");
    return run("T" + std::to_string(tool->number));
}

Action gcode_line(const PrinterState&, const json& body)
{
    auto script = text(&body, "param");
    return script ? run(std::move(*script)) : invalid();
}

Action close_dialog(const PrinterState&, const json& body)
{
    const bool error = text(&body, "name") == "print_error" && text(&body, "action") == "close";
    return act(error ? Action::Kind::dismiss_error : Action::Kind::done);
}

Action ledctrl(const PrinterState& state, const json& body)
{
    const auto node = text(&body, "led_node");
    const auto mode = text(&body, "led_mode");
    if (!node || !mode)
        return invalid();
    // Klipper has no flashing, so it is on.
    const bool on = *mode == "on" || *mode == "flashing";
    // The only light that the status ever lists
    std::string gcode = *node == "chamber_light" ? light_gcode(state, on) : std::string();
    if (gcode.empty())
        return refuse("no light on " + *node);
    // Klipper tells what became of a light it reports. Sent even if it reads so already, as an earlier command may be on its way.
    const json* reading = member(&state.objects, light_object(state.available));
    if (reading != nullptr && light_reading(*reading))
        return run(std::move(gcode));
    // Also for a toggle macro, which would switch the light back.
    if (on == state.light_on)
        return act(Action::Kind::done);
    Action action   = run(std::move(gcode));
    action.light_on = on;
    return action;
}

using Handler = Action (*)(const PrinterState&, const json&);

// Every command the agents take, by "namespace.command".
const std::map<std::string, Handler>& commands()
{
    using Kind = Action::Kind;
    static const std::map<std::string, Handler> table = {
        {"info.get_capabilities", [](const PrinterState&, const json&) { return act(Kind::capabilities); }},
        {"info.get_version", [](const PrinterState&, const json&) { return act(Kind::version); }},
        {"print.clean_print_error", [](const PrinterState&, const json&) { return act(Kind::dismiss_error); }},
        {"print.emergency_stop", [](const PrinterState&, const json&) { return act(Kind::emergency_stop); }},
        {"print.gcode_line", gcode_line},
        {"print.motors_off", motors_off},
        {"print.pause", [](const PrinterState&, const json&) { return act(Kind::print_action, "pause"); }},
        {"print.print_speed", print_speed},
        {"print.resume", [](const PrinterState&, const json&) { return act(Kind::print_action, "resume"); }},
        {"print.select_extruder", select_extruder},
        {"print.set_bed_temp", set_bed_temp},
        {"print.set_ctt", set_chamber_target},
        {"print.set_extrusion_length", set_extrusion_length},
        {"print.set_fan", set_fan},
        {"print.set_nozzle_temp", set_nozzle_temp},
        {"print.stop", [](const PrinterState&, const json&) { return act(Kind::print_action, "cancel"); }},
        {"pushing.pushall", [](const PrinterState&, const json&) { return act(Kind::report); }},
        // The status stream pushes by itself.
        {"pushing.start", [](const PrinterState&, const json&) { return act(Kind::done); }},
        {"system.get_access_code", [](const PrinterState&, const json&) { return act(Kind::access_code); }},
        {"system.ledctrl", ledctrl},
        {"system.uiop", close_dialog},
    };
    return table;
}

} // namespace

Slots units_of_four(int unit_count, int max_lane_index, const std::vector<AmsTrayData>& trays,
                    const std::vector<std::string>& names, const std::string& model)
{
    Slots slots;
    for (int unit_id = 0; unit_id < std::min(unit_count, 64 / 4); ++unit_id) {
        SlotUnit unit{model, unit_id < static_cast<int>(names.size()) ? names[unit_id] : std::string(), {0}, {}};
        for (int lane = unit_id * 4; lane <= std::min(unit_id * 4 + 3, max_lane_index); ++lane) {
            const auto found = std::find_if(trays.begin(), trays.end(),
                                            [lane](const AmsTrayData& tray) { return tray.slot_index == lane; });
            unit.trays.push_back(found != trays.end() ? *found : AmsTrayData{});
        }
        add_unit(slots, std::move(unit));
    }
    return slots;
}

Slots units_by_extruder(std::vector<AmsTrayData> trays, const std::string& model)
{
    // Lane data names an extruder per lane but no box layout, so a unit is the lanes that feed one extruder.
    std::map<int, std::vector<AmsTrayData>> lanes;
    for (AmsTrayData& tray : trays)
        lanes[tray.extruder_id].push_back(std::move(tray));

    Slots slots;
    for (auto& [extruder, unit_trays] : lanes) {
        std::stable_sort(unit_trays.begin(), unit_trays.end(),
                         [](const AmsTrayData& a, const AmsTrayData& b) { return a.slot_index < b.slot_index; });
        add_unit(slots, {model, {}, {extruder}, std::move(unit_trays)});
    }
    return slots;
}

Slots direct_spools(std::vector<AmsTrayData> trays)
{
    Slots slots;
    slots.holders = std::move(trays);
    return slots;
}

std::string normalize_color_value(const std::string& color)
{
    std::string value = color;
    boost::trim(value);

    // Remove 0x or 0X prefix if present
    if (value.size() >= 2 && (value.rfind("0x", 0) == 0 || value.rfind("0X", 0) == 0)) {
        value = value.substr(2);
    }
    // Remove # prefix if present
    if (!value.empty() && value[0] == '#') {
        value = value.substr(1);
    }

    // Extract only hex digits
    std::string normalized;
    for (char c : value) {
        if (std::isxdigit(static_cast<unsigned char>(c))) {
            normalized.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }

    // If 6 hex digits, add FF alpha
    if (normalized.size() == 6) {
        normalized += "FF";
    }

    // Validate length - return default if invalid
    if (normalized.size() != 8) {
        return "00000000";
    }

    return normalized;
}

PrinterConfig read_config(const json& settings, const std::set<std::string>& objects)
{
    PrinterConfig config;

    std::set<std::string> names = objects;
    if (names.empty() && settings.is_object())
        for (const auto& item : settings.items())
            names.insert(item.key());
    for (const std::string& name : names) {
        const std::optional<int> tool_number = klipper_number(name);
        if (!tool_number)
            continue;
        const json* section = find_section(settings, name);
        Tool        tool;
        tool.extruder = name;
        tool.number   = *tool_number;
        if (const auto diameter = read_number(section, "nozzle_diameter"))
            tool.nozzle_diameter = static_cast<float>(*diameter);
        tool.max_temp = max_temp(section);
        if (const auto distance = read_number(section, "max_extrude_only_distance"))
            tool.max_extrude_only_distance = static_cast<float>(*distance);
        config.tools.push_back(tool);
    }
    std::sort(config.tools.begin(), config.tools.end(), [](const Tool& a, const Tool& b) { return a.number < b.number; });

    config.bed_max_temp = max_temp(find_section(settings, "heater_bed"));
    config.has_set_ctt  = has_set_ctt(settings, objects);
    read_fans(config, objects);
    read_chamber(config, settings, objects);
    for (const std::string& object : objects)
        if (split(object).type == "output_pin")
            config.pin_scale[object] = static_cast<float>(read_number(find_section(settings, object), "scale").value_or(1.));
    return config;
}

int opcp_tool(const PrinterConfig& config, int extruder_number)
{
    for (size_t i = 0; i < config.tools.size(); ++i)
        if (config.tools[i].number == extruder_number)
            return static_cast<int>(i);
    return -1;
}

std::string gcode_state(std::string print_stats_state)
{
    boost::algorithm::to_lower(print_stats_state);
    if (print_stats_state == "printing")
        return "RUNNING";
    if (print_stats_state == "paused")
        return "PAUSE";
    if (print_stats_state == "complete")
        return "FINISH";
    if (print_stats_state == "error" || print_stats_state == "cancelled")
        return "FAILED";
    return "IDLE";
}

Fault fault(const PrinterState& state)
{
    if (state.klippy == Klippy::disconnected)
        return {0x03004801, state.klippy_message};
    if (state.klippy == Klippy::shutdown || state.klippy == Klippy::error)
        return {0x03004803, state.klippy_message};
    const json*       stats = member(&state.objects, "print_stats");
    const std::string job   = text(stats, "state").value_or("");
    if (job == "error")
        return {0x03004802, text(stats, "message").value_or("")};
    if (job == "cancelled")
        return {0x0300400C, {}};
    return {};
}

json status(const PrinterState& state)
{
    json print = {{"command", "push_status"}, {"msg", 0}, {"hms", json::array()}, {"sdcard", state.has_storage},
                  {"support_send_to_sd", true}};

    const bool klipper_down = state.klippy != Klippy::ready && state.klippy != Klippy::startup;
    print["gcode_state"]    = klipper_down ? "FAILED" :
                                             gcode_state(text(member(&state.objects, "print_stats"), "state").value_or(""));
    Fault failure = fault(state);
    // While Klipper starts, the job's error is one from before.
    if (state.klippy == Klippy::startup || failure == state.dismissed)
        failure = {};
    print["print_error"] = failure.code;
    if (!failure.message.empty())
        print["message"] = failure.message;

    // Klipper tells the homed axes while it is ready or shut down. Otherwise none is homed; the other readings stay as last read.
    if (state.klippy != Klippy::ready && state.klippy != Klippy::shutdown)
        print["homed_axes"] = "";
    else if (const auto homed = text(member(&state.objects, "toolhead"), "homed_axes"))
        print["homed_axes"] = *homed;

    if (!state.available.empty())
        print["support_bed_leveling"] = has_bed_leveling(state) ? 1 : 0;
    print["lights_report"] = json::array();
    if (!light_gcode(state, true).empty() || !light_gcode(state, false).empty())
        print["lights_report"].push_back({{"node", "chamber_light"}, {"mode", state.light_on ? "on" : "off"}});

    add_job(print, state);
    add_temperatures(print, state);
    add_speed_and_fans(print, state);
    add_tools(print, state);
    add_slots(print, state);
    add_camera(print, state);

    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return {{"print", std::move(print)},
            {"t_utc", static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count())}};
}

json capabilities(const PrinterState& state)
{
    json out = {{"flags", capability_flags(state)}, {"topology", topology(state)}};
    if (!state.model.empty())
        out["machine_model"] = {{"model_id", state.model}};
    return out;
}

json manifest(const json& capabilities, const std::string& sequence_id)
{
    json info                = info_message("get_capabilities", sequence_id);
    info["protocol_version"] = "1.1.0";
    info["schema_version"]   = "1.1.0";
    info["capabilities"]     = capabilities;
    return {{"info", std::move(info)}};
}

json version(const PrinterState& state, const std::string& sequence_id)
{
    json info = info_message("get_version", sequence_id);
    // A client needs a version before it prints, so one stands in when Moonraker gave none.
    info["module"] = json::array({{{"name", "ota"}, {"sw_ver", state.version.empty() ? "1.0.0" : state.version},
                                   {"product_name", "Moonraker"}}});
    return json{{"info", std::move(info)}};
}

json reply(const json& request, int result, const std::string& reason)
{
    for (const auto& category : request.items()) {
        const json* command = member(&category.value(), "command");
        if (command == nullptr)
            continue;
        json body = {{"command", *command}};
        if (const json* sequence_id = member(&category.value(), "sequence_id"))
            body["sequence_id"] = *sequence_id;
        body["result"] = result;
        if (result != 0 && !reason.empty())
            body["reason"] = reason;
        return json{{category.key(), std::move(body)}};
    }
    return json::object();
}

bool is_light_name(const std::string& name)
{
    const std::string low = lower(name);
    // "led" as a word of its own, so that "bed_led" counts and "enabled" does not.
    for (size_t pos = low.find("led"); pos != std::string::npos; pos = low.find("led", pos + 1)) {
        const bool   at_start = pos == 0 || low[pos - 1] == '_' || low[pos - 1] == '-';
        const size_t end      = pos + 3;
        const bool   at_end   = end == low.size() || low[end] == '_' || low[end] == '-';
        if (at_start && at_end)
            return true;
    }
    return low.find("light") != std::string::npos;
}

std::string light_object(const std::set<std::string>& available)
{
    if (const std::string pin = find_light(available, "output_pin "); !pin.empty())
        return "output_pin " + pin;
    for (const std::string& object : available) {
        const size_t prefix = object.rfind("led ", 0) == 0 ? 4 : object.rfind("neopixel ", 0) == 0 ? 9 : 0;
        const std::string name = object.substr(prefix);
        if (prefix != 0 && is_gcode_word(name) && is_light_name(name))
            return object;
    }
    return {};
}

std::optional<bool> light_reading(const json& object)
{
    if (const auto value = number(&object, "value"))
        return *value > 0.;
    // An LED tells the colour of each of its elements as [r, g, b, w].
    const json* colors = member(&object, "color_data");
    if (colors == nullptr || !colors->is_array())
        return std::nullopt;
    return std::any_of(colors->begin(), colors->end(), [](const json& element) {
        return element.is_array() && std::any_of(element.begin(), element.end(), [](const json& channel) {
                   return channel.is_number() && channel.get<double>() > 0.;
               });
    });
}

std::string light_gcode(const PrinterState& state, bool on)
{
    const std::string value = on ? "1" : "0";
    if (const std::string object = light_object(state.available); !object.empty()) {
        const size_t      space = object.find(' ');
        const std::string name  = object.substr(space + 1);
        if (object.compare(0, space, "output_pin") == 0)
            return "SET_PIN PIN=" + name + " VALUE=" + value;
        return "SET_LED LED=" + name + " RED=" + value + " GREEN=" + value + " BLUE=" + value + " WHITE=" + value;
    }
    // A printer may have a pair of macros (LIGHT_ON and LIGHT_OFF): the one for this direction, else a toggle.
    const std::string macro = find_light(state.available, "gcode_macro ", on ? 1 : -1);
    return macro.empty() ? find_light(state.available, "gcode_macro ", 0) : macro;
}

bool supports_command(const std::string& name) { return commands().count(name) != 0; }

Action command(const PrinterState& state, const json& request)
{
    if (request.is_object())
        for (const auto& category : request.items())
            if (const auto name = text(&category.value(), "command")) {
                const auto found = commands().find(category.key() + "." + *name);
                return found == commands().end() ? Action{} : found->second(state, category.value());
            }
    return invalid();
}

} // namespace Slic3r::MoonrakerOpcp
