#include "MoonrakerOpcp.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>

#include <nlohmann/json.hpp>

#include "libslic3r/LocalesUtils.hpp"

namespace Slic3r::MoonrakerOpcp {
namespace {

using nlohmann::json;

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

} // namespace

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

} // namespace Slic3r::MoonrakerOpcp
