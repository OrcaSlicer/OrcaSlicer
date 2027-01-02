#include <boost/filesystem/operations.hpp>
#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Extruder.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/libslic3r.h"
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "nlohmann/json.hpp"

#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/GCodeWriter.hpp"
#include "libslic3r/GCode.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/ModelArrange.hpp"
#include "libslic3r/calib.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>

#include "test_helpers.hpp"
#include <cmath>
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include <algorithm>
#include <limits>
#include "libslic3r/GCode/BeltKinematics.hpp"
#include "libslic3r/BeltTransform.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Arrange.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

TEST_CASE("Belt machine coordinates retain a non-45-degree slicing angle", "[GCodeWriter][belt]")
{
    PrintConfig config;
    config.belt_printer.value               = true;
    config.belt_slice_rotation.value        = BeltRotationAxis::X;
    config.belt_slice_rotation_angle.value  = 30.;
    config.gcode_remap_x.value              = RemapAxis::PosX;
    config.gcode_remap_y.value              = RemapAxis::PosZ;
    config.gcode_remap_z.value              = RemapAxis::PosY;

    GCodeWriter writer;
    install_belt_kinematics(writer, config);
    writer.set_axis_remap(int(config.gcode_remap_x.value),
                          int(config.gcode_remap_y.value),
                          int(config.gcode_remap_z.value));

    // Start with a point in the unrotated model frame, then feed the writer the
    // same rotated coordinate produced by the pre-slice mesh transform. The
    // back-transform must recover the model point before the axis swap and
    // machine-frame shear/scale are applied.
    const Vec3d model(4., 10., 3.);
    Transform3d forward = BeltTransformPipeline::build_forward_transform(config);
    const Vec3d machine = writer.kinematics().to_machine(forward * model);

    // The conventional X-tilt remap produces (x, z, y). At 30 degrees the
    // gantry coordinate is z/sin(30) and belt travel is y + z*cot(30).
    // The complementary tan/inv-cos formulas accidentally used by the unified
    // transform are indistinguishable at 45 degrees, but fail this case.
    REQUIRE_THAT(machine.x(), Catch::Matchers::WithinAbs(4., 1e-9));
    REQUIRE_THAT(machine.y(), Catch::Matchers::WithinAbs(3. / std::sin(Geometry::deg2rad(30.)), 1e-9));
    REQUIRE_THAT(machine.z(), Catch::Matchers::WithinAbs(10. + 3. / std::tan(Geometry::deg2rad(30.)), 1e-9));
}

// Arrange on a 500x500 bed, which keeps coordinates small while still covering large printers.
static void arrange_objects_on_test_bed(Model &model, const DynamicPrintConfig &config)
{
    const BoundingBox bed{Point::new_scale(0., 0.), Point::new_scale(500., 500.)};
    arrange_objects(model, bed, ArrangeParams{scaled(min_object_distance(config))});
}

SCENARIO("set_speed emits values with fixed-point output.", "[GCodeWriter]") {

    GIVEN("GCodeWriter instance") {
        GCodeWriter writer;
        WHEN("set_speed is called to set speed to 99999.123") {
            THEN("Output string is G1 F99999.123") {
                REQUIRE_THAT(writer.set_speed(99999.123), Catch::Matchers::Equals("G1 F99999.123\n"));
            }
        }
        WHEN("set_speed is called to set speed to 1") {
            THEN("Output string is G1 F1") {
                REQUIRE_THAT(writer.set_speed(1.0), Catch::Matchers::Equals("G1 F1\n"));
            }
        }
        WHEN("set_speed is called to set speed to 203.200022") {
            THEN("Output string is G1 F203.2") {
                REQUIRE_THAT(writer.set_speed(203.200022), Catch::Matchers::Equals("G1 F203.2\n"));
            }
        }
        WHEN("set_speed is called to set speed to 203.200522") {
            THEN("Output string is G1 F203.201") {
                REQUIRE_THAT(writer.set_speed(203.200522), Catch::Matchers::Equals("G1 F203.201\n"));
            }
        }
    }
}

TEST_CASE("High precision G-code keeps the requested flow of short circular extrusion moves", "[GCodeWriter][Regression]")
{
    const bool relative_e = GENERATE(false, true);
    CAPTURE(relative_e);

    PrintConfig config;
    config.gcode_flavor.value                   = gcfKlipper;
    config.high_precision_gcode.value           = true;
    config.use_relative_e_distances.value       = relative_e;
    config.single_extruder_multi_material.value = false;
    config.filament_diameter.values             = {1.75};
    config.filament_flow_ratio.values           = {1.0};
    config.filament_map.values                  = {1};

    GCodeWriter writer;
    writer.apply_print_config(config);
    writer.set_extruders({0});
    writer.set_extruder(0);

    // A thin layer makes the E increment small enough for export rounding to
    // distort the flow, even when the source segments form a regular polygon.
    constexpr int segment_count = 180;
    constexpr double radius = 4.89;
    constexpr double speed = 60.;
    const Flow flow(0.22f, 0.02f, 0.2f);
    const double filament_area = PI * std::pow(config.filament_diameter.get_at(0) / 2., 2);
    const double e_per_mm = flow.mm3_per_mm() / filament_area;
    const Vec2d center(66.035532, 54.9999352);
    Vec2d previous = center + Vec2d(radius, 0.);
    std::string gcode = writer.preamble();
    gcode += writer.travel_to_xyz(Vec3d(previous.x(), previous.y(), flow.height()));
    gcode += writer.set_speed(speed * MM_PER_MIN);
    double expected_e = 0.;
    for (int i = 1; i <= segment_count; ++i) {
        const double angle = 2. * PI * i / segment_count;
        const Vec2d point = center + radius * Vec2d(std::cos(angle), std::sin(angle));
        const double e = e_per_mm * (point - previous).norm();
        gcode += writer.extrude_to_xy(point, e);
        expected_e += e;
        previous = point;
    }

    const double expected_flow = flow.mm3_per_mm() * speed;
    double max_relative_error = 0.;
    double exported_e = 0.;
    std::size_t extrusion_count = 0;
    GCodeReader reader;
    reader.apply_config(writer.config);
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (!line.extruding(self) || line.dist_XY(self) <= 0.)
            return;
        const double e = line.dist_E(self);
        const double actual_flow = filament_area * e / line.dist_XY(self) * line.new_F(self) / MM_PER_MIN;
        max_relative_error = std::max(max_relative_error, std::abs(actual_flow / expected_flow - 1.));
        exported_e += e;
        ++extrusion_count;
    });

    CHECK(extrusion_count == segment_count);
    CHECK(max_relative_error < 0.004);
    CHECK_THAT(exported_e, Catch::Matchers::WithinRel(expected_e, 0.001));
}

TEST_CASE("G-code export uses the selected precision for linear and arc moves", "[GCodeWriter][Regression]")
{
    const bool high_precision = GENERATE(false, true);
    const bool relative_e = GENERATE(false, true);
    CAPTURE(high_precision, relative_e);

    PrintConfig config;
    CHECK_FALSE(config.high_precision_gcode.value);
    config.high_precision_gcode.value           = high_precision;
    config.gcode_flavor.value                   = gcfKlipper;
    config.use_relative_e_distances.value       = relative_e;
    config.single_extruder_multi_material.value = false;
    config.filament_diameter.values             = {1.75};
    config.filament_flow_ratio.values           = {1.0};
    config.filament_map.values                  = {1};

    GCodeWriter writer;
    writer.apply_print_config(config);
    writer.set_extruders({0});
    writer.set_extruder(0);
    writer.set_current_position_clear(true);

    std::string gcode = writer.travel_to_xyz(Vec3d(10.123456, 20.123456, 0.234567));
    gcode += writer.set_speed(1234.56789);
    gcode += writer.extrude_to_xy(Vec2d(10.654321, 20.654321), 0.00123456);
    gcode += writer.extrude_arc_to_xy(Vec2d(10.987654, 20.987654), Vec2d(0.123456, 0.654321), 0.00123456, true);
    // The Z difference survives rounding only at the higher coordinate precision.
    gcode += writer.extrude_to_xyz(Vec3d(11., 21., 0.23454), 0.00123456);

    std::vector<GCodeReader::GCodeLine> moves;
    GCodeReader reader;
    reader.apply_config(writer.config);
    reader.parse_buffer(gcode, [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (line.cmd_is("G1") || line.cmd_is("G3"))
            moves.push_back(line);
    });
    REQUIRE(moves.size() == 5);
    // The parsed doubles, unlike the float accessors, tell one more written decimal apart.
    constexpr double eps = 1e-9;
    CHECK_THAT(moves[0].precise_value(X), Catch::Matchers::WithinAbs(high_precision ? 10.1235 : 10.123, eps));
    CHECK_THAT(moves[0].precise_value(Y), Catch::Matchers::WithinAbs(high_precision ? 20.1235 : 20.123, eps));
    CHECK_THAT(moves[0].precise_value(Z), Catch::Matchers::WithinAbs(high_precision ? 0.2346 : 0.235, eps));
    CHECK_THAT(moves[1].precise_value(F), Catch::Matchers::WithinAbs(1234.568, eps));
    CHECK_THAT(moves[2].precise_value(X), Catch::Matchers::WithinAbs(high_precision ? 10.6543 : 10.654, eps));
    CHECK_THAT(moves[2].precise_value(E), Catch::Matchers::WithinAbs(high_precision ? 0.001235 : 0.00123, eps));
    CHECK(moves[3].cmd_is("G3"));
    CHECK_THAT(moves[3].precise_value(X), Catch::Matchers::WithinAbs(high_precision ? 10.9877 : 10.988, eps));
    CHECK_THAT(moves[3].precise_value(I), Catch::Matchers::WithinAbs(high_precision ? 0.1235 : 0.123, eps));
    CHECK_THAT(moves[3].precise_value(J), Catch::Matchers::WithinAbs(high_precision ? 0.6543 : 0.654, eps));
    // High precision carries the rounding of relative E into the next move: 0.00123456 was written as 0.001235,
    // so the arc writes 0.00123456 - 0.00000044, which rounds to 0.001234.
    const double expected_arc_e = relative_e ? (high_precision ? 0.001234 : 0.00123) : (high_precision ? 0.002469 : 0.00247);
    CHECK_THAT(moves[3].precise_value(E), Catch::Matchers::WithinAbs(expected_arc_e, eps));
    CHECK(moves[4].has_z() == high_precision);
    if (high_precision)
        CHECK_THAT(moves[4].precise_value(Z), Catch::Matchers::WithinAbs(0.2345, eps));
}

TEST_CASE("High precision G-code carries the rounding of relative extrusion into the next move", "[GCodeWriter][Regression]")
{
    const bool high_precision = GENERATE(false, true);
    CAPTURE(high_precision);

    PrintConfig config;
    config.high_precision_gcode.value           = high_precision;
    config.gcode_flavor.value                   = gcfKlipper;
    config.use_relative_e_distances.value       = true;
    config.single_extruder_multi_material.value = false;
    config.filament_diameter.values             = {1.75};
    config.filament_flow_ratio.values           = {1.0};
    config.filament_map.values                  = {1};

    GCodeWriter writer;
    writer.apply_print_config(config);
    writer.set_extruders({0});
    writer.set_extruder(0);

    // Rounded on its own, every move of 0.0003061 mm is written as 0.00031 at 5 decimals and as 0.000306 at 6,
    // which over- or under-extrudes all of them the same way.
    constexpr int    move_count = 100;
    constexpr double move_e     = 0.0003061;
    std::string gcode;
    for (int i = 1; i <= move_count; ++i)
        gcode += writer.extrude_to_xy(Vec2d(0.1 * i, 0.), move_e);

    std::vector<double> written_e;
    GCodeReader reader;
    reader.apply_config(writer.config);
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.extruding(self))
            written_e.push_back(line.precise_value(E));
    });
    REQUIRE(written_e.size() == size_t(move_count));

    if (high_precision) {
        // The written moves add up to the extruded length within half of the last decimal.
        double total = 0.;
        for (const double e : written_e)
            total += e;
        CHECK_THAT(total, Catch::Matchers::WithinAbs(move_count * move_e, 0.5e-6 + 1e-12));
    } else {
        // Without the option, each move is rounded on its own as before.
        for (const double e : written_e)
            CHECK_THAT(e, Catch::Matchers::WithinAbs(0.00031, 1e-12));
    }
}

TEST_CASE("Forced standard precision writes extrusions and XY travels as without high precision G-code", "[GCodeWriter][Regression]")
{
    const bool relative_e = GENERATE(false, true);
    CAPTURE(relative_e);

    PrintConfig config;
    config.high_precision_gcode.value           = true;
    config.gcode_flavor.value                   = gcfKlipper;
    config.use_relative_e_distances.value       = relative_e;
    config.single_extruder_multi_material.value = false;
    config.filament_diameter.values             = {1.75};
    config.filament_flow_ratio.values           = {1.0};
    config.filament_map.values                  = {1};

    GCodeWriter writer;
    writer.apply_print_config(config);
    writer.set_extruders({0});
    writer.set_extruder(0);
    writer.set_current_position_clear(true);

    REQUIRE(writer.high_precision());
    std::string gcode = writer.travel_to_xyz(Vec3d(10.123456, 20.123456, 0.234567));
    gcode += writer.extrude_to_xy(Vec2d(10.654321, 20.654321), 0.00123456);
    // As GCode::extrude_support() does for supports.
    CHECK_FALSE(writer.force_standard_precision(true));
    CHECK_FALSE(writer.high_precision());
    gcode += writer.travel_to_xy(Vec2d(10.7654321, 20.7654321));
    gcode += writer.extrude_arc_to_xy(Vec2d(10.987654, 20.987654), Vec2d(0.123456, 0.654321), 0.00123456, true);
    gcode += writer.travel_to_z(0.345678);
    CHECK(writer.force_standard_precision(false));
    CHECK(writer.high_precision());
    gcode += writer.extrude_to_xy(Vec2d(11.123456, 21.123456), 0.00123456);

    std::vector<GCodeReader::GCodeLine> moves;
    GCodeReader reader;
    reader.apply_config(writer.config);
    reader.parse_buffer(gcode, [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (line.cmd_is("G1") || line.cmd_is("G3"))
            moves.push_back(line);
    });
    REQUIRE(moves.size() == 6);
    constexpr double eps = 1e-9;
    CHECK_THAT(moves[1].precise_value(X), Catch::Matchers::WithinAbs(10.6543, eps));
    CHECK_THAT(moves[1].precise_value(E), Catch::Matchers::WithinAbs(0.001235, eps));
    CHECK_THAT(moves[2].precise_value(X), Catch::Matchers::WithinAbs(10.765, eps));
    CHECK_THAT(moves[2].precise_value(Y), Catch::Matchers::WithinAbs(20.765, eps));
    CHECK(moves[3].cmd_is("G3"));
    CHECK_THAT(moves[3].precise_value(X), Catch::Matchers::WithinAbs(10.988, eps));
    CHECK_THAT(moves[3].precise_value(I), Catch::Matchers::WithinAbs(0.123, eps));
    CHECK_THAT(moves[3].precise_value(J), Catch::Matchers::WithinAbs(0.654, eps));
    // Relative E is rounded on its own, without the carry.
    CHECK_THAT(moves[3].precise_value(E), Catch::Matchers::WithinAbs(relative_e ? 0.00123 : 0.00247, eps));
    // A travel that changes Z keeps high precision, as that Z also holds for the moves after it.
    CHECK_THAT(moves[4].precise_value(Z), Catch::Matchers::WithinAbs(0.3457, eps));
    // The first extrusion was written as 0.001235 and left -0.00000044 to carry. The arc kept it, so the next move
    // written with high precision writes 0.00123456 - 0.00000044 = 0.00123412 as 0.001234.
    CHECK_THAT(moves[5].precise_value(X), Catch::Matchers::WithinAbs(11.1235, eps));
    CHECK_THAT(moves[5].precise_value(E), Catch::Matchers::WithinAbs(relative_e ? 0.001234 : 0.003704, eps));
}

SCENARIO("z_hop lifts the nozzle when a lift is requested", "[GCodeWriter]") {
    GIVEN("A writer with the nozzle parked at Z = 10") {
        GCodeWriter writer;
        std::vector<unsigned int> extruder_ids { 0 };
        writer.set_extruders(extruder_ids);
        writer.set_extruder(0);
        writer.travel_to_z(10.0);

        WHEN("z_hop is 1 and an eager lift is requested") {
            writer.config.z_hop.values = { 1.0 };
            std::string gcode = writer.eager_lift(LiftType::NormalLift);
            THEN("a Z move up by z_hop is emitted") {
                REQUIRE_THAT(gcode, Catch::Matchers::ContainsSubstring("Z11"));
            }
        }
        WHEN("z_hop is 0") {
            writer.config.z_hop.values = { 0.0 };
            std::string gcode = writer.eager_lift(LiftType::NormalLift);
            THEN("no lift is emitted") {
                REQUIRE(gcode.empty());
            }
        }
    }
}

TEST_CASE("Extra length on restart is primed only after a retraction", "[GCodeWriter][Regression]")
{
    const bool shared_extruder = GENERATE(false, true);
    INFO("single_extruder_multi_material: " << shared_extruder);
    GCodeWriter writer;
    writer.config.single_extruder_multi_material.value = shared_extruder;
    writer.config.use_relative_e_distances.value       = true;
    writer.config.retract_restart_extra.values         = {2.};
    writer.config.retract_before_wipe.values           = {0.};
    writer.set_extruders(std::vector<unsigned int>{0});
    writer.set_extruder(0);

    SECTION("a zero retraction length retracts nothing, so nothing is primed") {
        writer.config.retraction_length.values = {0.};
        CHECK(writer.retract().empty());
        CHECK(writer.unretract().empty());
    }
    SECTION("a retraction a wipe already finished still primes the extra length") {
        writer.config.retraction_length.values = {0.8};
        // The wipe retracts the whole length, so the retraction after it has nothing left to retract.
        CHECK_FALSE(writer.retract(true, 0.8).empty());
        CHECK(writer.retract().empty());
        const std::string gcode = writer.unretract();
        const size_t      e     = gcode.find(" E");
        REQUIRE(e != std::string::npos);
        CHECK_THAT(std::stod(gcode.substr(e + 2)), Catch::Matchers::WithinAbs(0.8 + 2., 1e-6));
    }
    SECTION("a zero toolchange retraction length primes no toolchange extra length") {
        writer.config.retract_length_toolchange.values        = {0.};
        writer.config.retract_restart_extra_toolchange.values = {0.5};
        CHECK(writer.retract_for_toolchange().empty());
        CHECK(writer.unretract().empty());
    }
    SECTION("a zero-length retraction after a toolchange keeps the toolchange extra length") {
        writer.config.retraction_length.values                = {0.};
        writer.config.retract_length_toolchange.values        = {1.};
        writer.config.retract_restart_extra_toolchange.values = {0.5};
        CHECK_FALSE(writer.retract_for_toolchange().empty());
        CHECK(writer.retract().empty());
        const std::string gcode = writer.unretract();
        const size_t      e     = gcode.find(" E");
        REQUIRE(e != std::string::npos);
        CHECK_THAT(std::stod(gcode.substr(e + 2)), Catch::Matchers::WithinAbs(1. + 0.5, 1e-6));
    }
}

SCENARIO("Origin manipulation", "[GCodeWriter]") {
	Slic3r::GCode gcodegen;
	WHEN("set_origin to (10,0)") {
    	gcodegen.set_origin(Vec2d(10,0));
    	REQUIRE(gcodegen.origin() == Vec2d(10, 0));
    }
	WHEN("set_origin to (10,0) and translate by (5, 5)") {
		gcodegen.set_origin(Vec2d(10,0));
		gcodegen.set_origin(gcodegen.origin() + Vec2d(5, 5));
		THEN("origin returns reference to point") {
    		REQUIRE(gcodegen.origin() == Vec2d(15,5));
    	}
    }
}

TEST_CASE("A cached config slot is looked up again whenever its key changes", "[GCodeWriter]")
{
    GCode::ConfigIndexCache cache;
    int lookups = 0;
    auto slot = [&](int filament, size_t layer, size_t generation) {
        return cache.get(filament, layer, generation, [&] { ++lookups; return filament * 100 + int(layer) * 10 + int(generation); });
    };
    REQUIRE(slot(1, 2, 3) == 123);
    REQUIRE(slot(1, 2, 3) == 123);
    REQUIRE(lookups == 1);
    REQUIRE(slot(4, 2, 3) == 423);
    REQUIRE(slot(4, 5, 3) == 453);
    REQUIRE(slot(4, 5, 6) == 456);
    REQUIRE(lookups == 4);
}

// Verify that emit_machine_limits_to_gcode emits the correct max value across
// used extruders (regression for commit b4ee665: "Emit max value of machine
// limit among used extruders").
TEST_CASE("Machine envelope emits max limit among used extruders", "[GCodeWriter]")
{
    SECTION("Single extruder emits its configured values") {
        const std::string gcode = Slic3r::Test::slice({ cube(20) }, {
            { "emit_machine_limits_to_gcode", "1" },
            { "gcode_flavor",                "marlin2" },
            { "gcode_comments",              "1" },
            { "machine_start_gcode",         "" },
            { "layer_height",                "0.2" },
            { "initial_layer_print_height",  "0.2" },
            { "initial_layer_line_width",    "0" },
            { "z_hop",                       "0" },
            // stride-2 options: (normal, silent)
            { "machine_max_acceleration_x",           "500,600" },
            { "machine_max_acceleration_y",           "700,800" },
            { "machine_max_acceleration_z",           "100,200" },
            { "machine_max_acceleration_e",           "5000,6000" },
            { "machine_max_acceleration_extruding",   "1200,1300" },
            { "machine_max_acceleration_retracting",  "1400,1500" },
            { "machine_max_acceleration_travel",      "1600,1700" },
            // stride-2 options: (normal, silent)
            { "machine_max_speed_x",  "100,100" },
            { "machine_max_speed_y",  "110,110" },
            { "machine_max_speed_z",  "10,10" },
            { "machine_max_speed_e",  "50,50" },
            { "machine_max_jerk_x",   "8,8" },
            { "machine_max_jerk_y",   "9,9" },
            { "machine_max_jerk_z",   "0.4,0.4" },
            { "machine_max_jerk_e",   "5,5" },
            { "machine_max_junction_deviation", "0.02,0.03" },
        });

        THEN("M201 uses the normal acceleration values") {
            REQUIRE(gcode.find("M201 X500 Y700 Z100 E5000") != std::string::npos);
        }
        THEN("M203 uses the speed values") {
            REQUIRE(gcode.find("M203 X100 Y110 Z10 E50") != std::string::npos);
        }
        THEN("M204 (Marlin 2) uses extruding / retracting / travel") {
            REQUIRE(gcode.find("M204 P1200 R1400 T1600") != std::string::npos);
        }
        THEN("M205 uses the jerk values") {
            REQUIRE(gcode.find("M205 X8.00 Y9.00 Z0.40 E5.00") != std::string::npos);
        }
        THEN("M205 J uses the junction deviation") {
            REQUIRE(gcode.find("M205 J0.020") != std::string::npos);
        }
    }

    SECTION("Legacy Marlin flavor emits correct format") {
        const std::string gcode = Slic3r::Test::slice({ cube(20) }, {
            { "emit_machine_limits_to_gcode", "1" },
            { "gcode_flavor",                "marlin" },
            { "gcode_comments",              "1" },
            { "machine_start_gcode",         "" },
            { "layer_height",                "0.2" },
            { "initial_layer_print_height",  "0.2" },
            { "initial_layer_line_width",    "0" },
            { "z_hop",                       "0" },
            // All machine limits must be provided — defaults are empty vectors.
            { "machine_max_acceleration_x",           "500,600" },
            { "machine_max_acceleration_y",           "500,600" },
            { "machine_max_acceleration_z",           "500,600" },
            { "machine_max_acceleration_e",           "5000,6000" },
            { "machine_max_acceleration_extruding",   "1200,1300" },
            { "machine_max_acceleration_retracting",  "1400,1500" },
            { "machine_max_acceleration_travel",      "1600,1700" },
            { "machine_max_speed_x",  "100,100" },
            { "machine_max_speed_y",  "110,110" },
            { "machine_max_speed_z",  "10,10" },
            { "machine_max_speed_e",  "50,50" },
            { "machine_max_jerk_x",   "8,8" },
            { "machine_max_jerk_y",   "9,9" },
            { "machine_max_jerk_z",   "0.4,0.4" },
            { "machine_max_jerk_e",   "5,5" },
            { "machine_max_junction_deviation", "0.02,0.03" },
        });

        THEN("Legacy Marlin: M204 travel_acc = extruding_acc") {
            // gcfMarlinLegacy uses extruding acc for travel too
            REQUIRE(gcode.find("M204 P1200 R1400 T1200") != std::string::npos);
        }
        THEN("Legacy Marlin: M205 uses mm/sec format") {
            REQUIRE(gcode.find("M205 X8.00 Y9.00 Z0.40 E5.00") != std::string::npos);
        }
    }

    SECTION("Multi extruder - max of used extruders is emitted") {
        // Build config with 2 extruders that have *different* machine limits.
        // Extruder 1 has higher values; the emitted G-code must use the max.
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();

        // Print basics
        config.set_key_value("emit_machine_limits_to_gcode", new ConfigOptionBool(true));
        config.set_key_value("gcode_flavor",                 new ConfigOptionEnum<GCodeFlavor>(gcfMarlinFirmware));
        config.set_key_value("gcode_comments",               new ConfigOptionBool(true));
        config.set_key_value("machine_start_gcode",          new ConfigOptionString(""));
        config.set_key_value("layer_height",                 new ConfigOptionFloat(0.2));
        config.set_key_value("initial_layer_print_height",   new ConfigOptionFloat(0.2));
        config.set_key_value("initial_layer_line_width",     new ConfigOptionFloatOrPercent(0, false));
        config.set_key_value("z_hop",                        new ConfigOptionFloats({0}));
        // Print objects sequentially so each uses its own extruder without
        // wipe-tower / tool-change complexity.
        config.set_key_value("print_sequence",               new ConfigOptionEnum<PrintSequence>(PrintSequence::ByObject));

        // 2 extruders
        config.set_key_value("nozzle_diameter",          new ConfigOptionFloats({0.4, 0.4}));
        config.set_key_value("printer_extruder_id",      new ConfigOptionInts({1, 2}));
        config.set_key_value("printer_extruder_variant", new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive Standard"}));
        config.set_key_value("filament_diameter",        new ConfigOptionFloats({1.75, 1.75}));
        config.set_key_value("filament_colour",          new ConfigOptionStrings({"#FF0000", "#00FF00"}));
        config.set_key_value("filament_type",            new ConfigOptionStrings({"PLA", "PLA"}));
        // filament_map maps filament slot index (1-based) → logical extruder ID (1-based).
        // Default [1] maps everything to extruder 0. Need [1, 2] for two distinct extruders.
        // fmmManual prevents auto-computation from overwriting the explicit mapping.
        config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = fmmManual;
        config.set_key_value("filament_map",             new ConfigOptionInts({1, 2}));
        config.set_key_value("default_filament_colour",  new ConfigOptionStrings({"#FF0000", "#00FF00"}));
        config.set_key_value("nozzle_temperature",       new ConfigOptionInts({210, 210}));
        config.set_key_value("nozzle_temperature_range_low",  new ConfigOptionInts({190, 190}));
        config.set_key_value("nozzle_temperature_range_high", new ConfigOptionInts({240, 240}));
        // flush_volumes_matrix must be filament_count^2 * heads_count entries.
        // 2 filaments * 2 * 1 head = 4 entries (all zero — flush volumes not tested here).
        config.set_key_value("flush_multiplier",     new ConfigOptionFloats({1}));
        config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({0, 0, 0, 0}));

        // Machine limits: extruder 0 low, extruder 1 high
        // Stride-2 (normal, silent pairs): e0_n, e0_s, e1_n, e1_s
        config.set_key_value("machine_max_acceleration_x",          new ConfigOptionFloats({500, 0, 1000, 0}));
        config.set_key_value("machine_max_acceleration_y",          new ConfigOptionFloats({700, 0, 1100, 0}));
        config.set_key_value("machine_max_acceleration_z",          new ConfigOptionFloats({100, 0, 300, 0}));
        config.set_key_value("machine_max_acceleration_e",          new ConfigOptionFloats({5000, 0, 8000, 0}));
        config.set_key_value("machine_max_acceleration_extruding",  new ConfigOptionFloats({1200, 0, 2200, 0}));
        config.set_key_value("machine_max_acceleration_retracting", new ConfigOptionFloats({1400, 0, 2400, 0}));
        config.set_key_value("machine_max_acceleration_travel",     new ConfigOptionFloats({1600, 0, 2600, 0}));
        config.set_key_value("machine_max_speed_x",  new ConfigOptionFloats({100, 0, 200, 0}));
        config.set_key_value("machine_max_speed_y",  new ConfigOptionFloats({110, 0, 210, 0}));
        config.set_key_value("machine_max_speed_z",  new ConfigOptionFloats({10, 0, 30, 0}));
        config.set_key_value("machine_max_speed_e",  new ConfigOptionFloats({50, 0, 80, 0}));
        config.set_key_value("machine_max_jerk_x",   new ConfigOptionFloats({8, 0, 12, 0}));
        config.set_key_value("machine_max_jerk_y",   new ConfigOptionFloats({9, 0, 13, 0}));
        config.set_key_value("machine_max_jerk_z",   new ConfigOptionFloats({0.4, 0, 0.6, 0}));
        config.set_key_value("machine_max_jerk_e",   new ConfigOptionFloats({5, 0, 10, 0}));
        config.set_key_value("machine_max_junction_deviation", new ConfigOptionFloats({0.02, 0, 0.05, 0}));

        // Model: two objects assigned to different extruders
        Model model;
        auto* obj1 = model.add_object();
        obj1->add_volume(cube(20));
        obj1->add_instance();
        // obj1 uses default extruder=1 (0-based index 0)

        auto* obj2 = model.add_object();
        obj2->add_volume(cube(20));
        obj2->add_instance();
        obj2->config.set_key_value("extruder", new ConfigOptionInt(2)); // 0-based index 1

        Print print;
        arrange_objects_on_test_bed(model, config);
        for (auto* mo : model.objects) {
            mo->ensure_on_bed();
            print.auto_assign_extruders(mo);
        }

        print.apply(model, config);
        print.validate();
        print.set_status_silent();
        print.process();

        std::string gcode = Slic3r::Test::gcode(print);

        THEN("M201 contains max (extruder 1's) acceleration values") {
            REQUIRE(gcode.find("M201 X1000 Y1100 Z300 E8000") != std::string::npos);
        }
        THEN("M203 contains max speed values") {
            REQUIRE(gcode.find("M203 X200 Y210 Z30 E80") != std::string::npos);
        }
        THEN("M204 contains max extruding / retracting / travel") {
            REQUIRE(gcode.find("M204 P2200 R2400 T2600") != std::string::npos);
        }
        THEN("M205 contains max jerk values") {
            REQUIRE(gcode.find("M205 X12.00 Y13.00 Z0.60 E10.00") != std::string::npos);
        }
        THEN("M205 contains max m_max_junction_deviation ") {
            REQUIRE(gcode.find("M205 J0.050") != std::string::npos);
        }
    }
}

// Verify that the EXTRUDER_LIMIT macro (GCodeWriter.cpp) correctly:
//  1) Uses the active extruder's specific limit when filament() is known.
//  2) Falls back to the maximum of all extruder limits when filament() is nullptr.
//
// These two behaviours were introduced in:
//  - "Use per-extruder motion limit" (1ab34a7454)
//  - "Use max limit when current extruder is unknown" (b7240ab1c6)
TEST_CASE("EXTRUDER_LIMIT per-extruder clamping and max fallback", "[GCodeWriter]")
{
    // --- Build config with 2 extruders that have different machine limits ---
    // Extruder 0: low limits
    // Extruder 1: high limits
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();

    config.set_key_value("emit_machine_limits_to_gcode", new ConfigOptionBool(true));
    config.set_key_value("gcode_flavor",                 new ConfigOptionEnum<GCodeFlavor>(gcfMarlinFirmware));
    config.set_key_value("gcode_comments",               new ConfigOptionBool(true));
    config.set_key_value("machine_start_gcode",          new ConfigOptionString(""));
    config.set_key_value("layer_height",                 new ConfigOptionFloat(0.2));
    config.set_key_value("initial_layer_print_height",   new ConfigOptionFloat(0.2));
    config.set_key_value("initial_layer_line_width",     new ConfigOptionFloatOrPercent(0, false));
    config.set_key_value("z_hop",                        new ConfigOptionFloats({0}));
    config.set_key_value("print_sequence",               new ConfigOptionEnum<PrintSequence>(PrintSequence::ByObject));

    // 2 extruders, 2 filaments
    config.set_key_value("nozzle_diameter",          new ConfigOptionFloats({0.4, 0.4}));
    config.set_key_value("printer_extruder_id",      new ConfigOptionInts({1, 2}));
    config.set_key_value("printer_extruder_variant", new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive Standard"}));
    config.set_key_value("filament_diameter",        new ConfigOptionFloats({1.75, 1.75}));
    config.set_key_value("filament_colour",          new ConfigOptionStrings({"#FF0000", "#00FF00"}));
    config.set_key_value("filament_type",            new ConfigOptionStrings({"PLA", "PLA"}));
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = fmmManual;
    config.set_key_value("filament_map",             new ConfigOptionInts({1, 2}));
    config.set_key_value("default_filament_colour",  new ConfigOptionStrings({"#FF0000", "#00FF00"}));
    config.set_key_value("nozzle_temperature",       new ConfigOptionInts({210, 210}));
    config.set_key_value("nozzle_temperature_range_low",  new ConfigOptionInts({190, 190}));
    config.set_key_value("nozzle_temperature_range_high", new ConfigOptionInts({240, 240}));
    config.set_key_value("flush_multiplier",     new ConfigOptionFloats({1}));
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({0, 0, 0, 0}));

    // --- Machine limits (stride-2: e0_n, e0_s, e1_n, e1_s) ---
    // Extruder 0 has LOW limits, Extruder 1 has HIGH limits.
    config.set_key_value("machine_max_acceleration_x",          new ConfigOptionFloats({500, 0, 1000, 0}));
    config.set_key_value("machine_max_acceleration_y",          new ConfigOptionFloats({500, 0, 1000, 0}));
    config.set_key_value("machine_max_acceleration_z",          new ConfigOptionFloats({100, 0, 200, 0}));
    config.set_key_value("machine_max_acceleration_e",          new ConfigOptionFloats({5000, 0, 5000, 0}));
    config.set_key_value("machine_max_acceleration_extruding",  new ConfigOptionFloats({500, 0, 2000, 0}));
    config.set_key_value("machine_max_acceleration_retracting", new ConfigOptionFloats({600, 0, 2000, 0}));
    config.set_key_value("machine_max_acceleration_travel",     new ConfigOptionFloats({700, 0, 2500, 0}));
    config.set_key_value("machine_max_speed_x",  new ConfigOptionFloats({100, 0, 200, 0}));
    config.set_key_value("machine_max_speed_y",  new ConfigOptionFloats({110, 0, 210, 0}));
    config.set_key_value("machine_max_speed_z",  new ConfigOptionFloats({10, 0, 30, 0}));
    config.set_key_value("machine_max_speed_e",  new ConfigOptionFloats({50, 0, 80, 0}));
    config.set_key_value("machine_max_jerk_x",   new ConfigOptionFloats({5, 0, 15, 0}));
    config.set_key_value("machine_max_jerk_y",   new ConfigOptionFloats({6, 0, 16, 0}));
    config.set_key_value("machine_max_jerk_z",   new ConfigOptionFloats({0.4, 0, 0.8, 0}));
    config.set_key_value("machine_max_jerk_e",   new ConfigOptionFloats({3, 0, 8, 0}));
    config.set_key_value("machine_max_junction_deviation", new ConfigOptionFloats({0.02, 0, 0.08, 0}));

    // --- Print acceleration: 1500 mm/s² ---
    // Exceeds extruder 0's limit (500) → should be clamped to 500.
    // Does NOT exceed extruder 1's limit (2000) → passes through as 1500.
    config.set_key_value("default_acceleration",        new ConfigOptionFloats({1500, 1500}));
    config.set_key_value("outer_wall_acceleration",     new ConfigOptionFloats({1500, 1500}));
    config.set_key_value("inner_wall_acceleration",     new ConfigOptionFloats({1500, 1500}));
    config.set_key_value("top_surface_acceleration",    new ConfigOptionFloats({1500, 1500}));
    config.set_key_value("initial_layer_acceleration",  new ConfigOptionFloats({1500, 1500}));
    config.set_key_value("travel_acceleration",         new ConfigOptionFloats({1500, 1500}));

    // Model: two objects assigned to different extruders
    Model model;
    auto* obj1 = model.add_object();
    obj1->add_volume(cube(20));
    obj1->add_instance();

    auto* obj2 = model.add_object();
    obj2->add_volume(cube(20));
    obj2->add_instance();
    obj2->config.set_key_value("extruder", new ConfigOptionInt(2)); // 0-based index 1

    Print print;
    arrange_objects_on_test_bed(model, config);
    for (auto* mo : model.objects) {
        mo->ensure_on_bed();
        print.auto_assign_extruders(mo);
    }

    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();

    std::string gcode = Slic3r::Test::gcode(print);

    SECTION("Preamble: max limit among used extruders") {
        THEN("M201 uses max (extruder 1's) acceleration values") {
            REQUIRE(gcode.find("M201 X1000 Y1000 Z200 E5000") != std::string::npos);
        }
        THEN("M204 uses max extruding/retracting/travel") {
            REQUIRE(gcode.find("M204 P2000 R2000 T2500") != std::string::npos);
        }
        THEN("M205 uses max jerk values") {
            REQUIRE(gcode.find("M205 X15.00 Y16.00 Z0.80 E8.00") != std::string::npos);
        }
    }

    SECTION("Preamble: EXTRUDER_LIMIT falls back to max when no filament is active") {
        // set_junction_deviation() is called during preamble with no active filament.
        // EXTRUDER_LIMIT(m_max_junction_deviation) → filament() == nullptr → max of all (0.08).
        THEN("M205 J uses max junction deviation") {
            REQUIRE(gcode.find("M205 J0.080") != std::string::npos);
        }
    }

    SECTION("Print: extruder 0 acceleration clamped to its specific limit") {
        // Extruder 0 machine limit = 500. Print accel = 1500 > 500 → clamped to 500.
        THEN("M204 P500 appears (extruder 0 clamped)") {
            REQUIRE(gcode.find("M204 P500") != std::string::npos);
        }
        THEN("M204 T700 appears (extruder 0 travel clamped)") {
            REQUIRE(gcode.find("M204 T700") != std::string::npos);
        }
    }

    SECTION("Print: extruder 1 acceleration NOT clamped to extruder 0's limit") {
        // Extruder 1 machine limit = 2000. Print accel = 1500 < 2000 → not clamped.
        THEN("M204 P1500 appears (extruder 1 not clamped to 500)") {
            REQUIRE(gcode.find("M204 P1500") != std::string::npos);
        }
    }
}

TEST_CASE("Acceleration and velocity limit commands print their values in general notation", "[GCodeWriter]")
{
    enum class Command { Print, Travel, KlipperLimits };
    struct Case
    {
        GCodeFlavor              flavor;
        Command                  command;
        unsigned int             acceleration;
        double                   jerk;
        bool                     comments;
        std::vector<std::string> present;
        std::vector<std::string> absent;
    };
    // accel_to_decel_factor is 50%, so ACCEL_TO_DECEL is half the acceleration.
    const Case c = GENERATE(values<Case>({
        {gcfKlipper, Command::KlipperLimits, 2000000, 25. / 3., false,
         {"SET_VELOCITY_LIMIT ACCEL=2000000 ", "ACCEL_TO_DECEL=1e+06 ", "SQUARE_CORNER_VELOCITY=8.33333\n"}, {}},
        {gcfKlipper, Command::KlipperLimits, 12345, 0., false, {"ACCEL=12345 ", "ACCEL_TO_DECEL=6172.5 ", "MINIMUM_CRUISE_RATIO=0.5\n"}, {"SQUARE_CORNER_VELOCITY"}},
        {gcfKlipper, Command::KlipperLimits, 0, 0.25, true, {"SQUARE_CORNER_VELOCITY=0.25 ", "; adjust VELOCITY_LIMIT"}, {"ACCEL"}},
        {gcfKlipper, Command::Print, 3001, 0., true, {"ACCEL=3001 ", "ACCEL_TO_DECEL=1500.5 ", "; adjust ACCEL_TO_DECEL", "; adjust acceleration"}, {}},
        {gcfMarlinFirmware, Command::Print, 2500, 0., false, {"M204 P2500\n"}, {}},
        {gcfMarlinFirmware, Command::Travel, 7000, 0., false, {"M204 T7000\n"}, {}},
        {gcfRepRapFirmware, Command::Travel, 7000, 0., true, {"M204 T7000 ", "; adjust acceleration"}, {}},
        {gcfMarlinLegacy, Command::Print, 2500, 0., false, {"M204 S2500\n"}, {}},
        {gcfRepetier, Command::Print, 2500, 0., false, {"M201 X2500 Y2500\n"}, {}},
        {gcfRepetier, Command::Travel, 7000, 0., false, {"M202 X7000 Y7000\n"}, {}},
    }));

    struct CommentGuard
    {
        bool saved = GCodeWriter::full_gcode_comment;
        ~CommentGuard() { GCodeWriter::full_gcode_comment = saved; }
    } comment_guard;
    GCodeWriter::full_gcode_comment = c.comments;

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("gcode_flavor", new ConfigOptionEnum<GCodeFlavor>(c.flavor));
    config.set_key_value("accel_to_decel_enable", new ConfigOptionBool(true));
    config.set_key_value("accel_to_decel_factor", new ConfigOptionPercent(50));
    for (const char *limit : {"machine_max_acceleration_extruding", "machine_max_acceleration_travel", "machine_max_acceleration_x",
                              "machine_max_acceleration_y", "machine_max_jerk_x", "machine_max_jerk_y"}) {
        std::vector<double> &values = config.option<ConfigOptionFloats>(limit)->values;
        std::fill(values.begin(), values.end(), 0.);
    }
    PrintConfig print_config;
    print_config.apply(config, true);
    GCodeWriter writer;
    writer.apply_print_config(print_config);

    const std::string line = c.command == Command::Print         ? writer.set_print_acceleration(c.acceleration) :
                             c.command == Command::Travel        ? writer.set_travel_acceleration(c.acceleration) :
                                                                   writer.set_accel_and_jerk(c.acceleration, c.jerk);
    INFO(line);
    for (const std::string &token : c.present)
        CHECK_THAT(line, Catch::Matchers::ContainsSubstring(token));
    for (const std::string &token : c.absent)
        CHECK_THAT(line, !Catch::Matchers::ContainsSubstring(token));
}

SCENARIO("Extruder reads the injected config column", "[GCodeWriter][H2C]") {
    GIVEN("A writer whose per-variant arrays hold three columns for two filaments") {
        GCodeWriter writer;
        // Column layout after a migrating regroup: filament 0 -> column 0, filament 1 ->
        // columns 1 (its first variant) and 2 (its second variant).
        writer.config.retraction_length.values   = {0.8, 0.5, 1.2};
        writer.config.z_hop.values               = {0.4, 0.6, 0.9};
        writer.config.retraction_speed.values    = {30., 40., 50.};
        writer.config.filament_flow_ratio.values = {0.98, 1.0, 1.02};
        // Filament-indexed arrays keep one entry per filament.
        writer.config.filament_diameter.values   = {1.75, 1.75};
        writer.set_extruders({0, 1});
        writer.toolchange(1, 1);
        Extruder *fil = writer.filament();
        REQUIRE(fil != nullptr);
        REQUIRE(fil->id() == 1);
        const double crossection = 1.75 * 1.75 * 0.25 * PI;

        WHEN("no column has been injected") {
            THEN("the getters read the filament id's column") {
                REQUIRE(fil->config_index() == 1);
                REQUIRE_THAT(fil->retraction_length(), Catch::Matchers::WithinAbs(0.5, 1e-9));
                REQUIRE_THAT(fil->retract_lift(), Catch::Matchers::WithinAbs(0.6, 1e-9));
                REQUIRE(fil->retract_speed() == 40);
                REQUIRE_THAT(fil->e_per_mm3(), Catch::Matchers::WithinRel(1.0 / crossection, 1e-9));
            }
        }
        WHEN("the second variant column is injected") {
            fil->set_config_index(2);
            THEN("the getters follow the column and the flow cache is rescaled") {
                REQUIRE(fil->config_index() == 2);
                REQUIRE_THAT(fil->retraction_length(), Catch::Matchers::WithinAbs(1.2, 1e-9));
                REQUIRE_THAT(fil->retract_lift(), Catch::Matchers::WithinAbs(0.9, 1e-9));
                REQUIRE(fil->retract_speed() == 50);
                REQUIRE_THAT(fil->e_per_mm3(), Catch::Matchers::WithinRel(1.02 / crossection, 1e-9));
            }
            THEN("filament-indexed reads keep using the filament id") {
                REQUIRE_THAT(fil->filament_diameter(), Catch::Matchers::WithinAbs(1.75, 1e-9));
            }
        }
        WHEN("a negative index is injected") {
            fil->set_config_index(2);
            fil->set_config_index(-1);
            THEN("resolution resets to the filament id") {
                REQUIRE(fil->config_index() == 1);
                REQUIRE_THAT(fil->retraction_length(), Catch::Matchers::WithinAbs(0.5, 1e-9));
                REQUIRE_THAT(fil->e_per_mm3(), Catch::Matchers::WithinRel(1.0 / crossection, 1e-9));
            }
        }
    }
}

// Numeric argument of every line starting with `prefix`, in file order.
static std::vector<int> collect_line_args(const std::string &gcode, const std::string &prefix)
{
    std::vector<int> values;
    std::istringstream stream(gcode);
    std::string line;
    while (std::getline(stream, line))
        if (line.compare(0, prefix.size(), prefix) == 0)
            values.push_back(std::atoi(line.c_str() + int(prefix.size())));
    return values;
}

static int count_lines_with_prefix(const std::string &gcode, const std::string &prefix)
{
    return (int) collect_line_args(gcode, prefix).size();
}

// A toolchange ordinal sequence is healthy when it advances by exactly one per
// change block; a change-less prime-tower visit must not consume an ordinal.
static bool ordinals_consecutive(const std::vector<int> &values)
{
    for (size_t i = 1; i < values.size(); ++i)
        if (values[i] != values[i - 1] + 1)
            return false;
    return true;
}

SCENARIO("Toolchange emission and prefix per printer kind", "[GCodeWriter][H2C]") {
    GIVEN("A dual-extruder writer with two filaments") {
        GCodeWriter writer;
        writer.config.filament_diameter.values = {1.75, 1.75};
        writer.set_extruders({0, 1});

        WHEN("the printer is a BBL machine") {
            writer.set_is_bbl_machine(true);
            THEN("the toolchange prefix is the plain T command") {
                REQUIRE_THAT(writer.toolchange_prefix(), Catch::Matchers::Equals("T"));
            }
            THEN("toolchange emits a single M1020 with the nozzle id") {
                const std::string gcode = writer.toolchange(1, 0);
                REQUIRE_THAT(gcode, Catch::Matchers::ContainsSubstring("M1020 S1 H0"));
                REQUIRE_THAT(gcode, !Catch::Matchers::StartsWith("T1"));
            }
            THEN("the other filament and nozzle emit their own ids") {
                REQUIRE_THAT(writer.toolchange(0, 1), Catch::Matchers::ContainsSubstring("M1020 S0 H1"));
            }
            THEN("an unresolved nozzle keeps the literal -1 convention") {
                REQUIRE_THAT(writer.toolchange(1, -1), Catch::Matchers::ContainsSubstring("M1020 S1 H-1"));
            }
        }
        WHEN("the printer is a BBL machine with manual filament change") {
            writer.set_is_bbl_machine(true);
            writer.config.manual_filament_change.value = true;
            THEN("the manual tag wins over the M1020 form") {
                REQUIRE_THAT(writer.toolchange_prefix(), Catch::Matchers::StartsWith(";"));
                const std::string gcode = writer.toolchange(1, 0);
                REQUIRE_THAT(gcode, Catch::Matchers::ContainsSubstring(writer.toolchange_prefix() + "1"));
                REQUIRE_THAT(gcode, !Catch::Matchers::ContainsSubstring("M1020"));
            }
        }
        WHEN("the printer is not a BBL machine") {
            THEN("toolchange keeps the plain T command") {
                REQUIRE_THAT(writer.toolchange_prefix(), Catch::Matchers::Equals("T"));
                const std::string gcode = writer.toolchange(1, 0);
                REQUIRE_THAT(gcode, Catch::Matchers::StartsWith("T1"));
                REQUIRE_THAT(gcode, !Catch::Matchers::ContainsSubstring("M1020"));
            }
        }
    }
}

// Shared dual-extruder printer config for the toolchange-count scenarios below.
static DynamicPrintConfig dual_extruder_toolchange_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("gcode_flavor",               new ConfigOptionEnum<GCodeFlavor>(gcfMarlinFirmware));
    config.set_key_value("emit_machine_limits_to_gcode", new ConfigOptionBool(false));
    config.set_key_value("machine_start_gcode",        new ConfigOptionString(""));
    config.set_key_value("layer_height",               new ConfigOptionFloat(0.2));
    config.set_key_value("initial_layer_print_height", new ConfigOptionFloat(0.2));
    config.set_key_value("initial_layer_line_width",   new ConfigOptionFloatOrPercent(0, false));
    config.set_key_value("z_hop",                      new ConfigOptionFloats({0., 0.}));
    // The change block carries both a real toolchange command and the ordinal
    // placeholder the stock profiles feed to the firmware.
    config.set_key_value("change_filament_gcode",
                         new ConfigOptionString("T[next_filament_id]\nM620 O{toolchange_count + 1}\n"));

    // 2 extruders, one filament each (manual map so nothing regroups them).
    config.set_key_value("nozzle_diameter",          new ConfigOptionFloats({0.4, 0.4}));
    config.set_key_value("printer_extruder_id",      new ConfigOptionInts({1, 2}));
    config.set_key_value("printer_extruder_variant", new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive Standard"}));
    config.set_key_value("filament_diameter",        new ConfigOptionFloats({1.75, 1.75}));
    config.set_key_value("filament_colour",          new ConfigOptionStrings({"#FF0000", "#00FF00"}));
    config.set_key_value("default_filament_colour",  new ConfigOptionStrings({"#FF0000", "#00FF00"}));
    config.set_key_value("filament_type",            new ConfigOptionStrings({"PLA", "PLA"}));
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = fmmManual;
    config.set_key_value("filament_map",             new ConfigOptionInts({1, 2}));
    config.set_key_value("nozzle_temperature",       new ConfigOptionInts({210, 210}));
    config.set_key_value("nozzle_temperature_range_low",  new ConfigOptionInts({190, 190}));
    config.set_key_value("nozzle_temperature_range_high", new ConfigOptionInts({240, 240}));
    config.set_key_value("flush_multiplier",     new ConfigOptionFloats({1}));
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({0, 140, 140, 0}));
    // Inside the 200x200 test bed; the default y, 220, is not, and generation rejects that.
    config.set_key_value("wipe_tower_x",         new ConfigOptionFloats({50.}));
    config.set_key_value("wipe_tower_y",         new ConfigOptionFloats({50.}));
    return config;
}

SCENARIO("Change blocks carry consecutive toolchange ordinals without a duplicate command", "[GCodeWriter][H2C]") {
    GIVEN("Two sequentially printed objects on different extruders of a BBL machine") {
        DynamicPrintConfig config = dual_extruder_toolchange_config();
        config.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(PrintSequence::ByObject));

        Model model;
        auto *obj1 = model.add_object();
        obj1->add_volume(cube(20));
        obj1->add_instance();
        auto *obj2 = model.add_object();
        obj2->add_volume(cube(20));
        obj2->add_instance();
        obj2->config.set_key_value("extruder", new ConfigOptionInt(2));

        auto slice_to_gcode = [&]() {
            Print print;
            print.set_machine(Machine::from_bambu_flag(true));
            arrange_objects_on_test_bed(model, config);
            for (auto *mo : model.objects) {
                mo->ensure_on_bed();
                print.auto_assign_extruders(mo);
            }
            print.apply(model, config);
            print.validate();
            print.set_status_silent();
            print.process();
            return Slic3r::Test::gcode(print);
        };

        WHEN("the change block already changes the tool") {
            const std::string gcode = slice_to_gcode();
            const std::vector<int> ordinals = collect_line_args(gcode, "M620 O");
            THEN("each change block advances the ordinal by exactly one, without inflation") {
                REQUIRE(!ordinals.empty());
                REQUIRE(ordinals_consecutive(ordinals));
                REQUIRE(ordinals.front() <= 3);
            }
            THEN("the writer's own command is suppressed as a duplicate") {
                REQUIRE(count_lines_with_prefix(gcode, "M1020") == 0);
                REQUIRE(count_lines_with_prefix(gcode, "T1") >= 1);
            }
        }
        WHEN("the change block does not change the tool itself") {
            config.set_key_value("change_filament_gcode",
                                 new ConfigOptionString("M620 O{toolchange_count + 1}\n"));
            const std::string gcode = slice_to_gcode();
            const std::vector<int> ordinals = collect_line_args(gcode, "M620 O");
            THEN("the writer's toolchange survives and carries a nozzle id") {
                REQUIRE(count_lines_with_prefix(gcode, "M1020 S1 H") >= 1);
            }
            THEN("the ordinal sequence stays consecutive") {
                REQUIRE(!ordinals.empty());
                REQUIRE(ordinals_consecutive(ordinals));
                REQUIRE(ordinals.front() <= 3);
            }
        }
    }
}

SCENARIO("Prime-tower visits without a filament change do not advance the toolchange ordinal", "[GCodeWriter][H2C]") {
    GIVEN("A print whose only filament change happens far above the bed") {
        DynamicPrintConfig config = dual_extruder_toolchange_config();
        config.set_key_value("enable_prime_tower", new ConfigOptionBool(true));

        // Filament 2 is used only above z=6, so every tower layer below it is a
        // change-less visit — the exact geometry that used to inflate the ordinal.
        Model model;
        auto *obj = model.add_object();
        obj->add_volume(cube(10));
        obj->add_instance();
        DynamicPrintConfig range_config;
        range_config.set_key_value("extruder", new ConfigOptionInt(2));
        // Every layer range must carry a layer_height (see layer_height_profile_from_ranges).
        range_config.set_key_value("layer_height", new ConfigOptionFloat(0.2));
        obj->layer_config_ranges[{6.0, 10.0}].assign_config(std::move(range_config));

        Print print;
        print.set_machine(Machine::from_bambu_flag(true));
        arrange_objects_on_test_bed(model, config);
        for (auto *mo : model.objects) {
            mo->ensure_on_bed();
            print.auto_assign_extruders(mo);
        }
        print.apply(model, config);
        print.validate();
        print.set_status_silent();
        print.process();
        const std::string gcode = Slic3r::Test::gcode(print);

        WHEN("the print is exported") {
            const std::vector<int> ordinals = collect_line_args(gcode, "M620 O");
            THEN("the prime-tower toolchange path was exercised") {
                REQUIRE_THAT(gcode, Catch::Matchers::ContainsSubstring("CP TOOLCHANGE START"));
            }
            THEN("dozens of change-less tower layers consume no ordinal") {
                REQUIRE(!ordinals.empty());
                REQUIRE(ordinals_consecutive(ordinals));
                REQUIRE(ordinals.front() <= 3);
            }
            THEN("no duplicate toolchange command follows the change block") {
                REQUIRE(count_lines_with_prefix(gcode, "M1020") == 0);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Real-profile toolchange coverage, targeted. The all-vendors sweep in test_profile_slicing.cpp now
// slices a two-colour cube per printer, so it already expands every shipped change_filament_gcode with
// each printer's DEFAULT extruder variants (both the single-nozzle append_tcr and dual-nozzle set_extruder
// paths). What that sweep can't reach is a variant-conditional branch the defaults never select — H2D's
// change gcode has an `== "Direct Drive TPU High Flow"` block. This scenario forces that branch by handing
// the extruders distinct kits, so an unregistered placeholder inside it still throws "Variable does not
// exist" here instead of only in the field.
// ---------------------------------------------------------------------------

// Two 20mm cubes on separate extruders of a BBL machine, printed by object so exactly
// one real toolchange fires and drives the change_filament_gcode. Returns the g-code.
static std::string slice_two_object_bbl(DynamicPrintConfig &config)
{
    config.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(PrintSequence::ByObject));

    Model model;
    auto *obj1 = model.add_object();
    obj1->add_volume(cube(20));
    obj1->add_instance();
    auto *obj2 = model.add_object();
    obj2->add_volume(cube(20));
    obj2->add_instance();
    obj2->config.set_key_value("extruder", new ConfigOptionInt(2));

    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    arrange_objects_on_test_bed(model, config);
    for (auto *mo : model.objects) {
        mo->ensure_on_bed();
        print.auto_assign_extruders(mo);
    }
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();
    return Slic3r::Test::gcode(print);
}

// The real change_filament_gcode of a shipped "<printer> 0.4 nozzle" machine profile.
// The profile does not state it inline any more: it names the template carrying it in
// `include`, and the loader layers that template under the preset. Follow the same list
// - so a profile that stops naming one fails here instead of silently slicing G-code it
// no longer ships.
static std::string shipped_change_filament_gcode(const std::string &printer)
{
    const std::string machine_dir   = std::string(PROFILES_DIR) + "/BBL/machine/";
    const std::string machine_path  = machine_dir + "Bambu Lab " + printer + " 0.4 nozzle.json";
    const std::string template_name = "Bambu Lab " + printer + " 0.4 nozzle template change_filament_gcode";
    // PROFILES_DIR is an absolute path baked in at build time; a sparse test checkout
    // without resources/ leaves it missing. Skip rather than dereference a config that
    // never loaded.
    if (!boost::filesystem::exists(machine_path))
        SKIP("shipped profile not present in this checkout: " << machine_path);

    auto load = [](const std::string &file, std::map<std::string, std::string> &key_values) {
        DynamicPrintConfig        config;
        ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
        std::string               reason;
        // false: `inherits` and `include` stay out of the config and land in key_values,
        // for the loader to resolve - neither is a slicing setting.
        config.load_from_json(file, substitutions, false, key_values, reason);
        // Fail loudly on a malformed/renamed profile instead of null-dereferencing in opt_string.
        INFO("profile: " << file << (reason.empty() ? "" : ("  load reason: " + reason)));
        return config;
    };

    std::map<std::string, std::string> machine_values;
    load(machine_path, machine_values);
    REQUIRE(machine_values.count("include") == 1);
    const nlohmann::json includes = nlohmann::json::parse(machine_values["include"]);
    REQUIRE(std::find(includes.begin(), includes.end(), nlohmann::json(template_name)) != includes.end());

    std::map<std::string, std::string> template_values;
    const DynamicPrintConfig           config = load(machine_dir + template_name + ".json", template_values);
    REQUIRE(config.has("change_filament_gcode"));
    return config.opt_string("change_filament_gcode");
}

SCENARIO("Toolchange gcode resolves old/new_extruder_variant from printer_extruder_variant", "[GCodeWriter][H2C]")
{
    GIVEN("a BBL dual-extruder print whose change gcode reads the extruder-variant placeholders") {
        DynamicPrintConfig config = dual_extruder_toolchange_config();
        // A distinctive variant that can only reach the g-code through printer_extruder_variant.
        // Both entries carry it so the assertion is independent of which physical extruder the
        // emitted change routes through.
        config.set_key_value("printer_extruder_variant",
                             new ConfigOptionStrings({"Direct Drive TPU High Flow", "Direct Drive TPU High Flow"}));
        config.set_key_value("change_filament_gcode", new ConfigOptionString(
            "; VARIANT old={old_extruder_variant} new={new_extruder_variant}\nT[next_filament_id]\n"));

        WHEN("the print is sliced") {
            const std::string gcode = slice_two_object_bbl(config);
            THEN("both placeholders resolve to the printer_extruder_variant value") {
                // The resolved line is the proof: an unresolved token or a parser throw would
                // prevent this exact line from being emitted. (A negative "{token}" check is
                // unreliable — the g-code's trailing config dump echoes the raw template.)
                REQUIRE_THAT(gcode, Catch::Matchers::ContainsSubstring(
                    "; VARIANT old=Direct Drive TPU High Flow new=Direct Drive TPU High Flow"));
            }
        }
    }
}

SCENARIO("Global current-tool placeholders resolve in a context with no local injection", "[GCodeWriter][H2C]")
{
    GIVEN("a BBL dual-extruder print whose before_layer_change_gcode reads the current-tool placeholders") {
        DynamicPrintConfig config = dual_extruder_toolchange_config();
        // before_layer_change is one of the contexts that inject NO current_* into their local config
        // (unlike change_filament / machine_end / layer_change), so these placeholders can only resolve
        // through the GLOBAL parser vars published at each toolchange (and at the initial set_extruder).
        // Pre-fix current_filament_id / current_extruder_id / current_nozzle_id were undefined here and the
        // whole slice threw a PlaceholderParserError — the same failure mode X2D's layer_change hit.
        config.set_key_value("before_layer_change_gcode", new ConfigOptionString(
            "; GVAR fid={current_filament_id} eid={current_extruder_id} nid={current_nozzle_id}\n"));

        WHEN("the print is sliced (obj1 on filament 0, obj2 on filament 1)") {
            std::string gcode;
            REQUIRE_NOTHROW(gcode = slice_two_object_bbl(config));
            THEN("all three globals resolve to the CORRECT active-tool values on both sides of the change") {
                // Assert the FULL resolved marker, not just no-throw: obj1 prints on filament 0 (extruder 0,
                // nozzle 0) and obj2 on filament 1 (extruder 1, nozzle 1). Locking every field means a
                // stale or wrong global (e.g. obj2 still reading fid=0, or a mismatched extruder/nozzle id)
                // fails here — this is the value guard that replaces the old "throws on undefined" canary.
                // Only the emitted before_layer_change lines carry resolved values; the trailing config dump
                // keeps the raw "{current_filament_id}" template, so these are unambiguous.
                REQUIRE_THAT(gcode, Catch::Matchers::ContainsSubstring("; GVAR fid=0 eid=0 nid=0"));
                REQUIRE_THAT(gcode, Catch::Matchers::ContainsSubstring("; GVAR fid=1 eid=1 nid=1"));
            }
        }
    }
}

SCENARIO("Shipped dual-nozzle change_filament_gcode resolves during a real slice", "[GCodeWriter][H2C][Profiles]")
{
    const std::string printer = GENERATE(std::string("H2C"), std::string("H2D"), std::string("H2D Pro"), std::string("X2D"));

    GIVEN("the real " + printer + " change_filament_gcode driving a BBL dual-extruder slice") {
        DynamicPrintConfig config = dual_extruder_toolchange_config();
        config.set_key_value("change_filament_gcode", new ConfigOptionString(shipped_change_filament_gcode(printer)));
        // H2D's gcode branches on the extruder variant; give the extruders distinct kits so the
        // "Direct Drive TPU High Flow" branch is reachable.
        config.set_key_value("printer_extruder_variant",
                             new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive TPU High Flow"}));
        // Extruder-indexed machine rates the stock gcode divides by (default size 1); size to 2 extruders.
        config.set_key_value("hotend_cooling_rate", new ConfigOptionFloatsNullable({2.0, 2.0}));
        config.set_key_value("hotend_heating_rate", new ConfigOptionFloatsNullable({2.0, 2.0}));

        THEN("every placeholder resolves (no undefined-variable throw) and the change block runs") {
            std::string gcode;
            REQUIRE_NOTHROW(gcode = slice_two_object_bbl(config));
            // A resolved marker only the emitted change block produces (the trailing config
            // dump keeps the raw "{filament_type[...]}" template), so this confirms the real
            // change_filament_gcode was expanded, not merely echoed.
            REQUIRE_THAT(gcode, Catch::Matchers::ContainsSubstring("set_filament_type:PLA"));
        }
    }
}


SCENARIO("set_pressure_advance emits nothing for negative PA", "[GCodeWriter][PressureAdvance]") {
    GIVEN("A default GCodeWriter") {
        GCodeWriter writer;
        THEN("Negative PA returns empty regardless of firmware flavor") {
            writer.config.gcode_flavor.value = gcfKlipper;
            REQUIRE(writer.set_pressure_advance(-1.0).empty());
            writer.config.gcode_flavor.value = gcfRepRapFirmware;
            REQUIRE(writer.set_pressure_advance(-0.001).empty());
            writer.config.gcode_flavor.value = gcfMarlinFirmware;
            REQUIRE(writer.set_pressure_advance(-100.0).empty());
        }
    }
}

SCENARIO("set_pressure_advance emits Klipper form with optional EXTRUDER=extruder<N>", "[GCodeWriter][PressureAdvance]") {
    GIVEN("A Klipper-flavored GCodeWriter") {
        GCodeWriter writer;
        writer.config.gcode_flavor.value = gcfKlipper;

        WHEN("set_pressure_advance is called without a tool index") {
            std::string out = writer.set_pressure_advance(0.05);
            THEN("Output contains SET_PRESSURE_ADVANCE ADVANCE=0.05 with no EXTRUDER qualifier") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("SET_PRESSURE_ADVANCE"));
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("ADVANCE=0.05 ; Override"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring("EXTRUDER="));
            }
        }
        WHEN("set_pressure_advance is called with tool=0") {
            std::string out = writer.set_pressure_advance(0.04, 0);
            THEN("Output targets EXTRUDER=extruder (no trailing index)") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("EXTRUDER=extruder ;"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring("EXTRUDER=extruder0"));
            }
        }
        WHEN("set_pressure_advance is called with tool=3") {
            std::string out = writer.set_pressure_advance(0.06, 3);
            THEN("Output targets EXTRUDER=extruder3") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("EXTRUDER=extruder3"));
            }
        }
    }
}

SCENARIO("set_pressure_advance emits RepRapFirmware form with D<N>", "[GCodeWriter][PressureAdvance]") {
    GIVEN("An RRF-flavored GCodeWriter") {
        GCodeWriter writer;
        writer.config.gcode_flavor.value = gcfRepRapFirmware;

        WHEN("set_pressure_advance is called without a tool index") {
            std::string out = writer.set_pressure_advance(0.07);
            THEN("Output keeps the historical D0 rather than depending on the selected tool") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M572 D0 S0.07"));
            }
        }
        WHEN("set_pressure_advance is called with tool=0") {
            std::string out = writer.set_pressure_advance(0.08, 0);
            THEN("Output contains D0, same as the tool-less form") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M572 D0 S0.08"));
            }
        }
        WHEN("set_pressure_advance is called with tool=2") {
            std::string out = writer.set_pressure_advance(0.09, 2);
            THEN("Output contains D2") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M572 D2 S0.09"));
            }
        }
    }
}

SCENARIO("set_pressure_advance emits Marlin 2.x form with optional T<N>", "[GCodeWriter][PressureAdvance]") {
    GIVEN("A Marlin 2-flavored GCodeWriter") {
        GCodeWriter writer;
        writer.config.gcode_flavor.value = gcfMarlinFirmware;

        WHEN("set_pressure_advance is called without a tool index") {
            std::string out = writer.set_pressure_advance(0.10);
            THEN("Output is bare M900 K... with no T qualifier") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M900 K0.1; Override"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring(" T"));
            }
        }
        WHEN("set_pressure_advance is called with tool=0") {
            std::string out = writer.set_pressure_advance(0.11, 0);
            THEN("Output contains T0") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M900 K0.11 T0"));
            }
        }
        WHEN("set_pressure_advance is called with tool=1") {
            std::string out = writer.set_pressure_advance(0.12, 1);
            THEN("Output contains T1") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M900 K0.12 T1"));
            }
        }
    }
}

SCENARIO("set_pressure_advance emits Marlin Legacy form without tool qualifier even when tool index is supplied",
         "[GCodeWriter][PressureAdvance]") {
    GIVEN("A Marlin Legacy-flavored GCodeWriter") {
        GCodeWriter writer;
        writer.config.gcode_flavor.value = gcfMarlinLegacy;

        WHEN("set_pressure_advance is called without a tool index") {
            std::string out = writer.set_pressure_advance(0.05);
            THEN("Output is bare M900 K...") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M900 K0.05"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring(" T"));
            }
        }
        WHEN("set_pressure_advance is called with tool=2 (a hypothetical IMEX secondary)") {
            std::string out = writer.set_pressure_advance(0.06, 2);
            THEN("Output is still bare M900 — Marlin Legacy has no per-tool LA") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M900 K0.06"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring(" T2"));
            }
        }
    }
}

SCENARIO("set_temperature per-flavor command routing", "[GCodeWriter][Temperature]") {
    GIVEN("temperature=210, no tool index, no wait") {
        WHEN("flavor is Marlin 2") {
            std::string out = GCodeWriter::set_temperature(210, gcfMarlinFirmware, false, -1, std::string());
            THEN("output is M104 S210 with no tool qualifier") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M104 S210"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring(" T"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring("M109"));
            }
        }
        WHEN("flavor is RepRapFirmware") {
            std::string out = GCodeWriter::set_temperature(210, gcfRepRapFirmware, false, -1, std::string());
            THEN("output is G10 S210 (M104 is deprecated on RRF)") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("G10 S210"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring("M104"));
            }
        }
        WHEN("flavor is Mach3 or Machinekit") {
            std::string mach3      = GCodeWriter::set_temperature(210, gcfMach3,      false, -1, std::string());
            std::string machinekit = GCodeWriter::set_temperature(210, gcfMachinekit, false, -1, std::string());
            THEN("output uses P-prefix for the value instead of S") {
                REQUIRE_THAT(mach3,      Catch::Matchers::ContainsSubstring("M104 P210"));
                REQUIRE_THAT(machinekit, Catch::Matchers::ContainsSubstring("M104 P210"));
                REQUIRE_THAT(mach3,      !Catch::Matchers::ContainsSubstring("S210"));
            }
        }
    }
}

SCENARIO("set_temperature wait=true handling per firmware", "[GCodeWriter][Temperature]") {
    WHEN("flavor is Marlin 2 with wait") {
        std::string out = GCodeWriter::set_temperature(210, gcfMarlinFirmware, true, -1, std::string());
        THEN("output is M109 S210 (blocking wait)") {
            REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M109 S210"));
            REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring("M104"));
        }
    }
    WHEN("flavor is MakerWare or Sailfish with wait") {
        std::string mw = GCodeWriter::set_temperature(210, gcfMakerWare, true, -1, std::string());
        std::string sf = GCodeWriter::set_temperature(210, gcfSailfish,  true, -1, std::string());
        THEN("output is empty — these flavors don't support blocking waits") {
            REQUIRE(mw.empty());
            REQUIRE(sf.empty());
        }
    }
    WHEN("flavor is Teacup with wait") {
        std::string out = GCodeWriter::set_temperature(210, gcfTeacup, true, -1, std::string());
        THEN("output emits M104 + a separate M116 poll (Teacup doesn't support M109)") {
            REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M104 S210"));
            REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M116"));
            REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring("M109"));
        }
    }
    WHEN("flavor is RepRapFirmware with wait") {
        std::string out = GCodeWriter::set_temperature(210, gcfRepRapFirmware, true, -1, std::string());
        THEN("output emits G10 + M116 (same poll pattern as Teacup)") {
            REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("G10 S210"));
            REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M116"));
        }
    }
}

SCENARIO("set_temperature per-tool qualifier routing for IMEX secondary carriages",
         "[GCodeWriter][Temperature]") {
    // IMEX secondary tools never go through a tool-change, so layer-change temperature
    // for them is emitted via the tool-qualified static set_temperature overload.
    GIVEN("temperature=220, tool=2, no wait") {
        WHEN("flavor is Marlin 2") {
            std::string out = GCodeWriter::set_temperature(220, gcfMarlinFirmware, false, 2, std::string());
            THEN("output contains T2 qualifier") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M104 S220 T2"));
            }
        }
        WHEN("flavor is RepRapFirmware") {
            std::string out = GCodeWriter::set_temperature(220, gcfRepRapFirmware, false, 2, std::string());
            THEN("output uses P-prefix for tool (RRF convention), not T") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("G10 S220 P2"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring(" T2"));
            }
        }
        WHEN("flavor is Klipper") {
            std::string out = GCodeWriter::set_temperature(220, gcfKlipper, false, 1, std::string());
            THEN("output contains T1 qualifier (Klipper layer-change temperature uses T)") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M104 S220 T1"));
            }
        }
    }
}

SCENARIO("set_temperature instance overload forces tool=-1 on single-extruder writers",
         "[GCodeWriter][Temperature]") {
    // Guards against spuriously emitting `T0` on printers that only have one extruder.
    // The instance overload discards the tool argument when !multiple_extruders.
    GIVEN("A default GCodeWriter (multiple_extruders=false)") {
        GCodeWriter writer;
        writer.config.gcode_flavor.value = gcfMarlinFirmware;

        WHEN("set_temperature is called with tool=2") {
            std::string out = writer.set_temperature(210, false, 2);
            THEN("output has no T qualifier despite the caller passing tool=2") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M104 S210"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring(" T"));
            }
        }
    }
    GIVEN("A GCodeWriter with multiple_extruders=true (not SEMM)") {
        GCodeWriter writer;
        writer.config.gcode_flavor.value = gcfMarlinFirmware;
        writer.multiple_extruders = true;

        WHEN("set_temperature is called with tool=2") {
            std::string out = writer.set_temperature(210, false, 2);
            THEN("tool argument passes through — output contains T2") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M104 S210 T2"));
            }
        }
    }
}

SCENARIO("set_pressure_advance emits BBL M900 L1000 M10 regardless of tool index",
         "[GCodeWriter][PressureAdvance]") {
    GIVEN("A BBL-flagged GCodeWriter (the flag overrides firmware flavor routing)") {
        GCodeWriter writer;
        writer.set_is_bbl_machine(true);
        // Flavor intentionally set to something other than the BBL branch to prove the flag wins.
        writer.config.gcode_flavor.value = gcfMarlinFirmware;

        WHEN("set_pressure_advance is called without a tool index") {
            std::string out = writer.set_pressure_advance(0.05);
            THEN("Output is the BBL-specific M900 Kx L1000 M10 form") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M900 K0.05 L1000 M10"));
            }
        }
        WHEN("set_pressure_advance is called with a tool index") {
            std::string out = writer.set_pressure_advance(0.05, 2);
            THEN("BBL output is unchanged — no per-tool qualifier is emitted on BBL printers") {
                REQUIRE_THAT(out, Catch::Matchers::ContainsSubstring("M900 K0.05 L1000 M10"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring(" T2"));
                REQUIRE_THAT(out, !Catch::Matchers::ContainsSubstring("EXTRUDER="));
            }
        }
    }
}

TEST_CASE("Custom G-code motion limits are restored before generated moves", "[GCodeWriter]")
{
    const std::string gcode = Slic3r::Test::slice({ cube(20) }, {
        { "gcode_flavor",                "marlin" },
        { "gcode_comments",              "1" },
        { "machine_start_gcode",         "" },
        { "layer_change_gcode",          "M204 S5000\nm205 x5 y5\n" },
        { "layer_height",                "0.2" },
        { "initial_layer_print_height",  "0.2" },
        { "initial_layer_line_width",    "0" },
        { "z_hop",                       "0" },
        { "default_acceleration",        "6000" },
        { "initial_layer_acceleration",  "6000" },
        { "outer_wall_acceleration",     "6000" },
        { "inner_wall_acceleration",     "0" },
        { "default_jerk",                "8" },
        { "initial_layer_jerk",          "8" },
        { "outer_wall_jerk",             "8" },
        { "inner_wall_jerk",             "0" },
    });

    const size_t custom_gcode_pos = gcode.find("m205 x5 y5");
    REQUIRE(custom_gcode_pos != std::string::npos);
    REQUIRE(gcode.find("M204 S6000 ; adjust acceleration", custom_gcode_pos) != std::string::npos);
    REQUIRE(gcode.find("M205 X8 Y8 ; adjust jerk", custom_gcode_pos) != std::string::npos);
}

// Motion limits, one entry per parameter, such as "M204 S2000".
using Limits = std::vector<std::string>;

struct WrittenLimits
{
    Limits before_travel;    // before the first XY travel
    Limits before_extrusion; // after that travel, before the first extrusion
};

// Slices a cube with `code` on one layer and returns the motion limits that the slicer writes between that code and the
// next extrusion. It asks for acceleration 2000 and jerk 8 everywhere.
static WrittenLimits limits_written_after(const std::string &code, const std::string &flavor,
                                          std::initializer_list<ConfigBase::SetDeserializeItem> overrides = {},
                                          CustomGCode::Type type = CustomGCode::Custom)
{
    DynamicPrintConfig config = multifilament_config(1, {
        { "gcode_flavor",                       flavor },
        { "use_relative_e_distances",           "1" },
        { "layer_change_gcode",                 "G92 E0" },
        { "template_custom_gcode",              code },
        { "layer_height",                       "0.2" },
        { "initial_layer_print_height",         "0.2" },
        { "machine_max_acceleration_x",         "10000" },
        { "machine_max_acceleration_y",         "10000" },
        { "machine_max_acceleration_extruding", "10000" },
        { "machine_max_acceleration_travel",    "10000" },
        { "machine_max_jerk_x",                 "20" },
        { "machine_max_jerk_y",                 "20" },
        { "machine_max_junction_deviation",     "0" },
        { "accel_to_decel_enable",              "0" },
        { "default_acceleration",               "2000" },
        { "travel_acceleration",                "2000" },
        { "outer_wall_acceleration",            "2000" },
        { "inner_wall_acceleration",            "2000" },
        { "sparse_infill_acceleration",         "2000" },
        { "internal_solid_infill_acceleration", "2000" },
        { "default_jerk",                       "8" },
        { "travel_jerk",                        "8" },
        { "outer_wall_jerk",                    "8" },
        { "inner_wall_jerk",                    "8" },
        { "infill_jerk",                        "8" },
    });
    config.set_deserialize_strict(overrides);
    Print print;
    Model model;
    init_print({ cube(10) }, print, model, config);
    model.plates_custom_gcodes[model.curr_plate_index] = { CustomGCode::SingleExtruder, { { 1., type, 1, "", code } } };
    print.apply(model, config);
    const std::string gcode    = Slic3r::Test::gcode(print);
    const size_t      code_pos = gcode.find(code);
    REQUIRE(code_pos != std::string::npos);

    static const std::set<std::string_view> limit_commands{ "M201", "M202", "M204", "M205", "M207", "M566", "SET_VELOCITY_LIMIT" };
    WrittenLimits limits;
    bool          travelled = false;
    bool          extruded  = false;
    GCodeReader   reader;
    reader.parse_buffer(gcode.substr(code_pos + code.size()), [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.cmd_is("G1") && (line.has_x() || line.has_y())) {
            travelled |= !line.has_e();
            extruded = line.has_e() && line.e() > 0;
            if (extruded)
                self.quit_parsing();
        } else if (limit_commands.count(line.cmd()) > 0) {
            std::istringstream words(line.raw().substr(0, line.raw().find(';')));
            std::string        command;
            words >> command;
            for (std::string parameter; words >> parameter;)
                (travelled ? limits.before_extrusion : limits.before_travel).push_back(command + " " + parameter);
        }
    });
    REQUIRE(travelled);
    REQUIRE(extruded);
    return limits;
}

TEST_CASE("The slicer writes a limit again before the first move that needs it when a layer's custom G-code sets it", "[GCodeWriter][Regression]")
{
    const auto [flavor, code, travel, extrusion] = GENERATE(table<std::string, std::string, Limits, Limits>({
        // Travel and extrusion share these limits, so the travel restores them for both.
        { "klipper", "SET_VELOCITY_LIMIT ACCEL=9000 SQUARE_CORNER_VELOCITY=12",
          { "SET_VELOCITY_LIMIT ACCEL=2000", "SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=8" }, {} },
        { "klipper", "SET_VELOCITY_LIMIT ACCEL=9000 # SQUARE_CORNER_VELOCITY=12", { "SET_VELOCITY_LIMIT ACCEL=2000" }, {} },
        { "klipper", "SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=12 ; ACCEL=9000", { "SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=8" }, {} },
        { "marlin", "M204 S9000", { "M204 S2000" }, {} },
        { "marlin", "M205 X12 Y12", { "M205 X8", "M205 Y8" }, {} },
        { "marlin2", "M205 X12 Y12", { "M205 X8", "M205 Y8" }, {} },
        { "reprapfirmware", "M205 X12 Y12", { "M205 X8", "M205 Y8" }, {} },
        { "repetier", "M207 X12", { "M207 X8" }, {} },
        // These flavors have a separate travel acceleration.
        { "marlin2", "M204 P9000 T9000", { "M204 T2000" }, { "M204 P2000" } },
        { "reprapfirmware", "M204 P9000 T9000", { "M204 T2000" }, { "M204 P2000" } },
        { "repetier", "M201 X9000 Y9000\nM202 X9000 Y9000", { "M202 X2000", "M202 Y2000" }, { "M201 X2000", "M201 Y2000" } },
    }));
    CAPTURE(flavor, code);
    const WrittenLimits limits = limits_written_after(code, flavor);
    CHECK_THAT(limits.before_travel, Catch::Matchers::UnorderedEquals(travel));
    CHECK_THAT(limits.before_extrusion, Catch::Matchers::UnorderedEquals(extrusion));
}

TEST_CASE("Without travel limits, the slicer writes a limit again before the next extrusion", "[GCodeWriter][Regression]")
{
    const auto [flavor, code, extrusion] = GENERATE(table<std::string, std::string, Limits>({
        { "klipper", "SET_VELOCITY_LIMIT ACCEL=9000 SQUARE_CORNER_VELOCITY=12",
          { "SET_VELOCITY_LIMIT ACCEL=2000", "SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=8" } },
        { "marlin2", "M204 P9000 T9000\nM205 X12 Y12", { "M204 P2000", "M205 X8", "M205 Y8" } },
    }));
    CAPTURE(flavor);
    const WrittenLimits limits = limits_written_after(code, flavor, { { "travel_acceleration", "0" }, { "travel_jerk", "0" } });
    CHECK(limits.before_travel == Limits{});
    CHECK_THAT(limits.before_extrusion, Catch::Matchers::UnorderedEquals(extrusion));
}

TEST_CASE("The slicer does not write a limit again when custom G-code only mentions it", "[GCodeWriter][Regression]")
{
    const CustomGCode::Type type = GENERATE(CustomGCode::Custom, CustomGCode::Template);
    const std::string       code = GENERATE(as<std::string>{},
        "SET_VELOCITY_LIMIT MINIMUM_CRUISE_RATIO=0.25 # ACCEL=9000 SQUARE_CORNER_VELOCITY=12",
        "SET_VELOCITY_LIMIT MINIMUM_CRUISE_RATIO=0.25 ; ACCEL=9000 SQUARE_CORNER_VELOCITY=12",
        "M117 ACCEL=9000");
    CAPTURE(type, code);
    // With this option, writing the acceleration again would also replace the cruise ratio.
    const WrittenLimits limits = limits_written_after(code, "klipper", { { "accel_to_decel_enable", "1" } }, type);
    CHECK(limits.before_travel == Limits{});
    CHECK(limits.before_extrusion == Limits{});
}

TEST_CASE("A limit that the slicer does not control stays as custom G-code sets it", "[GCodeWriter][Regression]")
{
    const auto [control, other_limit] = GENERATE(table<std::string, std::string>({
        { "default_acceleration", "SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=8" },
        { "default_jerk",         "SET_VELOCITY_LIMIT ACCEL=2000" },
    }));
    CAPTURE(control);
    const WrittenLimits limits = limits_written_after("SET_VELOCITY_LIMIT ACCEL=9000 SQUARE_CORNER_VELOCITY=12", "klipper", { { control, 0 } });
    CHECK(limits.before_travel == Limits{ other_limit });
    CHECK(limits.before_extrusion == Limits{});
}

TEST_CASE("The pressure advance pattern leaves the handle's inner walls at their own acceleration", "[GCodeWriter][Calib][Regression]")
{
    const int  limit    = GENERATE(5000, 1000); // above and below the pattern's acceleration
    const bool relative = GENERATE(true, false);
    CAPTURE(limit, relative);
    const DynamicPrintConfig config = multifilament_config(1, {
        { "gcode_flavor",                       "klipper" },
        { "use_relative_e_distances",           relative },
        { "layer_change_gcode",                 relative ? "G92 E0" : "" },
        { "layer_height",                       "0.2" },
        { "initial_layer_print_height",         "0.2" },
        { "wall_loops",                         "3" },
        { "machine_max_acceleration_x",         limit },
        { "machine_max_acceleration_y",         limit },
        { "machine_max_acceleration_extruding", limit },
        { "default_acceleration",               "450" },
        { "initial_layer_acceleration",         "0" },
        { "outer_wall_acceleration",            "1500" },
        { "inner_wall_acceleration",            "0" },
        { "top_surface_acceleration",           "0" },
        { "travel_acceleration",                "0" },
    });
    Print print;
    Model model;
    init_print({ make_cube(5., 5., 0.8) }, print, model, config);
    const ModelObject          &handle = *model.objects.front();
    const Calib_Params          params = calib_default_params(CalibMode::Calib_PA_Pattern, config);
    CalibPressureAdvancePattern pattern(params, config, false, handle, Vec3d::Zero());
    CustomGCode::Info          &codes = model.plates_custom_gcodes[model.curr_plate_index];
    codes = pattern.generate_custom_gcodes(config, false, handle, Vec3d::Zero());
    print.apply(model, config);
    print.set_calib_params(params);

    std::string pattern_gcode;
    for (const CustomGCode::Item &item : codes.gcodes)
        pattern_gcode += item.extra;
    REQUIRE_THAT(pattern_gcode, Catch::Matchers::ContainsSubstring("SET_VELOCITY_LIMIT ACCEL=" + std::to_string(std::min(limit, 1500))));

    GCodeProcessorResult result;
    Slic3r::Test::gcode(print, &result);
    std::map<unsigned int, std::set<long>> accelerations; // of the inner walls, by layer
    for (const GCodeProcessorResult::MoveVertex &move : result.moves)
        if (move.type == EMoveType::Extrude && move.extrusion_role == erPerimeter)
            accelerations[move.layer_id].insert(std::lround(move.acceleration));
    REQUIRE(accelerations.size() == 4); // the handle's 0.8 mm at 0.2 mm per layer
    for (const auto &[layer, values] : accelerations) {
        CAPTURE(layer);
        CHECK(values == std::set<long>{ 450 });
    }
}

TEST_CASE("Klipper acceleration commands send accel_to_decel both as ACCEL_TO_DECEL and as the cruise ratio", "[GCodeWriter]")
{
    // Klipper 0.13 defines MINIMUM_CRUISE_RATIO = 1 - ACCEL_TO_DECEL / ACCEL; older releases read only the
    // first parameter and current ones only the second, so both have to describe the same limit.
    GCodeWriter writer;
    writer.config.gcode_flavor.value = gcfKlipper;
    writer.config.accel_to_decel_enable.value = true;
    // The writer appends "; adjust ..." comments by default; keep them out so the line ends at the ratio.
    struct CommentGuard
    {
        bool saved = GCodeWriter::full_gcode_comment;
        ~CommentGuard() { GCodeWriter::full_gcode_comment = saved; }
    } comment_guard;
    GCodeWriter::full_gcode_comment = false;

    SECTION("a 25% factor") {
        writer.config.accel_to_decel_factor.value = 25;
        REQUIRE_THAT(writer.set_print_acceleration(2000),
                     Catch::Matchers::StartsWith("SET_VELOCITY_LIMIT ACCEL=2000 ACCEL_TO_DECEL=500 MINIMUM_CRUISE_RATIO=0.75"));
        REQUIRE_THAT(writer.set_accel_and_jerk(3000, 0.0),
                     Catch::Matchers::StartsWith("SET_VELOCITY_LIMIT ACCEL=3000 ACCEL_TO_DECEL=750 MINIMUM_CRUISE_RATIO=0.75"));
    }
    SECTION("a 100% factor turns the cruise ratio off") {
        writer.config.accel_to_decel_factor.value = 100;
        REQUIRE_THAT(writer.set_print_acceleration(2000),
                     Catch::Matchers::StartsWith("SET_VELOCITY_LIMIT ACCEL=2000 ACCEL_TO_DECEL=2000 MINIMUM_CRUISE_RATIO=0\n"));
    }
    SECTION("neither is sent while the option is off") {
        writer.config.accel_to_decel_enable.value = false;
        const std::string line = writer.set_print_acceleration(2000);
        REQUIRE_THAT(line, Catch::Matchers::StartsWith("SET_VELOCITY_LIMIT ACCEL=2000"));
        REQUIRE_THAT(line, !Catch::Matchers::ContainsSubstring("ACCEL_TO_DECEL") && !Catch::Matchers::ContainsSubstring("MINIMUM_CRUISE_RATIO"));
    }
}

// Regression test for the belt-printer "illegal gantry move at print start" bug.
//
// On a belt printer the layer-change z-hop is deferred (lazy_lift) and consumed
// by the first travel_to_xyz, whose NormalLift branch lifts in place via
// _travel_to_z(). On a normal printer _travel_to_z emits a Z-only move, but in
// belt mode Z is coupled to Y/X, so _travel_to_z re-emits the current m_pos
// through the belt shear. At print start (and after custom gcode)
// is_current_position_clear() is false and m_pos.xy is still the uninitialised
// origin (0,0), which shears into machine (X=bed_max, Y=layer_z) — a move far up
// the gantry, e.g. "G1 X95 Y168.19 Z237.857". The fix guards that lift on
// is_current_position_clear(), mirroring the SlopeLift branch.
SCENARIO("Belt: the first travel does not lift through the uninitialised origin", "[GCodeWriter][belt]")
{
    GIVEN("A fresh belt-kinematics GCodeWriter configured for an X-tilt 45 degree belt") {
        // Machine-frame + slicer->world back-transform config (X tilt, 45 deg).
        PrintConfig belt_config;
        belt_config.belt_printer.value               = true;
        belt_config.belt_slice_rotation.value        = BeltRotationAxis::X;
        belt_config.belt_slice_rotation_angle.value  = 45.0;
        belt_config.belt_frame_tilt_decouple.value   = false;
        belt_config.belt_frame_tilt_angle.value      = 45.0;

        GCodeWriter writer;
        install_belt_kinematics(writer, belt_config);

        std::vector<unsigned int> extruder_ids { 0 };
        writer.set_extruders(extruder_ids);
        writer.set_extruder(0);
        // travel_speed became per-extruder (ConfigOptionFloatsNullable) upstream.
        writer.config.travel_speed.values       = { 100.0 };
        writer.config.z_hop.values              = { 0.4 };
        writer.config.retract_lift_above.values = { 0.0 };
        writer.config.retract_lift_below.values = { 0.0 };

        // A fresh writer has not established its planar position yet — this is the
        // precondition that made the origin leak into the first move.
        REQUIRE_FALSE(writer.is_current_position_clear());

        WHEN("a layer-change z-hop is pending and we travel to the first object point") {
            // Defer a z-hop, exactly as a retract on layer change leaves it.
            writer.lazy_lift(LiftType::NormalLift);

            // First object point in slicing coordinates: a near-belt point (y ~= -z)
            // so its transformed gantry Y is small (~1mm). The bogus origin lift, in
            // contrast, would shear to machine Y ~= nominal_z.
            const double nominal_z = 100.0;
            std::string gcode = writer.travel_to_xyz(Vec3d(10.0, -(nominal_z - 1.0), nominal_z));

            THEN("no emitted move flies up the gantry; machine Y stays near the part") {
                double max_y = std::numeric_limits<double>::lowest();
                GCodeReader reader;
                reader.parse_buffer(gcode, [&max_y](GCodeReader &, const GCodeReader::GCodeLine &line) {
                    if (line.cmd_is("G1") && line.has(Y))
                        max_y = std::max(max_y, double(line.y()));
                });
                // The destination shears to machine Y ~= 1mm. The old origin-lift bug
                // produced a separate move at machine Y ~= nominal_z (100mm), so any
                // Y well above the part means the origin leaked into a move.
                REQUIRE(max_y > 0.0);   // the destination move was emitted and parsed
                REQUIRE(max_y < 10.0);  // ... and nothing flew up the gantry
            }
        }
    }
}

// Regression test for the belt-printer "phantom extrusion line from Y=0" bug.
//
// GCodeProcessor::store_move_vertex pins a move's stored Z to the first-layer
// height while m_processing_start_custom_gcode is set (the start G-code "prepare"
// stage), because on a normal printer the toolhead Z there is not yet a real print
// height. On a belt printer that override is wrong: Z is written explicitly and the
// designed-view back-transform couples machine Z into the rendered model Y (the
// belt tilt mixes the height and belt-feed axes). Overriding it back-transforms the
// last prepare-stage move (the unretract right before the first extrusion) to
// model Y ~= 0, and libvgcode then draws a phantom extrusion segment from Y ~= 0 to
// the first real toolpath — rendered in the first extrusion role's color. The fix
// keeps the real Z for belt printers (gated on belt_tilt_angle). Here we assert the
// prepare-stage move keeps its real Z so it can no longer leak to Y ~= 0.
SCENARIO("Belt: start-gcode prepare-stage moves keep their real Z", "[GCode][belt]")
{
    // Belt printers are non-Bambu, so the G-code uses the "compatible" reserved
    // tags ("TYPE:" for the extrusion role) and the processor is set up the same way.
    GIVEN("A belt G-code whose start sequence travels to a high machine Z before the first extrusion") {
        // The leading "; belt_slice_rotation_angle = 45" header sets belt_tilt_angle
        // (parsed before the body), enabling the belt code path. ;TYPE:Custom before
        // any G1 turns on the prepare stage; ;TYPE:Outer wall turns it off, exactly
        // as a sliced belt print is laid out.
        const std::string gcode =
            "; belt_slice_rotation_angle = 45\n"
            "G90\n"
            "G21\n"
            "M83\n"
            ";TYPE:Custom\n"
            "G1 E-1.5 F2100\n"            // retract at the (0,0,0) origin
            "G1 X45 Y0.3 Z50 F12000\n"   // travel to the approach point (prepare stage)
            "G1 E1.5 F1800\n"            // unretract in place (prepare stage)
            ";TYPE:Outer wall\n"
            "G1 X46 Y0.3 Z50 E0.05\n";   // first extrusion, same Z as the approach

        GCodeProcessor processor;
        processor.set_machine(Machine::from_bambu_flag(false));
        processor.process_buffer(gcode);
        const GCodeProcessorResult& result = processor.get_result();

        THEN("the belt code path is active") {
            REQUIRE_THAT(result.belt_tilt_angle, Catch::Matchers::WithinAbs(45.0, 1e-4));
        }

        WHEN("locating the first extrusion and the move that precedes it") {
            size_t first_extrude = result.moves.size();
            for (size_t i = 0; i < result.moves.size(); ++i)
                if (result.moves[i].type == EMoveType::Extrude) { first_extrude = i; break; }

            THEN("an extrusion and a preceding move exist") {
                REQUIRE(first_extrude < result.moves.size());
                REQUIRE(first_extrude > 0);
            }

            THEN("the preceding prepare-stage move shares the extrusion's real Z (no leak to Y=0)") {
                const float extrude_z = result.moves[first_extrude].position.z();
                const float prev_z    = result.moves[first_extrude - 1].position.z();
                // The first extrusion is at the real Z=50; before the fix the
                // prepare-stage move's Z was pinned to the first-layer height
                // (0 here) instead, which back-transforms to model Y ~= 0 and
                // produces the phantom extrusion segment.
                REQUIRE_THAT(extrude_z, Catch::Matchers::WithinAbs(50.0, 1e-3));
                REQUIRE_THAT(prev_z,    Catch::Matchers::WithinAbs(50.0, 1e-3));
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Regression tests for the two latent bugs the MachineKinematics refactor
// preserved deliberately and the follow-up commit fixed.
// ---------------------------------------------------------------------------

// Bug 1. _travel_to_z() emits full XYZ whenever the mapping must emit every
// axis, and it builds that point from m_pos. While the position is unknown,
// m_pos.xy is the uninitialised origin, which a reverse remap maps to the far
// corner of the bed. Belt kinematics guarded this; a Cartesian writer with an
// axis remap did not, and would command a rapid across the whole bed.
static void configure_lift_writer(GCodeWriter &writer)
{
    std::vector<unsigned int> extruder_ids { 0 };
    writer.set_extruders(extruder_ids);
    writer.set_extruder(0);
    writer.config.travel_speed.values       = { 100.0 };
    writer.config.travel_speed_z.values     = { 100.0 };
    writer.config.z_hop.values              = { 0.4 };
    writer.config.retract_lift_above.values = { 0.0 };
    writer.config.retract_lift_below.values = { 0.0 };
}

// Largest X word in a chunk of emitted G-code, or lowest() if none.
static double max_emitted_x(const std::string &gcode)
{
    double max_x = std::numeric_limits<double>::lowest();
    GCodeReader reader;
    reader.parse_buffer(gcode, [&max_x](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (line.cmd_is("G1") && line.has(X))
            max_x = std::max(max_x, double(line.x()));
    });
    return max_x;
}

static size_t count_g1(const std::string &gcode)
{
    size_t n = 0;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&n](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (line.cmd_is("G1")) ++n;
    });
    return n;
}

SCENARIO("Axis remap: no lift is commanded through the uninitialised origin", "[GCodeWriter][remap]")
{
    // Reverse X: machine X = build_vol_max.x - logical X, so the uninitialised
    // origin maps to the far edge of the bed and is unmistakable in the output.
    const double bed_x = 250.0;

    GIVEN("a writer with a reverse-X remap and an unknown current position") {
        GCodeWriter writer;
        configure_lift_writer(writer);
        writer.set_axis_remap(6, 1, 2);
        writer.set_build_volume_max(Vec3d(bed_x, 250.0, 250.0));
        REQUIRE(writer.kinematics().must_emit_all_axes());
        REQUIRE_FALSE(writer.is_current_position_clear());

        WHEN("a z-hop is pending and we travel to the first point") {
            writer.lazy_lift(LiftType::NormalLift);
            const std::string gcode = writer.travel_to_xyz(Vec3d(10.0, 10.0, 5.0));

            THEN("nothing is commanded at the image of the origin") {
                // The destination maps to machine X = 250 - 10 = 240; the bogus
                // origin lift would have mapped to machine X = 250.
                REQUIRE(max_emitted_x(gcode) < bed_x - 1.0);
            }
            THEN("only the destination move is emitted") {
                REQUIRE(count_g1(gcode) == 1);
            }
        }
    }

    GIVEN("the same writer once its position is known") {
        GCodeWriter writer;
        configure_lift_writer(writer);
        writer.set_axis_remap(6, 1, 2);
        writer.set_build_volume_max(Vec3d(bed_x, 250.0, 250.0));
        writer.travel_to_xyz(Vec3d(20.0, 20.0, 5.0));
        REQUIRE(writer.is_current_position_clear());

        WHEN("a z-hop is pending and we travel again") {
            writer.lazy_lift(LiftType::NormalLift);
            const std::string gcode = writer.travel_to_xyz(Vec3d(30.0, 30.0, 5.0));

            THEN("the separate lift move is still emitted") {
                // Suppression must be pinned to the unknown position, not to the
                // presence of a remap.
                REQUIRE(count_g1(gcode) == 2);
            }
        }
    }

    GIVEN("an identity-mapping writer with an unknown position") {
        GCodeWriter writer;
        configure_lift_writer(writer);
        REQUIRE_FALSE(writer.kinematics().must_emit_all_axes());
        REQUIRE_FALSE(writer.is_current_position_clear());

        WHEN("a z-hop is pending and we travel to the first point") {
            writer.lazy_lift(LiftType::NormalLift);
            const std::string gcode = writer.travel_to_xyz(Vec3d(10.0, 10.0, 5.0));

            THEN("behaviour is unchanged: the lift is still emitted") {
                // Three moves, not two: with no remap and an unknown position the
                // destination is emitted as a separate XY move followed by its own
                // Z move, on top of the lift. That split is the pre-existing
                // identity-mapping path and must not change.
                REQUIRE(count_g1(gcode) == 3);
            }
        }
    }
}

SCENARIO("Axis remap: eager_lift does not lift, or record a lift, at an unknown position",
         "[GCodeWriter][remap]")
{
    GIVEN("a writer with a reverse-X remap and an unknown current position") {
        GCodeWriter writer;
        configure_lift_writer(writer);
        writer.set_axis_remap(6, 1, 2);
        writer.set_build_volume_max(Vec3d(250.0, 250.0, 250.0));
        REQUIRE_FALSE(writer.is_current_position_clear());

        WHEN("an eager lift is requested") {
            const std::string lift = writer.eager_lift(LiftType::NormalLift);

            THEN("no move is emitted") {
                REQUIRE(lift.empty());
            }
            THEN("no lift is recorded, so unlift does not descend from it") {
                // If m_lifted had been set while nothing was commanded, unlift()
                // would emit a descent from a height the machine never reached.
                REQUIRE(writer.unlift().empty());
            }
        }
    }

    GIVEN("an identity-mapping writer with an unknown position") {
        GCodeWriter writer;
        configure_lift_writer(writer);

        WHEN("an eager lift is requested") {
            const std::string lift = writer.eager_lift(LiftType::NormalLift);

            THEN("behaviour is unchanged: the lift is emitted and can be undone") {
                REQUIRE_FALSE(lift.empty());
                REQUIRE_FALSE(writer.unlift().empty());
            }
        }
    }
}

// Bug 2. extrude_arc_to_xy() emits G2/G3 with logical X/Y and I/J and never
// consulted the mapping. An arc is only representable when logical X and Y reach
// the machine unchanged -- which is a narrower question than "is the remap the
// identity", because a mapping that only touches Z leaves every emitted word alone.
SCENARIO("Arc support is decided by whether the mapping leaves X and Y alone", "[GCodeWriter][remap]")
{
    GIVEN("a Cartesian writer") {
        GCodeWriter writer;

        THEN("the identity mapping supports arcs") {
            REQUIRE(writer.kinematics().supports_arc_moves());
        }
        THEN("a Z-only negation still supports arcs") {
            // (+X, +Y, -Z): non-identity, but X, Y, I and J are all untouched.
            writer.set_axis_remap(0, 1, 5);
            REQUIRE(writer.kinematics().must_emit_all_axes());
            REQUIRE(writer.kinematics().supports_arc_moves());
        }
        THEN("a Z-only reversal still supports arcs") {
            writer.set_axis_remap(0, 1, 8);
            REQUIRE(writer.kinematics().supports_arc_moves());
        }
        THEN("swapping X and Y does not support arcs") {
            writer.set_axis_remap(1, 0, 2);
            REQUIRE_FALSE(writer.kinematics().supports_arc_moves());
        }
        THEN("the X-tilt style (x, z, y) remap does not support arcs") {
            writer.set_axis_remap(0, 2, 1);
            REQUIRE_FALSE(writer.kinematics().supports_arc_moves());
        }
    }

    GIVEN("a belt writer") {
        PrintConfig belt_config;
        belt_config.belt_printer.value              = true;
        belt_config.belt_slice_rotation.value       = BeltRotationAxis::X;
        belt_config.belt_slice_rotation_angle.value = 45.0;

        GCodeWriter writer;
        install_belt_kinematics(writer, belt_config);

        THEN("arcs are never supported, because the frame shears") {
            REQUIRE_FALSE(writer.kinematics().supports_arc_moves());
        }
    }
}

SCENARIO("An unrepresentable arc degrades to its chord rather than emitting a wrong G2/G3",
         "[GCodeWriter][remap]")
{
    auto emitted_commands = [](const std::string &gcode) {
        std::vector<std::string> cmds;
        GCodeReader reader;
        reader.parse_buffer(gcode, [&cmds](GCodeReader &, const GCodeReader::GCodeLine &line) {
            if (! line.cmd().empty()) cmds.emplace_back(line.cmd());
        });
        return cmds;
    };

    GIVEN("an identity-mapping writer") {
        GCodeWriter writer;
        configure_lift_writer(writer);

        WHEN("an arc is extruded") {
            const std::string gcode = writer.extrude_arc_to_xy(
                Vec2d(10.0, 0.0), Vec2d(5.0, 0.0), 0.0, /*is_ccw=*/true, "", /*force_no_extrusion=*/true);

            THEN("it is still a G3") {
                const auto cmds = emitted_commands(gcode);
                REQUIRE(cmds.size() == 1);
                REQUIRE(cmds.front() == "G3");
            }
        }
    }

    GIVEN("a writer whose mapping swaps X and Y") {
        GCodeWriter writer;
        configure_lift_writer(writer);
        writer.set_axis_remap(1, 0, 2);

        WHEN("an arc is extruded") {
            const std::string gcode = writer.extrude_arc_to_xy(
                Vec2d(10.0, 0.0), Vec2d(5.0, 0.0), 0.0, /*is_ccw=*/true, "", /*force_no_extrusion=*/true);

            THEN("no arc is emitted; it is approximated with linear moves") {
                const auto cmds = emitted_commands(gcode);
                REQUIRE(! cmds.empty());
                for (const auto &c : cmds)
                    REQUIRE(c == "G1");
            }
        }
    }

    // The first version of this test used dE = 0 with force_no_extrusion, which
    // hid a real bug: the capability check sat AFTER filament()->extrude(dE), so
    // the fallback into extrude_to_xy() advanced E twice. Extrusion accounting has
    // to be asserted with a positive dE.
    GIVEN("a writer whose mapping cannot express arcs, extruding a real amount") {
        GCodeWriter writer;
        configure_lift_writer(writer);
        writer.set_axis_remap(1, 0, 2);
        const double dE = 1.5;
        // used_filament() accumulates across moves; E() is reset per line in
        // relative-E mode, so it would only show the last segment.
        const double used_before = writer.filament()->used_filament();

        WHEN("an arc carrying that extrusion is emitted") {
            const std::string gcode = writer.extrude_arc_to_xy(
                Vec2d(10.0, 0.0), Vec2d(5.0, 0.0), dE, /*is_ccw=*/true, "", /*force_no_extrusion=*/false);

            THEN("exactly dE is accounted for, not twice dE") {
                REQUIRE_THAT(writer.filament()->used_filament() - used_before,
                             Catch::Matchers::WithinAbs(dE, 1e-6));
            }
            THEN("no G2/G3 survives") {
                REQUIRE(gcode.find("G2") == std::string::npos);
                REQUIRE(gcode.find("G3") == std::string::npos);
            }
        }
    }

    GIVEN("a writer whose mapping CAN express arcs, extruding a real amount") {
        GCodeWriter writer;
        configure_lift_writer(writer);
        const double dE = 1.5;
        // used_filament() accumulates across moves; E() is reset per line in
        // relative-E mode, so it would only show the last segment.
        const double used_before = writer.filament()->used_filament();

        WHEN("an arc carrying that extrusion is emitted") {
            const std::string gcode = writer.extrude_arc_to_xy(
                Vec2d(10.0, 0.0), Vec2d(5.0, 0.0), dE, /*is_ccw=*/true, "", /*force_no_extrusion=*/false);

            THEN("it is still a single arc and accounts for dE once") {
                REQUIRE(emitted_commands(gcode).size() == 1);
                REQUIRE_THAT(writer.filament()->used_filament() - used_before,
                             Catch::Matchers::WithinAbs(dE, 1e-6));
            }
        }
    }
}

TEST_CASE("Percent accelerations resolve against the option they are a percentage of", "[GCodeWriter]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "gcode_flavor",                       "marlin" },
        { "machine_max_acceleration_extruding", "20000,20000" },
        { "default_acceleration",               "4000" },
        { "initial_layer_acceleration",         "0" },
        { "outer_wall_acceleration",            "3000" },
        { "bridge_acceleration",                "50%" },
        { "sparse_infill_acceleration",         "25%" },
        { "internal_solid_infill_acceleration", "60%" },
        { "sparse_infill_density",              "20%" },
    });
    // get_abs_value_at() resolves each percentage through the ratio_over in the config definitions.
    const std::map<std::string, int> expected = {
        { "Bridge",                int(config.get_abs_value_at("bridge_acceleration", 0)) },
        { "Sparse infill",         int(config.get_abs_value_at("sparse_infill_acceleration", 0)) },
        { "Internal solid infill", int(config.get_abs_value_at("internal_solid_infill_acceleration", 0)) },
    };
    REQUIRE(expected.at("Bridge") == 1500);
    REQUIRE(expected.at("Sparse infill") == 1000);
    REQUIRE(expected.at("Internal solid infill") == 2400);

    std::map<std::string, std::set<int>> accelerations_by_role;
    std::string role;
    int         acceleration = 0;
    GCodeReader reader;
    reader.parse_buffer(Slic3r::Test::slice({ TestMesh::bridge }, config), [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        float value;
        if (boost::starts_with(line.raw(), ";TYPE:"))
            role = line.raw().substr(6);
        else if (line.cmd_is("M204") && line.has_value('S', value))
            acceleration = int(value);
        else if (line.extruding(self) && line.dist_XY(self) > 0)
            accelerations_by_role[role].insert(acceleration);
    });
    for (const auto &[role_name, value] : expected) {
        INFO(role_name);
        REQUIRE(accelerations_by_role[role_name] == std::set<int>{ value });
    }
}

TEST_CASE("Initial filament start G-code tolerates a list shorter than the filament count", "[GCodeWriter]")
{
    // Two filaments but only one filament_start_gcode entry, and the only object prints on
    // filament 2, so the BBL export starts on a filament past the end of the list.
    DynamicPrintConfig config = multifilament_config(2);
    config.set_key_value("filament_start_gcode", new ConfigOptionStrings({"; filament start"}));

    Model model;
    auto *obj = model.add_object();
    obj->add_volume(cube(20));
    obj->add_instance();
    obj->config.set_key_value("extruder", new ConfigOptionInt(2));

    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    arrange_objects_on_test_bed(model, config);
    for (auto *mo : model.objects) {
        mo->ensure_on_bed();
        print.auto_assign_extruders(mo);
    }
    print.apply(model, config);
    print.validate();

    REQUIRE_NOTHROW(Slic3r::Test::gcode(print));
}

// Counts the travels (no E) that move in X or Y while lowering Z: each drags the nozzle down over the print.
static int count_descending_travels(const std::string &gcode)
{
    int         descending_travels = 0;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&descending_travels](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.travel() && line.dist_Z(self) < -EPSILON && (line.dist_X(self) != 0.f || line.dist_Y(self) != 0.f)) {
            UNSCOPED_INFO(line.raw());
            ++descending_travels;
        }
    });
    return descending_travels;
}

// Counts the travels made after the nozzle came straight down, before it printed or rose again:
// the nozzle dropped from its lift short of the destination and crosses the print low. Moves before
// the first extrusion come down from the start G-code and are not counted.
static int count_travels_after_descent(const std::string &gcode)
{
    int         travels   = 0;
    bool        printed   = false;
    bool        descended = false;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&travels, &printed, &descended](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (!line.cmd_is("G0") && !line.cmd_is("G1") && !line.cmd_is("G2") && !line.cmd_is("G3"))
            return;
        const bool xy = line.dist_X(self) != 0.f || line.dist_Y(self) != 0.f;
        if (line.has(E) || line.dist_Z(self) > EPSILON) {
            printed |= xy && line.extruding(self);
            descended = false;
        } else if (xy) {
            if (descended) {
                UNSCOPED_INFO(line.raw());
                ++travels;
            }
            descended = false;
        } else if (line.dist_Z(self) < -EPSILON) {
            descended = printed;
        }
    });
    return travels;
}

TEST_CASE("A lifted nozzle reaches its target height only after the travel back to the print", "[GCodeWriter]") {
    // Two filaments on one nozzle with a prime tower: after each tool change the nozzle is
    // lifted at the tower and travels back to the object.
    const int         lift        = GENERATE(int(zhtNormal), int(zhtSlope), int(zhtSpiral), int(zhtAuto));
    const std::string arc_fitting = GENERATE("disabled", "enabled");
    CAPTURE(lift, arc_fitting);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"filament_self_index", "1,2"},
        {"filament_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"z_hop", "0.4"},
        {"retract_lift_below", "0"},
        {"enable_prime_tower", 1},
        {"wipe_tower_x", "50"},
        {"wipe_tower_y", "50"},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
        // A spiral lift is written as G2/G3 when arc fitting is on.
        {"enable_arc_fitting", arc_fitting},
    });
    config.option<ConfigOptionEnumsGeneric>("z_hop_types", true)->values = {lift};
    Print print;
    Model model;
    print.set_machine(Machine::from_bambu_flag(true));
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", "1"}}, {{"extruder", "2"}}};
    Test::init_print({Test::cube(20), Test::cube(20)}, print, model, config, &overrides);

    CHECK(count_descending_travels(Test::gcode(print)) == 0);
}

TEST_CASE("A lifted nozzle keeps its height over a detour around a concave part", "[GCodeWriter]") {
    // A Bambu Lab printer lifts at each layer change, and avoiding crossing walls detours the travel
    // to the next layer's start around the notch of the L.
    const int lift = GENERATE(int(zhtNormal), int(zhtSlope), int(zhtSpiral));
    CAPTURE(lift);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"z_hop", "0.4"},
        {"retract_lift_below", "0"},
        {"retract_when_changing_layer", "1"},
        {"reduce_crossing_wall", 1},
        {"seam_position", "random"},
        {"enable_arc_fitting", "disabled"},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
    });
    config.option<ConfigOptionEnumsGeneric>("z_hop_types", true)->values = {lift};
    Print print;
    Model model;
    print.set_machine(Machine::from_bambu_flag(true));
    Test::init_print({TestMesh::L}, print, model, config);

    const std::string gcode = Test::gcode(print);
    CHECK(count_descending_travels(gcode) == 0);
    CHECK(count_travels_after_descent(gcode) == 0);
}

TEST_CASE("A lifted nozzle keeps its height over an exclusion-volume detour", "[GCodeWriter]") {
    // A collision volume stands between two parts, so the travel between them is rerouted around it.
    // The retraction before that travel leaves its lift pending, and the scarf seam of the outer wall,
    // printed first, gives the travel an explicit Z below the layer.
    const int lift = GENERATE(int(zhtNormal), int(zhtSlope), int(zhtSpiral));
    CAPTURE(lift);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"bed_exclude_volumes", "0..10;45x10,55x10,55x90,45x90"},
        {"z_hop", "0.4"},
        {"retract_lift_below", "0"},
        {"seam_slope_type", "all"},
        {"seam_slope_conditional", 0},
        {"wall_sequence", "outer wall/inner wall"},
        {"enable_arc_fitting", "disabled"},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
    });
    config.option<ConfigOptionEnumsGeneric>("z_hop_types", true)->values = {lift};
    std::vector<TriangleMesh> meshes;
    for (const float x : {20.f, 70.f}) {
        TriangleMesh mesh = make_cube(10., 10., 2.);
        mesh.translate(x, 45.f, 0.f);
        meshes.push_back(std::move(mesh));
    }
    Print print;
    Model model;
    Test::init_print(std::move(meshes), print, model, config, nullptr, false);

    const std::string gcode = Test::gcode(print);
    // Short unlifted travels still slope down to a scarf start, so only travels after a descent are checked.
    CHECK(count_travels_after_descent(gcode) == 0);
}

TEST_CASE("A lifted travel that ends lower descends only at its destination", "[GCodeWriter]") {
    // Reverse X maps the X and Z of a move together, so the descent re-emits X and Y.
    const bool remap   = GENERATE(false, true);
    // Forced: a layer change. Not forced: a destination below the layer, like a scarf seam start.
    const bool force_z = GENERATE(false, true);
    CAPTURE(remap, force_z);
    GCodeWriter writer;
    configure_lift_writer(writer);
    if (remap) {
        writer.set_axis_remap(6, 1, 2);
        writer.set_build_volume_max(Vec3d(250.0, 250.0, 250.0));
    }
    // The whole output is parsed, so the reader starts from the position the writer is at.
    std::string gcode = writer.travel_to_xyz(Vec3d(20.0, 20.0, 5.0));
    gcode += writer.lazy_lift(LiftType::NormalLift);
    gcode += writer.travel_to_xyz(Vec3d(30.0, 30.0, 5.0));
    REQUIRE_THAT(writer.get_position().z(), Catch::Matchers::WithinAbs(5.4, EPSILON));

    const double target_z = force_z ? 5.0 : 4.9;
    gcode += writer.travel_to_xyz(Vec3d(40.0, 40.0, target_z), "", force_z);
    INFO(gcode);
    CHECK(count_descending_travels(gcode) == 0);
    CHECK_THAT(writer.get_position().z(), Catch::Matchers::WithinAbs(target_z, EPSILON));

    // Already above the destination, the descent is a single move.
    writer.lazy_lift(LiftType::NormalLift);
    writer.travel_to_xyz(Vec3d(50.0, 50.0, target_z));
    CHECK(count_g1(writer.travel_to_xyz(Vec3d(50.0, 50.0, target_z), "", true)) == 1);
}

TEST_CASE("GCodeFormatter::emit_axis formats coordinates with fixed-point precision and stripped trailing zeros", "[GCodeWriter]")
{
    auto format_axis = [](char axis, double value, size_t digits) {
        GCodeFormatter fmt(false);
        fmt.emit_axis(axis, value, digits);
        return fmt.string();
    };

    // Zero, negative zero, and tiny values that round to zero.
    CHECK(format_axis('X', 0.0, 3) == " X0\n");
    CHECK(format_axis('X', -0.0, 3) == " X0\n");
    CHECK(format_axis('X', 0.0001, 3) == " X0\n");
    CHECK(format_axis('X', -0.0001, 3) == " X0\n");

    // Sub-unit values omit the leading zero, matching historical GCodeFormatter output.
    CHECK(format_axis('E', 0.25, 5) == " E.25\n");
    CHECK(format_axis('E', -0.25, 5) == " E-.25\n");
    CHECK(format_axis('E', 0.00005, 5) == " E.00005\n");
    CHECK(format_axis('E', -0.00005, 5) == " E-.00005\n");
    CHECK(format_axis('E', 0.000005, 6) == " E.000005\n");
    CHECK(format_axis('E', -0.000005, 6) == " E-.000005\n");

    // Rounding carry across integer boundary and trailing-zero stripping.
    CHECK(format_axis('X', 0.9996, 3) == " X1\n");
    CHECK(format_axis('X', -0.9996, 3) == " X-1\n");
    CHECK(format_axis('Y', 12.3000, 3) == " Y12.3\n");
    CHECK(format_axis('Y', 12.0000, 3) == " Y12\n");
    CHECK(format_axis('Z', -123.4567, 3) == " Z-123.457\n");
    CHECK(format_axis('Z', -123.45678, 4) == " Z-123.4568\n");
    CHECK(format_axis('F', 18000.4, 0) == " F18000\n");
    CHECK(format_axis('F', 18000.6, 0) == " F18001\n");
    CHECK(format_axis('X', 123456.789012345, 9) == " X123456.789012345\n");
}
