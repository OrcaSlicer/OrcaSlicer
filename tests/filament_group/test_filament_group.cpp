#include <catch2/catch_all.hpp>
#include "catch2/catch_test_macros.hpp"
#include "catch2/generators/catch_generators.hpp"
#include "catch2/matchers/catch_matchers.hpp"
#include "catch2/matchers/catch_matchers_string.hpp"
#include "fg_test_utils.hpp"
#include "libslic3r/FilamentGroup.hpp"
#include "libslic3r/FilamentGroupUtils.hpp"
#include "libslic3r/PrintConfig.hpp"

using namespace Slic3r;

TEST_CASE("Filament grouping keeps 2.85 mm and 1.75 mm on their own nozzle paths", "[FilamentGroup][TPU285]")
{
    FGTest::TestRng rng(285);
    FilamentGroupContext ctx{};
    FGTest::build_config_c(ctx, 2, 2, rng);
    const auto ordinary = GENERATE(nvtStandard, nvtHighFlow, nvtTPUHighFlow, nvtE3DHighFlow);
    const bool reversed = GENERATE(false, true);
    ctx.nozzle_info.nozzle_list[0].volume_type = reversed ? nvtTPU285 : ordinary;
    ctx.nozzle_info.nozzle_list[1].volume_type = reversed ? ordinary : nvtTPU285;
    ctx.group_info.total_filament_num = 2;
    ctx.group_info.mode = FGMode::FlushMode;
    ctx.group_info.strategy = FGStrategy::BestCost;
    ctx.model_info.layer_filaments = {{0, 1}};
    ctx.model_info.filament_info.resize(2);
    ctx.model_info.filament_info[0].diameter = 1.75f;
    ctx.model_info.filament_info[1].diameter = 2.85f;
    for (auto &filament : ctx.model_info.filament_info) {
        filament.type = "TPU";
        filament.is_support = false;
    }
    ctx.machine_info.machine_filament_info = {{}};
    const auto grouped = FilamentGroup(ctx).calc_filament_group();
    REQUIRE(grouped.size() == 2);
    CHECK(ctx.nozzle_info.nozzle_list.at(grouped[0]).volume_type == ordinary);
    CHECK(ctx.nozzle_info.nozzle_list.at(grouped[1]).volume_type == nvtTPU285);

    // With no compatible nozzle, reject the assignment instead of relaxing it.
    ctx.nozzle_info.nozzle_list[0].volume_type = ordinary;
    ctx.nozzle_info.nozzle_list[1].volume_type = ordinary;
    CHECK_THROWS_AS(FilamentGroup(ctx).calc_filament_group(), FilamentGroupUtils::FilamentGroupException);
}


TEST_CASE("Filament grouping never relaxes an explicit nozzle diameter", "[FilamentGroup][MultiDiameter]")
{
    FGTest::TestRng rng(46);
    FilamentGroupContext ctx{};
    FGTest::build_config_c(ctx, 2, 2, rng);
    ctx.group_info.total_filament_num = 2;
    ctx.group_info.mode = GENERATE(FGMode::FlushMode, FGMode::MatchMode);
    ctx.group_info.strategy = FGStrategy::BestCost;
    ctx.model_info.layer_filaments = {{0, 1}};
    ctx.model_info.filament_info.resize(2);
    for (auto &filament : ctx.model_info.filament_info) {
        filament.diameter = 1.75f;
        filament.type = "PLA";
        filament.is_support = false;
    }
    const bool reversed = GENERATE(false, true);
    ctx.nozzle_info.nozzle_list[0].diameter = reversed ? "0.6" : "0.4";
    ctx.nozzle_info.nozzle_list[1].diameter = reversed ? "0.4" : "0.6";
    for (auto &nozzle : ctx.nozzle_info.nozzle_list) nozzle.volume_type = nvtStandard;
    ctx.model_info.selected_nozzle_diameters = {"0.4", "0.6"};
    ctx.machine_info.machine_filament_info = {{}};
    const auto grouped = FilamentGroup(ctx).calc_filament_group();
    REQUIRE(grouped.size() == 2);
    CHECK(ctx.nozzle_info.nozzle_list.at(grouped[0]).diameter == "0.4");
    CHECK(ctx.nozzle_info.nozzle_list.at(grouped[1]).diameter == "0.6");
    ctx.model_info.selected_nozzle_diameters[1] = "0.8";
    CHECK_THROWS_AS(FilamentGroup(ctx).calc_filament_group(), FilamentGroupUtils::FilamentGroupException);
    ctx.model_info.selected_nozzle_diameters.clear();
    CHECK_NOTHROW(FilamentGroup(ctx).calc_filament_group());
}

TEST_CASE("Filament grouping never maps a filament to a nozzle that is not installed", "[FilamentGroup][MultiDiameter]")
{
    FGTest::TestRng rng(46);
    FilamentGroupContext ctx{};
    FGTest::build_config_c(ctx, 2, 2, rng);
    ctx.group_info.total_filament_num = 2;
    ctx.group_info.mode = GENERATE(FGMode::FlushMode, FGMode::MatchMode);
    ctx.group_info.strategy = FGStrategy::BestCost;
    ctx.model_info.layer_filaments = {{0, 1}};
    ctx.model_info.filament_info.resize(2);
    for (auto &filament : ctx.model_info.filament_info) {
        filament.diameter = 1.75f;
        filament.type = "PLA";
        filament.is_support = false;
    }
    ctx.nozzle_info.nozzle_list[0].diameter = "0.4";
    ctx.nozzle_info.nozzle_list[1].diameter = "0.6";
    for (auto &nozzle : ctx.nozzle_info.nozzle_list) nozzle.volume_type = nvtStandard;
    ctx.model_info.selected_nozzle_diameters = {"0.4", "0.6"};
    ctx.machine_info.machine_filament_info = {{}};
    REQUIRE(FilamentGroup(ctx).calc_filament_group().size() == 2);
    // The rack slot of the 0.6 nozzle is reported empty: the second filament has no nozzle left.
    ctx.nozzle_info.nozzle_list[1].installed = false;
    CHECK_THROWS_AS(FilamentGroup(ctx).calc_filament_group(), FilamentGroupUtils::FilamentGroupException);
}

TEST_CASE("Dynamic nozzle planning refuses multi diameter requests explicitly", "[FilamentGroup][MultiDiameter]")
{
    FilamentGroupContext context{};
    context.model_info.selected_nozzle_diameters = {"0.4"};
    CHECK_THROWS_WITH(plan_filament_nozzle_mapping_and_order(context),
        Catch::Matchers::ContainsSubstring("Multi-diameter dynamic nozzle mapping is not available."));
}
