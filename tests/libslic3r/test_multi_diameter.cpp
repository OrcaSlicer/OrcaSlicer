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

TEST_CASE("Multi diameter mode defaults off and is offered on the P3C and H3C racks", "[MultiDiameter]")
{
    DynamicPrintConfig config;
    CHECK_FALSE(multi_nozzle_diameter_mode_enabled(config));
    CHECK_FALSE(supports_multi_nozzle_diameter_mode(config));
    config.set_deserialize_strict({{"printer_model", "Bambu Lab P3C"}, {"nozzle_diameter", "0.4"},
        {"extruder_max_nozzle_count", "7"}, {"handle_hotend_as_extruder", "1"}});
    CHECK(supports_multi_nozzle_diameter_mode(config));
    config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
    CHECK(multi_nozzle_diameter_mode_enabled(config));
    config.set_deserialize_strict("printer_model", "Bambu Lab H3C");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    CHECK(supports_multi_nozzle_diameter_mode(config));
    config.set_deserialize_strict("printer_model", "Bambu Lab X1 Carbon");
    CHECK_FALSE(supports_multi_nozzle_diameter_mode(config));
    config.set_deserialize_strict("printer_model", "Bambu Lab P3C");
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.4");
    CHECK_FALSE(supports_multi_nozzle_diameter_mode(config));
}

TEST_CASE("Rack layer heights keep the physical slot count and order across printer changes", "[MultiDiameter][ExtruderLayerHeight]")
{
    PresetBundle bundle;
    load_p3c(bundle);
    CHECK(bundle.layer_height_tool_count() == 7);
    REQUIRE(bundle.printers.select_preset_by_name("Bambu Lab H3C 0.4 nozzle", false));
    bundle.nozzle_inventory.select_printer(bundle.printers);
    CHECK(bundle.layer_height_tool_count() == 9);
    MultiNozzleRackSlots rack;
    rack.counts = {2};
    rack.slots = {1, 8};
    rack.diameters = {0.4, 0.6};
    rack.volume_types = {nvtStandard, nvtHighFlow};
    bundle.set_synced_multi_nozzle_rack(rack);
    const auto &slots = bundle.nozzle_inventory.slots(0);
    REQUIRE(slots.size() == 9);
    CHECK(slots[0].empty());
    CHECK(slots[1].volume_type == nvtStandard);
    CHECK(slots[8].volume_type == nvtHighFlow);
    CHECK(bundle.project_config.option<ConfigOptionInts>("extruder_nozzle_slot")->values == std::vector<int>{1, 8});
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
