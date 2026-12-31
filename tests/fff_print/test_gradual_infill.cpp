#include <catch2/catch_all.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#include "libslic3r/libslic3r.h"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"

#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

// Extruded length of sparse infill per layer index. This is what actually reaches the
// G-code, so it proves the density override is honoured by Fill.cpp and not merely recorded.
static std::vector<double> sparse_infill_length(const Print &print)
{
    const PrintObject *object = print.objects().front();
    std::vector<double> per_layer(object->layers().size(), 0.);
    for (size_t i = 0; i < object->layers().size(); ++ i)
        for (const LayerRegion *layerm : object->layers()[i]->regions())
            for (const ExtrusionEntity *entity : layerm->fills.flatten().entities)
                if (entity->role() == erInternalInfill)
                    per_layer[i] += unscale<double>(entity->length());
    return per_layer;
}

// Density overrides assigned by PrintObject::gradual_infill(), per layer index.
static std::vector<std::vector<float>> collect_overrides(const Print &print)
{
    const PrintObject *object = print.objects().front();
    std::vector<std::vector<float>> per_layer(object->layers().size());
    for (size_t i = 0; i < object->layers().size(); ++ i)
        for (const LayerRegion *layerm : object->layers()[i]->regions())
            for (const Surface &surface : layerm->fill_surfaces.surfaces)
                if (surface.density_override >= 0.f)
                    per_layer[i].emplace_back(surface.density_override);
    return per_layer;
}

} // namespace

SCENARIO("Gradual infill below top shells", "[GradualInfill]") {
    const double base = 0.10;

    GIVEN("A 20mm cube at 10% rectilinear infill") {
        WHEN("max_infill_bridge_length is 0 (feature off)") {
            Slic3r::Print print; Slic3r::Model model;
            init_print({cube(20)}, print, model, {
                { "sparse_infill_density",     10 },
                { "sparse_infill_pattern",     "rectilinear" },
                { "top_shell_layers",          3 },
                { "max_infill_bridge_length",  0 },
            });
            print.process();
            const auto overrides = collect_overrides(print);
            THEN("no fill surface carries a density override") {
                for (const auto &layer : overrides)
                    REQUIRE(layer.empty());
            }
        }

        WHEN("max_infill_bridge_length is 2mm") {
            Slic3r::Print print; Slic3r::Model model;
            init_print({cube(20)}, print, model, {
                { "sparse_infill_density",     10 },
                { "sparse_infill_pattern",     "rectilinear" },
                { "top_shell_layers",          3 },
                { "max_infill_bridge_length",  2 },
                { "sparse_infill_top_offset",  2 },
            });
            print.process();
            const auto overrides = collect_overrides(print);

            size_t densified_layers = 0, topmost = 0, bottommost = overrides.size();
            for (size_t i = 0; i < overrides.size(); ++ i)
                if (! overrides[i].empty()) {
                    ++ densified_layers;
                    topmost = std::max(topmost, i);
                    bottommost = std::min(bottommost, i);
                }

            THEN("some sparse infill is densified") {
                REQUIRE(densified_layers > 0);
            }
            AND_THEN("every density is a doubling of the configured one, so each added line "
                     "sits on the pattern the layer below already prints") {
                for (const auto &layer : overrides)
                    for (float density : layer) {
                        const double doublings = std::log2(double(density) / base);
                        REQUIRE(doublings >= 1.0 - EPSILON);
                        REQUIRE(std::abs(doublings - std::round(doublings)) < 1e-4);
                    }
            }
            AND_THEN("the densified layers sit under the top shell, not throughout the object") {
                REQUIRE(bottommost > overrides.size() / 2);
                REQUIRE(densified_layers < overrides.size() / 2);
            }
            AND_THEN("nothing is densified inside the top solid shell itself") {
                REQUIRE(topmost + 1 < overrides.size());
            }
            AND_THEN("the extra density reaches the G-code: the densified layers really do "
                     "extrude more sparse infill, and no other layer is touched") {
                Slic3r::Print baseline_print; Slic3r::Model baseline_model;
                init_print({cube(20)}, baseline_print, baseline_model, {
                    { "sparse_infill_density",     10 },
                    { "sparse_infill_pattern",     "rectilinear" },
                    { "top_shell_layers",          3 },
                    { "max_infill_bridge_length",  0 },
                });
                baseline_print.process();
                const std::vector<double> baseline = sparse_infill_length(baseline_print);
                const std::vector<double> densified = sparse_infill_length(print);
                REQUIRE(baseline.size() == densified.size());
                for (size_t i = 0; i < baseline.size(); ++ i) {
                    if (overrides[i].empty())
                        REQUIRE_THAT(densified[i], Catch::Matchers::WithinRel(baseline[i], 1e-9));
                    else
                        REQUIRE(densified[i] > baseline[i] * 1.5);
                }
            }
        }

        WHEN("the pattern is one whose lines do not nest when the density doubles") {
            Slic3r::Print print; Slic3r::Model model;
            init_print({cube(20)}, print, model, {
                { "sparse_infill_density",     10 },
                { "sparse_infill_pattern",     "concentric" },
                { "top_shell_layers",          3 },
                { "max_infill_bridge_length",  2 },
            });
            print.process();
            const auto overrides = collect_overrides(print);
            THEN("the feature leaves it alone") {
                for (const auto &layer : overrides)
                    REQUIRE(layer.empty());
            }
        }
    }
}

TEST_CASE("Gradual infill pattern support", "[GradualInfill]") {
    const AdaptiveInfillMode off = AdaptiveInfillMode::Disabled;
    // Layers that keep their angle would lay the added lines beside the ones below, not across them.
    CHECK(gradual_infill_spacing_factor(ipAlignedRectilinear, "", off) == 0.);
    CHECK(gradual_infill_spacing_factor(ipLine, "", off) == 0.);
    CHECK(gradual_infill_spacing_factor(ipRectilinear, "0", off) == 0.);
    CHECK(gradual_infill_spacing_factor(ipRectilinear, "", off) > 0.);
    CHECK(gradual_infill_spacing_factor(ipGrid, "0", off) > 0.);
    CHECK(gradual_infill_spacing_factor(ipGyroid, "", AdaptiveInfillMode::Lobes) == 0.);
    // The mode is left set on patterns which have no adaptive density.
    CHECK(gradual_infill_spacing_factor(ipGrid, "", AdaptiveInfillMode::Lobes) > 0.);
    // A density set by the template replaces the densified one.
    for (InfillPattern pattern : { ipRectilinear, ipGrid, ipTriangles, ipCubic, ipGyroid })
        for (const char *rotate_template : { "D5%", "0,90,d5%" }) {
            CAPTURE(int(pattern), rotate_template);
            CHECK(gradual_infill_spacing_factor(pattern, rotate_template, off) == 0.);
        }
}

TEST_CASE("Gradual infill leaves a rotation template with its own density alone", "[GradualInfill]") {
    Slic3r::Print print; Slic3r::Model model;
    init_print({cube(20)}, print, model, {
        { "sparse_infill_density",         10 },
        { "sparse_infill_pattern",         "grid" },
        { "sparse_infill_rotate_template", "D5%" },
        { "top_shell_layers",              3 },
        { "max_infill_bridge_length",      2 },
    });
    print.process();
    for (const auto &layer : collect_overrides(print))
        CHECK(layer.empty());
}

// The widest circle no extrusion of the layer reaches into, within its sparse infill area, must stay under the limit.
TEST_CASE("Gradual infill bounds the gap under the top shell in every supported pattern", "[GradualInfill]") {
    const ConfigOptionDef &def = *print_config_def.get("sparse_infill_pattern");
    int supported = 0;
    for (const std::string &name : def.enum_values) {
        const InfillPattern pattern = static_cast<InfillPattern>(def.enum_keys_map->at(name));
        if (gradual_infill_spacing_factor(pattern, "", AdaptiveInfillMode::Disabled) <= 0.)
            continue;
        ++ supported;
        CAPTURE(name);
        Slic3r::Print print; Slic3r::Model model;
        init_print({cube(20)}, print, model, {
            { "sparse_infill_density",    10 },
            { "sparse_infill_pattern",    name },
            { "top_shell_layers",         3 },
            { "max_infill_bridge_length", 2 },
        });
        print.process();
        const std::vector<double> lengths = sparse_infill_length(print);
        const auto last = std::find_if(lengths.rbegin(), lengths.rend(), [](double length) { return length > 0.; });
        REQUIRE(last != lengths.rend());
        const Layer &layer = *print.objects().front()->layers()[std::distance(last, lengths.rend()) - 1];
        Polygons area, covered;
        for (const LayerRegion *layerm : layer.regions()) {
            polygons_append(area, to_polygons(layerm->fill_expolygons));
            layerm->perimeters.polygons_covered_by_width(covered, 0.f);
            layerm->fills.polygons_covered_by_width(covered, 0.f);
        }
        REQUIRE(! area.empty());
        CHECK(offset_ex(diff_ex(area, covered), - float(scale_(2.1 / 2.))).empty());
    }
    CHECK(supported == 5);
}

TEST_CASE("Gradual infill leaves gyroid with adaptive density alone", "[GradualInfill]") {
    // Adaptive density raises the density only next to the surfaces, the interior keeps its own.
    Slic3r::Print print; Slic3r::Model model;
    init_print({cube(20)}, print, model, {
        { "sparse_infill_density",            10 },
        { "sparse_infill_pattern",            "gyroid" },
        { "adaptive_infill_mode",             "normal_z" },
        { "adaptive_infill_interior_density", 5 },
        { "top_shell_layers",                 3 },
        { "max_infill_bridge_length",         2 },
    });
    print.process();
    for (const auto &layer : collect_overrides(print))
        CHECK(layer.empty());
}

TEST_CASE("Gradual infill densifies gyroid at its real line spacing", "[GradualInfill]") {
    Slic3r::Print print; Slic3r::Model model;
    init_print({cube(20)}, print, model, {
        { "sparse_infill_density",    10 },
        { "sparse_infill_pattern",    "gyroid" },
        { "top_shell_layers",         3 },
        { "max_infill_bridge_length", 2 },
    });
    print.process();
    float densest = 0.f;
    for (const auto &layer : collect_overrides(print))
        for (float density : layer)
            densest = std::max(densest, density);
    CHECK(densest > 0.35f);
}
