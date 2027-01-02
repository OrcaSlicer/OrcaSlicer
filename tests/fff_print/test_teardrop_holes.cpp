#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/libslic3r.h"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_helpers.hpp"
#include "test_utils.hpp"

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>
#include <cmath>
#include <cstddef>
#include <random>

using namespace Slic3r;

namespace {

// A 20 mm cube sliced at 0.2 mm, with negative volumes cut through it along X.
struct Scene
{
    Model model;
    Print print;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    ModelObject* object;

    Scene()
    {
        config.set_deserialize_strict({{"layer_height", "0.2"}, {"initial_layer_print_height", "0.2"}});
        object = model.add_object();
        object->add_volume(Test::cube(20));
        object->add_instance();
    }

    ModelVolume& part() { return *object->volumes.front(); }

    // Horizontal hole along X through the cube centre (axis at z = 10 once on the bed).
    void add_hole(double radius)
    {
        ModelVolume* hole = object->add_volume(make_cylinder(radius, 30.), ModelVolumeType::NEGATIVE_VOLUME);
        hole->set_offset(part().get_offset());
        hole->set_rotation(Vec3d(0., 0.5 * PI, 0.));
    }

    // Hole with its axis turned by yaw about Z and tilted by pitch out of the horizontal, centre moved by shift.
    void add_hole(double radius, double yaw_deg, double pitch_deg, const Vec3d& shift = Vec3d::Zero())
    {
        ModelVolume* hole = object->add_volume(make_cylinder(radius, 60.), ModelVolumeType::NEGATIVE_VOLUME);
        // the cylinder runs along Z: tilt it down to the pitch about Y, then turn it about Z
        const Transform3d trafo = Geometry::translation_transform(part().get_offset() + shift) *
                                  Eigen::AngleAxisd(yaw_deg * PI / 180., Vec3d::UnitZ()) *
                                  Eigen::AngleAxisd(0.5 * PI - pitch_deg * PI / 180., Vec3d::UnitY());
        hole->set_transformation(trafo);
    }

    // Point in object coordinates: x, y from the cube centre, z above the bed (the cube spans 0..20).
    Vec3d at(double x, double y, double z) { return part().get_offset() + Vec3d(x, y, z - 10.); }

    // Box of the given size centred at `centre` (see at()), turned by `rotation` (Euler XYZ, radians).
    ModelVolume* add_box(ModelVolumeType type, const Vec3d& size, const Vec3d& centre, const Vec3d& rotation = Vec3d::Zero())
    {
        ModelVolume* box = object->add_volume(make_cube(size.x(), size.y(), size.z()), type);
        box->set_offset(centre);
        box->set_rotation(rotation);
        return box;
    }

    // Cylinder centred at `centre`, along Z before `rotation`: (0, pi/2, 0) lays it along X, (pi/2, 0, 0) along Y.
    ModelVolume* add_cylinder(ModelVolumeType type, double radius, double length, const Vec3d& centre, const Vec3d& rotation)
    {
        ModelVolume* cylinder = object->add_volume(make_cylinder(radius, length), type);
        cylinder->set_offset(centre);
        cylinder->set_rotation(rotation);
        return cylinder;
    }

    // Flat-topped slot along X, 4 x 4 mm, centred like the hole.
    void add_slot()
    {
        ModelVolume* slot = object->add_volume(make_cube(30., 4., 4.), ModelVolumeType::NEGATIVE_VOLUME);
        slot->set_offset(part().get_offset());
    }

    void slice(std::initializer_list<ConfigBase::SetDeserializeItem> items)
    {
        config.set_deserialize_strict(items);
        object->ensure_on_bed();
        print.auto_assign_extruders(object);
        print.apply(model, config);
        print.validate();
        print.set_status_silent();
        print.process();
    }

    // Slices of the layer sliced closest to z.
    const ExPolygons& layer_at(double z) const
    {
        const PrintObject& print_object = *print.objects().front();
        const auto it = std::min_element(print_object.layers().begin(), print_object.layers().end(), [z](const Layer* a, const Layer* b) {
            return std::abs(a->slice_z - z) < std::abs(b->slice_z - z);
        });
        REQUIRE(it != print_object.layers().end());
        return (*it)->lslices;
    }

    // Area in mm² of the layer sliced closest to z.
    double area_at(double z) const { return area(layer_at(z)) * SCALING_FACTOR * SCALING_FACTOR; }

    // Length in mm along X of the empty space inside the cube's outline, in the layer sliced closest to z.
    double gap_length_at(double z) const
    {
        const ExPolygons& slices = layer_at(z);
        const ExPolygons gap     = diff_ex(ExPolygon(get_extents(slices).polygon()), slices);
        return gap.empty() ? 0. : get_extents(gap).size().x() * SCALING_FACTOR;
    }
};

constexpr double full_layer = 20. * 20.;
const double mm2            = SCALING_FACTOR * SCALING_FACTOR;

struct LayerResult
{
    double print_z, height;
    ExPolygons slices;
};
using Layers = std::vector<LayerResult>;

Layers layers_of(const Scene& scene, size_t object_idx = 0)
{
    Layers out;
    for (const Layer* layer : scene.print.objects()[object_idx]->layers())
        out.push_back({layer->print_z, layer->height, layer->lslices});
    return out;
}

// Slices the scene made by `build` with teardrop holes off and on; `items` apply to both.
template<class Build> std::pair<Layers, Layers> slice_off_on(Build build, std::initializer_list<ConfigBase::SetDeserializeItem> items = {})
{
    std::pair<Layers, Layers> out;
    for (bool on : {false, true}) {
        Scene scene;
        build(scene);
        scene.config.set_deserialize_strict("teardrop_holes", on ? "1" : "0");
        scene.slice(items);
        (on ? out.second : out.first) = layers_of(scene);
    }
    return out;
}

std::vector<LayerResult> slice_hole(double radius, double yaw, double pitch, const Vec3d& shift, bool on)
{
    Scene scene;
    scene.add_hole(radius, yaw, pitch, shift);
    scene.slice({{"teardrop_holes", on ? "1" : "0"}, {"teardrop_holes_min_top_thickness", "0"}});
    return layers_of(scene);
}

// The cube's outline in the first layer, shrunk by 0.3 mm: its outer faces are vertical, so an overhang in there
// belongs to a hole.
ExPolygons cube_inside(const Layers& layers)
{ return offset_ex(ExPolygons{ExPolygon(get_extents(layers.front().slices).polygon())}, -float(scale_(0.3))); }

// Largest area (mm²) by which a layer overhangs the layer below by more than tan(angle) * layer height, inside `inside`.
double max_overhang(const Layers& layers, const ExPolygons& inside, double angle = 45.)
{
    double worst = 0;
    for (size_t i = 1; i < layers.size(); ++i) {
        const float dx        = float(scale_(std::tan(angle * PI / 180.) * layers[i].height + 0.02));
        const ExPolygons over = intersection_ex(diff_ex(layers[i].slices, offset_ex(layers[i - 1].slices, dx)), inside);
        worst                 = std::max(worst, area(over) * mm2);
    }
    return worst;
}
double max_overhang(const Layers& layers) { return max_overhang(layers, cube_inside(layers)); }

double volume(const Layers& layers)
{
    double v = 0;
    for (const LayerResult& l : layers)
        v += area(l.slices) * mm2 * l.height;
    return v;
}

// Material removed by the option in each layer: off minus on.
std::vector<ExPolygons> carved(const Layers& off, const Layers& on)
{
    REQUIRE(off.size() == on.size());
    std::vector<ExPolygons> out;
    for (size_t i = 0; i < off.size(); ++i)
        out.push_back(diff_ex(off[i].slices, on[i].slices));
    return out;
}

// Largest area (mm²) the option changed in any one layer inside `region` (both removed and added).
double max_change(const Layers& off, const Layers& on, const ExPolygons& region)
{
    REQUIRE(off.size() == on.size());
    double worst = 0;
    for (size_t i = 0; i < off.size(); ++i) {
        const ExPolygons changed = union_ex(diff_ex(off[i].slices, on[i].slices), diff_ex(on[i].slices, off[i].slices));
        worst                    = std::max(worst, area(intersection_ex(changed, region)) * mm2);
    }
    return worst;
}
double max_change(const Layers& off, const Layers& on)
{ return max_change(off, on, offset_ex(ExPolygons{ExPolygon(get_extents(off.front().slices).polygon())}, float(scale_(50.)))); }

// Axis-aligned rectangle in slice coordinates (mm).
ExPolygons rect(double x0, double y0, double x1, double y1)
{ return {ExPolygon(Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1), Point::new_scale(x0, y1)}))}; }

// Width in mm (along Y) of the empty space at x in a layer, measured in a 0.02 mm wide strip inside the cube.
double gap_width_at(const ExPolygons& slices, double x)
{
    const double h = 0.01;
    Polygon strip(
        {Point::new_scale(x - h, -9.9), Point::new_scale(x + h, -9.9), Point::new_scale(x + h, 9.9), Point::new_scale(x - h, 9.9)});
    return (2 * h * 19.8 - area(intersection_ex(slices, ExPolygons{ExPolygon(strip)})) * SCALING_FACTOR * SCALING_FACTOR) / (2 * h);
}

} // namespace

// Hole d6, axis at z = 10: the circle ends at z = 13, a 45° teardrop tip at 10 + 3 * sqrt(2) = 14.24.
TEST_CASE("Teardrop holes carve a roof above a horizontal hole", "[TeardropHoles]")
{
    SECTION("off: the layer above the circle is solid")
    {
        Scene scene;
        scene.add_hole(3.);
        scene.slice({{"teardrop_holes", "0"}});
        REQUIRE_THAT(scene.area_at(13.5), Catch::Matchers::WithinAbs(full_layer, 0.5));
    }
    SECTION("on: material is removed between the circle and the tip, nothing above the tip")
    {
        Scene scene;
        scene.add_hole(3.);
        scene.slice({{"teardrop_holes", "1"}, {"teardrop_holes_angle", "45"}});
        // the roof at z = 13.5 is 2 * (14.24 - 13.5) = 1.5 mm wide over the 20 mm length
        REQUIRE_THAT(scene.area_at(13.5), Catch::Matchers::WithinAbs(full_layer - 20. * 1.5, 4.));
        REQUIRE_THAT(scene.area_at(14.7), Catch::Matchers::WithinAbs(full_layer, 0.5));
        // the round part of the hole is unchanged
        REQUIRE_THAT(scene.area_at(10.), Catch::Matchers::WithinAbs(full_layer - 20. * 6., 2.));
    }
    SECTION("on: the roof runs through the whole hole, up to both faces")
    {
        Scene scene;
        scene.add_hole(3.);
        scene.slice({{"teardrop_holes", "1"}, {"teardrop_holes_angle", "45"}});
        // z = 14 is 1 mm above the circle, 0.24 mm below the tip; the hole is 20 mm long
        REQUIRE_THAT(scene.gap_length_at(14.), Catch::Matchers::WithinAbs(20., 0.2));
    }
    SECTION("a min top thickness larger than the room above the tip cuts the tip flat")
    {
        Scene scene;
        scene.add_hole(3.);
        scene.slice({{"teardrop_holes", "1"}, {"teardrop_holes_min_top_thickness", "7"}});
        REQUIRE_THAT(scene.area_at(13.5), Catch::Matchers::WithinAbs(full_layer, 0.5));
    }
    SECTION("holes wider than the max diameter are left alone")
    {
        Scene scene;
        scene.add_hole(3.);
        scene.slice({{"teardrop_holes", "1"}, {"teardrop_holes_max_diameter", "5"}});
        REQUIRE_THAT(scene.area_at(13.5), Catch::Matchers::WithinAbs(full_layer, 0.5));
    }
    SECTION("a hole as wide as the max diameter still gets its roof")
    {
        Scene scene;
        scene.add_hole(3.);
        scene.slice({{"teardrop_holes", "1"}, {"teardrop_holes_max_diameter", "6"}});
        REQUIRE_THAT(scene.area_at(13.5), Catch::Matchers::WithinAbs(full_layer - 20. * 1.5, 4.));
        REQUIRE_THAT(scene.gap_length_at(14.), Catch::Matchers::WithinAbs(20., 0.2));
    }
}

// A pyramid seen from the side has the right tip height, so checking the highest point is not enough: in every layer
// the hole must be equally wide everywhere along its axis, right up to both faces.
TEST_CASE("Teardrop holes keep the same cross section along a through hole", "[TeardropHoles]")
{
    // radius, max diameter: well below, just below and exactly at the max diameter
    const auto [radius, max_d] = GENERATE(table<double, double>({{1.5, 10.}, {3., 10.}, {4.9, 10.}, {5., 10.}, {3., 6.}}));
    CAPTURE(radius, max_d);
    Scene scene;
    scene.add_hole(radius);
    scene.slice(
        {{"teardrop_holes", "1"}, {"teardrop_holes_max_diameter", std::to_string(max_d)}, {"teardrop_holes_min_top_thickness", "0"}});
    double tip = 0.;
    for (const Layer* layer : scene.print.objects().front()->layers()) {
        const double middle = gap_width_at(layer->lslices, 0.);
        CAPTURE(layer->print_z, middle);
        for (double x : {-9.95, -9.5, -8., -4., 4., 8., 9.5, 9.95})
            REQUIRE_THAT(gap_width_at(layer->lslices, x), Catch::Matchers::WithinAbs(middle, 0.05));
        if (middle > 0.01)
            tip = layer->print_z;
    }
    // highest layer with a gap: the 45° tip at 10 + r sqrt(2), within one layer
    REQUIRE_THAT(tip, Catch::Matchers::WithinAbs(10. + radius * std::sqrt(2.), 0.25));
}

TEST_CASE("Teardrop holes leave flat-topped slots alone unless asked", "[TeardropHoles]")
{
    // slot from z = 8 to 12
    SECTION("flat tops off")
    {
        Scene scene;
        scene.add_slot();
        scene.slice({{"teardrop_holes", "1"}});
        REQUIRE_THAT(scene.area_at(12.5), Catch::Matchers::WithinAbs(full_layer, 0.5));
    }
    SECTION("flat tops on: pointed roof up to z = 14")
    {
        Scene scene;
        scene.add_slot();
        scene.slice({{"teardrop_holes", "1"}, {"teardrop_holes_flat_tops", "1"}});
        REQUIRE(scene.area_at(12.5) < full_layer - 20.);
        REQUIRE_THAT(scene.area_at(14.5), Catch::Matchers::WithinAbs(full_layer, 0.5));
    }
}

// Holes whose axis is not along X or Y: turned in XY (yaw) and/or tilted out of the horizontal (pitch).
// Checks that hold for any axis:
// - with the option on, no layer overhangs the hole by more than 45° (beyond 0.05 mm² for facets)
// - the removed volume stays below a horizontal teardrop's extra area times the hole length in the cube (+15 %)
// - a hole tilted 60° (its top is already 30° from vertical) is left alone
TEST_CASE("Teardrop holes work for any hole axis", "[TeardropHoles]")
{
    // yaw, pitch, radius, centre shift x/y/z, carve expected
    const auto [yaw, pitch, radius, sx, sy, sz, expect_carve] = GENERATE(table<double, double, double, double, double, double, bool>({
        {30., 0., 3., 0., 0., 0., true},    // turned in XY, leaves through the X faces
        {45., 0., 3., 0., 0., 0., true},    // leaves through the vertical edges (slanted mouth)
        {90., 0., 3., 0., 0., 0., true},    // along Y
        {0., 15., 3., 0., 0., 0., true},    // slightly tilted
        {0., 30., 3., 0., 0., 0., true},    // leaves through the top face
        {0., 40., 3., 0., 0., 0., true},    // top 50° from vertical: small carve, tiny overhang without it
        {0., 60., 3., 0., 0., 0., false},   // top 30° from vertical: nothing to do
        {30., 20., 3., -3., 2., -1., true}, // turned, tilted and off-centre
        {135., 25., 2., 0., 0., 0., true},
    }));
    CAPTURE(yaw, pitch, radius, sx, sy, sz);
    const Vec3d shift(sx, sy, sz);
    const auto off = slice_hole(radius, yaw, pitch, shift, false);
    const auto on  = slice_hole(radius, yaw, pitch, shift, true);

    const double removed = volume(off) - volume(on);
    const double over_on = max_overhang(on);
    REQUIRE(over_on < 0.05);
    if (expect_carve) {
        REQUIRE(max_overhang(off) > over_on);
        REQUIRE(removed > 0.05);
        // bound: horizontal teardrop extra area r² (1 - pi/4) per mm of hole inside the 20 mm cube
        const double length = 20. / std::max({std::abs(std::cos(pitch * PI / 180.) * std::cos(yaw * PI / 180.)),
                                              std::abs(std::cos(pitch * PI / 180.) * std::sin(yaw * PI / 180.)),
                                              std::abs(std::sin(pitch * PI / 180.))});
        REQUIRE(removed < radius * radius * (1. - PI / 4.) * length * 1.15 + 0.5);
    } else {
        REQUIRE(removed < 0.5); // at most the lip where the hole leaves a face
    }
}

namespace {

constexpr auto NEGATIVE = ModelVolumeType::NEGATIVE_VOLUME;
const Vec3d along_x(0., 0.5 * PI, 0.);
const Vec3d along_y(0.5 * PI, 0., 0.);

// Every point removed in a layer keeps min_top of material above it, from the layers off would print there.
void require_min_top(const Layers& off, const Layers& on, double min_top)
{
    const std::vector<ExPolygons> cut = carved(off, on);
    const ExPolygons frame            = offset_ex(ExPolygons{ExPolygon(get_extents(off.front().slices).polygon())}, float(scale_(5.)));
    for (size_t i = 0; i < cut.size(); ++i) {
        if (area(cut[i]) * mm2 < 0.01)
            continue;
        CAPTURE(off[i].print_z);
        REQUIRE(off.back().print_z >= off[i].print_z + min_top - EPSILON);
        for (size_t j = i + 1; j < off.size() && off[j].print_z <= off[i].print_z + min_top + EPSILON; ++j)
            REQUIRE(area(intersection_ex(cut[i], diff_ex(frame, off[j].slices))) * mm2 < 0.01);
    }
}

// Highest print_z with empty space inside `region`.
double top_of_gap(const Layers& layers, const ExPolygons& region)
{
    double top = 0.;
    for (const LayerResult& l : layers)
        if (area(diff_ex(region, l.slices)) * mm2 > 0.005)
            top = l.print_z;
    return top;
}

} // namespace

TEST_CASE("Teardrop holes leave overhangs that are not holes alone", "[TeardropHoles]")
{
    const bool flat_tops = GENERATE(false, true);
    CAPTURE(flat_tops);
    const ExPolygons quadrant = rect(0.3, 0.3, 9.7, 9.7);
    SECTION("flat overhang from the inside corner of an L outline")
    {
        // the quadrant x, y > 0 is cut away up to z = 12, the cube's top covers it from there
        const auto [off, on] = slice_off_on([](Scene& s) { s.add_box(NEGATIVE, {11., 11., 13.}, s.at(5.5, 5.5, 5.5)); },
                                            {{"teardrop_holes_flat_tops", flat_tops ? "1" : "0"}});
        REQUIRE(max_overhang(off, quadrant) > 50.);
        REQUIRE(max_change(off, on) < 0.01);
    }
    SECTION("sloped overhang from the inside corner of an L outline, with a hole leaving under it")
    {
        // quadrant cut away at all heights; a ramp 30° off horizontal starts at its inside corner, and a hole along X
        // through the x < 0 half opens into the quadrant right under the ramp
        const auto [off, on] = slice_off_on(
            [](Scene& s) {
                s.add_box(NEGATIVE, {11., 11., 22.}, s.at(5.5, 5.5, 10.));
                s.add_box(ModelVolumeType::MODEL_PART, {8., 10., 4.}, s.at(4.5, 5., 14.), Vec3d(0., PI / 6., 0.));
                s.add_cylinder(NEGATIVE, 2., 12., s.at(-5., 5., 7.), along_x);
            },
            {{"teardrop_holes_flat_tops", flat_tops ? "1" : "0"}});
        REQUIRE(max_overhang(off, quadrant) > 0.5); // the ramp is there and overhangs
        REQUIRE(max_change(off, on, quadrant) < 0.01);
        // the hole still gets its roof, up to the inside face at x = 0
        REQUIRE_THAT(top_of_gap(on, rect(-9.7, 4.9, -0.3, 5.1)), Catch::Matchers::WithinAbs(7. + 2. * std::sqrt(2.), 0.25));
        for (const LayerResult& l : on) {
            CAPTURE(l.print_z);
            const double middle = gap_width_at(l.slices, -5.);
            for (double x : {-9.95, -8., -2., -0.35})
                REQUIRE_THAT(gap_width_at(l.slices, x), Catch::Matchers::WithinAbs(middle, 0.05));
        }
    }
}

TEST_CASE("Teardrop holes in special places", "[TeardropHoles]")
{
    SECTION("blind hole: roof ends at 45° and nothing is cut past the closed end")
    {
        // d6 along X from the -X face to x = 0
        const auto [off, on] = slice_off_on([](Scene& s) { s.add_cylinder(NEGATIVE, 3., 11., s.at(-5.5, 0., 10.), along_x); });
        REQUIRE(volume(off) - volume(on) > 5.);
        REQUIRE(max_overhang(on) < 0.05);
        REQUIRE(max_change(off, on, rect(0.05, -10., 10., 10.)) < 0.01);
    }
    SECTION("hole through a modifier that turns the option off: off side unchanged, vertical cut at the boundary")
    {
        const auto [off, on] = slice_off_on([](Scene& s) {
            s.add_hole(3.);
            ModelVolume* modifier = s.add_box(ModelVolumeType::PARAMETER_MODIFIER, {11., 22., 22.}, s.at(5.5, 0., 10.));
            modifier->config.set_key_value("teardrop_holes", new ConfigOptionBool(false));
        });
        REQUIRE(max_change(off, on, rect(0.05, -10., 10., 10.)) < 0.01);
        REQUIRE(volume(off) - volume(on) > 5.);
        for (const LayerResult& l : on) {
            CAPTURE(l.print_z);
            const double middle = gap_width_at(l.slices, -5.);
            for (double x : {-9.95, -2., -0.05})
                REQUIRE_THAT(gap_width_at(l.slices, x), Catch::Matchers::WithinAbs(middle, 0.05));
        }
    }
    SECTION("two holes stacked: the lower tip stops min top thickness below the upper hole")
    {
        // d4 at z = 8 (tip 10.83), d4 at z = 12.6 (bottom 10.6)
        const auto [off, on] = slice_off_on([](Scene& s) {
            s.add_hole(2., 0., 0., Vec3d(0., 0., -2.));
            s.add_hole(2., 0., 0., Vec3d(0., 0., 2.6));
        });
        require_min_top(off, on, 1.);
        REQUIRE(volume(off) - volume(on) > 1.); // the upper hole still gets its roof
    }
    SECTION("two holes side by side: the wall between them is kept")
    {
        // d6 at y = -3.5 and y = 3.5: 1 mm wall
        const auto [off, on] = slice_off_on([](Scene& s) {
            s.add_hole(3., 0., 0., Vec3d(0., -3.5, 0.));
            s.add_hole(3., 0., 0., Vec3d(0., 3.5, 0.));
        });
        REQUIRE(max_change(off, on, rect(-10., -0.45, 10., 0.45)) < 0.01);
        REQUIRE(max_overhang(on) < 0.05);
    }
    SECTION("hole close to the top surface: min top thickness kept")
    {
        const std::string min_top = GENERATE("1", "0.4");
        CAPTURE(min_top);
        // d6 at z = 16.5: circle top 19.5, a full tip would reach 20.74 > 20
        const auto [off, on] = slice_off_on([](Scene& s) { s.add_hole(3., 0., 0., Vec3d(0., 0., 6.5)); },
                                            {{"teardrop_holes_min_top_thickness", min_top}});
        require_min_top(off, on, std::stod(min_top));
        REQUIRE(volume(off) - volume(on) > 0.1);
    }
    SECTION("hole under a step in the top: min top thickness kept below the step, up to the faces")
    {
        // the cube's top is at z = 16 for x > 0 and at 20 for x < 0; d4 at z = 13.5: tip 16.33, so it is cut flat at
        // z = 15 under the step, and the step's top must not open near the +X face either
        const auto [off, on] = slice_off_on([](Scene& s) {
            s.add_hole(2., 0., 0., Vec3d(0., 0., 3.5));
            s.add_box(NEGATIVE, {11., 22., 5.}, s.at(5.5, 0., 18.5));
        });
        require_min_top(off, on, 1.);
        REQUIRE(volume(off) - volume(on) > 1.);
    }
    SECTION("hole leaving through a face that leans back: roof runs up to the face")
    {
        // the +X face goes through x = 6 at z = 10 and leans back by 20°: x_face(z) = 6 - (z - 10) tan 20°
        const double lean    = 20. * PI / 180.;
        const auto [off, on] = slice_off_on([lean](Scene& s) {
            s.add_hole(3.);
            const Vec3d centre = s.at(6., 0., 10.) + 15. * Vec3d(std::cos(lean), 0., std::sin(lean));
            s.add_box(NEGATIVE, {30., 30., 40.}, centre, Vec3d(0., -lean, 0.));
        });
        REQUIRE(max_overhang(on) < 0.05);
        for (const LayerResult& l : on) {
            if (l.print_z < 10.)
                continue;
            CAPTURE(l.print_z);
            const double face   = 6. - (l.print_z - l.height / 2. - 10.) * std::tan(lean);
            const double middle = gap_width_at(l.slices, -5.);
            for (double x : {-9.95, 0., face - 0.3})
                REQUIRE_THAT(gap_width_at(l.slices, x), Catch::Matchers::WithinAbs(middle, 0.05));
        }
    }
    SECTION("hole leaving through a face that leans forward: roof runs up to where the face is when the roof starts")
    {
        // the +X face goes through x = 6 at z = 10 and overhangs by 20°: x_face(z) = 6 + (z - 10) tan 20°. The roof
        // starts where the circle gets steeper than 45°, at z = 10 + 3 sin 45° (face at 6.77); beyond that the face
        // itself hangs over the mouth, by 20°, which is space outside the part and left alone. Next to that lip the roof
        // closes in at 45°, as at any end.
        const double lean    = 20. * PI / 180.;
        const auto [off, on] = slice_off_on([lean](Scene& s) {
            s.add_hole(3.);
            const Vec3d centre = s.at(6., 0., 10.) + 15. * Vec3d(std::cos(lean), 0., -std::sin(lean));
            s.add_box(NEGATIVE, {30., 30., 40.}, centre, Vec3d(0., lean, 0.));
        });
        REQUIRE(max_overhang(on, rect(-9.7, -9.7, 6.5, 9.7)) < 0.05);
        const double roof_start = 10. + 3. * std::sin(PI / 4.), roof_face = 6. + (roof_start - 10.) * std::tan(lean);
        for (const LayerResult& l : on) {
            if (l.print_z < 10.)
                continue;
            CAPTURE(l.print_z);
            const double face   = 6. + (l.print_z - l.height / 2. - 10.) * std::tan(lean);
            const double middle = gap_width_at(l.slices, -5.);
            const double end    = std::min(face, roof_face - std::max(0., l.print_z - roof_start));
            for (double x : {-9.95, 0., end - 0.3})
                REQUIRE_THAT(gap_width_at(l.slices, x), Catch::Matchers::WithinAbs(middle, 0.05));
        }
    }
    SECTION("hole entering a wide cavity whose ceiling is between the circle and the tip")
    {
        // d4 at z = 10 from the -X face to x = 0, into a closed cavity x 0..8, y -6..6, z 6..12.4 (tip 12.83)
        const auto [off, on] = slice_off_on([](Scene& s) {
            s.add_cylinder(NEGATIVE, 2., 11., s.at(-5., 0., 10.), along_x);
            s.add_box(NEGATIVE, {8., 12., 6.4}, s.at(4., 0., 9.2));
        });
        REQUIRE(max_overhang(on, rect(-9.7, -9.7, -0.3, 9.7)) < 0.05);
        REQUIRE_THAT(top_of_gap(on, rect(-9.7, -0.1, -0.3, 0.1)), Catch::Matchers::WithinAbs(10. + 2. * std::sqrt(2.), 0.25));
    }
    SECTION("hole cut open by the bed")
    {
        const double z = GENERATE(2., 3.);
        CAPTURE(z);
        const auto [off, on] = slice_off_on([z](Scene& s) { s.add_hole(3., 0., 0., Vec3d(0., 0., z - 10.)); });
        REQUIRE(max_overhang(on) < 0.05);
        REQUIRE_THAT(top_of_gap(on, rect(-9.7, -0.1, 9.7, 0.1)), Catch::Matchers::WithinAbs(z + 3. * std::sqrt(2.), 0.25));
    }
    SECTION("two objects, the option off in the second: only the first changes")
    {
        Scene scene;
        scene.add_hole(3.);
        ModelObject* second = scene.model.add_object(*scene.object);
        second->instances.front()->set_offset(second->instances.front()->get_offset() + Vec3d(40., 0., 0.));
        second->config.set_key_value("teardrop_holes", new ConfigOptionBool(false));
        scene.slice({{"teardrop_holes", "1"}});
        REQUIRE(scene.print.objects().size() == 2);
        REQUIRE(scene.print.objects()[1]->model_object()->config.has("teardrop_holes"));
        const Layers first = layers_of(scene, 0), other = layers_of(scene, 1);
        REQUIRE(max_overhang(first) < 0.05);
        REQUIRE(max_overhang(other) > 1.);
    }
}

TEST_CASE("Teardrop holes leave vertical holes and flat-topped openings alone", "[TeardropHoles]")
{
    using Build              = std::function<void(Scene&)>;
    const auto [name, build] = GENERATE(table<std::string, Build>({
        {"vertical through hole", [](Scene& s) { s.add_cylinder(NEGATIVE, 3., 30., s.at(0., 0., 10.), Vec3d::Zero()); }},
        {"vertical blind hole from below, flat top", [](Scene& s) { s.add_cylinder(NEGATIVE, 3., 10., s.at(0., 0., 4.), Vec3d::Zero()); }},
        {"vertical pocket open at the top", [](Scene& s) { s.add_cylinder(NEGATIVE, 3., 10., s.at(0., 0., 16.), Vec3d::Zero()); }},
        {"vertical slit open to the side", [](Scene& s) { s.add_box(NEGATIVE, {5., 2., 30.}, s.at(8.5, 0., 10.)); }},
        {"flat-topped groove along Y in the +X face", [](Scene& s) { s.add_box(NEGATIVE, {4., 30., 3.}, s.at(10., 0., 10.)); }},
        {"diamond hole along X, already 45° on top",
         [](Scene& s) { s.add_box(NEGATIVE, {30., 4., 4.}, s.at(0., 0., 10.), Vec3d(0.25 * PI, 0., 0.)); }},
    }));
    CAPTURE(name);
    const auto [off, on] = slice_off_on(build);
    REQUIRE(max_change(off, on) < 0.01);
}

TEST_CASE("Teardrop holes with other layer heights and angles", "[TeardropHoles]")
{
    SECTION("layer heights")
    {
        const auto [layer_height,
                    first_layer] = GENERATE(table<std::string, std::string>({{"0.1", "0.1"}, {"0.3", "0.3"}, {"0.2", "0.35"}}));
        CAPTURE(layer_height, first_layer);
        const auto [off, on] = slice_off_on([](Scene& s) { s.add_hole(3.); },
                                            {{"layer_height", layer_height}, {"initial_layer_print_height", first_layer}});
        REQUIRE(max_overhang(on) < 0.05);
        REQUIRE_THAT(top_of_gap(on, rect(-9.7, -0.1, 9.7, 0.1)),
                     Catch::Matchers::WithinAbs(10. + 3. * std::sqrt(2.), std::stod(layer_height) + 0.05));
    }
    SECTION("variable layer height: 0.1 mm below z = 12, 0.3 mm above")
    {
        const auto [off, on] = slice_off_on([](Scene& s) {
            s.add_hole(3.);
            for (const auto& [range, height] :
                 {std::make_pair(t_layer_height_range(0., 12.), 0.1), std::make_pair(t_layer_height_range(12., 20.), 0.3)}) {
                DynamicPrintConfig range_config;
                range_config.set_key_value("layer_height", new ConfigOptionFloat(height));
                s.object->layer_config_ranges[range].assign_config(std::move(range_config));
            }
        });
        REQUIRE(max_overhang(on) < 0.05);
        REQUIRE_THAT(top_of_gap(on, rect(-9.7, -0.1, 9.7, 0.1)), Catch::Matchers::WithinAbs(10. + 3. * std::sqrt(2.), 0.35));
    }
    SECTION("angles other than 45°: flanks at the angle, tip at r / sin(angle)")
    {
        const double angle = GENERATE(30., 60.);
        CAPTURE(angle);
        const auto [off, on] = slice_off_on([](Scene& s) { s.add_hole(3.); },
                                            {{"teardrop_holes_angle", std::to_string(angle)}, {"teardrop_holes_min_top_thickness", "0.5"}});
        REQUIRE(max_overhang(on, cube_inside(on), angle) < 0.05);
        REQUIRE_THAT(top_of_gap(on, rect(-9.7, -0.1, 9.7, 0.1)), Catch::Matchers::WithinAbs(10. + 3. / std::sin(angle * PI / 180.), 0.25));
    }
}

TEST_CASE("Teardrop holes keep a groove facing another body of the same object a groove", "[TeardropHoles]")
{
    // the groove of the test above, facing a second body 8 mm away (x 18..28; a third one at x -28..-18 keeps the
    // object centred): still open to the outside
    const auto [off, on] = slice_off_on([](Scene& s) {
        s.add_cylinder(NEGATIVE, 2., 30., s.at(10., 0., 10.), along_y);
        s.add_box(ModelVolumeType::MODEL_PART, {10., 20., 20.}, s.at(23., 0., 10.));
        s.add_box(ModelVolumeType::MODEL_PART, {10., 20., 20.}, s.at(-23., 0., 10.));
    });
    REQUIRE(max_overhang(off, rect(7., -9.7, 10.5, 9.7)) > 1.);
    REQUIRE(max_change(off, on) < 0.01);
}

TEST_CASE("Teardrop holes leave a spherical cavity alone", "[TeardropHoles]")
{
    // a sphere r = 3 inside the cube: its dome overhangs, but it is no round hole
    const auto [off, on] = slice_off_on(
        [](Scene& s) { s.object->add_volume(make_sphere(3., 2. * PI / 90.), NEGATIVE)->set_offset(s.at(0., 0., 10.)); });
    REQUIRE(max_overhang(off) > 1.);
    REQUIRE(max_change(off, on) < 0.01);
}

TEST_CASE("Teardrop holes leave a groove in a side face alone unless asked", "[TeardropHoles]")
{
    // half-round groove r = 2 along Y in the +X face at z = 10; the slice inside the groove is x 8..10
    const bool grooves = GENERATE(false, true);
    CAPTURE(grooves);
    const auto [off, on]    = slice_off_on([](Scene& s) { s.add_cylinder(NEGATIVE, 2., 30., s.at(10., 0., 10.), along_y); },
                                           {{"teardrop_holes_grooves", grooves ? "1" : "0"}});
    const ExPolygons groove = rect(7., -9.7, 10.5, 9.7);
    REQUIRE(max_overhang(off, groove) > 1.);
    if (grooves) {
        REQUIRE(max_overhang(on, groove) < 0.05);
        // a half teardrop: the tip 2 sqrt(2) above the axis, at the face
        REQUIRE_THAT(top_of_gap(on, rect(9.75, -0.1, 9.95, 0.1)), Catch::Matchers::WithinAbs(10. + 2. * std::sqrt(2.), 0.25));
    } else {
        REQUIRE(max_change(off, on) < 0.01);
    }
}

namespace {

// A 20 mm wide, `depth` deep, 20 mm high block with a hole along Y through it (a round hole of `diameter`, or a square
// slot of that size), the whole object turned by `tilt` degrees about X. Both faces the hole leaves through then lean,
// one forward (overhanging) and one back. Sliced at 0.2 mm with the option off and on.
std::pair<Layers, Layers> slice_tilted(
    bool slot, double diameter, double depth, double tilt, std::initializer_list<ConfigBase::SetDeserializeItem> items = {})
{
    std::pair<Layers, Layers> out;
    for (bool on : {false, true}) {
        Scene scene;
        scene.part().set_mesh(make_cube(20., depth, 20.));
        scene.part().center_geometry_after_creation();
        scene.part().set_offset(Vec3d::Zero());
        if (slot)
            scene.add_box(NEGATIVE, Vec3d(diameter, depth + 10., diameter), Vec3d::Zero());
        else
            scene.add_cylinder(NEGATIVE, 0.5 * diameter, depth + 10., Vec3d::Zero(), along_y);
        scene.object->instances.front()->set_rotation(Vec3d(tilt * PI / 180., 0., 0.));
        scene.config.set_deserialize_strict("teardrop_holes", on ? "1" : "0");
        scene.slice(items);
        (on ? out.second : out.first) = layers_of(scene);
    }
    return out;
}

double carved_volume(const Layers& off, const Layers& on)
{
    double v                          = 0;
    const std::vector<ExPolygons> cut = carved(off, on);
    for (size_t i = 0; i < cut.size(); ++i)
        v += area(cut[i]) * mm2 * off[i].height;
    return v;
}

// Largest area (mm²) by which a layer overhangs the layer below by more than the angle, inside the part's outline in
// both layers (shrunk by 0.3 mm): the faces of a tilted part overhang too, but they are not holes.
double max_overhang_inside_outline(const Layers& layers, double angle = 45.)
{
    double worst = 0;
    for (size_t i = 1; i < layers.size(); ++i) {
        const float dx           = float(scale_(std::tan(angle * PI / 180.) * layers[i].height + 0.02));
        const ExPolygons outline = intersection_ex(closing_ex(layers[i].slices, float(scale_(20.))),
                                                   closing_ex(layers[i - 1].slices, float(scale_(20.))));
        const ExPolygons over    = intersection_ex(diff_ex(layers[i].slices, offset_ex(layers[i - 1].slices, dx)),
                                                   offset_ex(outline, -float(scale_(0.3))));
        worst                    = std::max(worst, area(over) * mm2);
    }
    return worst;
}

} // namespace

// The part turned about X, so each hole's axis tilts up by the same angle and leaves through one face that leans
// forward (overhangs) and one that leans back. Checked for both directions of each tilt:
// - no layer overhangs another by more than 45° inside the part (its faces overhang too, but they are not holes)
// - a hole's top that is already 45° or steeper (tilt from 46°) is left alone
// - no notch at the mouths: a 10 mm deep part removes half as much as a 20 mm deep one (the carve per mm is the
//   same all along, and an extra carve at the mouths would not double)
// - the same carve for both directions of the tilt (the two faces swap roles)
// - holes wider than the max diameter, and a flat-topped slot, are unchanged; the slot gets its roof with flat tops on,
//   but only while its roof overhangs
TEST_CASE("Teardrop holes on a tilted part", "[TeardropHoles]")
{
    const double tilt = GENERATE(10., 20., 26.79, 36., 43.88, 46., 60.);
    CAPTURE(tilt);
    double removed[2];
    for (int side : {0, 1}) {
        const double t = side ? -tilt : tilt;
        CAPTURE(t);
        for (double d : {3., 10.}) {
            CAPTURE(d);
            const auto [off, on] = slice_tilted(false, d, 10., t);
            REQUIRE(max_overhang_inside_outline(on) < 0.05);
            if (tilt > 45.)
                REQUIRE(carved_volume(off, on) < 0.05);
        }
        const auto [off10, on10] = slice_tilted(false, 6., 10., t);
        const auto [off20, on20] = slice_tilted(false, 6., 20., t);
        removed[side]            = carved_volume(off10, on10);
        REQUIRE(max_overhang_inside_outline(on10) < 0.05);
        // Known small effect near the limit: at 43.88° the roof's end cuts about 0.07 mm³ into the lip of the face that
        // leans forward over the mouth (that face lies further back below the top of the hole), the same in both parts.
        REQUIRE(carved_volume(off20, on20) > 2. * removed[side] - (tilt > 43. ? 0.2 : 0.1));
        for (double d : {10.4, 14.}) {
            CAPTURE(d);
            const auto [off, on] = slice_tilted(false, d, 10., t);
            REQUIRE(max_change(off, on) < 0.01);
        }
        const auto [slot_off, slot_on] = slice_tilted(true, 4., 10., t);
        REQUIRE(max_change(slot_off, slot_on) < 0.01);
        const auto [flat_off, flat_on] = slice_tilted(true, 4., 10., t, {{"teardrop_holes_flat_tops", "1"}});
        REQUIRE(max_overhang_inside_outline(flat_on) < 0.05);
        if (tilt > 45.)
            REQUIRE(carved_volume(flat_off, flat_on) < 0.05); // its roof is fine; the face over its mouth is not its roof
    }
    REQUIRE_THAT(removed[0], Catch::Matchers::WithinAbs(removed[1], 0.05 * removed[0] + 0.05));
}

// With grooves on, space beyond a face that is a recess of the face is a gap, but the space under the faces of the
// turned part is not: the same checks for the holes as without.
TEST_CASE("Teardrop holes on a tilted part with grooves on", "[TeardropHoles]")
{
    const double tilt = GENERATE(-43.88, -20., 10., 30.);
    CAPTURE(tilt);
    const auto [off, on] = slice_tilted(false, 6., 10., tilt, {{"teardrop_holes_grooves", "1"}});
    REQUIRE(max_overhang_inside_outline(on) < 0.05);
    const auto [wide_off, wide_on] = slice_tilted(false, 14., 10., tilt, {{"teardrop_holes_grooves", "1"}});
    REQUIRE(max_change(wide_off, wide_on) < 0.01);
    const auto [slot_off, slot_on] = slice_tilted(true, 4., 10., tilt, {{"teardrop_holes_grooves", "1"}});
    REQUIRE(max_change(slot_off, slot_on) < 0.01);
}

// A wall 4 mm thick, standing along X, turned about Z by yaw. `cut` adds the negative volumes in the wall's own
// coordinates (it spans x 0..length, y 0..4, z 0..20 before the turn).
template<class Cut> std::pair<Layers, Layers> slice_wall(double length, double yaw, Cut cut)
{
    return slice_off_on([&](Scene& scene) {
        scene.part().set_mesh(make_cube(length, 4., 20.));
        scene.part().set_offset(Vec3d::Zero());
        cut(scene);
        scene.object->instances.front()->set_rotation(Vec3d(0., 0., yaw * PI / 180.));
    });
}

// A wall standing on four thin pillars, as under a flange: three 5 x 1.8 mm slots through it with flat roofs. The
// angles are those where the face of the turned wall left slivers that made the roof look sloped (bisected on a
// 0.5° sweep), plus the axes.
TEST_CASE("Teardrop holes leave the flat roof of a slot through a thin wall alone at any angle", "[TeardropHoles]")
{
    const double yaw = GENERATE(0., 1., 2., 7., 8., 10., 22., 43., 46., 48., 60., 90.);
    CAPTURE(yaw);
    const auto [off, on] = slice_wall(21.29, yaw, [](Scene& s) {
        for (int k = 0; k < 3; ++k) // slots 5 wide, pillars 1.57 wide between them and at the ends
            s.add_box(NEGATIVE, {5., 10., 1.8}, {1.57 + 2.5 + k * 6.57, 2., 10.9});
    });
    REQUIRE(carved_volume(off, on) < 0.01);
}

// A hole through a wall thinner than the max diameter: the gap in a layer is no deeper than the wall, so no disk fits
// in it. The size check measures the hole across the line between its two mouths instead: a window wider than the
// max diameter (30 x 9 mm, its shallow arched roof overhangs a lot) is left alone, also with the wall turned so the
// mouths lie at an angle to the axes, and when a slit from below leads into it (the gap starts narrow); d6 and d10
// (the max diameter, wider than the wall is thick) get their teardrop.
TEST_CASE("Teardrop holes measure a hole through a thin wall across it", "[TeardropHoles]")
{
    const auto [width, height, yaw, neck] = GENERATE(table<double, double, double, bool>({{30., 9., 0., false},
                                                                                          {30., 9., 30., false},
                                                                                          {30., 9., 0., true},
                                                                                          {30., 9., 30., true},
                                                                                          {6., 6., 0., false},
                                                                                          {6., 6., 30., false},
                                                                                          {10., 10., 0., false},
                                                                                          {10., 10., 30., false}}));
    CAPTURE(width, height, yaw, neck);
    const auto [off, on] = slice_wall(40., yaw, [w = width, h = height, neck = neck](Scene& s) {
        s.add_cylinder(NEGATIVE, 0.5 * w, 10., {20., 2., 12.}, along_y)->set_scaling_factor(Vec3d(1., h / w, 1.));
        if (neck) // a slit 2 mm wide from below into the window: the gap starts narrow and widens into the window
            s.add_box(NEGATIVE, {2., 10., 8.}, {20., 2., 6.});
    });
    if (width > 10.) {
        REQUIRE(max_change(off, on) < 0.01);
    } else {
        const ExPolygons around = offset_ex(ExPolygons{ExPolygon(get_extents(off.front().slices).polygon())}, float(scale_(1.)));
        REQUIRE(carved_volume(off, on) > 0.5);
        REQUIRE(max_overhang(on, around) < 0.05);
    }
}

// A step in a vertical hole has a flat ring for a roof, such as the top of a counterbore. A vertical hole needs no
// roof, so it is left alone, with flat tops on too ("Make overhangs printable" turns such rings into cones).
TEST_CASE("Teardrop holes leave the flat step of a vertical hole alone", "[TeardropHoles]")
{
    const auto [from_below, flat_tops] = GENERATE(table<bool, bool>({{true, false}, {false, false}, {true, true}, {false, true}}));
    CAPTURE(from_below, flat_tops);
    const auto [off, on] = slice_off_on(
        [from_below = from_below](Scene& s) {
            s.add_cylinder(NEGATIVE, 1.5, 30., s.at(0., 0., 10.), Vec3d::Zero()); // d3 through, along Z
            if (from_below)
                s.add_cylinder(NEGATIVE, 3., 8., s.at(0., 0., 0.), Vec3d::Zero()); // d6 counterbore up to z 4
            else
                s.add_cylinder(NEGATIVE, 3., 4., s.at(0., 0., 10.), Vec3d::Zero()); // d6 from z 8 to 12
        },
        {{"teardrop_holes_flat_tops", flat_tops ? "1" : "0"}});
    REQUIRE(max_overhang(off) > 1.);
    REQUIRE(max_change(off, on) < 0.01);
}

// From a real part: a d8.6 hole through a 2.7 mm plate opens into a T-shaped recess 36 mm wide in the 1.6 mm plate in
// front of it, and into a 14 mm recess behind it; all three are one gap in the layer. The hole gets its full teardrop
// up to its tip, the T (wider than the max diameter) is left alone. Once centred, the outer plate with the T spans
// y 4.0 .. 5.75, the plate with the hole y 1.25 .. 4.0.
TEST_CASE("Teardrop holes give a hole behind a wider window its roof and leave the window alone", "[TeardropHoles]")
{
    const auto [off, on] = slice_off_on([](Scene& s) {
        s.part().set_mesh(load_model("teardrop_hole_behind_window.obj"));
        s.part().center_geometry_after_creation();
        s.part().set_offset(Vec3d::Zero());
    });
    const double mm      = scale_(1.);
    const ExPolygons t_plate{ExPolygon(BoundingBox(Point(-50. * mm, 4.05 * mm), Point(50. * mm, 6. * mm)).polygon())};
    const ExPolygons h_plate{ExPolygon(BoundingBox(Point(-50. * mm, 1.3 * mm), Point(50. * mm, 3.95 * mm)).polygon())};
    REQUIRE(max_change(off, on, t_plate) < 0.01);
    double hole = 0, tip = 0;
    const std::vector<ExPolygons> cut = carved(off, on);
    for (size_t i = 0; i < cut.size(); ++i)
        if (const double a = area(intersection_ex(cut[i], h_plate)) * mm2; a > 0) {
            hole += a * off[i].height;
            tip = off[i].print_z;
        }
    REQUIRE(hole > 5.);
    // the tip of a d8.6 teardrop: 4.3 * sqrt(2) above the axis, above the T's ceiling (it rises to about 59.2)
    REQUIRE(tip > 60.);
}

// A straight prism along X, 30 long, of a convex cross-section given in (y, z) around the axis.
indexed_triangle_set make_prism(const std::vector<Vec2d>& outline)
{
    indexed_triangle_set out;
    const int n = int(outline.size());
    for (double x : {-15., 15.})
        for (const Vec2d& p : outline)
            out.vertices.emplace_back(Vec3f(float(x), float(p.x()), float(p.y())));
    for (int k = 1; k + 1 < n; ++k) {
        out.indices.emplace_back(0, k + 1, k);
        out.indices.emplace_back(n, n + k, n + k + 1);
    }
    for (int k = 0; k < n; ++k) {
        out.indices.emplace_back(k, (k + 1) % n, n + (k + 1) % n);
        out.indices.emplace_back(k, n + (k + 1) % n, n + k);
    }
    if (its_volume(out) < 0.)
        for (Vec3i32& f : out.indices)
            std::swap(f[1], f[2]);
    return out;
}

// Points on an arc of radius r round (cy, cz), from angle a0 to a1 (degrees, counter-clockwise from +y).
void arc(std::vector<Vec2d>& out, double cy, double cz, double r, double a0, double a1)
{
    for (int k = 0; k <= 24; ++k) {
        const double a = (a0 + (a1 - a0) * k / 24.) * PI / 180.;
        out.emplace_back(cy + r * std::cos(a), cz + r * std::sin(a));
    }
}

// Straight holes other than round ones are found and roofed alike: an oval, a slot with round ends standing up and
// lying, a D with its flat at the bottom and at the top. One with a flat top only gets a roof with flat tops on.
TEST_CASE("Teardrop holes give straight holes of other shapes a roof", "[TeardropHoles]")
{
    const auto [shape, flat_tops] = GENERATE(table<std::string, bool>({{"oval", false},
                                                                       {"slot standing", false},
                                                                       {"slot lying", false},
                                                                       {"slot lying", true},
                                                                       {"D flat below", false},
                                                                       {"D flat above", false},
                                                                       {"D flat above", true}}));
    CAPTURE(shape, flat_tops);
    std::vector<Vec2d> outline;
    bool flat_top = false;
    if (shape == "oval") {
        for (int k = 0; k < 64; ++k)
            outline.emplace_back(3. * std::cos(2. * PI * k / 64.), 2. * std::sin(2. * PI * k / 64.));
    } else if (shape == "slot standing") { // 4 wide, 8 high
        arc(outline, 0., 2., 2., 0., 180.);
        arc(outline, 0., -2., 2., 180., 360.);
    } else if (shape == "slot lying") { // 8 wide, 4 high: flat top
        arc(outline, 2., 0., 2., -90., 90.);
        arc(outline, -2., 0., 2., 90., 270.);
        flat_top = true;
    } else if (shape == "D flat below") { // d6, flat 1.5 below the axis
        arc(outline, 0., 0., 3., -30., 210.);
    } else { // d6, flat 1.5 above the axis
        arc(outline, 0., 0., 3., 150., 390.);
        flat_top = true;
    }
    const auto [off, on] =
        slice_off_on([&outline](
                         Scene& s) { s.object->add_volume(TriangleMesh(make_prism(outline)), NEGATIVE)->set_offset(s.at(0., 0., 10.)); },
                     {{"teardrop_holes_flat_tops", flat_tops ? "1" : "0"}});
    REQUIRE(max_overhang(off) > 1.);
    if (flat_top && !flat_tops) {
        REQUIRE(max_change(off, on) < 0.01);
    } else {
        REQUIRE(carved_volume(off, on) > 1.);
        REQUIRE(max_overhang(on) < 0.05);
    }
}

// Three slots under a flange on four pillars, on a base deeper than the pillars: the base's top runs round them, one
// face for the floor of all three slots. Each slot is a hole of its own; its flat top gets a roof with flat tops on.
TEST_CASE("Teardrop holes give the slots under a flange on pillars a roof with flat tops on", "[TeardropHoles]")
{
    const bool flat_tops = GENERATE(false, true);
    CAPTURE(flat_tops);
    const auto [off, on] = slice_off_on(
        [](Scene& s) {
            s.part().set_mesh(load_model("teardrop_slots_under_flange.obj"));
            s.part().center_geometry_after_creation();
            s.part().set_offset(Vec3d::Zero());
        },
        {{"teardrop_holes_flat_tops", flat_tops ? "1" : "0"}});
    // inside the slots: x -10 .. 10 (the pillars stand at the ends and between), y -1.7 .. 1.7 (the pillars are 4 deep)
    const ExPolygons slots = rect(-10., -1.7, 10., 1.7);
    REQUIRE(max_overhang(off, slots) > 1.);
    if (flat_tops) {
        REQUIRE(carved_volume(off, on) > 10.);
        REQUIRE(max_overhang(on, slots) < 0.05);
    } else {
        REQUIRE(max_change(off, on) < 0.01);
    }
}

// A shallow blind hole in a side face is a dimple, such as engraved lettering: left alone unless grooves are included.
// As deep as half its width it is a hole.
TEST_CASE("Teardrop holes leave a shallow dimple in a side face alone unless grooves are included", "[TeardropHoles]")
{
    const auto [depth, grooves] = GENERATE(table<double, bool>({{0.8, false}, {0.8, true}, {3.5, false}}));
    CAPTURE(depth, grooves);
    // d6 from the -X face, `depth` deep
    const auto [off, on] = slice_off_on([d = depth](Scene& s) { s.add_cylinder(NEGATIVE, 3., 2. * d, s.at(-10., 0., 10.), along_x); },
                                        {{"teardrop_holes_grooves", grooves ? "1" : "0"}});
    REQUIRE(max_overhang(off, rect(-10.5, -9.7, -10. + depth, 9.7)) > 0.5);
    if (depth < 3. && !grooves) {
        REQUIRE(max_change(off, on) < 0.01);
    } else {
        REQUIRE(carved_volume(off, on) > 0.2);
        REQUIRE(max_overhang(on, rect(-10.5, -9.7, -10. + depth - 0.3, 9.7)) < 0.05);
    }
}

// Holes that cross: each roof runs on through the other hole (a roof ending at the curved wall of the crossing hole left
// an overhang there).
TEST_CASE("Teardrop holes give crossing holes their roofs", "[TeardropHoles]")
{
    const auto [zx, ry, zy] = GENERATE(table<double, double, double>({{10., 3., 10.}, {9., 2., 11.5}, {10., 1.5, 8.}}));
    const double z_x = zx, r_y = ry, z_y = zy;
    CAPTURE(z_x, r_y, z_y);
    const auto [off, on] = slice_off_on([&](Scene& s) {
        s.add_cylinder(NEGATIVE, 3., 30., s.at(0., 0., z_x), along_x);
        s.add_cylinder(NEGATIVE, r_y, 30., s.at(0., 0., z_y), along_y);
    });
    REQUIRE(carved_volume(off, on) > 5.);
    REQUIRE(max_overhang(on) < 0.05);
}

// Holes of random size, axis and place in the cube (seeded): a hole up to the max diameter whose top is flatter than the
// angle gets a roof without overhang; one wider, or tilted past the angle, is left alone.
TEST_CASE("Teardrop holes handle holes of any size, axis and place", "[TeardropHoles]")
{
    const int seed = GENERATE(range(0, 12));
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> u(0., 1.);
    const double yaw = 360. * u(rng), pitch = 55. * u(rng), radius = 0.75 + 5. * u(rng);
    const Vec3d shift(6. * u(rng) - 3., 6. * u(rng) - 3., 6. * u(rng) - 3.);
    CAPTURE(seed, yaw, pitch, radius, shift);
    const auto off = slice_hole(radius, yaw, pitch, shift, false);
    const auto on  = slice_hole(radius, yaw, pitch, shift, true);
    if (2. * radius <= 10. && pitch < 44.) {
        REQUIRE(max_overhang(on) < 0.05);
    } else if (2. * radius > 10.1 || pitch > 46.) {
        REQUIRE(max_change(off, on) < 0.01);
    } else { // at the limits: whatever is done, no overhang gets worse
        REQUIRE(max_overhang(on) < max_overhang(off) + 0.05);
    }
}

// A hole under a step in the top whose edge runs along the hole: where the min top thickness cuts into the roof, it
// cuts the roof's whole width, so the tip ends in a flat ceiling across the hole. A cut on the step side only left
// the other shoulder carved, and the layer above bridged over it (worse than no roof).
TEST_CASE("Teardrop holes cut the roof flat across its width under a step", "[TeardropHoles]")
{
    const double z = GENERATE(12.5, 13.5);
    CAPTURE(z);
    // d4 along X at z; the top is at 16 on the +Y half (a step along the hole, its edge above the axis)
    const auto [off, on] = slice_off_on([z](Scene& s) {
        s.add_cylinder(NEGATIVE, 2., 30., s.at(0., 0., z), along_x);
        s.add_box(NEGATIVE, {30., 10., 5.}, s.at(0., 5., 18.5));
    });
    REQUIRE(max_overhang(on) < max_overhang(off) + 0.05);
    require_min_top(off, on, 1.);
}

// Steeper angles for holes of any axis: no overhang steeper than the angle is left, and a hole whose top is already as
// steep (tilted by 90° - angle or more) is left alone. Turned, tilted, and both, at 60° and 70°.
TEST_CASE("Teardrop holes follow steeper angles for any hole axis", "[TeardropHoles]")
{
    const double angle = GENERATE(60., 70.);
    // yaw, pitch
    const auto [yaw, pitch] = GENERATE(table<double, double>({{0., 0.}, {30., 0.}, {45., 0.}, {0., 15.}, {30., 10.}, {0., 25.}, {0., 35.}}));
    CAPTURE(angle, yaw, pitch);
    Layers layers[2];
    for (bool on : {false, true}) {
        Scene scene;
        scene.add_hole(3., yaw, pitch);
        scene.slice({{"teardrop_holes", on ? "1" : "0"},
                     {"teardrop_holes_angle", std::to_string(angle)},
                     {"teardrop_holes_min_top_thickness", "0"}});
        layers[on] = layers_of(scene);
    }
    const Layers &off = layers[0], &on = layers[1];
    if (pitch < 90. - angle - 1.) {
        REQUIRE(max_overhang(on, cube_inside(on), angle) < 0.05);
        if (max_overhang(off, cube_inside(off), angle) > 0.5)
            REQUIRE(carved_volume(off, on) > 0.1);
    } else {
        REQUIRE(max_change(off, on) < 0.01);
    }
    if (yaw == 0. && pitch == 0.) // horizontal: the tip at r / sin(angle)
        REQUIRE_THAT(top_of_gap(on, rect(-9.7, -0.1, 9.7, 0.1)), Catch::Matchers::WithinAbs(10. + 3. / std::sin(angle * PI / 180.), 0.25));
}
