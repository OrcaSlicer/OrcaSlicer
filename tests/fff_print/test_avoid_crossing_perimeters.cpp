#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/GCode.hpp"
#include "libslic3r/GCode/AvoidCrossingPerimeters.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/GCodeWriter.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

using namespace Slic3r;

namespace {

using LayerDataPtrs = AvoidCrossingPerimeters::LayerDataPtrs;

// Stands on one layer after the other, as the G-code generator does, and plans travels there.
class TravelPlanner : public GCode
{
public:
    explicit TravelPlanner(const Print &print)
    {
        this->apply_print_config(print.config());
        std::vector<unsigned int> filaments{0};
        this->writer().set_extruders(filaments);
        this->writer().set_extruder(0);
    }

    void prepare(LayerDataPtrs layers) { m_avoid_crossing_perimeters.set_prepared_layers(std::move(layers)); }
    // Starts the object that `layer` belongs to.
    void start_object(const Layer &layer) { m_avoid_crossing_perimeters.init_layer(layer); }
    Points plan(const Layer &layer, const Point &from, const Point &to)
    {
        m_layer = &layer;
        this->set_last_pos(from);
        return m_avoid_crossing_perimeters.travel_to(*this, to).points;
    }
};

// Walls of 0.4 mm lines, which the travels avoid without a limit on the detour.
DynamicPrintConfig travel_config(std::initializer_list<ConfigBase::SetDeserializeItem> extra = {})
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"nozzle_diameter", "0.4"},
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"line_width", "0.4"},
        {"inner_wall_line_width", "0.4"},
        {"outer_wall_line_width", "0.4"},
        {"wall_loops", "2"},
        {"reduce_crossing_wall", "1"},
        {"max_travel_detour_distance", "0"},
        {"enable_support", "0"},
        {"skirt_loops", "0"},
        {"brim_type", "no_brim"},
    });
    config.set_deserialize_strict(extra);
    return config;
}

TriangleMesh box(double x, double y, double z, double size_x, double size_y, double size_z)
{
    TriangleMesh mesh = make_cube(size_x, size_y, size_z);
    mesh.translate(float(x), float(y), float(z));
    return mesh;
}

// 1 mm high and 8 mm wide, around a hole with 24 sides 12 mm from its center.
TriangleMesh ring()
{
    TriangleMesh mesh;
    for (int side = 0; side < 24; ++side) {
        TriangleMesh part = box(12., -4., 0., 8., 8., 1.);
        part.rotate_z(float(side * PI / 12.));
        mesh.merge(part);
    }
    return mesh;
}

// Three bars of 40 x 8 mm, 1 mm high. The first and the second are joined at their right ends, the second and the third
// at their left ends.
TriangleMesh bars()
{
    TriangleMesh mesh = box(0., 0., 0., 40., 8., 1.);
    mesh.merge(box(32., 7., 0., 8., 10., 1.));
    mesh.merge(box(0., 16., 0., 40., 8., 1.));
    mesh.merge(box(0., 23., 0., 8., 10., 1.));
    mesh.merge(box(0., 32., 0., 40., 8., 1.));
    return mesh;
}

// A plate of 40 x 40 mm on a square tube of 12 x 12 mm with 4 mm walls, both centered. The plate starts 3 mm above the
// bed.
TriangleMesh plate_on_tube()
{
    TriangleMesh mesh = box(14., 14., 0., 12., 4., 3.1);
    mesh.merge(box(14., 22., 0., 12., 4., 3.1));
    mesh.merge(box(14., 17., 0., 4., 6., 3.1));
    mesh.merge(box(22., 17., 0., 4., 6., 3.1));
    mesh.merge(box(0., 0., 3., 40., 40., 0.6));
    return mesh;
}

// A point at `x`, `y` mm from the center of the layer.
Point from_center(const Layer &layer, double x, double y)
{
    return get_extents(layer.lslices).center() + Point(scaled(x), scaled(y));
}

bool crosses(const Polygons &boundary, const Point &from, const Point &to)
{
    for (const Polygon &polygon : boundary)
        for (const Line &line : polygon.lines())
            if (Geometry::segments_intersect(line.a, line.b, from, to))
                return true;
    return false;
}

double distance(const Point &a, const Point &b) { return unscale<double>((a - b).cast<double>().norm()); }

// The moves without extrusion from the bed to 2.9 mm whose both ends pass `counts` and which cross the square around
// `center`.
size_t travels_across_square(const std::string &gcode, const Vec2d &center, double half_size,
                             const std::function<bool(const Vec2d &)> &counts)
{
    const Vec2d   half(half_size, half_size);
    const Polygon square = BoundingBox(Point::new_scale(Vec2d(center - half)), Point::new_scale(Vec2d(center + half))).polygon();
    size_t        travels = 0;
    GCodeReader   reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const Vec2d from(self.x(), self.y()), to(line.new_X(self), line.new_Y(self));
        if (line.travel() && self.z() < 2.9f && counts(from) && counts(to) &&
            crosses({square}, Point::new_scale(from), Point::new_scale(to)))
            ++travels;
    });
    return travels;
}

} // namespace

TEST_CASE("A travel around a hole turns only where the hole is in its way", "[AvoidCrossingPerimeters]")
{
    // The ring makes the travel follow a curve, the bars send it through both joints.
    const bool curved = GENERATE(true, false);
    CAPTURE(curved);
    Print print;
    Test::init_and_process_print({curved ? ring() : bars()}, print, travel_config());
    const Layer &layer = *print.objects().front()->layers()[2];
    const Point  from  = curved ? from_center(layer, 16., 0.) : from_center(layer, -16., -16.);
    const Point  to    = curved ? from_center(layer, -15.5, 4.) : from_center(layer, 16., 16.);

    TravelPlanner planner(print);
    planner.start_object(layer);
    const Points   path     = planner.plan(layer, from, to);
    const Polygons boundary = AvoidCrossingPerimeters::prepare_layer(layer)->internal.boundaries;

    REQUIRE(crosses(boundary, from, to));
    REQUIRE(path.size() > 3);
    CHECK(path.front() == from);
    CHECK(path.back() == to);
    size_t crossings = 0, needless_turns = 0;
    for (size_t i = 0; i + 1 < path.size(); ++i) {
        crossings += crosses(boundary, path[i], path[i + 1]);
        for (size_t j = i + 2; j < path.size(); ++j)
            needless_turns += !crosses(boundary, path[i], path[j]);
    }
    CHECK(crossings == 0);
    CHECK(needless_turns == 0);
}

TEST_CASE("A detour starts and ends at the wall next to the travel's ends", "[AvoidCrossingPerimeters]")
{
    Print print;
    Test::init_and_process_print({ring()}, print, travel_config());
    const Layer   &layer    = *print.objects().front()->layers()[2];
    const Polygons boundary = AvoidCrossingPerimeters::prepare_layer(layer)->internal.boundaries;
    // About 0.6 mm from the boundary of the travels, which the ends see past the wall next to them.
    const Point from = from_center(layer, 13.15, 0.);
    const Point to   = from_center(layer, -13.15, 0.);

    TravelPlanner planner(print);
    planner.start_object(layer);
    const Points path = planner.plan(layer, from, to);

    REQUIRE(path.size() > 4);
    CHECK(distance(path[0], path[1]) < 0.8);
    CHECK(distance(path[path.size() - 2], path.back()) < 0.8);
    CHECK_FALSE(crosses(boundary, path[0], path[2]));
    CHECK_FALSE(crosses(boundary, path[path.size() - 3], path.back()));
}

TEST_CASE("A travel between supports goes around the hole of the part between them", "[AvoidCrossingPerimeters]")
{
    // Whether the export prepared the layers ahead makes no difference.
    const bool prepared = GENERATE(false, true);
    CAPTURE(prepared);
    Print print;
    Test::init_and_process_print({plate_on_tube()}, print, travel_config({
        {"enable_support", "1"},
        {"support_type", "normal(auto)"},
        {"independent_support_layer_height", "0"},
    }));
    const PrintObject  &object        = *print.objects().front();
    const SupportLayer *support_layer = object.get_support_layer_at_printz(1.6, EPSILON);
    const Layer        *object_layer  = object.get_layer_at_printz(1.6, EPSILON);
    REQUIRE(support_layer != nullptr);
    REQUIRE(object_layer != nullptr);
    // The travels keep a little farther from the walls on the support layer than on the object layer.
    const Polygons boundary = AvoidCrossingPerimeters::prepare_layer(*support_layer)->internal.boundaries;
    REQUIRE(boundary.size() == 2);
    REQUIRE(AvoidCrossingPerimeters::prepare_layer(*object_layer)->internal.boundaries != boundary);

    TravelPlanner planner(print);
    if (prepared)
        planner.prepare({AvoidCrossingPerimeters::prepare_layer(*object_layer),
                         AvoidCrossingPerimeters::prepare_layer(*support_layer)});
    planner.start_object(*object_layer);
    // One travel after the other: within the walls of the tube, out of the tube, and from one side of it to the other.
    // The object's own travels after its supports keep to the same boundary.
    struct Travel { const Layer &layer; double from_x, to_x; };
    for (const auto &[layer, from_x, to_x] : std::initializer_list<Travel>{
             {*support_layer, -4., 4.}, {*support_layer, -4., 18.}, {*support_layer, -18., 18.}, {*object_layer, -4., 4.}}) {
        CAPTURE(&layer == object_layer, from_x, to_x);
        const Points path = planner.plan(layer, from_center(*object_layer, from_x, 0.), from_center(*object_layer, to_x, 1.));
        // The travel runs along the hole, or along the outer wall when both ends lie outside.
        REQUIRE(path.size() >= 4);
        size_t crossings = 0, off_boundary = 0;
        for (size_t i = 1; i + 2 < path.size(); ++i)
            crossings += crosses(boundary, path[i], path[i + 1]);
        for (size_t i = 1; i + 1 < path.size(); ++i)
            off_boundary += std::none_of(boundary.begin(), boundary.end(), [&path, i](const Polygon &polygon) {
                return distance(path[i], path[i].projection_onto(polygon)) < 0.001;
            });
        CHECK(crossings == 0);
        CHECK(off_boundary == 0);
    }
}

TEST_CASE("Each object's travels avoid its own walls among the layers prepared together", "[AvoidCrossingPerimeters]")
{
    Print print;
    Test::init_and_process_print({ring(), bars()}, print, travel_config());
    REQUIRE(print.objects().size() == 2);
    LayerDataPtrs prepared;
    for (const PrintObject *object : print.objects())
        prepared.push_back(AvoidCrossingPerimeters::prepare_layer(*object->layers()[2]));

    TravelPlanner planner(print);
    planner.prepare(prepared);
    for (size_t i = 0; i < prepared.size(); ++i) {
        const Layer &layer = *print.objects()[i]->layers()[2];
        const Point  from  = from_center(layer, 16., 0.5);
        const Point  to    = from_center(layer, -14., 14.);
        CAPTURE(i);
        planner.start_object(layer);
        // The planner holds the prepared data next to this test and its list, so it did not compute its own.
        CHECK(prepared[i].use_count() == 3);
        const Points path = planner.plan(layer, from, to);
        CHECK(path.size() > 2);

        TravelPlanner alone(print);
        alone.start_object(layer);
        CHECK(path == alone.plan(layer, from, to));
    }
}

TEST_CASE("The exported travels keep out of the hole of a part", "[AvoidCrossingPerimeters]")
{
    const std::string print_sequence = GENERATE("by layer", "by object");
    const bool        avoid          = GENERATE(true, false);
    CAPTURE(print_sequence, avoid);
    // Two different parts, so that each needs the travel data of its own layers.
    std::vector<TriangleMesh> meshes{ring(), bars()};
    meshes[0].translate(60.f, 100.f, 0.f);
    meshes[1].translate(120.f, 80.f, 0.f);
    Print print;
    Model model;
    Test::init_print(std::move(meshes), print, model, travel_config({
        {"reduce_crossing_wall", avoid ? "1" : "0"},
        {"print_sequence", print_sequence},
        {"extruder_clearance_radius", "15"},
        {"wipe", "0"},
        {"z_hop", "0"},
    }), nullptr, false);

    // The ends of the travels within the ring. The first travel of the print comes from outside and is not planned.
    const Vec2d center(60., 100.);
    const auto  over_ring = [&center](const Vec2d &point) { return (point - center).norm() < 21.; };
    const size_t crossings = travels_across_square(Test::gcode(print), center, 6., over_ring);
    if (avoid)
        CHECK(crossings == 0);
    else
        CHECK(crossings > 0);
}

TEST_CASE("The exported travels between supports keep out of the hole of a part", "[AvoidCrossingPerimeters]")
{
    const bool avoid = GENERATE(true, false);
    CAPTURE(avoid);
    std::vector<TriangleMesh> meshes{plate_on_tube()};
    meshes[0].translate(80.f, 80.f, 0.f);
    Print print;
    Model model;
    Test::init_print(std::move(meshes), print, model, travel_config({
        {"enable_support", "1"},
        {"support_type", "normal(auto)"},
        {"reduce_crossing_wall", avoid ? "1" : "0"},
        {"wipe", "0"},
        {"z_hop", "0"},
    }), nullptr, false);

    // The ends of the travels under the plate that do not lead to the supports in the hole.
    const Vec2d center(100., 100.);
    const auto  beside_hole = [&center](const Vec2d &point) {
        const double distance = (point - center).cwiseAbs().maxCoeff();
        return distance > 2.2 && distance < 21.;
    };
    const size_t crossings = travels_across_square(Test::gcode(print), center, 1.5, beside_hole);
    if (avoid)
        CHECK(crossings == 0);
    else
        CHECK(crossings > 0);
}
