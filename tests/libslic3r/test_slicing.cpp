#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <vector>
#include <cstddef>
#include <utility>

#include "libslic3r/Slicing.hpp"
#include "libslic3r/SlicingAdaptive.hpp"
#include "libslic3r/libslic3r.h"

using namespace Slic3r;

static SlicingParameters alignment_params(double top)
{
    SlicingParameters p;
    p.first_print_layer_height = p.first_object_layer_height = p.layer_height = .16;
    p.min_layer_height = .08;
    p.max_layer_height = .28;
    p.object_print_z_max = p.object_print_z_uncompensated_max = top;
    p.object_shrinkage_compensation_z = 1.;
    p.valid = true;
    return p;
}

TEST_CASE("Adaptive collects both horizontal normals once in print coordinates", "[Slicing][LayerAlignment]")
{
    indexed_triangle_set mesh;
    mesh.vertices = {{0,0,0}, {1,0,0}, {0,1,0}, {0,0,.32f}, {1,0,.32f}, {0,1,.32f},
                     {0,0,.64f}, {1,0,.64f}, {0,1,.64f}, {0,.0001f,.64005f}};
    mesh.indices = {{0,1,2}, {3,4,5}, {5,4,3}, {6,8,7}, {6,7,9}, {3,3,3}};
    SlicingAdaptive adaptive;
    adaptive.set_slicing_parameters(alignment_params(1.));
    adaptive.prepare(mesh);
    auto levels = adaptive.horizontal_surfaces();
    REQUIRE(levels.size() == 2);
    CHECK(levels[0].z == 320);
    CHECK(levels[1].z == 640);
    for (auto &v : mesh.vertices)
        v.z() += .125f;
    adaptive.prepare(mesh);
    levels = adaptive.horizontal_surfaces();
    REQUIRE(levels.size() == 3);
    CHECK(levels[0].z == 125);
    CHECK(levels[1].z == 445);
    CHECK(levels[2].z == 765);
}

TEST_CASE("A shared stepped profile survives alignment and reapplication", "[Slicing][LayerAlignment]")
{
    std::vector<std::vector<double>> curves{
        {0,.16, .16,.16, .16,.08, .56,.08},
        {0,.16, .16,.16, .16,.08, .56,.08, .56,.24, 1.04,.24}};
    const std::vector<SlicingParameters> params{alignment_params(.56), alignment_params(1.04)};
    for (int pass = 0; pass < 2; ++pass) {
        const auto plan = align_adaptive_profiles(params, {{560}, {1040}}, curves);
        REQUIRE(plan.error.empty());
        CHECK(plan.layers == std::vector<int>{160,240,320,400,480,560,800,1040});
    }
}

TEST_CASE("Preserving consecutive plate events keeps their covering layers intact", "[Slicing][LayerAlignment]")
{
    std::vector<std::vector<double>> curves{{0,.16, .16,.16, .16,.08, .8,.08}};
    const auto plan = align_adaptive_profiles({alignment_params(.8)}, {{800}}, curves, {{320,480}, {480,640}});
    REQUIRE(plan.error.empty());
    CHECK(plan.layers == std::vector<int>{160,240,320,480,640,720,800});
    CHECK(plan.aligned == std::vector<int>{800});
}

TEST_CASE("An unprintable alignment leaves the entire selection unchanged", "[Slicing][LayerAlignment]")
{
    std::vector<SlicingParameters> params{alignment_params(1.), alignment_params(.8)};
    std::vector<std::vector<double>> curves{{0,.16, 1.,.16}, {0,.16, .8,.16}};
    auto reject = [&](std::vector<std::pair<int,int>> events = {}) {
        const auto before = curves;
        const auto plan = align_adaptive_profiles(params, {{400}, {800}, {1000}}, curves, events);
        REQUIRE_FALSE(plan.error.empty());
        CHECK(plan.layers.empty());
        CHECK(curves == before);
    };
    SECTION("a plate event above the model") { reject({{2240,2400}}); }
    SECTION("overlapping events") { reject({{480,640}, {560,720}}); }
    SECTION("mismatched first layer") { params.back().first_object_layer_height = .2; reject(); }
    SECTION("mismatched first print layer") { params.back().first_print_layer_height = .2; reject(); }
    SECTION("out-of-budget curve") { params.back() = alignment_params(100000.); curves.back()[2] = 100000.; reject(); }
    SECTION("shrinkage compensation") { params.back().object_shrinkage_compensation_z = 1.01; reject(); }
    SECTION("decreasing curve") { curves.back() = {0,.16, .9,.08, .8,.16}; reject(); }
    SECTION("target beyond the generated last layer") {
        params = {alignment_params(.2)};
        curves = {{0,.16, .2,.16}};
        const auto before = curves;
        const auto plan = align_adaptive_profiles(params, {}, curves, {{160,240}});
        REQUIRE_FALSE(plan.error.empty());
        CHECK(curves == before);
    }
}

TEST_CASE("Protected layers displace soft surfaces but never override a lock", "[Slicing][LayerAlignment]")
{
    const auto p = alignment_params(.8);
    std::vector<std::vector<double>> curves{{0,.16, .16,.16, .16,.08, .8,.08}};
    const auto plan = align_adaptive_profiles({p}, {{400}, {410}, {480}}, curves, {{320,480}});
    REQUIRE(plan.error.empty());
    CHECK(plan.layers == std::vector<int>{160,240,320,480,560,640,720,800});
    CHECK(plan.deviation == std::vector<int>{-80,70,0});
    CHECK(plan.shared == std::vector<bool>{false,true,true});
    const auto before = curves;
    CHECK_FALSE(align_adaptive_profiles({p}, {{400,true}}, curves, {{320,480}}).error.empty());
    CHECK(curves == before);
}

TEST_CASE("A rounded tip can need one more layer after moving the last shelf", "[Slicing][LayerAlignment]")
{
    const auto p = alignment_params(.55);
    std::vector<std::vector<double>> curves{{0,.16, .55,.16}};
    const auto plan = align_adaptive_profiles({p}, {{420}}, curves);
    REQUIRE(plan.error.empty());
    CHECK(plan.layers.back() == 580);
    CHECK(plan.aligned.front() == 420);
    CHECK(generate_object_layers(p, curves.front(), false).size() == 2 * plan.layers.size());
}

// Profiles are flat lists of (z, layer height) pairs.
static void check_profile(const std::vector<coordf_t> &profile, const std::vector<coordf_t> &expected)
{
    REQUIRE(profile.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        INFO("entry " << i);
        CHECK_THAT(profile[i], Catch::Matchers::WithinAbs(expected[i], 1e-9));
    }
}

TEST_CASE("A layer height profile fitted to a lower object is cut at its top", "[Slicing]")
{
    // 0.2 mm up to 5 mm, thinning to 0.1 mm at 10 mm: halfway through the ramp, 7.5 mm, is 0.15 mm.
    const std::vector<coordf_t> profile = { 0., 0.2, 5., 0.2, 10., 0.1, 20., 0.1 };
    check_profile(layer_height_profile_fit_to_height(profile, 7.5), { 0., 0.2, 5., 0.2, 7.5, 0.15 });
}

TEST_CASE("A layer height profile fitted just above one of its entries does not run past it", "[Slicing]")
{
    // The entry at 9.99999 mm lies within EPSILON under the top, so the cut falls between it and the one
    // below and must take its layer height, not run on past it to below 0.1 mm.
    const std::vector<coordf_t> profile = { 0., 0.2, 9.9, 0.2, 9.99999, 0.1, 20., 0.1 };
    const std::vector<coordf_t> fitted  = layer_height_profile_fit_to_height(profile, 10.);
    REQUIRE(fitted.size() == 6);
    CHECK_THAT(fitted[4], Catch::Matchers::WithinAbs(10., 1e-12));
    CHECK(fitted[5] >= 0.1);
    CHECK(fitted[5] <= 0.2);
}

TEST_CASE("A layer height profile fitted to a taller object carries its last layer height up", "[Slicing]")
{
    const std::vector<coordf_t> profile = { 0., 0.2, 5., 0.2, 10., 0.1 };
    check_profile(layer_height_profile_fit_to_height(profile, 30.), { 0., 0.2, 5., 0.2, 10., 0.1, 30., 0.1 });
}

TEST_CASE("A layer height profile fitted to its own height is unchanged", "[Slicing]")
{
    const std::vector<coordf_t> profile = { 0., 0.2, 5., 0.2, 10., 0.1 };
    check_profile(layer_height_profile_fit_to_height(profile, 10.), profile);
}

TEST_CASE("Merged layer height profiles take the finest layer height up to the top of each object", "[Slicing]")
{
    // A 20 mm object at a constant 0.2 mm, and a 10 mm one thinning to 0.1 mm at 5 mm. The 0.3 mm
    // entry closing the lower profile is not a layer height the object asks for.
    const std::vector<coordf_t> tall   = { 0., 0.2, 10., 0.2, 20., 0.2 };
    const std::vector<coordf_t> lower  = { 0., 0.2, 5., 0.1, 10., 0.3 };
    const std::vector<coordf_t> merged = layer_height_profile_merge_finest({ tall, lower });

    REQUIRE(merged.size() >= 4);
    REQUIRE(merged.size() % 2 == 0);
    CHECK_THAT(merged[0], Catch::Matchers::WithinAbs(0., 1e-9));
    CHECK_THAT(merged[1], Catch::Matchers::WithinAbs(0.2, 1e-9));
    CHECK_THAT(merged[merged.size() - 2], Catch::Matchers::WithinAbs(20., 1e-9));
    for (size_t i = 2; i + 2 < merged.size(); i += 2) {
        INFO("entry at z = " << merged[i]);
        // One entry per layer: each starts where the layer before it ended.
        if (i + 4 < merged.size())
            CHECK_THAT(merged[i + 2], Catch::Matchers::WithinAbs(merged[i] + merged[i + 1], 1e-9));
        if (merged[i] < 5.)
            // Thinning with the lower object: 0.2 mm at the bed, 0.1 mm at 5 mm.
            CHECK_THAT(merged[i + 1], Catch::Matchers::WithinAbs(0.2 - 0.02 * merged[i], 1e-9));
        else if (merged[i] < 10.)
            CHECK_THAT(merged[i + 1], Catch::Matchers::WithinAbs(0.1, 1e-9));
        else {
            // Above the lower object the layers grow back to the 0.2 mm of the tall one, by no
            // more than the 0.04 mm the adaptive profile allows from one layer to the next.
            CHECK(merged[i + 1] <= 0.2 + 1e-9);
            CHECK(merged[i + 1] - merged[i - 1] <= 0.04 + 1e-9);
        }
        if (merged[i] > 11.)
            CHECK_THAT(merged[i + 1], Catch::Matchers::WithinAbs(0.2, 1e-9));
    }
}

TEST_CASE("The layer height texture is filled up to the top of an object whose last layer ends under it", "[Slicing]")
{
    // A 10 mm object with 0.15 mm layers: the last one ends at 9.9 mm, as generate_object_layers() leaves it
    // when one more layer would end too far above the top. The top face is drawn with the cells above 9.9 mm.
    SlicingParameters params;
    params.object_print_z_min = 0.;
    params.object_print_z_max = 10.;
    params.layer_height       = 0.2;
    params.min_layer_height   = 0.07;
    params.max_layer_height   = 0.28;
    std::vector<coordf_t> layers;
    for (int i = 0; i < 66; ++i) {
        layers.push_back(0.15 * i);
        layers.push_back(0.15 * (i + 1));
    }
    REQUIRE_THAT(layers.back(), Catch::Matchers::WithinAbs(9.9, 1e-9));

    // The buffer starts out black and transparent, as the texture of an object is made the first time.
    const int                  rows = 256;
    const int                  cols = 256;
    std::vector<unsigned char> data(size_t(rows) * size_t(cols) * 5, 0);
    const int                  ncells = generate_layer_height_texture(params, layers, data.data(), rows, cols, true);
    REQUIRE(ncells > 0);
    // Each cell, up to the last, is written: opaque.
    for (int cell = 0; cell < ncells; ++cell) {
        const int row = cell / (cols - 1);
        const int col = cell - row * (cols - 1);
        INFO("cell " << cell << " of " << ncells);
        CHECK(int(data[(size_t(row) * cols + col) * 4 + 3]) == 255);
    }
    // And so in the second level of detail, half as many cells in a texture half as wide.
    const unsigned char *data1  = data.data() + size_t(rows) * cols * 4;
    const int            cols1  = cols / 2;
    const int            ncells1 = ncells / 2;
    for (int cell = 0; cell < ncells1; ++cell) {
        const int row = cell / (cols1 - 1);
        const int col = cell - row * (cols1 - 1);
        INFO("second level cell " << cell << " of " << ncells1);
        CHECK(int(data1[(size_t(row) * cols1 + col) * 4 + 3]) == 255);
    }
}
