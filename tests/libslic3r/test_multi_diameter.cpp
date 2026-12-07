#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/NozzleInventory.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "test_utils.hpp"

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
