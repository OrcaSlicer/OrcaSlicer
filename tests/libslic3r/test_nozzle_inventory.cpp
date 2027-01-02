#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "catch2/catch_message.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/NozzleInventory.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "test_utils.hpp"

#include <cstddef>
#include <libslic3r/Format/ProjectStrategy.hpp>
#include <libslic3r/Semver.hpp>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include <utility>

using namespace Slic3r;
namespace {
void select_rack(PresetBundle &bundle, const std::string &diameter = "0.4", const std::string &model = "P3C")
{
    DynamicPrintConfig printer = bundle.printers.default_preset().config;
    printer.set_key_value("printer_model", new ConfigOptionString(model));
    printer.set_key_value("printer_variant", new ConfigOptionString(diameter));
    printer.set_key_value("nozzle_diameter", new ConfigOptionFloats{std::stod(diameter)});
    printer.set_key_value("extruder_max_nozzle_count", new ConfigOptionIntsNullable{7});
    printer.set_key_value("handle_hotend_as_extruder", new ConfigOptionBool(true));
    printer.option<ConfigOptionEnumsGeneric>("default_nozzle_volume_type", true)->values = {nvtStandard};
    bundle.printers.load_preset("", model + " " + diameter, printer, true);
    bundle.nozzle_inventory.select_printer(bundle.printers);
}
ExtruderSlots mixed_slots()
{
    return {{"0.4", nvtStandard, NozzleSlotStatus::Normal},
            {"0.4", nvtHighFlow, NozzleSlotStatus::Normal},
            {},
            {"0.4", nvtTPU285, NozzleSlotStatus::Error},
            {"0.6", nvtHighFlow, NozzleSlotStatus::Normal},
            {"0.4", nvtTPU285, NozzleSlotStatus::Unknown},
            {"0.4", nvtStandard, NozzleSlotStatus::Normal}};
}
void check_same_slots(const ExtruderSlots &actual, const ExtruderSlots &expected, bool health = true)
{
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i) {
        CAPTURE(i);
        CHECK(actual[i].diameter == expected[i].diameter);
        CHECK(actual[i].volume_type == expected[i].volume_type);
        if (health) CHECK(actual[i].status == expected[i].status);
    }
}
}

TEST_CASE("Rack defaults contain seven normal Standard nozzles", "[NozzleInventory]")
{
    PresetBundle bundle;
    const auto diameter = GENERATE("0.2", "0.4", "0.6", "0.8");
    select_rack(bundle, diameter);
    check_same_slots(bundle.nozzle_inventory.slots(0), ExtruderSlots(7, {diameter, nvtStandard, NozzleSlotStatus::Normal}));
}

TEST_CASE("P3C system presets seed seven normal Standard slots of their variant", "[NozzleInventory]")
{
    PresetBundle bundle;
    const std::string diameter = GENERATE("0.2", "0.4", "0.6", "0.8");
    const std::string path = std::string(PROFILES_DIR) + "/BBL/machine/Bambu Lab P3C " + diameter + " nozzle.json";
    DynamicPrintConfig config;
    std::string error;
    REQUIRE(bundle.resolve_preset_config(config, Preset::TYPE_PRINTER, path,
        ForwardCompatibilitySubstitutionRule::Enable, error));
    REQUIRE(error.empty());
    bundle.printers.load_preset("", "System P3C " + diameter, config, true);
    bundle.nozzle_inventory.select_printer(bundle.printers);
    REQUIRE(bundle.nozzle_inventory.active());
    check_same_slots(bundle.nozzle_inventory.slots(0), ExtruderSlots(7, {diameter, nvtStandard, NozzleSlotStatus::Normal}));
}

TEST_CASE("A custom H3C rack survives a printer switch and a fresh session", "[NozzleInventory][H3C]")
{
    AppConfig history;
    const std::string name = "Bambu Lab H3C 0.4 nozzle";
    const auto select_h3c = [&](PresetBundle &bundle) {
        const std::string path = std::string(PROFILES_DIR) + "/BBL/machine/" + name + ".json";
        DynamicPrintConfig config;
        std::string error;
        REQUIRE(bundle.resolve_preset_config(config, Preset::TYPE_PRINTER, path,
                                             ForwardCompatibilitySubstitutionRule::Enable, error));
        REQUIRE(error.empty());
        bundle.printers.load_preset("", name, config, true);
        bundle.load_remembered_nozzle_volume_types(history);
    };
    PresetBundle bundle;
    bundle.nozzle_inventory.set_history(&history);
    select_h3c(bundle);
    auto slots = bundle.nozzle_inventory.slots(0);
    REQUIRE(slots.size() == 9);
    REQUIRE(slots[7].volume_type == nvtTPU285);
    std::swap(slots[2], slots[7]);
    slots[4] = {};
    bundle.nozzle_inventory.user_set_slots(0, slots);
    bundle.remember_nozzle_volume_types(history);
    select_rack(bundle);
    bundle.load_remembered_nozzle_volume_types(history);
    REQUIRE(bundle.nozzle_inventory.slots(0).size() == 7);
    REQUIRE(bundle.printers.select_preset_by_name(name, true));
    bundle.load_remembered_nozzle_volume_types(history);
    check_same_slots(bundle.nozzle_inventory.slots(0), slots);
    bundle.remember_nozzle_volume_types(history);

    PresetBundle restarted;
    restarted.nozzle_inventory.set_history(&history);
    select_h3c(restarted);
    check_same_slots(restarted.nozzle_inventory.slots(0), slots);
}

TEST_CASE("Reloading a rack keeps ordered defaults until a manual or synced inventory replaces them", "[NozzleInventory]")
{
    AppConfig history;
    PresetBundle bundle;
    bundle.nozzle_inventory.set_history(&history);
    select_rack(bundle);
    auto &config = bundle.printers.get_edited_preset().config;
    config.option<ConfigOptionEnumsGeneric>("default_nozzle_volume_type")->values =
        {nvtStandard, nvtStandard, nvtTPU285, nvtStandard, nvtStandard, nvtStandard, nvtStandard};
    bundle.load_remembered_nozzle_volume_types(history);
    REQUIRE(bundle.nozzle_inventory.slots(0).size() == 7);
    CHECK(bundle.nozzle_inventory.slots(0)[2].volume_type == nvtTPU285);
    CHECK(bundle.nozzle_inventory.volume_type(0) == nvtHybrid);

    const auto key = bundle.printers.get_preset_base(bundle.printers.get_selected_preset())->name;
    bundle.nozzle_inventory.user_set_slots(0, mixed_slots());
    const std::string saved = history.get_nozzle_volume_types_from_config(key);
    REQUIRE_FALSE(saved.empty());
    bundle.remember_nozzle_volume_types(history);
    CHECK(history.get_nozzle_volume_types_from_config(key) == saved);
    bundle.load_remembered_nozzle_volume_types(history);
    check_same_slots(bundle.nozzle_inventory.slots(0), mixed_slots());
    REQUIRE(config.has("extruder_nozzle_stats"));
    CHECK(config.option<ConfigOptionStrings>("extruder_nozzle_stats")->values ==
          bundle.project_config.option<ConfigOptionStrings>("extruder_nozzle_stats")->values);

    bundle.nozzle_inventory.sync_machine("P3C", {ExtruderSlots(7)});
    bundle.load_remembered_nozzle_volume_types(history);
    CHECK(bundle.nozzle_inventory.count(0) == 0);
}

TEST_CASE("A rack with legacy default counts uses the installed hotends for flushing", "[NozzleInventory]")
{
    AppConfig history;
    PresetBundle bundle;
    select_rack(bundle);
    auto &config = bundle.printers.get_edited_preset().config;
    config.option<ConfigOptionStrings>("default_extruder_nozzle_stats", true)->values = {"Standard#6|TPU285#1"};
    bundle.load_remembered_nozzle_volume_types(history);
    CHECK(bundle.nozzle_inventory.count(0, nvtStandard) == 6);
    CHECK(bundle.nozzle_inventory.count(0, nvtTPU285) == 1);
    CHECK(bundle.flushing_volume_types() == std::vector<int>{nvtStandard});

    config.option<ConfigOptionEnumsGeneric>("default_nozzle_volume_type")->values =
        {nvtStandard, nvtStandard, nvtTPU285, nvtStandard, nvtStandard, nvtStandard, nvtStandard};
    bundle.nozzle_inventory.select_printer(bundle.printers);
    bundle.nozzle_inventory.user_set_slots(0, {{"0.4", nvtHighFlow, NozzleSlotStatus::Normal},
                                               {"0.4", nvtTPU285, NozzleSlotStatus::Normal}});
    bundle.update_multi_nozzle_rack();
    CHECK(bundle.flushing_volume_types() == std::vector<int>{nvtHighFlow});
    CHECK(config.opt_serialize("extruder_nozzle_stats") == bundle.project_config.opt_serialize("extruder_nozzle_stats"));
}

TEST_CASE("Legacy rack counts retain the preset dock order and leave the user's rack intact on reset", "[NozzleInventory]")
{
    const bool has_counts = GENERATE(false, true);
    AppConfig history;
    PresetBundle bundle;
    select_rack(bundle);
    auto &config = bundle.printers.get_edited_preset().config;
    config.option<ConfigOptionEnumsGeneric>("default_nozzle_volume_type")->values =
        {nvtStandard, nvtStandard, nvtTPU285, nvtStandard, nvtStandard, nvtStandard, nvtStandard};
    bundle.nozzle_inventory.user_set_slots(0, mixed_slots());
    DynamicPrintConfig project;
    project.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtHybrid};
    if (has_counts)
        project.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#6|TPU285#1"};
    bundle.nozzle_inventory.open_project(bundle.printers, project);
    REQUIRE(bundle.nozzle_inventory.count(0, nvtTPU285) == 1);
    CHECK(bundle.nozzle_inventory.slots(0).at(2).volume_type == nvtTPU285);
    bundle.reset_project_embedded_presets(history);
    check_same_slots(bundle.nozzle_inventory.slots(0), mixed_slots());
    CHECK(config.opt_serialize("extruder_nozzle_stats") == bundle.project_config.opt_serialize("extruder_nozzle_stats"));
}

TEST_CASE("Newest project machine or user inventory takes precedence over history and defaults", "[NozzleInventory]")
{
    AppConfig history;
    history.set("nozzle_slots", "P3C", "0.6 High Flow||||||");
    PresetBundle bundle;
    bundle.nozzle_inventory.set_history(&history);
    select_rack(bundle);
    CHECK(bundle.nozzle_inventory.slots(0)[0].diameter == "0.6");
    CHECK(bundle.nozzle_inventory.slots(0)[1].empty());

    PresetBundle project;
    select_rack(project);
    project.nozzle_inventory.user_set_slots(0, mixed_slots());
    bundle.nozzle_inventory.open_project(bundle.printers, project.project_config);
    check_same_slots(bundle.nozzle_inventory.slots(0), mixed_slots());
    CHECK(history.get("nozzle_slots", "P3C") == "0.6 High Flow||||||");

    ExtruderSlots machine(7, {"0.8", nvtHighFlow, NozzleSlotStatus::Normal});
    bundle.nozzle_inventory.sync_machine("P3C", {machine});
    check_same_slots(bundle.nozzle_inventory.slots(0), machine);
    bundle.nozzle_inventory.user_set_slots(0, ExtruderSlots(7));
    CHECK(bundle.nozzle_inventory.count(0) == 0);
    bundle.nozzle_inventory.open_project(bundle.printers, project.project_config);
    check_same_slots(bundle.nozzle_inventory.slots(0), mixed_slots());
    bundle.nozzle_inventory.close_project();
    CHECK(bundle.nozzle_inventory.count(0) == 0);
    bundle.nozzle_inventory.sync_machine("P3C", {machine});
    check_same_slots(bundle.nozzle_inventory.slots(0), machine);
}

TEST_CASE("Rack slots survive diameter changes and model switches", "[NozzleInventory]")
{
    AppConfig history;
    PresetBundle bundle;
    bundle.nozzle_inventory.set_history(&history);
    select_rack(bundle);
    bundle.nozzle_inventory.user_set_slots(0, mixed_slots());
    select_rack(bundle, "0.6");
    check_same_slots(bundle.nozzle_inventory.slots(0), mixed_slots());
    CHECK(bundle.nozzle_inventory.count(0, nvtHighFlow) == 1);
    CHECK(bundle.nozzle_inventory.count(0, nvtStandard) == 0);
    select_rack(bundle, "0.4", "Other rack");
    CHECK(bundle.nozzle_inventory.count(0, nvtStandard) == 7);
    select_rack(bundle);
    check_same_slots(bundle.nozzle_inventory.slots(0), mixed_slots());
}

TEST_CASE("Machine sync of another model does not replace the selected rack", "[NozzleInventory]")
{
    PresetBundle bundle;
    select_rack(bundle);
    bundle.nozzle_inventory.sync_machine("Other rack", {mixed_slots()});
    CHECK(bundle.nozzle_inventory.count(0, nvtStandard) == 7);
    select_rack(bundle, "0.4", "Other rack");
    check_same_slots(bundle.nozzle_inventory.slots(0), mixed_slots());
}

TEST_CASE("Rack history round trips through an in memory AppConfig", "[NozzleInventory]")
{
    AppConfig history;
    {
        PresetBundle original;
        original.nozzle_inventory.set_history(&history);
        select_rack(original);
        original.nozzle_inventory.user_set_slots(0, mixed_slots());
    }
    PresetBundle restored;
    restored.nozzle_inventory.set_history(&history);
    select_rack(restored, "0.8");
    // Like BS, history remembers installation, not transient device health.
    auto expected = mixed_slots();
    for (auto &slot : expected) if (!slot.empty()) slot.status = NozzleSlotStatus::Normal;
    check_same_slots(restored.nozzle_inventory.slots(0), expected);

    restored.nozzle_inventory.user_set_slots(0, ExtruderSlots(7));
    PresetBundle empty;
    empty.nozzle_inventory.set_history(&history);
    select_rack(empty);
    CHECK(empty.nozzle_inventory.count(0) == 0);
}

TEST_CASE("Variant history is used when model history is unavailable", "[NozzleInventory]")
{
    AppConfig history;
    PresetBundle bundle;
    select_rack(bundle);
    const auto key = bundle.printers.get_preset_base(bundle.printers.get_selected_preset())->name;
    history.set("nozzle_volume_types", key, "Standard|High Flow|TPU285||||");
    bundle.nozzle_inventory.set_history(&history);
    bundle.nozzle_inventory.select_printer(bundle.printers);
    CHECK(bundle.nozzle_inventory.count(0, nvtStandard) == 1);
    CHECK(bundle.nozzle_inventory.count(0, nvtHighFlow) == 1);
    CHECK(bundle.nozzle_inventory.count(0, nvtTPU285) == 1);
}

TEST_CASE("Mixed rack slots write the same grouping inputs as existing nozzle counts", "[NozzleInventory]")
{
    PresetBundle bundle;
    select_rack(bundle);
    auto slots = mixed_slots();
    slots[2] = {"0.4", nvtHighFlow, NozzleSlotStatus::Normal};
    slots[4].diameter = "0.4";
    bundle.nozzle_inventory.user_set_slots(0, slots);
    const std::map<NozzleVolumeType, int> expected{{nvtStandard, 2}, {nvtHighFlow, 3}, {nvtTPU285, 2}};
    CHECK(bundle.nozzle_inventory.counts(0) == expected);
    CHECK(bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values == std::vector<int>{nvtHybrid});
    CHECK(bundle.project_config.option<ConfigOptionStrings>("extruder_nozzle_stats")->values ==
          save_extruder_nozzle_stats_to_string({expected}));
    DynamicPrintConfig legacy;
    legacy.set_key_value("extruder_nozzle_stats", new ConfigOptionStrings(save_extruder_nozzle_stats_to_string({expected})));
    std::vector<std::vector<NozzleVolumeType>> old_types, new_types;
    CHECK(bundle.project_config.get_extruder_nozzle_volume_count(1, new_types) ==
          legacy.get_extruder_nozzle_volume_count(1, old_types));
    CHECK(new_types == old_types);
    const std::vector<unsigned int> used{0, 1, 2, 3, 4, 5, 6};
    const std::vector<int> extruders(7, 0), volumes{nvtStandard, nvtStandard, nvtHighFlow, nvtHighFlow, nvtHighFlow, nvtTPU285, nvtTPU285};
    const std::vector<int> nozzles{0, 1, 2, 3, 4, 5, 6};
    const auto old_group = MultiNozzleUtils::LayeredNozzleGroupResult::create(used, extruders, volumes, nozzles, {expected}, 0.4f);
    const auto new_group = MultiNozzleUtils::LayeredNozzleGroupResult::create(used, extruders, volumes, nozzles,
        get_extruder_nozzle_stats(bundle.project_config.option<ConfigOptionStrings>("extruder_nozzle_stats")->values), 0.4f);
    REQUIRE(old_group);
    REQUIRE(new_group);
    for (const auto filament : used) {
        CHECK(new_group->get_nozzle_id(filament) == old_group->get_nozzle_id(filament));
        CHECK(new_group->get_extruder_id(filament) == old_group->get_extruder_id(filament));
    }
}

TEST_CASE("A rack diameter with no installed nozzle has no exact matches and preserves BS grouping fallback", "[NozzleInventory]")
{
    PresetBundle bundle;
    select_rack(bundle);
    bundle.nozzle_inventory.user_set_slots(0, mixed_slots());
    select_rack(bundle, "0.2");
    CHECK(bundle.nozzle_inventory.count(0, std::nullopt, "0.2") == 0);
    CHECK(bundle.nozzle_inventory.count(0) == 6);
}

TEST_CASE("Inventory is inert on ordinary single nozzle and dual extruder printers", "[NozzleInventory]")
{
    PresetBundle bundle;
    select_rack(bundle);
    auto &config = bundle.printers.get_edited_preset().config;
    const auto variant = GENERATE(0, 1, 2);
    if (variant == 0) config.set_key_value("handle_hotend_as_extruder", new ConfigOptionBool(false));
    if (variant == 1) config.set_key_value("extruder_max_nozzle_count", new ConfigOptionIntsNullable{1});
    if (variant == 2) config.set_key_value("nozzle_diameter", new ConfigOptionFloats{0.4, 0.4});
    REQUIRE_FALSE(is_single_extruder_rack(config));
    bundle.nozzle_inventory.select_printer(bundle.printers);
    CHECK_FALSE(bundle.nozzle_inventory.active());
    CHECK_FALSE(bundle.project_config.has("extruder_nozzle_stats"));
    DynamicPrintConfig output;
    output.set_key_value("extruder_nozzle_stats", new ConfigOptionStrings{"Standard#1|High Flow#6"});
    bundle.nozzle_inventory.export_to(output);
    CHECK(output.option<ConfigOptionStrings>("extruder_nozzle_stats")->values == std::vector<std::string>{"Standard#1|High Flow#6"});
}

TEST_CASE("Per slot project data restores slot identities empty slots and device health", "[NozzleInventory]")
{
    PresetBundle source, restored;
    select_rack(source);
    select_rack(restored);
    auto expected = mixed_slots();
    expected[5] = {"", nvtStandard, NozzleSlotStatus::Unknown};
    source.nozzle_inventory.user_set_slots(0, expected);
    restored.nozzle_inventory.open_project(restored.printers, source.project_config);
    check_same_slots(restored.nozzle_inventory.slots(0), expected);
}

TEST_CASE("Rack inventory round trips through project 3mf settings", "[NozzleInventory][3mf]")
{
    PresetBundle source, restored;
    select_rack(source);
    select_rack(restored);
    const auto layout = GENERATE(0, 1, 2);
    auto expected = layout == 1 ? ExtruderSlots(7) : mixed_slots();
    if (layout == 2) expected[5] = {"", nvtStandard, NozzleSlotStatus::Unknown};
    source.nozzle_inventory.user_set_slots(0, expected);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    source.nozzle_inventory.export_to(config);
    Model model;
    ScopedTemporaryDir backup("orca-rack");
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
    for (const auto *key : {"extruder_nozzle_count", "extruder_nozzle_diameter", "extruder_nozzle_volume_type",
                            "extruder_nozzle_slot", "extruder_nozzle_status"}) {
        CAPTURE(key);
        REQUIRE(loaded.has(key));
        CHECK(loaded.opt_serialize(key) == config.opt_serialize(key));
    }
    restored.nozzle_inventory.open_project(restored.printers, loaded);
    check_same_slots(restored.nozzle_inventory.slots(0), expected);
    for (auto *plate : plates) delete plate;
    for (auto *preset : presets) delete preset;
}


TEST_CASE("PresetBundle project loading restores the rack before compatibility updates", "[NozzleInventory]")
{
    PresetBundle source, restored;
    select_rack(source);
    source.nozzle_inventory.user_set_slots(0, mixed_slots());
    DynamicPrintConfig project = source.full_config(false);
    restored.load_config_model("rack.3mf", std::move(project));
    check_same_slots(restored.nozzle_inventory.slots(0), mixed_slots());
}

TEST_CASE("Malformed per slot keys fall back without indexing outside the rack", "[NozzleInventory]")
{
    PresetBundle source, restored;
    select_rack(source);
    select_rack(restored);
    source.nozzle_inventory.user_set_slots(0, mixed_slots());
    DynamicPrintConfig project = source.project_config;
    project.erase("extruder_nozzle_stats");
    project.erase("nozzle_volume_type");
    const auto invalid = GENERATE(-1, 7, 1000);
    project.option<ConfigOptionInts>("extruder_nozzle_slot")->values[0] = invalid;
    restored.nozzle_inventory.open_project(restored.printers, project);
    CHECK(restored.nozzle_inventory.count(0, nvtStandard) == 7);
}

TEST_CASE("Restoring a rejected project import restores the inventory layers", "[NozzleInventory]")
{
    PresetBundle bundle;
    select_rack(bundle);
    bundle.nozzle_inventory.user_set_slots(0, mixed_slots());
    const auto saved = bundle.selection();
    REQUIRE(saved);
    PresetBundle project;
    select_rack(project, "0.8");
    bundle.nozzle_inventory.open_project(bundle.printers, project.project_config);
    CHECK(bundle.nozzle_inventory.slots(0)[0].diameter == "0.8");
    bundle.restore_selection(*saved);
    check_same_slots(bundle.nozzle_inventory.slots(0), mixed_slots());
    bundle.nozzle_inventory.close_project();
    check_same_slots(bundle.nozzle_inventory.slots(0), mixed_slots());
}

TEST_CASE("A legacy Hybrid project without counts uses the preset's physical defaults", "[NozzleInventory]")
{
    PresetBundle bundle;
    select_rack(bundle);
    bundle.nozzle_inventory.user_set_slots(0, mixed_slots());
    DynamicPrintConfig project;
    project.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtHybrid};
    bundle.nozzle_inventory.open_project(bundle.printers, project);
    CHECK(bundle.nozzle_inventory.count(0, nvtStandard) == 7);
    CHECK(bundle.nozzle_inventory.count(0, nvtHighFlow) == 0);
}
