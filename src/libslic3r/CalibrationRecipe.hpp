#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace Slic3r {

// Version of the calibration recipe document understood by this build. A document with a different
// version is reported as unsupported and is never reinterpreted as this version.
inline constexpr int calibration_recipe_version = 1;

// Bounds enforced by both the parser and the serializer. A recipe is small data describing a test,
// not a general JSON document store, so both the text and the in-memory values are bounded.
inline constexpr std::size_t calibration_recipe_max_bytes                 = 1024 * 1024;
inline constexpr std::size_t calibration_recipe_max_json_depth            = 32;
inline constexpr std::size_t calibration_recipe_max_json_nodes            = 65536;
inline constexpr std::size_t calibration_recipe_max_json_string_length    = 65536;
inline constexpr std::size_t calibration_recipe_max_provider_length       = 256;
inline constexpr std::size_t calibration_recipe_max_calibration_id_length = 256;
inline constexpr std::size_t calibration_recipe_max_preset_name_length    = 512;
inline constexpr std::size_t calibration_recipe_max_objects               = 4096;
inline constexpr std::size_t calibration_recipe_max_role_length           = 128;
inline constexpr std::size_t calibration_recipe_max_object_name_length    = 1024;
inline constexpr std::size_t calibration_recipe_max_fingerprint_length    = 512;
inline constexpr int calibration_recipe_max_slot_index                    = 4095;

enum class CalibrationRecipeStatus {
    // The document was parsed/serialized and satisfies the contract.
    Ok,
    // Not JSON, not a JSON object, or outside the document-level bounds (size, nesting, encoding).
    Malformed,
    // A structurally valid document whose version this build does not implement.
    UnsupportedVersion,
    // A version 1 document that violates the recipe contract: missing or wrong-typed fields,
    // empty identifiers, out-of-range indexes, non-finite numbers, or data over a field bound.
    Invalid,
};

// Stable, human-readable name for logs and error messages. Returns a constant string.
const char* calibration_recipe_status_name(CalibrationRecipeStatus status);

// Snapshot of the preset selection the calibration was prepared against. Preset names are recorded
// for display and for the host to compare with its current selection; this type never loads or
// resolves a preset. Indexes are 0-based and select the filament and extruder the test prints with.
struct CalibrationRecipeContext
{
    std::string printer_preset;
    std::string process_preset;
    std::string filament_preset;
    int filament_index = 0;
    int extruder_index = 0;

    // Members this build does not know, preserved verbatim so a forward-written document is not
    // narrowed by a round trip through an older build.
    std::map<std::string, nlohmann::json> extensions;
};

// Stable reference to an object the calibration generated. `role` is the calibration-defined role
// (for example "pa_line"), `name` is the object name as stored in the project, and `fingerprint` is
// opaque host-defined identity data (for example a hash of geometry and settings). The recipe
// records all three; it never resolves an object by name alone and never verifies the fingerprint.
// Deciding whether a live object still matches this reference is host work.
struct CalibrationRecipeObjectRole
{
    std::string role;
    std::string name;
    std::string fingerprint;

    // Members this build does not know, preserved verbatim.
    std::map<std::string, nlohmann::json> extensions;
};

struct CalibrationRecipe
{
    int version = calibration_recipe_version;
    std::string provider;       // Exact provider identity; not a display name and not normalized.
    std::string calibration_id; // Exact, stable calibration identifier.

    CalibrationRecipeContext context;

    // Calibration-specific parameters. Opaque to this layer: an object whose meaning belongs to the
    // calibration that wrote it. Unknown members are preserved, and non-finite numbers are rejected.
    nlohmann::json parameters = nlohmann::json::object();

    std::vector<CalibrationRecipeObjectRole> objects;

    // Top-level members this build does not know, preserved verbatim.
    std::map<std::string, nlohmann::json> extensions;
};

struct CalibrationRecipeParseResult
{
    CalibrationRecipeStatus status = CalibrationRecipeStatus::Malformed;
    // Empty when status is Ok; otherwise a short description that may name the offending member.
    std::string error;
    // Meaningful only when status is Ok. Partial data from a rejected document is not exposed.
    CalibrationRecipe recipe;

    bool ok() const { return status == CalibrationRecipeStatus::Ok; }
};

struct CalibrationRecipeSerializeResult
{
    CalibrationRecipeStatus status = CalibrationRecipeStatus::Invalid;
    std::string error;
    // Meaningful only when status is Ok.
    std::string json;

    bool ok() const { return status == CalibrationRecipeStatus::Ok; }
};

// Parse a recipe document. The input is only read; the caller's string (for example
// Model::calibration_recipe) is never modified or cleared. Parsing performs no I/O, resolves no
// provider, and verifies no object. An unknown provider still parses as Ok with the provider string
// preserved exactly, so the host can distinguish an unknown provider from an unknown version.
CalibrationRecipeParseResult parse_calibration_recipe(std::string_view recipe_json);

// Serialize a recipe. Unknown version -> UnsupportedVersion; contract violations -> Invalid.
// Extensions are written back unchanged. An extension whose name collides with a known member is
// rejected rather than silently overwriting known data.
CalibrationRecipeSerializeResult serialize_calibration_recipe(const CalibrationRecipe& recipe);

} // namespace Slic3r
