#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/FilamentNozzleValues.hpp"
#include "libslic3r/PrintConfig.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

// A filament with two variants (Standard, High Flow) and one value per variant for every nozzle.
DynamicPrintConfig two_variant_filament()
{
    DynamicPrintConfig config;
    config.option<ConfigOptionStrings>("filament_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow"};
    config.option<ConfigOptionFloats>("filament_nozzle_variant", true)->values       = {0.};
    config.option<ConfigOptionFloats>("pressure_advance", true)->values              = {0.02, 0.03};
    config.option<ConfigOptionFloats>("filament_max_volumetric_speed", true)->values = {12., 24.};
    return config;
}

const std::vector<double>& values(const DynamicPrintConfig& config, const std::string& key)
{
    return config.option<ConfigOptionFloats>(key)->values;
}

void check_values(const std::vector<double>& actual, const std::vector<double>& expected)
{
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i)
        CHECK_THAT(actual[i], WithinAbs(expected[i], 1e-12));
}

} // namespace

TEST_CASE("A nozzle gets its listed value, an interpolated one between and the nearest one outside", "[FilamentNozzleValues]")
{
    const std::vector<double> diameters{0.25, 0.4, 0.8};
    const std::vector<double> pressure_advance{0.09, 0.02, 0.01};
    CHECK_THAT(nozzle_value_at(diameters, pressure_advance, 0.4), WithinAbs(0.02, 1e-12));
    CHECK_THAT(nozzle_value_at(diameters, pressure_advance, 0.2), WithinAbs(0.09, 1e-12));
    CHECK_THAT(nozzle_value_at(diameters, pressure_advance, 1.0), WithinAbs(0.01, 1e-12));
    // PCHIP keeps the curve between its neighbours: decreasing values stay decreasing.
    const double at_0_6 = nozzle_value_at(diameters, pressure_advance, 0.6);
    CHECK(at_0_6 < 0.02);
    CHECK(at_0_6 > 0.01);
    CHECK_THAT(nozzle_value_at({}, {0.02}, 0.8), WithinAbs(0.02, 1e-12));
}

TEST_CASE("A limit turned off for one nozzle does not lower the limits interpolated for the others", "[FilamentNozzleValues]")
{
    // 0 means no limit at 0.4 mm.
    const std::vector<double> diameters{0.2, 0.4, 0.6, 0.8};
    const std::vector<double> limits{2., 0., 12., 16.};
    CHECK_THAT(nozzle_value_at(diameters, limits, 0.4, true), WithinAbs(0., 1e-12));
    CHECK_THAT(nozzle_value_at(diameters, limits, 0.45, true), WithinAbs(0., 1e-12));
    CHECK_THAT(nozzle_value_at({0.4, 0.6}, {0., 12.}, 0.55, true), WithinAbs(12., 1e-12));
    const double at_0_7 = nozzle_value_at(diameters, limits, 0.7, true);
    CHECK(at_0_7 > 12.);
    CHECK(at_0_7 < 16.);

    DynamicPrintConfig config = two_variant_filament();
    config.option<ConfigOptionFloats>("filament_nozzle_variant")->values                      = {0.4, 0.6};
    config.option<ConfigOptionFloats>("filament_max_external_volumetric_speed", true)->values = {0., 12., 8., 12.};
    CHECK_THAT(nozzle_value(config, "filament_max_external_volumetric_speed", 0, 0.45), WithinAbs(0., 1e-12));
    // A pressure advance of 0 is a value as any other.
    config.option<ConfigOptionFloats>("pressure_advance")->values = {0.04, 0., 0.04, 0.};
    CHECK_THAT(nozzle_value(config, "pressure_advance", 0, 0.5), WithinAbs(0.02, 1e-12));
}

TEST_CASE("Adaptive pressure advance and its model come from the nearest nozzle diameter", "[FilamentNozzleValues]")
{
    DynamicPrintConfig config = two_variant_filament();
    config.option<ConfigOptionFloats>("filament_nozzle_variant")->values                = {0.4, 0.8};
    config.option<ConfigOptionBools>("adaptive_pressure_advance", true)->values         = {true, false, false, true};
    config.option<ConfigOptionStrings>("adaptive_pressure_advance_model", true)->values = {"standard 0.4", "standard 0.8", "high flow 0.4",
                                                                                           "high flow 0.8"};
    auto check = [&config](const std::vector<unsigned char>& enabled, const std::vector<std::string>& models) {
        CHECK(config.option<ConfigOptionBools>("adaptive_pressure_advance")->values == enabled);
        CHECK(config.option<ConfigOptionStrings>("adaptive_pressure_advance_model")->values == models);
    };

    SECTION("Reading them for the nozzles of a print")
    {
        auto [nozzle, enabled, models] = GENERATE(table<double, std::vector<unsigned char>, std::vector<std::string>>({
            {0.2, {true, false}, {"standard 0.4", "high flow 0.4"}},
            {0.6, {true, false}, {"standard 0.4", "high flow 0.4"}}, // as near to both: the smaller
            {0.7, {false, true}, {"standard 0.8", "high flow 0.8"}},
        }));
        CHECK(collapse_nozzle_values(config, {nozzle, nozzle}));
        check(enabled, models);
    }
    SECTION("Adding and removing a diameter")
    {
        add_nozzle_variant(config, 1., {0.4});
        check({true, false, false, false, true, true},
              {"standard 0.4", "standard 0.8", "standard 0.8", "high flow 0.4", "high flow 0.8", "high flow 0.8"});
        remove_nozzle_variant(config, 0.4);
        remove_nozzle_variant(config, 1.);
        check({false, true}, {"standard 0.8", "high flow 0.8"});
    }
}

TEST_CASE("A filament's default nozzle list has no diameters", "[FilamentNozzleValues]")
{
    DynamicPrintConfig config = two_variant_filament();
    CHECK(nozzle_variant_diameters(config).empty());
    CHECK(nozzle_variant_count(config) == 1);
    CHECK_THAT(nozzle_value(config, "pressure_advance", 1, 0.6), WithinAbs(0.03, 1e-12));

    config.option<ConfigOptionFloats>("filament_nozzle_variant")->values = {0.4, 0.6};
    CHECK(nozzle_variant_count(config) == 2);
}

TEST_CASE("A variant's value at a nozzle diameter comes from its own values per diameter", "[FilamentNozzleValues]")
{
    DynamicPrintConfig config = two_variant_filament();
    config.option<ConfigOptionFloats>("filament_nozzle_variant")->values = {0.4, 0.6};
    // Standard at 0.4 and 0.6, then High Flow at 0.4 and 0.6
    config.option<ConfigOptionFloats>("pressure_advance")->values = {0.03, 0.015, 0.035, 0.031};
    CHECK_THAT(nozzle_value(config, "pressure_advance", 0, 0.6), WithinAbs(0.015, 1e-12));
    CHECK_THAT(nozzle_value(config, "pressure_advance", 1, 0.4), WithinAbs(0.035, 1e-12));
    CHECK_THAT(nozzle_value(config, "pressure_advance", 1, 1.0), WithinAbs(0.031, 1e-12));
}

TEST_CASE("The first nozzle diameter keeps each variant's value at the first diameters", "[FilamentNozzleValues]")
{
    DynamicPrintConfig config = two_variant_filament();
    add_nozzle_variant(config, 0.6, {0.4});
    check_values(values(config, "filament_nozzle_variant"), {0.4, 0.6});
    check_values(values(config, "pressure_advance"), {0.02, 0.02, 0.03, 0.03});
    check_values(values(config, "filament_max_volumetric_speed"), {12., 12., 24., 24.});

    // A later diameter gets the value the variant gives it, here the nearest one outside the others.
    config.option<ConfigOptionFloats>("pressure_advance")->values[1] = 0.015;
    add_nozzle_variant(config, 0.8, {0.4});
    check_values(values(config, "filament_nozzle_variant"), {0.4, 0.6, 0.8});
    check_values(values(config, "pressure_advance"), {0.02, 0.015, 0.015, 0.03, 0.03, 0.03});
}

TEST_CASE("Removing the last nozzle diameter leaves its values for every nozzle", "[FilamentNozzleValues]")
{
    DynamicPrintConfig config = two_variant_filament();
    config.option<ConfigOptionFloats>("filament_nozzle_variant")->values       = {0.4, 0.6};
    config.option<ConfigOptionFloats>("pressure_advance")->values              = {0.025, 0.015, 0.035, 0.031};
    config.option<ConfigOptionFloats>("filament_max_volumetric_speed")->values = {15., 20., 22., 30.};

    remove_nozzle_variant(config, 0.4);
    check_values(values(config, "filament_nozzle_variant"), {0.6});
    check_values(values(config, "pressure_advance"), {0.015, 0.031});
    check_values(values(config, "filament_max_volumetric_speed"), {20., 30.});

    remove_nozzle_variant(config, 0.6);
    check_values(values(config, "filament_nozzle_variant"), {0.});
    check_values(values(config, "pressure_advance"), {0.015, 0.031});
    CHECK(nozzle_variant_diameters(config).empty());
}

TEST_CASE("A child preset takes its parent's nozzle diameters only when it lists none", "[FilamentNozzleValues]")
{
    DynamicPrintConfig parent = two_variant_filament();
    parent.option<ConfigOptionFloats>("filament_nozzle_variant")->values = {0.4, 0.6};
    DynamicPrintConfig child;
    inherit_nozzle_variant(child, parent);
    check_values(values(child, "filament_nozzle_variant"), {0.4, 0.6});

    DynamicPrintConfig own;
    own.option<ConfigOptionFloats>("filament_nozzle_variant", true)->values = {0.8};
    inherit_nozzle_variant(own, parent);
    check_values(values(own, "filament_nozzle_variant"), {0.8});

    DynamicPrintConfig orphan;
    inherit_nozzle_variant(orphan, two_variant_filament());
    CHECK_FALSE(orphan.has("filament_nozzle_variant"));
}

TEST_CASE("Each filament variant of a project takes its values at the diameter of its nozzle", "[FilamentNozzleValues]")
{
    // Filament 1: Standard and High Flow, values at 0.4 and 0.6. Filament 2: Standard, one value.
    DynamicPrintConfig config;
    config.option<ConfigOptionStrings>("filament_extruder_variant", true)->values =
        {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard"};
    config.option<ConfigOptionInts>("filament_self_index", true)->values             = {1, 1, 2};
    config.option<ConfigOptionFloats>("filament_nozzle_variant", true)->values       = {0.4, 0.6, 0.};
    config.option<ConfigOptionStrings>("filament_dev_value_count", true)->values     = {"filament_nozzle_variant:2,1"};
    config.option<ConfigOptionFloats>("pressure_advance", true)->values              = {0.025, 0.015, 0.035, 0.031, 0.05};
    config.option<ConfigOptionFloats>("filament_max_volumetric_speed", true)->values = {7.};

    // Filament 1 prints on a 0.6 mm nozzle, filament 2 on a 0.4 mm one.
    const std::vector<double> diameters = variant_nozzle_diameters(config, {0.4, 0.6}, {2, 1});
    check_values(diameters, {0.6, 0.6, 0.4});
    // A value written once for every variant and nozzle, as a calibration print forces it, stays as it is.
    CHECK_FALSE(collapse_nozzle_values(config, diameters));
    check_values(values(config, "pressure_advance"), {0.015, 0.031, 0.05});
    check_values(values(config, "filament_max_volumetric_speed"), {7.});
    check_values(values(config, "filament_nozzle_variant"), {0., 0.});
    CHECK_FALSE(config.has("filament_dev_value_count"));

    // Collapsing again changes nothing.
    CHECK(collapse_nozzle_values(config, diameters));
    check_values(values(config, "pressure_advance"), {0.015, 0.031, 0.05});
}

TEST_CASE("A filament variant prints with the nozzle of its own use", "[FilamentNozzleValues]")
{
    DynamicPrintConfig config;
    config.option<ConfigOptionStrings>("filament_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow"};
    config.option<ConfigOptionInts>("filament_self_index", true)->values         = {1, 1};
    FilamentVariantUse high_flow;
    high_flow.nozzle_volume_type = nvtHighFlow;
    high_flow.extruder_id        = 1;
    const std::unordered_map<int, std::vector<FilamentVariantUse>> uses{{0, {high_flow}}};
    // The Standard variant has no use of its own and takes the filament's extruder in filament_map.
    check_values(variant_nozzle_diameters(config, {0.4, 0.6}, {1}, &uses), {0.4, 0.6});
}

TEST_CASE("A filament prints with the nozzle diameter chosen for it", "[FilamentNozzleValues]")
{
    // Three filaments on one 0.4 mm extruder: one with 0.8 mm chosen, one with no choice, one with two sizes offered.
    DynamicPrintConfig config;
    config.option<ConfigOptionStrings>("filament_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive Standard",
                                                                                     "Direct Drive Standard"};
    config.option<ConfigOptionInts>("filament_self_index", true)->values        = {1, 2, 3};
    config.option<ConfigOptionStrings>("filament_diameter_map", true)->values   = {"0.8", "", "0.4;0.6"};
    check_values(variant_nozzle_diameters(config, {0.4}, {1, 1, 1}), {0.8, 0.4, 0.4});
}

TEST_CASE("A calibration value applies to every variant and nozzle diameter", "[FilamentNozzleValues]")
{
    DynamicPrintConfig config = two_variant_filament();
    config.option<ConfigOptionFloats>("filament_nozzle_variant")->values       = {0.4, 0.6};
    config.option<ConfigOptionFloats>("filament_max_volumetric_speed")->values = {15., 20., 22., 30.};
    set_nozzle_values(config, "filament_max_volumetric_speed", 200.);
    check_values(values(config, "filament_max_volumetric_speed"), {200., 200., 200., 200.});
}

TEST_CASE("A saved filament's values read at the edited filament's diameters compare index by index", "[FilamentNozzleValues]")
{
    // Saved with one value per variant; the edited filament lists 0.4 and 0.6.
    DynamicPrintConfig saved = two_variant_filament();
    relayout_nozzle_values(saved, {0.4, 0.6});
    check_values(values(saved, "pressure_advance"), {0.02, 0.02, 0.03, 0.03});
    check_values(values(saved, "filament_max_volumetric_speed"), {12., 12., 24., 24.});

    // The same diameters change nothing; none read each variant at 0.4 mm.
    relayout_nozzle_values(saved, {0.4, 0.6});
    check_values(values(saved, "pressure_advance"), {0.02, 0.02, 0.03, 0.03});
    saved.option<ConfigOptionFloats>("pressure_advance")->values = {0.025, 0.015, 0.035, 0.031};
    relayout_nozzle_values(saved, {});
    check_values(values(saved, "pressure_advance"), {0.025, 0.035});
    check_values(values(saved, "filament_nozzle_variant"), {0.});
}

TEST_CASE("Values transferred to another filament keep their nozzle diameter", "[FilamentNozzleValues]")
{
    DynamicPrintConfig source = two_variant_filament();
    DynamicPrintConfig target = two_variant_filament();
    target.option<ConfigOptionFloats>("pressure_advance")->values = {0.04, 0.05};

    SECTION("The target gets the diameters it lacks")
    {
        source.option<ConfigOptionFloats>("filament_nozzle_variant")->values = {0.4, 0.6};
        source.option<ConfigOptionFloats>("pressure_advance")->values        = {0.02, 0.01, 0.03, 0.015};
        target.option<ConfigOptionFloats>("filament_nozzle_variant")->values = {0.2, 0.4};
        target.option<ConfigOptionFloats>("pressure_advance")->values        = {0.08, 0.04, 0.09, 0.05};
        // High Flow at 0.6 mm
        transfer_nozzle_values(target, source, {"pressure_advance#3"});
        check_values(values(target, "filament_nozzle_variant"), {0.2, 0.4, 0.6});
        check_values(values(target, "pressure_advance"), {0.08, 0.04, 0.04, 0.09, 0.05, 0.015});
        check_values(values(target, "filament_max_volumetric_speed"), {12., 12., 12., 24., 24., 24.});
    }
    SECTION("A value for every nozzle is set at each of the target's")
    {
        target.option<ConfigOptionFloats>("filament_nozzle_variant")->values = {0.2, 0.4};
        target.option<ConfigOptionFloats>("pressure_advance")->values        = {0.08, 0.04, 0.09, 0.05};
        transfer_nozzle_values(target, source, {"pressure_advance#1"});
        check_values(values(target, "filament_nozzle_variant"), {0.2, 0.4});
        check_values(values(target, "pressure_advance"), {0.08, 0.04, 0.03, 0.03});
    }
    SECTION("Other settings leave the target as it is")
    {
        source.option<ConfigOptionFloats>("filament_nozzle_variant")->values = {0.4, 0.6};
        transfer_nozzle_values(target, source, {"nozzle_temperature#0", "filament_cost"});
        check_values(values(target, "filament_nozzle_variant"), {0.});
        check_values(values(target, "pressure_advance"), {0.04, 0.05});
    }
}

TEST_CASE("A value per variant applies at every nozzle diameter", "[FilamentNozzleValues]")
{
    DynamicPrintConfig config = two_variant_filament();
    config.option<ConfigOptionFloats>("filament_nozzle_variant")->values = {0.4, 0.6};
    config.option<ConfigOptionFloats>("pressure_advance")->values        = {0.025, 0.015, 0.035, 0.031};
    // filament_max_volumetric_speed keeps one value per variant: 12 and 24.
    CHECK_THAT(nozzle_value(config, "filament_max_volumetric_speed", 1, 0.6), WithinAbs(24., 1e-12));
    expand_nozzle_values(config, "filament_max_volumetric_speed", 2);
    check_values(values(config, "filament_max_volumetric_speed"), {12., 12., 24., 24.});
    config.option<ConfigOptionStrings>("adaptive_pressure_advance_model", true)->values = {"standard", "high flow"};
    expand_nozzle_values(config, "adaptive_pressure_advance_model", 2);
    CHECK(config.option<ConfigOptionStrings>("adaptive_pressure_advance_model")->values ==
          std::vector<std::string>{"standard", "standard", "high flow", "high flow"});
    // A setting already per diameter is left as it is.
    expand_nozzle_values(config, "pressure_advance", 2);
    check_values(values(config, "pressure_advance"), {0.025, 0.015, 0.035, 0.031});
}

TEST_CASE("Filaments of a collapsed project get their values per nozzle diameter back", "[FilamentNozzleValues]")
{
    // Filament 1 has two variants and two diameters, filament 2 one variant and no diameters.
    DynamicPrintConfig project;
    project.option<ConfigOptionStrings>("filament_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                      "Direct Drive Standard"};
    project.option<ConfigOptionInts>("filament_self_index", true)->values             = {1, 1, 2};
    project.option<ConfigOptionFloats>("filament_nozzle_variant", true)->values       = {0.4, 0.6, 0.};
    project.option<ConfigOptionStrings>("filament_dev_value_count", true)->values     = {"filament_nozzle_variant:2,1"};
    project.option<ConfigOptionFloats>("pressure_advance", true)->values              = {0.02, 0.015, 0.03, 0.025, 0.05};
    project.option<ConfigOptionFloats>("filament_max_volumetric_speed", true)->values = {12., 18., 24., 30., 7.};
    project.option<ConfigOptionBools>("adaptive_pressure_advance", true)->values         = {true, false, false, true, true};
    project.option<ConfigOptionStrings>("adaptive_pressure_advance_model", true)->values = {"a", "b", "c", "d", "e"};
    const DynamicPrintConfig original = project;

    std::vector<DynamicPrintConfig> filaments = split_nozzle_values(project, 2);
    REQUIRE(filaments.size() == 2);
    check_values(values(filaments[0], "pressure_advance"), {0.02, 0.015, 0.03, 0.025});
    check_values(values(filaments[1], "filament_max_volumetric_speed"), {7.});
    CHECK(filaments[0].option<ConfigOptionStrings>("adaptive_pressure_advance_model")->values == std::vector<std::string>{"a", "b", "c", "d"});

    REQUIRE(collapse_nozzle_values(project, {0.6, 0.6, 0.4}));
    join_nozzle_values(project, filaments);
    CHECK(project == original);

    // A filament without values of its own, as one replaced by a preset without diameters, keeps the collapsed ones.
    REQUIRE(collapse_nozzle_values(project, {0.6, 0.6, 0.4}));
    filaments[0] = filaments[1];
    filaments[0].clear();
    join_nozzle_values(project, filaments);
    check_values(values(project, "pressure_advance"), {0.015, 0.025, 0.05});
    check_values(values(project, "filament_nozzle_variant"), {0., 0.});
    CHECK_FALSE(project.has("filament_dev_value_count"));
}
