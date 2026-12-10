#include "CalibrationWorkflow.hpp"

#include "CalibrationRegistry.hpp"
#include "GUI_App.hpp"
#include "Plater.hpp"
#include "PluginCalibrationPlan.hpp"
#include "PluginCalibrationBridge.hpp"
#include "Tab.hpp"

#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <ios>
#include <libslic3r/Config.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/calib.hpp>
#include <libslic3r/CalibrationRequest.hpp>
#include <libslic3r/CalibrationRecipe.hpp>
#include <libslic3r/libslic3r.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <optional>
#include <set>
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {
namespace GUI {

namespace {

class StableHasher
{
public:
    void add_text(std::string_view text)
    {
        add_u64(text.size());
        for (const char character : text)
            add_byte(static_cast<unsigned char>(character));
    }

    void add_bool(bool value) { add_byte(value ? 1 : 0); }

    void add_u32(std::uint32_t value)
    {
        for (int i = 0; i < 4; ++i)
            add_byte(static_cast<unsigned char>((value >> (8 * i)) & 0xffu));
    }

    void add_i32(std::int32_t value) { add_u32(static_cast<std::uint32_t>(value)); }

    void add_u64(std::uint64_t value)
    {
        for (int i = 0; i < 8; ++i)
            add_byte(static_cast<unsigned char>((value >> (8 * i)) & 0xffu));
    }

    void add_i64(std::int64_t value) { add_u64(static_cast<std::uint64_t>(value)); }

    void add_float(float value)
    {
        std::uint32_t bits = 0;
        static_assert(sizeof(bits) == sizeof(value));
        std::memcpy(&bits, &value, sizeof(bits));
        add_u32(bits);
    }

    void add_double(double value)
    {
        std::uint64_t bits = 0;
        static_assert(sizeof(bits) == sizeof(value));
        std::memcpy(&bits, &value, sizeof(bits));
        add_u64(bits);
    }

    std::string hex() const
    {
        std::ostringstream stream;
        stream.imbue(std::locale::classic());
        stream << std::hex << std::setw(16) << std::setfill('0') << m_hash;
        return stream.str();
    }

private:
    void add_byte(unsigned char byte)
    {
        m_hash ^= byte;
        m_hash *= 1099511628211ull;
    }

    std::uint64_t m_hash = 1469598103934665603ull;
};

template<typename Config>
void hash_config(StableHasher& hasher, const Config& config)
{
    t_config_option_keys keys = config.keys();
    std::sort(keys.begin(), keys.end());
    hasher.add_u64(keys.size());
    for (const std::string& key : keys) {
        hasher.add_text(key);
        hasher.add_text(config.opt_serialize(key));
    }
}

bool is_non_behavioral_preset_key(const std::string& key)
{
    // Preset identity and compatibility metadata. An embedded preset loaded on another machine can be
    // renamed and have its settings-id fields rewritten while its effective behavior stays identical.
    static const std::set<std::string> keys = {
        "print_settings_id",          "filament_settings_id",        "printer_settings_id",
        "sla_print_settings_id",      "sla_material_settings_id",    "inherits",
        "renamed_from",               "compatible_printers",         "compatible_prints",
        "compatible_printers_condition", "compatible_prints_condition", "default_print_profile",
        "default_filament_profile",   "thumbnails",                  "different_settings_to_system",
        "filament_ids",               "compatible_machine_expression_group", "compatible_process_expression_group",
        "inherits_group",             "print_compatible_printers",   "extruder_ams_count",
        // Host connection credentials and endpoints never enter the recipe or its hashes.
        "bbl_use_printhost",          "print_host",                  "print_host_webui",
        "printhost_apikey",           "printhost_port",              "printhost_cafile",
        "printhost_user",             "printhost_password",          "printhost_ssl_ignore_revoke",
        "printhost_authorization_type",
    };
    return keys.count(key) != 0;
}

template<typename Config>
void hash_behavioral_config(StableHasher& hasher, const Config& config)
{
    t_config_option_keys keys = config.keys();
    std::sort(keys.begin(), keys.end());
    size_t count = 0;
    for (const std::string& key : keys)
        if (!is_non_behavioral_preset_key(key))
            ++count;
    hasher.add_u64(count);
    for (const std::string& key : keys) {
        if (is_non_behavioral_preset_key(key))
            continue;
        hasher.add_text(key);
        hasher.add_text(config.opt_serialize(key));
    }
}

std::string normalized_double(double value, int precision, bool fixed)
{
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    if (fixed)
        stream << std::fixed;
    stream << std::setprecision(precision) << value;
    return stream.str();
}

// 3MF writes instance and volume component transforms with float max_digits10 (9) significant
// digits. 3MF import also re-centers each volume's mesh and re-seats auto-dropped objects on the bed.
// The fingerprint therefore uses translation-invariant mesh-relative coordinates and object-space
// anchors; fixed 4-decimal quantization absorbs the float recentering residue.
void hash_fixed4(StableHasher& hasher, double value)
{
    hasher.add_text(normalized_double(value, 4, true));
}

void hash_3mf_matrix_linear(StableHasher& hasher, const Transform3d& matrix)
{
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column)
            hasher.add_text(normalized_double(matrix(row, column), std::numeric_limits<float>::max_digits10, false));
}

void hash_3mf_instance_transform(StableHasher& hasher, const Transform3d& matrix, bool auto_drop)
{
    hash_3mf_matrix_linear(hasher, matrix);
    hasher.add_text(normalized_double(matrix(0, 3), std::numeric_limits<float>::max_digits10, false));
    hasher.add_text(normalized_double(matrix(1, 3), std::numeric_limits<float>::max_digits10, false));
    if (!auto_drop)
        hasher.add_text(normalized_double(matrix(2, 3), std::numeric_limits<float>::max_digits10, false));
}

// boost::property_tree's double translator uses the stream default precision (6 significant digits)
// for the layer config range bounds in Metadata/layer_config_ranges.xml.
void hash_3mf_layer_range_bound(StableHasher& hasher, double value)
{
    hasher.add_text(normalized_double(value, 6, false));
}

// Metadata/layer_heights_profile.txt writes "%f", i.e. fixed with 6 decimal places.
void hash_3mf_layer_height_value(StableHasher& hasher, double value)
{
    hasher.add_text(normalized_double(value, 6, true));
}

std::string config_snapshot_hash(std::string_view domain, const DynamicPrintConfig& config)
{
    StableHasher hasher;
    hasher.add_text("orca.calibration.context.config");
    hasher.add_i32(calibration_context_snapshot_version);
    hasher.add_text(domain);
    hash_behavioral_config(hasher, config);
    return hasher.hex();
}

nlohmann::json option_snapshot(const DynamicPrintConfig& config, const char* key)
{
    const ConfigOption* option = config.option(key);
    if (option == nullptr)
        return nullptr;
    if (const auto* vector = dynamic_cast<const ConfigOptionVectorBase*>(option))
        return nlohmann::json(vector->vserialize());
    return option->serialize();
}

const DynamicPrintConfig& filament_config_for_slot(const PresetBundle& bundle, const std::string& slot_name)
{
    const Preset& edited = bundle.filaments.get_edited_preset();
    if (edited.name == slot_name)
        return edited.config;
    const Preset* preset = bundle.filaments.find_preset(slot_name);
    return preset != nullptr ? preset->config : edited.config;
}

std::string selected_filament_preset(const PresetBundle& bundle, int index);

struct CalibrationContextCapture
{
    std::string    printer_preset;
    std::string    process_preset;
    std::string    filament_preset;
    nlohmann::json snapshot = nlohmann::json::object();
};

// Capture the precondition the calibration is about to modify. The calibration's own preset edits are
// deterministic from the request and must not become part of the resume context: a project saved after
// preparation does not persist those temporary edits, and requiring the user to save them would turn a
// routine built-in into an inadvertent preset change. Unsaved edits that existed before preparation are
// still recorded, with a flag so resume can explain why they must be saved/apply before it can match.
CalibrationContextCapture capture_calibration_context(const PresetBundle& bundle, int filament_index)
{
    CalibrationContextCapture capture;
    capture.printer_preset  = bundle.printers.get_edited_preset().name;
    capture.process_preset  = bundle.prints.get_edited_preset().name;
    capture.filament_preset = selected_filament_preset(bundle, filament_index);

    const DynamicPrintConfig& printer_config  = bundle.printers.get_edited_preset().config;
    const DynamicPrintConfig& process_config  = bundle.prints.get_edited_preset().config;
    const DynamicPrintConfig& filament_config = filament_config_for_slot(bundle, capture.filament_preset);
    const DynamicPrintConfig  full_config     = bundle.full_config();

    nlohmann::json project_mapping = nlohmann::json::object();
    for (const char* key : {"filament_map", "filament_map_mode", "filament_volume_map", "filament_nozzle_map",
                            "nozzle_volume_type", "has_filament_switcher", "enable_filament_dynamic_map"})
        project_mapping[key] = option_snapshot(bundle.project_config, key);

    const bool unsaved_presets = bundle.printers.current_is_dirty() || bundle.prints.current_is_dirty() ||
                                 (bundle.filaments.current_is_dirty() &&
                                  bundle.filaments.get_edited_preset().name == capture.filament_preset);

    capture.snapshot["version"]                       = calibration_context_snapshot_version;
    capture.snapshot["prepared_with_unsaved_presets"] = unsaved_presets;
    capture.snapshot["full_config_hash"]              = config_snapshot_hash("full", full_config);
    capture.snapshot["printer_config_hash"]           = config_snapshot_hash("printer", printer_config);
    capture.snapshot["process_config_hash"]           = config_snapshot_hash("process", process_config);
    capture.snapshot["filament_config_hash"]          = config_snapshot_hash("filament", filament_config);
    capture.snapshot["nozzle_diameters"]              = option_snapshot(printer_config, "nozzle_diameter");
    capture.snapshot["printable_area"]                = option_snapshot(printer_config, "printable_area");
    capture.snapshot["printable_height"]              = option_snapshot(printer_config, "printable_height");
    capture.snapshot["bed_exclude_area"]              = option_snapshot(printer_config, "bed_exclude_area");
    capture.snapshot["curr_bed_type"]                 = option_snapshot(bundle.project_config, "curr_bed_type");
    capture.snapshot["project_mapping"]               = std::move(project_mapping);
    return capture;
}

const char* calibration_params_error_text(CalibParamsError error)
{
    switch (error) {
    case CalibParamsError::None: return "none";
    case CalibParamsError::Range: return "a value is outside the range this test supports on the current printer";
    case CalibParamsError::Damping: return "the damping value is outside the range this test supports";
    case CalibParamsError::AccelBelowSpeed: return "every acceleration must be greater than every speed";
    case CalibParamsError::BeltMethod: return "this pressure advance method is not supported on a belt printer";
    }
    return "the parameters are not valid for the current printer";
}

std::string calibration_object_role(const CalibrationRequest& request)
{
    if (request.calibration_id == kCalibrationIdTemperature)
        return "temperature_tower";
    if (request.calibration_id == kCalibrationIdMaxVolumetric)
        return "max_volumetric_tower";
    if (request.calibration_id == kCalibrationIdPressureAdvance) {
        switch (request.params.mode) {
        case CalibMode::Calib_PA_Line: return "pa_line";
        case CalibMode::Calib_PA_Pattern: return "pa_pattern_handle";
        case CalibMode::Calib_PA_Tower: return "pa_tower";
        default: return "pressure_advance_test";
        }
    }
    if (request.calibration_id == kCalibrationIdFlowRatio)
        return "flow_ratio_specimen";
    if (request.calibration_id == kCalibrationIdRetraction)
        return "retraction_tower";
    if (request.calibration_id == kCalibrationIdCornering)
        return "cornering_model";
    if (request.calibration_id == kCalibrationIdInputShapingFrequency)
        return "input_shaping_frequency_model";
    if (request.calibration_id == kCalibrationIdInputShapingDamping)
        return "input_shaping_damping_model";
    if (request.calibration_id == kCalibrationIdVfa)
        return "vfa_tower";
    return "calibration_object";
}

bool is_input_shaping_request(const CalibrationRequest& request)
{
    return request.calibration_id == kCalibrationIdInputShapingFrequency ||
           request.calibration_id == kCalibrationIdInputShapingDamping;
}

// The desktop dialogs list shapers through input_shaper_types_for_flavor(), which differs from the
// core flavor table used by is_calibration_shaper_type_supported_for_printer(): RepRapFirmware's core
// list includes ZV while the dialog list does not. Keep the dialog set as the boundary so a recipe
// cannot dispatch a token the GUI never offered, and never substitute another token.
bool is_gui_supported_shaper_token(std::string_view token, const DynamicPrintConfig& printer)
{
    const auto* flavor = printer.option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");
    if (flavor == nullptr)
        return false;
    const ConfigOptionDef* def = printer.def()->get("input_shaping_type");
    for (const InputShaperType type : input_shaper_types_for_flavor(flavor->value)) {
        if (type == InputShaperType::Disable)
            continue;
        const size_t index = static_cast<size_t>(type);
        const std::string name = def != nullptr && index < def->enum_values.size() ? def->enum_values[index] :
                                                                                    std::to_string(static_cast<int>(type));
        if (token == name)
            return true;
    }
    return false;
}

bool validate_input_shaping_shaper(const CalibrationRequest& request, const DynamicPrintConfig& printer, std::string& error)
{
    if (!is_input_shaping_request(request))
        return true;
    const std::string& token = request.params.shaper_type;
    if (!is_calibration_shaper_type_supported_for_printer(token, printer)) {
        error = "input shaping shaper_type \"" + token + "\" is not supported by the current printer's firmware";
        return false;
    }
    if (!is_gui_supported_shaper_token(token, printer)) {
        error = "input shaping shaper_type \"" + token + "\" is not offered by the calibration dialog for the current printer";
        return false;
    }
    return true;
}

bool validate_input_shaping_axes(const CalibrationRequest& request, const DynamicPrintConfig& printer, std::string& error)
{
    if (!is_input_shaping_request(request))
        return true;
    const auto* flavor = printer.option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");
    if (flavor == nullptr || flavor->value != GCodeFlavor::gcfRepRapFirmware)
        return true;

    // RepRapFirmware's set_input_shaping() ignores the axis, while GCode emits separate X and Y
    // commands when the ranges differ. The second command therefore overrides the first, producing a
    // different test than the recipe describes. The normal dialog and MCP copy X to Y for RRF; refuse a
    // mismatched payload instead of silently choosing one range.
    if (request.calibration_id == kCalibrationIdInputShapingFrequency) {
        if (request.params.freqStartX != request.params.freqStartY ||
            request.params.freqEndX != request.params.freqEndY) {
            error = "input shaping frequency needs equal X/Y start and end ranges on RepRapFirmware";
            return false;
        }
    } else if (request.calibration_id == kCalibrationIdInputShapingDamping) {
        if (request.params.freqStartX != request.params.freqStartY) {
            error = "input shaping damping needs equal X/Y frequencies on RepRapFirmware";
            return false;
        }
    }
    return true;
}

size_t selectable_filament_count(const PresetBundle& bundle)
{
    return std::min(bundle.num_physical_filaments(), bundle.filament_presets.size());
}

// The calibration dialogs list min(physical filaments, filament presets) entries. With an empty list
// their selector falls back to index 0; keep that behaviour instead of rejecting what the GUI ran.
bool filament_index_is_selectable(const PresetBundle& bundle, int index)
{
    if (index < 0)
        return false;
    const size_t count = selectable_filament_count(bundle);
    return count > 0 ? size_t(index) < count : index == 0;
}

size_t nozzle_count(const PresetBundle& bundle)
{
    const auto* nozzles = bundle.printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter");
    return nozzles != nullptr && !nozzles->values.empty() ? nozzles->values.size() : 1;
}

// The dialogs derive the extruder from the filament map and clamp it to 0 when the map gives none.
bool extruder_index_is_valid(const PresetBundle& bundle, int index)
{
    return index >= 0 && size_t(index) < nozzle_count(bundle);
}

std::string selected_filament_preset(const PresetBundle& bundle, int index)
{
    if (index < 0 || size_t(index) >= bundle.filament_presets.size())
        return std::string();
    return bundle.filament_presets[size_t(index)];
}

int request_filament_index(const CalibrationRequest& request)
{
    return request.params.filament_id;
}

int request_extruder_index(const CalibrationRequest& request)
{
    return request.params.extruder_id;
}

bool validate_slot_indexes(const PresetBundle& bundle, int filament_index, int extruder_index, std::string& error)
{
    if (!filament_index_is_selectable(bundle, filament_index)) {
        const size_t count = selectable_filament_count(bundle);
        error = "filament index " + std::to_string(filament_index) + " is not selectable; the calibration dialogs offer " +
                std::to_string(count) + " physical filament(s)" + (count == 0 ? " and use index 0 when none is listed" : "");
        return false;
    }
    if (!extruder_index_is_valid(bundle, extruder_index)) {
        error = "extruder index " + std::to_string(extruder_index) + " is outside the " + std::to_string(nozzle_count(bundle)) +
                " nozzle(s) the calibration dialogs use";
        return false;
    }
    return true;
}

CalibrationPrepareOutcome dispatch_calibration(Plater& plater, const CalibrationRequest& request, Ops::Prompts prompts)
{
    const Calibration* calibration = find_calibration(request.calibration_id);
    if (calibration == nullptr)
        return CalibrationPrepareOutcome::Failed;
    return calibration->prepare(plater, request.params, prompts);
}

struct CollectedObjectRoles
{
    std::vector<CalibrationRecipeObjectRole> roles;
    bool complete = true;
    std::vector<std::string> limitations;
};

// A calibration preparation always starts a new project (Plater::calib_* calls new_project()), so every
// object in the model after Prepared was generated by this test. The role is semantic; the instance
// identity is the content fingerprint. Names, runtime ObjectIDs and backup ids are not used for
// matching. Backup ids are still recorded for project-file diagnostics.
CollectedObjectRoles collect_object_roles(Plater& plater, const CalibrationRequest& request)
{
    CollectedObjectRoles collected;
    Model& model = plater.model();
    if (model.objects.empty()) {
        collected.complete = false;
        collected.limitations.push_back("the prepared project contains no model objects; no object roles were recorded");
        return collected;
    }

    const std::string role = calibration_object_role(request);

    struct Candidate
    {
        CalibrationRecipeObjectRole role;
        std::string                 fingerprint;
    };
    std::vector<Candidate>        candidates;
    std::map<std::string, size_t> first_by_fingerprint;
    std::set<std::string>         ambiguous_fingerprints;

    for (size_t index = 0; index < model.objects.size(); ++index) {
        ModelObject* object = model.objects[index];
        const std::string object_label = object != nullptr && !object->name.empty() ? "\"" + object->name + "\"" :
                                                                                      "at index " + std::to_string(index);
        if (object == nullptr) {
            collected.complete = false;
            collected.limitations.push_back("model object at index " + std::to_string(index) +
                                            " is null; its role was not recorded");
            continue;
        }
        if (object->name.empty()) {
            collected.complete = false;
            collected.limitations.push_back("model object at index " + std::to_string(index) +
                                            " has no name; its role was not recorded");
            continue;
        }
        if (object->name.size() > calibration_recipe_max_object_name_length) {
            collected.complete = false;
            collected.limitations.push_back("model object at index " + std::to_string(index) +
                                            " has a name longer than the recipe allows; its role was not recorded");
            continue;
        }

        const int backup_id = model.get_object_backup_id(*object);
        if (backup_id <= 0) {
            collected.complete = false;
            collected.limitations.push_back("model object " + object_label + " has no valid backup id; its role was not recorded");
            continue;
        }

        const std::string fingerprint = calibration_object_fingerprint(*object);
        if (fingerprint.size() > calibration_recipe_max_fingerprint_length) {
            collected.complete = false;
            collected.limitations.push_back("model object " + object_label +
                                            " produces a fingerprint longer than the recipe allows; its role was not recorded");
            continue;
        }

        const auto first = first_by_fingerprint.emplace(fingerprint, candidates.size());
        if (!first.second) {
            // Both objects answer to the same content. Binding either would let a resolver pick the
            // wrong one, so omit both rather than keep the first as a plausible role.
            ambiguous_fingerprints.emplace(fingerprint);
            collected.complete = false;
            collected.limitations.push_back("objects \"" + candidates[first.first->second].role.name + "\" and \"" +
                                            object->name + "\" have the same content fingerprint " + fingerprint +
                                            "; their role identity is ambiguous, so neither role was recorded");
            continue;
        }

        Candidate candidate;
        candidate.fingerprint      = fingerprint;
        candidate.role.role        = role;
        candidate.role.name        = object->name;
        candidate.role.fingerprint = fingerprint;
        candidate.role.extensions.emplace(kCalibrationObjectBackupIdMember, backup_id);
        candidate.role.extensions.emplace(kCalibrationObjectGeometryHashMember, fingerprint);
        candidate.role.extensions.emplace(kCalibrationObjectFingerprintVersionMember, calibration_object_fingerprint_version);
        candidates.emplace_back(std::move(candidate));
    }

    collected.roles.reserve(candidates.size());
    for (Candidate& candidate : candidates) {
        if (ambiguous_fingerprints.count(candidate.fingerprint) == 0)
            collected.roles.emplace_back(std::move(candidate.role));
    }
    return collected;
}

void add_resume_issue(CalibrationResumeInspection& inspection, CalibrationResumeIssueCode code, std::string detail)
{
    inspection.issues.push_back(CalibrationResumeIssue{code, std::move(detail)});
}

bool read_json_int(const nlohmann::json& value, long long& out)
{
    if (!value.is_number_integer())
        return false;
    if (value.is_number_unsigned()) {
        const unsigned long long raw = value.get<unsigned long long>();
        if (raw > static_cast<unsigned long long>(std::numeric_limits<long long>::max()))
            return false;
        out = static_cast<long long>(raw);
    } else {
        out = value.get<long long>();
    }
    return true;
}

bool read_json_bool(const nlohmann::json& value, bool& out)
{
    if (!value.is_boolean())
        return false;
    out = value.get<bool>();
    return true;
}

bool read_json_string(const nlohmann::json& value, std::string& out)
{
    if (!value.is_string())
        return false;
    out = value.get<std::string>();
    return true;
}

bool read_member_int(const nlohmann::json& object, const char* key, long long& out)
{
    const auto it = object.find(key);
    return it != object.end() && read_json_int(*it, out);
}

bool read_member_bool(const nlohmann::json& object, const char* key, bool& out)
{
    const auto it = object.find(key);
    return it != object.end() && read_json_bool(*it, out);
}

bool read_member_string(const nlohmann::json& object, const char* key, std::string& out)
{
    const auto it = object.find(key);
    return it != object.end() && read_json_string(*it, out);
}

bool read_extension_int(const std::map<std::string, nlohmann::json>& extensions, const char* key, long long& out)
{
    const auto it = extensions.find(key);
    return it != extensions.end() && read_json_int(it->second, out);
}

bool read_extension_string(const std::map<std::string, nlohmann::json>& extensions, const char* key, std::string& out)
{
    const auto it = extensions.find(key);
    return it != extensions.end() && read_json_string(it->second, out);
}

void inspect_object_roles(const Model& model, const CalibrationRecipe& recipe, CalibrationResumeInspection& inspection)
{
    inspection.matched_object_indices.assign(recipe.objects.size(), size_t(-1));

    const auto metadata_it = recipe.extensions.find(kCalibrationObjectRolesMember);
    if (metadata_it == recipe.extensions.end()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::MissingObjectRoleMetadata,
                         "the recipe has no object-role completeness metadata");
        return;
    }
    const nlohmann::json& metadata = metadata_it->second;
    if (!metadata.is_object()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                         "\"" + std::string(kCalibrationObjectRolesMember) + "\" is not an object");
        return;
    }

    long long metadata_version = 0;
    if (!read_member_int(metadata, "version", metadata_version) || metadata_version != calibration_object_roles_version) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                         "the object-role metadata version is not supported");
        return;
    }
    std::string verification_scope;
    if (!read_member_string(metadata, "verification_scope", verification_scope) ||
        verification_scope != calibration_object_verification_scope) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                         "the object-role verification scope is not supported");
        return;
    }
    bool full_verification = true;
    if (!read_member_bool(metadata, "full_verification", full_verification) || full_verification) {
        // This build never claims full verification. A document that does is not one it wrote.
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                         "the recipe does not declare the limited verification this build supports");
        return;
    }
    inspection.verification_scope = verification_scope;
    inspection.full_verification  = full_verification;
    bool complete = false;
    if (!read_member_bool(metadata, "complete", complete)) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                         "the object-role metadata has no completeness flag");
        return;
    }
    long long expected_count = 0;
    long long recorded_count = 0;
    if (!read_member_int(metadata, "expected_count", expected_count) || expected_count < 0 ||
        !read_member_int(metadata, "recorded_count", recorded_count) || recorded_count < 0 ||
        static_cast<size_t>(recorded_count) != recipe.objects.size()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                         "the object-role metadata counts are missing or inconsistent");
        return;
    }
    if (!complete) {
        std::string detail = "the recipe reports incomplete object roles";
        const auto limitations_it = metadata.find("limitations");
        if (limitations_it != metadata.end() && limitations_it->is_array()) {
            for (const auto& entry : *limitations_it)
                if (entry.is_string())
                    detail += "; " + entry.get<std::string>();
        }
        add_resume_issue(inspection, CalibrationResumeIssueCode::IncompleteObjectRoles, std::move(detail));
        return;
    }
    if (expected_count != recorded_count) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                         "the recipe claims complete object roles but its counts differ");
        return;
    }

    if (static_cast<size_t>(expected_count) != model.objects.size())
        add_resume_issue(inspection, CalibrationResumeIssueCode::ObjectCountMismatch,
                         "the recipe recorded " + std::to_string(expected_count) + " model objects, the project has " +
                             std::to_string(model.objects.size()));

    std::map<std::string, std::vector<size_t>> live_by_fingerprint;
    for (size_t index = 0; index < model.objects.size(); ++index) {
        const ModelObject* object = model.objects[index];
        if (object == nullptr) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::ObjectTargetMissing,
                             "live model object at index " + std::to_string(index) + " is null");
            continue;
        }
        live_by_fingerprint[calibration_object_fingerprint(*object)].push_back(index);
    }

    std::set<std::string> recipe_fingerprints;
    for (size_t index = 0; index < recipe.objects.size(); ++index) {
        const CalibrationRecipeObjectRole& recipe_object = recipe.objects[index];

        long long fingerprint_version = 0;
        if (!read_extension_int(recipe_object.extensions, kCalibrationObjectFingerprintVersionMember, fingerprint_version) ||
            fingerprint_version != calibration_object_fingerprint_version) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                             "role \"" + recipe_object.name + "\" has an unsupported fingerprint version");
            continue;
        }
        std::string geometry_hash;
        if (!read_extension_string(recipe_object.extensions, kCalibrationObjectGeometryHashMember, geometry_hash) ||
            geometry_hash != recipe_object.fingerprint) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                             "role \"" + recipe_object.name + "\" has inconsistent fingerprint metadata");
            continue;
        }
        long long backup_id = 0;
        if (!read_extension_int(recipe_object.extensions, kCalibrationObjectBackupIdMember, backup_id) || backup_id <= 0) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedObjectRoleVerification,
                             "role \"" + recipe_object.name + "\" has no recorded backup id");
            continue;
        }
        // The backup id is required by the schema, but the live id is not read here: Model's const
        // lookup assumes the mapping exists, and its non-const lookup allocates one. Content
        // fingerprints are the non-allocating identity check; the unverified backup id is reported as
        // a limitation.

        if (!recipe_fingerprints.insert(recipe_object.fingerprint).second) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::ObjectTargetDuplicate,
                             "the recipe has more than one role with fingerprint " + recipe_object.fingerprint);
            continue;
        }

        const auto live = live_by_fingerprint.find(recipe_object.fingerprint);
        if (live == live_by_fingerprint.end()) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::ObjectTargetMissing,
                             "role \"" + recipe_object.name + "\" (" + recipe_object.role +
                                 ") has no live object with the recorded fingerprint; it may have been modified or deleted");
            continue;
        }
        if (live->second.size() != 1) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::ObjectTargetDuplicate,
                             "role \"" + recipe_object.name + "\" (" + recipe_object.role + ") matches " +
                                 std::to_string(live->second.size()) + " live objects");
            continue;
        }
        inspection.matched_object_indices[index] = live->second.front();
    }
}

void inspect_context_snapshot(const CalibrationRecipe& recipe, const PresetBundle& bundle, CalibrationResumeInspection& inspection)
{
    const auto snapshot_it = recipe.context.extensions.find(kCalibrationContextSnapshotMember);
    if (snapshot_it == recipe.context.extensions.end()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::MissingContextSnapshot,
                         "the recipe has no printer/process/filament context snapshot");
        return;
    }
    const nlohmann::json& snapshot = snapshot_it->second;
    if (!snapshot.is_object()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedContextVerification,
                         "\"" + std::string(kCalibrationContextSnapshotMember) + "\" is not an object");
        return;
    }

    long long version = 0;
    if (!read_member_int(snapshot, "version", version) || version != calibration_context_snapshot_version) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedContextVerification,
                         "the context snapshot version is not supported");
        return;
    }
    bool prepared_with_unsaved_presets = false;
    if (!read_member_bool(snapshot, "prepared_with_unsaved_presets", prepared_with_unsaved_presets)) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedContextVerification,
                         "the context snapshot has no unsaved-preset flag");
        return;
    }

    std::string full_hash;
    std::string printer_hash;
    std::string process_hash;
    std::string filament_hash;
    if (!read_member_string(snapshot, "full_config_hash", full_hash) ||
        !read_member_string(snapshot, "printer_config_hash", printer_hash) ||
        !read_member_string(snapshot, "process_config_hash", process_hash) ||
        !read_member_string(snapshot, "filament_config_hash", filament_hash)) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedContextVerification,
                         "the context snapshot hashes are missing or malformed");
        return;
    }

    const std::string current_slot = selected_filament_preset(bundle, recipe.context.filament_index);

    const DynamicPrintConfig& printer_config  = bundle.printers.get_edited_preset().config;
    const DynamicPrintConfig& process_config  = bundle.prints.get_edited_preset().config;
    const DynamicPrintConfig& filament_config = filament_config_for_slot(bundle, current_slot);

    const bool dirty_printer  = bundle.printers.current_is_dirty();
    const bool dirty_process  = bundle.prints.current_is_dirty();
    const bool dirty_filament = bundle.filaments.current_is_dirty() &&
                                bundle.filaments.get_edited_preset().name == current_slot;
    if (dirty_printer || dirty_process || dirty_filament) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsavedPresetChanges,
                         "save or discard unsaved changes in the relevant printer, process and slot filament presets before resuming");
        return;
    }

    // new_project() resets project-embedded presets, so their currently visible values cannot be
    // guaranteed to survive the normal project replacement prompt. Fail before any mutation instead.
    const Preset* slot_preset = bundle.filaments.find_preset(current_slot, false);
    if (bundle.printers.get_selected_preset().is_project_embedded ||
        bundle.prints.get_selected_preset().is_project_embedded ||
        (slot_preset != nullptr && slot_preset->is_project_embedded)) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::ProjectEmbeddedPresetContext,
                         "the selected printer, process or filament preset is embedded in the project; save it as a user preset before resuming");
        return;
    }

    const bool edited_matches = config_snapshot_hash("full", bundle.full_config()) == full_hash;
    const bool printer_matches = config_snapshot_hash("printer", printer_config) == printer_hash;
    const bool process_matches = config_snapshot_hash("process", process_config) == process_hash;
    const bool filament_matches = config_snapshot_hash("filament", filament_config) == filament_hash;
    if (!edited_matches)
        add_resume_issue(inspection, CalibrationResumeIssueCode::EffectiveConfigMismatch,
                         prepared_with_unsaved_presets ?
                             "the current effective printer/process/filament/project settings differ from the recipe snapshot; the recipe was prepared with unsaved preset edits, so save or apply those edits first" :
                             "the current effective printer/process/filament/project settings differ from the recipe snapshot");

    if (!printer_matches) {
        if (edited_matches)
            inspection.warnings.push_back("the printer preset config layout differs but effective settings match");
        else
            add_resume_issue(inspection, CalibrationResumeIssueCode::PrinterConfigMismatch,
                             "the selected printer preset config differs from the recipe snapshot");
    }
    if (!process_matches) {
        if (edited_matches)
            inspection.warnings.push_back("the process preset config layout differs but effective settings match");
        else
            add_resume_issue(inspection, CalibrationResumeIssueCode::ProcessConfigMismatch,
                             "the selected process preset config differs from the recipe snapshot");
    }
    if (!filament_matches) {
        if (edited_matches)
            inspection.warnings.push_back("the filament preset config layout differs but effective settings match");
        else
            add_resume_issue(inspection, CalibrationResumeIssueCode::FilamentConfigMismatch,
                             "the selected slot filament preset config differs from the recipe snapshot");
    }

    const auto nozzle_it = snapshot.find("nozzle_diameters");
    if (nozzle_it == snapshot.end()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedContextVerification,
                         "the context snapshot has no nozzle diameters");
    } else if (*nozzle_it != option_snapshot(printer_config, "nozzle_diameter")) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::NozzleConfigMismatch,
                         "the current nozzle diameters differ from the recipe snapshot");
    }

    std::string bed_mismatches;
    for (const char* key : {"printable_area", "printable_height", "bed_exclude_area"}) {
        const auto expected_it = snapshot.find(key);
        if (expected_it == snapshot.end()) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedContextVerification,
                             std::string("the context snapshot has no \"") + key + "\"");
            continue;
        }
        if (*expected_it != option_snapshot(printer_config, key)) {
            if (!bed_mismatches.empty())
                bed_mismatches += ", ";
            bed_mismatches += key;
        }
    }
    if (const auto bed_type_it = snapshot.find("curr_bed_type"); bed_type_it == snapshot.end()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedContextVerification,
                         "the context snapshot has no \"curr_bed_type\"");
    } else if (*bed_type_it != option_snapshot(bundle.project_config, "curr_bed_type")) {
        if (!bed_mismatches.empty())
            bed_mismatches += ", ";
        bed_mismatches += "curr_bed_type";
    }
    if (!bed_mismatches.empty())
        add_resume_issue(inspection, CalibrationResumeIssueCode::BedConfigMismatch,
                         "the current bed fields differ from the recipe snapshot: " + bed_mismatches);

    const auto mapping_it = snapshot.find("project_mapping");
    if (mapping_it == snapshot.end() || !mapping_it->is_object()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedContextVerification,
                         "the context snapshot has no project mapping");
    } else {
        std::string mapping_mismatches;
        for (const char* key : {"filament_map", "filament_map_mode", "filament_volume_map", "filament_nozzle_map",
                                "nozzle_volume_type", "has_filament_switcher", "enable_filament_dynamic_map"}) {
            const auto expected_it = mapping_it->find(key);
            if (expected_it == mapping_it->end()) {
                add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedContextVerification,
                                 std::string("the context snapshot has no project mapping field \"") + key + "\"");
                continue;
            }
            if (*expected_it != option_snapshot(bundle.project_config, key)) {
                if (!mapping_mismatches.empty())
                    mapping_mismatches += ", ";
                mapping_mismatches += key;
            }
        }
        if (!mapping_mismatches.empty())
            add_resume_issue(inspection, CalibrationResumeIssueCode::ProjectMappingMismatch,
                             "the current project filament mapping differs from the recipe snapshot: " + mapping_mismatches);
    }

    if (edited_matches && prepared_with_unsaved_presets)
        inspection.warnings.push_back("the recipe was prepared with unsaved preset edits; the current effective settings match them");
}

void inspect_temperature_bounds(const CalibrationRecipe& recipe, const CalibrationRequest& request, const PresetBundle& bundle,
                                CalibrationResumeInspection& inspection)
{
    if (request.calibration_id != kCalibrationIdTemperature)
        return;

    const int filament_index = recipe.context.filament_index;
    const int extruder_index = request_extruder_index(request);
    if (!filament_index_is_selectable(bundle, filament_index) || !extruder_index_is_valid(bundle, extruder_index)) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::TemperatureBoundUnavailable,
                         "the selected filament slot or extruder is unavailable for a temperature bound check");
        return;
    }

    const std::string         slot_name = selected_filament_preset(bundle, filament_index);
    const DynamicPrintConfig& filament  = filament_config_for_slot(bundle, slot_name);
    const DynamicPrintConfig& printer   = bundle.printers.get_edited_preset().config;

    const auto* high = filament.option<ConfigOptionInts>("nozzle_temperature_range_high");
    if (high == nullptr || high->values.empty()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::TemperatureBoundUnavailable,
                         "the selected filament preset has no trusted nozzle_temperature_range_high");
        return;
    }

    size_t index = 0;
    if (high->values.size() > 1) {
        const auto* nozzle_volume_types = bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
        if (nozzle_volume_types == nullptr || size_t(extruder_index) >= nozzle_volume_types->values.size()) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::TemperatureBoundUnavailable,
                             "the selected extruder's nozzle volume type is unavailable, so its upper temperature bound cannot be selected safely");
            return;
        }
        const NozzleVolumeType nozzle_volume_type = static_cast<NozzleVolumeType>(nozzle_volume_types->values[size_t(extruder_index)]);
        const auto* extruder_types = printer.option<ConfigOptionEnumsGeneric>("extruder_type");
        const ExtruderType extruder_type = extruder_types != nullptr && !extruder_types->values.empty() ?
                                               ExtruderType(extruder_types->get_at(extruder_index)) :
                                               etDirectDrive;
        // Use the underlying lookup directly: the convenience PresetBundle::get_filament_variant_index()
        // clamps a missing match to 0, which could select the wrong per-variant temperature bound.
        const int variant_index = filament.get_index_for_extruder(1, "", extruder_type, nozzle_volume_type, "filament_extruder_variant");
        if (variant_index < 0 || size_t(variant_index) >= high->values.size()) {
            add_resume_issue(inspection, CalibrationResumeIssueCode::TemperatureBoundUnavailable,
                             "the selected filament/extruder has no matching per-variant upper temperature bound");
            return;
        }
        index = size_t(variant_index);
    }

    const int upper_bound = high->values[index];
    if (upper_bound <= 0) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::TemperatureBoundUnavailable,
                         "the selected filament's upper temperature bound is invalid");
        return;
    }

    const double requested_high = std::max(request.params.start, request.params.end);
    if (requested_high > double(upper_bound)) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::TemperatureExceedsFilamentRange,
                         "requested temperature " + std::to_string(requested_high) + " °C exceeds the selected filament's maximum " +
                             std::to_string(upper_bound) + " °C");
    }
}

void inspect_current_context(const CalibrationRecipe& recipe, const CalibrationRequest& request, const PresetBundle& bundle,
                             CalibrationResumeInspection& inspection)
{
    const int filament_index = recipe.context.filament_index;
    const int extruder_index = recipe.context.extruder_index;

    if (filament_index != request_filament_index(request))
        add_resume_issue(inspection, CalibrationResumeIssueCode::FilamentIndexInvalid,
                         "the recipe context filament index does not match the decoded request");
    if (extruder_index != request_extruder_index(request))
        add_resume_issue(inspection, CalibrationResumeIssueCode::ExtruderIndexInvalid,
                         "the recipe context extruder index does not match the decoded request");

    if (!filament_index_is_selectable(bundle, filament_index)) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::FilamentIndexInvalid,
                         "filament index " + std::to_string(filament_index) + " is not selectable with the current bundle");
    } else {
        const std::string current_filament = selected_filament_preset(bundle, filament_index);
        if (recipe.context.filament_preset != current_filament)
            inspection.warnings.push_back("the recipe filament preset name \"" + recipe.context.filament_preset +
                                          "\" differs from the current slot name \"" + current_filament +
                                          "\"; effective settings are checked separately");
    }

    if (!extruder_index_is_valid(bundle, extruder_index))
        add_resume_issue(inspection, CalibrationResumeIssueCode::ExtruderIndexInvalid,
                         "extruder index " + std::to_string(extruder_index) + " is outside the current " +
                             std::to_string(nozzle_count(bundle)) + " nozzle(s)");

    const std::string current_printer = bundle.printers.get_edited_preset().name;
    if (recipe.context.printer_preset != current_printer)
        inspection.warnings.push_back("the recipe printer preset name \"" + recipe.context.printer_preset +
                                      "\" differs from the current name \"" + current_printer +
                                      "\"; effective settings are checked separately");

    const std::string current_process = bundle.prints.get_edited_preset().name;
    if (recipe.context.process_preset != current_process)
        inspection.warnings.push_back("the recipe process preset name \"" + recipe.context.process_preset +
                                      "\" differs from the current name \"" + current_process +
                                      "\"; effective settings are checked separately");
}

void add_resume_limitations(CalibrationResumeInspection& inspection)
{
    inspection.limitations.push_back("context is the pre-calibration selected-preset/project snapshot; the calibration's own temporary preset edits are re-applied by dispatch and are not part of the resume context");
    inspection.limitations.push_back("context is compared by a stable hash of the effective full config plus explicit nozzle, bed and project filament-mapping fields; settings-id, filament_ids, inherits, compatibility and AMS device metadata are ignored, while behavioral changes still block");
    inspection.limitations.push_back("resume requires the currently selected trusted printer/process/slot-filament settings and project mapping to match; dirty relevant presets and project-embedded selected presets are refused before any project replacement");
    inspection.limitations.push_back("no automatic preset discard or recipe-supplied config replay is performed; resolve unsaved preset changes outside resume, then re-inspect");
    inspection.limitations.push_back("temperature calibration resume checks the selected filament's nozzle_temperature_range_high at the selected extruder's filament variant; a missing or unindexable bound fails closed");
    inspection.limitations.push_back("object backup ids are recorded but not read during inspection, because reading a missing id would allocate one; object identity is verified by content fingerprint");
    inspection.limitations.push_back("object names are recorded for display only and are not part of identity; a renamed object still matches");
    inspection.limitations.push_back("object fingerprints use mesh-relative geometry and object-space anchors, quantized to 0.0001 mm, to absorb 3MF mesh recentering and float text precision; sub-0.0001 mm geometry edits are not distinguished");
    inspection.limitations.push_back("for auto-dropped objects instance Z placement is normalized away because project load re-seats them on the bed; XY placement, rotation, scale and mirror remain verified");
    inspection.limitations.push_back("object fingerprints cover geometry, volume placement, instance transforms, printability, object/volume config, layer config ranges, and the layer height profile; edits outside that scope (for example painting) are not verified");
    inspection.limitations.push_back("object identity uses a 64-bit non-cryptographic content hash; a collision is treated as the same object");
}

std::string resume_issue_summary(const std::vector<CalibrationResumeIssue>& issues)
{
    std::string summary;
    for (const CalibrationResumeIssue& issue : issues) {
        if (!summary.empty())
            summary += "; ";
        summary += calibration_resume_issue_code_name(issue.code);
        if (!issue.detail.empty())
            summary += ": " + issue.detail;
    }
    return summary;
}

class CalibrationContextHookGuard
{
public:
    CalibrationContextHookGuard(Plater& plater, Plater::CalibrationContextHook hook) : m_plater(plater)
    {
        m_plater.set_calibration_context_hook(std::move(hook));
    }
    ~CalibrationContextHookGuard() { m_plater.set_calibration_context_hook({}); }

    CalibrationContextHookGuard(const CalibrationContextHookGuard&) = delete;
    CalibrationContextHookGuard& operator=(const CalibrationContextHookGuard&) = delete;

private:
    Plater& m_plater;
};

} // namespace

std::string calibration_object_fingerprint(const ModelObject& object)
{
    StableHasher hasher;
    hasher.add_text("orca.calibration.object.v");
    hasher.add_i32(calibration_object_fingerprint_version);
    hasher.add_bool(object.auto_drop);

    hasher.add_u64(object.instances.size());
    for (const ModelInstance* instance : object.instances) {
        if (instance == nullptr) {
            hasher.add_bool(false);
            continue;
        }
        hasher.add_bool(true);
        hash_3mf_instance_transform(hasher, instance->get_matrix(), object.auto_drop);
        hasher.add_bool(instance->printable);
    }

    hash_config(hasher, object.config);

    hasher.add_u64(object.layer_config_ranges.size());
    for (const auto& range : object.layer_config_ranges) {
        hash_3mf_layer_range_bound(hasher, range.first.first);
        hash_3mf_layer_range_bound(hasher, range.first.second);
        hash_config(hasher, range.second);
    }

    // The 3MF writer only stores a layer height profile with at least four and an even number of
    // values. Mirror that rule so a non-round-tripped in-memory profile cannot create a false mismatch.
    const std::vector<coordf_t> layer_height_profile = object.layer_height_profile.get();
    const bool profile_is_saved = layer_height_profile.size() >= 4 && layer_height_profile.size() % 2 == 0;
    hasher.add_bool(profile_is_saved);
    if (profile_is_saved) {
        hasher.add_u64(layer_height_profile.size());
        for (const coordf_t value : layer_height_profile)
            hash_3mf_layer_height_value(hasher, value);
    }

    hasher.add_u64(object.volumes.size());
    for (const ModelVolume* volume : object.volumes) {
        if (volume == nullptr) {
            hasher.add_bool(false);
            continue;
        }
        hasher.add_bool(true);
        hasher.add_i32(static_cast<std::int32_t>(volume->type()));

        const indexed_triangle_set& mesh = volume->mesh().its;
        const Transform3d&         matrix = volume->get_matrix();
        const bool                 has_vertices = !mesh.vertices.empty();
        hasher.add_bool(has_vertices);
        hash_3mf_matrix_linear(hasher, matrix);

        Vec3d origin = Vec3d::Zero();
        hasher.add_u64(mesh.vertices.size());
        if (has_vertices) {
            origin = mesh.vertices.front().cast<double>();
            for (const Vec3f& vertex : mesh.vertices) {
                hash_fixed4(hasher, static_cast<double>(vertex.x()) - origin.x());
                hash_fixed4(hasher, static_cast<double>(vertex.y()) - origin.y());
                hash_fixed4(hasher, static_cast<double>(vertex.z()) - origin.z());
            }
            const Vec3d anchor = matrix * origin;
            hash_fixed4(hasher, anchor.x());
            hash_fixed4(hasher, anchor.y());
            hash_fixed4(hasher, anchor.z());
        } else {
            hash_fixed4(hasher, matrix(0, 3));
            hash_fixed4(hasher, matrix(1, 3));
            hash_fixed4(hasher, matrix(2, 3));
        }

        hasher.add_u64(mesh.indices.size());
        for (const Vec3i32& triangle : mesh.indices) {
            hasher.add_i32(triangle.x());
            hasher.add_i32(triangle.y());
            hasher.add_i32(triangle.z());
        }

        hash_config(hasher, volume->config);
    }

    return hasher.hex();
}

CalibrationPreparationResult prepare_calibration(Plater& plater, const CalibrationRequest& request, Ops::Prompts prompts)
{
    CalibrationPreparationResult result;

    // Encode once, before dispatch. Its parameters are the caller's original values; later tests may
    // convert them for slicing (maximum volumetric speed), but the recipe must keep what was asked.
    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    if (!encoded.ok()) {
        result.status = CalibrationPreparationStatus::InvalidRequest;
        result.error  = std::string(calibration_request_status_name(encoded.status)) + ": " + encoded.error;
        return result;
    }

    PresetBundle* bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr) {
        result.status = CalibrationPreparationStatus::Failed;
        result.error  = "no preset bundle is loaded";
        return result;
    }

    const int filament_index = request_filament_index(request);
    const int extruder_index = request_extruder_index(request);
    std::string slot_error;
    if (!validate_slot_indexes(*bundle, filament_index, extruder_index, slot_error)) {
        result.status = CalibrationPreparationStatus::InvalidRequest;
        result.error  = std::move(slot_error);
        return result;
    }

    const Calibration* calibration = find_calibration(request.calibration_id);
    const CalibParamsError params_error =
        calibration != nullptr ? calibration->check(request.params, bundle->printers.get_edited_preset().config) :
                                 check_calibration_request(request, bundle->printers.get_edited_preset().config);
    if (params_error != CalibParamsError::None) {
        result.status = CalibrationPreparationStatus::InvalidRequest;
        result.error  = calibration_params_error_text(params_error);
        return result;
    }

    std::string shaper_error;
    if (!validate_input_shaping_shaper(request, bundle->printers.get_edited_preset().config, shaper_error)) {
        result.status = CalibrationPreparationStatus::InvalidRequest;
        result.error  = std::move(shaper_error);
        return result;
    }
    if (!validate_input_shaping_axes(request, bundle->printers.get_edited_preset().config, shaper_error)) {
        result.status = CalibrationPreparationStatus::InvalidRequest;
        result.error  = std::move(shaper_error);
        return result;
    }

    // The actual precondition is only known after the calibration's new_project prompt resolves
    // Discard / partial Keep / Save. Plater invokes this hook immediately after new_project succeeds
    // and before it modifies any presets.
    std::optional<CalibrationContextCapture> context_capture;
    CalibrationPrepareOutcome                outcome;
    {
        CalibrationContextHookGuard hook_guard(plater, [&context_capture, bundle, filament_index]() {
            context_capture = capture_calibration_context(*bundle, filament_index);
        });
        // `prompts` is passed through unchanged: Ask keeps the normal new-project and preset prompts,
        // Skip keeps the automation behaviour. The Plater method owns all print and G-code changes.
        outcome = dispatch_calibration(plater, request, prompts);
    }
    switch (outcome) {
    case CalibrationPrepareOutcome::Cancelled:
        result.status = CalibrationPreparationStatus::Cancelled;
        return result;
    case CalibrationPrepareOutcome::Failed:
        result.status = CalibrationPreparationStatus::Failed;
        result.error  = "the calibration test could not be prepared";
        return result;
    case CalibrationPrepareOutcome::Prepared: break;
    }

    result.status = CalibrationPreparationStatus::Prepared;
    if (!context_capture) {
        // A prepared path that did not report its prompt-resolved precondition cannot be recorded
        // safely. Do not fall back to a pre-dispatch snapshot.
        result.limitations.push_back("the calibration did not report its post-prompt context; the recipe was not written");
        result.objects_complete = false;
        return result;
    }

    CalibrationRecipe recipe;
    recipe.version                   = calibration_recipe_version;
    recipe.provider                  = kCalibrationRequestProvider;
    recipe.calibration_id            = request.calibration_id;
    recipe.parameters                = encoded.parameters;
    recipe.context.printer_preset    = context_capture->printer_preset;
    recipe.context.process_preset    = context_capture->process_preset;
    recipe.context.filament_preset   = context_capture->filament_preset;
    recipe.context.filament_index    = filament_index;
    recipe.context.extruder_index    = extruder_index;
    recipe.context.extensions.emplace(kCalibrationContextSnapshotMember, context_capture->snapshot);

    CollectedObjectRoles roles = collect_object_roles(plater, request);
    recipe.objects             = std::move(roles.roles);
    result.objects_complete    = roles.complete;

    nlohmann::json role_metadata = nlohmann::json::object();
    role_metadata["version"]            = calibration_object_roles_version;
    role_metadata["complete"]           = roles.complete;
    role_metadata["expected_count"]     = plater.model().objects.size();
    role_metadata["recorded_count"]     = recipe.objects.size();
    role_metadata["verification_scope"] = calibration_object_verification_scope;
    role_metadata["full_verification"]  = false;
    role_metadata["limitations"]        = roles.limitations;
    recipe.extensions.emplace(kCalibrationObjectRolesMember, std::move(role_metadata));

    result.limitations = std::move(roles.limitations);

    const CalibrationRecipeSerializeResult serialized = serialize_calibration_recipe(recipe);
    if (!serialized.ok()) {
        result.limitations.push_back("the calibration recipe was not written: " +
                                     std::string(calibration_recipe_status_name(serialized.status)) + ": " + serialized.error);
        result.objects_complete = false;
        return result;
    }

    // Project metadata only. Print state, presets and the G-code the Plater method prepared are left
    // exactly as that method left them.
    plater.model().calibration_recipe = serialized.json;
    result.recipe                     = std::move(recipe);
    result.recipe_json                = serialized.json;
    return result;
}

nlohmann::json plugin_calibration_context(const PresetBundle& bundle)
{
    const CalibrationContextCapture context = capture_calibration_context(bundle, 0);
    return {{"printer_preset", context.printer_preset}, {"process_preset", context.process_preset},
            {"filament_preset", context.filament_preset}, {"settings", context.snapshot}};
}

CalibrationPreparationResult prepare_plugin_calibration_plan(Plater& plater, const std::string& provider,
                                                            const std::string& id, const nlohmann::json& parameters,
                                                            const PluginCalibrationPlan& plan, Ops::Prompts prompts)
{
    CalibrationPreparationResult result;
    PresetBundle* bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr) {
        result.status = CalibrationPreparationStatus::Failed;
        result.error = "no preset bundle is loaded";
        return result;
    }
    // Check the recipe's bounded payload before the project replacement prompt. In particular,
    // a large but otherwise valid parameters object must not destroy the project and only then
    // fail recipe serialization.
    CalibrationRecipe draft;
    draft.version = calibration_recipe_version;
    draft.provider = provider;
    draft.calibration_id = id;
    draft.parameters = parameters;
    const CalibrationContextCapture before = capture_calibration_context(*bundle, 0);
    draft.context.printer_preset = before.printer_preset;
    draft.context.process_preset = before.process_preset;
    draft.context.filament_preset = before.filament_preset;
    draft.context.extensions.emplace(kCalibrationContextSnapshotMember, before.snapshot);
    draft.extensions.emplace("orca.plugin_calibration_version", 1);
    for (const auto& object : plan.objects) {
        CalibrationRecipeObjectRole role;
        role.role = object.role;
        role.name = object.name;
        role.fingerprint = "0000000000000000";
        draft.objects.push_back(std::move(role));
    }
    const CalibrationRecipeSerializeResult preflight = serialize_calibration_recipe(draft);
    if (!preflight.ok()) {
        result.status = CalibrationPreparationStatus::InvalidRequest;
        result.error = "invalid plugin calibration recipe: " + preflight.error;
        return result;
    }
    std::optional<CalibrationContextCapture> context;
    Plater::CalibrationOutcome outcome;
    {
        CalibrationContextHookGuard guard(plater, [&] { context = capture_calibration_context(*bundle, 0); });
        outcome = plater.calib_plugin_plan(plan, prompts);
    }
    if (outcome != Plater::CalibrationOutcome::Prepared) {
        result.status = outcome == Plater::CalibrationOutcome::Cancelled ? CalibrationPreparationStatus::Cancelled :
                                                                         CalibrationPreparationStatus::Failed;
        result.error = outcome == Plater::CalibrationOutcome::Failed ? "the plugin calibration could not be prepared" : "";
        return result;
    }
    result.status = CalibrationPreparationStatus::Prepared;
    if (!context) {
        result.limitations.push_back("the calibration context was not captured; the recipe was not written");
        return result;
    }
    if (context->snapshot != before.snapshot || context->printer_preset != before.printer_preset ||
        context->process_preset != before.process_preset || context->filament_preset != before.filament_preset) {
        result.limitations.push_back("the calibration context changed during project replacement; the recipe was not written");
        return result;
    }
    CalibrationRecipe recipe;
    recipe.version = calibration_recipe_version;
    recipe.provider = provider;
    recipe.calibration_id = id;
    recipe.parameters = parameters;
    recipe.extensions.emplace("orca.plugin_calibration_version", 1);
    recipe.context.printer_preset = context->printer_preset;
    recipe.context.process_preset = context->process_preset;
    recipe.context.filament_preset = context->filament_preset;
    recipe.context.filament_index = 0;
    recipe.context.extruder_index = 0;
    recipe.context.extensions.emplace(kCalibrationContextSnapshotMember, context->snapshot);

    CollectedObjectRoles roles = collect_object_roles(plater, CalibrationRequest{});
    for (auto& role : roles.roles) {
        const auto found = std::find_if(plan.objects.begin(), plan.objects.end(),
                                        [&role](const auto& object) { return object.name == role.name; });
        if (found == plan.objects.end()) {
            roles.complete = false;
            roles.limitations.push_back("an object could not be matched to its plugin calibration role");
        } else {
            role.role = found->role;
        }
    }
    recipe.objects = std::move(roles.roles);
    recipe.extensions.emplace(kCalibrationObjectRolesMember,
                              nlohmann::json{{"version", calibration_object_roles_version}, {"complete", roles.complete},
                                             {"expected_count", plater.model().objects.size()},
                                             {"recorded_count", recipe.objects.size()},
                                             {"verification_scope", calibration_object_verification_scope},
                                             {"full_verification", false}, {"limitations", roles.limitations}});
    result.objects_complete = roles.complete;
    result.limitations = std::move(roles.limitations);
    const CalibrationRecipeSerializeResult serialized = serialize_calibration_recipe(recipe);
    if (!serialized.ok()) {
        result.objects_complete = false;
        result.limitations.push_back("the calibration recipe was not written: " + serialized.error);
        return result;
    }
    plater.model().calibration_recipe = serialized.json;
    result.recipe = std::move(recipe);
    result.recipe_json = serialized.json;
    return result;
}

const char* calibration_resume_issue_code_name(CalibrationResumeIssueCode code)
{
    switch (code) {
    case CalibrationResumeIssueCode::NoRecipe: return "no_recipe";
    case CalibrationResumeIssueCode::MalformedRecipe: return "malformed_recipe";
    case CalibrationResumeIssueCode::UnsupportedRecipeVersion: return "unsupported_recipe_version";
    case CalibrationResumeIssueCode::InvalidRecipe: return "invalid_recipe";
    case CalibrationResumeIssueCode::UnknownProvider: return "unknown_provider";
    case CalibrationResumeIssueCode::UnknownCalibrationId: return "unknown_calibration_id";
    case CalibrationResumeIssueCode::InvalidParameters: return "invalid_parameters";
    case CalibrationResumeIssueCode::UnsupportedShaperType: return "unsupported_shaper_type";
    case CalibrationResumeIssueCode::InputShapingAxesMismatch: return "input_shaping_axes_mismatch";
    case CalibrationResumeIssueCode::TemperatureBoundUnavailable: return "temperature_bound_unavailable";
    case CalibrationResumeIssueCode::TemperatureExceedsFilamentRange: return "temperature_exceeds_filament_range";
    case CalibrationResumeIssueCode::MissingContextSnapshot: return "missing_context_snapshot";
    case CalibrationResumeIssueCode::UnsupportedContextVerification: return "unsupported_context_verification";
    case CalibrationResumeIssueCode::EffectiveConfigMismatch: return "effective_config_mismatch";
    case CalibrationResumeIssueCode::UnsavedPresetChanges: return "unsaved_preset_changes";
    case CalibrationResumeIssueCode::ProjectEmbeddedPresetContext: return "project_embedded_preset_context";
    case CalibrationResumeIssueCode::PrinterConfigMismatch: return "printer_config_mismatch";
    case CalibrationResumeIssueCode::ProcessConfigMismatch: return "process_config_mismatch";
    case CalibrationResumeIssueCode::FilamentConfigMismatch: return "filament_config_mismatch";
    case CalibrationResumeIssueCode::NozzleConfigMismatch: return "nozzle_config_mismatch";
    case CalibrationResumeIssueCode::BedConfigMismatch: return "bed_config_mismatch";
    case CalibrationResumeIssueCode::ProjectMappingMismatch: return "project_mapping_mismatch";
    case CalibrationResumeIssueCode::MissingObjectRoleMetadata: return "missing_object_role_metadata";
    case CalibrationResumeIssueCode::UnsupportedObjectRoleVerification: return "unsupported_object_role_verification";
    case CalibrationResumeIssueCode::IncompleteObjectRoles: return "incomplete_object_roles";
    case CalibrationResumeIssueCode::ObjectCountMismatch: return "object_count_mismatch";
    case CalibrationResumeIssueCode::ObjectTargetMissing: return "object_target_missing";
    case CalibrationResumeIssueCode::ObjectTargetDuplicate: return "object_target_duplicate";
    case CalibrationResumeIssueCode::PrinterPresetMismatch: return "printer_preset_mismatch";
    case CalibrationResumeIssueCode::ProcessPresetMismatch: return "process_preset_mismatch";
    case CalibrationResumeIssueCode::FilamentPresetMismatch: return "filament_preset_mismatch";
    case CalibrationResumeIssueCode::FilamentIndexInvalid: return "filament_index_invalid";
    case CalibrationResumeIssueCode::ExtruderIndexInvalid: return "extruder_index_invalid";
    }
    return "unknown";
}

CalibrationResumeInspection inspect_calibration_resume(const Model& model, const PresetBundle& bundle)
{
    CalibrationResumeInspection inspection;
    inspection.recipe_json = model.calibration_recipe;
    if (inspection.recipe_json.empty()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::NoRecipe, "the project has no calibration recipe");
        return inspection;
    }

    CalibrationRecipeParseResult parsed = parse_calibration_recipe(inspection.recipe_json);
    if (!parsed.ok()) {
        CalibrationResumeIssueCode code = CalibrationResumeIssueCode::InvalidRecipe;
        if (parsed.status == CalibrationRecipeStatus::Malformed)
            code = CalibrationResumeIssueCode::MalformedRecipe;
        else if (parsed.status == CalibrationRecipeStatus::UnsupportedVersion)
            code = CalibrationResumeIssueCode::UnsupportedRecipeVersion;
        add_resume_issue(inspection, code, parsed.error);
        return inspection;
    }
    inspection.recipe = std::move(parsed.recipe);
    const CalibrationRecipe& recipe = *inspection.recipe;

    if (recipe.provider != kCalibrationRequestProvider) {
        if (recipe.provider.rfind("plugin:", 0) == 0 && plugin_calibration_available(recipe.provider, recipe.calibration_id)) {
            const auto version = recipe.extensions.find("orca.plugin_calibration_version");
            if (version == recipe.extensions.end() || !version->second.is_number_integer() || version->second != 1 ||
                !recipe.parameters.is_object()) {
                add_resume_issue(inspection, CalibrationResumeIssueCode::InvalidParameters,
                                 "the plugin calibration recipe version or parameters are unsupported");
                return inspection;
            }
            CalibrationRequest context_request;
            context_request.params.filament_id = recipe.context.filament_index;
            context_request.params.extruder_id = recipe.context.extruder_index;
            inspection.plugin_request = true;
            inspect_current_context(recipe, context_request, bundle, inspection);
            inspect_context_snapshot(recipe, bundle, inspection);
            inspect_object_roles(model, recipe, inspection);
            add_resume_limitations(inspection);
            return inspection;
        }
        // No same-named provider substitution when the exact plugin is missing.
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnknownProvider,
                         "the recipe provider \"" + recipe.provider + "\" is not the built-in \"" +
                             std::string(kCalibrationRequestProvider) + "\"");
        return inspection;
    }

    CalibrationRequestDecodeResult decoded = decode_calibration_request(recipe.calibration_id, recipe.parameters);
    if (!decoded.ok()) {
        add_resume_issue(inspection,
                         decoded.status == CalibrationRequestStatus::UnknownId ? CalibrationResumeIssueCode::UnknownCalibrationId :
                                                                                CalibrationResumeIssueCode::InvalidParameters,
                         decoded.error);
        return inspection;
    }
    inspection.request = std::move(decoded.request);
    const CalibrationRequest& request = *inspection.request;

    // Untrusted saved recipes get the codec's stricter resume ceiling before any activation. This is
    // separate from the manual GUI/MCP input policy and never applies arbitrary recipe G-code.
    const CalibrationResumeValidationResult resume_validation = validate_calibration_request_for_resume(request);
    if (!resume_validation.ok()) {
        add_resume_issue(inspection, CalibrationResumeIssueCode::InvalidParameters, resume_validation.error);
        return inspection;
    }

    std::string shaper_error;
    if (!validate_input_shaping_shaper(request, bundle.printers.get_edited_preset().config, shaper_error))
        add_resume_issue(inspection, CalibrationResumeIssueCode::UnsupportedShaperType, std::move(shaper_error));
    if (!validate_input_shaping_axes(request, bundle.printers.get_edited_preset().config, shaper_error))
        add_resume_issue(inspection, CalibrationResumeIssueCode::InputShapingAxesMismatch, std::move(shaper_error));

    inspect_current_context(recipe, request, bundle, inspection);
    inspect_context_snapshot(recipe, bundle, inspection);
    if (inspection.issues.empty())
        inspect_temperature_bounds(recipe, request, bundle, inspection);
    inspect_object_roles(model, recipe, inspection);
    add_resume_limitations(inspection);
    return inspection;
}

CalibrationPreparationResult execute_calibration_resume(Plater& plater, const CalibrationResumeInspection& inspection,
                                                        bool user_confirmed)
{
    CalibrationPreparationResult result;
    if (!user_confirmed) {
        result.status = CalibrationPreparationStatus::Failed;
        result.error  = "the user did not confirm resuming the calibration test";
        return result;
    }

    PresetBundle* bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr) {
        result.status = CalibrationPreparationStatus::Failed;
        result.error  = "no preset bundle is loaded";
        return result;
    }

    // Re-inspect immediately before the normal project replacement prompt. Dirty relevant presets and
    // project-embedded selected presets are refused by the inspection before any mutation, so the
    // prompt cannot change the context the caller approved.
    const CalibrationResumeInspection current = inspect_calibration_resume(plater.model(), *bundle);
    if (!current.available()) {
        result.status = CalibrationPreparationStatus::Failed;
        result.error  = "the calibration recipe is not resume-ready: " + resume_issue_summary(current.issues);
        return result;
    }
    if (current.recipe_json != inspection.recipe_json) {
        result.status = CalibrationPreparationStatus::Failed;
        result.error  = "the project's calibration recipe changed after the inspection";
        return result;
    }

    if (current.plugin_request) {
        std::string error;
        bool cancelled = false;
        if (!prepare_plugin_calibration(plater, current.recipe->provider, current.recipe->calibration_id,
                                        current.recipe->parameters, Ops::Prompts::Ask, error, &cancelled)) {
            result.status = cancelled ? CalibrationPreparationStatus::Cancelled : CalibrationPreparationStatus::Failed;
            result.error = std::move(error);
            return result;
        }
        result.status = CalibrationPreparationStatus::Prepared;
        return result;
    }
    // The ordinary preparation path preserves the normal project save/discard/cancel prompt.
    return prepare_calibration(plater, *current.request, Ops::Prompts::Ask);
}

} // namespace GUI
} // namespace Slic3r
