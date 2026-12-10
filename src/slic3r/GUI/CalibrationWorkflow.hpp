#pragma once

#include "libslic3r/CalibrationRecipe.hpp"
#include "libslic3r/CalibrationRequest.hpp"

#include "slic3r/GUI/Operations/Outcome.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

class Model;
class ModelObject;
class PresetBundle;

namespace GUI {

class Plater;
struct PluginCalibrationPlan;

// Host-side result of preparing one desktop calibration. InvalidRequest means the codec or the
// printer-dependent checks refused the request before the project was touched. The other values
// mirror Plater::CalibrationOutcome exactly.
enum class CalibrationPreparationStatus {
    InvalidRequest,
    Cancelled,
    Failed,
    Prepared,
};

// Object-role extension members written into CalibrationRecipeObjectRole::extensions. The role's
// opaque `fingerprint` is a content hash of the object and is what resume verification recomputes;
// the backup id is recorded for hosts that can read it without allocating one, but resume does not
// treat it as sufficient identity on its own.
inline constexpr const char* kCalibrationObjectBackupIdMember           = "orca.backup_id";
inline constexpr const char* kCalibrationObjectGeometryHashMember       = "orca.geometry_hash";
inline constexpr const char* kCalibrationObjectFingerprintVersionMember = "orca.fingerprint_version";
inline constexpr int         calibration_object_fingerprint_version     = 4;

// Recipe-level object-role metadata. It makes role completeness and the verification scope part of
// the document, so an incomplete or unsupported snapshot cannot look valid after a reload.
inline constexpr const char* kCalibrationObjectRolesMember            = "orca.object_roles";
inline constexpr int         calibration_object_roles_version         = 1;
// The exact fields calibration_object_fingerprint covers. Resume accepts only this scope; a recipe
// with a different scope is unsupported rather than interpreted with weaker verification.
inline constexpr const char* calibration_object_verification_scope =
    "geometry_relative,volume_anchor,instances,object_config,volume_config,layer_config,layer_height_profile,auto_drop_z_normalized";

// Recipe-context snapshot. It records stable hashes of the edited printer/process/filament presets
// and the explicit nozzle/bed values, so resume does not rely on names alone.
inline constexpr const char* kCalibrationContextSnapshotMember = "orca.context_snapshot";
inline constexpr int         calibration_context_snapshot_version = 1;

struct CalibrationPreparationResult
{
    CalibrationPreparationStatus status = CalibrationPreparationStatus::InvalidRequest;
    // Why the request was refused or the test could not be prepared. Empty for Cancelled and Prepared.
    std::string error;

    // Set only when status == Prepared and the recipe was both built and written to
    // Model::calibration_recipe. The object roles are present even when `objects_complete` is false;
    // the missing or ambiguous identities are named in `limitations`.
    std::optional<CalibrationRecipe> recipe;
    // Exact JSON written to Model::calibration_recipe; empty when no recipe was stored.
    std::string recipe_json;

    // False when one or more generated objects could not be given a stable recipe identity. The
    // same flag and the recipe-level metadata are persisted in the recipe, so resume fails closed.
    bool objects_complete = false;
    // Why an object role was omitted, or why two roles cannot be told apart. Never a substitute for
    // verifying a stored role against the live model.
    std::vector<std::string> limitations;

    bool prepared() const { return status == CalibrationPreparationStatus::Prepared; }
};

// The single host dispatch entry for a desktop calibration request, shared by GUI callers and
// automation. It:
//   1. validates the request's structure with the CalibrationRequest codec;
//   2. validates the selected filament and extruder against the current bundle using the same
//      selectable range as the calibration dialogs, and the printer-dependent ranges through the
//      registered Calibration's check;
//   3. asks the registered Calibration for that id to call the exact Plater::calib_* method with
//      `prompts` unchanged, so the normal new-project prompts, preset handling, print behavior and
//      G-code are preserved;
//   4. only when that method returns Prepared, encodes the request's original parameters (before any
//      per-test unit conversion), records the prompt-resolved pre-calibration context captured by
//      Plater's post-new_project hook, records the generated objects' roles and persisted role
//      completeness, and stores the versioned recipe in Model::calibration_recipe.
// On InvalidRequest, Cancelled or Failed the project's calibration recipe is not modified.
CalibrationPreparationResult prepare_calibration(Plater& plater, const CalibrationRequest& request,
                                                 Ops::Prompts prompts = Ops::Prompts::Ask);

CalibrationPreparationResult prepare_plugin_calibration_plan(Plater& plater, const std::string& provider,
                                                            const std::string& id, const nlohmann::json& parameters,
                                                            const PluginCalibrationPlan& plan, Ops::Prompts prompts);
nlohmann::json plugin_calibration_context(const PresetBundle& bundle);

// Host-defined content fingerprint of one generated object. Mesh geometry is hashed relative to the
// volume's first vertex, volume placement as the linear part plus the object-space anchor of that
// vertex, instance rotation/scale plus XY placement, object/volume configuration, layer config ranges,
// and the layer height profile. Mesh recentering and auto-drop Z re-seating are normalized, not claimed
// as exact round trips. It deliberately does not hash the object name or a runtime ObjectID. The
// algorithm is versioned; resume accepts only the version and scope declared by this build. This
// function only reads the object and allocates no ids.
std::string calibration_object_fingerprint(const ModelObject& object);

// Why a stored calibration recipe cannot be resumed as-is. Every issue is blocking; `detail` names
// the preset, object or member that failed so the host UI can explain the unavailability.
enum class CalibrationResumeIssueCode {
    NoRecipe,
    MalformedRecipe,
    UnsupportedRecipeVersion,
    InvalidRecipe,
    UnknownProvider,
    UnknownCalibrationId,
    InvalidParameters,
    UnsupportedShaperType,
    InputShapingAxesMismatch,
    TemperatureBoundUnavailable,
    TemperatureExceedsFilamentRange,
    MissingContextSnapshot,
    UnsupportedContextVerification,
    EffectiveConfigMismatch,
    UnsavedPresetChanges,
    ProjectEmbeddedPresetContext,
    PrinterConfigMismatch,
    ProcessConfigMismatch,
    FilamentConfigMismatch,
    NozzleConfigMismatch,
    BedConfigMismatch,
    ProjectMappingMismatch,
    MissingObjectRoleMetadata,
    UnsupportedObjectRoleVerification,
    IncompleteObjectRoles,
    ObjectCountMismatch,
    ObjectTargetMissing,
    ObjectTargetDuplicate,
    PrinterPresetMismatch,
    ProcessPresetMismatch,
    FilamentPresetMismatch,
    FilamentIndexInvalid,
    ExtruderIndexInvalid,
};

struct CalibrationResumeIssue
{
    CalibrationResumeIssueCode code = CalibrationResumeIssueCode::NoRecipe;
    std::string                detail;
};

// Stable name for logs and host UI. Returns a constant string.
const char* calibration_resume_issue_code_name(CalibrationResumeIssueCode code);

struct CalibrationResumeInspection
{
    // Exact copy of Model::calibration_recipe. Inspect never modifies the model or this string.
    std::string recipe_json;
    // Present only when the document parsed as the supported recipe format.
    std::optional<CalibrationRecipe> recipe;
    // Present only when the document parsed and its parameters decoded for its exact calibration id.
    std::optional<CalibrationRequest> request;
    // True only after an exact plugin provider and its supported recipe version were resolved.
    bool plugin_request = false;
    // Blocking reasons. Empty means the recipe and the currently selected trusted context match.
    std::vector<CalibrationResumeIssue> issues;
    // The verification scope declared by the recipe, when its object-role metadata was accepted.
    std::string verification_scope;
    // This build never claims full verification. Kept explicit so callers cannot mistake a ready
    // inspection for proof that every possible project edit was checked.
    bool full_verification = false;
    // Non-blocking, host-facing limits of this snapshot. They are never a reason to claim that edits
    // outside the recorded scope were verified.
    std::vector<std::string> limitations;
    // Non-blocking portability notes, for example an embedded preset that was renamed but still has
    // equivalent effective settings. Never a substitute for the blocking issues above.
    std::vector<std::string> warnings;
    // For each recipe object, the matched live Model::objects index; same order as recipe->objects.
    // size_t(-1) means the role could not be matched uniquely.
    std::vector<std::size_t> matched_object_indices;

    bool available() const { return issues.empty() && recipe.has_value() && (request.has_value() || plugin_request); }
};

// Reads `model.calibration_recipe` and validates it against the current bundle without changing the
// model, recipe bytes or print state. It parses the recipe, requires the exact built-in provider and
// a known calibration id, decodes the request, applies the untrusted-resume value ceiling, validates
// the printer-specific shaper token, compares the selected trusted printer/process/filament settings
// and project mapping (identity-only preset metadata is ignored), checks the filament/extruder
// indexes, validates the temperature test against the selected filament/extruder temperature bound,
// and verifies every object role by recomputing content fingerprints. Relevant unsaved preset
// changes and project-embedded selected presets block before any project replacement; no automatic
// discard is performed. It never allocates an Orca backup id, never resolves by name or runtime
// ObjectID, and rejects missing, duplicate or modified object targets. Preset-name and config-layout
// differences that do not change effective settings are reported as non-blocking warnings. The caller
// must still obtain explicit user confirmation before executing.
CalibrationResumeInspection inspect_calibration_resume(const Model& model, const PresetBundle& bundle);

// Executes a previously inspected recipe only after the caller's explicit user confirmation. It
// re-inspects immediately before preparation and refuses if the recipe bytes or the currently
// selected trusted context changed: printer/process/filament configs, explicit nozzle/bed values or
// project filament mapping. Dirty relevant presets and project-embedded selected presets are refused
// before any project replacement because the normal new-project prompt could otherwise change the
// context. On success it uses the ordinary preparation path with Ops::Prompts::Ask, so the normal
// project save/discard/cancel prompt is preserved. It never applies or replays recipe configuration,
// saves presets, or falls back to a plugin provider.
CalibrationPreparationResult execute_calibration_resume(Plater& plater, const CalibrationResumeInspection& inspection,
                                                        bool user_confirmed);

} // namespace GUI
} // namespace Slic3r
