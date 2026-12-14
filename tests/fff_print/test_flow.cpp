#include <catch2/catch_all.hpp>

#include <cmath>
#include <initializer_list>
#include <numeric>
#include <sstream>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "test_helpers.hpp" // get access to init_print, etc

#include "libslic3r/Config.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

using namespace Slic3r;
using namespace Slic3r::Test;

static double extrusion_with_comment(const std::string &output, const DynamicPrintConfig &config, std::string_view comment)
{
    GCodeReader reader;
    reader.apply_config(config);
    double extrusion = 0.;
    reader.parse_buffer(output, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.extruding(self) && line.dist_XY(self) > 0 && line.comment().find(comment) != std::string_view::npos)
            extrusion += line.dist_E(self);
    });
    return extrusion;
}

TEST_CASE("Small perimeter flow follows the loop threshold and flow gate", "[Flow][Regression]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    const char *threshold = GENERATE("0", "1", "100");
    const bool gate = GENERATE(false, true);
    const char *scarf = GENERATE("none", "all");
    CAPTURE(wall_generator, threshold, gate, scarf);
    auto config = multifilament_config(1, {
        {"wall_generator", wall_generator}, {"wall_loops", "2"},
        {"sparse_infill_density", "0%"}, {"top_shell_layers", "0"}, {"bottom_shell_layers", "0"},
        {"layer_height", "0.2"}, {"initial_layer_print_height", "0.2"},
        {"brim_type", "no_brim"}, {"skirt_loops", "1"}, {"skirt_height", "1"},
        {"use_relative_e_distances", "1"}, {"gcode_comments", "1"}, {"enable_arc_fitting", "0"},
        {"seam_slope_type", scarf}, {"seam_slope_conditional", "0"}, {"seam_slope_inner_walls", "1"},
        {"small_perimeter_threshold", threshold}, {"small_perimeter_speed", "100%"},
        {"set_other_flow_ratios", gate ? "1" : "0"}, {"first_layer_flow_ratio", "1.1"},
        {"outer_wall_flow_ratio", "0.9"}, {"inner_wall_flow_ratio", "1.2"},
        {"filament_flow_ratio", "0.95"}, {"print_flow_ratio", "1.05"}
    });
    Print print;
    Model model;
    init_print({make_cube(4, 4, 0.6)}, print, model, config, nullptr, false);
    const std::string baseline = gcode(print);
    config.set_deserialize_strict("small_perimeter_flow_ratio", "0.8");
    print.apply(model, config);
    const std::string adjusted = gcode(print);

    // The 4 mm square loops exceed a 1 mm radius threshold, even when individual
    // paths or scarf segments are shorter. A zero threshold disables the adjustment.
    const double expected = gate && std::string_view(threshold) == "100" ? 0.8 : 1.;
    for (std::string_view role : {"perimeter", "skirt"}) {
        CAPTURE(role);
        const double before = extrusion_with_comment(baseline, config, role);
        REQUIRE(before > 0.);
        CHECK_THAT(extrusion_with_comment(adjusted, config, role) / before,
                   Catch::Matchers::WithinRel(role == "skirt" ? 1. : expected, 0.001));
    }
}

/// Test the expected behavior for auto-width,
/// spacing, etc
SCENARIO("Flow math for non-bridges", "[Flow]") {
    GIVEN("Nozzle Diameter of 0.4, a desired width of 1mm and layer height of 0.5") {
        ConfigOptionFloatOrPercent	width(1.0, false);
        float nozzle_diameter	= 0.4f;
        float layer_height		= 0.4f;

        // Spacing for non-bridges is has some overlap
        THEN("External perimeter flow has spacing fixed to 1.125 * nozzle_diameter") {
            auto flow = Flow::new_from_config_width(frExternalPerimeter, ConfigOptionFloatOrPercent(0, false), nozzle_diameter, layer_height);
            REQUIRE(flow.spacing() == Catch::Approx(1.125 * nozzle_diameter - layer_height * (1.0 - PI / 4.0)));
        }

        THEN("Internal perimeter flow has spacing fixed to 1.125 * nozzle_diameter") {
            auto flow = Flow::new_from_config_width(frPerimeter, ConfigOptionFloatOrPercent(0, false), nozzle_diameter, layer_height);
            REQUIRE(flow.spacing() == Catch::Approx(1.125 *nozzle_diameter - layer_height * (1.0 - PI / 4.0)));
        }
        THEN("Spacing for supplied width is 0.8927f") {
            auto flow = Flow::new_from_config_width(frExternalPerimeter, width, nozzle_diameter, layer_height);
            REQUIRE(flow.spacing() == Catch::Approx(width.value - layer_height * (1.0 - PI / 4.0)));
            flow = Flow::new_from_config_width(frPerimeter, width, nozzle_diameter, layer_height);
            REQUIRE(flow.spacing() == Catch::Approx(width.value - layer_height * (1.0 - PI / 4.0)));
        }
    }
    /// Check the min/max
    GIVEN("Nozzle Diameter of 0.25") {
        float nozzle_diameter	= 0.25f;
        float layer_height		= 0.5f;
        WHEN("layer height is set to 0.2") {
            layer_height = 0.15f;
            THEN("Max width is set.") {
                auto flow = Flow::new_from_config_width(frPerimeter, ConfigOptionFloatOrPercent(0, false), nozzle_diameter, layer_height);
                REQUIRE(flow.width() == Catch::Approx(1.125 * nozzle_diameter));
            }
        }
        WHEN("Layer height is set to 0.25") {
            layer_height = 0.25f;
            THEN("Min width is set.") {
                auto flow = Flow::new_from_config_width(frPerimeter, ConfigOptionFloatOrPercent(0, false), nozzle_diameter, layer_height);
                REQUIRE(flow.width() == Catch::Approx(1.125 * nozzle_diameter));
            }
        }
    }

#if 0
    /// Check for an edge case in the maths where the spacing could be 0; original
    /// math is 0.99. Slic3r issue #4654
    GIVEN("Input spacing of 0.414159 and a total width of 2") {
        double in_spacing = 0.414159;
        double total_width = 2.0;
        auto flow = Flow::new_from_spacing(1.0, 0.4, 0.3);
        WHEN("solid_spacing() is called") {
            double result = flow.solid_spacing(total_width, in_spacing);
            THEN("Yielded spacing is greater than 0") {
                REQUIRE(result > 0);
            }
        }
    }
#endif    

}

/// Spacing, width calculation for bridge extrusions
SCENARIO("Flow math for bridges", "[Flow]") {
    GIVEN("Nozzle Diameter of 0.4, a desired width of 1mm and layer height of 0.5") {
		float nozzle_diameter	= 0.4f;
		float bridge_flow		= 1.0f;
        WHEN("Flow role is frExternalPerimeter") {
            auto flow = Flow::bridging_flow(nozzle_diameter * sqrt(bridge_flow), nozzle_diameter);
            THEN("Bridge width is same as nozzle diameter") {
                REQUIRE(flow.width() == Catch::Approx(nozzle_diameter));
            }
            THEN("Bridge spacing is same as nozzle diameter + BRIDGE_EXTRA_SPACING") {
                REQUIRE(flow.spacing() == Catch::Approx(nozzle_diameter + BRIDGE_EXTRA_SPACING));
            }
        }
    }
}

TEST_CASE("A flow ratio scales the cross-section of a line", "[Flow][Regression]")
{
    // At 0.2 mm layers a 0.2 mm line can't get narrower, so a ratio below 1 turns it into a round strand.
    // A 0.3 mm line narrows instead, and a ratio above 1 grows the line.
    const auto [width, ratio] = GENERATE(table<float, double>({ { 0.2f, 0.95 }, { 0.2f, 0.5 }, { 0.3f, 0.95 }, { 0.2f, 1.2 } }));
    const Flow flow(width, 0.2f, 0.2f);

    CHECK_THAT(flow.with_flow_ratio(ratio).mm3_per_mm(), Catch::Matchers::WithinRel(ratio * flow.mm3_per_mm(), 1e-4));
}
