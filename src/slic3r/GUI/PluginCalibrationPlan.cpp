#include "PluginCalibrationPlan.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

using json = nlohmann::json;

constexpr std::size_t kMaxDisplayedPath = 192;

std::string clamp_path(std::string path)
{
    if (path.size() > kMaxDisplayedPath) {
        path.resize(kMaxDisplayedPath);
        path += "...";
    }
    return path;
}

std::string member_path(const std::string& parent, const std::string& key)
{
    std::string path = parent;
    if (!path.empty())
        path += '.';
    path += key;
    return clamp_path(std::move(path));
}

std::string index_path(const std::string& parent, std::size_t index)
{
    return clamp_path(parent + '[' + std::to_string(index) + ']');
}

std::string decimal(double value)
{
    // std::to_string gives a plain decimal for the small integral and two-decimal limits used in
    // error messages, rather than std::ostringstream's exponent form.
    return std::to_string(value);
}

bool is_known_top_level_member(const std::string& key)
{ return key == "objects"; }

bool is_known_object_member(const std::string& key)
{
    return key == "role" || key == "name" || key == "vertices" || key == "triangles" || key == "translation" ||
           key == "print_flow_ratio";
}

// The parser must not recurse into arbitrarily nested input: a small document can still nest deeply
// enough to exhaust the stack. Scan the text before handing it to nlohmann, ignoring brackets inside
// strings. The counter includes the root container, matching check_container_depth().
bool check_text_bounds(std::string_view text, std::string& error)
{
    if (text.size() > plugin_calibration_plan_max_document_bytes) {
        error = "document is " + std::to_string(text.size()) + " bytes, over the " +
                std::to_string(plugin_calibration_plan_max_document_bytes) + " byte limit";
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
            if (++depth > plugin_calibration_plan_max_json_depth) {
                error = "JSON nesting exceeds " + std::to_string(plugin_calibration_plan_max_json_depth) + " levels";
                return false;
            }
        } else if ((c == '}' || c == ']') && depth > 0) {
            --depth;
        }
    }
    return true;
}

// The text scanner counts containers from the root object down. Apply the same limit to the parsed
// form by checking array/object nodes rather than scalar leaves: a scalar inside the deepest allowed
// container must not be charged one extra level, and an empty array/object at the next level must
// still be rejected.
bool check_container_depth(std::size_t depth, const std::string& path, std::string& error)
{
    if (depth >= plugin_calibration_plan_max_json_depth) {
        error = path + ": nested deeper than " + std::to_string(plugin_calibration_plan_max_json_depth) + " levels";
        return false;
    }
    return true;
}

// Bounds a parsed subtree: nesting, node count, string length and finite numbers. The plan fields
// are interpreted separately; this keeps any unknown or extra data from bypassing the document
// limits or introducing values JSON cannot carry portably.
bool validate_json_bounds(const json& value,
                          const std::string& path,
                          std::size_t depth,
                          std::size_t& nodes,
                          std::string& error)
{
    if (++nodes > plugin_calibration_plan_max_json_nodes) {
        error = path + ": more than " + std::to_string(plugin_calibration_plan_max_json_nodes) + " JSON values";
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
        if (value.get_ref<const std::string&>().size() > plugin_calibration_plan_max_json_string_length) {
            error = path + ": string exceeds " + std::to_string(plugin_calibration_plan_max_json_string_length) + " bytes";
            return false;
        }
        break;
    case json::value_t::array:
        if (!check_container_depth(depth, path, error))
            return false;
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (!validate_json_bounds(value[i], index_path(path, i), depth + 1, nodes, error))
                return false;
        }
        break;
    case json::value_t::object:
        if (!check_container_depth(depth, path, error))
            return false;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (it.key().size() > plugin_calibration_plan_max_json_string_length) {
                error = path + ": member name exceeds " + std::to_string(plugin_calibration_plan_max_json_string_length) + " bytes";
                return false;
            }
            if (!validate_json_bounds(it.value(), member_path(path, it.key()), depth + 1, nodes, error))
                return false;
        }
        break;
    default: break;
    }
    return true;
}

bool contains_control_character(const std::string& value)
{
    for (const char raw : value) {
        const auto byte = static_cast<unsigned char>(raw);
        if (byte < 0x20 || byte == 0x7F)
            return true;
    }
    return false;
}

bool read_required_string(const json& object,
                          const char* key,
                          const std::string& object_path,
                          std::size_t max_length,
                          std::string& out,
                          std::string& error)
{
    const std::string path = member_path(object_path, key);
    const auto        it   = object.find(key);
    if (it == object.end()) {
        error = path + ": missing";
        return false;
    }
    if (!it->is_string()) {
        error = path + ": expected a string";
        return false;
    }
    out = it->get_ref<const std::string&>();
    if (out.empty()) {
        error = path + ": must not be empty";
        return false;
    }
    // NUL and other C0/DEL bytes cannot be shown or round-tripped safely through a project object
    // name: wxWidgets truncates or mangles them, which can make two distinct roles collide.
    if (contains_control_character(out)) {
        error = path + ": must not contain control characters (0x00-0x1F or 0x7F)";
        return false;
    }
    if (out.size() > max_length) {
        error = path + ": exceeds " + std::to_string(max_length) + " bytes";
        return false;
    }
    return true;
}

bool read_coordinate(const json& value, const std::string& path, double max_abs, double& out, std::string& error)
{
    if (!value.is_number()) {
        error = path + ": expected a number";
        return false;
    }
    const double coordinate = value.get<double>();
    if (!std::isfinite(coordinate)) {
        error = path + ": must be a finite number";
        return false;
    }
    if (std::abs(coordinate) > max_abs) {
        error = path + ": magnitude exceeds " + decimal(max_abs) + " mm";
        return false;
    }
    out = coordinate;
    return true;
}

bool parse_vertices(const json& value, const std::string& path, std::vector<PluginCalibrationPoint>& out, std::string& error)
{
    if (!value.is_array()) {
        error = path + ": expected an array";
        return false;
    }
    if (value.size() < 3) {
        error = path + ": must contain at least 3 vertices";
        return false;
    }
    if (value.size() > plugin_calibration_plan_max_vertices_per_object) {
        error = path + ": more than " + std::to_string(plugin_calibration_plan_max_vertices_per_object) + " vertices";
        return false;
    }

    out.clear();
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        const std::string vertex_path = index_path(path, i);
        const json&       vertex      = value[i];
        if (!vertex.is_array()) {
            error = vertex_path + ": expected an array of 3 numbers";
            return false;
        }
        if (vertex.size() != 3) {
            error = vertex_path + ": expected exactly 3 numbers, got " + std::to_string(vertex.size());
            return false;
        }

        PluginCalibrationPoint point{};
        for (std::size_t axis = 0; axis < point.size(); ++axis) {
            if (!read_coordinate(vertex[axis], index_path(vertex_path, axis),
                                 plugin_calibration_plan_max_coordinate_abs, point[axis], error))
                return false;
        }
        out.push_back(point);
    }
    return true;
}

bool read_mesh_index(const json& value,
                     const std::string& path,
                     std::size_t vertex_count,
                     std::uint32_t& out,
                     std::string& error)
{
    if (!value.is_number_integer()) {
        error = path + ": expected an integer index";
        return false;
    }

    unsigned long long index = 0;
    if (value.is_number_unsigned()) {
        index = value.get<unsigned long long>();
    } else {
        const long long signed_index = value.get<long long>();
        if (signed_index < 0) {
            error = path + ": index " + std::to_string(signed_index) + " is negative";
            return false;
        }
        index = static_cast<unsigned long long>(signed_index);
    }

    if (index >= vertex_count) {
        error = path + ": index " + std::to_string(index) + " is out of range; vertex count is " +
                std::to_string(vertex_count);
        return false;
    }
    // vertex_count is capped by plugin_calibration_plan_max_vertices_per_object, well below uint32_t.
    out = static_cast<std::uint32_t>(index);
    return true;
}

bool parse_triangles(const json& value,
                     const std::string& path,
                     std::size_t vertex_count,
                     std::vector<PluginCalibrationTriangle>& out,
                     std::string& error)
{
    if (!value.is_array()) {
        error = path + ": expected an array";
        return false;
    }
    if (value.empty()) {
        error = path + ": must contain at least 1 triangle";
        return false;
    }
    if (value.size() > plugin_calibration_plan_max_triangles_per_object) {
        error = path + ": more than " + std::to_string(plugin_calibration_plan_max_triangles_per_object) + " triangles";
        return false;
    }

    out.clear();
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        const std::string triangle_path = index_path(path, i);
        const json&       triangle      = value[i];
        if (!triangle.is_array()) {
            error = triangle_path + ": expected an array of 3 integers";
            return false;
        }
        if (triangle.size() != 3) {
            error = triangle_path + ": expected exactly 3 integers, got " + std::to_string(triangle.size());
            return false;
        }

        PluginCalibrationTriangle indices{};
        for (std::size_t corner = 0; corner < indices.size(); ++corner) {
            if (!read_mesh_index(triangle[corner], index_path(triangle_path, corner), vertex_count, indices[corner], error))
                return false;
        }
        if (indices[0] == indices[1] || indices[1] == indices[2] || indices[0] == indices[2]) {
            error = triangle_path + ": triangle indices must be distinct";
            return false;
        }
        out.push_back(indices);
    }
    return true;
}

bool parse_translation(const json& value,
                       const std::string& path,
                       PluginCalibrationPoint& out,
                       std::string& error)
{
    if (!value.is_array()) {
        error = path + ": expected an array of 3 numbers";
        return false;
    }
    if (value.size() != 3) {
        error = path + ": expected exactly 3 numbers, got " + std::to_string(value.size());
        return false;
    }

    PluginCalibrationPoint translation{};
    for (std::size_t axis = 0; axis < translation.size(); ++axis) {
        if (!read_coordinate(value[axis], index_path(path, axis),
                             plugin_calibration_plan_max_translation_abs, translation[axis], error))
            return false;
    }
    out = translation;
    return true;
}

bool parse_flow_ratio(const json& object, const std::string& object_path, std::optional<double>& out, std::string& error)
{
    const auto it = object.find("print_flow_ratio");
    if (it == object.end())
        return true;

    const std::string path = member_path(object_path, "print_flow_ratio");
    if (!it->is_number()) {
        error = path + ": expected a number";
        return false;
    }

    const double flow_ratio = it->get<double>();
    if (!std::isfinite(flow_ratio)) {
        error = path + ": must be a finite number";
        return false;
    }
    if (flow_ratio < plugin_calibration_plan_min_flow_ratio || flow_ratio > plugin_calibration_plan_max_flow_ratio) {
        error = path + ": must be between " + decimal(plugin_calibration_plan_min_flow_ratio) + " and " +
                decimal(plugin_calibration_plan_max_flow_ratio);
        return false;
    }
    out = flow_ratio;
    return true;
}

struct ParseState
{
    std::size_t total_vertices  = 0;
    std::size_t total_triangles = 0;
    std::unordered_set<std::string> roles;
    std::unordered_set<std::string> names;
};

bool parse_object(const json& value,
                  std::size_t index,
                  ParseState& state,
                  PluginCalibrationObject& out,
                  std::string& error)
{
    const std::string object_path = index_path("objects", index);
    if (!value.is_object()) {
        error = object_path + ": expected a JSON object";
        return false;
    }

    for (auto it = value.begin(); it != value.end(); ++it) {
        if (!is_known_object_member(it.key())) {
            error = object_path + ": unknown object member \"" + it.key() + "\"";
            return false;
        }
    }

    if (!read_required_string(value, "role", object_path, plugin_calibration_plan_max_role_length, out.role, error))
        return false;
    if (!read_required_string(value, "name", object_path, plugin_calibration_plan_max_name_length, out.name, error))
        return false;

    if (!state.roles.insert(out.role).second) {
        error = member_path(object_path, "role") + ": duplicate role \"" + out.role + "\"";
        return false;
    }
    if (!state.names.insert(out.name).second) {
        error = member_path(object_path, "name") + ": duplicate name \"" + out.name + "\"";
        return false;
    }

    const std::string vertices_path = member_path(object_path, "vertices");
    const auto        vertices_it   = value.find("vertices");
    if (vertices_it == value.end()) {
        error = vertices_path + ": missing";
        return false;
    }
    if (!parse_vertices(*vertices_it, vertices_path, out.vertices, error))
        return false;

    const std::string triangles_path = member_path(object_path, "triangles");
    const auto        triangles_it   = value.find("triangles");
    if (triangles_it == value.end()) {
        error = triangles_path + ": missing";
        return false;
    }
    if (!parse_triangles(*triangles_it, triangles_path, out.vertices.size(), out.triangles, error))
        return false;

    const auto translation_it = value.find("translation");
    if (translation_it != value.end() &&
        !parse_translation(*translation_it, member_path(object_path, "translation"), out.translation, error))
        return false;

    if (!parse_flow_ratio(value, object_path, out.print_flow_ratio, error))
        return false;

    if (out.vertices.size() > plugin_calibration_plan_max_total_vertices - state.total_vertices) {
        error = "objects: total vertices exceed the " + std::to_string(plugin_calibration_plan_max_total_vertices) +
                " limit";
        return false;
    }
    if (out.triangles.size() > plugin_calibration_plan_max_total_triangles - state.total_triangles) {
        error = "objects: total triangles exceed the " + std::to_string(plugin_calibration_plan_max_total_triangles) +
                " limit";
        return false;
    }
    state.total_vertices += out.vertices.size();
    state.total_triangles += out.triangles.size();
    return true;
}

} // namespace

const char* plugin_calibration_plan_status_name(PluginCalibrationPlanStatus status)
{
    switch (status) {
    case PluginCalibrationPlanStatus::Ok: return "ok";
    case PluginCalibrationPlanStatus::Malformed: return "malformed";
    case PluginCalibrationPlanStatus::Invalid: return "invalid";
    }
    return "unknown";
}

PluginCalibrationPlanParseResult parse_plugin_calibration_plan(std::string_view json_text)
{
    PluginCalibrationPlanParseResult result;

    if (!check_text_bounds(json_text, result.error))
        return result;

    json document;
    try {
        document = json::parse(json_text.begin(), json_text.end(), nullptr, false);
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

    return validate_plugin_calibration_plan(document);
}

PluginCalibrationPlanParseResult validate_plugin_calibration_plan(const nlohmann::json& document)
{
    PluginCalibrationPlanParseResult result;

    if (!document.is_object()) {
        result.error = "document is not a JSON object";
        return result;
    }

    result.status = PluginCalibrationPlanStatus::Invalid;

    std::size_t nodes = 0;
    if (!validate_json_bounds(document, "$", 0, nodes, result.error))
        return result;

    for (auto it = document.begin(); it != document.end(); ++it) {
        if (!is_known_top_level_member(it.key())) {
            result.error = "unknown plan member \"" + it.key() + "\"";
            return result;
        }
    }

    const auto objects_it = document.find("objects");
    if (objects_it == document.end()) {
        result.error = "objects: missing";
        return result;
    }
    if (!objects_it->is_array()) {
        result.error = "objects: expected an array";
        return result;
    }
    if (objects_it->empty() || objects_it->size() > plugin_calibration_plan_max_objects) {
        result.error = "objects: must contain between 1 and " + std::to_string(plugin_calibration_plan_max_objects) +
                       " objects";
        return result;
    }

    PluginCalibrationPlan plan;
    plan.objects.reserve(objects_it->size());

    ParseState state;
    for (std::size_t i = 0; i < objects_it->size(); ++i) {
        PluginCalibrationObject object;
        if (!parse_object((*objects_it)[i], i, state, object, result.error))
            return result;
        plan.objects.push_back(std::move(object));
    }

    result.plan   = std::move(plan);
    result.status = PluginCalibrationPlanStatus::Ok;
    return result;
}

}} // namespace Slic3r::GUI
