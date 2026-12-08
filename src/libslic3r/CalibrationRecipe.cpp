#include "CalibrationRecipe.hpp"

#include <cmath>
#include <cstddef>
#include <exception>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

using json = nlohmann::json;

constexpr std::size_t kMaxDisplayedPath = 256;

std::string child_path(const std::string& parent, const std::string& key)
{
    std::string path = parent;
    if (!path.empty())
        path += '.';
    path += key;
    if (path.size() > kMaxDisplayedPath) {
        path.resize(kMaxDisplayedPath);
        path += "...";
    }
    return path;
}

std::string index_path(const std::string& parent, std::size_t index)
{
    std::string path = parent + '[' + std::to_string(index) + ']';
    if (path.size() > kMaxDisplayedPath) {
        path.resize(kMaxDisplayedPath);
        path += "...";
    }
    return path;
}

bool is_top_level_member(const std::string& key)
{ return key == "version" || key == "provider" || key == "calibration_id" || key == "context" || key == "parameters" || key == "objects"; }

bool is_context_member(const std::string& key)
{
    return key == "printer_preset" || key == "process_preset" || key == "filament_preset" || key == "filament_index" ||
           key == "extruder_index";
}

bool is_object_member(const std::string& key) { return key == "role" || key == "name" || key == "fingerprint"; }

// The parser must not recurse into arbitrarily nested input: a small document can still nest deeply
// enough to exhaust the stack. Scan the text before handing it to nlohmann, ignoring brackets inside
// strings.
bool check_document_bounds(std::string_view text, std::string& error)
{
    if (text.size() > calibration_recipe_max_bytes) {
        error = "document is " + std::to_string(text.size()) + " bytes, over the " + std::to_string(calibration_recipe_max_bytes) +
                " byte limit";
        return false;
    }

    std::size_t depth = 0;
    bool in_string    = false;
    bool escaped      = false;
    for (const char c : text) {
        if (in_string) {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                in_string = false;
        } else if (c == '"') {
            in_string = true;
        } else if (c == '{' || c == '[') {
            if (++depth > calibration_recipe_max_json_depth) {
                error = "JSON nesting exceeds " + std::to_string(calibration_recipe_max_json_depth) + " levels";
                return false;
            }
        } else if ((c == '}' || c == ']') && depth > 0) {
            --depth;
        }
    }
    return true;
}

bool validate_string_value(const std::string& value, const std::string& path, std::size_t max_length, bool allow_empty, std::string& error)
{
    if (!allow_empty && value.empty()) {
        error = path + ": must not be empty";
        return false;
    }
    if (value.size() > max_length) {
        error = path + ": exceeds " + std::to_string(max_length) + " bytes";
        return false;
    }
    return true;
}

bool validate_index_value(long long value, const std::string& path, std::string& error)
{
    if (value < 0 || value > static_cast<long long>(calibration_recipe_max_slot_index)) {
        error = path + ": must be between 0 and " + std::to_string(calibration_recipe_max_slot_index);
        return false;
    }
    return true;
}

// Bounds a JSON subtree: nesting, node count, string length and finite numbers. The payload is not
// interpreted, but it must stay small enough to store and must not contain values JSON cannot carry
// portably (NaN and infinities).
bool validate_json_payload(const json& value, const std::string& path, std::size_t depth, std::size_t& nodes, std::string& error)
{
    if (depth > calibration_recipe_max_json_depth) {
        error = path + ": nested deeper than " + std::to_string(calibration_recipe_max_json_depth) + " levels";
        return false;
    }
    if (++nodes > calibration_recipe_max_json_nodes) {
        error = path + ": more than " + std::to_string(calibration_recipe_max_json_nodes) + " JSON values";
        return false;
    }

    switch (value.type()) {
    case json::value_t::number_float:
        if (!std::isfinite(value.get_ref<const json::number_float_t&>())) {
            error = path + ": non-finite number";
            return false;
        }
        break;
    case json::value_t::string:
        if (value.get_ref<const std::string&>().size() > calibration_recipe_max_json_string_length) {
            error = path + ": string exceeds " + std::to_string(calibration_recipe_max_json_string_length) + " bytes";
            return false;
        }
        break;
    case json::value_t::array:
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (!validate_json_payload(value[i], index_path(path, i), depth + 1, nodes, error))
                return false;
        }
        break;
    case json::value_t::object:
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (it.key().size() > calibration_recipe_max_json_string_length) {
                error = path + ": member name exceeds " + std::to_string(calibration_recipe_max_json_string_length) + " bytes";
                return false;
            }
            if (!validate_json_payload(it.value(), child_path(path, it.key()), depth + 1, nodes, error))
                return false;
        }
        break;
    default: break;
    }
    return true;
}

bool read_string_member(const json& object,
                        const char* key,
                        const std::string& path,
                        std::size_t max_length,
                        bool allow_empty,
                        std::string& out,
                        std::string& error)
{
    const auto it = object.find(key);
    if (it == object.end()) {
        error = path + ": missing";
        return false;
    }
    if (!it->is_string()) {
        error = path + ": expected a string";
        return false;
    }
    out = it->get_ref<const std::string&>();
    return validate_string_value(out, path, max_length, allow_empty, error);
}

bool read_index_member(const json& object, const char* key, const std::string& path, int& out, std::string& error)
{
    const auto it = object.find(key);
    if (it == object.end()) {
        error = path + ": missing";
        return false;
    }
    if (!it->is_number_integer()) {
        error = path + ": expected an integer";
        return false;
    }

    long long value = 0;
    if (it->is_number_unsigned()) {
        const unsigned long long raw = it->get<unsigned long long>();
        if (raw > static_cast<unsigned long long>(calibration_recipe_max_slot_index)) {
            error = path + ": must be between 0 and " + std::to_string(calibration_recipe_max_slot_index);
            return false;
        }
        value = static_cast<long long>(raw);
    } else {
        value = it->get<long long>();
    }
    if (!validate_index_value(value, path, error))
        return false;
    out = static_cast<int>(value);
    return true;
}

bool validate_extension_key(const std::string& key, const std::string& path, std::string& error)
{
    if (key.empty()) {
        error = path + ": extension member name must not be empty";
        return false;
    }
    if (key.size() > calibration_recipe_max_json_string_length) {
        error = path + ": extension member name exceeds " + std::to_string(calibration_recipe_max_json_string_length) + " bytes";
        return false;
    }
    return true;
}

bool validate_extension_map(const std::map<std::string, json>& extensions,
                            const std::string& path,
                            bool (*is_reserved_member)(const std::string&),
                            std::string& error)
{
    for (const auto& entry : extensions) {
        if (!validate_extension_key(entry.first, path, error))
            return false;
        if (is_reserved_member(entry.first)) {
            error = path + ": extension member \"" + entry.first + "\" collides with a known member";
            return false;
        }
        std::size_t nodes = 0;
        if (!validate_json_payload(entry.second, child_path(path, entry.first), 0, nodes, error))
            return false;
    }
    return true;
}

bool parse_context(const json& document, CalibrationRecipeContext& context, std::string& error)
{
    const auto it = document.find("context");
    if (it == document.end()) {
        error = "context: missing";
        return false;
    }
    if (!it->is_object()) {
        error = "context: expected an object";
        return false;
    }

    if (!read_string_member(*it, "printer_preset", "context.printer_preset", calibration_recipe_max_preset_name_length, true,
                            context.printer_preset, error))
        return false;
    if (!read_string_member(*it, "process_preset", "context.process_preset", calibration_recipe_max_preset_name_length, true,
                            context.process_preset, error))
        return false;
    if (!read_string_member(*it, "filament_preset", "context.filament_preset", calibration_recipe_max_preset_name_length, true,
                            context.filament_preset, error))
        return false;
    if (!read_index_member(*it, "filament_index", "context.filament_index", context.filament_index, error))
        return false;
    if (!read_index_member(*it, "extruder_index", "context.extruder_index", context.extruder_index, error))
        return false;

    for (auto member = it->begin(); member != it->end(); ++member) {
        if (is_context_member(member.key()))
            continue;
        if (!validate_extension_key(member.key(), "context", error))
            return false;
        std::size_t nodes = 0;
        if (!validate_json_payload(member.value(), child_path("context", member.key()), 0, nodes, error))
            return false;
        context.extensions.emplace(member.key(), member.value());
    }
    return true;
}

bool parse_objects(const json& document, std::vector<CalibrationRecipeObjectRole>& objects, std::string& error)
{
    const auto it = document.find("objects");
    if (it == document.end()) {
        error = "objects: missing";
        return false;
    }
    if (!it->is_array()) {
        error = "objects: expected an array";
        return false;
    }
    if (it->size() > calibration_recipe_max_objects) {
        error = "objects: more than " + std::to_string(calibration_recipe_max_objects) + " entries";
        return false;
    }

    objects.reserve(it->size());
    for (std::size_t i = 0; i < it->size(); ++i) {
        const json& entry      = (*it)[i];
        const std::string path = index_path("objects", i);
        if (!entry.is_object()) {
            error = path + ": expected an object";
            return false;
        }

        CalibrationRecipeObjectRole object;
        if (!read_string_member(entry, "role", child_path(path, "role"), calibration_recipe_max_role_length, false, object.role, error))
            return false;
        if (!read_string_member(entry, "name", child_path(path, "name"), calibration_recipe_max_object_name_length, false, object.name,
                                error))
            return false;
        if (!read_string_member(entry, "fingerprint", child_path(path, "fingerprint"), calibration_recipe_max_fingerprint_length, false,
                                object.fingerprint, error))
            return false;

        for (auto member = entry.begin(); member != entry.end(); ++member) {
            if (is_object_member(member.key()))
                continue;
            if (!validate_extension_key(member.key(), path, error))
                return false;
            std::size_t nodes = 0;
            if (!validate_json_payload(member.value(), child_path(path, member.key()), 0, nodes, error))
                return false;
            object.extensions.emplace(member.key(), member.value());
        }
        objects.emplace_back(std::move(object));
    }
    return true;
}

} // namespace

const char* calibration_recipe_status_name(CalibrationRecipeStatus status)
{
    switch (status) {
    case CalibrationRecipeStatus::Ok: return "ok";
    case CalibrationRecipeStatus::Malformed: return "malformed";
    case CalibrationRecipeStatus::UnsupportedVersion: return "unsupported version";
    case CalibrationRecipeStatus::Invalid: return "invalid";
    }
    return "unknown";
}

CalibrationRecipeParseResult parse_calibration_recipe(std::string_view recipe_json)
{
    CalibrationRecipeParseResult result;

    if (!check_document_bounds(recipe_json, result.error))
        return result;

    json document;
    try {
        document = json::parse(recipe_json.begin(), recipe_json.end(), nullptr, false);
    } catch (const std::exception& e) {
        result.error = std::string("cannot parse JSON: ") + e.what();
        return result;
    }
    if (document.is_discarded()) {
        result.error = "not valid JSON";
        return result;
    }
    if (!document.is_object()) {
        result.error = "document is not a JSON object";
        return result;
    }

    result.status = CalibrationRecipeStatus::Invalid;

    // Check the version before anything else, so a document written by a newer schema is reported as
    // unsupported rather than as a malformed version 1 recipe.
    const auto version_it = document.find("version");
    if (version_it == document.end()) {
        result.error = "version: missing";
        return result;
    }
    if (!version_it->is_number_integer()) {
        result.error = "version: expected an integer";
        return result;
    }
    long long version = 0;
    if (version_it->is_number_unsigned()) {
        const unsigned long long raw = version_it->get<unsigned long long>();
        if (raw > static_cast<unsigned long long>(std::numeric_limits<long long>::max())) {
            result.status = CalibrationRecipeStatus::UnsupportedVersion;
            result.error  = "unsupported recipe version";
            return result;
        }
        version = static_cast<long long>(raw);
    } else {
        version = version_it->get<long long>();
    }
    if (version != calibration_recipe_version) {
        result.status = CalibrationRecipeStatus::UnsupportedVersion;
        result.error = "unsupported recipe version " + std::to_string(version) + ", expected " + std::to_string(calibration_recipe_version);
        return result;
    }

    std::size_t nodes = 0;
    if (!validate_json_payload(document, "$", 0, nodes, result.error))
        return result;

    CalibrationRecipe recipe;
    recipe.version = calibration_recipe_version;
    if (!read_string_member(document, "provider", "provider", calibration_recipe_max_provider_length, false, recipe.provider, result.error))
        return result;
    if (!read_string_member(document, "calibration_id", "calibration_id", calibration_recipe_max_calibration_id_length, false,
                            recipe.calibration_id, result.error))
        return result;
    if (!parse_context(document, recipe.context, result.error))
        return result;

    const auto parameters_it = document.find("parameters");
    if (parameters_it == document.end()) {
        result.error = "parameters: missing";
        return result;
    }
    if (!parameters_it->is_object()) {
        result.error = "parameters: expected a JSON object";
        return result;
    }
    recipe.parameters = *parameters_it;

    if (!parse_objects(document, recipe.objects, result.error))
        return result;

    for (auto member = document.begin(); member != document.end(); ++member) {
        if (is_top_level_member(member.key()))
            continue;
        if (!validate_extension_key(member.key(), "$", result.error))
            return result;
        std::size_t extension_nodes = 0;
        if (!validate_json_payload(member.value(), member.key(), 0, extension_nodes, result.error))
            return result;
        recipe.extensions.emplace(member.key(), member.value());
    }

    result.recipe = std::move(recipe);
    result.status = CalibrationRecipeStatus::Ok;
    return result;
}

CalibrationRecipeSerializeResult serialize_calibration_recipe(const CalibrationRecipe& recipe)
{
    CalibrationRecipeSerializeResult result;
    result.status = CalibrationRecipeStatus::Invalid;

    if (recipe.version != calibration_recipe_version) {
        result.status = CalibrationRecipeStatus::UnsupportedVersion;
        result.error  = "unsupported recipe version " + std::to_string(recipe.version) + ", expected " +
                        std::to_string(calibration_recipe_version);
        return result;
    }
    if (!validate_string_value(recipe.provider, "provider", calibration_recipe_max_provider_length, false, result.error))
        return result;
    if (!validate_string_value(recipe.calibration_id, "calibration_id", calibration_recipe_max_calibration_id_length, false, result.error))
        return result;

    if (!validate_string_value(recipe.context.printer_preset, "context.printer_preset", calibration_recipe_max_preset_name_length, true,
                               result.error))
        return result;
    if (!validate_string_value(recipe.context.process_preset, "context.process_preset", calibration_recipe_max_preset_name_length, true,
                               result.error))
        return result;
    if (!validate_string_value(recipe.context.filament_preset, "context.filament_preset", calibration_recipe_max_preset_name_length, true,
                               result.error))
        return result;
    if (!validate_index_value(recipe.context.filament_index, "context.filament_index", result.error))
        return result;
    if (!validate_index_value(recipe.context.extruder_index, "context.extruder_index", result.error))
        return result;
    if (!validate_extension_map(recipe.context.extensions, "context", is_context_member, result.error))
        return result;

    if (!recipe.parameters.is_object()) {
        result.error = "parameters: expected a JSON object";
        return result;
    }
    std::size_t nodes = 0;
    if (!validate_json_payload(recipe.parameters, "parameters", 0, nodes, result.error))
        return result;

    if (recipe.objects.size() > calibration_recipe_max_objects) {
        result.error = "objects: more than " + std::to_string(calibration_recipe_max_objects) + " entries";
        return result;
    }
    for (std::size_t i = 0; i < recipe.objects.size(); ++i) {
        const CalibrationRecipeObjectRole& object = recipe.objects[i];
        const std::string path                    = index_path("objects", i);
        if (!validate_string_value(object.role, child_path(path, "role"), calibration_recipe_max_role_length, false, result.error))
            return result;
        if (!validate_string_value(object.name, child_path(path, "name"), calibration_recipe_max_object_name_length, false, result.error))
            return result;
        if (!validate_string_value(object.fingerprint, child_path(path, "fingerprint"), calibration_recipe_max_fingerprint_length, false,
                                   result.error))
            return result;
        if (!validate_extension_map(object.extensions, path, is_object_member, result.error))
            return result;
    }
    if (!validate_extension_map(recipe.extensions, "$", is_top_level_member, result.error))
        return result;

    json document              = json::object();
    document["version"]        = recipe.version;
    document["provider"]       = recipe.provider;
    document["calibration_id"] = recipe.calibration_id;

    json context = json::object();
    for (const auto& entry : recipe.context.extensions)
        context[entry.first] = entry.second;
    context["printer_preset"]  = recipe.context.printer_preset;
    context["process_preset"]  = recipe.context.process_preset;
    context["filament_preset"] = recipe.context.filament_preset;
    context["filament_index"]  = recipe.context.filament_index;
    context["extruder_index"]  = recipe.context.extruder_index;
    document["context"]        = std::move(context);

    document["parameters"] = recipe.parameters;

    json objects = json::array();
    for (const CalibrationRecipeObjectRole& object : recipe.objects) {
        json entry = json::object();
        for (const auto& extension : object.extensions)
            entry[extension.first] = extension.second;
        entry["role"]        = object.role;
        entry["name"]        = object.name;
        entry["fingerprint"] = object.fingerprint;
        objects.emplace_back(std::move(entry));
    }
    document["objects"] = std::move(objects);

    for (const auto& entry : recipe.extensions)
        document[entry.first] = entry.second;

    nodes = 0;
    if (!validate_json_payload(document, "$", 0, nodes, result.error))
        return result;

    std::string text;
    try {
        text = document.dump();
    } catch (const std::exception& e) {
        result.error = std::string("cannot serialize JSON: ") + e.what();
        return result;
    }
    if (text.size() > calibration_recipe_max_bytes) {
        result.error = "document is " + std::to_string(text.size()) + " bytes, over the " + std::to_string(calibration_recipe_max_bytes) +
                       " byte limit";
        return result;
    }

    result.json   = std::move(text);
    result.status = CalibrationRecipeStatus::Ok;
    return result;
}

} // namespace Slic3r
