#include "libslic3r/ProcessSettingsMerger.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <algorithm>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

namespace Slic3r {

namespace {

bool contains_key(const ProcessSettingsMerger::OptionKeys &keys, const std::string &key)
{
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

} // namespace

TEST_CASE("Process settings transfer defaults select unsaved changes only", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig parent_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig saved_settings  = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig edited_settings = DynamicPrintConfig::full_print_config();

    parent_settings.option<ConfigOptionFloat>("layer_height")->value = 0.20;
    saved_settings.option<ConfigOptionFloat>("layer_height")->value  = 0.20;
    edited_settings.option<ConfigOptionFloat>("layer_height")->value = 0.28;

    parent_settings.option<ConfigOptionFloats>("retraction_length")->values[0] = 0.7;
    saved_settings.option<ConfigOptionFloats>("retraction_length")->values[0]  = 1.3;
    edited_settings.option<ConfigOptionFloats>("retraction_length")->values[0] = 1.3;

    const auto transferable = ProcessSettingsMerger::transferable_settings(saved_settings, edited_settings, &parent_settings);
    const auto selection    = ProcessSettingsMerger::default_selection(transferable);

    REQUIRE(contains_key(transferable.unsaved_options, "layer_height"));
    REQUIRE(contains_key(transferable.system_default_options, "retraction_length#0"));
    REQUIRE(contains_key(selection.unsaved_options, "layer_height"));
    REQUIRE_FALSE(contains_key(selection.system_default_options, "retraction_length#0"));
}

TEST_CASE("Process settings transfer keeps overlapping keys in unsaved changes", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig parent_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig saved_settings  = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig edited_settings = DynamicPrintConfig::full_print_config();

    parent_settings.option<ConfigOptionFloat>("layer_height")->value = 0.16;
    saved_settings.option<ConfigOptionFloat>("layer_height")->value  = 0.20;
    edited_settings.option<ConfigOptionFloat>("layer_height")->value = 0.28;

    const auto transferable = ProcessSettingsMerger::transferable_settings(saved_settings, edited_settings, &parent_settings);

    REQUIRE(contains_key(transferable.unsaved_options, "layer_height"));
    REQUIRE_FALSE(contains_key(transferable.system_default_options, "layer_height"));
}

TEST_CASE("Process settings transfer can be filtered against a target profile", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig parent_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig saved_settings  = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig edited_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig target_settings = DynamicPrintConfig::full_print_config();

    parent_settings.option<ConfigOptionFloat>("layer_height")->value = 0.20;
    saved_settings.option<ConfigOptionFloat>("layer_height")->value  = 0.20;
    edited_settings.option<ConfigOptionFloat>("layer_height")->value = 0.28;
    target_settings.option<ConfigOptionFloat>("layer_height")->value = 0.28;

    parent_settings.option<ConfigOptionFloats>("retraction_length")->values[0] = 0.7;
    saved_settings.option<ConfigOptionFloats>("retraction_length")->values[0]  = 1.3;
    edited_settings.option<ConfigOptionFloats>("retraction_length")->values[0] = 1.3;
    target_settings.option<ConfigOptionFloats>("retraction_length")->values[0] = 0.7;

    const auto transferable = ProcessSettingsMerger::transferable_settings(saved_settings, edited_settings, &parent_settings, &target_settings);

    REQUIRE_FALSE(contains_key(transferable.unsaved_options, "layer_height"));
    REQUIRE(contains_key(transferable.system_default_options, "retraction_length#0"));
}

TEST_CASE("Process settings transfer compares saved source settings against target profile", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig parent_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig source_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig target_settings = DynamicPrintConfig::full_print_config();

    parent_settings.option<ConfigOptionFloat>("layer_height")->value = 0.20;
    source_settings.option<ConfigOptionFloat>("layer_height")->value = 0.20;
    target_settings.option<ConfigOptionFloat>("layer_height")->value = 0.16;

    const auto transferable = ProcessSettingsMerger::transferable_settings(source_settings, source_settings, &parent_settings, &target_settings);
    const auto selection    = ProcessSettingsMerger::default_selection(transferable);

    REQUIRE(transferable.unsaved_options.empty());
    REQUIRE(contains_key(transferable.system_default_options, "layer_height"));
    REQUIRE(selection.unsaved_options.empty());
    REQUIRE_FALSE(contains_key(selection.system_default_options, "layer_height"));
}

TEST_CASE("Process settings transfer reports model profile differences against target without parent differences", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig parent_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig model_settings  = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig target_settings = DynamicPrintConfig::full_print_config();

    parent_settings.option<ConfigOptionFloat>("print_flow_ratio")->value = 0.96;
    model_settings.option<ConfigOptionFloat>("print_flow_ratio")->value  = 0.96;
    target_settings.option<ConfigOptionFloat>("print_flow_ratio")->value = 1.00;

    const auto source = ProcessSettingsMerger::transfer_source_settings(model_settings, model_settings, &parent_settings);
    const auto transferable = ProcessSettingsMerger::transferable_settings(
        source.saved_settings,
        source.edited_settings,
        source.parent_settings(),
        &target_settings);

    REQUIRE(transferable.unsaved_options.empty());
    REQUIRE(contains_key(transferable.system_default_options, "print_flow_ratio"));
}

TEST_CASE("Process settings transfer source can represent an imported model profile", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig parent_settings   = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig selected_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig imported_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig edited_settings   = DynamicPrintConfig::full_print_config();

    parent_settings.option<ConfigOptionFloat>("layer_height")->value   = 0.20;
    selected_settings.option<ConfigOptionFloat>("layer_height")->value = 0.20;
    imported_settings.option<ConfigOptionFloat>("layer_height")->value = 0.24;
    edited_settings.option<ConfigOptionFloat>("layer_height")->value   = 0.28;

    parent_settings.option<ConfigOptionFloats>("retraction_length")->values[0]   = 0.7;
    selected_settings.option<ConfigOptionFloats>("retraction_length")->values[0] = 0.7;
    imported_settings.option<ConfigOptionFloats>("retraction_length")->values[0] = 1.3;
    edited_settings.option<ConfigOptionFloats>("retraction_length")->values[0]   = 1.3;

    const auto source = ProcessSettingsMerger::transfer_source_settings(imported_settings, edited_settings, &parent_settings);
    const auto transferable = ProcessSettingsMerger::transferable_settings(
        source.saved_settings,
        source.edited_settings,
        source.parent_settings(),
        nullptr);
    const auto selection = ProcessSettingsMerger::default_selection(transferable);

    REQUIRE(contains_key(transferable.unsaved_options, "layer_height"));
    REQUIRE(contains_key(transferable.system_default_options, "retraction_length#0"));
    REQUIRE_FALSE(contains_key(transferable.system_default_options, "layer_height"));
    REQUIRE(contains_key(selection.unsaved_options, "layer_height"));
    REQUIRE_FALSE(contains_key(selection.system_default_options, "retraction_length#0"));

    const DynamicPrintConfig merged = ProcessSettingsMerger::merge_settings(
        source.saved_settings,
        source.edited_settings,
        selected_settings,
        selection);
    REQUIRE_THAT(merged.option<ConfigOptionFloat>("layer_height")->value, Catch::Matchers::WithinAbs(0.28, 1e-9));
    REQUIRE_THAT(merged.option<ConfigOptionFloats>("retraction_length")->values[0], Catch::Matchers::WithinAbs(0.7, 1e-9));
}

TEST_CASE("Process settings transfer merges selected keys from their source configs", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig saved_settings  = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig edited_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig target_settings = DynamicPrintConfig::full_print_config();

    saved_settings.option<ConfigOptionFloat>("layer_height")->value  = 0.20;
    edited_settings.option<ConfigOptionFloat>("layer_height")->value = 0.28;
    target_settings.option<ConfigOptionFloat>("layer_height")->value = 0.16;

    saved_settings.option<ConfigOptionFloats>("retraction_length")->values[0]  = 1.3;
    edited_settings.option<ConfigOptionFloats>("retraction_length")->values[0] = 2.0;
    target_settings.option<ConfigOptionFloats>("retraction_length")->values[0] = 0.7;

    saved_settings.option<ConfigOptionFloat>("print_flow_ratio")->value  = 0.96;
    edited_settings.option<ConfigOptionFloat>("print_flow_ratio")->value = 0.97;
    target_settings.option<ConfigOptionFloat>("print_flow_ratio")->value = 1.0;

    ProcessSettingsMerger::TransferSelection selection;
    selection.system_default_options = { "retraction_length#0", "print_flow_ratio" };
    selection.unsaved_options        = { "layer_height", "print_flow_ratio" };

    const DynamicPrintConfig merged = ProcessSettingsMerger::merge_settings(saved_settings, edited_settings, target_settings, selection);
    const auto selected_keys        = selection.all_options();

    REQUIRE(merged.option<ConfigOptionFloat>("layer_height")->value == Catch::Approx(0.28));
    REQUIRE(merged.option<ConfigOptionFloats>("retraction_length")->values[0] == Catch::Approx(1.3));
    REQUIRE(merged.option<ConfigOptionFloat>("print_flow_ratio")->value == Catch::Approx(0.97));
    REQUIRE(contains_key(selected_keys, "layer_height"));
    REQUIRE(contains_key(selected_keys, "retraction_length#0"));
    REQUIRE(contains_key(selected_keys, "print_flow_ratio"));
}

TEST_CASE("Process transfer keeps the target profile identity and printer compatibility", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig target;
    target.set_key_value("compatible_printers", new ConfigOptionStrings({"H2D"}));
    target.set_key_value("compatible_printers_condition", new ConfigOptionString("target condition"));
    target.set_key_value("inherits", new ConfigOptionString("H2D base"));
    target.set_key_value("print_settings_id", new ConfigOptionString("H2D process"));
    target.set_key_value("print_extruder_variant", new ConfigOptionStrings({"standard", "high flow"}));
    target.set_key_value("print_extruder_id", new ConfigOptionInts({1, 2}));
    target.set_key_value("layer_height", new ConfigOptionFloat(0.20));

    DynamicPrintConfig source = target;
    source.opt<ConfigOptionStrings>("compatible_printers")->values = {"X1C"};
    source.opt_string("compatible_printers_condition") = "source condition";
    source.opt_string("inherits") = "X1C base";
    source.opt_string("print_settings_id") = "X1C process";
    source.opt<ConfigOptionStrings>("print_extruder_variant")->values = {"standard"};
    source.opt<ConfigOptionInts>("print_extruder_id")->values = {1};
    source.opt_float("layer_height") = 0.26;

    const ProcessSettingsMerger::OptionKeys printable = {"layer_height"};
    const auto saved = ProcessSettingsMerger::transferable_settings(source, source, nullptr, &target);
    REQUIRE(saved.system_default_options == printable);
    REQUIRE_FALSE(saved.omitted_nozzle_options);
    const auto edited = ProcessSettingsMerger::transferable_settings(target, source, nullptr, &target);
    REQUIRE(edited.unsaved_options == printable);

    ProcessSettingsMerger::TransferSelection all;
    all.system_default_options = source.keys();
    const auto merged = ProcessSettingsMerger::merge_settings(source, source, target, all);
    REQUIRE(merged.diff(target) == printable);
}

TEST_CASE("Process transfer keeps per-nozzle speeds on the corresponding extruders", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig target;
    target.set_key_value("outer_wall_speed", new ConfigOptionFloats({100., 110.}));
    target.set_key_value("print_extruder_variant", new ConfigOptionStrings({"standard", "high flow"}));
    target.set_key_value("print_extruder_id", new ConfigOptionInts({1, 1}));
    DynamicPrintConfig saved = target;
    saved.opt<ConfigOptionFloats>("outer_wall_speed")->values = {120., 130.};
    DynamicPrintConfig edited = saved;
    edited.opt<ConfigOptionFloats>("outer_wall_speed")->values[1] = 140.;

    const auto available = ProcessSettingsMerger::transferable_settings(saved, edited, nullptr, &target);
    const ProcessSettingsMerger::OptionKeys first = {"outer_wall_speed#0"};
    const ProcessSettingsMerger::OptionKeys second = {"outer_wall_speed#1"};
    REQUIRE(available.system_default_options == first);
    REQUIRE(available.unsaved_options == second);
    REQUIRE_FALSE(available.omitted_nozzle_options);
    const auto selected = ProcessSettingsMerger::default_selection(available);
    const auto merged = ProcessSettingsMerger::merge_settings(saved, edited, target, selected);
    const std::vector<double> expected = {100., 140.};
    REQUIRE(merged.opt<ConfigOptionFloats>("outer_wall_speed")->values == expected);

    SECTION("a quick transfer without a project offers only unsaved changes") {
        const auto quick = ProcessSettingsMerger::transferable_settings(saved, edited, nullptr, &target, false, false);
        REQUIRE(quick.system_default_options.empty());
        REQUIRE(quick.unsaved_options == second);
        REQUIRE(ProcessSettingsMerger::transferable_settings(saved, saved, nullptr, &target, false, false).empty());
    }
    SECTION("the printer switch disallows nozzle-specific changes") {
        const auto filtered = ProcessSettingsMerger::transferable_settings(saved, edited, nullptr, &target, true);
        REQUIRE(filtered.empty());
        REQUIRE(filtered.omitted_nozzle_options);
        REQUIRE(ProcessSettingsMerger::transferable_settings(saved, saved, nullptr, &target, true).omitted_nozzle_options);
        REQUIRE_FALSE(ProcessSettingsMerger::transferable_settings(target, target, nullptr, &target, true).omitted_nozzle_options);
        REQUIRE(ProcessSettingsMerger::merge_settings(saved, edited, target, selected, true).diff(target).empty());
    }
    SECTION("a four-entry target keeps its speeds and nozzle mapping") {
        target.opt<ConfigOptionFloats>("outer_wall_speed")->values = {50., 60., 70., 80.};
        target.opt<ConfigOptionStrings>("print_extruder_variant")->values = {"standard", "high flow", "standard", "high flow"};
        target.opt<ConfigOptionInts>("print_extruder_id")->values = {1, 1, 2, 2};
        const auto filtered = ProcessSettingsMerger::transferable_settings(saved, edited, nullptr, &target);
        REQUIRE(filtered.empty());
        REQUIRE(filtered.omitted_nozzle_options);
        REQUIRE(ProcessSettingsMerger::merge_settings(saved, edited, target, selected).diff(target).empty());
    }
    SECTION("an excluded speed edit is reported alongside a transferable layer height") {
        target.set_key_value("layer_height", new ConfigOptionFloat(0.20));
        saved = target;
        edited = saved;
        edited.opt_float("layer_height") = 0.26;
        edited.opt<ConfigOptionFloats>("outer_wall_speed")->values[0] = 140.;
        const auto filtered = ProcessSettingsMerger::transferable_settings(saved, edited, nullptr, &target, true);
        REQUIRE(filtered.unsaved_options == ProcessSettingsMerger::OptionKeys{"layer_height"});
        REQUIRE(filtered.omitted_nozzle_options);
    }
    SECTION("the target lacks an entry for the edited speed") {
        target.opt<ConfigOptionFloats>("outer_wall_speed")->values = {120.};
        const auto filtered = ProcessSettingsMerger::transferable_settings(saved, edited, nullptr, &target);
        REQUIRE(filtered.empty());
        REQUIRE(filtered.omitted_nozzle_options);
    }
}

TEST_CASE("Process settings transfer ignores empty source selections", "[ProcessSettingsMerger]")
{
    DynamicPrintConfig saved_settings  = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig edited_settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig target_settings = DynamicPrintConfig::full_print_config();

    saved_settings.option<ConfigOptionFloat>("layer_height")->value  = 0.20;
    edited_settings.option<ConfigOptionFloat>("layer_height")->value = 0.28;
    target_settings.option<ConfigOptionFloat>("layer_height")->value = 0.16;

    const ProcessSettingsMerger::TransferSelection selection;
    const DynamicPrintConfig merged = ProcessSettingsMerger::merge_settings(saved_settings, edited_settings, target_settings, selection);

    REQUIRE(merged.option<ConfigOptionFloat>("layer_height")->value == Catch::Approx(0.16));
}

TEST_CASE("Out-of-range project values keep the target value", "[ProcessSettingsMerger]")
{
    const std::string key = "raft_first_layer_expansion";
    DynamicPrintConfig target;
    target.set_key_value(key, new ConfigOptionFloat(2.0));
    DynamicPrintConfig saved = target;
    DynamicPrintConfig edited = target;
    ProcessSettingsMerger::TransferSelection selection;
    SECTION("Saved in a 3MF") {
        saved.set_key_value(key, new ConfigOptionFloat(-1.0));
        edited = saved;
        selection.system_default_options = {key};
    }
    SECTION("Edited after opening a valid project override") {
        saved.set_key_value(key, new ConfigOptionFloat(3.0));
        edited.set_key_value(key, new ConfigOptionFloat(-1.0));
        selection.unsaved_options = {key};
    }
    const auto differences = ProcessSettingsMerger::transferable_settings(saved, edited, nullptr, &target);
    REQUIRE(differences.empty());
    REQUIRE(differences.invalid_options == ProcessSettingsMerger::OptionKeys{key});
    const auto merged = ProcessSettingsMerger::merge_settings(saved, edited, target, selection);
    REQUIRE(merged.option(key)->getFloat() == 2.0);
}

} // namespace Slic3r
