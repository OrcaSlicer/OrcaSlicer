#include <catch2/catch_all.hpp>
#include "catch2/catch_test_macros.hpp"
#include "catch2/generators/catch_generators.hpp"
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
