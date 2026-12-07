#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "catch2/catch_message.hpp"
#include "catch2/matchers/catch_matchers.hpp"
#include "libslic3r/AdaptiveLayerMerge.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/NozzleInventory.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "test_utils.hpp"

#include <libslic3r/Format/ProjectStrategy.hpp>
#include <libslic3r/Semver.hpp>
#include <string>
#include <vector>
#include <utility>

using namespace Slic3r;

namespace {
void load_p3c(PresetBundle &bundle, const std::string &diameter = "0.6")
{
    PresetBundle library;
    library.load_vendor_configs_from_json(PROFILES_DIR, "OrcaFilamentLibrary", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, nullptr, false);
    bundle.load_vendor_configs_from_json(PROFILES_DIR, "BBL", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, &library, false);
    REQUIRE(bundle.error_count() == 0);
    for (Preset &printer : bundle.printers) printer.is_visible = true;
    for (Preset &process : bundle.prints) process.is_visible = true;
    REQUIRE(bundle.printers.select_preset_by_name("Bambu Lab P3C " + diameter + " nozzle", false));
    bundle.nozzle_inventory.select_printer(bundle.printers);
    bundle.nozzle_inventory.user_set_slots(0, {{"0.4", nvtStandard, NozzleSlotStatus::Normal},
        {"0.6", nvtStandard, NozzleSlotStatus::Normal}, {"0.6", nvtTPU285, NozzleSlotStatus::Normal}});
    bundle.set_num_filaments(2);
    bundle.filament_presets.assign(2, "Bambu PLA Basic @BBL P3C");
}
}

TEST_CASE("Multi diameter mode defaults off and is offered only on the P3C rack", "[MultiDiameter]")
{
    DynamicPrintConfig config;
    CHECK_FALSE(multi_nozzle_diameter_mode_enabled(config));
    CHECK_FALSE(supports_multi_nozzle_diameter_mode(config));
    config.set_deserialize_strict({{"printer_model", "Bambu Lab P3C"}, {"nozzle_diameter", "0.4"},
        {"extruder_max_nozzle_count", "7"}, {"handle_hotend_as_extruder", "1"}});
    CHECK(supports_multi_nozzle_diameter_mode(config));
    config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
    CHECK(multi_nozzle_diameter_mode_enabled(config));
    config.set_deserialize_strict("printer_model", "Bambu Lab X1 Carbon");
    CHECK_FALSE(supports_multi_nozzle_diameter_mode(config));
    config.set_deserialize_strict("printer_model", "Bambu Lab P3C");
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.4");
    CHECK_FALSE(supports_multi_nozzle_diameter_mode(config));
}

TEST_CASE("Multi diameter mode pins the canonical presets and stamps their mode", "[MultiDiameter]")
{
    PresetBundle bundle;
    load_p3c(bundle);
    REQUIRE(bundle.set_multi_nozzle_diameter_mode(true));
    CHECK(bundle.printers.get_edited_preset().config.opt_string("printer_variant") == canonical_multi_nozzle_printer_variant());
    CHECK(bundle.prints.get_selected_preset_name() == "0.20mm Standard @BBL P3C");
    CHECK(process_nozzle_diameter_mode_tag(bundle.prints.get_edited_preset().config) == "multi");
    CHECK(printer_nozzle_diameter_mode_tag(bundle.printers.get_edited_preset().config) == "multi");
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_diameter_map")->values == std::vector<std::string>{"0.6", "0.6"});
    REQUIRE(bundle.set_multi_nozzle_diameter_mode(false));
    CHECK_FALSE(multi_nozzle_diameter_mode_enabled(bundle.project_config));
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_diameter_map")->values == std::vector<std::string>{"", ""});
    CHECK(process_nozzle_diameter_mode_tag(bundle.prints.get_edited_preset().config) == "single");
    CHECK(printer_nozzle_diameter_mode_tag(bundle.printers.get_edited_preset().config) == "single");
}

TEST_CASE("Filament nozzle choices require an installed printable diameter and flow pair", "[MultiDiameter]")
{
    PresetBundle bundle;
    load_p3c(bundle);
    auto *active = bundle.filaments.find_preset("Bambu PLA Basic @BBL P3C", false);
    REQUIRE(active);
    active->is_visible = true;
    REQUIRE(bundle.filaments.select_preset_by_name(active->name, true));
    REQUIRE(bundle.set_multi_nozzle_diameter_mode(true));
    CHECK(bundle.filaments.get_selected_preset_name() == bundle.filament_presets[0]);
    REQUIRE(bundle.set_filament_nozzle(0, "0.4", nvtStandard));
    REQUIRE(bundle.set_filament_nozzle(1, "0.6", nvtStandard));
    CHECK_FALSE(bundle.set_filament_nozzle(1, "0.8", nvtStandard));
    CHECK_FALSE(bundle.set_filament_nozzle(1, "0.6", nvtTPU285));
    CHECK_FALSE(bundle.set_filament_nozzle(1, "0.6", nvtHighFlow));
    bundle.filament_presets[1] = "Bambu TPU 75A(2.85mm) @BBL P3C";
    const auto options = bundle.filament_nozzle_options(1);
    REQUIRE_FALSE(options.empty());
    for (const auto &option : options) CHECK(option.volume_type == nvtTPU285);
    REQUIRE(bundle.set_filament_nozzle(1, "0.6", nvtTPU285));
    CHECK_FALSE(bundle.set_filament_nozzle(1, "0.4", nvtStandard));
    bundle.update_num_filaments(0);
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_diameter_map")->values == std::vector<std::string>{"0.6"});
}

TEST_CASE("Multi diameter settings round trip through project 3mf", "[MultiDiameter][3mf]")
{
    PresetBundle source;
    load_p3c(source);
    REQUIRE(source.set_multi_nozzle_diameter_mode(true));
    REQUIRE(source.set_filament_nozzle(0, "0.4", nvtStandard));
    REQUIRE(source.set_filament_nozzle(1, "0.6", nvtStandard));
    DynamicPrintConfig config = source.full_config();
    Model model;
    ScopedTemporaryDir backup("orca-multi-diameter");
    ScopedTemporaryFile file(".3mf");
    model.set_backup_path(backup.string());
    model.add_object("cube", "", make_cube(10, 10, 10))->add_instance();
    const std::string path = file.string();
    StoreParams params;
    params.path = path.c_str();
    params.model = &model;
    params.config = &config;
    params.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence;
    REQUIRE(store_bbs_3mf(params));
    DynamicPrintConfig loaded;
    Model loaded_model;
    loaded_model.set_backup_path(backup.string());
    PlateDataPtrs plates;
    std::vector<Preset *> presets;
    bool bambu = false, orca = false;
    Semver version;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    REQUIRE(load_bbs_3mf(path.c_str(), &loaded, &substitutions, &loaded_model, &plates, &presets,
        &bambu, &orca, &version, nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig));
    for (const auto *key : {"multi_nozzle_diameter_mode", "filament_diameter_map",
                            "process_nozzle_diameter_mode", "printer_nozzle_diameter_mode"}) {
        CAPTURE(key);
        REQUIRE(loaded.has(key));
        CHECK(loaded.opt_serialize(key) == config.opt_serialize(key));
    }
    PresetBundle restored;
    load_p3c(restored);
    restored.load_config_model(path, std::move(loaded));
    CHECK(multi_nozzle_diameter_mode_enabled(restored.project_config));
    CHECK(restored.project_config.option<ConfigOptionStrings>("filament_diameter_map")->values == std::vector<std::string>{"0.4", "0.6"});
    for (auto *plate : plates) delete plate;
    for (auto *preset : presets) delete preset;
}

TEST_CASE("Nozzle resolution reads the selected diameters only while multi diameter mode is enabled", "[MultiDiameter]")
{
    DynamicPrintConfig config;
    config.set_deserialize_strict({{"nozzle_diameter", "0.4"}, {"printer_variant", "0.4"},
        {"filament_diameter_map", "0.4;0.6"}, {"multi_nozzle_diameter_mode", "1"}});
    CHECK_THAT(double(nozzle_diameter_for_filament(config, 2)), Catch::Matchers::WithinAbs(0.6, 1e-6));
    // Filament 0 is "no filament": it resolves to the preset nozzle.
    CHECK_THAT(double(nozzle_diameter_for_filament(config, 0)), Catch::Matchers::WithinAbs(0.4, 1e-6));
    CHECK_THAT(primary_nozzle_diameter(config), Catch::Matchers::WithinAbs(0.4, 1e-6));
    // The layer grid is pinned to the 0.2 nozzle, the 0.4 preset authors two grid steps per layer.
    CHECK_THAT(layer_grid_nozzle_diameter(config), Catch::Matchers::WithinAbs(0.2, 1e-6));
    CHECK(layer_grid_subdivision(config) == 2);
    config.set_deserialize_strict("multi_nozzle_diameter_mode", "0");
    CHECK_THAT(double(nozzle_diameter_for_filament(config, 2)), Catch::Matchers::WithinAbs(0.4, 1e-6));
    CHECK(layer_grid_subdivision(config) == 1);
}

TEST_CASE("Multi diameter flow scales authored widths to the mapped nozzle", "[MultiDiameter]")
{
    // An absolute width is authored for the preset nozzle, a percentage is taken of the printing nozzle.
    CHECK_THAT(Flow::extrusion_width_for_nozzle(ConfigOptionFloatOrPercent(0.42, false), 0.4f, 0.6f, true),
        Catch::Matchers::WithinAbs(0.63, 1e-6));
    CHECK_THAT(Flow::extrusion_width_for_nozzle(ConfigOptionFloatOrPercent(105., true), 0.4f, 0.6f, true),
        Catch::Matchers::WithinAbs(0.63, 1e-6));
    // Nothing is scaled while the mode is off.
    CHECK_THAT(Flow::extrusion_width_for_nozzle(ConfigOptionFloatOrPercent(0.42, false), 0.4f, 0.6f, false),
        Catch::Matchers::WithinAbs(0.42, 1e-6));
    const Flow auto_flow = Flow::new_from_config_width(frExternalPerimeter, ConfigOptionFloatOrPercent(0., false), 0.4f, 0.6f, 0.3f, true);
    CHECK_THAT(double(auto_flow.width()), Catch::Matchers::WithinAbs(double(Flow::auto_extrusion_width(frExternalPerimeter, 0.6f)), 1e-6));
    CHECK_THAT(double(auto_flow.nozzle_diameter()), Catch::Matchers::WithinAbs(0.6, 1e-6));
}

TEST_CASE("Multi diameter layer bands follow the Bambu Studio ladder", "[MultiDiameter]")
{
    // Grid steps of 0.1 mm on the 0.2 mm grid nozzle: every nozzle merges as many steps as its diameter holds.
    CHECK(adaptive_layer_band_size(0.2, 0.2, 0.1) == 1);
    CHECK(adaptive_layer_band_size(0.4, 0.2, 0.1) == 2);
    CHECK(adaptive_layer_band_size(0.6, 0.2, 0.1) == 3);
    CHECK(adaptive_layer_band_size(0.8, 0.2, 0.1) == 4);
    // A nozzle prints layers between 0.2 and 0.7 of its diameter.
    const AdaptiveLayerHeightRange range = adaptive_layer_height_range(0.6);
    CHECK_THAT(range.min_height, Catch::Matchers::WithinAbs(0.12, 1e-6));
    CHECK_THAT(range.max_height, Catch::Matchers::WithinAbs(0.42, 1e-6));
}

namespace {
// Saves `source` as a project 3mf and opens it into `target`, as opening a project in the GUI does.
void reopen_project(PresetBundle &source, PresetBundle &target)
{
    DynamicPrintConfig config = source.full_config();
    Model model;
    ScopedTemporaryDir backup("orca-multi-diameter-reopen");
    ScopedTemporaryFile file(".3mf");
    model.set_backup_path(backup.string());
    model.add_object("cube", "", make_cube(10, 10, 10))->add_instance();
    const std::string path = file.string();
    StoreParams params;
    params.path = path.c_str();
    params.model = &model;
    params.config = &config;
    params.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence;
    REQUIRE(store_bbs_3mf(params));
    DynamicPrintConfig loaded;
    Model loaded_model;
    loaded_model.set_backup_path(backup.string());
    PlateDataPtrs plates;
    std::vector<Preset *> presets;
    bool bambu = false, orca = false;
    Semver version;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    REQUIRE(load_bbs_3mf(path.c_str(), &loaded, &substitutions, &loaded_model, &plates, &presets,
        &bambu, &orca, &version, nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig));
    target.load_config_model(path, std::move(loaded));
    for (auto *plate : plates) delete plate;
    for (auto *preset : presets) delete preset;
}
}

TEST_CASE("A multi diameter project reopens in the mode with its per filament nozzles", "[MultiDiameter][3mf]")
{
    PresetBundle source;
    load_p3c(source);
    REQUIRE(source.set_multi_nozzle_diameter_mode(true));
    REQUIRE(source.set_filament_nozzle(0, "0.6", nvtStandard));
    REQUIRE(source.set_filament_nozzle(1, "0.4", nvtStandard));
    const std::vector<int> volumes = source.project_config.option<ConfigOptionInts>("filament_volume_map")->values;

    // The session it is opened in was left in single-diameter mode on another diameter.
    PresetBundle restored;
    load_p3c(restored);
    REQUIRE_FALSE(multi_nozzle_diameter_mode_enabled(restored.project_config));
    reopen_project(source, restored);

    CHECK(multi_nozzle_diameter_mode_enabled(restored.project_config));
    CHECK(restored.project_config.option<ConfigOptionStrings>("filament_diameter_map")->values == std::vector<std::string>{"0.6", "0.4"});
    CHECK(restored.project_config.option<ConfigOptionInts>("filament_volume_map")->values == volumes);
    CHECK(restored.printers.get_edited_preset().config.opt_string("printer_variant") == canonical_multi_nozzle_printer_variant());
}

TEST_CASE("A single diameter project reopens single over a multi diameter session", "[MultiDiameter][3mf]")
{
    PresetBundle source;
    load_p3c(source);
    REQUIRE_FALSE(multi_nozzle_diameter_mode_enabled(source.project_config));

    PresetBundle restored;
    load_p3c(restored);
    REQUIRE(restored.set_multi_nozzle_diameter_mode(true));
    REQUIRE(restored.set_filament_nozzle(0, "0.4", nvtStandard));
    REQUIRE(restored.set_filament_nozzle(1, "0.6", nvtStandard));
    reopen_project(source, restored);

    CHECK_FALSE(multi_nozzle_diameter_mode_enabled(restored.project_config));
    for (const std::string &diameter : restored.project_config.option<ConfigOptionStrings>("filament_diameter_map", true)->values)
        CHECK(diameter.empty());
    CHECK(restored.printers.get_edited_preset().config.opt_string("printer_variant") == "0.6");
}

TEST_CASE("User presets saved in the other multi diameter mode are told apart", "[MultiDiameter]")
{
    PresetBundle bundle;
    load_p3c(bundle, "0.4");
    const Preset *system_process = bundle.prints.find_preset("0.20mm Standard @BBL P3C", false);
    REQUIRE(system_process);
    Preset single_process = *system_process, multi_process = *system_process, untagged_process = *system_process;
    for (Preset *process : {&single_process, &multi_process, &untagged_process}) {
        process->is_system = false;
        process->name      = "My process";
    }
    single_process.config.set_deserialize_strict("process_nozzle_diameter_mode", "single");
    multi_process.config.set_deserialize_strict("process_nozzle_diameter_mode", "multi");
    untagged_process.config.erase("process_nozzle_diameter_mode");
    // Bambu Studio: a preset without the tag was saved before multi-diameter mode existed, in single-diameter mode.
    CHECK_FALSE(bundle.is_other_multi_nozzle_mode_process_preset(single_process));
    CHECK(bundle.is_other_multi_nozzle_mode_process_preset(multi_process));
    CHECK_FALSE(bundle.is_other_multi_nozzle_mode_process_preset(untagged_process));
    CHECK_FALSE(bundle.is_other_multi_nozzle_mode_process_preset(*system_process));
    REQUIRE(bundle.set_multi_nozzle_diameter_mode(true));
    CHECK(bundle.is_other_multi_nozzle_mode_process_preset(single_process));
    CHECK_FALSE(bundle.is_other_multi_nozzle_mode_process_preset(multi_process));
    CHECK(bundle.is_other_multi_nozzle_mode_process_preset(untagged_process));
    CHECK_FALSE(bundle.is_other_multi_nozzle_mode_process_preset(*system_process));
    // Another printer model has no mode: nothing is told apart.
    REQUIRE(bundle.set_multi_nozzle_diameter_mode(false));
    REQUIRE(bundle.printers.select_preset_by_name("Bambu Lab X1 Carbon 0.4 nozzle", false));
    CHECK_FALSE(bundle.is_other_multi_nozzle_mode_process_preset(multi_process));

    // User printers of the canonical P3C: by their tag, or by their name before the tag existed.
    const Preset *canonical = bundle.printers.find_preset("Bambu Lab P3C 0.4 nozzle", false);
    const Preset *sibling   = bundle.printers.find_preset("Bambu Lab P3C 0.6 nozzle", false);
    REQUIRE(canonical);
    REQUIRE(sibling);
    Preset user = *canonical;
    user.is_system = false;
    user.name      = "Bambu Lab P3C Multiple nozzle - Copy";
    user.inherits() = canonical->name;
    user.config.erase("printer_nozzle_diameter_mode");
    CHECK(bundle.is_multi_nozzle_user_printer_preset(user));
    user.config.set_deserialize_strict("printer_nozzle_diameter_mode", "single");
    CHECK_FALSE(bundle.is_multi_nozzle_user_printer_preset(user));
    user.name = "My P3C";
    user.config.set_deserialize_strict("printer_nozzle_diameter_mode", "multi");
    CHECK(bundle.is_multi_nozzle_user_printer_preset(user));
    CHECK_FALSE(bundle.is_multi_nozzle_user_printer_preset(*canonical));
    Preset user_06 = *sibling;
    user_06.is_system = false;
    user_06.name      = "My P3C 0.6";
    user_06.inherits() = sibling->name;
    user_06.config.set_deserialize_strict("printer_nozzle_diameter_mode", "multi");
    CHECK_FALSE(bundle.is_multi_nozzle_user_printer_preset(user_06));
}

TEST_CASE("Single diameter mode flags a filament the rack carries no fitting nozzle for", "[MultiDiameter][SingleDiameter]")
{
    // Bambu Studio (validate_filament_nozzle_diameter_selections): one nozzle diameter for the whole print. The rack of
    // load_p3c(): 0.4 Standard, 0.6 Standard, 0.6 TPU285.
    PresetBundle bundle;
    load_p3c(bundle, "0.4");
    const std::string tpu = "Generic TPU(2.85mm) @BBL P3C 0.4 nozzle";
    REQUIRE(bundle.filaments.find_preset(tpu, false));
    bundle.filament_presets = {"Bambu PLA Basic @BBL P3C", tpu};
    CHECK_FALSE(bundle.check_single_diameter_filament_nozzle(0).incompatible);
    // No TPU nozzle at 0.4: the 2.85 mm filament has no nozzle that fits it.
    auto tpu_04 = bundle.check_single_diameter_filament_nozzle(1);
    CHECK(tpu_04.incompatible);
    CHECK(tpu_04.diameter == "0.4");
    CHECK(tpu_04.type == nvtStandard);
    CHECK(tpu_04.flow_unprintable);
    // At 0.6 the rack carries one; PLA still prints on the 0.6 Standard nozzle.
    REQUIRE(bundle.printers.select_preset_by_name("Bambu Lab P3C 0.6 nozzle", false));
    CHECK_FALSE(bundle.check_single_diameter_filament_nozzle(0).incompatible);
    CHECK_FALSE(bundle.check_single_diameter_filament_nozzle(1).incompatible);
    // A lone TPU nozzle at 0.6 feeds no PLA.
    bundle.nozzle_inventory.user_set_slots(0, {{"0.4", nvtStandard, NozzleSlotStatus::Normal}, {"0.6", nvtTPU285, NozzleSlotStatus::Normal}});
    const auto pla_06 = bundle.check_single_diameter_filament_nozzle(0);
    CHECK(pla_06.incompatible);
    CHECK(pla_06.type == nvtTPU285);
    CHECK(pla_06.flow_unprintable);
    CHECK_FALSE(bundle.check_single_diameter_filament_nozzle(1).incompatible);
    // A nozzle in error is not carried.
    bundle.nozzle_inventory.user_set_slots(0, {{"0.4", nvtStandard, NozzleSlotStatus::Normal}, {"0.6", nvtTPU285, NozzleSlotStatus::Error},
        {"0.6", nvtStandard, NozzleSlotStatus::Normal}});
    CHECK(bundle.check_single_diameter_filament_nozzle(1).incompatible);
    CHECK_FALSE(bundle.check_single_diameter_filament_nozzle(0).incompatible);
}
