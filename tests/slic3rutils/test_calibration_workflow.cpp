#include <catch2/catch_all.hpp>

#include "catch2/catch_test_macros.hpp"
#include "catch2/generators/catch_generators.hpp"
#include "catch2/catch_message.hpp"
#include "slic3r/GUI/CalibrationWorkflow.hpp"

#include "libslic3r/CalibrationRecipe.hpp"
#include "libslic3r/CalibrationRequest.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <ios>
#include <libslic3r/calib.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <locale>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Slic3r;
namespace GUI = Slic3r::GUI;

namespace {

constexpr const char* OBJECT_NAME     = "Retraction tower";
constexpr const char* DIFFERENT_VALUE = "inspection-test-different";

// Mirrors the private snapshot hash in CalibrationWorkflow.cpp. The recipe schema only carries the
// hashes, so a fixture that has to be accepted by the real inspector must produce the same bytes.
class StableHasher
{
public:
    void add_text(std::string_view text)
    {
        add_u64(static_cast<std::uint64_t>(text.size()));
        for (const char character : text)
            add_byte(static_cast<unsigned char>(character));
    }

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

// Keep this in lockstep with CalibrationWorkflow.cpp's private is_non_behavioral_preset_key().
// This copy has already drifted once; a public snapshot-hash helper would remove that coupling.
bool is_non_behavioral_preset_key(const std::string& key)
{
    static const std::set<std::string> keys = {
        "print_settings_id",
        "filament_settings_id",
        "printer_settings_id",
        "sla_print_settings_id",
        "sla_material_settings_id",
        "inherits",
        "renamed_from",
        "compatible_printers",
        "compatible_prints",
        "compatible_printers_condition",
        "compatible_prints_condition",
        "default_print_profile",
        "default_filament_profile",
        "thumbnails",
        "different_settings_to_system",
        "filament_ids",
        "compatible_machine_expression_group",
        "compatible_process_expression_group",
        "inherits_group",
        "print_compatible_printers",
        "extruder_ams_count",
        // Host connection credentials and endpoints never enter the recipe or its hashes.
        "bbl_use_printhost",
        "print_host",
        "print_host_webui",
        "printhost_apikey",
        "printhost_port",
        "printhost_cafile",
        "printhost_user",
        "printhost_password",
        "printhost_ssl_ignore_revoke",
        "printhost_authorization_type",
    };
    return keys.count(key) != 0;
}

void hash_behavioral_config(StableHasher& hasher, const DynamicPrintConfig& config)
{
    t_config_option_keys keys = config.keys();
    std::sort(keys.begin(), keys.end());
    std::size_t count = 0;
    for (const std::string& key : keys)
        if (!is_non_behavioral_preset_key(key))
            ++count;
    hasher.add_u64(static_cast<std::uint64_t>(count));
    for (const std::string& key : keys) {
        if (is_non_behavioral_preset_key(key))
            continue;
        hasher.add_text(key);
        hasher.add_text(config.opt_serialize(key));
    }
}

std::string config_snapshot_hash(std::string_view domain, const DynamicPrintConfig& config)
{
    StableHasher hasher;
    hasher.add_text("orca.calibration.context.config");
    hasher.add_i32(GUI::calibration_context_snapshot_version);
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

// A real bundle with one selectable physical filament slot. The names are the bundle's own default
// placeholders; the recipe context is filled from them below, exactly as prepare_calibration does.
void prepare_bundle(PresetBundle& bundle)
{
    bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values = {""};
    bundle.filament_presets                                                      = {bundle.filaments.get_edited_preset().name};
}

// Apply the same override to the selected and edited filament so the change is not an unsaved edit.
void set_filament_config(PresetBundle& bundle, const DynamicPrintConfig& overrides)
{
    bundle.filaments.get_edited_preset().config.apply(overrides);
    bundle.filaments.get_selected_preset().config.apply(overrides);
}

void erase_filament_config(PresetBundle& bundle, const char* key)
{
    bundle.filaments.get_edited_preset().config.erase(key);
    bundle.filaments.get_selected_preset().config.erase(key);
}

void add_filament_slot(PresetBundle& bundle, const std::string& name, int upper_temperature)
{
    DynamicPrintConfig config;
    config.set_key_value("nozzle_temperature_range_high", new ConfigOptionInts({upper_temperature}));
    bundle.filaments.load_preset("", name, config, false);
    bundle.filament_presets.push_back(name);
    bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.push_back("");
}

const DynamicPrintConfig& filament_config_for_slot(const PresetBundle& bundle, const std::string& slot_name)
{
    const Preset& edited = bundle.filaments.get_edited_preset();
    if (edited.name == slot_name)
        return edited.config;
    const Preset* preset = bundle.filaments.find_preset(slot_name);
    return preset != nullptr ? preset->config : edited.config;
}

nlohmann::json context_snapshot_for(const CalibrationRecipe& recipe, const PresetBundle& bundle)
{
    const DynamicPrintConfig& printer_config  = bundle.printers.get_edited_preset().config;
    const DynamicPrintConfig& process_config  = bundle.prints.get_edited_preset().config;
    const DynamicPrintConfig& filament_config = filament_config_for_slot(bundle, recipe.context.filament_preset);
    const DynamicPrintConfig full_config      = bundle.full_config();

    nlohmann::json project_mapping = nlohmann::json::object();
    for (const char* key : {"filament_map", "filament_map_mode", "filament_volume_map", "filament_nozzle_map", "nozzle_volume_type",
                            "has_filament_switcher", "enable_filament_dynamic_map"})
        project_mapping[key] = option_snapshot(bundle.project_config, key);

    const bool prepared_with_unsaved_presets = bundle.printers.current_is_dirty() || bundle.prints.current_is_dirty() ||
                                               (bundle.filaments.current_is_dirty() &&
                                                bundle.filaments.get_edited_preset().name == recipe.context.filament_preset);

    nlohmann::json snapshot                   = nlohmann::json::object();
    snapshot["version"]                       = GUI::calibration_context_snapshot_version;
    snapshot["prepared_with_unsaved_presets"] = prepared_with_unsaved_presets;
    snapshot["full_config_hash"]              = config_snapshot_hash("full", full_config);
    snapshot["printer_config_hash"]           = config_snapshot_hash("printer", printer_config);
    snapshot["process_config_hash"]           = config_snapshot_hash("process", process_config);
    snapshot["filament_config_hash"]          = config_snapshot_hash("filament", filament_config);
    snapshot["nozzle_diameters"]              = option_snapshot(printer_config, "nozzle_diameter");
    snapshot["printable_area"]                = option_snapshot(printer_config, "printable_area");
    snapshot["printable_height"]              = option_snapshot(printer_config, "printable_height");
    snapshot["bed_exclude_area"]              = option_snapshot(printer_config, "bed_exclude_area");
    snapshot["curr_bed_type"]                 = option_snapshot(bundle.project_config, "curr_bed_type");
    snapshot["project_mapping"]               = std::move(project_mapping);
    return snapshot;
}

ModelObject* add_calibration_object(Model& model, const std::string& name)
{
    ModelObject* object = model.add_object();
    object->name        = name;
    object->add_volume(make_cube(20., 20., 20.), ModelVolumeType::MODEL_PART, false);
    object->add_instance();
    return object;
}

CalibrationRequest retraction_request()
{
    CalibrationRequest request;
    request.calibration_id = kCalibrationIdRetraction;
    request.params.mode    = CalibMode::Calib_Retraction_tower;
    request.params.start   = 0.;
    request.params.end     = 2.;
    request.params.step    = 0.1;
    return request;
}

CalibrationRequest temperature_request(double start, double end)
{
    CalibrationRequest request;
    request.calibration_id             = kCalibrationIdTemperature;
    request.params.mode                = CalibMode::Calib_Temp_Tower;
    request.params.start               = start;
    request.params.end                 = end;
    request.params.step                = 5.;
    request.params.test_model          = 0;
    request.params.nozzle_based_resize = true;
    return request;
}

std::string object_role_for(const CalibrationRequest& request)
{
    if (request.calibration_id == kCalibrationIdTemperature)
        return "temperature_tower";
    if (request.calibration_id == kCalibrationIdRetraction)
        return "retraction_tower";
    if (request.calibration_id == kCalibrationIdInputShapingFrequency)
        return "input_shaping_frequency_model";
    return "calibration_object";
}

CalibrationRecipe complete_recipe(const ModelObject& object, const PresetBundle& bundle, const CalibrationRequest& request)
{
    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());

    CalibrationRecipe recipe;
    recipe.version        = calibration_recipe_version;
    recipe.provider       = kCalibrationRequestProvider;
    recipe.calibration_id = request.calibration_id;
    recipe.parameters     = encoded.parameters;

    const int filament_index       = request.params.filament_id;
    recipe.context.printer_preset  = bundle.printers.get_edited_preset().name;
    recipe.context.process_preset  = bundle.prints.get_edited_preset().name;
    recipe.context.filament_preset = filament_index >= 0 && size_t(filament_index) < bundle.filament_presets.size() ?
                                         bundle.filament_presets[size_t(filament_index)] :
                                         bundle.filament_presets.front();
    recipe.context.filament_index  = filament_index;
    recipe.context.extruder_index  = request.params.extruder_id;
    recipe.context.extensions.emplace(GUI::kCalibrationContextSnapshotMember, context_snapshot_for(recipe, bundle));

    CalibrationRecipeObjectRole role;
    role.role        = object_role_for(request);
    role.name        = object.name;
    role.fingerprint = GUI::calibration_object_fingerprint(object);
    role.extensions.emplace(GUI::kCalibrationObjectBackupIdMember, 1);
    role.extensions.emplace(GUI::kCalibrationObjectGeometryHashMember, role.fingerprint);
    role.extensions.emplace(GUI::kCalibrationObjectFingerprintVersionMember, GUI::calibration_object_fingerprint_version);
    recipe.objects.push_back(std::move(role));

    // What prepare_calibration writes after a complete single-object test.
    nlohmann::json metadata        = nlohmann::json::object();
    metadata["version"]            = GUI::calibration_object_roles_version;
    metadata["complete"]           = true;
    metadata["expected_count"]     = 1;
    metadata["recorded_count"]     = 1;
    metadata["verification_scope"] = GUI::calibration_object_verification_scope;
    metadata["full_verification"]  = false;
    metadata["limitations"]        = nlohmann::json::array();
    recipe.extensions.emplace(GUI::kCalibrationObjectRolesMember, std::move(metadata));
    return recipe;
}

std::string store_recipe(Model& model, const CalibrationRecipe& recipe)
{
    const CalibrationRecipeSerializeResult serialized = serialize_calibration_recipe(recipe);
    REQUIRE(serialized.ok());
    model.calibration_recipe = serialized.json;
    return serialized.json;
}

bool has_issue(const GUI::CalibrationResumeInspection& inspection, GUI::CalibrationResumeIssueCode code)
{
    return std::any_of(inspection.issues.begin(), inspection.issues.end(),
                       [code](const GUI::CalibrationResumeIssue& issue) { return issue.code == code; });
}

void make_unequal(nlohmann::json& value)
{
    if (value.is_array())
        value = nlohmann::json::array({DIFFERENT_VALUE});
    else if (value.is_boolean())
        value = !value.get<bool>();
    else if (value.is_number())
        value = value.get<double>() + 1.;
    else if (value.is_string())
        value = DIFFERENT_VALUE;
    else if (value.is_object())
        value[DIFFERENT_VALUE] = true;
    else
        value = DIFFERENT_VALUE;
}

void mutate_snapshot_field(nlohmann::json& snapshot, const std::string& field)
{
    if (field == "nozzle_diameters")
        make_unequal(snapshot[field]);
    else if (field.rfind("project_mapping.", 0) == 0)
        make_unequal(snapshot["project_mapping"][field.substr(16)]);
    else
        make_unequal(snapshot[field]);
}

void set_preset_value(PresetCollection& collection, const char* key, const char* value)
{
    collection.get_edited_preset().config.set_deserialize_strict({{key, value}});
    collection.get_selected_preset().config.set_deserialize_strict({{key, value}});
}

// One complete, resume-ready project: a real model object plus a recipe that records its role and the
// bundle's current preset, project and bed selection.
struct WorkflowFixture
{
    Model model;
    PresetBundle bundle;
    ModelObject* object = nullptr;
    CalibrationRecipe recipe;
    std::string json;

    WorkflowFixture()
    {
        prepare_bundle(bundle);
        object = add_calibration_object(model, OBJECT_NAME);
        recipe = complete_recipe(*object, bundle, retraction_request());
        json   = store_recipe(model, recipe);
    }
};

} // namespace

TEST_CASE("Inspection reports a project without a calibration recipe", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::NoRecipe);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.recipe_json.empty());
    CHECK_FALSE(inspection.recipe.has_value());
    CHECK_FALSE(inspection.request.has_value());
}

TEST_CASE("Inspection accepts a complete recipe whose live context and object match", "[CalibrationWorkflow]")
{
    WorkflowFixture fixture;
    const std::string recipe_json = fixture.model.calibration_recipe;

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    CHECK(inspection.recipe_json == recipe_json);
    CHECK(fixture.model.calibration_recipe == recipe_json); // inspect never writes to the project
    CHECK(inspection.issues.empty());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.available());
    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    CHECK(inspection.recipe->provider == kCalibrationRequestProvider);
    CHECK(inspection.request->calibration_id == kCalibrationIdRetraction);
    CHECK(inspection.request->params.mode == CalibMode::Calib_Retraction_tower);
    CHECK(inspection.recipe->context.extensions.count(GUI::kCalibrationContextSnapshotMember) == 1u);
    REQUIRE(inspection.recipe->objects.size() == 1u);
    CHECK(inspection.recipe->objects.front().fingerprint == GUI::calibration_object_fingerprint(*fixture.object));
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
    CHECK(inspection.verification_scope == GUI::calibration_object_verification_scope);
    CHECK_FALSE(inspection.full_verification);
    CHECK_FALSE(inspection.limitations.empty());
}

TEST_CASE("Inspection rejects malformed, non-exact-provider and future-version recipes", "[CalibrationWorkflow]")
{
    const std::string scenario = GENERATE(std::string("malformed"), std::string("unknown provider"), std::string("near-match provider"),
                                          std::string("unsupported version"));
    CAPTURE(scenario);

    WorkflowFixture fixture;
    GUI::CalibrationResumeIssueCode expected = GUI::CalibrationResumeIssueCode::MalformedRecipe;
    bool recipe_survives                     = false;
    std::string expected_provider;

    if (scenario == "malformed") {
        fixture.model.calibration_recipe = "{ not json";
    } else if (scenario == "unknown provider" || scenario == "near-match provider") {
        expected_provider                = scenario == "unknown provider" ? "third.party" : "Orca";
        nlohmann::json document          = nlohmann::json::parse(fixture.json);
        document["provider"]             = expected_provider;
        fixture.model.calibration_recipe = document.dump();
        expected                         = GUI::CalibrationResumeIssueCode::UnknownProvider;
        recipe_survives                  = true;
    } else {
        nlohmann::json document          = nlohmann::json::parse(fixture.json);
        document["version"]              = calibration_recipe_version + 1;
        fixture.model.calibration_recipe = document.dump();
        expected                         = GUI::CalibrationResumeIssueCode::UnsupportedRecipeVersion;
    }

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == expected);
    CHECK_FALSE(inspection.issues.front().detail.empty());
    CHECK_FALSE(inspection.available());
    CHECK(inspection.recipe_json == fixture.model.calibration_recipe);
    CHECK(inspection.recipe.has_value() == recipe_survives);
    CHECK_FALSE(inspection.request.has_value());
    if (recipe_survives) {
        REQUIRE(inspection.recipe.has_value());
        CHECK(inspection.recipe->provider == expected_provider);
    }
}

TEST_CASE("Inspection rejects a recipe that has lost its object-role metadata", "[CalibrationWorkflow]")
{
    WorkflowFixture fixture;
    nlohmann::json document = nlohmann::json::parse(fixture.json);
    document.erase(GUI::kCalibrationObjectRolesMember);
    fixture.model.calibration_recipe = document.dump();

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::MissingObjectRoleMetadata);
    CHECK_FALSE(inspection.available());
    REQUIRE(inspection.matched_object_indices.size() == 1u);
    CHECK(inspection.matched_object_indices.front() == std::size_t(-1));
    CHECK(inspection.verification_scope.empty());
    CHECK_FALSE(inspection.full_verification);
}

TEST_CASE("Inspection matches a live object by content after it is renamed", "[CalibrationWorkflow]")
{
    WorkflowFixture fixture;
    fixture.object->name = "Renamed calibration object";

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    CHECK(inspection.issues.empty());
    CHECK(inspection.available());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects a recipe after the live object's content changes", "[CalibrationWorkflow]")
{
    WorkflowFixture fixture;
    const std::string original_fingerprint = GUI::calibration_object_fingerprint(*fixture.object);
    fixture.object->volumes.front()->set_mesh(make_cube(10., 10., 10.));
    REQUIRE(GUI::calibration_object_fingerprint(*fixture.object) != original_fingerprint);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::ObjectTargetMissing);
    CHECK_FALSE(inspection.available());
    REQUIRE(inspection.matched_object_indices.size() == 1u);
    CHECK(inspection.matched_object_indices.front() == std::size_t(-1));
}

TEST_CASE("Inspection rejects a recipe when two live objects share the recorded content", "[CalibrationWorkflow]")
{
    WorkflowFixture fixture;
    const std::string fingerprint = GUI::calibration_object_fingerprint(*fixture.object);

    // The recipe recorded one object; the project now has a second copy with the same content, so the
    // count changed and the recorded fingerprint matches two live objects.
    ModelObject* duplicate = add_calibration_object(fixture.model, "Duplicate retraction tower");
    REQUIRE(GUI::calibration_object_fingerprint(*duplicate) == fingerprint);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    CHECK(has_issue(inspection, GUI::CalibrationResumeIssueCode::ObjectCountMismatch));
    CHECK(has_issue(inspection, GUI::CalibrationResumeIssueCode::ObjectTargetDuplicate));
    CHECK_FALSE(inspection.available());
    REQUIRE(inspection.matched_object_indices.size() == 1u);
    CHECK(inspection.matched_object_indices.front() == std::size_t(-1));
}

TEST_CASE("Inspection requires a supported context snapshot", "[CalibrationWorkflow]")
{
    const std::string scenario = GENERATE(std::string("missing"), std::string("not object"), std::string("version"),
                                          std::string("unsaved flag"), std::string("full hash"), std::string("project mapping"),
                                          std::string("mapping field"), std::string("bed field"));
    CAPTURE(scenario);

    WorkflowFixture fixture;
    nlohmann::json document = nlohmann::json::parse(fixture.json);
    auto& context           = document["context"];

    GUI::CalibrationResumeIssueCode expected = GUI::CalibrationResumeIssueCode::UnsupportedContextVerification;
    if (scenario == "missing") {
        context.erase(GUI::kCalibrationContextSnapshotMember);
        expected = GUI::CalibrationResumeIssueCode::MissingContextSnapshot;
    } else if (scenario == "not object") {
        context[GUI::kCalibrationContextSnapshotMember] = "not an object";
    } else {
        auto& snapshot = context[GUI::kCalibrationContextSnapshotMember];
        if (scenario == "version")
            snapshot["version"] = GUI::calibration_context_snapshot_version + 1;
        else if (scenario == "unsaved flag")
            snapshot.erase("prepared_with_unsaved_presets");
        else if (scenario == "full hash")
            snapshot.erase("full_config_hash");
        else if (scenario == "project mapping")
            snapshot.erase("project_mapping");
        else if (scenario == "mapping field")
            snapshot["project_mapping"].erase("filament_map");
        else
            snapshot.erase("printable_area");
    }
    fixture.model.calibration_recipe = document.dump();

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == expected);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects a changed effective configuration", "[CalibrationWorkflow]")
{
    WorkflowFixture fixture;
    fixture.bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values = {0.5};

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::EffectiveConfigMismatch);
    CHECK_FALSE(has_issue(inspection, GUI::CalibrationResumeIssueCode::PrinterConfigMismatch));
    CHECK_FALSE(has_issue(inspection, GUI::CalibrationResumeIssueCode::ProcessConfigMismatch));
    CHECK_FALSE(has_issue(inspection, GUI::CalibrationResumeIssueCode::FilamentConfigMismatch));
    CHECK_FALSE(has_issue(inspection, GUI::CalibrationResumeIssueCode::UnsavedPresetChanges));
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects changed printer, process or filament preset settings", "[CalibrationWorkflow]")
{
    const std::string preset = GENERATE(std::string("printer"), std::string("process"), std::string("filament"));
    CAPTURE(preset);

    WorkflowFixture fixture;
    GUI::CalibrationResumeIssueCode expected = GUI::CalibrationResumeIssueCode::PrinterConfigMismatch;
    if (preset == "printer") {
        set_preset_value(fixture.bundle.printers, "printer_model", "Changed printer model");
    } else if (preset == "process") {
        set_preset_value(fixture.bundle.prints, "layer_height", "0.3");
        expected = GUI::CalibrationResumeIssueCode::ProcessConfigMismatch;
    } else {
        set_preset_value(fixture.bundle.filaments, "filament_flow_ratio", "1.2");
        expected = GUI::CalibrationResumeIssueCode::FilamentConfigMismatch;
    }

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    CHECK(has_issue(inspection, GUI::CalibrationResumeIssueCode::EffectiveConfigMismatch));
    CHECK(has_issue(inspection, expected));
    CHECK_FALSE(has_issue(inspection, GUI::CalibrationResumeIssueCode::UnsavedPresetChanges));
    REQUIRE(inspection.issues.size() == 2u);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects stale nozzle, bed and project-mapping snapshot fields", "[CalibrationWorkflow]")
{
    const std::string field = GENERATE(std::string("nozzle_diameters"), std::string("printable_area"), std::string("printable_height"),
                                       std::string("bed_exclude_area"), std::string("curr_bed_type"),
                                       std::string("project_mapping.filament_map"), std::string("project_mapping.filament_map_mode"),
                                       std::string("project_mapping.filament_volume_map"),
                                       std::string("project_mapping.filament_nozzle_map"),
                                       std::string("project_mapping.nozzle_volume_type"),
                                       std::string("project_mapping.has_filament_switcher"),
                                       std::string("project_mapping.enable_filament_dynamic_map"));
    CAPTURE(field);

    WorkflowFixture fixture;
    nlohmann::json document = nlohmann::json::parse(fixture.json);
    auto& snapshot          = document["context"][GUI::kCalibrationContextSnapshotMember];

    GUI::CalibrationResumeIssueCode expected = GUI::CalibrationResumeIssueCode::BedConfigMismatch;
    if (field == "nozzle_diameters")
        expected = GUI::CalibrationResumeIssueCode::NozzleConfigMismatch;
    else if (field.rfind("project_mapping.", 0) == 0)
        expected = GUI::CalibrationResumeIssueCode::ProjectMappingMismatch;

    mutate_snapshot_field(snapshot, field);
    fixture.model.calibration_recipe = document.dump();

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == expected);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection treats preset-name-only differences as non-blocking warnings", "[CalibrationWorkflow]")
{
    const std::string preset = GENERATE(std::string("printer"), std::string("process"), std::string("filament"));
    CAPTURE(preset);

    WorkflowFixture fixture;
    if (preset == "printer")
        fixture.recipe.context.printer_preset = "Renamed Printer";
    else if (preset == "process")
        fixture.recipe.context.process_preset = "Renamed Process";
    else
        fixture.recipe.context.filament_preset = "Renamed Filament";
    store_recipe(fixture.model, fixture.recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    CHECK(inspection.issues.empty());
    CHECK(inspection.available());
    REQUIRE(inspection.warnings.size() == 1u);
    CHECK_FALSE(inspection.warnings.front().empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects unsaved changes in relevant printer, process or filament presets", "[CalibrationWorkflow]")
{
    const std::string preset = GENERATE(std::string("printer"), std::string("process"), std::string("filament"));
    CAPTURE(preset);

    WorkflowFixture fixture;
    if (preset == "printer")
        fixture.bundle.printers.get_edited_preset().config.set_deserialize_strict({{"printer_model", "Unsaved printer model"}});
    else if (preset == "process")
        fixture.bundle.prints.get_edited_preset().config.set_deserialize_strict({{"layer_height", "0.3"}});
    else
        fixture.bundle.filaments.get_edited_preset().config.set_deserialize_strict({{"filament_flow_ratio", "1.2"}});

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::UnsavedPresetChanges);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects project-embedded selected presets", "[CalibrationWorkflow]")
{
    const std::string preset = GENERATE(std::string("printer"), std::string("process"), std::string("filament"));
    CAPTURE(preset);

    WorkflowFixture fixture;
    if (preset == "printer")
        fixture.bundle.printers.get_selected_preset().is_project_embedded = true;
    else if (preset == "process")
        fixture.bundle.prints.get_selected_preset().is_project_embedded = true;
    else
        // The active slot's edited copy is what inspect_context_snapshot resolves for filament.
        fixture.bundle.filaments.get_edited_preset().is_project_embedded = true;

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::ProjectEmbeddedPresetContext);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection warns when a recipe was prepared with unsaved preset edits and they now match", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;
    prepare_bundle(bundle);
    ModelObject* object = add_calibration_object(model, OBJECT_NAME);
    bundle.printers.get_edited_preset().config.set_deserialize_strict({{"printer_model", "Unsaved printer model"}});

    const CalibrationRecipe recipe = complete_recipe(*object, bundle, retraction_request());
    store_recipe(model, recipe);
    // Apply the same setting to the selected preset: the effective config is unchanged, but there are
    // no unsaved changes left. The preparation flag still records that the recipe was captured dirty.
    bundle.printers.get_selected_preset().config.set_deserialize_strict({{"printer_model", "Unsaved printer model"}});

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    CHECK(inspection.issues.empty());
    CHECK(inspection.available());
    REQUIRE(inspection.warnings.size() == 1u);
    CHECK(inspection.warnings.front().find("unsaved") != std::string::npos);
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection excludes host credentials from the recipe and context hashes", "[CalibrationWorkflow]")
{
    const std::string key = GENERATE(std::string("print_host"), std::string("printhost_password"), std::string("printhost_apikey"));
    CAPTURE(key);

    WorkflowFixture fixture;
    // Change credentials after capture. If they entered the context hashes this would look like a
    // printer-config mismatch; they are deliberately excluded.
    set_preset_value(fixture.bundle.printers, key.c_str(), "inspection-secret-value");
    CHECK(fixture.model.calibration_recipe.find("inspection-secret-value") == std::string::npos);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    CHECK(inspection.issues.empty());
    CHECK(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects untrusted recipe values above the resume ceiling", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;
    prepare_bundle(bundle);
    ModelObject* object = add_calibration_object(model, OBJECT_NAME);

    CalibrationRequest request     = retraction_request();
    request.params.end             = calibration_resume_max_retraction + 1.;
    const CalibrationRecipe recipe = complete_recipe(*object, bundle, request);
    store_recipe(model, recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::InvalidParameters);
    CHECK_FALSE(inspection.issues.front().detail.empty());
    CHECK_FALSE(inspection.available());
    CHECK(inspection.matched_object_indices.empty());
}

TEST_CASE("Inspection rejects a temperature request above the selected filament's upper bound", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;
    prepare_bundle(bundle);
    DynamicPrintConfig overrides;
    overrides.set_key_value("nozzle_temperature_range_high", new ConfigOptionInts({240}));
    set_filament_config(bundle, overrides);
    ModelObject* object = add_calibration_object(model, "Temperature tower");

    const CalibrationRecipe recipe = complete_recipe(*object, bundle, temperature_request(250., 190.));
    store_recipe(model, recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::TemperatureExceedsFilamentRange);
    CHECK(inspection.issues.front().detail.find("250") != std::string::npos);
    CHECK(inspection.issues.front().detail.find("240") != std::string::npos);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection accepts a temperature request equal to the selected filament's upper bound", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;
    prepare_bundle(bundle);
    DynamicPrintConfig overrides;
    overrides.set_key_value("nozzle_temperature_range_high", new ConfigOptionInts({240}));
    set_filament_config(bundle, overrides);
    ModelObject* object = add_calibration_object(model, "Temperature tower");

    const CalibrationRecipe recipe = complete_recipe(*object, bundle, temperature_request(240., 190.));
    store_recipe(model, recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    CHECK(inspection.issues.empty());
    CHECK(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects a temperature request when the selected filament has no upper bound", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;
    prepare_bundle(bundle);
    erase_filament_config(bundle, "nozzle_temperature_range_high");
    ModelObject* object = add_calibration_object(model, "Temperature tower");

    const CalibrationRecipe recipe = complete_recipe(*object, bundle, temperature_request(220., 190.));
    store_recipe(model, recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::TemperatureBoundUnavailable);
    CHECK_FALSE(inspection.issues.front().detail.empty());
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects a temperature request when the selected variant has no matching bound", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;
    prepare_bundle(bundle);
    DynamicPrintConfig overrides;
    overrides.set_key_value("nozzle_temperature_range_high", new ConfigOptionInts({240, 260}));
    overrides.set_key_value("filament_extruder_variant", new ConfigOptionStrings({"Bowden Standard"}));
    set_filament_config(bundle, overrides);
    ModelObject* object = add_calibration_object(model, "Temperature tower");

    const CalibrationRecipe recipe = complete_recipe(*object, bundle, temperature_request(230., 190.));
    store_recipe(model, recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::TemperatureBoundUnavailable);
    CHECK_FALSE(inspection.issues.front().detail.empty());
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection checks the upper temperature bound of the selected filament slot", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;
    prepare_bundle(bundle);
    add_filament_slot(bundle, "Second Filament", 200);
    ModelObject* object = add_calibration_object(model, "Temperature tower");

    CalibrationRequest request     = temperature_request(210., 190.);
    request.params.filament_id     = 1;
    const CalibrationRecipe recipe = complete_recipe(*object, bundle, request);
    store_recipe(model, recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::TemperatureExceedsFilamentRange);
    CHECK(inspection.issues.front().detail.find("200") != std::string::npos);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects a context filament or extruder index that does not match the request", "[CalibrationWorkflow]")
{
    const std::string index = GENERATE(std::string("filament"), std::string("extruder"));
    CAPTURE(index);

    WorkflowFixture fixture;
    GUI::CalibrationResumeIssueCode expected = GUI::CalibrationResumeIssueCode::FilamentIndexInvalid;
    if (index == "filament") {
        fixture.recipe.context.filament_index = 1;
    } else {
        fixture.recipe.context.extruder_index = 1;
        expected                              = GUI::CalibrationResumeIssueCode::ExtruderIndexInvalid;
    }
    store_recipe(fixture.model, fixture.recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(fixture.model, fixture.bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    CHECK(has_issue(inspection, expected));
    CHECK_FALSE(inspection.available());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects an input shaping recipe with a shaper the printer does not offer", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;
    prepare_bundle(bundle);
    ModelObject* object = add_calibration_object(model, "Input shaping frequency model");

    CalibrationRequest request;
    request.calibration_id    = kCalibrationIdInputShapingFrequency;
    request.params.mode       = CalibMode::Calib_Input_shaping_freq;
    request.params.freqStartX = 20.;
    request.params.freqEndX   = 80.;
    request.params.freqStartY = 20.;
    request.params.freqEndY   = 80.;
    request.params.start      = 0.15;
    // Encode accepts the union of calibration shaper tokens. ZV is valid for Marlin 2/Klipper but
    // is not offered by the fixture's default Marlin Legacy printer, which is what inspection rejects.
    const t_config_enum_names& shaper_names = ConfigOptionEnum<InputShaperType>::get_enum_names();
    request.params.shaper_type              = shaper_names[static_cast<std::size_t>(InputShaperType::ZV)];
    const CalibrationRecipe recipe          = complete_recipe(*object, bundle, request);
    store_recipe(model, recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::UnsupportedShaperType);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}

TEST_CASE("Inspection rejects mismatched input shaping axes on RepRapFirmware", "[CalibrationWorkflow]")
{
    Model model;
    PresetBundle bundle;
    prepare_bundle(bundle);
    set_preset_value(bundle.printers, "gcode_flavor", "reprapfirmware");
    ModelObject* object = add_calibration_object(model, "Input shaping frequency model");

    CalibrationRequest request;
    request.calibration_id                  = kCalibrationIdInputShapingFrequency;
    request.params.mode                     = CalibMode::Calib_Input_shaping_freq;
    request.params.freqStartX               = 20.;
    request.params.freqEndX                 = 80.;
    request.params.freqStartY               = 30.;
    request.params.freqEndY                 = 90.;
    request.params.start                    = 0.15;
    const t_config_enum_names& shaper_names = ConfigOptionEnum<InputShaperType>::get_enum_names();
    request.params.shaper_type              = shaper_names[static_cast<std::size_t>(InputShaperType::MZV)];
    const CalibrationRecipe recipe          = complete_recipe(*object, bundle, request);
    store_recipe(model, recipe);

    const GUI::CalibrationResumeInspection inspection = GUI::inspect_calibration_resume(model, bundle);

    REQUIRE(inspection.recipe.has_value());
    REQUIRE(inspection.request.has_value());
    REQUIRE(inspection.issues.size() == 1u);
    CHECK(inspection.issues.front().code == GUI::CalibrationResumeIssueCode::InputShapingAxesMismatch);
    CHECK_FALSE(inspection.available());
    CHECK(inspection.warnings.empty());
    CHECK(inspection.matched_object_indices == std::vector<std::size_t>{0});
}
