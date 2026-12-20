#include <algorithm>
#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Polyline.hpp"

#include <cctype>
#include <cmath>
#include <cstddef>
#include <limits>
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/PrintConfig.hpp"
#include <limits>
#include <map>
#include <math.h>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "test_helpers.hpp" // get access to init_print, etc

// Not self-contained: its inline constructor uses PrintObject, PrintRegion, SlicingParameters and
// Geometry, so it must follow the headers (pulled in via test_helpers.hpp) that define them.
#include "libslic3r/Support/SupportParameters.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Print.hpp"

using namespace Slic3r::Test;
using namespace Slic3r;

// Distinct layer Z heights carrying support interface extrusion.
static size_t support_interface_layer_count(const std::string &gcode)
{
    return layers_with_role(gcode, "support material interface").size();
}

// Distinct layer Z heights carrying support base extrusion. The base G-code label "support material"
// is a substring of "support material interface", so a base line is a support line that is not an
// interface line.
static size_t support_base_layer_count(const std::string &gcode)
{
    std::set<double> layers;
    GCodeReader parser;
    parser.parse_buffer(gcode, [&layers](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (! line.extruding(self)) return;
        const std::string_view comment = line.comment();
        if (comment.find("support material") != std::string_view::npos &&
            comment.find("interface") == std::string_view::npos)
            layers.insert(self.z());
    });
    return layers.size();
}

// Dominant support-interface fill direction per interface layer, in radians [0, pi). Uses the
// length-weighted axial mean (each segment angle doubled so a line and its reverse agree, then
// halved): the parallel infill lines reinforce while the surrounding perimeter cancels.
static std::map<double, double> interface_fill_angle_by_layer(const std::string &gcode)
{
    std::map<double, std::pair<double, double>> acc; // z -> summed length*(cos2a, sin2a)
    GCodeReader parser;
    parser.parse_buffer(gcode, [&acc](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (! line.extruding(self)) return;
        if (line.comment().find("support material interface") == std::string_view::npos) return;
        const double dx = line.dist_X(self), dy = line.dist_Y(self);
        const double len = std::hypot(dx, dy);
        if (len < 1e-6) return;
        const double a2 = 2.0 * std::atan2(dy, dx);
        auto &p = acc[self.z()];
        p.first  += len * std::cos(a2);
        p.second += len * std::sin(a2);
    });
    std::map<double, double> out;
    for (const auto &kv : acc) {
        double a = 0.5 * std::atan2(kv.second.second, kv.second.first);
        if (a < 0) a += M_PI;
        out[kv.first] = a;
    }
    return out;
}

// Acute angle (degrees) between two axial fill directions in [0, pi).
static double axial_angle_diff_deg(double a, double b)
{
    const double d = std::fmod(std::fabs(a - b), M_PI);
    return std::min(d, M_PI - d) * 180.0 / M_PI;
}

// Denser interface spacing yields more extruded length.
static double support_interface_extrusion_length(const std::string &gcode)
{
    double len = 0;
    GCodeReader parser;
    parser.parse_buffer(gcode, [&len](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (! line.extruding(self)) return;
        if (line.comment().find("support material interface") == std::string_view::npos) return;
        len += std::hypot(line.dist_X(self), line.dist_Y(self));
    });
    return len;
}

// A cap slab overhanging a base, joined by a central stem: the cap can only be supported by resting on the
// base, forcing a genuine bottom contact. A horizontal tunnel does not work here -- tree/organic can arch a
// branch in from the opening and avoid the floor entirely.
static TriangleMesh support_capital()
{
    TriangleMesh model = make_cube(40, 40, 2);                              // base  [0,40]x[0,40]x[0,2]
    TriangleMesh stem  = make_cube(8, 8, 12);   stem.translate(16, 16, 1);  // stem  centered, z 1..13
    TriangleMesh cap   = make_cube(40, 40, 2);  cap.translate(0, 0, 12);    // cap   z 12..14
    model.merge(stem);
    model.merge(cap);
    return model;
}

TEST_CASE("Normal support expansion does not reach across a thin wall", "[SupportMaterial][Regression]")
{
    // An open-bottomed 20 mm box: its lid overhangs inside the box only. A 0.4 mm wall is thinner than a growth step.
    const float wall = GENERATE(1.f, 0.4f);
    CAPTURE(wall);
    TriangleMesh box = make_cube(20, wall, 10);
    TriangleMesh back = make_cube(20, wall, 10), left = make_cube(wall, 20, 10), right = make_cube(wall, 20, 10), lid = make_cube(20, 20, 1);
    back.translate(0.f, 20.f - wall, 0.f);
    right.translate(20.f - wall, 0.f, 0.f);
    lid.translate(0.f, 0.f, 9.f);
    for (const TriangleMesh *part : { &back, &left, &right, &lid })
        box.merge(*part);

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",              1 },
        { "support_type",                "normal(auto)" },
        { "support_threshold_angle",     30 },
        { "support_on_build_plate_only", 0 },
        { "support_expansion",           3 },
    });
    Print print;
    Test::init_and_process_print({ box }, print, config);
    const PrintObject &object = *print.objects().front();
    BoundingBox footprint = get_extents(object.layers().front()->lslices);
    footprint.offset(scaled<coord_t>(0.1));

    // The first layer of support is widened on purpose.
    Points points;
    for (size_t idx = 1; idx < object.support_layers().size(); ++idx)
        object.support_layers()[idx]->support_fills.collect_points(points);
    REQUIRE_FALSE(points.empty());
    CHECK(std::none_of(points.begin(), points.end(), [&footprint](const Point &pt) { return !footprint.contains(pt); }));
}

TEST_CASE("Top support interfaces cover an overhang with a synchronized variable layer gap", "[SupportMaterial][Regression]")
{
    const bool independent = GENERATE(false, true);
    const bool variable = GENERATE(false, true);
    const double top_gap = GENERATE(0.0, 0.2);
    CAPTURE(independent, variable, top_gap);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",                  1 },
        { "support_type",                    "normal(auto)" },
        { "layer_height",                    0.2 },
        { "initial_layer_print_height",      0.2 },
        { "independent_support_layer_height", independent },
        { "support_on_build_plate_only",     0 },
        { "support_top_z_distance",          top_gap },
        { "support_bottom_z_distance",       0.2 },
        { "support_object_xy_distance",      0.35 },
        { "support_interface_spacing",       0.0 },
        { "support_interface_top_layers",    2 },
        { "support_interface_bottom_layers", 0 },
        { "gcode_comments",                  true },
    });
    Print print;
    Model model;
    init_print({ support_capital() }, print, model, config);
    if (variable) {
        // Below the overhang at Z=12, 0.16 mm layers round the nominal 0.2 mm
        // synchronized gap down. No material painting is involved.
        model.objects.front()->layer_height_profile.set(std::vector<coordf_t>{
            0.0, 0.2, 1.6, 0.2, 1.6, 0.16, 14.0, 0.16,
        });
        print.apply(model, config);
    }
    print.process();
    const PrintObject &object = *print.objects().front();
    REQUIRE(!object.support_layers().empty());
    const SupportLayer &contact = *object.support_layers().back();
    REQUIRE(contact.print_z <= 12.0 + EPSILON);
    REQUIRE(contact.print_z > 11.5);
    Polygons coverage;
    Polygons footprint;
    const ExtrusionEntityCollection fills = contact.support_fills.flatten();
    for (const ExtrusionEntity *entity : fills.entities)
        if (entity->role() == erSupportMaterialInterface) {
            entity->polygons_covered_by_spacing(coverage, 0.f);
            entity->polygons_covered_by_width(footprint, 0.f);
        }
    const auto &layers = object.layers();
    const auto wall_layer = std::find_if(layers.begin(), layers.end(), [&contact](const Layer *layer) {
        return layer->bottom_z() < contact.print_z - EPSILON && layer->print_z >= contact.print_z - EPSILON;
    });
    REQUIRE(wall_layer != layers.end());
    REQUIRE(intersection(footprint, to_polygons((*wall_layer)->lslices)).empty());
    if (top_gap > 0.0) {
        const auto next_layer = std::find_if(layers.begin(), layers.end(), [&contact](const Layer *layer) {
            return layer->bottom_z() >= contact.print_z - EPSILON;
        });
        REQUIRE(next_layer != layers.end());
        REQUIRE(intersection(footprint, to_polygons((*next_layer)->lslices)).empty());
    }
    // Check interior areas on both sides of the stem, away from the XY gap.
    const BoundingBox bounds = get_extents(object.layers().back()->lslices);
    const Point center = bounds.center();
    for (double x : {-10.0, 10.0}) {
        const Point lower = center + Point::new_scale(x - 2.0, -2.0);
        const Point upper = center + Point::new_scale(x + 2.0, 2.0);
        const Polygon target({lower, Point(upper.x(), lower.y()), upper, Point(lower.x(), upper.y())});
        CAPTURE(x, contact.print_z);
        REQUIRE(area(intersection(Polygons{target}, coverage)) > 0.9 * target.area());
    }
}

TEST_CASE("Top support interfaces keep clearance below expanding overhang walls", "[SupportMaterial][Regression]")
{
    const bool independent = GENERATE(false, true);
    const bool variable = GENERATE(false, true);
    const double top_gap = 0.2;
    const double object_height = variable ? 0.16 : 0.2;
    const double effective_gap = independent ? top_gap : std::round(top_gap / object_height) * object_height;
    TriangleMesh mesh = make_cube(40, 40, 2);
    TriangleMesh overhang = make_pyramid(30, 6);
    overhang.rotate_x(float(M_PI));
    overhang.translate(20, 20, 7);
    mesh.merge(overhang);

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",                  1 },
        { "support_type",                    "normal(auto)" },
        { "layer_height",                    0.2 },
        { "initial_layer_print_height",      0.2 },
        { "independent_support_layer_height", independent },
        { "support_on_build_plate_only",     0 },
        { "support_top_z_distance",          top_gap },
        { "support_bottom_z_distance",       0.2 },
        { "support_object_xy_distance",      0.35 },
        { "support_interface_top_layers",    2 },
        { "support_interface_bottom_layers", 0 },
        { "thick_bridges",                   false },
    });
    Print print;
    Model model;
    init_print({ mesh }, print, model, config);
    if (variable) {
        model.objects.front()->layer_height_profile.set(std::vector<coordf_t>{
            0.0, 0.2, 1.6, 0.2, 1.6, object_height, 7.0, object_height,
        });
        print.apply(model, config);
    }
    print.process();
    const PrintObject &object = *print.objects().front();
    size_t checked_layers = 0;
    for (const SupportLayer *support : object.support_layers()) {
        if (support->print_z <= 3.0 || support->print_z >= 6.5)
            continue;
        Polygons footprint;
        const ExtrusionEntityCollection fills = support->support_fills.flatten();
        for (const ExtrusionEntity *entity : fills.entities)
            if (entity->role() == erSupportMaterialInterface)
                entity->polygons_covered_by_width(footprint, 0.f);
        if (footprint.empty())
            continue;
        for (const Layer *layer : object.layers()) {
            if (layer->bottom_z() >= support->print_z - EPSILON &&
                layer->bottom_z() < support->print_z + effective_gap - EPSILON) {
                ++checked_layers;
                CAPTURE(independent, variable, support->print_z, layer->bottom_z(), effective_gap);
                REQUIRE(intersection(footprint, to_polygons(layer->lslices)).empty());
            }
        }
    }
    REQUIRE(checked_layers > 0);
}

TEST_CASE("Top support interfaces keep clearance when clamped to the first layer", "[SupportMaterial][Regression]")
{
    TriangleMesh mesh = make_pyramid(30, 6);
    mesh.rotate_x(float(M_PI));
    mesh.translate(15, 15, 6);
    Print print;
    init_and_process_print({ mesh }, print, {
        { "enable_support",                  1 },
        { "support_type",                    "normal(auto)" },
        { "layer_height",                    0.28 },
        { "initial_layer_print_height",      0.2 },
        { "independent_support_layer_height", false },
        { "support_top_z_distance",          0.2 },
        { "support_object_xy_distance",      0.35 },
        { "support_interface_top_layers",    2 },
        { "support_interface_bottom_layers", 0 },
        { "thick_bridges",                   false },
    });
    const PrintObject &object = *print.objects().front();
    REQUIRE(!object.support_layers().empty());
    const SupportLayer &first = *object.support_layers().front();
    REQUIRE_THAT(first.print_z, Catch::Matchers::WithinAbs(0.2, EPSILON));
    REQUIRE(object.layers().size() > 1);
    Polygons footprint;
    const ExtrusionEntityCollection fills = first.support_fills.flatten();
    for (const ExtrusionEntity *entity : fills.entities)
        if (entity->role() == erSupportMaterialInterface)
            entity->polygons_covered_by_width(footprint, 0.f);
    REQUIRE(intersection(footprint, to_polygons(object.layers()[1]->lslices)).empty());
}

TEST_CASE("A grid support column keeps its fill lines below a distant lower support", "[SupportMaterial][Regression]")
{
    // Two roofs on poles, 56 mm apart along Y: a low one and a high one. Below the low roof the support of a layer
    // spans both, above it only the column under the high roof. The grid cells of the column must not move with
    // the extents of the layer's support: its edge cells end 5 units past a fill line, and a cell that moved
    // further than that loses the line.
    TriangleMesh model     = make_cube(4, 4, 6);
    TriangleMesh low_roof  = make_cube(16, 10, 1);  low_roof.translate(4, 0, 5);
    TriangleMesh high_pole = make_cube(4, 4, 30);   high_pole.translate(0, 62, 0);
    TriangleMesh high_roof = make_cube(16, 16, 1);  high_roof.translate(4, 56, 29);
    for (const TriangleMesh *part : { &low_roof, &high_pole, &high_roof })
        model.merge(*part);

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",                1 },
        { "support_type",                  "normal(auto)" },
        { "support_style",                 "grid" },
        { "layer_height",                  0.16 },
        { "support_line_width",            0.44 },
        { "support_base_pattern_spacing",  2.5 },
        { "independent_support_layer_height", false },
    });
    Print print;
    Test::init_and_process_print({ model }, print, config);
    const PrintObject &object = *print.objects().front();

    const coord_t column_y_min = get_extents(object.layers().back()->lslices).min.y() - scaled<coord_t>(8.);
    // Lowest fill line of the column under the high roof, per support layer.
    auto lowest_column_line = [&object, column_y_min](double z_min, double z_max) {
        std::set<coord_t> lowest;
        for (const SupportLayer *layer : object.support_layers())
            if (layer->print_z > z_min && layer->print_z < z_max) {
                Points points;
                layer->support_fills.collect_points(points);
                coord_t y = std::numeric_limits<coord_t>::max();
                for (const Point &pt : points)
                    if (pt.y() > column_y_min)
                        y = std::min(y, pt.y());
                lowest.insert(y);
            }
        return lowest;
    };
    const std::set<coord_t> beside_low_support = lowest_column_line(1., 4.);
    const std::set<coord_t> above_low_support  = lowest_column_line(8., 25.);
    REQUIRE(beside_low_support.size() == 1);
    REQUIRE(above_low_support.size() == 1);
    REQUIRE(*above_low_support.begin() != std::numeric_limits<coord_t>::max());
    // Up to 2 units for rounding. Before the fix the cells were 8 units apart.
    CHECK(std::abs(*beside_low_support.begin() - *above_low_support.begin()) <= 2);
}

TEST_CASE("Three raft layers are created", "[SupportMaterial]")
{
	Slic3r::Print print;
	Slic3r::Test::init_and_process_print({ cube(20) }, print, {
        { "enable_support", 1 },
        { "raft_layers",    3 }
		});
    REQUIRE(print.objects().front()->support_layers().size() == 3);
}

TEST_CASE("Enforced support layers are generated", "[SupportMaterial]")
{
    // enforce_support_layers forces support on the first N layers even with support off.
    Slic3r::Print baseline;
    Slic3r::Test::init_and_process_print({ TestMesh::overhang }, baseline, {
        { "enable_support",         0 },
        { "enforce_support_layers", 0 }
    });
    REQUIRE(baseline.objects().front()->support_layers().empty());

    Slic3r::Print enforced;
    Slic3r::Test::init_and_process_print({ TestMesh::overhang }, enforced, {
        { "enable_support",         0 },
        { "enforce_support_layers", 100 }
    });
    REQUIRE(enforced.objects().front()->support_layers().size() > 0);
}

// Support-needed statuses raised while slicing support_capital() with support off. The CLI lists these
// in result.json and fails on them under --strict. Collected under a lock: generate_support_material()
// runs on TBB workers.
static std::vector<PrintBase::SlicingStatus> support_needed_statuses(bool no_check)
{
    Slic3r::Print print;
    Slic3r::Model model;
    Slic3r::Test::init_print({ support_capital() }, print, model, {
        { "enable_support",         0 },
        { "enforce_support_layers", 0 }
    });
    print.set_no_check_flag(no_check);

    std::mutex mutex;
    std::vector<PrintBase::SlicingStatus> statuses;
    print.set_status_callback([&mutex, &statuses](const PrintBase::SlicingStatus &status) {
        if (status.message_type != PrintStateBase::SlicingNeedSupportOn)
            return;
        std::lock_guard<std::mutex> lock(mutex);
        statuses.push_back(status);
    });
    print.process();
    return statuses;
}

TEST_CASE("An overhang sliced with support off reports that support is needed", "[SupportMaterial]")
{
    // The 40mm cap reaches ~22mm past its 8mm stem, beyond the 6mm cantilever limit of
    // PrintObject::is_support_necessary().
    const std::vector<PrintBase::SlicingStatus> statuses = support_needed_statuses(false);
    REQUIRE(! statuses.empty());
    for (const PrintBase::SlicingStatus &status : statuses) {
        // The CLI only considers step warnings (warning_step != -1), and --strict only NON_CRITICAL ones.
        CHECK(status.warning_level == PrintStateBase::WarningLevel::NON_CRITICAL);
        CHECK(status.warning_step != -1);
    }
}

TEST_CASE("The no-check flag skips the support-needed check", "[SupportMaterial]")
{
    CHECK(support_needed_statuses(true).empty());
}

SCENARIO("Support layer Z honors contact distance", "[SupportMaterial]")
{
    // Box h = 20mm, hole bottom at 5mm, hole height 10mm (top edge at 15mm).
    TriangleMesh mesh = Slic3r::Test::mesh(Slic3r::Test::TestMesh::cube_with_hole);
    mesh.rotate_x(float(M_PI / 2));

	auto check = [](Slic3r::Print &print, bool &first_support_layer_height_ok, bool &layer_height_minimum_ok, bool &layer_height_maximum_ok)
	{
        ConstSupportLayerPtrsAdaptor support_layers = print.objects().front()->support_layers();

		first_support_layer_height_ok = support_layers.front()->print_z == print.config().initial_layer_print_height.value;

		layer_height_minimum_ok = true;
		layer_height_maximum_ok = true;
		double min_layer_height = print.config().min_layer_height.values.front();
		double max_layer_height = print.config().nozzle_diameter.values.front();
		if (print.config().max_layer_height.values.front() > EPSILON)
			max_layer_height = std::min(max_layer_height, print.config().max_layer_height.values.front());
		for (size_t i = 1; i < support_layers.size(); ++ i) {
			if (support_layers[i]->print_z - support_layers[i - 1]->print_z < min_layer_height - EPSILON)
				layer_height_minimum_ok = false;
			if (support_layers[i]->print_z - support_layers[i - 1]->print_z > max_layer_height + EPSILON)
				layer_height_maximum_ok = false;
		}
	};

    GIVEN("A print object having one modelObject") {
        WHEN("Layer height = 0.2 and first layer height = 0.4") {
			Slic3r::Print print;
			Slic3r::Test::init_and_process_print({ mesh }, print, {
                { "enable_support",             1 },
                { "layer_height",               0.2 },
                { "initial_layer_print_height", 0.4 },
                { "dont_support_bridges",       false },
			});
			bool first_layer_ok, layer_min_ok, layer_max_ok;
            check(print, first_layer_ok, layer_min_ok, layer_max_ok);
            THEN("First layer height is honored")			{ REQUIRE(first_layer_ok == true); }
            THEN("No null or negative support layers")		{ REQUIRE(layer_min_ok == true); }
            THEN("No layers thicker than nozzle diameter")	{ REQUIRE(layer_max_ok == true); }
        }
        WHEN("Layer height = 0.2 and first layer height = 0.3") {
			Slic3r::Print print;
			Slic3r::Test::init_and_process_print({ mesh }, print, {
                { "enable_support",             1 },
                { "layer_height",               0.2 },
                { "initial_layer_print_height", 0.3 },
                { "dont_support_bridges",       false },
            });
            bool first_layer_ok, layer_min_ok, layer_max_ok;
            check(print, first_layer_ok, layer_min_ok, layer_max_ok);
            THEN("First layer height is honored")			{ REQUIRE(first_layer_ok == true); }
            THEN("No null or negative support layers")		{ REQUIRE(layer_min_ok == true); }
            THEN("No layers thicker than nozzle diameter")	{ REQUIRE(layer_max_ok == true); }
        }
    }
}

// extrude_support once held a `static` lambda capturing `this`, so a second export in the
// same process dereferenced a returned stack frame (ASan: stack-use-after-return).
TEST_CASE("Support G-code emission survives a second slice in the same process", "[SupportMaterial][Regression]")
{
    const std::string first = slice({ TestMesh::overhang }, { { "enable_support", 1 } });
    REQUIRE(! layers_with_role(first, "support").empty());

    const std::string second = slice({ TestMesh::overhang }, { { "enable_support", 1 } });
    REQUIRE(! layers_with_role(second, "support").empty());
}

// True when any support extrusion anywhere in the object is an ironing pass.
static bool has_support_ironing(const Print &print)
{
    for (const SupportLayer *layer : print.objects().front()->support_layers())
        for (const ExtrusionEntity *entity : layer->support_fills.flatten().entities)
            if (entity->role() == erIroning)
                return true;
    return false;
}

static bool support_layer_has_role(const SupportLayer &layer, ExtrusionRole role)
{
    for (const ExtrusionEntity *entity : layer.support_fills.flatten().entities)
        if (entity->role() == role)
            return true;
    return false;
}

// print_z of every support layer that carries an extrusion of the given role.
static std::vector<double> support_layers_with_role(const Print &print, ExtrusionRole role)
{
    std::vector<double> zs;
    for (const SupportLayer *layer : print.objects().front()->support_layers())
        if (support_layer_has_role(*layer, role))
            zs.push_back(layer->print_z);
    return zs;
}

TEST_CASE("Support interface ironing irons the top interface layer of normal tree styles", "[SupportMaterial]")
{
    const std::string style = GENERATE("tree_slim", "tree_strong", "tree_hybrid");
    const int top_layers = GENERATE(1, 2, 3);
    CAPTURE(style, top_layers);

    Slic3r::Print print;
    Slic3r::Test::init_and_process_print({ TestMesh::overhang }, print, {
        { "enable_support",               1 },
        { "support_type",                 "tree(auto)" },
        { "support_style",                style },
        { "support_interface_top_layers", top_layers },
        { "support_ironing",              1 }
    });

    REQUIRE(has_support_ironing(print));
    // The ironed surface is the one that touches the model, so only the topmost interface layer is ironed.
    const std::vector<double> interface_zs = support_layers_with_role(print, erSupportMaterialInterface);
    REQUIRE(! interface_zs.empty());
    const double top_interface_z = *std::max_element(interface_zs.begin(), interface_zs.end());
    for (const double ironed_z : support_layers_with_role(print, erIroning)) {
        CAPTURE(ironed_z, top_interface_z);
        REQUIRE_THAT(ironed_z, Catch::Matchers::WithinAbs(top_interface_z, 1e-6));
    }
}

TEST_CASE("Support interface ironing irons the raft top of normal tree styles", "[SupportMaterial]")
{
    const std::string style = GENERATE("tree_slim", "tree_strong", "tree_hybrid");
    const size_t raft_layers = 3;
    const int raft_expansion = 2;
    CAPTURE(style);

    Slic3r::Print print;
    Slic3r::Test::init_and_process_print({ TestMesh::overhang }, print, {
        { "enable_support",               1 },
        { "support_type",                 "tree(auto)" },
        { "support_style",                style },
        { "support_interface_top_layers", 2 },
        { "raft_layers",                  int(raft_layers) },
        { "raft_first_layer_expansion",   raft_expansion },
        { "support_ironing",              1 }
    });

    // Only the raft layer the object sits on is ironed, like the organic support does.
    const auto layers = print.objects().front()->support_layers();
    REQUIRE(layers.size() > raft_layers);
    for (size_t i = 0; i < raft_layers; ++i) {
        CAPTURE(i);
        if (i + 1 == raft_layers)
            REQUIRE(support_layer_has_role(*layers[i], erIroning));
        else
            REQUIRE_FALSE(support_layer_has_role(*layers[i], erIroning));
    }

    // The ironing stays under the object and its raft expansion, not over the rest of the raft interface.
    BoundingBox allowed = get_extents(print.objects().front()->layers().front()->lslices);
    allowed.offset(scale_(raft_expansion) + SCALED_EPSILON);
    for (const ExtrusionEntity *entity : layers[raft_layers - 1]->support_fills.flatten().entities) {
        if (entity->role() != erIroning)
            continue;
        const BoundingBox ironed = entity->as_polyline().bounding_box();
        REQUIRE(allowed.contains(ironed.min));
        REQUIRE(allowed.contains(ironed.max));
    }
}

// Total length of the support interface extrusions of the object.
static double support_interface_length(const Print &print)
{
    double length = 0.;
    for (const SupportLayer *layer : print.objects().front()->support_layers())
        for (const ExtrusionEntity *entity : layer->support_fills.flatten().entities)
            if (entity->role() == erSupportMaterialInterface)
                length += entity->length();
    return length;
}

TEST_CASE("Support interface ironing fills the roof solid even with a wide interface spacing", "[SupportMaterial]")
{
    const std::string style = GENERATE("tree_slim", "tree_strong", "tree_hybrid");
    CAPTURE(style);

    auto interface_length = [&](int ironing) {
        Slic3r::Print print;
        Slic3r::Test::init_and_process_print({ TestMesh::overhang }, print, {
            { "enable_support",               1 },
            { "support_type",                 "tree(auto)" },
            { "support_style",                style },
            { "support_interface_top_layers", 2 },
            { "support_interface_spacing",    2 },
            { "support_ironing",              ironing }
        });
        return support_interface_length(print);
    };

    // Ironing turns the spaced out roof into a solid one, which needs far more extrusion.
    REQUIRE(interface_length(1) > 1.5 * interface_length(0));
}

// Total length of the support interface extrusions in the raft layers.
static double raft_interface_length(const Print &print, size_t raft_layers)
{
    double length = 0.;
    const auto &layers = print.objects().front()->support_layers();
    for (size_t i = 0; i < raft_layers && i < layers.size(); ++i)
        for (const ExtrusionEntity *entity : layers[i]->support_fills.flatten().entities)
            if (entity->role() == erSupportMaterialInterface)
                length += entity->length();
    return length;
}

TEST_CASE("Support interface ironing fills the raft top solid even with a wide interface spacing", "[SupportMaterial]")
{
    const std::string style = GENERATE("tree_slim", "tree_strong", "tree_hybrid");
    const size_t raft_layers = 3;
    CAPTURE(style);

    auto interface_length = [&](int ironing) {
        Slic3r::Print print;
        Slic3r::Test::init_and_process_print({ TestMesh::overhang }, print, {
            { "enable_support",               1 },
            { "support_type",                 "tree(auto)" },
            { "support_style",                style },
            { "support_interface_top_layers", 2 },
            { "support_interface_spacing",    2 },
            { "raft_layers",                  int(raft_layers) },
            { "support_ironing",              ironing }
        });
        return raft_interface_length(print, raft_layers);
    };

    // The raft interface under the ironing is solid when ironing is on, so it needs far more extrusion.
    REQUIRE(interface_length(1) > 1.5 * interface_length(0));
}

TEST_CASE("Support interface ironing off produces no ironing for normal tree styles", "[SupportMaterial]")
{
    const std::string style = GENERATE("tree_slim", "tree_strong", "tree_hybrid");
    CAPTURE(style);

    Slic3r::Print print;
    Slic3r::Test::init_and_process_print({ TestMesh::overhang }, print, {
        { "enable_support",               1 },
        { "support_type",                 "tree(auto)" },
        { "support_style",                style },
        { "support_interface_top_layers", 2 },
        { "support_ironing",              0 }
    });

    REQUIRE_FALSE(has_support_ironing(print));
}

// Regression guard: Organic already ironed its roof before this change; must keep doing so.
TEST_CASE("Support interface ironing still irons the roof of organic tree support", "[SupportMaterial][Regression]")
{
    Slic3r::Print print;
    Slic3r::Test::init_and_process_print({ TestMesh::overhang }, print, {
        { "enable_support",               1 },
        { "support_type",                 "tree(auto)" },
        { "support_style",                "organic" },
        { "support_interface_top_layers", 2 },
        { "support_ironing",              1 }
    });

    REQUIRE(has_support_ironing(print));
}

TEST_CASE("Support interface ironing reaches the g-code for tree slim support", "[SupportMaterial]")
{
    const std::string gcode = Slic3r::Test::slice({ TestMesh::overhang }, {
        { "enable_support",               1 },
        { "support_type",                 "tree(auto)" },
        { "support_style",                "tree_slim" },
        { "support_interface_top_layers", 2 },
        { "support_ironing",              1 }
    });

    REQUIRE(! Slic3r::Test::layers_with_role(gcode, "support ironing").empty());
}

TEST_CASE("Build-plate-only support excludes a support enforcer on the model", "[SupportMaterial][Regression]")
{
    const bool build_plate_only = GENERATE(false, true);
    CAPTURE(build_plate_only);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",              1 },
        { "support_type",                "normal(manual)" },
        { "support_on_build_plate_only", build_plate_only },
        { "layer_height",                0.2 },
    });

    Print print;
    Model model;
    init_print({ support_capital() }, print, model, config, nullptr, false);

    // This enforcer is under the cap but above the broad printed base. Without
    // the build-plate restriction it creates support that starts on the base.
    TriangleMesh enforcer = make_cube(4, 4, 4);
    enforcer.translate(4, 4, 10);
    model.objects.front()->add_volume(std::move(enforcer), ModelVolumeType::SUPPORT_ENFORCER);
    print.apply(model, config);
    print.process();

    bool has_support = false;
    for (const SupportLayer *layer : print.objects().front()->support_layers())
        has_support |= !layer->support_fills.entities.empty();
    REQUIRE(has_support == !build_plate_only);
}

// The contact layer counts toward the configured interface layer count, so N configured top
// interface layers produce exactly N interface layers, not N+1.
TEST_CASE("Support top interface layer count matches the configured value", "[SupportMaterial]")
{
    const int top = GENERATE(1, 2, 3, 4, 6);
    const std::string g = slice({ TestMesh::overhang }, {
        { "enable_support",                  1 },
        { "layer_height",                    0.2 },
        { "support_on_build_plate_only",     1 },
        { "support_interface_top_layers",    top },
        { "support_interface_bottom_layers", 0 },
    });
    CAPTURE(top);
    REQUIRE(support_base_layer_count(g)      > 0);          // support actually formed
    REQUIRE(support_interface_layer_count(g) == size_t(top));
}

// A rotated cube-with-hole is a horizontal tunnel whose ceiling and floor both receive support, so top
// and bottom interfaces can be exercised independently (the floor is the bottom contact).
static TriangleMesh support_tunnel()
{
    TriangleMesh tunnel = Slic3r::Test::mesh(TestMesh::cube_with_hole);
    tunnel.rotate_x(float(M_PI / 2));
    return tunnel;
}

static size_t tunnel_interface_layers(const TriangleMesh &tunnel, int top, int bottom)
{
    const std::string g = slice({ tunnel }, {
        { "enable_support",                  1 },
        { "layer_height",                    0.2 },
        { "support_on_build_plate_only",     0 },
        { "support_interface_top_layers",    top },
        { "support_interface_bottom_layers", bottom },
    });
    REQUIRE(support_base_layer_count(g) > 0); // support actually formed
    return support_interface_layer_count(g);
}

TEST_CASE("No support interface is generated when neither top nor bottom is configured", "[SupportMaterial]")
{
    REQUIRE(tunnel_interface_layers(support_tunnel(), 0, 0) == 0);
}

TEST_CASE("Bottom interface layer count matches its setting with top interface off", "[SupportMaterial]")
{
    const int bottom = GENERATE(1, 3, 6);
    CAPTURE(bottom);
    REQUIRE(tunnel_interface_layers(support_tunnel(), 0, bottom) == size_t(bottom));
}

TEST_CASE("Bottom support interfaces survive a zero contact gap", "[SupportMaterial][Regression]")
{
    const bool independent = GENERATE(false, true);
    const double top_gap = GENERATE(0.0, 0.2);
    CAPTURE(independent, top_gap);
    const std::string g = slice({ support_tunnel() }, {
        { "enable_support",                  1 },
        { "support_type",                    "normal(auto)" },
        { "layer_height",                    0.2 },
        { "initial_layer_print_height",      0.2 },
        { "independent_support_layer_height", independent },
        { "support_on_build_plate_only",     0 },
        { "support_top_z_distance",          top_gap },
        { "support_bottom_z_distance",       0.0 },
        { "support_interface_top_layers",    0 },
        { "support_interface_bottom_layers", 2 },
    });
    REQUIRE(support_base_layer_count(g) > 0);
    REQUIRE(support_interface_layer_count(g) == 2);
}

TEST_CASE("Synchronized bottom support interfaces survive a rounded variable layer gap", "[SupportMaterial][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",                  1 },
        { "support_type",                    "normal(auto)" },
        { "layer_height",                    0.2 },
        { "initial_layer_print_height",      0.2 },
        { "independent_support_layer_height", false },
        { "support_on_build_plate_only",     0 },
        { "support_top_z_distance",          0.2 },
        { "support_bottom_z_distance",       0.2 },
        { "support_interface_top_layers",    0 },
        { "support_interface_bottom_layers", 2 },
        { "gcode_comments",                  true },
    });
    Print print;
    Model model;
    init_print({ support_capital() }, print, model, config);
    // The first layer above the 2 mm base is 0.16 mm high, so a synchronized
    // 0.2 mm gap rounds down and must still exclude the supporting surface.
    model.objects.front()->layer_height_profile.set(std::vector<coordf_t>{
        0.0, 0.2, 2.0, 0.2, 2.0, 0.16, 2.16, 0.16, 2.16, 0.2, 14.0, 0.2,
    });
    print.apply(model, config);
    const std::string g = gcode(print);
    const auto &layers = print.objects().front()->layers();
    REQUIRE(std::any_of(layers.begin(), layers.end(), [](const Layer *layer) {
        return std::abs(layer->print_z - 2.16) < EPSILON;
    }));
    REQUIRE(support_interface_layer_count(g) == 2);
}

TEST_CASE("Bottom support interfaces keep clearance from expanding overhang walls", "[SupportMaterial][Regression]")
{
    TriangleMesh mesh = make_cube(40, 40, 2);
    TriangleMesh overhang = make_pyramid(30, 6);
    overhang.rotate_x(float(M_PI));
    overhang.translate(20, 20, 7);
    mesh.merge(overhang);

    Print print;
    init_and_process_print({ mesh }, print, {
        { "enable_support",                  1 },
        { "support_type",                    "normal(auto)" },
        { "layer_height",                    0.2 },
        { "initial_layer_print_height",      0.2 },
        { "independent_support_layer_height", true },
        { "support_on_build_plate_only",     0 },
        { "support_top_z_distance",          0.2 },
        { "support_bottom_z_distance",       0.2 },
        { "support_object_xy_distance",      0.35 },
        { "support_interface_top_layers",    0 },
        { "support_interface_bottom_layers", 2 },
    });
    const PrintObject &object = *print.objects().front();
    size_t interface_layers = 0;
    size_t checked_layers = 0;
    for (const SupportLayer *support : object.support_layers()) {
        if (support->print_z <= 2.0 || support->print_z > 3.0)
            continue;
        Polygons interface_polygons;
        const ExtrusionEntityCollection fills = support->support_fills.flatten();
        for (const ExtrusionEntity *entity : fills.entities)
            if (entity->role() == erSupportMaterialInterface)
                entity->polygons_covered_by_width(interface_polygons, 0.f);
        if (interface_polygons.empty())
            continue;
        ++interface_layers;
        for (const Layer *layer : object.layers()) {
            if (layer->bottom_z() < support->print_z - EPSILON && layer->print_z >= support->print_z - EPSILON) {
                ++checked_layers;
                CAPTURE(support->print_z);
                REQUIRE(intersection(interface_polygons, to_polygons(layer->lslices)).empty());
            }
        }
    }
    REQUIRE(interface_layers > 0);
    REQUIRE(checked_layers == interface_layers);
}

// support_interface_bottom_layers = -1 means "same as top".
TEST_CASE("Support interface bottom layers default to the top layer count", "[SupportMaterial]")
{
    const TriangleMesh tunnel = support_tunnel();
    REQUIRE(tunnel_interface_layers(tunnel, 0, -1) == tunnel_interface_layers(tunnel, 0, 0));
    REQUIRE(tunnel_interface_layers(tunnel, 3, -1) == tunnel_interface_layers(tunnel, 3, 3));
}

TEST_CASE("Default support still emits base and interface material", "[SupportMaterial][Regression]")
{
    const std::string g = slice({ TestMesh::overhang }, { { "enable_support", 1 } });
    REQUIRE(support_base_layer_count(g)      > 0);
    REQUIRE(support_interface_layer_count(g) > 0);
}

// Organic runs TreeSupport3D + TreeModelVolumes, the others the classic TreeSupport.cpp path.
TEST_CASE("Every tree support style produces base and interface material", "[SupportMaterial]")
{
    const char *style = GENERATE("organic", "tree_slim", "tree_strong", "tree_hybrid");
    INFO("style=" << style);
    const std::string g = slice({ TestMesh::overhang }, {
        { "enable_support",               1 },
        { "layer_height",                 0.2 },
        { "support_type",                 "tree(auto)" },
        { "support_style",                style },
        { "support_interface_top_layers", 3 },
    });
    CHECK(support_base_layer_count(g)      > 0);
    CHECK(support_interface_layer_count(g) > 0);
}

TEST_CASE("Raft interface angle alternates by 45 degrees per interface id", "[SupportMaterial]")
{
    Slic3r::Print print;
    Slic3r::Test::init_and_process_print({ TestMesh::overhang }, print, { { "enable_support", 1 } });
    SupportParameters sp(*print.objects().front());
    sp.raft_angle_interface = 0.5f;
    REQUIRE_THAT(sp.raft_interface_angle(0), Catch::Matchers::WithinAbs(0.5 + M_PI / 4., 1e-6));
    REQUIRE_THAT(sp.raft_interface_angle(1), Catch::Matchers::WithinAbs(0.5 - M_PI / 4., 1e-6));
}

// The angle inputs are overwritten directly, so the pattern-to-angle mapping is checked
// independently of the sliced object's configuration.
TEST_CASE("Support interface fill angle follows the configured interface pattern", "[SupportMaterial]")
{
    Slic3r::Print print;
    Slic3r::Test::init_and_process_print({ TestMesh::overhang }, print, { { "enable_support", 1 } });
    SupportParameters sp(*print.objects().front());
    sp.interface_angle = 0.3f;
    sp.base_angle      = 1.1f;
    const double tol   = 1e-6;

    SECTION("Rectilinear shifts the interface angle by -45deg for snug support") {
        sp.support_interface_pattern = smipRectilinear;
        sp.support_style             = smsSnug;
        REQUIRE_THAT(sp.support_interface_angle(0), Catch::Matchers::WithinAbs(sp.interface_angle - M_PI_4, tol));
        REQUIRE_THAT(sp.support_interface_angle(3), Catch::Matchers::WithinAbs(sp.interface_angle - M_PI_4, tol));
    }
    SECTION("Rectilinear leaves the interface angle alone for the other styles") {
        sp.support_interface_pattern = smipRectilinear;
        sp.support_style             = smsGrid;
        REQUIRE_THAT(sp.support_interface_angle(0), Catch::Matchers::WithinAbs(sp.interface_angle, tol));
    }
    SECTION("Rectilinear interlaced alternates -/+45deg by interface id parity") {
        sp.support_interface_pattern = smipRectilinearInterlaced;
        REQUIRE_THAT(sp.support_interface_angle(0), Catch::Matchers::WithinAbs(sp.interface_angle - M_PI_4, tol));
        REQUIRE_THAT(sp.support_interface_angle(1), Catch::Matchers::WithinAbs(sp.interface_angle + M_PI_4, tol));
    }
    SECTION("Grid uses the base angle") {
        sp.support_interface_pattern = smipGrid;
        REQUIRE_THAT(sp.support_interface_angle(0), Catch::Matchers::WithinAbs(sp.base_angle, tol));
    }
    SECTION("Auto and concentric use the interface angle unchanged") {
        sp.support_interface_pattern = smipAuto;
        REQUIRE_THAT(sp.support_interface_angle(0), Catch::Matchers::WithinAbs(sp.interface_angle, tol));
        sp.support_interface_pattern = smipConcentric;
        REQUIRE_THAT(sp.support_interface_angle(0), Catch::Matchers::WithinAbs(sp.interface_angle, tol));
    }
}

// End-to-end that the pattern reaches the emitted fill, not just support_interface_angle().
TEST_CASE("Interlaced support interface alternates fill angle while rectilinear does not", "[SupportMaterial]")
{
    auto interface_angles = [](const char *pattern) {
        std::vector<double> a;
        for (const auto &kv : interface_fill_angle_by_layer(slice({ TestMesh::overhang }, {
                 { "enable_support",               1 },
                 { "layer_height",                 0.2 },
                 { "support_on_build_plate_only",  1 },
                 { "support_interface_top_layers", 6 },
                 { "support_interface_pattern",    pattern } })))
            a.push_back(kv.second);
        return a;
    };

    const std::vector<double> rectilinear = interface_angles("rectilinear");
    const std::vector<double> interlaced  = interface_angles("rectilinear_interlaced");
    REQUIRE(rectilinear.size() >= 3);
    REQUIRE(interlaced.size()  >= 3);

    for (size_t i = 1; i < rectilinear.size(); ++i)
        REQUIRE(axial_angle_diff_deg(rectilinear[i], rectilinear[0]) < 15.0);

    for (size_t i = 1; i < interlaced.size(); ++i)
        REQUIRE(axial_angle_diff_deg(interlaced[i], interlaced[i - 1]) > 60.0);
}

// Normal and non-organic tree support share the same interface angle logic: with a rectilinear interface
// pattern both emit their interface fill at the same angle (both go through support_interface_angle()).
TEST_CASE("Normal and tree support use the same interface fill angle", "[SupportMaterial]")
{
    auto mean_interface_angle = [](const char *type, const char *style) {
        const auto angles = interface_fill_angle_by_layer(slice({ TestMesh::overhang }, {
            { "enable_support", 1 }, { "layer_height", 0.2 }, { "support_on_build_plate_only", 1 },
            { "support_type", type }, { "support_style", style },
            { "support_interface_top_layers", 6 }, { "support_interface_pattern", "rectilinear" } }));
        REQUIRE(angles.size() >= 3);
        // Axial mean, as in interface_fill_angle_by_layer: a plain mean would split angles either
        // side of the [0, pi) wrap.
        double x = 0, y = 0;
        for (const auto &kv : angles) {
            x += std::cos(2.0 * kv.second);
            y += std::sin(2.0 * kv.second);
        }
        double mean = 0.5 * std::atan2(y, x);
        if (mean < 0) mean += M_PI;
        return mean;
    };
    REQUIRE(axial_angle_diff_deg(mean_interface_angle("normal(auto)", "default"),
                                 mean_interface_angle("tree(auto)", "tree_slim")) < 10.0);
}

// Every style, because the non-organic tree styles once emitted one more top interface layer than the rest.
TEST_CASE("Top interface layer count equals the configured value for every support style", "[SupportMaterial]")
{
    auto [type, style] = GENERATE(table<const char *, const char *>({
        { "normal(auto)", "grid" },        { "normal(auto)", "snug" },
        { "tree(auto)",   "organic" },     { "tree(auto)",   "tree_slim" },
        { "tree(auto)",   "tree_strong" }, { "tree(auto)",   "tree_hybrid" },
    }));
    CAPTURE(style);
    const std::string g = slice({ TestMesh::overhang }, {
        { "enable_support",               1 },
        { "layer_height",                 0.2 },
        { "support_type",                 type },
        { "support_style",                style },
        { "support_interface_top_layers", 4 },
    });
    REQUIRE(support_interface_layer_count(g) == 4u);
}

// The bottom interface was dropped in earlier versions when support started on the model rather
// than the plate.
TEST_CASE("Non-organic tree support generates a bottom interface on internal geometry", "[SupportMaterial]")
{
    const std::string g = slice({ support_tunnel() }, {
        { "enable_support",                  1 },
        { "layer_height",                    0.2 },
        { "support_on_build_plate_only",     0 },
        { "support_type",                    "tree(auto)" },
        { "support_style",                   "tree_slim" },
        { "support_interface_top_layers",    0 },
        { "support_interface_bottom_layers", 6 },
    });
    REQUIRE(support_base_layer_count(g)      > 0);
    REQUIRE(support_interface_layer_count(g) > 0);
}

// The capital forces the model contact; on a horizontal tunnel organic can arch a branch in and make none.
TEST_CASE("A bottom interface is produced for every support style on a forced model contact", "[SupportMaterial]")
{
    auto [type, style] = GENERATE(table<const char *, const char *>({
        { "normal(auto)", "default" },     { "tree(auto)", "tree_slim" },
        { "tree(auto)",   "tree_strong" }, { "tree(auto)", "tree_hybrid" },
        { "tree(auto)",   "organic" },
    }));
    CAPTURE(style);
    REQUIRE(support_interface_layer_count(slice({ support_capital() }, {
        { "enable_support", 1 }, { "layer_height", 0.2 }, { "support_on_build_plate_only", 0 },
        { "support_type", type }, { "support_style", style },
        { "support_interface_top_layers", 0 }, { "support_interface_bottom_layers", 6 } })) > 0);
}

TEST_CASE("Bottom interface spacing controls bottom interface density for every support style", "[SupportMaterial]")
{
    auto [type, style] = GENERATE(table<const char *, const char *>({
        { "normal(auto)", "default" },     { "tree(auto)", "tree_slim" },
        { "tree(auto)",   "tree_strong" }, { "tree(auto)", "tree_hybrid" },
        { "tree(auto)",   "organic" },
    }));
    CAPTURE(style);
    const TriangleMesh model = support_capital();
    auto len = [&model](const char *support_type, const char *support_style, double spacing) {
        return support_interface_extrusion_length(slice({ model }, {
            { "enable_support", 1 }, { "layer_height", 0.2 }, { "support_on_build_plate_only", 0 },
            { "support_type", support_type }, { "support_style", support_style }, { "support_interface_top_layers", 0 },
            { "support_interface_bottom_layers", 6 }, { "support_bottom_interface_spacing", spacing } }));
    };
    REQUIRE(len(type, style, 0.0) > len(type, style, 4.0) * 1.5);
}

// The capital of support_capital() as an object of four parts: the base and the stem print with filament 3,
// and the cap is split at its middle into a half that prints with filament 1, at low X, and a half that
// prints with filament 2. The support below the cap carries one filament on each side and stands on a third.
static void init_three_filament_capital(Print &print, Model &model, DynamicPrintConfig config)
{
    // The extrusions are told apart by their comments, also after the parts are applied.
    config.set_key_value("gcode_comments", new ConfigOptionBool(true));
    init_print({ make_cube(40, 40, 2) }, print, model, config, nullptr, false);
    ModelObject *object = model.objects.front();
    object->volumes.front()->config.set("extruder", 3);
    auto add_part = [object](TriangleMesh mesh, float x, float y, float z, int filament) {
        mesh.translate(x, y, z);
        object->add_volume(std::move(mesh))->config.set("extruder", filament);
    };
    add_part(make_cube(8, 8, 10), 16, 16, 2, 3);
    add_part(make_cube(20, 40, 2), 0, 0, 12, 1);
    add_part(make_cube(20, 40, 2), 20, 0, 12, 2);
    print.apply(model, config);
}

// Where a 0-based tool prints support: the X extent of its extrusions and the layers that carry them.
struct SupportByTool
{
    double           min_x = std::numeric_limits<double>::max();
    double           max_x = std::numeric_limits<double>::lowest();
    std::set<double> layers;
};

// The support interface extrusions, or with `base` the support base extrusions, by the tool that prints them.
static std::map<int, SupportByTool> support_by_tool(const std::string &gcode, bool base)
{
    std::map<int, SupportByTool> tools;
    int tool = 0;
    GCodeReader parser;
    parser.parse_buffer(gcode, [&tools, &tool, base](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view cmd = line.cmd();
        if (cmd.size() >= 2 && cmd[0] == 'T' && std::isdigit(static_cast<unsigned char>(cmd[1])))
            tool = std::stoi(std::string(cmd.substr(1)));
        else if (line.extruding(self) && line.comment().find("support material") != std::string_view::npos &&
                 (line.comment().find("interface") == std::string_view::npos) == base) {
            SupportByTool &support = tools[tool];
            for (const double x : { double(self.x()), double(line.new_X(self)) }) {
                support.min_x = std::min(support.min_x, x);
                support.max_x = std::max(support.max_x, x);
            }
            support.layers.insert(self.z());
        }
    });
    return tools;
}

// Four filaments, of which the fourth prints the support and its interface, so that whatever another
// tool prints of the support is matched to the model.
static DynamicPrintConfig matched_support_config(const char *type, const char *style, int top_layers, int bottom_layers, bool match)
{
    return multifilament_config(4, {
        { "enable_support", 1 }, { "layer_height", 0.2 }, { "support_on_build_plate_only", 0 },
        { "support_type", type }, { "support_style", style },
        { "support_interface_top_layers", top_layers }, { "support_interface_bottom_layers", bottom_layers },
        { "support_filament", 4 }, { "support_interface_filament", 4 }, { "support_match_model_filament", match },
    });
}

// Filament 1 has the low X half of the cap and filament 2 the other one. A piece of a support line shorter
// than the line is wide stays with its neighbor, hence the tolerance at the border.
static void check_split_between_cap_filaments(const std::map<int, SupportByTool> &tools)
{
    REQUIRE(tools.count(0) == 1);
    REQUIRE(tools.count(1) == 1);
    CHECK(tools.at(0).max_x <= tools.at(1).min_x + 1.);
    CHECK(tools.at(0).min_x <  tools.at(1).min_x - 10.);
    CHECK(tools.at(0).max_x <  tools.at(1).max_x - 10.);
}

TEST_CASE("A support interface matched to the model prints below each filament with that filament", "[SupportMaterial]")
{
    auto [type, style] = GENERATE(table<const char *, const char *>({
        { "normal(auto)", "default" }, { "tree(auto)", "tree_hybrid" }, { "tree(auto)", "organic" },
    }));
    CAPTURE(style);
    Print print;
    Model model;
    init_three_filament_capital(print, model, matched_support_config(type, style, 2, 0, true));
    const auto interface_tools = support_by_tool(gcode(print), false);

    // The interface is split between the two filaments of the cap, and none is left to the interface filament.
    REQUIRE(interface_tools.size() == 2);
    check_split_between_cap_filaments(interface_tools);
}

TEST_CASE("A bottom support interface matched to the model prints with the filament it stands on", "[SupportMaterial]")
{
    Print print;
    Model model;
    init_three_filament_capital(print, model, matched_support_config("normal(auto)", "default", 0, 3, true));
    const auto interface_tools = support_by_tool(gcode(print), false);
    // The base prints with filament 3.
    REQUIRE(interface_tools.size() == 1);
    CHECK(interface_tools.count(2) == 1);
}

TEST_CASE("Support without an interface matched to the model prints its layer next to the model with the model filament", "[SupportMaterial]")
{
    auto [type, style] = GENERATE(table<const char *, const char *>({
        { "normal(auto)", "default" }, { "tree(auto)", "tree_hybrid" }, { "tree(auto)", "organic" },
    }));
    CAPTURE(style);
    Print print;
    Model model;
    init_three_filament_capital(print, model, matched_support_config(type, style, 0, 0, true));
    const auto base = support_by_tool(gcode(print), true);

    // Below the cap, the two filaments of the cap share the top layer of the support.
    check_split_between_cap_filaments(base);
    CHECK(base.at(0).layers.size() == 1);
    CHECK(base.at(1).layers == base.at(0).layers);
    // The support stands on the base with the filament of the base. Organic supports stand on the model with
    // no gap, so that they are matched one layer further than the others.
    REQUIRE(base.count(2) == 1);
    CHECK(base.at(2).layers.size() == (std::string_view(style) == "organic" ? 2 : 1));
    CHECK(*base.at(2).layers.rbegin() < *base.at(0).layers.begin());
    // The rest stays with the support filament.
    REQUIRE(base.count(3) == 1);
    CHECK(base.at(3).layers.size() > 10);
}

TEST_CASE("Support prints with the support filaments unless it is matched to the model", "[SupportMaterial]")
{
    Print print;
    Model model;
    init_three_filament_capital(print, model, matched_support_config("normal(auto)", "default", 2, 3, false));
    const std::string g = gcode(print);
    for (const bool base : { false, true }) {
        const auto tools = support_by_tool(g, base);
        CAPTURE(base);
        REQUIRE(tools.size() == 1);
        CHECK(tools.count(3) == 1);
    }
}

// Interface and base flows are identical in width and rate unless a separate support-interface
// filament is used, so density is the observable here, not flow.
TEST_CASE("Bottom-only support interface keeps the dense interface density", "[SupportMaterial]")
{
    Slic3r::Print print;
    Slic3r::Test::init_and_process_print({ TestMesh::overhang }, print, {
        { "enable_support",                   1 },
        { "support_interface_top_layers",     0 },
        { "support_interface_bottom_layers",  6 },
        { "support_bottom_interface_spacing", 0.0 },  // solid: density resolves to 1.0
        { "support_base_pattern_spacing",     2.5 },  // sparse: density stays below 1.0
    });
    SupportParameters sp(*print.objects().front());
    REQUIRE(sp.bottom_interface_density > sp.support_density);
}

