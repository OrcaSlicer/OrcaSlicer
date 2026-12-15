#include "libslic3r/LayerAlignment.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

using namespace Slic3r::LayerAlignment;

TEST_CASE("A close pair splits the unavoidable displacement across both faces", "[LayerAlignment]")
{
    const auto plan = optimize({160, 80, 280, 160}, {{5000}, {5060}});
    REQUIRE(plan.error.empty());
    CHECK(plan.aligned == std::vector<Z>{4990, 5070});
    CHECK(plan.deviation == std::vector<Z>{-10, 10});
    CHECK(plan.shared == std::vector<bool>{false, false});
}

TEST_CASE("A future lock forces a correction before a locally exact surface", "[LayerAlignment]")
{
    const auto plan = optimize({160, 80, 280, 160}, {{5000}, {5060, true}});
    REQUIRE(plan.error.empty());
    CHECK(plan.aligned == std::vector<Z>{4980, 5060});
    CHECK(plan.deviation == std::vector<Z>{-20, 0});
}

TEST_CASE("An odd shortfall cannot be split into half micrometres", "[LayerAlignment]")
{
    const auto plan = optimize({160, 80, 280, 160}, {{4999}, {5058}});
    REQUIRE(plan.error.empty());
    REQUIRE(plan.aligned.size() == 2);
    CHECK(plan.aligned[1] - plan.aligned[0] == 80);
    CHECK(std::max(std::abs(plan.deviation[0]), std::abs(plan.deviation[1])) == 11);
}

TEST_CASE("A later unavoidable error changes which earlier path is best", "[LayerAlignment]")
{
    const Settings settings{4, 4, 7, 5};
    std::vector<Surface> surfaces{{4}, {5}, {8}, {10}, {12}};
    // At peak 1, total error 4 beats an alternative with peak 2, total 3.
    const auto prefix = optimize(settings, surfaces);
    REQUIRE(prefix.layers == std::vector<Z>{4, 9, 13});
    // Z18 between Z16 and the lock now forces peak 2. Minimizing the sum
    // must resurrect the earlier path that had the worse peak.
    surfaces.insert(surfaces.end(), {{16}, {18}, {20, true}});
    const auto full = optimize(settings, surfaces);
    CHECK(full.layers == std::vector<Z>{4, 8, 12, 16, 20});
    CHECK(full.deviation == std::vector<Z>{0, -1, 0, -2, 0, 0, -2, 0});
}

TEST_CASE("The first layer is immutable even outside the later thickness range", "[LayerAlignment]")
{
    const auto plan = optimize({250, 80, 160, 100}, {{20}, {250}, {350}});
    REQUIRE(plan.error.empty());
    CHECK(plan.layers == std::vector<Z>{250, 350});
    CHECK(plan.deviation == std::vector<Z>{230, 0, 0});
    CHECK(plan.shared == std::vector<bool>{true, true, false});
    CHECK_FALSE(optimize({250, 80, 160, 100}, {{20, true}}).error.empty());
}

TEST_CASE("Two distinct heights that collapse to one boundary are explicitly flagged", "[LayerAlignment]")
{
    const auto plan = optimize({160, 80, 280, 160}, {{340}, {300}, {340}, {640}, {640}});
    REQUIRE(plan.error.empty());
    CHECK(plan.aligned == std::vector<Z>{320, 320, 320, 640, 640});
    CHECK(plan.deviation == std::vector<Z>{-20, 20, -20, 0, 0});
    CHECK(plan.shared == std::vector<bool>{true, true, true, false, false});
}

TEST_CASE("A printable-looking gap can fit neither one nor two layers", "[LayerAlignment]")
{
    // 230 is above the maximum of 160 and below twice the minimum of 150.
    const Settings settings{160, 150, 160, 155};
    const auto plan = optimize(settings, {{390}});
    REQUIRE(plan.error.empty());
    CHECK(plan.deviation == std::vector<Z>{-70});
    const auto impossible = optimize(settings, {{390}, {390, true}, {160, true}, {390}});
    CHECK(impossible.error.find("160") != std::string::npos);
    CHECK(impossible.error.find("390") != std::string::npos);
    CHECK(impossible.layers.empty());
    CHECK(impossible.aligned.empty());
    CHECK(impossible.deviation.empty());
}

TEST_CASE("Fixed layer lattice snaps ties downward without emitting an unused last layer", "[LayerAlignment]")
{
    const auto plan = optimize({200, 80, 80, 80}, {{240}, {440}, {480}});
    REQUIRE(plan.error.empty());
    CHECK(plan.layers == std::vector<Z>{200, 280, 360, 440});
    CHECK(plan.aligned == std::vector<Z>{200, 440, 440});
}

TEST_CASE("The fewest layers absorb the residual even at the edge of the profile", "[LayerAlignment]")
{
    // A +17 correction over three layers with slack 10 needs two changes.
    const auto plan = optimize({160, 100, 110, 100}, {{477, true}});
    REQUIRE(plan.error.empty());
    CHECK(plan.layers == std::vector<Z>{160, 269, 377, 477});
    const auto decreasing = optimize({160, 100, 110, 110}, {{473, true}});
    REQUIRE(decreasing.error.empty());
    CHECK(decreasing.layers == std::vector<Z>{160, 261, 363, 473});
}

TEST_CASE("Unioning different objects is invariant under ordering and tessellation", "[LayerAlignment]")
{
    const Settings settings{160, 80, 280, 160};
    std::vector<Surface> plate{{2400}, {3640}, {3800}, {4920}, {8760}, {5880}, {6520}};
    const auto plan = optimize(settings, plate);
    REQUIRE(plan.error.empty());
    REQUIRE(plan.layers.size() == 55);
    CHECK(plan.layers[17] == 2880);
    CHECK(plan.layers[18] == 3000);
    CHECK(plan.layers[19] == 3160);
    plate.insert(plate.end(), 10000, {3640});
    std::reverse(plate.begin(), plate.end());
    const auto repeated = optimize(settings, plate);
    REQUIRE(repeated.layers == plan.layers);
    REQUIRE(repeated.aligned.size() == plate.size());
    CHECK(std::none_of(repeated.shared.begin(), repeated.shared.end(), [](bool value) { return value; }));
}

TEST_CASE("A thousand exact features do not hide a single one-micrometre conflict", "[LayerAlignment]")
{
    std::vector<Surface> targets{{320}, {399}};
    for (Z i = 0; i < 1300; ++i)
        targets.push_back({560 + 160 * i});
    const auto plan = optimize({160, 80, 280, 160}, targets);
    REQUIRE(plan.error.empty());
    CHECK(plan.layers.back() == targets.back().z);
    CHECK(std::count(plan.deviation.begin(), plan.deviation.end(), 0) == 1301);
    CHECK(std::abs(plan.deviation[0]) + std::abs(plan.deviation[1]) == 1);
}

TEST_CASE("A tall fixed lattice has no cumulative rounding drift", "[LayerAlignment]")
{
    const auto plan = optimize({167, 83, 83, 83}, {{167 + 83 * 100000, true}});
    REQUIRE(plan.error.empty());
    REQUIRE(plan.layers.size() == 100001);
    CHECK(plan.layers.back() == 8300167);
    CHECK(plan.deviation == std::vector<Z>{0});
}

TEST_CASE("Invalid and oversized inputs fail without publishing a partial plan", "[LayerAlignment]")
{
    const Z limit = std::numeric_limits<Z>::max();
    const Settings settings{160, 80, 280, 160};
    CHECK(optimize(settings, {}).layers == std::vector<Z>{160});
    CHECK_FALSE(optimize(settings, {{0}}).error.empty());
    CHECK_FALSE(optimize(settings, {{-1}}).error.empty());
    CHECK_FALSE(optimize(settings, {{limit}}).error.empty());
    CHECK_FALSE(optimize({limit, 80, 280, 160}, {{1}}).error.empty());
    CHECK_FALSE(optimize({160, 0, 280, 160}, {{500}}).error.empty());
    CHECK_FALSE(optimize({160, 80, 150, 160}, {{500}}).error.empty());
    CHECK_FALSE(optimize({160, 80, 280, 79}, {{500}}).error.empty());
    CHECK_FALSE(optimize({0, 80, 280, 160}, {{500}}).error.empty());
    const auto huge = optimize({1, 1, 1, 1}, {{1000001, true}});
    CHECK_FALSE(huge.error.empty());
    CHECK(huge.layers.empty());
}

TEST_CASE("A profile cut exactly at a height change has no step beyond its own top", "[LayerAlignment]")
{
    const auto plan = optimize({160, 80, 280, 160}, {{2400}, {3640}});
    REQUIRE(plan.error.empty());
    const auto before = layer_height_profile(plan, 160, 2.88);
    const auto after = layer_height_profile(plan, 160, 3.);
    const auto tall = layer_height_profile(plan, 160, 13.371591);
    REQUIRE(before.size() == 4);
    REQUIRE(after.size() == 8);
    REQUIRE(tall.size() == 12);
    const std::vector<double> expected{0., .16, 2.88, .16, 2.88, .12, 3., .12, 3., .16, 13.371591, .16};
    for (const auto *curve : {&before, &after, &tall})
        for (size_t i = 0; i < curve->size(); ++i)
            CHECK_THAT((*curve)[i], Catch::Matchers::WithinAbs(expected[i], 1e-10));
}

TEST_CASE("A rejected plan or invalid object height cannot yield a profile", "[LayerAlignment]")
{
    const auto rejected = optimize({160, 80, 280, 160}, {{170, true}});
    CHECK(layer_height_profile(rejected, 160, 10.).empty());
    const auto valid = optimize({160, 80, 280, 160}, {{320}});
    CHECK(layer_height_profile(valid, 160, 0.).empty());
    CHECK(layer_height_profile(valid, 160, std::numeric_limits<double>::quiet_NaN()).empty());
}

TEST_CASE("Adaptive alignment leaves matched regions and the curved tail unchanged", "[LayerAlignment]")
{
    const Settings settings{160, 80, 280, 160};
    const std::vector<Z> ref{160, 240, 320, 420, 560, 740, 960, 1220, 1500, 1740};
    CHECK(optimize_adaptive(settings, {}, ref).layers == ref);
    CHECK(optimize_adaptive(settings, {{420}, {740}, {1220}}, ref).layers == ref);
    const auto plan = optimize_adaptive(settings, {{420}, {580}, {960}}, ref);
    REQUIRE(plan.error.empty());
    CHECK(plan.aligned == std::vector<Z>{420, 580, 960});
    REQUIRE(plan.layers.size() == ref.size());
    CHECK(std::equal(ref.begin(), ref.begin() + 4, plan.layers.begin()));
    CHECK(std::equal(ref.begin() + 6, ref.end(), plan.layers.begin() + 6));
    CHECK(optimize_adaptive(settings, {{420}, {580}, {960}}, plan.layers).layers == plan.layers);
}

TEST_CASE("Actual adaptive thickness changes survive moving an anchor", "[LayerAlignment]")
{
    const Settings settings{160, 80, 280, 160};
    const auto fine = optimize_adaptive(settings, {{1050}}, {160, 240, 320, 400, 480, 560, 640, 720, 800, 880, 960, 1040});
    const auto coarse = optimize_adaptive(settings, {{1050}}, {160, 380, 600, 820, 1040});
    REQUIRE(fine.error.empty());
    REQUIRE(coarse.error.empty());
    CHECK(fine.aligned == coarse.aligned);
    CHECK(fine.layers.size() > coarse.layers.size());
    for (const auto *plan : {&fine, &coarse}) {
        CHECK(plan->layers.back() == 1050);
        for (size_t i = 1; i < plan->layers.size(); ++i) {
            CHECK(plan->layers[i] - plan->layers[i - 1] >= 80);
            CHECK(plan->layers[i] - plan->layers[i - 1] <= 280);
        }
    }
}

TEST_CASE("Adaptive inputs cannot change layer one or exceed the thickness envelope", "[LayerAlignment]")
{
    const Settings s{160, 80, 280, 160};
    CHECK_FALSE(optimize_adaptive(s, {}, {}).error.empty());
    CHECK_FALSE(optimize_adaptive(s, {}, {159, 240}).error.empty());
    CHECK_FALSE(optimize_adaptive(s, {}, {160, 239}).error.empty());
    CHECK_FALSE(optimize_adaptive(s, {}, {160, 441}).error.empty());
    CHECK_FALSE(optimize_adaptive(s, {}, {160, 320, 319}).error.empty());
}

TEST_CASE("A new lower tie changes the signed deviation and clears a shared match", "[LayerAlignment]")
{
    const Settings settings{160, 80, 280, 160};
    const std::vector<Surface> targets{{280}, {280}, {320, true}};
    const auto flat = optimize(settings, targets);
    REQUIRE(flat.shared == std::vector<bool>{true, true, true});
    const auto corrected = optimize_adaptive(settings, targets, {160, 240, 320});
    REQUIRE(corrected.layers == std::vector<Z>{160, 240, 320});
    CHECK(corrected.aligned == std::vector<Z>{240, 240, 320});
    CHECK(corrected.deviation == std::vector<Z>{-40, -40, 0});
    CHECK(corrected.shared == std::vector<bool>{false, false, false});
}
