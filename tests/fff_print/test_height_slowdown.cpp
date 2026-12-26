#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <string>

#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/HeightSlowdown.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"
#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

TEST_CASE("Slow down by height ramps the limits linearly between the two heights", "[HeightSlowdown]")
{
    // Start at 10 mm with 200 mm/s and 10000 mm/s², end at 30 mm with 50 mm/s and 2000 mm/s².
    const auto limits = [](double z) { return height_slowdown_limits(z, 10., 30., 200., 50., 10000., 2000.); };

    CHECK_FALSE(limits(9.9).has_value());

    REQUIRE(limits(10.).has_value());
    CHECK_THAT(limits(10.)->speed, Catch::Matchers::WithinAbs(200., 1e-9));
    CHECK_THAT(limits(10.)->acceleration, Catch::Matchers::WithinAbs(10000., 1e-9));

    REQUIRE(limits(20.).has_value());
    CHECK_THAT(limits(20.)->speed, Catch::Matchers::WithinAbs(125., 1e-9));
    CHECK_THAT(limits(20.)->acceleration, Catch::Matchers::WithinAbs(6000., 1e-9));

    REQUIRE(limits(100.).has_value());
    CHECK_THAT(limits(100.)->speed, Catch::Matchers::WithinAbs(50., 1e-9));
    CHECK_THAT(limits(100.)->acceleration, Catch::Matchers::WithinAbs(2000., 1e-9));
}

TEST_CASE("Slow down by height limits nothing when the ending height is not above the starting height", "[HeightSlowdown]")
{
    CHECK_FALSE(height_slowdown_limits(50., 30., 30., 200., 50., 10000., 2000.).has_value());
    CHECK_FALSE(height_slowdown_limits(50., 40., 30., 200., 50., 10000., 2000.).has_value());
}

// A 20 mm cube at 0.25 mm layers (80 layers; a layer must stay thinner than the 0.42 mm lines) where every feature prints at 100 mm/s and 5000 mm/s²,
// and slow down by height, when enabled, ramps from 100 mm/s and 5000 mm/s² at 5 mm down to
// 20 mm/s and 1000 mm/s² at 15 mm.
static DynamicPrintConfig height_slowdown_config(bool enabled)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "gcode_flavor",                       "marlin2" },
        { "layer_height",                       0.25 },
        { "initial_layer_print_height",         0.25 },
        { "skirt_loops",                        0 },
        { "brim_type",                          "no_brim" },
        { "slow_down_layers",                   0 },
        { "slow_down_for_layer_cooling",        "0" },
        { "enable_overhang_speed",              "0" },
        { "filament_max_volumetric_speed",      "200" },
        { "initial_layer_speed",                "30" },
        { "initial_layer_infill_speed",         "30" },
        { "outer_wall_speed",                   "100" },
        { "inner_wall_speed",                   "100" },
        { "sparse_infill_speed",                "100" },
        { "internal_solid_infill_speed",        "100" },
        { "top_surface_speed",                  "100" },
        { "gap_infill_speed",                   "100" },
        { "travel_speed",                       "200" },
        { "default_acceleration",               "5000" },
        { "initial_layer_acceleration",         "5000" },
        { "outer_wall_acceleration",            "5000" },
        { "inner_wall_acceleration",            "5000" },
        { "top_surface_acceleration",           "5000" },
        { "travel_acceleration",                "5000" },
        // Marlin clamps the acceleration to the machine limits, which must not hide the 5000 mm/s².
        { "machine_max_acceleration_extruding", "20000,20000" },
        { "machine_max_acceleration_travel",    "20000,20000" },
        { "enable_height_slowdown",             enabled ? "1" : "0" },
        { "slowdown_start_height",              "5" },
        { "slowdown_end_height",                "15" },
        { "slowdown_start_speed",               "100" },
        { "slowdown_end_speed",                 "20" },
        { "slowdown_start_acc",                 "5000" },
        { "slowdown_end_acc",                   "1000" },
    });
    return config;
}

struct HeightSlowdownMaxima
{
    double feedrate_below_start{ 0. }; // mm/min, extrusions between the first layer and 5 mm
    double feedrate_middle{ 0. };      // mm/min, extrusions at 10 mm
    double feedrate_above_end{ 0. };   // mm/min, extrusions at and above 15 mm
    double print_acc_below_start{ 0. }; // mm/s², M204 P in effect for extrusions between the first layer and 5 mm
    double print_acc_above_end{ 0. };   // mm/s², M204 P in effect for extrusions at and above 15 mm
};

static HeightSlowdownMaxima height_slowdown_maxima(const std::string &gcode)
{
    HeightSlowdownMaxima maxima;
    GCodeReader reader;
    // The print acceleration in effect: M204 is emitted only when it changes, so attribute it to the
    // extrusions that follow rather than to the height where the command happens to sit.
    double print_acc = 0.;
    reader.parse_buffer(gcode, [&maxima, &print_acc](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.raw().rfind("M204 P", 0) == 0)
            print_acc = std::stod(line.raw().substr(6));
        if (! line.extruding(self) || line.dist_XY(self) <= EPSILON)
            return;
        const double z = self.z();
        const double f = line.new_F(self);
        if (z > 0.6 && z < 4.9) {
            maxima.feedrate_below_start  = std::max(maxima.feedrate_below_start, f);
            maxima.print_acc_below_start = std::max(maxima.print_acc_below_start, print_acc);
        } else if (z > 9.9 && z < 10.1)
            maxima.feedrate_middle = std::max(maxima.feedrate_middle, f);
        else if (z > 15. - EPSILON) {
            maxima.feedrate_above_end  = std::max(maxima.feedrate_above_end, f);
            maxima.print_acc_above_end = std::max(maxima.print_acc_above_end, print_acc);
        }
    });
    return maxima;
}

TEST_CASE("Slow down by height caps the print speed and acceleration above the starting height", "[HeightSlowdown]")
{
    const HeightSlowdownMaxima maxima = height_slowdown_maxima(slice({ cube(20) }, height_slowdown_config(true)));

    // Below 5 mm nothing is limited: the features print at 100 mm/s and 5000 mm/s².
    CHECK_THAT(maxima.feedrate_below_start, Catch::Matchers::WithinAbs(100. * 60., 1.));
    CHECK_THAT(maxima.print_acc_below_start, Catch::Matchers::WithinAbs(5000., 1.));
    // Halfway, at 10 mm, the limit is 60 mm/s.
    CHECK(maxima.feedrate_middle > 0.);
    CHECK(maxima.feedrate_middle <= 60. * 60. + 1.);
    // At and above 15 mm the limit is 20 mm/s and 1000 mm/s².
    CHECK(maxima.feedrate_above_end > 0.);
    CHECK(maxima.feedrate_above_end <= 20. * 60. + 1.);
    CHECK(maxima.print_acc_above_end > 0.);
    CHECK(maxima.print_acc_above_end <= 1000. + 1.);
}

TEST_CASE("Slow down by height changes nothing when it is disabled", "[HeightSlowdown]")
{
    const HeightSlowdownMaxima maxima = height_slowdown_maxima(slice({ cube(20) }, height_slowdown_config(false)));

    CHECK_THAT(maxima.feedrate_above_end, Catch::Matchers::WithinAbs(100. * 60., 1.));
    CHECK_THAT(maxima.print_acc_above_end, Catch::Matchers::WithinAbs(5000., 1.));
}

TEST_CASE("Slow down by height can be enabled for one object", "[HeightSlowdown]")
{
    const std::string gcode = slice_with_object_overrides({ cube(20) }, height_slowdown_config(false),
                                                          { { { "enable_height_slowdown", "1" } } });
    const HeightSlowdownMaxima maxima = height_slowdown_maxima(gcode);

    CHECK(maxima.feedrate_above_end > 0.);
    CHECK(maxima.feedrate_above_end <= 20. * 60. + 1.);
}
