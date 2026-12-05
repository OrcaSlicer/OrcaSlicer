#include "PresetSchema.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "Config.hpp"
#include "Preset.hpp"
#include "PrintConfig.hpp"

namespace Slic3r {

using nlohmann::ordered_json;

namespace {

const char* const NUMBER = "-?([0-9]+\\.?[0-9]*|\\.[0-9]+)([eE][-+]?[0-9]+)?";
// A whole number, which loading also reads from a decimal with no fraction.
const char* const WHOLE_NUMBER = "-?[0-9]+(\\.0*)?";

// Values that an older version wrote for some setting. An enum setting that still loads one of
// them, as PrintConfigDef::handle_legacy() decides, takes it as a deprecated value.
const char* const LEGACY_VALUES[] = {"0", "1", "zig-zag", "auto", "limited"};

bool contains(const std::vector<std::string>& values, const std::string& value)
{
    return std::find(values.begin(), values.end(), value) != values.end();
}

ordered_json legacy_enum_values(const ConfigOptionDef& def)
{
    ordered_json values = ordered_json::array();
    for (const char* legacy : LEGACY_VALUES) {
        t_config_option_key key   = def.opt_key;
        std::string         value = legacy;
        PrintConfigDef::handle_legacy(key, value);
        if (key == def.opt_key && value != legacy && !contains(def.enum_values, legacy) && contains(def.enum_values, value))
            values.push_back({{"const", legacy}, {"deprecated", true}, {"description", "Loaded as " + value + "."}});
    }
    return values;
}

// A preset file stores every value as text. This is the text one value of the setting takes.
// A value of a list may itself be several values joined by commas, which loading splits.
ordered_json value_schema(const ConfigOptionDef& def, bool joined)
{
    const auto pattern = [joined](const std::string& one) { return "^" + one + (joined ? "(," + one + ")*$" : "$"); };

    ordered_json schema = {{"type", "string"}};
    switch (def.type & ~coVectorType) {
    case coFloat: schema["pattern"] = pattern(NUMBER); break;
    case coInt: schema["pattern"] = pattern(WHOLE_NUMBER); break;
    case coPercent:
    case coFloatOrPercent: schema["pattern"] = pattern(std::string(NUMBER) + "%?"); break;
    case coBool: schema["enum"] = ordered_json::array({"0", "1"}); break;
    case coEnum: {
        // The title is the name the setting's list shows for the value.
        ordered_json values = ordered_json::array();
        for (size_t i = 0; i < def.enum_values.size(); ++i) {
            ordered_json value = {{"const", def.enum_values[i]}};
            if (i < def.enum_labels.size())
                value["title"] = def.enum_labels[i];
            values.push_back(std::move(value));
        }
        for (ordered_json& value : legacy_enum_values(def))
            values.push_back(std::move(value));
        // anyOf, as a few settings list a value twice
        if (!values.empty())
            schema["anyOf"] = std::move(values);
        break;
    }
    default: break;
    }
    return schema;
}

ordered_json option_schema(const ConfigOptionDef& def)
{
    ordered_json schema;
    if (def.is_scalar()) {
        // The text of the value, or a list, which loading joins into one text.
        ordered_json value = value_schema(def, false);
        ordered_json list  = {{"type", "array"}, {"items", value}};
        schema = {{"anyOf", ordered_json::array({std::move(value), std::move(list)})}};
    } else {
        ordered_json item = value_schema(def, true);
        // an unset value of a setting that a filament or an extruder may leave to another preset
        if (def.nullable)
            item = {{"anyOf", ordered_json::array({std::move(item), ordered_json{{"const", "nil"}}})}};
        // A list, or the text of one value or of several joined by commas.
        schema = {{"type", ordered_json::array({"array", "string"})}, {"items", std::move(item)}};
    }
    const std::string& title = def.full_label.empty() ? def.label : def.full_label;
    if (!title.empty())
        schema["title"] = title;
    if (!def.tooltip.empty())
        schema["description"] = def.tooltip;
    return schema;
}

ordered_json preset_schema(const char* type, const std::vector<std::string>& option_keys)
{
    const ordered_json text      = {{"type", "string"}};
    const ordered_json text_list = {{"type", "array"}, {"items", text}};
    ordered_json properties = {
        {"type", {{"const", type}}},
        {"name", text},
        {"inherits", text},
        {"from", text},
        {"version", text},
        {"setting_id", text},
        {"instantiation", {{"enum", ordered_json::array({"true", "false"})}}},
        {"include", text_list},
        {"renamed_from", text},
        {"description", text},
    };
    if (std::string(type) == "filament")
        properties["filament_id"] = text;

    for (const std::string& key : option_keys)
        if (const ConfigOptionDef* def = print_config_def.get(key); def != nullptr && def->type != coNone)
            properties[key] = option_schema(*def);

    return {{"type", "object"}, {"properties", std::move(properties)}};
}

} // namespace

std::string preset_json_schema()
{
    const ordered_json schema = {
        {"$schema", "https://json-schema.org/draft/2020-12/schema"},
        {"title", "OrcaSlicer preset"},
        {"anyOf", ordered_json::array({ordered_json{{"$ref", "#/$defs/process"}}, ordered_json{{"$ref", "#/$defs/filament"}},
                                       ordered_json{{"$ref", "#/$defs/machine"}}})},
        {"$defs",
         {{"process", preset_schema("process", Preset::print_options())},
          {"filament", preset_schema("filament", Preset::filament_options())},
          {"machine", preset_schema("machine", Preset::printer_options())}}},
    };
    return schema.dump(1, '\t');
}

} // namespace Slic3r
