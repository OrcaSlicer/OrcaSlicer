#include <algorithm>
#include <catch2/catch_all.hpp>

#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <sstream>

#include "libslic3r/Config.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCode/WipeTower.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/PrintConfig.hpp"

#include "test_helpers.hpp"
#include "test_utils.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

// Taken from the config enum map rather than hand-listed, so a flavor added to GCodeFlavor later
// is covered here without editing this file.
static std::vector<GCodeFlavor> non_klipper_flavors()
{
    std::vector<GCodeFlavor> flavors;
    for (const auto &[name, value] : ConfigOptionEnum<GCodeFlavor>::get_enum_values())
        if (GCodeFlavor(value) != gcfKlipper)
            flavors.push_back(GCodeFlavor(value));
    return flavors;
}

static std::string flavor_name(GCodeFlavor flavor)
{
    return ConfigOptionEnum<GCodeFlavor>::get_enum_names()[int(flavor)];
}

TEST_CASE("Klipper flushes the wipe tower planner queue with M400", "[WipeTower]")
{
    CHECK(std::string(flush_planner_queue_command(gcfKlipper)) == "M400\n");
}

TEST_CASE("Other flavors flush the wipe tower planner queue with a zero dwell", "[WipeTower]")
{
    const GCodeFlavor flavor = GENERATE(from_range(non_klipper_flavors()));
    INFO("gcode flavor: " << flavor_name(flavor));
    CHECK(std::string(flush_planner_queue_command(flavor)) == "G4 S0\n");
}

// 1.5s is exactly representable as a float, so neither form can drift when rounded.
TEST_CASE("Klipper waits in the wipe tower with a millisecond dwell", "[WipeTower]")
{
    CHECK(wait_command(gcfKlipper, 1.5f) == "G4 P1500\n");
}

TEST_CASE("Other flavors wait in the wipe tower with a seconds dwell", "[WipeTower]")
{
    const GCodeFlavor flavor = GENERATE(from_range(non_klipper_flavors()));
    INFO("gcode flavor: " << flavor_name(flavor));
    CHECK(wait_command(flavor, 1.5f) == "G4 S1.500\n");
}

// The prime tower is validated against the real printable outline, so the placement clamps have to
// agree with it wherever that outline is not a rectangle. A regular hexagon inscribed in a 200mm
// circle stands in for the shipped delta beds.
TEST_CASE("The wipe tower placement clamp follows a non-rectangular bed outline", "[WipeTower]")
{
    const coord_t margin = scaled<coord_t>(1.);
    auto square_at = [](double x, double y, double side) {
        return BoundingBox(Point::new_scale(x, y), Point::new_scale(x + side, y + side));
    };
    // Does the footprint, padded by pad, sit inside the outline once the returned move is applied?
    auto lands_inside = [](BoundingBox box, const Polygons &bed, const Vec2f &move, coord_t pad) {
        box.translate(Point::new_scale(move.x(), move.y()));
        return diff(Polygons{box.inflated(pad).polygon()}, bed).empty();
    };

    const Polygons hex_bed{make_circle_num_segments(scaled<double>(100.), 6)};
    const Polygons square_bed{Polygon::new_scale(Pointfs{{0., 0.}, {200., 0.}, {200., 200.}, {0., 200.}})};

    SECTION("a rectangular bed is left to the bounding box clamp") {
        const Vec2f move = WipeTower::move_box_inside_polygon(square_at(50., 50., 30.), square_bed, margin);
        CHECK_THAT(move.x(), Catch::Matchers::WithinAbs(0., 1e-6));
        CHECK_THAT(move.y(), Catch::Matchers::WithinAbs(0., 1e-6));
    }

    // Dragging the tower off one edge may not pull it away from the other, or it would jump out from
    // under the cursor instead of sliding along the edge.
    SECTION("only the violated axis is clamped") {
        const Vec2f move = WipeTower::move_box_inside_polygon(square_at(185., 50., 30.), square_bed, margin);
        CHECK_THAT(move.x(), Catch::Matchers::WithinAbs(-16., 1e-6));
        CHECK_THAT(move.y(), Catch::Matchers::WithinAbs(0., 1e-6));
    }

    SECTION("a footprint already inside the outline is left alone") {
        const Vec2f move = WipeTower::move_box_inside_polygon(square_at(-15., -15., 30.), hex_bed, margin);
        CHECK_THAT(move.x(), Catch::Matchers::WithinAbs(0., 1e-6));
        CHECK_THAT(move.y(), Catch::Matchers::WithinAbs(0., 1e-6));
    }

    SECTION("a footprint in the bounding box corner is pulled onto the bed") {
        const BoundingBox box = square_at(55., 50., 30.);
        REQUIRE_FALSE(lands_inside(box, hex_bed, Vec2f::Zero(), margin)); // in the bbox, off the hexagon
        CHECK(lands_inside(box, hex_bed, WipeTower::move_box_inside_polygon(box, hex_bed, margin), margin));
    }

    // An unresolved auto brim width reaches the drag clamp as a negative margin. Padding by it would
    // shrink the footprint and hand back a position the slice validation still rejects.
    SECTION("a negative margin still lands the footprint inside the outline") {
        const BoundingBox box = square_at(55., 50., 30.);
        const coord_t     brim = scaled<coord_t>(-0.5);
        CHECK(lands_inside(box, hex_bed, WipeTower::move_box_inside_polygon(box, hex_bed, brim), 0));
    }

    SECTION("a footprint too large for the bed is left alone") {
        const Vec2f move = WipeTower::move_box_inside_polygon(square_at(-200., -200., 400.), hex_bed, margin);
        CHECK_THAT(move.x(), Catch::Matchers::WithinAbs(0., 1e-6));
        CHECK_THAT(move.y(), Catch::Matchers::WithinAbs(0., 1e-6));
    }
}

// The cases above only exercise the helpers in isolation. The one below slices a real
// two-filament print, so it also covers the binding constraint of both changes: that the
// configured `gcode_flavor` reaches the wipe tower writer and lands in the exported G-code.

// The G-code inside each WIPE_TOWER_START/WIPE_TOWER_END pair, concatenated, so an M400 emitted
// outside the tower (e.g. GCodeProcessor's pre-heat injector) cannot create a false match.
static std::string wipe_tower_regions(const std::string &gcode)
{
    const std::string &start_tag = GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_Start);
    const std::string &end_tag   = GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_End);
    std::string regions;
    size_t pos = 0;
    while (true) {
        size_t start = gcode.find(start_tag, pos);
        if (start == std::string::npos)
            break;
        size_t end = gcode.find(end_tag, start);
        if (end == std::string::npos)
            break;
        regions.append(gcode, start, end - start);
        pos = end + 1;
    }
    return regions;
}

// A per-layer toolchange between the wall and infill filaments, same shape as
// test_multifilament.cpp's "Each feature prints with its assigned filament", so the wipe tower
// runs its toolchange path (and so `flush_planner_queue()`) on every layer.
static DynamicPrintConfig wipe_tower_toolchange_config(const std::string &gcode_flavor)
{
    return multifilament_config(2, {
        { "sparse_infill_filament_id",  1 },
        { "internal_solid_filament_id", 1 },
        { "top_surface_filament_id",    1 },
        { "bottom_surface_filament_id", 1 },
        { "outer_wall_filament_id",     2 },
        { "inner_wall_filament_id",     2 },
        { "enable_prime_tower",         true },
        { "wipe_tower_x",               50 }, // inside the 200x200 test bed
        { "wipe_tower_y",               50 }, // (the default y, 220, is not)
        { "layer_height",               0.3 },
        { "gcode_flavor",               gcode_flavor },
    });
}

// Slices a 10mm cube under `config`. Not plain Test::slice: a brand-new Print's first `apply()`
// counts one filament in use, and DynamicPrintConfig::normalize_fdm_2's single-filament rule then
// clears `enable_prime_tower`. A second apply, once init_print's regions have settled, sees both
// filaments and the tower survives.
static std::string slice_with_prime_tower(const DynamicPrintConfig &config)
{
    Print print;
    Model model;
    init_print({ cube(10) }, print, model, config);
    print.apply(model, config);
    return gcode(print);
}

TEST_CASE("The wipe tower's toolchange planner flush follows the gcode flavor", "[WipeTower]")
{
    auto [flavor, expected, unexpected] = GENERATE(table<std::string, std::string, std::string>({
        { "klipper", "M400",  "G4 S0" },
        { "marlin",  "G4 S0", "M400"  } }));
    DYNAMIC_SECTION(flavor) {
        const std::string tower = wipe_tower_regions(slice_with_prime_tower(wipe_tower_toolchange_config(flavor)));
        REQUIRE_FALSE(tower.empty());
        CHECK_THAT(tower, Catch::Matchers::ContainsSubstring(expected));
        CHECK_THAT(tower, !Catch::Matchers::ContainsSubstring(unexpected));
    }
}

TEST_CASE("The wipe tower sets Klipper's acceleration and accel_to_decel on one line", "[WipeTower]")
{
    // On separate lines, current Klipper finds nothing it reads on the ACCEL_TO_DECEL one and 0.13
    // derives the cruise ratio from the acceleration before the change.
    DynamicPrintConfig config = wipe_tower_toolchange_config("klipper");
    // Type 2 towers leave the acceleration to the main G-code writer.
    config.set_deserialize_strict({ { "wipe_tower_type", "type1" },
                                    { "accel_to_decel_enable", "1" }, { "accel_to_decel_factor", "50%" },
                                    { "default_acceleration", "1000" }, { "travel_acceleration", "2000" },
                                    { "machine_max_acceleration_extruding", "5000" } });
    const std::string tower = wipe_tower_regions(slice_with_prime_tower(config));
    REQUIRE_THAT(tower, Catch::Matchers::ContainsSubstring("SET_VELOCITY_LIMIT ACCEL="));
    CHECK_THAT(tower, Catch::Matchers::ContainsSubstring(" MINIMUM_CRUISE_RATIO=0.5\n"));
    CHECK_THAT(tower, !Catch::Matchers::ContainsSubstring("SET_VELOCITY_LIMIT ACCEL_TO_DECEL") &&
                      !Catch::Matchers::ContainsSubstring("M204"));
}

TEST_CASE("The wipe tower's G-code moves keep a decimal point in a comma-decimal locale", "[WipeTower]")
{
    // The GUI slices on a thread that keeps the user's numeric locale.
    CommaNumericLocale comma;
    CNumericLocalesSetter restore;
    if (! comma.apply())
        SKIP("no locale with a comma decimal separator is installed");
    DynamicPrintConfig config = wipe_tower_toolchange_config("klipper");
    // Type 1 towers join their toolchange blocks with a travel move of their own.
    config.set_deserialize_strict({ { "wipe_tower_type", "type1" } });
    const std::string gcode = slice_with_prime_tower(config);
    REQUIRE_FALSE(wipe_tower_regions(gcode).empty());
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);)
        if (! line.empty() && line.front() == 'G' && line.find(',') != std::string::npos)
            FAIL_CHECK(line);
}

TEST_CASE("The wipe tower's flow tags keep a decimal point in a comma-decimal locale", "[WipeTower]")
{
    // GCodeProcessor parses these values with the C locale: a comma makes it log an error and
    // ignore the tag, leaving the extrusion width and height it assumes to its own defaults.
    CommaNumericLocale comma;
    CNumericLocalesSetter restore;
    if (! comma.apply())
        SKIP("no locale with a comma decimal separator is installed");
    DynamicPrintConfig config = wipe_tower_toolchange_config("klipper");
    config.set_deserialize_strict({ { "wipe_tower_type", "type1" } });
    const std::string gcode = slice_with_prime_tower(config);
    // WipeTowerWriter forces the BBL flag, so the tower writes these spellings on every printer.
    // By the time the test asks, export has reset the flag for this Klipper config and
    // reserved_tag() would hand back the main G-code's ";HEIGHT:" / ";WIDTH:" instead.
    // The width and height tags are both written by the writer's constructor, before the
    // tower's start tag, so scan the whole slice.
    const std::string height_tag = "; LAYER_HEIGHT: ";
    const std::string width_tag  = "; LINE_WIDTH: ";
    size_t heights = 0;
    size_t widths  = 0;
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);) {
        const bool is_height = line.compare(0, height_tag.size(), height_tag) == 0;
        const bool is_width  = line.compare(0, width_tag.size(), width_tag) == 0;
        if (! is_height && ! is_width)
            continue;
        if (is_height)
            ++heights;
        else
            ++widths;
        if (line.find(',') != std::string::npos)
            FAIL_CHECK(line);
    }
    CHECK(heights > 0);
    CHECK(widths > 0);
}

// What Print feeds the shared estimate. The libslic3r WipeTowerEstimate cases cannot see this:
// they call the estimator directly. The estimate counts the filaments the print really uses,
// so the two-filament shape gives the outer wall the second one.
static DynamicPrintConfig tower_estimate_config(const char *wall_type, unsigned int filaments = 2)
{
    // 100 mm3 per purge on a 50 mm wide tower: one purge is 100/(layer_height * 50) of depth.
    return multifilament_config(filaments, {
        { "outer_wall_filament_id",         filaments == 2 ? "2" : "1" },
        { "enable_prime_tower",             "1"       },
        { "wipe_tower_wall_type",           wall_type },
        { "prime_tower_width",              "50"      },
        { "prime_volume",                   "100"     },
        { "prime_tower_infill_gap",         "100%"    },
        { "prime_tower_brim_width",         "3"       },
        { "purge_in_prime_tower",           "0"       },
        { "single_extruder_multi_material", "0"       },
        { "timelapse_type",                 "0"       },
        { "layer_height",                   "0.2"     },
        { "enable_wrapping_detection",      "0"       },
        { "raft_layers",                    "0"       } });
}

TEST_CASE("The tower is sized for the thinnest layer any object on the plate is sliced at", "[WipeTower]")
{
    // The tower has to survive its thinnest layer, so an override finer than the preset drives
    // the estimate even on the second object. Two 20 mm cubes, the second at 0.1 mm.
    const DynamicPrintConfig config = tower_estimate_config("rectangle");
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides = {
        {}, { { "layer_height", "0.1" } } };

    Print print;
    Model model;
    init_print({ cube(20), cube(20) }, print, model, config, &overrides);

    // One purge at 0.1 mm: 100 / (0.1 * 50) = 20 mm, above the 20 mm-tall tower's stability
    // floor. At the preset's 0.2 mm it would be half that, so the two are easy to tell apart.
    const float floor_20mm = WipeTower::get_limit_depth_by_height(20.f);
    REQUIRE(floor_20mm < 10.f);
    CHECK_THAT(print.wipe_tower_data(2).depth, Catch::Matchers::WithinAbs(20., 1e-4));
}

TEST_CASE("Validation is given the tower's effective width, not the configured one", "[WipeTower]")
{
    // A rib wall squares the tower, so its width is its depth. Validation reads this rather
    // than re-deriving the rule from the wall type.
    Print print;
    Model model;

    SECTION("a rectangle wall keeps the configured width") {
        const DynamicPrintConfig config = tower_estimate_config("rectangle");
        init_print({ cube(20) }, print, model, config);
        const WipeTowerData &data = print.wipe_tower_data(2);
        CHECK_THAT(data.width, Catch::Matchers::WithinAbs(50., 1e-4));
        CHECK(data.depth < data.width);
    }

    SECTION("a rib wall reports the squared footprint") {
        const DynamicPrintConfig config = tower_estimate_config("rib");
        init_print({ cube(20) }, print, model, config);
        const WipeTowerData &data = print.wipe_tower_data(2);
        CHECK_THAT(data.width, Catch::Matchers::WithinAbs(data.depth, 1e-4));
        CHECK(data.width > 0.f);
    }
}

TEST_CASE("Generating the tower keeps its reported width current", "[WipeTower]")
{
    // width is handed out after the slice, so leaving it at the estimate reports a zero-width
    // tower to every post-generation consumer.
    const DynamicPrintConfig config = wipe_tower_toolchange_config("marlin");
    Print print;
    Model model;
    init_print({ cube(10) }, print, model, config);
    print.apply(model, config);
    REQUIRE(print.wipe_tower_data(2).width > 0.f);

    print.process();
    REQUIRE(print.is_step_done(psWipeTower));
    const WipeTowerData &data = print.wipe_tower_data();
    // A width the generator never wrote reads as zero. A rib wall squares the tower, so the
    // generated width is the body square: under the configured 50 mm, and inside the depth.
    CHECK(data.width > 0.f);
    CHECK(data.width < 50.f);
    CHECK(data.width <= data.depth + EPSILON);
}

TEST_CASE("A single-filament plate reserves a tower only when one is actually printed", "[WipeTower]")
{
    // The estimate has to answer this the way Print::apply does: reporting no tower for one
    // that is built collapses the validation hull to a point, and reporting one for a tower
    // that is not built takes that bed area away from the arranger and draws a preview box
    // over nothing.
    Print print;
    Model model;

    SECTION("no tool change and nothing else that prints one") {
        const DynamicPrintConfig config = tower_estimate_config("rib", 1);
        init_print({ cube(20) }, print, model, config);
        REQUIRE_FALSE(print.has_wipe_tower());
        CHECK_THAT(print.wipe_tower_data(1).depth, Catch::Matchers::WithinAbs(0., 1e-6));
    }

    // A raft puts the tower on every layer below the object, but only where there is a tower:
    // Print::apply runs normalize_fdm_2, which clears enable_prime_tower for a plate that
    // purges one filament and has neither smooth timelapse nor wrapping detection on.
    SECTION("a raft alone does not print one") {
        DynamicPrintConfig config = tower_estimate_config("rib", 1);
        config.set_deserialize_strict({ { "raft_layers", "3" } });
        init_print({ cube(20) }, print, model, config);
        REQUIRE_FALSE(print.config().enable_prime_tower.value);
        REQUIRE_FALSE(print.has_wipe_tower());
        CHECK_THAT(print.wipe_tower_data(1).depth, Catch::Matchers::WithinAbs(0., 1e-6));
    }

    SECTION("smooth timelapse prints one, and keeps enable_prime_tower on") {
        DynamicPrintConfig config = tower_estimate_config("rib", 1);
        config.set_deserialize_strict({ { "timelapse_type", "1" } });
        init_print({ cube(20) }, print, model, config);
        REQUIRE(print.has_wipe_tower());
        CHECK(print.wipe_tower_data(1).depth > 0.f);
    }
}

// Filament 2 on the top surface only, so every layer below it is a toolchange-free tower layer: the
// run "Combine sparse layers" folds. The two heights decide whether anything folds, so they are the
// caller's business.
static DynamicPrintConfig sparse_run_config(double layer_height, const char *max_layer_height, bool combine)
{
    DynamicPrintConfig config = multifilament_config(2, {
        { "top_surface_filament_id",        2     },
        { "enable_prime_tower",             true  },
        { "wipe_tower_x",                   50    }, // inside the 200x200 test bed
        { "wipe_tower_y",                   50    },
        { "prime_tower_width",              35    },
        { "min_layer_height",               "0.08"},
        { "single_extruder_multi_material", true  },
        { "timelapse_type",                 "0"   },
        { "enable_wrapping_detection",      false },
        { "raft_layers",                    "0"   } });
    // A taller first layer would top the plan and hide what the run does, so slice at one height.
    config.set_deserialize_strict({ { "layer_height",               std::to_string(layer_height) },
                                    { "initial_layer_print_height", std::to_string(layer_height) },
                                    { "max_layer_height", max_layer_height },
                                    { "wipe_tower_sparse_layers_combination", combine ? "1" : "0" } });
    return config;
}

// What a sliced tower did with its sparse run.
struct SparseRunResult { size_t planned, sparse, folded; float tallest_printed, printed_height; std::string gcode; };

static SparseRunResult slice_sparse_run(const DynamicPrintConfig &config)
{
    Print print;
    Model model;
    init_print({ cube(10) }, print, model, config);
    print.apply(model, config);
    print.process();
    REQUIRE(print.is_step_done(psWipeTower));

    SparseRunResult r{};
    for (const std::vector<WipeTower::ToolChangeResult> &layer : print.wipe_tower_data().tool_changes) {
        if (layer.empty())
            continue;
        ++r.planned;
        if (wipe_tower_layer_is_sparse(layer))
            ++r.sparse;
        if (wipe_tower_layer_is_combined_away(layer)) {
            ++r.folded;
        } else {
            r.tallest_printed = std::max(r.tallest_printed, layer.front().layer_height);
            r.printed_height += layer.front().layer_height;
        }
    }
    r.gcode = Slic3r::Test::gcode(print);
    return r;
}

// How often the G-code declares `height` in the tag this printer's processor reads. The dialect is a
// global the exporter sets from the printer, so this is only correct after a slice - the point below.
static size_t count_height_tags(const std::string &gcode, const char *height)
{
    const std::string tag = ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height) + height + "\n";
    size_t n = 0;
    for (size_t p = gcode.find(tag); p != std::string::npos; p = gcode.find(tag, p + 1))
        ++n;
    return n;
}

TEST_CASE("Combining sparse layers folds a run into whole layers the nozzle can lay down", "[WipeTower]")
{
    // 0.1 mm layers under a 0.32 mm cap: three fit (0.3), a fourth does not, so a run prints once
    // every three layers at 0.3 mm.
    const SparseRunResult plain    = slice_sparse_run(sparse_run_config(0.1, "0.32", false));
    const SparseRunResult combined = slice_sparse_run(sparse_run_config(0.1, "0.32", true));

    REQUIRE(plain.planned == combined.planned); // the plan still has one layer per object layer
    REQUIRE(plain.sparse > 10);
    CHECK(plain.folded == 0);
    CHECK_THAT(plain.tallest_printed, Catch::Matchers::WithinAbs(0.1f, 1e-4f));

    CHECK(combined.folded > 0);
    CHECK_THAT(combined.tallest_printed, Catch::Matchers::WithinAbs(0.3f, 1e-4f));
    // Two of every three sparse layers fold away, leaving the toolchange layers untouched.
    CHECK(combined.folded <= plain.sparse);
    CHECK(combined.folded >= plain.sparse / 2);
    // What folds away comes back as height on the layer that prints the run: no gap, nothing twice.
    CHECK_THAT(combined.printed_height, Catch::Matchers::WithinAbs(plain.printed_height, 1e-3f));
}

TEST_CASE("A run too thin to reach the nozzle's layer height is left alone", "[WipeTower]")
{
    // Only whole layers merge, so two 0.2 mm layers (0.4) do not fit a 0.32 mm maximum and the tower
    // prints as if the option were off. This is the common 0.4 nozzle case; the tooltip says so.
    const SparseRunResult plain    = slice_sparse_run(sparse_run_config(0.2, "0.32", false));
    const SparseRunResult combined = slice_sparse_run(sparse_run_config(0.2, "0.32", true));

    REQUIRE(plain.sparse > 10);
    CHECK(combined.folded == 0);
    CHECK(combined.planned == plain.planned);
    CHECK_THAT(combined.tallest_printed, Catch::Matchers::WithinAbs(0.2f, 1e-4f));
}

TEST_CASE("A merged tower layer declares its own height to the G-code processor", "[WipeTower]")
{
    // Each writer declares a height in a hardcoded tag dialect while the processor reads only its
    // printer's, so one of them is always dropped. A merged layer is the first time that shows, as a
    // thick layer drawn and costed as a thin one. 0.2 mm layers under a 0.42 mm maximum merge in pairs.
    const SparseRunResult plain    = slice_sparse_run(sparse_run_config(0.2, "0.42", false));
    const SparseRunResult combined = slice_sparse_run(sparse_run_config(0.2, "0.42", true));

    REQUIRE(combined.folded > 0);
    CHECK_THAT(combined.tallest_printed, Catch::Matchers::WithinAbs(0.4f, 1e-4f));
    // Every layer that prints a merged run has to say so, and nothing may say so without the option.
    CHECK(count_height_tags(combined.gcode, "0.4") - count_height_tags(plain.gcode, "0.4") == combined.folded);
}

TEST_CASE("A tower printed without a tool change is still validated against the bed", "[WipeTower]")
{
    // Wrapping detection prints a tower on a plate that purges one filament. Neither the old
    // estimate (which read the wall type and smooth timelapse) nor the old containment gate (the
    // filament count or smooth timelapse) knew about it, so between them that tower was never
    // checked against the bed.
    Print print;
    Model model;
    DynamicPrintConfig config = tower_estimate_config("rectangle", 1);
    // Relative E without a per-layer G92 is rejected before the tower is ever looked at, and
    // has_wipe_tower() wants a real exclusion polygon before it honours wrapping detection.
    config.set_deserialize_strict({ { "enable_wrapping_detection", "1" },
                                    { "wrapping_exclude_area", "180x180,190x180,190x190,180x190" },
                                    { "wipe_tower_x", "500" }, { "wipe_tower_y", "500" },                                    { "use_relative_e_distances", "0" } });

    init_print({ cube(20) }, print, model, config);
    REQUIRE(print.extruders(true).size() == 1);
    REQUIRE(print.has_wipe_tower());
    CHECK(print.wipe_tower_data(1).depth > 0.f);
    CHECK_THAT(print.validate().string, Catch::Matchers::ContainsSubstring("printable area"));
}

// --- Multimaterial tower ---------------------------------------------------------------------
//
// prime_tower_multimaterial splits the tower footprint by filament instead of by tool change:
// one filament owns the outer shell ring, the other the inner core. The property that defines it
// is that the two filaments never share a part of the footprint, so neither is ever printed on
// top of the other. The stock tower does share it - the filament that prints the wall also fills
// the middle - which is what these tests tell the two layouts apart by.

// The band of the footprint one filament's extrusions cover on a tower layer, measured as the
// distance from the nearest tower edge (negative outside it, where the brim goes). The tower's
// own frame is turned half a circle every layer, and that maps the rectangle onto itself, so this
// places an extrusion in the shell or in the core whichever way up the layer is.
struct ToolBand
{
    float nearest  = std::numeric_limits<float>::max();
    float farthest = std::numeric_limits<float>::lowest();
};

static std::map<unsigned int, ToolBand> tower_layer_bands(const std::vector<WipeTower::ToolChangeResult> &layer,
                                                          float width, float depth)
{
    std::map<unsigned int, ToolBand> bands;
    for (const WipeTower::ToolChangeResult &tcr : layer)
        for (const WipeTower::Extrusion &extrusion : tcr.extrusions) {
            if (extrusion.width <= 0.f)
                continue; // a travel move, recorded to anchor the next extrusion
            const float distance = std::min(std::min(extrusion.pos.x(), width - extrusion.pos.x()),
                                            std::min(extrusion.pos.y(), depth - extrusion.pos.y()));
            ToolBand   &band     = bands[extrusion.tool];
            band.nearest         = std::min(band.nearest, distance);
            band.farthest        = std::max(band.farthest, distance);
        }
    return bands;
}

// A tower layer with no tool change on it, told apart the way WipeTowerIntegration does.
static bool tower_layer_is_sparse(const std::vector<WipeTower::ToolChangeResult> &layer)
{
    return layer.size() == 1 && layer.front().initial_tool == layer.front().new_tool;
}

// The filaments that extrude anything on a tower layer.
static std::set<unsigned int> tower_layer_filaments(const std::vector<WipeTower::ToolChangeResult> &layer)
{
    std::set<unsigned int> filaments;
    for (const WipeTower::ToolChangeResult &tcr : layer)
        for (const WipeTower::Extrusion &extrusion : tcr.extrusions)
            if (extrusion.width > 0.f)
                filaments.insert(extrusion.tool);
    return filaments;
}

// A per-layer tool change between the wall and the infill filaments, so every tower layer has
// both filaments on it and can be split into regions.
static DynamicPrintConfig multimaterial_tower_config(bool multimaterial)
{
    DynamicPrintConfig config = wipe_tower_toolchange_config("marlin");
    config.set_deserialize_strict({ { "wipe_tower_wall_type", "rectangle" },
                                    { "prime_volume", "45" },
                                    { "purge_in_prime_tower", "0" },
                                    { "single_extruder_multi_material", "0" },
                                    { "prime_tower_multimaterial", multimaterial ? "1" : "0" } });
    return config;
}

// Slices a 10mm cube and leaves the generated tower in `print`. The second apply is what
// slice_with_prime_tower() needs it for: the first one counts a single filament in use and
// normalize_fdm_2 would clear enable_prime_tower.
static void slice_prime_tower(const DynamicPrintConfig &config, Print &print, Model &model)
{
    init_print({ cube(10) }, print, model, config);
    print.apply(model, config);
    print.process();
    REQUIRE(print.is_step_done(psWipeTower));
}

TEST_CASE("The multimaterial prime tower gives each filament its own part of the footprint", "[WipeTower]")
{
    Print print;
    Model model;
    slice_prime_tower(multimaterial_tower_config(true), print, model);
    const WipeTowerData &data = print.wipe_tower_data();
    REQUIRE(data.width > 0.f);
    REQUIRE(data.depth > 0.f);

    std::set<unsigned int> shell_filaments;
    size_t                 split_layers = 0;

    for (const std::vector<WipeTower::ToolChangeResult> &layer : data.tool_changes) {
        if (tower_layer_is_sparse(layer))
            continue; // no tool change, so only one filament is available to print the layer
        const std::map<unsigned int, ToolBand> bands = tower_layer_bands(layer, data.width, data.depth);
        REQUIRE(bands.size() == 2);

        const ToolBand &first  = bands.begin()->second;
        const ToolBand &second = std::next(bands.begin())->second;
        // Whichever filament stays closer to the edge is the shell one.
        const bool first_is_shell = first.farthest < second.farthest;
        const ToolBand &shell = first_is_shell ? first : second;
        const ToolBand &core  = first_is_shell ? second : first;
        CHECK(shell.farthest < core.nearest);

        shell_filaments.insert((first_is_shell ? bands.begin() : std::next(bands.begin()))->first);
        ++split_layers;
    }

    REQUIRE(split_layers > 0);
    // The shell has to stay with one filament all the way up, or the regions would swap and the
    // materials would end up stacked on each other after all.
    CHECK(shell_filaments.size() == 1);
}

// Whether any two tower layers in a row are each printed by a single filament, and by a
// different one. That stacks one material on the other across the whole footprint, which is
// exactly what the multimaterial layout is there to avoid.
static bool tower_swaps_filament_between_whole_layers(const WipeTowerData &data)
{
    for (size_t i = 1; i < data.tool_changes.size(); ++i) {
        const std::set<unsigned int> below = tower_layer_filaments(data.tool_changes[i - 1]);
        const std::set<unsigned int> above = tower_layer_filaments(data.tool_changes[i]);
        if (below.size() == 1 && above.size() == 1 && *below.begin() != *above.begin())
            return true;
    }
    return false;
}

TEST_CASE("Turning the multimaterial prime tower off leaves the stock layout in place", "[WipeTower]")
{
    Print print;
    Model model;
    slice_prime_tower(multimaterial_tower_config(false), print, model);
    const WipeTowerData &data = print.wipe_tower_data();
    REQUIRE(data.tool_changes.size() > 1);

    // The stock tower gives a whole layer - purge, wall and sparse infill alike - to the filament
    // the layer's tool change brings in, so the footprint changes material from one layer to the
    // next. That is the behaviour the multimaterial layout replaces, and it has to survive the
    // option being off.
    CHECK(tower_swaps_filament_between_whole_layers(data));
}

TEST_CASE("The multimaterial prime tower never stacks one filament on the other", "[WipeTower]")
{
    Print print;
    Model model;
    slice_prime_tower(multimaterial_tower_config(true), print, model);
    CHECK_FALSE(tower_swaps_filament_between_whole_layers(print.wipe_tower_data()));
}

TEST_CASE("The multimaterial prime tower still purges the whole prime volume", "[WipeTower]")
{
    Print print;
    Model model;
    slice_prime_tower(multimaterial_tower_config(true), print, model);
    const WipeTowerData &data = print.wipe_tower_data();
    REQUIRE(data.number_of_toolchanges > 0);

    // prime_volume is the minimum a tool change has to purge. Sizing a region in whole loops and
    // whole rows can only round that up, so the tower may hold more, but never less.
    const double diameter = print.config().filament_diameter.get_at(0);
    const double area     = M_PI * diameter * diameter / 4.;
    double       volume   = 0.;
    for (float length : data.used_filament)
        volume += double(length) * area;
    CHECK(volume >= print.config().prime_volume.value * double(data.number_of_toolchanges));
}

// Filaments that extrude a brim on a layer WipeTowerIntegration would actually emit.
// The brim is the only part of the rectangular tower printed outside its footprint, so an
// extrusion at a negative distance from the tower edge is brim and nothing else.
// is_empty_wipe_tower_gcode drops every sparse layer when no_sparse_layers is on, including
// the plan's first entry - the one is_first_layer() points at.
static std::set<unsigned int> tower_printed_brim_filaments(const WipeTowerData &data, bool no_sparse)
{
    std::set<unsigned int> filaments;
    for (const std::vector<WipeTower::ToolChangeResult> &layer : data.tool_changes) {
        if (no_sparse && tower_layer_is_sparse(layer))
            continue;
        for (const auto &[filament, band] : tower_layer_bands(layer, data.width, data.depth))
            if (band.nearest < -0.2f)
                filaments.insert(filament);
    }
    return filaments;
}

TEST_CASE("The prime tower keeps its brim when sparse layers are skipped", "[WipeTower][Regression]")
{
    // First layers of this cube are one filament; the second only appears as sparse infill
    // higher up. Those first layers still enter the wipe-tower plan (partitions propagate
    // down), so they are sparse. G-code drops them when no_sparse_layers is on; the brim
    // has to land on the first layer that actually prints, or the tower has nothing holding
    // it to the bed.
    const bool multimaterial = GENERATE(false, true);
    DYNAMIC_SECTION("multimaterial tower " << (multimaterial ? "on" : "off")) {
        DynamicPrintConfig config = multimaterial_tower_config(multimaterial);
        config.set_deserialize_strict({
            { "wipe_tower_no_sparse_layers", "1" },
            { "top_surface_filament_id",     1 },
            { "bottom_surface_filament_id",  1 },
            { "outer_wall_filament_id",      1 },
            { "inner_wall_filament_id",      1 },
            { "internal_solid_filament_id",  1 },
            { "sparse_infill_filament_id",   2 },
        });

        Print print;
        Model model;
        slice_prime_tower(config, print, model);

        const WipeTowerData &data = print.wipe_tower_data();
        REQUIRE(data.tool_changes.size() > 1);
        REQUIRE(std::any_of(data.tool_changes.begin(), data.tool_changes.end(), tower_layer_is_sparse));
        REQUIRE(std::any_of(data.tool_changes.begin(), data.tool_changes.end(),
                            [](const std::vector<WipeTower::ToolChangeResult> &layer) {
                                return !tower_layer_is_sparse(layer);
                            }));

        const std::set<unsigned int> brim = tower_printed_brim_filaments(data, true);
        REQUIRE_FALSE(brim.empty());
        // One filament, the one whose walls the brim grows out of - a brim of the other material
        // would neither stick to those walls nor hold the tower down.
        CHECK(brim.size() == 1);

        const std::string gcode_str = gcode(print);
        CHECK_THAT(gcode_str, Catch::Matchers::ContainsSubstring("WIPE_TOWER_BRIM_START"));
    }
}

TEST_CASE("No sparse layers can print the first tower layer at the print's first layer height", "[WipeTower]")
{
    // No sparse layers drops the plan's first (often sparse) entries, so the first layer
    // that actually prints is a later object layer at layer_height. The option reprints
    // that layer at initial_layer_print_height so the tower still sits on a first-layer bead.
    const double first_h = 0.25;
    const double layer_h = 0.10;
    const bool   use_first     = GENERATE(false, true);
    const bool   multimaterial = GENERATE(false, true);
    DYNAMIC_SECTION("use first layer height " << (use_first ? "on" : "off")
                    << ", multimaterial tower " << (multimaterial ? "on" : "off")) {
        DynamicPrintConfig config = multimaterial_tower_config(multimaterial);
        config.set_deserialize_strict({
            { "wipe_tower_no_sparse_layers",       "1" },
            { "wipe_tower_use_first_layer_height", use_first ? "1" : "0" },
            { "initial_layer_print_height",        first_h },
            { "layer_height",                      layer_h },
            { "top_surface_filament_id",           1 },
            { "bottom_surface_filament_id",        1 },
            { "outer_wall_filament_id",            1 },
            { "inner_wall_filament_id",            1 },
            { "internal_solid_filament_id",        1 },
            { "sparse_infill_filament_id",         2 },
        });

        Print print;
        Model model;
        slice_prime_tower(config, print, model);

        const WipeTowerData &data = print.wipe_tower_data();
        REQUIRE(data.tool_changes.size() > 1);
        REQUIRE(std::any_of(data.tool_changes.begin(), data.tool_changes.end(), tower_layer_is_sparse));

        float printed_h = 0.f;
        bool  found     = false;
        for (const std::vector<WipeTower::ToolChangeResult> &layer : data.tool_changes) {
            if (tower_layer_is_sparse(layer))
                continue;
            printed_h = layer.front().layer_height;
            found     = true;
            break;
        }
        REQUIRE(found);
        CHECK_THAT(printed_h, Catch::Matchers::WithinAbs(use_first ? first_h : layer_h, 1e-4));
    }
}

TEST_CASE("The multimaterial prime tower is rejected for more than two filaments", "[WipeTower]")
{
    // Three filaments would need nested rings; the generator only lays out the two regions, so
    // the combination is refused rather than silently falling back.
    DynamicPrintConfig config = multifilament_config(3, {
        { "sparse_infill_filament_id",  1 },
        { "internal_solid_filament_id", 1 },
        { "top_surface_filament_id",    3 },
        { "bottom_surface_filament_id", 3 },
        { "outer_wall_filament_id",     2 },
        { "inner_wall_filament_id",     2 },
        { "enable_prime_tower",         true },
        { "wipe_tower_wall_type",       "rectangle" },
        { "prime_tower_multimaterial",  true },
        { "wipe_tower_x",               50 },
        { "wipe_tower_y",               50 },
        { "layer_height",               0.3 } });

    Print print;
    Model model;
    init_print({ cube(10) }, print, model, config);
    print.apply(model, config);
    REQUIRE(print.extruders().size() == 3);
    REQUIRE(print.has_wipe_tower());
    CHECK_THAT(print.validate().string, Catch::Matchers::ContainsSubstring("exactly two filaments"));
}

TEST_CASE("Prime tower brim object gap is added outside the tower wall", "[WipeTower]")
{
    const bool multimaterial = GENERATE(false, true);
    DYNAMIC_SECTION("multimaterial tower " << (multimaterial ? "on" : "off")) {
        auto brim_width = [&](const char *gap) {
            DynamicPrintConfig config = multimaterial_tower_config(multimaterial);
            config.set_deserialize_strict({
                { "prime_tower_brim_width",      "5" },
                { "prime_tower_brim_object_gap", gap },
            });
            Print print;
            Model model;
            slice_prime_tower(config, print, model);
            return print.wipe_tower_data().brim_width;
        };
        CHECK(brim_width("1") > brim_width("0") + 0.5f);
        CHECK(brim_width("-1") + 0.5f < brim_width("0"));
    }
}

TEST_CASE("Prime tower brim flow ratio scales brim extrusion", "[WipeTower]")
{
    auto brim_e = [](const char *ratio) {
        DynamicPrintConfig config = multimaterial_tower_config(false);
        config.set_deserialize_strict({
            { "prime_tower_brim_width",       "5" },
            { "prime_tower_brim_flow_ratio",  ratio },
        });
        const std::string gcode_str = slice_with_prime_tower(config);
        bool   in_brim = false;
        double e       = 0;
        GCodeReader parser;
        parser.parse_buffer(gcode_str, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
            if (line.raw().find("WIPE_TOWER_BRIM_START") != std::string::npos)
                in_brim = true;
            else if (line.raw().find("WIPE_TOWER_BRIM_END") != std::string::npos)
                in_brim = false;
            else if (in_brim && line.extruding(self))
                e += line.dist_E(self);
        });
        return e;
    };
    const double full = brim_e("1");
    const double half = brim_e("0.5");
    REQUIRE(full > 0);
    CHECK_THAT(half / full, Catch::Matchers::WithinAbs(0.5, 0.1));
}

TEST_CASE("The multimaterial prime tower names the rammed filament and points at ramming", "[WipeTower]")
{
    DynamicPrintConfig config = multimaterial_tower_config(true);
    config.set_key_value("filament_type", new ConfigOptionStrings{"PLA", "PETG"});
    config.set_key_value("filament_multitool_ramming", new ConfigOptionBools{false, true});

    Print print;
    Model model;
    init_print({ cube(10) }, print, model, config);
    print.apply(model, config);
    const StringObjectException err = print.validate();
    CHECK(err.opt_key == "filament_multitool_ramming");
    CHECK_THAT(err.string, Catch::Matchers::ContainsSubstring("PETG"));
    CHECK_THAT(err.string, Catch::Matchers::ContainsSubstring("#2"));
}

static DynamicPrintConfig independent_tower_config()
{
    DynamicPrintConfig config = multimaterial_tower_config(false);
    config.set_deserialize_strict({ { "prime_tower_independent", "1" } });
    return config;
}

TEST_CASE("Independent prime towers create one tower per used filament", "[WipeTower]")
{
    Print print;
    Model model;
    slice_prime_tower(independent_tower_config(), print, model);
    const WipeTowerData &data = print.wipe_tower_data();
    REQUIRE(data.independent_towers.size() == 2);
    CHECK(data.independent_towers[0].filament_id != data.independent_towers[1].filament_id);
    CHECK((data.independent_towers[0].pos - data.independent_towers[1].pos).norm() > 5.f);

    std::set<int> filaments;
    size_t        tagged = 0;
    for (const std::vector<WipeTower::ToolChangeResult> &layer : data.tool_changes)
        for (const WipeTower::ToolChangeResult &tcr : layer) {
            REQUIRE(tcr.has_tower_pos);
            filaments.insert(tcr.tower_filament);
            ++tagged;
        }
    CHECK(tagged > 0);
    CHECK(filaments.size() == 2);
}

TEST_CASE("Independent tower auto layout wraps instead of leaving the bed", "[WipeTower]")
{
    const float spacing = 60.f;
    const Vec2f base(150.f, 150.f);
    const Vec2f p0 = independent_wipe_tower_layout_pos(base, 0, spacing, 200.f, 200.f, 35.f, 35.f, 8.f);
    const Vec2f p1 = independent_wipe_tower_layout_pos(base, 1, spacing, 200.f, 200.f, 35.f, 35.f, 8.f);
    CHECK(p0.x() + 35.f <= 200.f);
    CHECK(p0.y() + 35.f <= 200.f);
    CHECK(p1.x() + 35.f <= 200.f);
    CHECK(p1.y() + 35.f <= 200.f);
    CHECK(p0.x() >= 0.f);
    CHECK(p0.y() >= 0.f);
    CHECK(p1.x() >= 0.f);
    CHECK(p1.y() >= 0.f);
    CHECK((p0 - p1).norm() > 5.f);
}

TEST_CASE("Independent prime towers stay inside the printable area", "[WipeTower]")
{
    DynamicPrintConfig config = independent_tower_config();
    config.set_deserialize_strict({ { "wipe_tower_x", "150" }, { "wipe_tower_y", "150" } });
    Print print;
    Model model;
    slice_prime_tower(config, print, model);
    const WipeTowerData &data = print.wipe_tower_data();
    REQUIRE(data.independent_towers.size() == 2);
    const BoundingBox bed = get_extents(print.get_extruder_shared_printable_polygon());
    for (const WipeTowerData::IndependentTower &tower : data.independent_towers) {
        const float brim = std::max(tower.brim_width, 0.f);
        CHECK(unscaled(bed.min.x()) - 1. <= tower.pos.x() - brim);
        CHECK(unscaled(bed.min.y()) - 1. <= tower.pos.y() - brim);
        CHECK(tower.pos.x() + tower.width + brim <= unscaled(bed.max.x()) + 1.);
        CHECK(tower.pos.y() + tower.depth + brim <= unscaled(bed.max.y()) + 1.);
    }
}

TEST_CASE("Independent prime towers keep the stock tower when the option is off", "[WipeTower]")
{
    Print print;
    Model model;
    slice_prime_tower(multimaterial_tower_config(false), print, model);
    CHECK(print.wipe_tower_data().independent_towers.empty());
}

TEST_CASE("Independent prime towers cannot be combined with the multimaterial tower", "[WipeTower]")
{
    DynamicPrintConfig config = independent_tower_config();
    config.set_deserialize_strict({ { "prime_tower_multimaterial", "1" } });
    Print print;
    Model model;
    init_print({ cube(10) }, print, model, config);
    print.apply(model, config);
    const StringObjectException err = print.validate();
    CHECK(err.opt_key == "prime_tower_independent");
}

TEST_CASE("Independent prime towers honour a stored position after slicing", "[WipeTower]")
{
    DynamicPrintConfig config = independent_tower_config();
    config.set_key_value("independent_wipe_tower_x", new ConfigOptionFloatsNullable{ 20., 90. });
    config.set_key_value("independent_wipe_tower_y", new ConfigOptionFloatsNullable{ 30., 40. });
    Print print;
    Model model;
    slice_prime_tower(config, print, model);
    const WipeTowerData &data = print.wipe_tower_data();
    REQUIRE(data.independent_towers.size() == 2);
    bool saw_first = false;
    bool saw_second = false;
    for (const WipeTowerData::IndependentTower &tower : data.independent_towers) {
        if (tower.filament_id == 0) {
            CHECK_THAT(tower.pos.x(), Catch::Matchers::WithinAbs(20.f, 1.f));
            CHECK_THAT(tower.pos.y(), Catch::Matchers::WithinAbs(30.f, 1.f));
            saw_first = true;
        } else if (tower.filament_id == 1) {
            CHECK_THAT(tower.pos.x(), Catch::Matchers::WithinAbs(90.f, 1.f));
            CHECK_THAT(tower.pos.y(), Catch::Matchers::WithinAbs(40.f, 1.f));
            saw_second = true;
        }
    }
    CHECK(saw_first);
    CHECK(saw_second);
}

TEST_CASE("Independent wipe tower holes serialize without throwing Serializing NaN", "[WipeTower]")
{
    ConfigOptionFloatsNullable stored;
    stored.values = { std::numeric_limits<double>::quiet_NaN(), 20. };
    std::string text;
    REQUIRE_NOTHROW(text = stored.serialize());
    CHECK(text.find("nil") != std::string::npos);

    ConfigOptionFloats non_nullable;
    non_nullable.values = { std::numeric_limits<double>::quiet_NaN(), 1. };
    REQUIRE_NOTHROW(non_nullable.serialize());
}

TEST_CASE("Independent prime tower toolchanges stay on their own filament", "[WipeTower]")
{
    Print print;
    Model model;
    slice_prime_tower(independent_tower_config(), print, model);
    size_t tagged = 0;
    for (const std::vector<WipeTower::ToolChangeResult> &layer : print.wipe_tower_data().tool_changes)
        for (const WipeTower::ToolChangeResult &tcr : layer) {
            REQUIRE(tcr.has_tower_pos);
            CHECK(tcr.new_tool == tcr.tower_filament);
            ++tagged;
        }
    CHECK(tagged > 0);
}

TEST_CASE("Independent prime towers export G-code without an unexpected toolchange", "[WipeTower]")
{
    DynamicPrintConfig config = independent_tower_config();
    config.set_deserialize_strict({ { "wipe_tower_no_sparse_layers", "0" } });
    Print print;
    Model model;
    slice_prime_tower(config, print, model);
    std::string out;
    REQUIRE_NOTHROW(out = gcode(print));
    CHECK_FALSE(out.empty());
}

TEST_CASE("Independent prime towers change tools before travelling to the next tower", "[WipeTower]")
{
    DynamicPrintConfig config = independent_tower_config();
    config.set_deserialize_strict({ { "wipe_tower_no_sparse_layers", "0" }, { "gcode_comments", "1" } });
    Print print;
    Model model;
    slice_prime_tower(config, print, model);
    const auto &towers = print.wipe_tower_data().independent_towers;
    REQUIRE(towers.size() == 2);

    const std::string out = gcode(print);
    int               last_tool = 0;
    size_t            checked   = 0;
    GCodeReader       reader;
    reader.parse_buffer(out, [&](GCodeReader &r, const GCodeReader::GCodeLine &line) {
        const char *raw = line.raw().c_str();
        while (*raw == ' ' || *raw == '\t')
            ++raw;
        if (raw[0] == 'T' && std::isdigit(static_cast<unsigned char>(raw[1])))
            last_tool = std::atoi(raw + 1);
        if (line.comment().find("Travel to a Wipe Tower") == std::string_view::npos)
            return;
        const float x = line.new_X(r);
        const float y = line.new_Y(r);
        int         match  = -1;
        int         nmatch = 0;
        for (const auto &tower : towers) {
            const bool on_tower = x >= tower.pos.x() - 1.f && x <= tower.pos.x() + tower.width + 1.f &&
                                  y >= tower.pos.y() - 1.f && y <= tower.pos.y() + tower.depth + 1.f;
            if (!on_tower)
                continue;
            match = int(tower.filament_id);
            ++nmatch;
        }
        if (nmatch == 1) {
            CHECK(match == last_tool);
            ++checked;
        }
    });
    CHECK(checked > 0);
}

TEST_CASE("Prime tower acceleration is emitted when set", "[WipeTower]")
{
    DynamicPrintConfig config = independent_tower_config();
    config.set_deserialize_strict({ { "prime_tower_acceleration", "500" },
                                    { "default_acceleration", "10000" },
                                    { "travel_acceleration", "10000" } });
    Print print;
    Model model;
    slice_prime_tower(config, print, model);
    const std::string out = gcode(print);
    int               last_accel    = 0;
    size_t            tower_blocks  = 0;
    std::istringstream ss(out);
    std::string        line;
    while (std::getline(ss, line)) {
        if (const auto at = line.find("M204 S"); at != std::string::npos)
            last_accel = std::atoi(line.c_str() + at + 6);
        else if (const auto at = line.find("M204 P"); at != std::string::npos)
            last_accel = std::atoi(line.c_str() + at + 6);
        else if (const auto at = line.find("ACCEL="); at != std::string::npos)
            last_accel = std::atoi(line.c_str() + at + 6);
        if (line.find("CP TOOLCHANGE WIPE") == std::string::npos)
            continue;
        CHECK(last_accel == 500);
        ++tower_blocks;
    }
    CHECK(tower_blocks > 0);
}

TEST_CASE("Independent prime towers track the full print height", "[WipeTower]")
{
    DynamicPrintConfig config = independent_tower_config();
    config.set_deserialize_strict({ { "layer_height", "0.2" },
                                    { "wipe_tower_no_sparse_layers", "0" } });
    Print print;
    Model model;
    init_print({ cube(30) }, print, model, config);
    print.apply(model, config);
    print.process();
    REQUIRE(print.is_step_done(psWipeTower));

    const PrintObject *object = print.objects().front();
    REQUIRE(object != nullptr);
    REQUIRE_FALSE(object->layers().empty());
    const double top_z     = object->layers().back()->print_z;
    const double layer_h   = config.opt_float("layer_height");

    std::array<double, 2> max_tower_z{ -1., -1. };
    for (const std::vector<WipeTower::ToolChangeResult> &layer : print.wipe_tower_data().tool_changes) {
        for (const WipeTower::ToolChangeResult &tcr : layer) {
            if (!tcr.has_tower_pos)
                continue;
            const int filament = int(tcr.tower_filament);
            REQUIRE(filament >= 0);
            REQUIRE(filament < 2);
            max_tower_z[filament] = std::max(max_tower_z[filament], double(tcr.print_z));
        }
    }
    for (const double z : max_tower_z)
        CHECK(z >= top_z - layer_h - 0.05);
}

TEST_CASE("Independent prime towers with no sparse layers stay shorter than the object", "[WipeTower]")
{
    DynamicPrintConfig config = independent_tower_config();
    config.set_deserialize_strict({ { "layer_height", "0.2" },
                                    { "wipe_tower_no_sparse_layers", "1" } });
    Print print;
    Model model;
    init_print({ cube(30) }, print, model, config);
    print.apply(model, config);
    print.process();
    REQUIRE(print.is_step_done(psWipeTower));

    const PrintObject *object = print.objects().front();
    REQUIRE(object != nullptr);
    REQUIRE_FALSE(object->layers().empty());
    const double top_z   = object->layers().back()->print_z;
    const double layer_h = config.opt_float("layer_height");

    for (const WipeTowerData::IndependentTower &tower : print.wipe_tower_data().independent_towers)
        CHECK(tower.height < top_z - layer_h - 0.05);
}

TEST_CASE("Independent rib towers at the bed edge stay inside the printable area", "[WipeTower]")
{
    DynamicPrintConfig config = independent_tower_config();
    config.set_deserialize_strict({ { "wipe_tower_wall_type", "rib" },
                                    { "wipe_tower_extra_rib_length", "10" },
                                    { "wipe_tower_rib_width", "8" },
                                    { "wipe_tower_fillet_wall", "1" },
                                    { "prime_tower_brim_width", "5" },
                                    { "prime_tower_width", "30" },
                                    { "printable_area", "0x0,200x0,200x200,0x200" } });
    config.set_key_value("independent_wipe_tower_x", new ConfigOptionFloatsNullable{ 160., 20. });
    config.set_key_value("independent_wipe_tower_y", new ConfigOptionFloatsNullable{ 160., 20. });
    Print print;
    Model model;
    REQUIRE_NOTHROW(slice_prime_tower(config, print, model));
    const Polygons bed = print.get_extruder_shared_printable_polygon();
    REQUIRE_FALSE(bed.empty());
    const BoundingBox bed_bb = get_extents(bed);
    REQUIRE_FALSE(print.wipe_tower_data().independent_towers.empty());
    for (const auto &tower : print.wipe_tower_data().independent_towers) {
        REQUIRE(tower.wipe_tower_mesh_data.has_value());
        Polygon fp = tower.wipe_tower_mesh_data->bottom;
        fp.translate(Point(scale_(tower.pos.x()), scale_(tower.pos.y())));
        const BoundingBox bb = get_extents(fp);
        CHECK(unscaled(bb.max.x()) <= unscaled(bed_bb.max.x()) + 0.2);
        CHECK(unscaled(bb.max.y()) <= unscaled(bed_bb.max.y()) + 0.2);
        CHECK(unscaled(bb.min.x()) >= unscaled(bed_bb.min.x()) - 0.2);
        CHECK(unscaled(bb.min.y()) >= unscaled(bed_bb.min.y()) - 0.2);
    }
    CHECK(print.validate().string.find("partially outside") == std::string::npos);
}
TEST_CASE("Only a cone wall gives the tower a stabilization cone", "[WipeTower]")
{
    // The cone angle stays in the config for every wall type, but only a cone wall prints the
    // cone. A 120 mm object makes the tower tall enough that a 30 degree cone would reach the
    // thin plate in front of the tower, which the real rectangle or rib tower stays clear of.
    const std::string wall_type = GENERATE("rectangle", "rib", "cone");
    DynamicPrintConfig config = tower_estimate_config(wall_type.c_str());
    config.set_deserialize_strict({ { "wipe_tower_type",       "type2" },
                                    { "wipe_tower_cone_angle", "30" },
                                    { "wipe_tower_x",          "30" },
                                    { "wipe_tower_y",          "80" },
                                    { "layer_height",          "0.3" } });

    TriangleMesh tall = make_cube(20., 20., 120.);
    tall.translate(150.f, 150.f, 0.f);
    TriangleMesh plate = make_cube(30., 32., 2.);
    plate.translate(40.f, 30.f, 0.f);
    const double plate_max_y = 30. + 32.;

    Print print;
    Model model;
    init_print({ std::move(tall), std::move(plate) }, print, model, config, nullptr, false);
    print.apply(model, config);
    print.process();
    REQUIRE(print.has_wipe_tower());

    const BoundingBox footprint(print.first_layer_wipe_tower_corners());
    INFO("wall type " << wall_type << ", tower depth " << print.wipe_tower_data().depth << ", footprint min y "
                      << unscaled(footprint.min.y()));
    if (wall_type == "cone") {
        CHECK(unscaled(footprint.min.y()) < plate_max_y);
        CHECK(print.get_conflict_result().has_value());
    } else {
        CHECK(unscaled(footprint.min.y()) > plate_max_y);
        CHECK_FALSE(print.get_conflict_result().has_value());
    }
}
