#pragma once

#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Slic3r { namespace GUI {

// A bounded declarative description of the objects a calibration plugin wants the host to add to
// the project. This layer only parses and validates; it never resolves a preset, touches Plater or
// mutates the document it is given. Applying a plan is a separate host step.
//
// The JSON shape is:
//   {"objects": [{"role": "...", "name": "...",
//                 "vertices": [[x, y, z], ...],
//                 "triangles": [[i, j, k], ...],
//                 "translation": [x, y, z],        // optional, defaults to zero
//                 "print_flow_ratio": 1.0}]}       // optional
//
// Unknown members, missing members, wrong JSON types, non-finite numbers and values over the
// bounds below are rejected rather than clamped. Roles and names are unique across the plan and
// must not contain C0 control bytes or DEL, which project object names cannot round-trip safely.
// Every object must carry at least three vertices and one triangle, and every triangle must use
// three distinct in-range indices.
inline constexpr std::size_t plugin_calibration_plan_max_objects = 64;
inline constexpr std::size_t plugin_calibration_plan_max_role_length = 128;
inline constexpr std::size_t plugin_calibration_plan_max_name_length = 1024;

// A calibration specimen is generated geometry, not an imported production model. These limits keep
// a plan small enough to validate and stage cheaply while leaving room for detailed test objects.
inline constexpr std::size_t plugin_calibration_plan_max_vertices_per_object = 25'000;
inline constexpr std::size_t plugin_calibration_plan_max_triangles_per_object = 50'000;
inline constexpr std::size_t plugin_calibration_plan_max_total_vertices = 50'000;
inline constexpr std::size_t plugin_calibration_plan_max_total_triangles = 100'000;

// Coordinates and translations are in millimetres. The bound is far above any printable volume but
// keeps downstream bounding boxes and transforms away from float overflow.
inline constexpr double plugin_calibration_plan_max_coordinate_abs = 1'000'000.0;
inline constexpr double plugin_calibration_plan_max_translation_abs = 1'000'000.0;

// The safe range for an object-level flow override. Values are multipliers of the filament flow and
// must be positive and finite; the host never clamps an out-of-range request.
inline constexpr double plugin_calibration_plan_min_flow_ratio = 0.01;
inline constexpr double plugin_calibration_plan_max_flow_ratio = 10.0;

// Document-level bounds applied before and after parsing. The byte and nesting bounds reject an
// oversized or deeply nested document without recursing through it; the node bound keeps the parsed
// tree small. The depth limit counts containers, with the root object as level one, and applies the
// same way to text and already parsed JSON.
inline constexpr std::size_t plugin_calibration_plan_max_document_bytes = 32 * 1024 * 1024;
inline constexpr std::size_t plugin_calibration_plan_max_json_depth = 16;
inline constexpr std::size_t plugin_calibration_plan_max_json_nodes = 1'000'000;
inline constexpr std::size_t plugin_calibration_plan_max_json_string_length = 4096;

// One mesh vertex. Kept as a plain owned triple so the plan has no dependency on Eigen or the mesh
// classes; a consumer can copy it into Vec3d when it builds the ModelObject.
using PluginCalibrationPoint = std::array<double, 3>;

// One triangle, indexing into the owning object's vertices. The parser guarantees that the three
// indices are in range and distinct.
using PluginCalibrationTriangle = std::array<std::uint32_t, 3>;

struct PluginCalibrationObject
{
    std::string role;
    std::string name;
    std::vector<PluginCalibrationPoint> vertices;
    std::vector<PluginCalibrationTriangle> triangles;
    PluginCalibrationPoint translation{0.0, 0.0, 0.0};
    // Absent means the host keeps the object's inherited flow ratio.
    std::optional<double> print_flow_ratio;
};

struct PluginCalibrationPlan
{
    std::vector<PluginCalibrationObject> objects;
};

enum class PluginCalibrationPlanStatus {
    // The document parsed and satisfies the contract.
    Ok,
    // Not JSON, not a JSON object, or outside the document-level text or nesting bound.
    Malformed,
    // A JSON object that violates the plan contract: missing or unknown members, wrong types,
    // duplicate roles or names, invalid mesh indices, or values over a bound.
    Invalid,
};

// Stable, human-readable name for logs and error messages. Returns a constant string.
const char* plugin_calibration_plan_status_name(PluginCalibrationPlanStatus status);

struct PluginCalibrationPlanParseResult
{
    PluginCalibrationPlanStatus status = PluginCalibrationPlanStatus::Malformed;
    // Empty when status is Ok; otherwise a short description that names the offending member.
    std::string error;
    // Meaningful only when status is Ok. A rejected document never exposes a partially built plan.
    PluginCalibrationPlan plan;

    bool ok() const { return status == PluginCalibrationPlanStatus::Ok; }
};

// Parse and validate a plan document. The input is only read. Invalid JSON is reported as
// Malformed; a valid JSON object that violates the plan contract is reported as Invalid.
PluginCalibrationPlanParseResult parse_plugin_calibration_plan(std::string_view json_text);

// Validate an already parsed document. Useful when a caller receives JSON from the plugin bridge
// rather than text. The document is not modified. A non-object is reported as Malformed.
PluginCalibrationPlanParseResult validate_plugin_calibration_plan(const nlohmann::json& document);

}} // namespace Slic3r::GUI
