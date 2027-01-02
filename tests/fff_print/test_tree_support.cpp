#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <initializer_list>
#include <limits>
#include <utility>
#include <vector>
#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include <cstddef>
#include "libslic3r/libslic3r.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/Layer.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_helpers.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/SlicesToTriangleMesh.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include "libslic3r/Thread.hpp"
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <tuple>
#include <vector>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/parallel_for.h>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCode/ToolOrdering.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/MeshBoolean.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/TriangleMeshSlicer.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Fill/FillBase.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/Support/OrganicToolpaths.hpp"
#include "libslic3r/Support/SupportCommon.hpp"
#include "libslic3r/Support/SupportLayer.hpp"
#include "libslic3r/Support/SupportParameters.hpp"
#include "libslic3r/Support/TreeSupport3D.hpp"
#include "libslic3r/Support/TreeModelVolumes.hpp"
#include "libslic3r/Support/TreeSupportCommon.hpp"
#include "test_utils.hpp"

using namespace Slic3r::Test;
using namespace Slic3r;


namespace {

// The upper plate overhangs both the lower plate and open air, so branches land on the model and on
// the bed in the same slice.
TriangleMesh two_tier_mesh()
{
    TriangleMesh lower  = make_cube(30, 30, 3);
    TriangleMesh column = make_cube(8, 8, 15);
    TriangleMesh upper  = make_cube(50, 50, 3);
    // Each part overlaps the one below rather than resting on it; a coplanar join slices ambiguously.
    column.translate(11.f, 11.f, 2.f);
    upper.translate(-10.f, -10.f, 16.f);
    TriangleMesh mesh = lower;
    mesh.merge(column);
    mesh.merge(upper);
    return mesh;
}

// A slab on a column overhangs it on one side. One layer higher, two wings leave the slab's other
// two sides, so both wings are new overhangs on the same layer, next to the slab's overhang.
TriangleMesh slab_with_two_wings_mesh()
{
    TriangleMesh column = make_cube(10, 10, 5.1);
    TriangleMesh slab   = make_cube(14, 10, 5);
    TriangleMesh front  = make_cube(4, 6.1, 4.8);
    TriangleMesh back   = make_cube(4, 6.1, 4.8);
    // Each part overlaps the one it joins rather than resting on it; a coplanar join slices ambiguously.
    slab.translate(0.f, 0.f, 5.f);
    front.translate(10.f, -6.f, 5.2f);
    back.translate(10.f, 9.9f, 5.2f);
    TriangleMesh mesh = column;
    mesh.merge(slab);
    mesh.merge(front);
    mesh.merge(back);
    return mesh;
}

TriangleMesh scaled(TestMesh id, float scale)
{
    TriangleMesh mesh = Slic3r::Test::mesh(id);
    mesh.scale(scale);
    return mesh;
}

// `extra` is applied last, so a caller can add or override any key.
void slice_with_tree_support(const TriangleMesh &mesh, Slic3r::Print &print, const char *style,
                             int threshold_angle = 30, int build_plate_only = 0, int raft_layers = 0,
                             std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem> extra = {})
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",              1 },
        { "support_type",                "tree(auto)" },
        { "support_style",               style },
        { "support_on_build_plate_only", build_plate_only },
        { "support_threshold_angle",     threshold_angle },
        { "raft_layers",                 raft_layers },
        { "layer_height",                0.2 },
    });
    config.set_deserialize_strict(extra);
    Slic3r::Test::init_and_process_print({ mesh }, print, config);
}

Points support_points(const Slic3r::Print &print)
{
    Points points;
    for (const SupportLayer *layer : print.objects().front()->support_layers())
        layer->support_fills.collect_points(points);
    return points;
}

size_t support_point_count(const TriangleMesh &mesh, const char *style, int threshold_angle = 30,
                           int build_plate_only = 0)
{
    Slic3r::Print print;
    slice_with_tree_support(mesh, print, style, threshold_angle, build_plate_only);
    return support_points(print).size();
}

// Index of the first differing point, or the common length when they match. An index keeps a
// failure readable; comparing the vectors themselves dumps thousands of points.
size_t first_difference(const Points &a, const Points &b)
{
    const size_t common = std::min(a.size(), b.size());
    for (size_t i = 0; i < common; ++i)
        if (a[i] != b[i])
            return i;
    return common;
}

// Slice `mesh` twice and require an identical support point sequence. Point counts and total
// length are order insensitive, so the sequence is what a reordering shows up in.
void sliced_twice_matches(const TriangleMesh &mesh, int build_plate_only, const char *style = "tree_slim",
                          std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem> extra = {})
{
    Slic3r::Print first_print, second_print;
    slice_with_tree_support(mesh, first_print, style, 30, build_plate_only, 0, extra);
    slice_with_tree_support(mesh, second_print, style, 30, build_plate_only, 0, extra);
    const Points first  = support_points(first_print);
    const Points second = support_points(second_print);
    REQUIRE(first.size() > 1000); // without support the comparison below passes vacuously
    REQUIRE(second.size() == first.size());
    REQUIRE(first_difference(first, second) == first.size());
}

} // namespace

TEST_CASE("Tree support is generated for an overhang and not for a plain cube", "[TreeSupport]")
{
    REQUIRE(support_point_count(scaled(TestMesh::overhang, 2.f), "tree_slim") > 1000);
    REQUIRE(support_point_count(Slic3r::Test::cube(20), "tree_slim") == 0);
}

TEST_CASE("Restricting tree support to the build plate changes what is generated", "[TreeSupport]")
{
    const TriangleMesh mesh = two_tier_mesh();
    const size_t anywhere    = support_point_count(mesh, "tree_slim", 30, 0);
    const size_t plate_only  = support_point_count(mesh, "tree_slim", 30, 1);
    REQUIRE(anywhere > 1000);
    REQUIRE(plate_only > 1000);
    // The upper plate overhangs the lower one, so some branches would land on the model.
    REQUIRE(plate_only != anywhere);
}

TEST_CASE("Tree support layers rise monotonically within the layer height limits", "[TreeSupport]")
{
    Slic3r::Print print;
    slice_with_tree_support(scaled(TestMesh::overhang, 2.f), print, "tree_slim");
    const double nozzle = print.config().nozzle_diameter.values.front();

    size_t checked = 0;
    double previous = 0;
    bool   previous_was_adjacent = false;
    for (const SupportLayer *layer : print.objects().front()->support_layers()) {
        if (layer->print_z <= 0 || layer->height <= 0) {
            // Layers with no nodes are left at zero. Skipping one leaves a hole, so the next pair
            // spans more than one layer and its gap says nothing about the layer height limit.
            previous_was_adjacent = false;
            continue;
        }
        if (previous > 0) {
            CAPTURE(previous, layer->print_z);
            REQUIRE(layer->print_z > previous);
            if (previous_was_adjacent)
                REQUIRE(layer->print_z - previous <= nozzle + EPSILON);
        }
        previous = layer->print_z;
        previous_was_adjacent = true;
        ++checked;
    }
    REQUIRE(checked > 10);
}

TEST_CASE("A raft is still generated under tree support", "[TreeSupport]")
{
    // The mesh supports itself, so a layer count alone passes with no raft at all.
    Slic3r::Print rafted, unrafted;
    slice_with_tree_support(scaled(TestMesh::overhang, 2.f), rafted, "tree_slim", 30, 0, 3);
    slice_with_tree_support(scaled(TestMesh::overhang, 2.f), unrafted, "tree_slim", 30, 0, 0);
    const PrintObject *rafted_object   = rafted.objects().front();
    const PrintObject *unrafted_object = unrafted.objects().front();
    REQUIRE(rafted_object->support_layers().size() > unrafted_object->support_layers().size());
    // The raft goes under the object.
    REQUIRE(rafted_object->layers().front()->print_z > unrafted_object->layers().front()->print_z);
}

// A plate on a column overhangs a slab that covers the whole bed, so support could only land on the slab.
TEST_CASE("Tree support on the build plate only leaves out branches that land on the first layer of the model", "[TreeSupport][Regression]")
{
    const double slab_height = GENERATE(0.2, 0.6);
    CAPTURE(slab_height);
    TriangleMesh mesh   = make_cube(80, 80, slab_height);
    TriangleMesh column = make_cube(6, 6, 5.1 - slab_height);
    TriangleMesh plate  = make_cube(30, 30, 1);
    // Each part overlaps the one below rather than resting on it; a coplanar join slices ambiguously.
    column.translate(37.f, 37.f, float(slab_height) - 0.05f);
    plate.translate(25.f, 25.f, 5.f);
    mesh.merge(column);
    mesh.merge(plate);

    Slic3r::Print print;
    slice_with_tree_support(mesh, print, "tree_slim", 30, 1);
    CHECK(support_points(print).empty());
}

TEST_CASE("Organic tree support prints every layer under a low overhang", "[TreeSupport][Regression]")
{
    // Single interface tips hold the 0.5 mm overhang, a continuous interface holds the 2 mm one.
    const double overhang = GENERATE(0.5, 2.0);
    CAPTURE(overhang);
    const double plate_size = 10. + 2. * overhang;
    TriangleMesh mesh  = make_cube(10, 10, 1);
    TriangleMesh plate = make_cube(plate_size, plate_size, 2);
    plate.translate(float(-overhang), float(-overhang), 0.8f);
    mesh.merge(plate);

    Slic3r::Print print;
    slice_with_tree_support(mesh, print, "organic", 30, 0, 0, {
        { "initial_layer_print_height",           0.2 },
        { "support_top_z_distance",               0.2 },
        { "support_remove_small_overhang",        0 },
        { "support_interface_top_layers",         2 },
        { "tree_support_branch_diameter_organic", 2.0 },
        { "tree_support_tip_diameter",            2.0 },
    });

    // The plate is 0.8 mm above the bed and the gap under it takes one layer of 0.2 mm, so three are left.
    const auto &layers = print.objects().front()->support_layers();
    REQUIRE(layers.size() == 3);
    for (const SupportLayer *layer : layers) {
        CAPTURE(layer->print_z);
        CHECK_FALSE(layer->support_fills.empty());
    }
}

TEST_CASE("A one layer raft under tree support is one first layer below the object", "[TreeSupport][Regression]")
{
    Slic3r::Print print;
    slice_with_tree_support(make_cube(20, 20, 5), print, "tree_hybrid", 30, 0, 1);
    const PrintObject &object = *print.objects().front();
    const Layer       &first  = *object.layers().front();
    const auto        &layers = object.support_layers();
    REQUIRE_FALSE(layers.empty());
    CHECK_THAT(layers.front()->print_z, Catch::Matchers::WithinAbs(print.config().initial_layer_print_height.value, EPSILON));
    CHECK_FALSE(layers.front()->support_fills.entities.empty());
    // The raft and the gap above it end where the object's first layer starts.
    for (const SupportLayer *layer : layers)
        if (layer->print_z < first.print_z + EPSILON)
            CHECK(layer->print_z < first.print_z - first.height + EPSILON);
}

// Slim, Strong and Hybrid size their raft by the first layer expansion instead of the raft expansion.
TEST_CASE("The first layer expansion widens every layer of a tree support raft once", "[TreeSupport][Regression]")
{
    // With 4 raft layers, the first two are raft base layers. A one layer raft is an interface layer only.
    const int raft_layers = GENERATE(1, 4);
    CAPTURE(raft_layers);
    auto raft_widths = [raft_layers](double expansion) {
        Slic3r::Print print;
        slice_with_tree_support(make_cube(20, 20, 5), print, "tree_hybrid", 30, 0, raft_layers, { { "raft_first_layer_expansion", expansion } });
        const auto &layers = print.objects().front()->support_layers();
        REQUIRE(layers.size() > 1);
        // Along its fill lines, which end at the raft's edge. Across them, sparse lines stop short of it.
        auto width = [&layers](size_t idx) {
            Points points;
            layers[idx]->support_fills.collect_points(points);
            const Point size = BoundingBox(points).size();
            return unscaled(std::max(size.x(), size.y()));
        };
        return std::make_pair(width(0), raft_layers > 1 ? width(1) : 0.);
    };
    const auto [first_narrow, second_narrow] = raft_widths(2.);
    const auto [first_wide, second_wide]     = raft_widths(6.);
    // 4 mm more on each side.
    CHECK_THAT(first_wide - first_narrow, Catch::Matchers::WithinAbs(8., 0.5));
    if (raft_layers > 1)
        CHECK_THAT(second_wide - second_narrow, Catch::Matchers::WithinAbs(8., 0.5));
}

TEST_CASE("Organic support at the default settings stands on what is below it", "[TreeSupport][Organic][Regression]")
{
    // All but the support type at its default: a 0.4 mm nozzle, 0.2 mm layers, a hollow base spaced 2.5 mm and an
    // automatic interface pattern, with a raft and without, on the build plate only and not. In the middle of the bed:
    // the arranging helpers centre a model on the origin, mostly off the bed, which the support is clipped to.
    // Half of the combinations, with every pair of values. Each of them has failed on a defect this test is for:
    // slivers printed over nothing (the first), strips narrower than a line left out (the third) or printed too narrow
    // (the others).
    const auto [tier, raft_layers, build_plate_only] =
        GENERATE(table<int, int, int>({ { 0, 0, 0 }, { 0, 2, 1 }, { 1, 0, 1 }, { 1, 2, 0 } }));
    CAPTURE(tier, raft_layers, build_plate_only);
    // A plate 30 mm square, 12 mm above the bed, on a column 6 mm square standing on a plate 20 mm square 3 mm tall:
    // the branches land on the lower plate and on the bed, and the bodies under the upper plate grow hollow, their tops
    // widened under it. Or a plate 25 mm square, 9 mm above the bed, on a column 4 mm square standing on a plate 15 mm
    // square 2 mm tall, where a body near the column narrows to a strip less than a line wide beside a hole in it.
    const float  lower_side  = tier == 0 ? 20.f : 15.f, lower_height = tier == 0 ? 3.f : 2.f;
    const float  column_side = tier == 0 ? 6.f : 4.f, upper_side = tier == 0 ? 30.f : 25.f;
    const float  upper_z     = tier == 0 ? 12.f : 9.f;
    TriangleMesh mesh   = make_cube(lower_side, lower_side, lower_height);
    TriangleMesh column = make_cube(column_side, column_side, upper_z - lower_height + 1.5f);
    TriangleMesh upper  = make_cube(upper_side, upper_side, 2);
    // Each part overlaps the one below rather than resting on it; a coplanar join slices ambiguously.
    column.translate(0.5f * (lower_side - column_side), 0.5f * (lower_side - column_side), lower_height - 1.f);
    upper.translate(0.5f * (lower_side - upper_side), 0.5f * (lower_side - upper_side), upper_z);
    mesh.merge(column);
    mesh.merge(upper);
    mesh.translate(100.f - 0.5f * lower_side, 100.f - 0.5f * lower_side, 0.f);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "enable_support", 1 }, { "support_type", "tree(auto)" },
        { "support_style", "organic" }, { "support_on_build_plate_only", build_plate_only },
        { "support_threshold_angle", 30 }, { "raft_layers", raft_layers }, { "layer_height", 0.2 } });
    Print print;
    Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ std::move(mesh) }, print, model, config, nullptr, false);
    print.process();
    REQUIRE(support_points(print).size() > 1000);
    const PrintObject &object = *print.objects().front();
    const double       crumb  = scaled<double>(1.) * SupportParameters(object).support_material_flow.scaled_width();
    CHECK(floating_support_islands(object, crumb).empty());
    CHECK(object.step_state_with_warnings(posSupportMaterial).warnings.empty());
}

// Organic supports under a plate overhanging a column by 6 mm on every side, 15 mm above the bed.
// Returns the area of the bounding box of the first support layer, in mm². A foot is no wider than
// its tree is tall, so these trees can reach every diameter the tests below set.
double organic_plate_footprint(std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem> extra)
{
    TriangleMesh mesh = make_cube(4, 4, 15.5);
    mesh.translate(6.f, 6.f, 0.f);
    TriangleMesh plate = make_cube(16, 16, 2);
    plate.translate(0.f, 0.f, 15.f);
    mesh.merge(plate);
    Slic3r::Print print;
    slice_with_tree_support(mesh, print, "organic", 30, 1, 0, extra);
    Points points;
    print.objects().front()->support_layers().front()->support_fills.collect_points(points);
    REQUIRE(points.size() > 10);
    const BoundingBox box(points);
    return unscaled<double>(box.size().x()) * unscaled<double>(box.size().y());
}

TEST_CASE("Organic trees widen at the bed to their initial layer diameter", "[TreeSupport][Radius]")
{
    const double wide = organic_plate_footprint({{"tree_support_initial_layer_diameter", 7.5}});
    // At most the 2 mm branch diameter: the branches do not widen towards the bed at all.
    const double none = organic_plate_footprint({{"tree_support_initial_layer_diameter", 0.}});
    const double narrow = organic_plate_footprint({{"tree_support_initial_layer_diameter", 3.}});
    CAPTURE(wide, narrow, none);
    CHECK(narrow < wide);
    CHECK(none < wide);
}

TEST_CASE("Organic trees are no wider than their trunk diameter", "[TreeSupport][Radius]")
{
    // The feet widen towards the 7.5 mm initial layer diameter unless the trunk diameter stops them.
    const double unlimited = organic_plate_footprint({{"tree_support_trunk_diameter", 0.}});
    const double limited = organic_plate_footprint({{"tree_support_trunk_diameter", 3.}});
    CAPTURE(unlimited, limited);
    CHECK(limited < unlimited);
}

// drop_nodes() decides the node merges and spawns the next layer's nodes in parallel. Every one of
// those decisions has to be applied in a fixed order, or the same model gives different branches on
// each slice.
TEST_CASE("Tree support toolpaths do not depend on thread scheduling", "[TreeSupport][Regression]")
{
    // Scaled up so that a layer holds enough nodes for the parallel range to be split. At stock
    // size it stays in one chunk and the order never varies.
    SECTION("overhang")            { sliced_twice_matches(scaled(TestMesh::overhang, 2.f), 0); }
    SECTION("bridge with hole")    { sliced_twice_matches(scaled(TestMesh::bridge_with_hole, 3.f), 0); }
    // Dropping every branch that cannot reach the bed leaves the survivors dense enough that the
    // neighbour merge fires in bulk.
    SECTION("on the build plate")  { sliced_twice_matches(scaled(TestMesh::overhang, 4.f), 1); }
    // Branches resting on the model are what put nodes in a part group other than 0, which is the
    // only way to reach the prune in the second pass. tree_hybrid additionally builds polygon
    // nodes, so it is the only style that exercises the overhang merge.
    SECTION("resting on the model") { sliced_twice_matches(two_tier_mesh(), 0); }
    SECTION("hybrid on the model")  { sliced_twice_matches(two_tier_mesh(), 0, "tree_hybrid"); }
}

// Prim breaks equal-distance ties by heap address. A 1 mm branch diameter puts neighbours close
// enough to tie, and an explicit line width pins max_move_dist, so the moved tie winner reaches
// the support toolpaths.
TEST_CASE("Tree support toolpaths do not depend on the MST tie order", "[TreeSupport][Regression]")
{
    sliced_twice_matches(two_tier_mesh(), 0, "tree_hybrid", {
        { "tree_support_branch_diameter", 1.0 },
        { "tree_support_branch_distance", 5.0 },
        { "tree_support_branch_angle",    40 },
        { "support_line_width",           0.4 },
    });
}

TEST_CASE("Collision areas of tree support stay in place when higher layers are calculated", "[TreeSupport][Regression]")
{
    Slic3r::Print print;
    slice_with_tree_support(Slic3r::Test::cube(20), print, "organic"); // 100 layers
    const std::vector<Vec2d> bed = { { 0., 0. }, { 200., 0. }, { 200., 200. }, { 0., 200. } };
    const BuildVolume        build_volume{ bed, 200., {}, {} };
    const TreeSupport3D::TreeModelVolumes volumes{ *print.objects().front(), build_volume, scaled<coord_t>(1.), scaled<coord_t>(0.5), 0 };

    const Polygons *low = &volumes.getCollision(0, 10, true);
    REQUIRE(! low->empty());
    REQUIRE(! volumes.getCollision(0, 90, true).empty());
    CHECK(&volumes.getCollision(0, 10, true) == low);
}

// Branches landing on the lower plate get the bottom gap and then every bottom interface layer asked for. The contact
// search stops at the gap and interface height below each layer, so it must still reach the plate from the highest
// interface layer, and the layers above must not get an interface.
TEST_CASE("Tree support resting on the model gets every bottom interface layer above the gap", "[TreeSupport]")
{
    const int    interface_layers = 2;
    const double lower_top = 3., upper_bottom = 16.; // two_tier_mesh()
    Slic3r::Print print;
    slice_with_tree_support(two_tier_mesh(), print, "tree_slim", 30, 0, 0, {
        { "support_interface_top_layers",    interface_layers },
        { "support_interface_bottom_layers", interface_layers },
        { "support_bottom_z_distance",       0.2 },
    });

    int above_plate = 0, between_plates = 0;
    for (const SupportLayer *layer : print.objects().front()->support_layers()) {
        bool has_interface = false;
        for (const ExtrusionEntity *entity : layer->support_fills.flatten().entities)
            has_interface |= entity->role() == erSupportMaterialInterface;
        if (! has_interface)
            continue;
        if (layer->print_z > lower_top && layer->print_z < lower_top + 1.5)
            ++above_plate;
        else if (layer->print_z < upper_bottom - 1.5)
            ++between_plates;
    }
    CHECK(above_plate == interface_layers);
    CHECK(between_plates == 0);
}

// Each node under an overhang adds the whole overhang to its roof list, so the top interface is a solid sheet rather
// than the branch circles alone. Counting interface layers would not notice the sheet missing.
TEST_CASE("Tree support top interface covers the whole overhang", "[TreeSupport]")
{
    const double upper_bottom = 16.; // two_tier_mesh()
    Slic3r::Print print;
    slice_with_tree_support(two_tier_mesh(), print, "tree_slim", 30, 0, 0, {
        // The test print is centred on the origin, and tree support drops nodes off the bed.
        { "printable_area",               "-100x-100,100x-100,100x100,-100x100" },
        { "support_interface_top_layers", 2 },
        { "support_interface_spacing",    0 },
    });
    const PrintObject &object = *print.objects().front();

    // The underside of the upper plate, less the column and a margin for the xy distance kept around it.
    ExPolygons underside, column;
    for (const Layer *layer : object.layers())
        if (layer->print_z < upper_bottom)
            column = layer->lslices;
        else if (underside.empty())
            underside = layer->lslices;
    const ExPolygons overhang = diff_ex(underside, offset_ex(column, scaled<float>(2.)));
    REQUIRE(area(overhang) > 0);

    const SupportLayer *top_interface = nullptr;
    for (const SupportLayer *layer : object.support_layers())
        if (layer->print_z < upper_bottom)
            for (const ExtrusionEntity *entity : layer->support_fills.flatten().entities)
                if (entity->role() == erSupportMaterialInterface)
                    top_interface = layer;
    REQUIRE(top_interface != nullptr);

    Polygons covered;
    for (const ExtrusionEntity *entity : top_interface->support_fills.flatten().entities)
        if (entity->role() == erSupportMaterialInterface)
            entity->polygons_covered_by_width(covered, scaled<float>(0.05));
    const double uncovered = area(diff_ex(overhang, covered)) / area(overhang);
    INFO("uncovered fraction " << uncovered);
    CHECK(uncovered < 0.02);
}

// Both wings join the cluster of the slab's overhang on the same layer, and each must still get its own support.
TEST_CASE("Tree support reaches every overhang that joins a cluster on the same layer", "[TreeSupport][Regression]")
{
    const char *style = GENERATE("tree_hybrid", "organic");
    CAPTURE(style);
    Slic3r::Print print;
    slice_with_tree_support(slab_with_two_wings_mesh(), print, style, 30, 0, 0, {
        // The test print is centred on the origin, and tree support drops nodes off the bed.
        { "printable_area",             "-100x-100,100x-100,100x100,-100x100" },
        { "initial_layer_print_height", 0.2 },
        // Overhangs join a cluster within one line width, and the default of 0 never joins them.
        { "line_width",                 0.45 },
    });
    const PrintObject *object = print.objects().front();

    // The slab is 10 mm deep and centred between the wings, which reach 6 mm past it on each side.
    const BoundingBox top        = get_extents(object->layers().back()->lslices);
    const coord_t     wing_depth = (top.size().y() - scaled<coord_t>(10.)) / 2;
    REQUIRE(wing_depth > scaled<coord_t>(5.));
    // Points more than 1 mm past the slab's edge are under a wing, not under the slab's own overhang.
    const coord_t front_limit = top.min.y() + wing_depth - scaled<coord_t>(1.);
    const coord_t back_limit  = top.max.y() - wing_depth + scaled<coord_t>(1.);

    // The wings start at 5.2 mm, so their contact is in the support layers just below.
    size_t under_front = 0;
    size_t under_back  = 0;
    for (const SupportLayer *layer : object->support_layers()) {
        if (layer->print_z < 4. || layer->print_z > 5.2 + EPSILON)
            continue;
        Points points;
        layer->support_fills.collect_points(points);
        for (const Point &pt : points) {
            if (pt.y() < front_limit)
                ++under_front;
            else if (pt.y() > back_limit)
                ++under_back;
        }
    }
    // The wings mirror each other, so each gets a similar amount. Branches spreading from the slab
    // put a little under a wing even when the wing itself has no contact.
    CAPTURE(under_front, under_back);
    REQUIRE(under_back > 0);
    REQUIRE(2 * under_front > under_back);
    REQUIRE(2 * under_back > under_front);
}

// A cube tipped onto an edge has a steep underside, which overhangs each layer below by a narrow strip only.
TEST_CASE("Organic support reaches a steep underside when the XY distance is at most half the outer wall", "[TreeSupport][Regression]")
{
    // Half of the 0.42 mm outer wall is 0.21 mm: 0.2 is below it, 0.3 above it.
    const double xy_distance = GENERATE(0.2, 0.3);
    CAPTURE(xy_distance);
    // However small the cube, each layer steps out by 0.29 mm on one side and by 0.14 mm on the other.
    // The first side goes up to 5.7 mm above the bed, the second to 8.2 mm.
    TriangleMesh mesh = make_cube(10, 10, 10);
    mesh.rotate_y(float(35. * PI / 180.));
    Slic3r::Print print;
    slice_with_tree_support(mesh, print, "organic", 60, 0, 0, {
        // The test print is centred on the origin, and tree support drops nodes off the bed.
        { "printable_area",             "-100x-100,100x-100,100x100,-100x100" },
        { "outer_wall_line_width",      0.42 },
        { "support_object_xy_distance", xy_distance },
    });
    CHECK(support_points(print).size() > 1000);
    // The strips high up get their support too, not only those near the bed.
    const auto &layers = print.get_object(0)->support_layers();
    CHECK(std::any_of(layers.begin(), layers.end(),
        [](const SupportLayer *layer) { return layer->print_z > 4. && ! layer->support_fills.empty(); }));
}

// Hybrid tree support grows its first layer by raft_first_layer_expansion after the support was clipped to
// the bed, so the grown footprint must be clipped again.
TEST_CASE("Hybrid tree support first layer expansion stays on the bed", "[TreeSupport][Regression]")
{
    const double bed_max_x = 56.;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "printable_area",             "0x0,56x0,56x100,0x100" },
        { "enable_support",             1 },
        { "support_type",               "tree(auto)" },
        { "support_style",              "tree_hybrid" },
        { "raft_layers",                0 },
        { "raft_first_layer_expansion", 5 },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
    });
    // A block with a ledge that overhangs to 2 mm from the bed's right edge, closer than the expansion.
    TriangleMesh block = make_cube(20, 40, 8);
    TriangleMesh ledge = make_cube(9.1, 40, 1.9);
    block.translate(25.f, 30.f, 0.f);
    // The ledge overlaps the block rather than touching it; a coplanar join slices ambiguously.
    ledge.translate(44.9f, 30.f, 6.f);
    block.merge(ledge);

    Slic3r::Print print;
    Slic3r::Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ std::move(block) }, print, model, config, nullptr, false);
    print.process();

    const PrintObject *object = print.objects().front();
    REQUIRE(!object->support_layers().empty());
    Points first_layer;
    object->support_layers().front()->support_fills.collect_points(first_layer);
    REQUIRE(!first_layer.empty());
    const Point shift = object->instances().front().shift;
    double max_x = 0.;
    for (const Point &pt : first_layer)
        max_x = std::max(max_x, unscale<double>(pt.x() + shift.x()));
    // Without the expansion the support stops near the ledge's edge at 54 mm, so this shows the expansion ran.
    REQUIRE(max_x > 55.);
    CHECK(max_x <= bed_max_x);
}

// Analytical Organic fixtures and output checks. Expected contacts come from the input mesh,
// independently of TreeSupport3D's selected tips, influence areas and material masks.

namespace organic_tdd {

constexpr double layer_height = 0.04;
constexpr double first_layer_height = 0.1;
constexpr double line_width = 0.22;
constexpr double top_gap = 0.08;
constexpr double contact_bottom = 6.;
// Support is written with three XY decimals whatever high_precision_gcode, so a rounded point lies up to
// 0.0005 * sqrt(2) mm off. Include two rounded endpoints, float move coordinates (below 200 mm) and the
// round-offset approximation of a quarter of this tolerance.
constexpr double geometry_tolerance = 0.002;

struct Contact {
    double x, y, width, depth;
    double bottom_z = contact_bottom;
    bool make_pad = true;

    Polygon polygon(double inset = 0.) const
    {
        const double hx = width / 2. - inset, hy = depth / 2. - inset;
        return Polygon({Point::new_scale(x - hx, y - hy), Point::new_scale(x + hx, y - hy),
                        Point::new_scale(x + hx, y + hy), Point::new_scale(x - hx, y + hy)});
    }
};

struct Fixture {
    std::string name;
    std::vector<Contact> contacts;
    std::vector<TriangleMesh> extra_solids;

    TriangleMesh mesh() const
    {
        // One object with disjoint, closed solids. The bed anchor preserves the pads' Z
        // through ensure_on_bed, without introducing extra overhangs on connecting bars.
        TriangleMesh body = make_cube(1., 1., 1.);
        body.translate(40.f, 100.f, 0.f);
        for (const Contact &contact : contacts) {
            if (!contact.make_pad) continue;
            TriangleMesh pad = make_cube(contact.width, contact.depth, 1.);
            pad.translate(float(contact.x - contact.width / 2.),
                          float(contact.y - contact.depth / 2.), float(contact.bottom_z));
            body.merge(pad);
        }
        for (const TriangleMesh &solid : extra_solids)
            body.merge(solid);
        return body;
    }
};

Fixture fixture(const std::string &name)
{
    if (name == "single")   return {name, {{50., 100., 2., 2.}}};
    if (name == "pair")     return {name, {{50., 98., 2., 2.}, {50., 102., 2., 2.}}};
    if (name == "unequal")  return {name, {{50., 98., 1.5, 1.5}, {50., 102., 2., 2.}}};
    if (name == "triangle") return {name, {{50., 97., 2., 2.}, {50., 103., 2., 2.}, {54., 100., 2., 2.}}};
    REQUIRE(name == "roof");
    return {name, {{50., 100., 8., 8.}}};
}

DynamicPrintConfig config(const char *base)
{
    DynamicPrintConfig result = DynamicPrintConfig::full_print_config();
    result.set_deserialize_strict({
        {"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 1}, {"support_threshold_angle", 20},
        {"printable_area", "0x0,200x0,200x200,0x200"}, {"printable_height", 100},
        {"nozzle_diameter", "0.2"}, {"min_layer_height", "0.02"}, {"max_layer_height", "0.16"},
        {"layer_height", layer_height},
        {"initial_layer_print_height", first_layer_height},
        {"line_width", line_width}, {"initial_layer_line_width", line_width},
        {"outer_wall_line_width", line_width}, {"inner_wall_line_width", line_width},
        {"support_line_width", line_width}, {"wall_generator", "classic"},
        {"support_base_pattern", base}, {"support_base_pattern_spacing", 0.25},
        {"support_interface_pattern", "rectilinear"}, {"support_interface_spacing", 0.},
        {"support_interface_top_layers", 2}, {"support_interface_bottom_layers", 0},
        {"support_top_z_distance", top_gap}, {"support_bottom_z_distance", 0.},
        {"support_object_xy_distance", 0.35}, {"support_object_first_layer_gap", 0.17},
        {"support_expansion", 0.}, {"support_ironing", 0}, {"independent_support_layer_height", 0},
        {"tree_support_branch_diameter_organic", 2.}, {"tree_support_tip_diameter", 1.2},
        {"tree_support_branch_distance_organic", 1.}, {"tree_support_branch_angle_organic", 40},
        {"tree_support_angle_slow", 25}, {"tree_support_branch_diameter_angle", 5},
        {"tree_support_top_rate", 30}, {"tree_support_wall_count", 0},
        {"raft_layers", 0}, {"brim_type", "no_brim"}, {"skirt_loops", 0},
        {"enable_arc_fitting", 0}, {"high_precision_gcode", 1},
    });
    return result;
}

void export_project(Model &model, DynamicPrintConfig &settings, const std::string &name)
{
    const char *directory = std::getenv("ORCA_ORGANIC_TEST_ARTIFACTS");
    if (directory == nullptr) return;
    const boost::filesystem::path root(directory);
    boost::filesystem::create_directories(root);
    ScopedTemporaryDir backup("organic-fixture");
    model.set_backup_path(backup.string());
    PlateData plate;
    plate.plate_index = 0;
    plate.objects_and_instances.emplace_back(0, 0);
    StoreParams params;
    params.path = (root / (name + ".3mf")).string();
    params.model = &model;
    params.config = &settings;
    params.plate_data_list.push_back(&plate);
    params.strategy = SaveStrategy::Silence;
    REQUIRE(store_bbs_3mf(params));
}

struct Bead {
    Point a, b;
    double z, height, width;
    ExtrusionRole role;
};

Polygons footprint(const Polyline &path, const double width)
{
    return offset(path, float(scale_(width / 2.)), jtRound, scale_(geometry_tolerance / 4.), etOpenRound);
}

Polygons footprint(const Bead &bead) { return footprint(Polyline({bead.a, bead.b}), bead.width); }

std::vector<Bead> support_beads(const GCodeProcessorResult &result, bool include_ironing = false)
{
    std::vector<Bead> beads;
    size_t previous_index = 0;
    for (size_t i = 1; i < result.moves.size(); ++i) {
        const auto &move = result.moves[i];
        // Actual-speed preview vertices interpolate width/height across role changes.
        // Retain the original linear G-code segment and its own declared dimensions.
        if (move.internal_only) continue;
        const auto &previous = result.moves[previous_index];
        previous_index = i;
        if (move.type != EMoveType::Extrude) continue;
        if (!is_support(move.extrusion_role) && !(include_ironing && move.extrusion_role == erIroning)) continue;
        REQUIRE(move.width > 0.f);
        REQUIRE(move.height > 0.f);
        REQUIRE_THAT(double(move.position.z()), Catch::Matchers::WithinAbs(double(previous.position.z()), geometry_tolerance));
        const Point a = Point::new_scale(previous.position.x(), previous.position.y());
        const Point b = Point::new_scale(move.position.x(), move.position.y());
        if (a != b)
            beads.push_back({a, b, move.position.z(), move.height, move.width, move.extrusion_role});
    }
    return beads;
}

struct Slice {
    double z;
    double height;
    Polygons material;
};

// The outlines [begin, end) of a layer united half by half: one union of them all takes most of the time of a check,
// while neighbours merged first leave the last union few edges.
Polygons united(const std::vector<Polygons> &outlines, const size_t begin, const size_t end)
{
    Polygons material;
    if (end - begin <= 16) {
        for (size_t i = begin; i < end; ++ i)
            append(material, outlines[i]);
    } else {
        const size_t middle = (begin + end) / 2;
        material = united(outlines, begin, middle);
        append(material, united(outlines, middle, end));
    }
    return union_(material);
}

// The material of the beads of a layer. The segments that go on from one another at one width are grown together: a
// loop of the trees inside a body has thousands of short ones, whose round ends overlap.
Polygons material_of(const std::vector<const Bead *> &beads)
{
    std::vector<std::pair<Polyline, double>> paths;
    for (const Bead *bead : beads) {
        if (paths.empty() || paths.back().second != bead->width || paths.back().first.last_point() != bead->a)
            paths.emplace_back(Polyline({bead->a}), bead->width);
        paths.back().first.points.push_back(bead->b);
    }
    std::vector<Polygons> outlines;
    for (const auto &[path, width] : paths)
        outlines.push_back(footprint(path, width));
    return united(outlines, 0, outlines.size());
}

std::vector<Slice> slices(const std::vector<Bead> &beads)
{
    std::map<long long, std::vector<const Bead *>> grouped;
    for (const Bead &bead : beads)
        grouped[std::llround(bead.z / geometry_tolerance)].push_back(&bead);
    std::vector<const std::vector<const Bead *> *> layers;
    for (const auto &entry : grouped)
        layers.push_back(&entry.second);
    // The last bead of a layer in the order of printing tells its height.
    std::vector<Slice> result(layers.size());
    tbb::parallel_for(size_t(0), layers.size(), [&layers, &result](const size_t i) {
        const Bead &last = *layers[i]->back();
        result[i] = {last.z, last.height, material_of(*layers[i])};
    });
    return result;
}

Polygons at_z(const std::vector<Bead> &beads, double z)
{
    std::vector<const Bead *> layer;
    for (const Bead &bead : beads)
        if (std::abs(bead.z - z) <= geometry_tolerance)
            layer.push_back(&bead);
    return material_of(layer);
}

Polygons outer_envelope(const Polygons &material)
{
    Polygons outlines;
    for (const ExPolygon &part : union_ex(material)) outlines.push_back(part.contour);
    return union_(outlines);
}

bool exterior_step_is_bounded(const Polygons &current, const Polygons &previous, double reach)
{
    // Removing an absorbed interior wall and adding a configured inner wall are
    // permitted here. Separate material tests constrain the contents of the core.
    return diff(current, offset(outer_envelope(previous), scale_(reach))).empty() &&
           diff(previous, offset(outer_envelope(current), scale_(reach))).empty();
}

// No assumption about a permitted long bridge is needed to reject an entire XY component
// with no contact below. A partly unsupported bead is left to floating_support_islands().
size_t unanchored_components(const Polygons &current, const Polygons &below)
{
    NearPolygons lower_with_rounding;
    lower_with_rounding.append(offset(below, scale_(geometry_tolerance), jtRound, scale_(geometry_tolerance / 4.)));
    size_t failures = 0;
    for (const ExPolygon &component : union_ex(current))
        if (! lower_with_rounding.touch(to_polygons(component)))
            ++failures;
    return failures;
}

double longest_unsupported_run(const Bead &bead, const Polygons &below)
{
    // A centreline is laterally anchored wherever its own round cross-section touches below.
    const Polygons reachable = offset(below, scale_(bead.width / 2. + geometry_tolerance),
                                      jtRound, scale_(geometry_tolerance / 4.));
    double longest = 0.;
    for (const Polyline &part : diff_pl(Polyline({bead.a, bead.b}), reachable))
        longest = std::max(longest, unscaled<double>(part.length()));
    return longest;
}

double contact_top_z(const PrintObject &object, const Contact &contact)
{
    const Point local = Point::new_scale(contact.x, contact.y) - object.center_offset();
    for (const Layer *layer : object.layers()) {
        // A separate model plinth may occupy the same XY below this requested pad.
        if (layer->print_z - layer->height < contact.bottom_z - layer_height / 2. - geometry_tolerance)
            continue;
        for (const ExPolygon &part : layer->lslices)
            if (part.contains(local)) {
                const double bottom = layer->print_z - layer->height;
                REQUIRE_THAT(bottom, Catch::Matchers::WithinAbs(contact.bottom_z, layer_height / 2. + geometry_tolerance));
                return bottom - top_gap;
            }
    }
    FAIL("The input contact patch is absent from the sliced model");
    return 0.;
}

std::vector<Bead> process(const Fixture &input, const char *base, Print &print,
                          const DynamicPrintConfig *overrides = nullptr,
                          const std::function<void(Model &)> &customize = {},
                          GCodeProcessorResult *processed = nullptr)
{
    const std::string previous_resources = resources_dir();
    const ScopeGuard restore_resources([&] { set_resources_dir(previous_resources); });
    const auto resources = boost::filesystem::path(TEST_DATA_DIR).parent_path().parent_path() / "resources";
    REQUIRE(boost::filesystem::exists(resources / "info/nozzle_info.json"));
    set_resources_dir(resources.string());
    Model model;
    DynamicPrintConfig settings = config(base);
    if (overrides != nullptr) settings.apply(*overrides);
    init_print(std::vector<TriangleMesh>{input.mesh()}, print, model, settings, nullptr, false);
    model.objects.front()->name = "organic_" + input.name;
    if (customize) {
        customize(model);
        print.apply(model, settings);
    }
    export_project(model, settings, input.name + "-" + base);
    GCodeProcessorResult output;
    const std::string text = gcode(print, &output);
    GCodeReader reader;
    bool has_g2 = false, has_g3 = false;
    reader.parse_buffer(text, [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
        // Arc fitting is off in these fixtures. Reject arcs rather than measure a chord.
        has_g2 |= line.cmd_is("G2") || line.cmd_is("G02");
        has_g3 |= line.cmd_is("G3") || line.cmd_is("G03");
    });
    REQUIRE_FALSE(has_g2);
    REQUIRE_FALSE(has_g3);
    const auto beads = support_beads(output);
    if (const char *directory = std::getenv("ORCA_ORGANIC_TEST_ARTIFACTS")) {
        const boost::filesystem::path root(directory);
        std::ofstream((root / (input.name + "-" + base + ".gcode")).string()) << text;
        std::ofstream dump((root / (input.name + "-" + base + "-beads.csv")).string());
        dump << std::setprecision(12);
        dump << "z,height,width,role,ax,ay,bx,by\n";
        for (const Bead &bead : beads)
            dump << bead.z << ',' << bead.height << ',' << bead.width << ',' << int(bead.role) << ','
                 << unscaled<double>(bead.a.x()) << ',' << unscaled<double>(bead.a.y()) << ','
                 << unscaled<double>(bead.b.x()) << ',' << unscaled<double>(bead.b.y()) << '\n';
        std::ofstream contacts((root / (input.name + "-" + base + "-contacts.csv")).string());
        contacts << std::setprecision(12) << "x,y,width,depth,contact_z\n";
        for (const Contact &contact : input.contacts)
            contacts << contact.x << ',' << contact.y << ',' << contact.width << ',' << contact.depth << ','
                     << contact_top_z(*print.objects().front(), contact) << '\n';
        std::ofstream iron((root / (input.name + "-" + base + "-ironing.csv")).string());
        iron << std::setprecision(12) << "z,height,width,role,ax,ay,bx,by\n";
        for (const Bead &bead : support_beads(output, true))
            if (bead.role == erIroning)
                iron << bead.z << ',' << bead.height << ',' << bead.width << ',' << int(bead.role) << ','
                     << unscaled<double>(bead.a.x()) << ',' << unscaled<double>(bead.a.y()) << ','
                     << unscaled<double>(bead.b.x()) << ',' << unscaled<double>(bead.b.y()) << '\n';
    }
    if (processed != nullptr) *processed = std::move(output);
    return beads;
}

} // namespace organic_tdd

TEST_CASE("Organic support toolpaths do not depend on the thread count", "[TreeSupport][Organic][Regression]")
{
    // A plate 20 mm square, 8 mm above the bed, on a column 4 mm square standing on a plate 14 mm square 2 mm tall. One
    // thread slices it alone, so it is no larger than it has to be: beside the column the branches start too low to
    // lean out to the bed and land on the lower plate, along the rim of the upper one they stand on the bed, and there
    // are enough of them for the threads to share. In the middle of the bed: the arranging helpers centre a model on
    // the origin, mostly off the bed, which the support is clipped to.
    const double lower_height = 2.;
    TriangleMesh mesh   = make_cube(14, 14, lower_height);
    TriangleMesh column = make_cube(4, 4, 7.5);
    TriangleMesh upper  = make_cube(20, 20, 1);
    // Each part overlaps the one below rather than resting on it; a coplanar join slices ambiguously.
    column.translate(5.f, 5.f, 1.f);
    upper.translate(-3.f, -3.f, 8.f);
    mesh.merge(column);
    mesh.merge(upper);
    mesh.translate(93.f, 93.f, 0.f);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "enable_support", 1 }, { "support_type", "tree(auto)" },
        { "support_style", "organic" }, { "support_on_build_plate_only", 0 }, { "support_threshold_angle", 30 },
        { "raft_layers", 0 }, { "layer_height", 0.2 } });
    name_tbb_thread_pool_threads_set_locale();
    const auto sliced = [&mesh, &config](Print &print, const size_t threads) {
        const tbb::global_control limit(tbb::global_control::max_allowed_parallelism, threads);
        Model model;
        init_print(std::vector<TriangleMesh>{ mesh }, print, model, config, nullptr, false);
        print.process();
    };
    Print one, four;
    sliced(one, 1);
    sliced(four, 4);
    // Below the top of the lower plate all support stands on the bed. In the first layers over it, what lies over the
    // plate stands on the plate: a branch on its way to the bed is past its edge there.
    const PrintObject &object = *one.objects().front();
    const ExPolygon   &lower  = object.layers().front()->lslices.front();
    size_t on_bed = 0, on_lower = 0;
    for (const SupportLayer *layer : object.support_layers()) {
        Points points;
        layer->support_fills.collect_points(points);
        if (layer->print_z < lower_height)
            on_bed += points.size();
        else if (layer->print_z < lower_height + 0.7)
            on_lower += std::count_if(points.begin(), points.end(),
                [&lower](const Point &point) { return lower.contains(point); });
    }
    REQUIRE(on_bed > 0);
    REQUIRE(on_lower > 0);
    const Points first = support_points(one), second = support_points(four);
    REQUIRE(first.size() > 1000);
    REQUIRE(second.size() == first.size());
    REQUIRE(first_difference(first, second) == first.size());
}

TEST_CASE("Organic fixture meshes preserve the declared free contact patches", "[TreeSupport][Organic]")
{
    using namespace organic_tdd;
    const std::string name = GENERATE("single", "pair", "unequal", "triangle", "roof");
    const Fixture input = fixture(name);
    TriangleMesh mesh = input.mesh();
    CAPTURE(name);
    double expected_volume = 1.;
    double maximum_x = 41.;
    double minimum_y = 100., maximum_y = 101.;
    for (const Contact &contact : input.contacts) {
        const double pad_volume = contact.width * contact.depth;
        expected_volume += pad_volume;
        minimum_y = std::min(minimum_y, contact.y - contact.depth / 2.);
        maximum_y = std::max(maximum_y, contact.y + contact.depth / 2.);
        maximum_x = std::max(maximum_x, contact.x + contact.width / 2.);
    }
    CHECK_THAT(mesh.volume(), Catch::Matchers::WithinAbs(expected_volume, 0.01));
    const auto box = mesh.bounding_box();
    CHECK_THAT(box.min.x(), Catch::Matchers::WithinAbs(40., geometry_tolerance));
    CHECK_THAT(box.min.y(), Catch::Matchers::WithinAbs(minimum_y, geometry_tolerance));
    CHECK_THAT(box.min.z(), Catch::Matchers::WithinAbs(0., geometry_tolerance));
    CHECK_THAT(box.max.x(), Catch::Matchers::WithinAbs(maximum_x, geometry_tolerance));
    CHECK_THAT(box.max.y(), Catch::Matchers::WithinAbs(maximum_y, geometry_tolerance));
    CHECK_THAT(box.max.z(), Catch::Matchers::WithinAbs(contact_bottom + 1., geometry_tolerance));
    CHECK_FALSE(MeshBoolean::cgal::does_self_intersect(mesh));
    std::map<std::pair<int, int>, size_t> edges;
    for (const auto &face : mesh.its.indices)
        for (int i = 0; i < 3; ++i)
            ++edges[std::minmax(face[i], face[(i + 1) % 3])];
    REQUIRE_FALSE(edges.empty());
    REQUIRE(std::all_of(edges.begin(), edges.end(), [](const auto &entry) { return entry.second == 2; }));
    const auto planes = slice_mesh_ex(mesh.its, {float(contact_bottom - 0.01), float(contact_bottom + 0.01)});
    REQUIRE(planes.size() == 2);
    for (const Contact &contact : input.contacts) {
        const Polygons patch{contact.polygon(0.001)};
        CHECK(intersection(patch, to_polygons(planes[0])).empty());
        CHECK(diff(patch, to_polygons(planes[1])).empty());
    }
}

TEST_CASE("Organic output checks distinguish contact from floating and partially anchored extrusion", "[TreeSupport][Organic]")
{
    using namespace organic_tdd;
    const Bead lower{Point::new_scale(0., 0.), Point::new_scale(2., 0.), 0.1, 0.1, 0.22, erSupportMaterial};
    Bead upper = lower;
    upper.z += 0.04;
    const Polygons below = footprint(lower);
    CHECK(unanchored_components(footprint(upper), below) == 0);
    CHECK_THAT(longest_unsupported_run(upper, below), Catch::Matchers::WithinAbs(0., geometry_tolerance));
    upper.a.y() = upper.b.y() = scale_(2.);
    CHECK(unanchored_components(footprint(upper), below) == 1);
    CHECK_THAT(longest_unsupported_run(upper, below), Catch::Matchers::WithinAbs(2., geometry_tolerance));
    upper = lower;
    upper.b.x() = scale_(8.);
    CHECK(unanchored_components(footprint(upper), below) == 0);
    CHECK(longest_unsupported_run(upper, below) > 5.);
}

TEST_CASE("Organic output decoding preserves bead dimensions and coordinate resets", "[TreeSupport][Organic]")
{
    using namespace organic_tdd;
    FullPrintConfig settings;
    settings.initial_layer_print_height.value = first_layer_height;
    GCodeProcessor processor;
    processor.set_machine(Machine::from_bambu_flag(true));
    processor.apply_config(settings);
    processor.initialize("organic-control.gcode");
    processor.initialize_result_moves();
    processor.process_buffer(
        "G21\nG90\nM83\n"
        "; CHANGE_LAYER\n; LAYER_HEIGHT: 0.1\n"
        "G1 X1 Y1 Z0.1 F1200\n"
        "; FEATURE: Support\n; LINE_WIDTH: 0.22\n"
        "G1 X3 Y1 E0.1\n"
        "M82\nG92 E0\nG1 X5 Y1 E0.1\n"
        "; FEATURE: Support interface\n; LINE_WIDTH: 0.3\n"
        "G1 X7 Y1 E0.2\n"
        "M83\nG92 X0\nG1 X2 Y1 E0.1\n");
    const auto beads = support_beads(processor.get_result());
    REQUIRE_FALSE(beads.empty());
    double cursor = 1.;
    for (size_t i = 0; i < beads.size(); ++i) {
        const double a = unscaled<double>(beads[i].a.x()), b = unscaled<double>(beads[i].b.x());
        CAPTURE(i, a, b);
        CHECK_THAT(a, Catch::Matchers::WithinAbs(cursor, geometry_tolerance));
        CHECK(b > a);
        CHECK(b <= 9. + geometry_tolerance);
        CHECK_THAT(unscaled<double>(beads[i].a.y()), Catch::Matchers::WithinAbs(1., geometry_tolerance));
        CHECK_THAT(unscaled<double>(beads[i].b.y()), Catch::Matchers::WithinAbs(1., geometry_tolerance));
        CHECK_THAT(beads[i].height, Catch::Matchers::WithinAbs(first_layer_height, geometry_tolerance));
        CHECK_THAT(beads[i].width, Catch::Matchers::WithinAbs((a + b) / 2. < 5. ? 0.22 : 0.3, geometry_tolerance));
        cursor = b;
    }
    CHECK_THAT(cursor, Catch::Matchers::WithinAbs(9., geometry_tolerance));
    CHECK(beads.front().role == erSupportMaterial);
    CHECK(beads.back().role == erSupportMaterialInterface);
}

namespace organic_tdd {

void check_contacts(const Fixture &input, const std::vector<Bead> &beads, const Print &print)
{
    for (const Contact &contact : input.contacts) {
        // Account for the model's slicing-plane quantization independently of support tips.
        const double contact_z = contact_top_z(*print.objects().front(), contact);
        CAPTURE(contact.x, contact.y, contact_z);
        const Polygons material = at_z(beads, contact_z);
        CHECK_FALSE(material.empty());
        if (material.empty()) continue;
        // Targets are declared from the input square, one bead width inside its boundary.
        // Four corners and centre distinguish a retained point from a collapsed contact area.
        const double hx = contact.width / 2. - line_width;
        const double hy = contact.depth / 2. - line_width;
        const auto components =
            union_ex(offset(material, scale_(geometry_tolerance), jtRound, scale_(geometry_tolerance / 4.)));
        for (const Vec2d delta : {Vec2d(0., 0.), Vec2d(-hx, -hy), Vec2d(hx, -hy), Vec2d(hx, hy), Vec2d(-hx, hy)}) {
            const Point target = Point::new_scale(contact.x + delta.x(), contact.y + delta.y());
            CAPTURE(delta.x(), delta.y());
            CHECK(std::any_of(components.begin(), components.end(), [&](const ExPolygon &part) { return part.contains(target); }));
        }
    }
}

void check_anchoring(const std::vector<Slice> &layers)
{
    REQUIRE(layers.size() > 2);
    REQUIRE_THAT(layers.front().z, Catch::Matchers::WithinAbs(first_layer_height, geometry_tolerance));
    std::vector<size_t> counts(layers.size(), 0);
    tbb::parallel_for(size_t(1), layers.size(), [&layers, &counts](const size_t i) {
        counts[i] = unanchored_components(layers[i].material, layers[i - 1].material);
    });
    size_t isolated = 0;
    for (size_t i = 1; i < layers.size(); ++i) {
        REQUIRE(layers[i].z - layers[i].height <= layers[i - 1].z + geometry_tolerance);
        const size_t count = counts[i];
        if (count != 0) {
            CAPTURE(layers[i].z, count);
            CHECK(count == 0);
        }
        isolated += count;
    }
    CHECK(isolated == 0);
}

// Both loads rest on one body near the bed.
void check_common_base(const std::vector<Slice> &layers)
{
    size_t checked = 0;
    for (const Slice &layer : layers) {
        if (layer.z < 1. || layer.z > 1.5) continue;
        // Fill only for counting external bodies: infill inside an existing shell must not
        // count as another stem. The material and anchoring checks keep the actual holes.
        Polygons outlines;
        for (const ExPolygon &part : union_ex(layer.material))
            outlines.push_back(part.contour);
        const size_t bodies = union_ex(outlines).size();
        CAPTURE(layer.z, bodies);
        CHECK(bodies == 1);
        ++checked;
    }
    CHECK(checked > 0);
}

// Defined below, with what it measures.
void check_paths(const PrintObject &object, const GCodeProcessorResult &output);

} // namespace organic_tdd

TEST_CASE("Organic trees retain free contacts and connected branching", "[TreeSupport][Organic][Paths][Regression]")
{
    using namespace organic_tdd;
    const std::string name = GENERATE("single", "pair", "unequal", "triangle", "roof");
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    CAPTURE(name, base);
    const Fixture input = fixture(name);
    Print print;
    // All coupled invariants inspect this same tree. No shared state or cross-test cache.
    GCodeProcessorResult output;
    const auto beads = process(input, base, print, nullptr, {}, &output);
    REQUIRE_FALSE(beads.empty());
    const double expected_top = contact_top_z(*print.objects().front(), input.contacts.front());
    const double actual_top = std::max_element(beads.begin(), beads.end(), [](const Bead &a, const Bead &b) { return a.z < b.z; })->z;
    CHECK_THAT(actual_top, Catch::Matchers::WithinAbs(expected_top, geometry_tolerance));
    check_contacts(input, beads, print);
    const auto layers = slices(beads);
    check_anchoring(layers);
    if (std::string_view(base) == "default")
        CHECK(floating_support_islands(*print.objects().front(), 0.).empty());
    if (name == "pair" || name == "unequal")
        check_common_base(layers);
    check_paths(*print.objects().front(), output);
}

namespace organic_tdd {

TriangleMesh annular_pad()
{
    indexed_triangle_set mesh;
    constexpr int sides = 128;
    for (int i = 0; i < sides; ++i) {
        const double angle = 2. * PI * i / sides;
        for (double z : {contact_bottom, contact_bottom + 1.})
            for (double r : {4., 2.5})
                mesh.vertices.emplace_back(float(50. + r * std::cos(angle)), float(100. + r * std::sin(angle)), float(z));
    }
    auto quad = [&](int a, int b, int c, int d) {
        mesh.indices.emplace_back(a, b, c);
        mesh.indices.emplace_back(a, c, d);
    };
    for (int i = 0; i < sides; ++i) {
        const int a = 4 * i, b = 4 * ((i + 1) % sides);
        quad(a, b, b + 2, a + 2);
        quad(b + 1, a + 1, a + 3, b + 3);
        quad(b, a, a + 1, b + 1);
        quad(a + 2, b + 2, b + 3, a + 3);
    }
    return TriangleMesh(std::move(mesh));
}

Fixture extended_fixture(const std::string &name)
{
    if (name == "dense") {
        Fixture result{name, {}};
        for (int x = -1; x <= 1; ++x)
            for (int y = -1; y <= 1; ++y)
                result.contacts.push_back({50. + 1.6 * x, 100. + 1.6 * y, 1.2, 1.2, 10.});
        return result;
    }
    if (name == "ring") {
        Fixture result{name, {{50., 100., 1., 1.}}, {annular_pad()}};
        for (int i = 0; i < 8; ++i) {
            const double a = 2. * PI * i / 8;
            result.contacts.push_back({50. + 3.25 * std::cos(a), 100. + 3.25 * std::sin(a), 0.5, 0.5, contact_bottom, false});
        }
        return result;
    }
    Fixture result = fixture("unequal");
    result.name = name;
    if (name == "obstacle") {
        TriangleMesh wall = make_cube(5., 0.6, 4.);
        wall.translate(47.5f, 99.7f, 0.f);
        result.extra_solids.push_back(std::move(wall));
    } else {
        REQUIRE(name == "model-root");
        // Both loads are too far from an edge to reach the bed below this plinth
        // within the available drop and configured angle. Exercise actual model roots.
        TriangleMesh plinth = make_cube(12., 12., 2.);
        plinth.translate(44.f, 94.f, 0.f);
        result.extra_solids.push_back(std::move(plinth));
    }
    return result;
}

std::vector<Bead> path_beads(const PrintObject &object)
{
    std::vector<Bead> result;
    for (const SupportLayer *layer : object.support_layers())
        for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
            for (size_t i = 1; i < path.polyline.points.size(); ++i)
                if (path.polyline.points[i - 1] != path.polyline.points[i])
                    result.push_back({path.polyline.points[i - 1].to_point(), path.polyline.points[i].to_point(), layer->print_z,
                                      path.height, path.width, path.role()});
        });
    return result;
}

// Interface centre lines running inside the bead of another interface path of the same layer for
// at least two bead widths: the nozzle runs again along interface it has already printed. Crossing a
// bead at more than 30 degrees is shorter.
double repeated_interface_length(const PrintObject &object)
{
    double length = 0.;
    for (const SupportLayer *layer : object.support_layers()) {
        Polygons earlier;
        for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
            if (path.role() != erSupportMaterialInterface)
                return;
            const Polyline axis  = path.as_polyline();
            const double   width = scale_(path.width);
            for (const Polyline &repeated : intersection_pl(Polylines{axis}, earlier))
                if (repeated.length() >= 2. * width)
                    length += unscaled<double>(repeated.length());
            polygons_append(earlier, offset(axis, float(0.5 * width), jtRound, scale_(geometry_tolerance / 4.), etOpenRound));
        });
    }
    return length;
}

void write_beads(const std::string &name, const std::vector<Bead> &beads)
{
    if (const char *directory = std::getenv("ORCA_ORGANIC_TEST_ARTIFACTS")) {
        boost::filesystem::create_directories(directory);
        std::ofstream file((boost::filesystem::path(directory) / (name + ".csv")).string());
        file << std::setprecision(12) << "z,height,width,role,ax,ay,bx,by\n";
        for (const Bead &b : beads)
            file << b.z << ',' << b.height << ',' << b.width << ',' << int(b.role) << ','
                 << unscaled<double>(b.a.x()) << ',' << unscaled<double>(b.a.y()) << ','
                 << unscaled<double>(b.b.x()) << ',' << unscaled<double>(b.b.y()) << '\n';
    }
}

// Whether the model prints anything of an island of a layer: classic walls leave out one narrower than they are, such
// as the first slices of a sharp edge, and the support may take its place.
bool prints_island(const Layer &layer, const ExPolygon &island)
{
    if (! offset_ex(island, -scale_(.5)).empty())
        return true;
    Polylines paths;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntityCollection *entities : {&region->perimeters, &region->thin_fills, &region->fills})
            entities->collect_polylines(paths);
    return std::any_of(paths.begin(), paths.end(), [&island](const Polyline &path) {
        return ! intersection_pl(path, island).empty();
    });
}

// The slices the model prints define the forbidden solid and permitted model anchors independently
// of the support generator. Instance shifts put them in the G-code coordinate frame.
Polygons model_at(const PrintObject &object, double z)
{
    Polygons result;
    for (const Layer *layer : object.layers())
        if (z > layer->print_z - layer->height + geometry_tolerance && z < layer->print_z - geometry_tolerance)
            for (const PrintInstance &instance : object.instances()) {
                Polygons parts;
                for (const ExPolygon &island : layer->lslices)
                    if (prints_island(*layer, island))
                        append(parts, to_polygons(island));
                for (Polygon &part : parts) part.translate(instance.shift);
                append(result, std::move(parts));
            }
    return union_(result);
}

bool avoids_model_solid(const PrintObject &object, const Slice &layer)
{
    // Mid-height avoids treating a permitted contact at a shared Z boundary as solid overlap.
    const Polygons solid = model_at(object, layer.z - layer.height / 2.);
    return intersection(layer.material, offset(solid, -scale_(geometry_tolerance))).empty();
}

void check_model_clearance(const PrintObject &object, const std::vector<Slice> &layers, double bottom_gap, bool model_roots)
{
    size_t starts_on_model = 0;
    for (size_t i = 0; i < layers.size(); ++i) {
        const Slice &layer = layers[i];
        CAPTURE(layer.z);
        CHECK(avoids_model_solid(object, layer));
        if (i == 0 && layer.z - layer.height <= geometry_tolerance) continue;
        Polygons anchors;
        if (i > 0 && layer.z - layer.height <= layers[i - 1].z + geometry_tolerance)
            anchors = layers[i - 1].material;
        size_t count = unanchored_components(layer.material, anchors);
        if (model_roots && count > 0) {
            const size_t before = count;
            append(anchors, model_at(object, layer.z - layer.height - bottom_gap - layer_height / 2.));
            count = unanchored_components(layer.material, anchors);
            if (before > count) starts_on_model += before - count;
        }
        CAPTURE(count);
        CHECK(count == 0);
    }
    if (model_roots) CHECK(starts_on_model > 0);
}

// No support stands over the model closer than the bottom gap: none over the model on a layer within the gap below.
void check_bottom_gap(const PrintObject &object, const std::vector<Slice> &layers, double bottom_gap)
{
    for (const Slice &layer : layers)
        for (double below = layer.z - layer.height - layer_height / 2.; below > layer.z - layer.height - bottom_gap; below -= layer_height) {
            CAPTURE(layer.z, below);
            CHECK(intersection(layer.material, offset(model_at(object, below), -scale_(geometry_tolerance))).empty());
        }
}

struct CylinderExtras {
    // A ring around a hole of this radius, with the load over the middle of the hole.
    double hole = 0.;
    // A contact on all of the ring on this layer.
    int ring_contact = -1;
    // A contact under the left half of the load two layers below it.
    bool side_contact = false;
    // Standing on the bed rather than 1 mm over it.
    bool on_bed = false;
    // A contact of this shape at layer 25 in place of the load, and the trunk ending there.
    Polygons contact;
    DynamicPrintConfig overrides;
};

// A trunk 8 mm across with a load at layer 25.
std::vector<Bead> cylinder_paths(const char *base, bool redundant_contours, bool local_roof,
                               const char *interface_pattern = "rectilinear", bool edge_load = false,
                               const CylinderExtras &extras = {})
{
    DynamicPrintConfig settings = config(base);
    settings.set_deserialize_strict({{"tree_support_wall_count", 1}, {"support_interface_pattern", interface_pattern},
                                      {"support_interface_loop_pattern", 0}, {"support_angle", 0}});
    settings.apply(extras.overrides);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters parameters(object);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops, bottoms, interfaces, base_interfaces;
    const Polygon body = make_circle_num_segments(scale_(4.), 512);
    Polygon       inside = make_circle_num_segments(scale_(extras.hole), 256);
    inside.reverse();
    for (int i = 0; i < (extras.contact.empty() ? 50 : 26); ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.print_z = (extras.on_bed ? first_layer_height : 1.) + i * layer_height;
        layer.height = extras.on_bed && i == 0 ? first_layer_height : layer_height;
        layer.bottom_z = layer.print_z - layer.height;
        layer.polygons.push_back(body);
        if (extras.hole > 0.)
            layer.polygons.push_back(inside);
        if (redundant_contours)
            for (double x : {-1., 0., 1.}) {
                Polygon limb = make_circle_num_segments(scale_(1.5), 128);
                limb.translate(Point::new_scale(x, 0.));
                layer.polygons.push_back(std::move(limb));
            }
        bases.push_back(&layer);
    }
    if (local_roof) {
        SupportGeneratorLayer &roof = storage.allocate(SupporLayerType::TopContact);
        roof.print_z = bases[25]->print_z;
        roof.height = layer_height;
        roof.bottom_z = roof.print_z - roof.height;
        roof.polygons = extras.contact;
        if (roof.polygons.empty()) {
            Polygon load = make_circle_num_segments(scale_(0.45), 128);
            load.translate(Point::new_scale(extras.hole > 0. ? 0. : edge_load ? 3.9 : 2.6, 0.));
            roof.polygons.push_back(std::move(load));
        }
        tops.push_back(&roof);
        auto contact = [&](int layer_idx, Polygons polygons) {
            SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::TopContact);
            layer.print_z  = bases[layer_idx]->print_z;
            layer.height   = layer_height;
            layer.bottom_z = layer.print_z - layer.height;
            layer.polygons = std::move(polygons);
            tops.push_back(&layer);
        };
        if (extras.ring_contact >= 0)
            contact(extras.ring_contact, { body, inside });
        if (extras.side_contact)
            contact(23, { Polygon({ Point::new_scale(-1.6, -1.6), Point::new_scale(0., -1.6), Point::new_scale(0., 1.6),
                                    Point::new_scale(-1.6, 1.6) }) });
        std::sort(tops.begin(), tops.end(), [](const SupportGeneratorLayer *l, const SupportGeneratorLayer *r) { return l->print_z < r->print_z; });
        std::tie(interfaces, base_interfaces) = generate_interface_layers(object.config(), parameters, bottoms, tops,
                                                                          interfaces, base_interfaces, bases, storage);
        if (std::string(base) == "default") {
            // As generate_support_areas() does for a hollow base: the bodies and roofs by layer, up to the layer above.
            SupportGeneratorLayersPtr bodies(bases.begin(), bases.end());
            bodies.push_back(nullptr);
            std::vector<Polygons> roofs(bodies.size()), model(bodies.size());
            for (const SupportGeneratorLayersPtr *layers : {&tops, &interfaces, &base_interfaces})
                for (const SupportGeneratorLayer *layer : *layers)
                    append(roofs[size_t(std::lround((layer->print_z - bases.front()->print_z) / layer_height))], layer->polygons);
            const double reach = 0.5 * unscaled(organic_base_span(object) + parameters.support_material_flow.scaled_width());
            const TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object},
                                                          object.slicing_parameters()};
            TreeSupport3D::organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, tree, scaled<coord_t>(reach),
                                                                   parameters.first_layer_flow.scaled_width(),
                                                                   TreeSupport3D::organic_roof_angles(object, parameters));
        }
    }
    const SupportGeneratorLayersPtr raft;
    generate_support_layers(object, raft, bottoms, tops, bases, interfaces, base_interfaces);
    generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(),
                              raft, bottoms, tops, bases, interfaces, base_interfaces);
    const auto result = path_beads(object);
    write_beads(std::string("cylinder-") + base + (redundant_contours ? "-many" : "-single") +
                    (local_roof ? "-loaded" : "-bare") + (edge_load ? std::string("-edge-") + interface_pattern : "") +
                    (extras.hole > 0. ? "-ring" : "") + (extras.ring_contact >= 0 ? "-ring-contact" : "") +
                    (extras.side_contact ? "-side-contact" : "") + (extras.on_bed ? "-bed" : "") +
                    (extras.overrides.keys().empty() ? "" : "-custom"), result);
    return result;
}

// Prescribed hollow-body sections isolate the feet and raft passes from external branch routing. The model and its
// raft contact lie well outside the body, so neither model material nor a raft interface can hide a missing tree. A
// solid body is to be printed solid, and holds the load with no tree inside.
// The first layer of the body, but for a hole, is a disc of first_radius; first_paths takes the paths it prints.
// An interface_spacing above 0 makes the interfaces sparse, those of a raft too.
std::vector<Bead> check_inner_tree_footing(int raft_count, double first_width, int density, const Vec2d &load_center, bool hole,
    size_t body_layers = 12, bool solid = false, double first_radius = 8., Polylines *first_paths = nullptr,
    double interface_spacing = 0.)
{
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"raft_layers", raft_count}, {"raft_first_layer_expansion", 0.}, {"raft_expansion", 1.},
        {"support_interface_spacing", interface_spacing},
        {"raft_first_layer_density", density}, {"initial_layer_line_width", first_width},
        {"layer_height", .1}, {"initial_layer_print_height", .1}, {"tree_support_wall_count", 1},
        {"tree_support_tip_diameter", hole ? .8 : .22}, {"tree_support_branch_diameter_organic", 1.},
        {"tree_support_trunk_diameter", 0.}, {"tree_support_branch_angle_organic", 0}, {"tree_support_branch_diameter_angle", 0},
        {"support_angle", 0}, {"layer_change_gcode", "G92 E0\n"}, {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    auto disc = [](double radius) { return make_circle_num_segments(scale_(radius), 256); };
    const Polygons body = hole ? diff(Polygons{disc(8.)}, Polygons{disc(5.)}) : Polygons{disc(8.)};
    const Polygons first_body = hole ? body : Polygons{disc(first_radius)};
    Polygon load = disc(hole ? .8 : .2), roi = disc(hole ? 1.25 : .65);
    const Point shift = Point::new_scale(load_center.x(), load_center.y());
    load.translate(shift);
    roi.translate(shift);
    REQUIRE(intersection(offset(to_polygons(object.layers().front()->lslices), scale_(1.)), union_(body, first_body)).empty());
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops;
    const size_t count = tree.raft_layers.size() + body_layers;
    for (size_t i = 0; i < count; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = i == 0 ? first_body : body;
        if (solid)
            layer.solid_polygons = layer.polygons;
        bases.push_back(&layer);
    }
    auto indexed = bases;
    indexed.push_back(nullptr);
    std::vector<Polygons> roofs(indexed.size()), masks(indexed.size());
    auto &roof = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, count);
    roof.polygons = {load};
    tops.push_back(&roof);
    roofs.back() = roof.polygons;
    if (raft_count > 0) {
        size_t contact = tree.raft_layers.size() - 1;
        while (contact > 0 && tree.raft_layers[contact] > sp.raft_contact_top_z + EPSILON)
            -- contact;
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, contact);
        layer.polygons = offset(to_polygons(object.layers().front()->lslices), scale_(1.));
        tops.insert(tops.begin(), &layer);
        roofs[contact] = layer.polygons;
    }
    TreeSupport3D::organic_grow_trees_inside_hollow_bodies(indexed, roofs, masks, tree, scale_(.235), params.first_layer_flow.scaled_width(),
                                                           TreeSupport3D::organic_roof_angles(object, params));
    const SupportGeneratorLayersPtr none;
    auto raft = generate_raft_base(object, params, sp, tops, none, none, bases, storage);
    trim_support_layers_by_exclusion_volumes(object, raft, none, tops, bases, none, none);
    generate_support_layers(object, raft, none, tops, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, raft, none, tops, bases, none, none);
    const auto layers = slices(path_beads(object));
    REQUIRE(layers.size() == count + 1);
    for (size_t i = 0; i < layers.size(); ++ i) {
        CAPTURE(i, layers[i].z);
        const Polygons material = intersection(layers[i].material, Polygons{roi});
        REQUIRE_FALSE(material.empty());
        if (i > 0)
            CHECK(unanchored_components(material, layers[i - 1].material) == 0);
    }
    CHECK(floating_support_islands(object, 0.).empty());
    CHECK(remove_floating_support_crumbs(object, scaled<double>(1.) * params.support_material_flow.scaled_width()) == 0);
    const auto remaining_beads = path_beads(object);
    const auto remaining = slices(remaining_beads);
    REQUIRE(remaining.size() == count + 1);
    CHECK_FALSE(intersection(remaining.back().material, Polygons{load}).empty());
    if (first_paths != nullptr)
        for_each_extrusion_path(object.support_layers().front()->support_fills,
            [first_paths](const ExtrusionPath &path) { first_paths->push_back(path.as_polyline()); });
    return remaining_beads;
}

double bead_length(const std::vector<Bead> &beads, double z)
{
    double length = 0.;
    for (const Bead &b : beads)
        if (std::abs(b.z - z) < geometry_tolerance)
            length += unscaled<double>((b.b - b.a).cast<double>().norm());
    return length;
}

double cylinder_length_bound(const char *base)
{
    const Flow flow(float(line_width), float(layer_height), 0.2f);
    const double wall = 2. * PI * 4. + 12. * flow.spacing();
    return std::string(base) == "rectilinear" ? wall + 8. * (std::ceil(8. / (flow.spacing() + 0.25)) + 1.) : wall;
}

Polygons cylinder_forbidden_core(double z)
{
    Polygons core{make_circle_num_segments(scale_(4. - 2.5 * line_width), 256)};
    const double roof_z = 1. + 25 * layer_height;
    if (z <= roof_z + geometry_tolerance) {
        // A physical contact includes one dense pitch of regularization and the
        // same skin/seam allowance used for the nominal wall. The load cone is
        // not a zero-width centreline constraint on finite-width extrusions.
        const Flow flow(float(line_width), float(layer_height), 0.2f);
        const double bead_allowance = flow.spacing() + 2.5 * line_width;
        Polygon permitted = make_circle_num_segments(scale_(0.45 + bead_allowance + std::max(0., roof_z - z)), 256);
        permitted.translate(Point::new_scale(2.6, 0.));
        core = diff(core, Polygons{permitted});
    }
    return core;
}

bool cylinder_wall_is_closed(const Polygons &material, double tolerance = geometry_tolerance)
{
    const Polyline target = make_circle_num_segments(scale_(4. - line_width / 2.), 512).split_at_first_point();
    return diff_pl(target, offset(material, scale_(tolerance), jtRound, scale_(geometry_tolerance / 4.))).empty();
}

// Material printed without support below it, measured on the emitted beads.
struct FloatingMetrics {
    size_t unanchored_components = 0;
    // Axis length of beads that do not touch the layer below at all.
    double detached_length = 0.;
    // Axis length outside the material below: the bead overhangs by more than half its width.
    double overhanging_length = 0.;
    double longest_detached_run = 0.;
    // The same two lengths restricted to interface beads.
    double detached_interface_length = 0.;
    double overhanging_interface_length = 0.;
    double volume = 0.;
};

FloatingMetrics floating_metrics(const std::vector<Bead> &beads)
{
    std::map<long long, std::vector<const Bead *>> grouped;
    for (const Bead &bead : beads)
        grouped[std::llround(bead.z / geometry_tolerance)].push_back(&bead);
    FloatingMetrics metrics;
    Polygons below;
    double below_z = 0.;
    for (const auto &entry : grouped) {
        Polygons material = material_of(entry.second);
        // Keyed by bead width and whether the bead is an interface.
        std::map<std::pair<double, bool>, Polylines> axes_by_width;
        for (const Bead *bead : entry.second) {
            axes_by_width[{bead->width, bead->role == erSupportMaterialInterface}].push_back(Polyline({bead->a, bead->b}));
            metrics.volume += unscaled<double>((bead->b - bead->a).cast<double>().norm()) * bead->width * bead->height;
        }
        const Bead &last = *entry.second.back();
        // Only a directly adjacent layer can carry this one; the first layer rests on the bed.
        if (!below.empty() && last.z - last.height <= below_z + geometry_tolerance) {
            metrics.unanchored_components += unanchored_components(material, below);
            const Polygons under_axis = offset(below, scale_(geometry_tolerance), jtRound, scale_(geometry_tolerance / 4.));
            for (const auto &[key, axes] : axes_by_width) {
                const auto [width, interface_bead] = key;
                const Polygons touching = offset(below, scale_(width / 2. + geometry_tolerance), jtRound,
                                                 scale_(geometry_tolerance / 4.));
                for (const Polyline &part : diff_pl(axes, touching)) {
                    const double length = unscaled<double>(part.length());
                    metrics.detached_length += length;
                    if (interface_bead) metrics.detached_interface_length += length;
                    metrics.longest_detached_run = std::max(metrics.longest_detached_run, length);
                }
                for (const Polyline &part : diff_pl(axes, under_axis)) {
                    const double length = unscaled<double>(part.length());
                    metrics.overhanging_length += length;
                    if (interface_bead) metrics.overhanging_interface_length += length;
                }
            }
        }
        below = std::move(material);
        below_z = last.z;
    }
    return metrics;
}

// How the preview shows support: separate extrusion runs and the travel between them.
struct PathMetrics {
    size_t paths = 0;
    size_t paths_below_1mm = 0;
    size_t paths_below_2mm = 0;
    size_t max_paths_per_layer = 0;
    // Runs that start with an interface extrusion.
    size_t interface_paths = 0;
    size_t interface_paths_below_1mm = 0;
    // Travels and retractions between two support runs of the same layer.
    size_t travels = 0;
    size_t retractions = 0;
    double extruded_length = 0.;
    double travel_length = 0.;
    double median_path = 0.;
    double shortest_path = 0.;
};

PathMetrics path_metrics(const GCodeProcessorResult &result)
{
    PathMetrics metrics;
    std::vector<double> lengths;
    std::map<unsigned int, size_t> paths_per_layer;
    unsigned int layer = 0;
    bool in_path = false, after_support = false, interface_path = false;
    double path = 0., pending_travel = 0.;
    size_t pending_retractions = 0;
    auto close_path = [&] {
        if (!in_path) return;
        lengths.push_back(path);
        if (interface_path) {
            ++metrics.interface_paths;
            if (path < 1.) ++metrics.interface_paths_below_1mm;
        }
        ++paths_per_layer[layer];
        in_path = false;
        after_support = true;
        path = 0.;
    };
    size_t previous_index = 0;
    for (size_t i = 1; i < result.moves.size(); ++i) {
        const auto &move = result.moves[i];
        if (move.internal_only) continue;
        const auto &previous = result.moves[previous_index];
        previous_index = i;
        if (move.layer_id != layer) {
            close_path();
            layer = move.layer_id;
            after_support = false;
            pending_travel = 0.;
            pending_retractions = 0;
        }
        const double length = (move.position - previous.position).head<2>().cast<double>().norm();
        switch (move.type) {
        case EMoveType::Extrude:
            if (!is_support(move.extrusion_role)) {
                close_path();
                after_support = false;
            } else {
                if (!in_path) {
                    if (after_support) {
                        ++metrics.travels;
                        metrics.travel_length += pending_travel;
                        metrics.retractions += pending_retractions;
                    }
                    in_path = true;
                    interface_path = move.extrusion_role == erSupportMaterialInterface;
                }
                path += length;
                pending_travel = 0.;
                pending_retractions = 0;
            }
            break;
        case EMoveType::Travel:
            // A move that only changes Z or feed rate does not interrupt the run.
            if (length > geometry_tolerance) {
                close_path();
                pending_travel += length;
            }
            break;
        case EMoveType::Retract:
            close_path();
            ++pending_retractions;
            break;
        case EMoveType::Wipe: close_path(); break;
        default: break;
        }
    }
    close_path();
    metrics.paths = lengths.size();
    for (double length : lengths) {
        metrics.extruded_length += length;
        if (length < 1.) ++metrics.paths_below_1mm;
        if (length < 2.) ++metrics.paths_below_2mm;
    }
    for (const auto &entry : paths_per_layer)
        metrics.max_paths_per_layer = std::max(metrics.max_paths_per_layer, entry.second);
    if (!lengths.empty()) {
        metrics.shortest_path = *std::min_element(lengths.begin(), lengths.end());
        std::nth_element(lengths.begin(), lengths.begin() + lengths.size() / 2, lengths.end());
        metrics.median_path = lengths[lengths.size() / 2];
    }
    return metrics;
}

// Two properties of the paths of a support, checked on slices made for other checks too, as a slice is dear: no
// interface path passes over interface printed on the same layer, and no run is shorter than a quarter bead, a dot
// printed after a travel, often a retraction, of its own.
void check_paths(const PrintObject &object, const GCodeProcessorResult &output)
{
    const double repeated_interface = repeated_interface_length(object);
    CHECK_THAT(repeated_interface, Catch::Matchers::WithinAbs(0., geometry_tolerance));
    // G-code rounds the coordinates to 0.001 mm, which shortens a path by up to 0.001 * √2.
    const double shortest_run = path_metrics(output).shortest_path;
    CHECK(shortest_run >= 0.25 * line_width - std::sqrt(2.) * 0.001);
}

// One CSV row per run, prefixed so that it can be collected from a test log.
void print_metrics(const std::string &name, const std::string &base, const std::string &interface_pattern,
                   double seconds, size_t layers, const FloatingMetrics &floating, const PathMetrics &paths)
{
    std::cout << std::setprecision(6) << "ORGANIC_METRICS," << name << ',' << base << ',' << interface_pattern << ','
              << seconds << ',' << layers << ',' << floating.unanchored_components << ',' << floating.detached_length << ','
              << floating.longest_detached_run << ',' << floating.overhanging_length << ',' << floating.volume << ','
              << paths.paths << ',' << paths.paths_below_1mm << ',' << paths.paths_below_2mm << ','
              << paths.max_paths_per_layer << ',' << paths.median_path << ',' << paths.travels << ','
              << paths.retractions << ',' << paths.travel_length << ',' << paths.extruded_length << ','
              << floating.detached_interface_length << ',' << floating.overhanging_interface_length << ','
              << paths.interface_paths << ',' << paths.interface_paths_below_1mm << std::endl;
}

} // namespace organic_tdd

// min_feature_size is a percentage of the nozzle diameter, as for the Arachne walls.
TEST_CASE("Organic minimum feature size is a share of the nozzle diameter", "[TreeSupport][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    settings.set_deserialize_strict({{"min_feature_size", "25%"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportMeshGroupSettings mesh_settings(object);
    // 25 % of the 0.2 mm nozzle.
    CHECK(std::abs(mesh_settings.min_feature_size - scaled<coord_t>(0.05)) <= 1);
}

// The supports of the objects on a plate are generated concurrently, so the settings of one object
// must not depend on which object was processed before it.
TEST_CASE("Organic tree settings depend only on the object's own top Z gap", "[TreeSupport][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    DynamicPrintConfig zero_gap;
    zero_gap.set_deserialize_strict({{"support_top_z_distance", 0.}});
    Print touching;
    REQUIRE_FALSE(organic_tdd::process(organic_tdd::fixture("single"), "hollow", touching, &zero_gap).empty());

    DynamicPrintConfig settings = organic_tdd::config("hollow");
    settings.set_deserialize_strict({{"support_object_xy_distance", 0.05}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportMeshGroupSettings mesh_settings(object);
    REQUIRE(mesh_settings.support_top_distance > 0);
    const TreeSupportSettings tree_settings(mesh_settings, object.slicing_parameters());
    CHECK(tree_settings.xy_min_distance == std::min(mesh_settings.support_xy_distance, mesh_settings.support_xy_distance_overhang));
    CHECK(tree_settings.xy_distance == mesh_settings.support_xy_distance);
}

TEST_CASE("Organic supports retain contacts under sloped overhangs with small top Z distances", "[TreeSupport][Organic][Regression]")
{
    const double gap = GENERATE(0., .02, .04);
    CAPTURE(gap);
    organic_tdd::Fixture input{"sloped-small-gap", {}};
    const double tilt = std::acos(-1.) / 12.;
    // Every layer overhangs the one below by the same sliver, 0.07 mm of X all along Y: its size in Y only adds area.
    TriangleMesh slope = make_cube(8., 4., 1.);
    slope.rotate_y(tilt);
    // Start the slope above the thick first layer, whose larger step can mask lost contacts.
    slope.translate(50., 100., 2. + 8. * std::sin(tilt));
    input.extra_solids.push_back(std::move(slope));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", .02}, {"outer_wall_line_width", .23},
        {"support_top_z_distance", gap}, {"tree_support_tip_diameter", .8},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_initial_layer_diameter", 3.},
        {"tree_support_trunk_diameter", 2.}, {"support_interface_spacing", .2}});
    Print print;
    const auto beads = organic_tdd::process(input, "hollow", print, &overrides);
    REQUIRE_FALSE(beads.empty());
    CHECK(std::any_of(beads.begin(), beads.end(), [](const organic_tdd::Bead &bead) { return bead.role == erSupportMaterial; }));
    CHECK(std::any_of(beads.begin(), beads.end(), [](const organic_tdd::Bead &bead) {
        const double x = unscaled<double>(bead.a.x()), y = unscaled<double>(bead.a.y());
        return bead.role == erSupportMaterialInterface && x > 50.5 && x < 57.5 && y > 100.5 && y < 103.5;
    }));
}

TEST_CASE("Organic supports retain contacts under a sloped overhang beside another overhang at small top Z distances", "[TreeSupport][Organic][Regression]")
{
    // A slope as steep as that of the test above, and a flat pad elsewhere in the object whose tips the ordinary
    // placement finds: the slope keeps its contacts all the same.
    const double gap = GENERATE(0., .02);
    CAPTURE(gap);
    organic_tdd::Fixture input{"sloped-small-gap-pad", {{20., 100., 2., 2.}}};
    const double tilt = std::acos(-1.) / 12.;
    TriangleMesh slope = make_cube(8., 8., 1.);
    slope.rotate_y(tilt);
    slope.translate(50., 100., 2. + 8. * std::sin(tilt));
    input.extra_solids.push_back(std::move(slope));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", .02}, {"outer_wall_line_width", .23},
        {"support_top_z_distance", gap}, {"tree_support_tip_diameter", .8},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_initial_layer_diameter", 3.},
        {"tree_support_trunk_diameter", 2.}, {"support_interface_spacing", .2}});
    Print print;
    const auto beads = organic_tdd::process(input, "hollow", print, &overrides);
    REQUIRE_FALSE(beads.empty());
    const auto under = [](const organic_tdd::Bead &bead, double x0, double x1, double y0, double y1) {
        const double x = unscaled<double>(bead.a.x()), y = unscaled<double>(bead.a.y());
        return bead.role == erSupportMaterialInterface && x > x0 && x < x1 && y > y0 && y < y1;
    };
    CHECK(std::any_of(beads.begin(), beads.end(), [&](const organic_tdd::Bead &bead) { return under(bead, 18.5, 21.5, 98.5, 101.5); }));
    CHECK(std::any_of(beads.begin(), beads.end(), [&](const organic_tdd::Bead &bead) { return under(bead, 50.5, 57.5, 100.5, 107.5); }));
}

TEST_CASE("Organic supports retain contacts under a sloped overhang beside another overhang on the same layers at small top Z distances", "[TreeSupport][Organic][Regression]")
{
    // A short slope as steep as those of the tests above, and a far shallower one 12 mm from it whose underside spans
    // all the heights of the first. Each layer of the shallow slope overhangs the one below by about 0.67 mm, of which
    // the support threshold angle leaves about 0.62 mm, room for a contact, while the sliver of the steep slope on the
    // same layer has none on its own layer: the steep slope keeps its contacts all the same, up its whole underside.
    const double gap = GENERATE(0., .02);
    CAPTURE(gap);
    organic_tdd::Fixture input{"sloped-small-gap-shallow", {}};
    const double tilt = std::acos(-1.) / 12.;
    // No more than 2 mm of X: a longer slope gets contacts at every 0.5 mm of height, near enough to all of it to hide
    // that the rest of it lost its own.
    TriangleMesh slope = make_cube(2., 4., 1.);
    slope.rotate_y(tilt);
    // Its underside rises from 3.03 mm up at x = 51.93 to 3.55 mm up at x = 50.
    slope.translate(50., 100., 3.03 + 2. * std::sin(tilt));
    input.extra_solids.push_back(std::move(slope));
    const double shallow_tilt = 1.7 * std::acos(-1.) / 180.;
    // 20 mm of X for the heights of the first one at this tilt, and little of Y, along which nothing changes: the area
    // of this slope takes most of the slicing.
    TriangleMesh shallow = make_cube(20., 2., 1.);
    shallow.rotate_y(shallow_tilt);
    // Its underside rises from 3 mm up at x = 38 to 3.59 mm up at x = 18.
    shallow.translate(18., 101., 3. + 20. * std::sin(shallow_tilt));
    input.extra_solids.push_back(std::move(shallow));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", .02}, {"outer_wall_line_width", .23},
        {"support_top_z_distance", gap}, {"tree_support_tip_diameter", .8},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_initial_layer_diameter", 3.},
        {"tree_support_trunk_diameter", 2.}, {"support_interface_spacing", .2}});
    Print print;
    const auto beads = organic_tdd::process(input, "hollow", print, &overrides);
    REQUIRE_FALSE(beads.empty());
    const auto under = [&beads](double x0, double x1, double z0) {
        return std::any_of(beads.begin(), beads.end(), [x0, x1, z0](const organic_tdd::Bead &bead) {
            const double x = unscaled<double>(bead.a.x()), y = unscaled<double>(bead.a.y());
            return bead.role == erSupportMaterialInterface && bead.z > z0 && x > x0 && x < x1 && y > 100.5 && y < 103.5;
        });
    };
    // At the heights of the upper half of the steep slope, its layers overhang by a sliver well within the clearance of
    // a tip, 0.4 mm of its radius and 0.115 mm of XY distance, and those of the shallow slope overhang beyond it.
    const PrintObject &object = *print.get_object(0);
    size_t shared = 0; // of the 9 layers from 3.36 to 3.52 mm up
    for (const Layer *layer : object.layers())
        if (layer->print_z > 3.35 && layer->print_z < 3.53) {
            REQUIRE(layer->lower_layer != nullptr);
            const auto overhangs = [&object, layer](double x0, double x1, double clearance) {
                const ExPolygons parts =
                    diff_ex(layer->lslices, offset_ex(layer->lower_layer->lslices, float(scale_(clearance))));
                return std::any_of(parts.begin(), parts.end(), [&object, x0, x1](const ExPolygon &part) {
                    const double x = unscaled<double>(get_extents(part).center().x() + object.center_offset().x());
                    return x > x0 && x < x1;
                });
            };
            shared += overhangs(17., 39., .52) && overhangs(49., 53., .03) && ! overhangs(49., 53., .3);
        }
    REQUIRE(shared >= 8);
    // The shallow slope has contacts there too: its underside lies above 3.3 mm from x = 18 to x = 27.9.
    REQUIRE(under(18., 28.5, 3.3));
    CHECK(under(20., 36., 0.));
    // Under the upper half of the steep slope, above the contacts of its lowest end, which lie below 3.2 mm.
    CHECK(under(49., 52.5, 3.3));
    for (const organic_tdd::Slice &layer : organic_tdd::slices(beads)) {
        CAPTURE(layer.z);
        CHECK(organic_tdd::avoids_model_solid(*print.get_object(0), layer));
    }
}

TEST_CASE("Organic supports retain contacts under a sloped overhang beside branches coming down from far above at small top Z distances", "[TreeSupport][Organic][Regression]")
{
    // A short slope as steep as the one above, each layer of which overhangs the one below by a sliver all along Y with
    // no room for a contact on its own layer, and a pad 4.5 mm over the highest of them just beyond its end in Y. The
    // branches of the tips under the pad come down past that end and hold nothing of the slope: it keeps its contacts
    // all the same.
    const double gap = GENERATE(0., .02);
    CAPTURE(gap);
    organic_tdd::Fixture input{"sloped-small-gap-pad-above", {}};
    const double tilt = std::acos(-1.) / 12.;
    TriangleMesh slope = make_cube(2., 8., 1.);
    slope.rotate_y(tilt);
    // Its underside rises from 3.03 mm up at x = 51.93 to 3.55 mm up at x = 50.
    slope.translate(50., 100., 3.03 + 2. * std::sin(tilt));
    input.extra_solids.push_back(std::move(slope));
    TriangleMesh pad = make_cube(3., 2., .5);
    pad.translate(49.5, 108.1, 8.);
    input.extra_solids.push_back(std::move(pad));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", .02}, {"outer_wall_line_width", .23},
        {"support_top_z_distance", gap}, {"tree_support_tip_diameter", .8},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_initial_layer_diameter", 3.},
        {"tree_support_trunk_diameter", 2.}, {"support_interface_spacing", .2}});
    Print print;
    const auto beads = organic_tdd::process(input, "hollow", print, &overrides);
    REQUIRE_FALSE(beads.empty());
    const auto interface_in = [&beads](double y0, double y1, double z0, double z1) {
        return std::any_of(beads.begin(), beads.end(), [=](const organic_tdd::Bead &bead) {
            const double x = unscaled<double>(bead.a.x()), y = unscaled<double>(bead.a.y());
            return bead.role == erSupportMaterialInterface && bead.z > z0 && bead.z < z1 && x > 49. && x < 53. &&
                y > y0 && y < y1;
        });
    };
    CHECK(interface_in(107.5, 111., 7., 8.));
    // Under the upper half of the slope, above the contacts of its lowest end, which lie below 3.2 mm.
    CHECK(interface_in(100.5, 106., 3.3, 3.6));
    for (const organic_tdd::Slice &layer : organic_tdd::slices(beads)) {
        CAPTURE(layer.z);
        CHECK(organic_tdd::avoids_model_solid(*print.get_object(0), layer));
    }
}

TEST_CASE("Organic supports retain contacts under a horn rising from the model beside another overhang at small top Z distances", "[TreeSupport][Organic][Regression]")
{
    // A bar leaning 15 degrees from the horizontal, rising from a block like a horn from a head, and a flat pad
    // elsewhere in the object whose tips the ordinary placement finds. Each layer of the horn overhangs the one below it
    // by a sliver within the clearance of the horn below, which leaves no room for a contact on its own layer. The block
    // is too large to start a sharp tail, whose overhangs are grown into room for contacts.
    const double gap = GENERATE(0., .02);
    CAPTURE(gap);
    organic_tdd::Fixture input{"horn-small-gap-pad", {{20., 100., 2., 2.}}};
    const double tilt = std::acos(-1.) / 12.;
    TriangleMesh horn = make_cube(8., .8, .8);
    horn.rotate_y(tilt);
    horn.translate(50., 100., 2. + 8. * std::sin(tilt));
    input.extra_solids.push_back(std::move(horn));
    // Under the lowest end of the horn, at its +X end.
    TriangleMesh head = make_cube(7., 7., 2.5);
    head.translate(57., 97., 0.);
    input.extra_solids.push_back(std::move(head));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", .02}, {"outer_wall_line_width", .23},
        {"support_top_z_distance", gap}, {"tree_support_tip_diameter", .8},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_initial_layer_diameter", 3.},
        {"tree_support_trunk_diameter", 2.}, {"support_interface_spacing", .2}});
    Print print;
    const auto beads = organic_tdd::process(input, "hollow", print, &overrides);
    REQUIRE_FALSE(beads.empty());
    const auto under = [](const organic_tdd::Bead &bead, double x0, double x1, double y0, double y1) {
        const double x = unscaled<double>(bead.a.x()), y = unscaled<double>(bead.a.y());
        return bead.role == erSupportMaterialInterface && x > x0 && x < x1 && y > y0 && y < y1;
    };
    CHECK(std::any_of(beads.begin(), beads.end(), [&](const organic_tdd::Bead &bead) { return under(bead, 18.5, 21.5, 98.5, 101.5); }));
    CHECK(std::any_of(beads.begin(), beads.end(), [&](const organic_tdd::Bead &bead) { return under(bead, 50.5, 56.5, 99.5, 101.3); }));
    // The contacts placed lower keep out of the model.
    for (const organic_tdd::Slice &layer : organic_tdd::slices(beads)) {
        CAPTURE(layer.z);
        CHECK(organic_tdd::avoids_model_solid(*print.get_object(0), layer));
    }
}

TEST_CASE("Organic supports retain contacts under a horn whatever another horn far from it carries", "[TreeSupport][Organic][Regression]")
{
    // The horn of the test above, and another 30 mm from it carrying a platform narrower than it. Their slivers lie on
    // the same layers, and the tips under the platform lie near those of the other horn alone: the first keeps its
    // contacts all the same. The branches of those tips cannot come down through the horn under them either, which
    // keeps its own at its low end, within twice the XY distance and the branch radius, 2.7 mm, below them.
    organic_tdd::Fixture input{"horns-platform", {}};
    const double tilt = std::acos(-1.) / 12.;
    for (const double x : {20., 50.}) {
        TriangleMesh horn = make_cube(8., .8, .8);
        horn.rotate_y(tilt);
        horn.translate(x, 100., 2. + 8. * std::sin(tilt));
        input.extra_solids.push_back(std::move(horn));
        TriangleMesh head = make_cube(7., 7., 2.5);
        head.translate(x + 7., 97., 0.);
        input.extra_solids.push_back(std::move(head));
    }
    TriangleMesh platform = make_cube(6., .4, .5);
    platform.translate(21., 100.2, 4.55);
    input.extra_solids.push_back(std::move(platform));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", .02}, {"outer_wall_line_width", .23},
        {"support_top_z_distance", 0.}, {"tree_support_tip_diameter", .8},
        {"tree_support_branch_diameter_organic", 4.}, {"tree_support_initial_layer_diameter", 5.},
        {"tree_support_trunk_diameter", 4.}, {"support_interface_spacing", .2}});
    Print print;
    const auto beads = organic_tdd::process(input, "hollow", print, &overrides);
    REQUIRE_FALSE(beads.empty());
    const auto under = [&beads](double x0, double z0, double z1) {
        return std::any_of(beads.begin(), beads.end(), [=](const organic_tdd::Bead &bead) {
            const double x = unscaled<double>(bead.a.x()), y = unscaled<double>(bead.a.y());
            return bead.role == erSupportMaterialInterface && bead.z > z0 && bead.z < z1 && x > x0 - .5 &&
                x < x0 + 6.5 && y > 99.5 && y < 101.3;
        });
    };
    // Under the platform, which lies 4.55 mm up, over the horn.
    CHECK(under(20., 4.2, 4.6));
    // Under the horns, whose undersides rise from 2 mm to 4.07 mm up.
    CHECK(under(50., 0., 3.));
    CHECK(under(20., 0., 3.));
}

TEST_CASE("Organic bodies widen going up as the branches lean where the model narrows", "[TreeSupport][Organic][Regression]")
{
    // A block on the bed under a pad, 3 mm narrower from 3 mm up, leaves the bodies beside it room going up. A branch
    // leans by 0.05 mm a layer at 0.04 mm layers, 0.034 mm by the branch angle of 40 degrees and 0.016 mm by the growth
    // of its tip, less than half a line: a body widening by half a line stacks its walls into a shelf over the gap
    // below.
    organic_tdd::Fixture input{"narrowing-model", {{50., 100., 8., 8.}}};
    TriangleMesh base = make_cube(6., 8., 3.);
    base.translate(44., 96., 0.);
    input.extra_solids.push_back(std::move(base));
    TriangleMesh neck = make_cube(3., 8., 2.);
    neck.translate(44., 96., 3.);
    input.extra_solids.push_back(std::move(neck));
    // No feet, with which a branch leans by more near the bed.
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"tree_support_branch_angle_organic", 40.}, {"tree_support_initial_layer_diameter", 2.}});
    Print print;
    REQUIRE_FALSE(organic_tdd::process(input, "hollow", print, &overrides).empty());
    const PrintObject &object = *print.objects().front();
    const double       move   = organic_tdd::layer_height * std::tan(40. * PI / 180.);
    // Over the block below the neck.
    Polygon room({ Point::new_scale(47., 96.), Point::new_scale(50., 96.), Point::new_scale(50., 104.), Point::new_scale(47., 104.) });
    room.translate(- object.center_offset());
    const auto layers = object.support_layers();
    size_t     checked = 0;
    for (size_t i = 1; i < layers.size(); ++ i) {
        if (layers[i]->print_z < 3.1 || layers[i]->print_z > 4.5 ||
            std::abs(layers[i]->print_z - layers[i - 1]->print_z - organic_tdd::layer_height) > EPSILON)
            continue;
        ++ checked;
        // Beyond the branch angle and the simplification of the outlines, which may give a rounded corner back its
        // point. A sliver thinner than a fifth of a line, as the growth of the tip leaves, prints nothing.
        const Polygons over = diff(intersection(to_polygons(layers[i]->support_islands), Polygons{ room }),
            offset(to_polygons(layers[i - 1]->support_islands), scaled<float>(move + 0.01)));
        CAPTURE(layers[i]->print_z);
        CHECK(opening(over, scaled<float>(0.1 * organic_tdd::line_width)).empty());
    }
    CHECK(checked > 0);
}

TEST_CASE("Organic branches leaning over a ramp keep their width going up", "[TreeSupport][Organic][Regression]")
{
    // A small pad 5 mm up over a ramp that rises from the bed at 45 degrees, with support from the bed only: the branch
    // under the pad leans along the ramp, over the room the ramp leaves going up. It may lean by more than the branch
    // angle, by what its tip widens a layer, below the tip as well: at 0.02 mm layers by 53 degrees from the vertical
    // in place of 40. A body widening by the branch angle only would lose its leading side layer by layer, up to a
    // crumb. Its foot, set back from the ramp by the first layer gap, comes back under the branch as fast.
    const char *base = GENERATE("hollow", "rectilinear");
    CAPTURE(base);
    const double         radius = .4, layer_height = .02, angle = 40.;
    organic_tdd::Fixture input{"ramp", {{50., 104., .6, .6, 5.}}};
    std::vector<Vec3f>   ramp;
    for (const float x : {44.f, 56.f})
        for (const Vec2f &p : {Vec2f(100.f, 0.f), Vec2f(107.f, 0.f), Vec2f(107.f, 4.5f), Vec2f(104.5f, 4.5f)})
            ramp.emplace_back(x, p.x(), p.y());
    input.extra_solids.emplace_back(its_convex_hull(ramp));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", layer_height}, {"tree_support_branch_angle_organic", angle},
        {"tree_support_branch_diameter_organic", 2. * radius}, {"tree_support_tip_diameter", radius},
        {"tree_support_initial_layer_diameter", 2. * radius}, {"support_object_first_layer_gap", 1.5}});
    Print print;
    REQUIRE_FALSE(organic_tdd::process(input, base, print, &overrides).empty());
    const PrintObject &object = *print.objects().front();
    size_t             checked = 0;
    for (const SupportLayer *layer : object.support_layers()) {
        // Over the first layers and below the tip, where the branch is as wide as it is set to but for the chords it is
        // drawn with.
        if (layer->print_z < .3 || layer->print_z > 4.4)
            continue;
        ++ checked;
        CAPTURE(layer->print_z);
        CHECK(area(layer->support_islands) >= .9 * PI * sqr(scaled<double>(radius)));
    }
    CHECK(checked > 200);
    // The side of the foot facing the ramp, over the first layers.
    const auto edge = [&object](const size_t idx) {
        return unscaled<double>(get_extents(object.support_layers()[idx]->support_islands).max.y());
    };
    const size_t rise = 5;
    REQUIRE(object.support_layers().size() > rise);
    CHECK(edge(rise) - edge(0) > 1.3 * double(rise) * layer_height * std::tan(angle * PI / 180.));
    // Nothing of the support stands on nothing, and it warns of nothing.
    CHECK(floating_support_islands(object, 0.).empty());
    CHECK(object.step_state_with_warnings(posSupportMaterial).warnings.empty());
}

TEST_CASE("Organic bodies near the bed follow their branches over the model", "[TreeSupport][Organic][Regression]")
{
    // A small pad 3.2 mm up over a block 0.6 mm high, with support from the bed only: the branch under the pad stands
    // beside the block and leans over it right from its top. Near the bed, where feet widen, a branch leans by the
    // growth of a foot as well, here by 0.035 mm a layer in place of 0.019 mm, and its body goes with it.
    const char *base = GENERATE("hollow", "rectilinear");
    CAPTURE(base);
    const double         layer_height = .02, angle = 40., top = .6;
    organic_tdd::Fixture input{"low-block", {{50., 101.8, .6, .6, 3.2}}};
    TriangleMesh         block = make_cube(12., 12., top);
    block.translate(44., 100., 0.);
    input.extra_solids.push_back(std::move(block));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", layer_height}, {"tree_support_branch_angle_organic", angle},
        {"tree_support_branch_diameter_organic", 2.}, {"tree_support_tip_diameter", 1.8},
        {"tree_support_initial_layer_diameter", 7.5}});
    Print print;
    REQUIRE_FALSE(organic_tdd::process(input, base, print, &overrides).empty());
    const PrintObject &object = *print.objects().front();
    // The side of the body over the block, by height.
    const auto edge = [&object, layer_height](const double print_z) {
        for (const SupportLayer *layer : object.support_layers())
            if (std::abs(layer->print_z - print_z) < .25 * layer_height)
                return unscaled<double>(get_extents(layer->support_islands).max.y());
        FAIL("No support layer at " << print_z);
        return 0.;
    };
    const int rise = 10;
    CHECK(edge(top + rise * layer_height) - edge(top) > 1.5 * rise * layer_height * std::tan(angle * PI / 180.));
    CHECK(floating_support_islands(object, 0.).empty());
    CHECK(object.step_state_with_warnings(posSupportMaterial).warnings.empty());
}

TEST_CASE("Organic hollow bodies narrow going up by a layer height a layer at most at fine layers", "[TreeSupport][Organic][Regression]")
{
    // Two pads 4 mm apart 3 mm over the bed at 0.02 mm layers: the trees under them merge going down, and where a trunk
    // splits going up, the gap between its branches opens from its mouth. A wall going in by more than a layer height a
    // layer leans out over the inside of the body below by more than 45 degrees, half a line 80 degrees.
    organic_tdd::Fixture input{"pair-fine", {{50., 98., 2., 2., 3.}, {50., 102., 2., 2., 3.}}};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", .02}});
    Print print;
    REQUIRE_FALSE(organic_tdd::process(input, "hollow", print, &overrides).empty());
    const PrintObject &object = *print.objects().front();
    const double       step   = .02;
    const auto         layers = object.support_layers();
    size_t             checked = 0, splits = 0;
    for (size_t i = 1; i < layers.size(); ++ i) {
        // Below the roofs and the flares under them, which widen going up.
        if (layers[i]->print_z < .3 || layers[i]->print_z > 2.5 ||
            std::abs(layers[i]->print_z - layers[i - 1]->print_z - step) > EPSILON)
            continue;
        ++ checked;
        CAPTURE(layers[i]->print_z);
        const Polygons below = to_polygons(layers[i - 1]->support_islands);
        const Polygons above = to_polygons(layers[i]->support_islands);
        for (const ExPolygon &part : union_ex(below)) {
            size_t branches = 0;
            for (const ExPolygon &branch : union_ex(above))
                branches += intersection(to_polygons(branch), to_polygons(part)).empty() ? 0 : 1;
            splits += branches > 1 ? 1 : 0;
        }
        // What lies farther than the step and the simplification of the outlines inside a body that goes on up.
        for (ExPolygon &part : union_ex(offset(below, - scaled<float>(step + .01)))) {
            const Polygons inside = to_polygons(std::move(part));
            if (intersection(inside, above).empty())
                continue;
            CHECK(opening(diff(inside, above), scaled<float>(0.1 * organic_tdd::line_width)).empty());
        }
    }
    CHECK(checked > 0);
    CHECK(splits > 0);
    // Nothing of the support stands on nothing, and it warns of nothing.
    const std::vector<coordf_t> floating =
        floating_support_islands(object, scaled<double>(1.) * scaled<double>(organic_tdd::line_width));
    CAPTURE(floating);
    CHECK(floating.empty());
    CHECK(object.step_state_with_warnings(posSupportMaterial).warnings.empty());
}

TEST_CASE("Organic hollow bodies widen going up by a layer height a layer at most at fine layers", "[TreeSupport][Organic][Regression]")
{
    // A pad 6 mm across 3 mm over the bed at 0.02 mm layers and a branch angle of 40 degrees: under it the tips merge
    // going down, and going up, the bodies widen toward the roof and regrow after a cut. A wall going out by more than
    // a layer height a layer leans more than 45 degrees, by half a line 80 degrees. The pad is wide enough for tips
    // inside the rows along its edge, with gaps between the trees that run in from the outside and close going up.
    // Under pads 2 mm across, with one tip inside, the bodies regrow too little for the check below to see.
    organic_tdd::Fixture input{"roof-fine", {{50., 100., 6., 6., 3.}}};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", .02}, {"tree_support_branch_angle_organic", 40}});
    Print print;
    REQUIRE_FALSE(organic_tdd::process(input, "hollow", print, &overrides).empty());
    const PrintObject &object = *print.objects().front();
    const double       step   = .02;
    // Below the two layers of the roof.
    const double       bodies_top = organic_tdd::contact_top_z(object, input.contacts.front()) - 2. * step;
    const auto         layers = object.support_layers();
    size_t             checked = 0, widened = 0, closed = 0;
    for (size_t i = 1; i < layers.size(); ++ i) {
        if (layers[i]->print_z < .3 || layers[i]->print_z > bodies_top + EPSILON ||
            std::abs(layers[i]->print_z - layers[i - 1]->print_z - step) > EPSILON)
            continue;
        ++ checked;
        CAPTURE(layers[i]->print_z);
        const Polygons below = to_polygons(layers[i - 1]->support_islands);
        const Polygons above = to_polygons(layers[i]->support_islands);
        // 0.01 mm2 more than the layer below.
        widened += area(above) > area(below) + scaled<double>(scaled<double>(0.01)) ? 1 : 0;
        // Beyond the step and the simplification of the outlines; a sliver thinner than a fifth of a line prints
        // nothing. Over a hole of the layer below, a gap the bodies merged round, a body closes in going up as it may,
        // see organic_reach_tops().
        Polygons outlines;
        for (ExPolygon &part : union_ex(below))
            outlines.push_back(std::move(part.contour));
        for (ExPolygon &part : union_ex(above)) {
            const Polygons outline{ part.contour };
            const Polygons island = to_polygons(std::move(part));
            if (intersection(island, below).empty())
                continue;
            // The outline goes round a gap that was open to the outside in the layer below.
            closed += opening(diff(outline, outlines), scaled<float>(0.1 * organic_tdd::line_width)).empty() ? 0 : 1;
            CHECK(opening(diff(island, offset(outlines, scaled<float>(step + .005))),
                scaled<float>(0.1 * organic_tdd::line_width)).empty());
        }
    }
    CHECK(checked > 0);
    CHECK(widened > 0);
    // Under a pad too small for such gaps, only the outer sides of the trees along its edge would be checked.
    CHECK(closed > 0);
    // Nothing of the support stands on nothing, and it warns of nothing.
    const std::vector<coordf_t> floating =
        floating_support_islands(object, scaled<double>(1.) * scaled<double>(organic_tdd::line_width));
    CAPTURE(floating);
    CHECK(floating.empty());
    CHECK(object.step_state_with_warnings(posSupportMaterial).warnings.empty());
}

// The slow branch angle is at most the branch angle, so a zero branch angle stops the slow movement too.
TEST_CASE("Organic slow branch angle is limited by a zero branch angle", "[TreeSupport][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    settings.set_deserialize_strict({{"tree_support_branch_angle_organic", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportMeshGroupSettings mesh_settings(object);
    CHECK_THAT(mesh_settings.support_tree_angle_slow, Catch::Matchers::WithinAbs(0., 1e-12));
    const TreeSupportSettings tree_settings(mesh_settings, object.slicing_parameters());
    CHECK(tree_settings.maximum_move_distance == 0);
    CHECK(tree_settings.maximum_move_distance_slow == 0);
}

// Branches reaching the bed widen towards the initial layer diameter; a diameter not larger than the
// branch diameter leaves them as they are.
TEST_CASE("Organic tree settings read the initial layer diameter", "[TreeSupport][Radius]")
{
    using namespace Slic3r::TreeSupport3D;
    // Projects and profiles without the option keep the base diameter that used to be fixed.
    const DynamicPrintConfig defaults = DynamicPrintConfig::full_print_config();
    REQUIRE(defaults.has("tree_support_initial_layer_diameter"));
    CHECK_THAT(defaults.opt_float("tree_support_initial_layer_diameter"), Catch::Matchers::WithinAbs(7.5, 1e-12));
    const double diameter = GENERATE(0., 2., 4.);
    CAPTURE(diameter);
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    // The configuration sets a 2 mm branch diameter.
    settings.set_deserialize_strict({{"tree_support_initial_layer_diameter", diameter}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportMeshGroupSettings mesh_settings(object);
    CHECK(mesh_settings.support_tree_bp_diameter == scaled<coord_t>(diameter));
    const TreeSupportSettings tree_settings(mesh_settings, object.slicing_parameters());
    REQUIRE(tree_settings.branch_radius == scaled<coord_t>(1.));
    CHECK(tree_settings.bp_radius == scaled<coord_t>(diameter / 2.));
    // At the bed, under a tip far higher than the diameter.
    const LayerIndex distance_to_top = 10000;
    if (diameter > 2.) {
        CHECK(tree_settings.recommendedMinRadius(0) > tree_settings.branch_radius);
        CHECK(tree_settings.recommendedMinRadius(0, distance_to_top) == tree_settings.bp_radius);
    } else {
        CHECK(tree_settings.recommendedMinRadius(0) == 0);
        CHECK(tree_settings.recommendedMinRadius(0, distance_to_top) == 0);
    }
}

// The trunk diameter limits every branch, its foot at the bed included, but never below the branch
// diameter; 0 sets no limit.
TEST_CASE("Organic tree settings limit the radius to the trunk diameter", "[TreeSupport][Radius]")
{
    using namespace Slic3r::TreeSupport3D;
    // Projects and profiles without the option keep their branches unlimited.
    const DynamicPrintConfig defaults = DynamicPrintConfig::full_print_config();
    REQUIRE(defaults.has("tree_support_trunk_diameter"));
    CHECK_THAT(defaults.opt_float("tree_support_trunk_diameter"), Catch::Matchers::WithinAbs(0., 1e-12));
    const double diameter = GENERATE(0., 1., 3.);
    CAPTURE(diameter);
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    // The configuration sets a 2 mm branch diameter and keeps the 7.5 mm initial layer diameter.
    settings.set_deserialize_strict({{"tree_support_trunk_diameter", diameter}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportMeshGroupSettings mesh_settings(object);
    const TreeSupportSettings tree_settings(mesh_settings, object.slicing_parameters());
    REQUIRE(tree_settings.branch_radius == scaled<coord_t>(1.));
    REQUIRE(tree_settings.bp_radius == scaled<coord_t>(3.75));
    // Far below a tip, where the 5° branch diameter angle has widened a branch beyond every diameter
    // above, and at the bed under a tip higher than the initial layer diameter.
    const size_t distance_to_top = 100000;
    const LayerIndex tree_height = 10000;
    if (diameter == 0.) {
        CHECK(tree_settings.getRadius(distance_to_top) > scaled<coord_t>(1.5));
        CHECK(tree_settings.recommendedMinRadius(0, tree_height) == tree_settings.bp_radius);
    } else {
        const coord_t trunk_radius = std::max(scaled<coord_t>(diameter / 2.), tree_settings.branch_radius);
        CHECK(tree_settings.getRadius(distance_to_top) == trunk_radius);
        CHECK(tree_settings.getRadius(distance_to_top, 1000.) == trunk_radius);
        CHECK(tree_settings.recommendedMinRadius(0) == trunk_radius);
        CHECK(tree_settings.recommendedMinRadius(0, tree_height) == trunk_radius);
    }
    // The tips keep their diameter.
    CHECK(tree_settings.getRadius(0) == tree_settings.min_radius);
}

// With a zero branch angle the avoidance does not shrink from layer to layer, but it still takes in
// the model parts that start above the bed.
TEST_CASE("Organic zero-angle avoidance contains newly encountered model collisions", "[TreeSupport][Network][Avoidance]")
{
    using namespace Slic3r::TreeSupport3D;
    const auto type = GENERATE(TreeModelVolumes::AvoidanceType::Fast,
                               TreeModelVolumes::AvoidanceType::Slow,
                               TreeModelVolumes::AvoidanceType::FastSafe);
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    settings.set_deserialize_strict({{"tree_support_branch_angle_organic", 0}});
    // A cube 1 mm above the bed, beside a pillar that stands on the bed.
    TriangleMesh mesh = make_cube(1., 1., 1.);
    mesh.translate(50.f, 100.f, 1.f);
    TriangleMesh pillar = make_cube(1., 1., 4.);
    pillar.translate(70.f, 100.f, 0.f);
    mesh.merge(pillar);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{mesh}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    Point center;
    size_t first = 0;
    for (size_t i = 1; i < object.layer_count() && first == 0; ++i)
        if (const ExPolygons &parts = object.get_layer(i)->lslices; parts.size() == 2) {
            center = std::min_element(parts.begin(), parts.end(), [](const ExPolygon &a, const ExPolygon &b) {
                return a.contour.centroid().x() < b.contour.centroid().x();
            })->contour.centroid();
            first = i;
        }
    REQUIRE(first > 0);
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    REQUIRE(config.maximum_move_distance == 0);
    BuildVolume bed({Vec2d(0., 0.), Vec2d(200., 0.), Vec2d(200., 200.), Vec2d(0., 200.)}, 200., {}, {});
    TreeModelVolumes volumes(object, bed, config.maximum_move_distance, config.maximum_move_distance_slow, 0,
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        1., 0.,
#endif
        {});
    volumes.precalculate(object, LayerIndex(object.layer_count() - 1), [] {});
    const coord_t radius = scaled<coord_t>(0.2);
    const auto covers = [](const Polygons &polygons, const Point &point) {
        const ExPolygons parts = union_ex(polygons);
        return std::any_of(parts.begin(), parts.end(), [&point](const ExPolygon &part) { return part.contains(point); });
    };
    CAPTURE(int(type), first);
    REQUIRE_FALSE(covers(volumes.getCollision(radius, 0, true), center));
    REQUIRE(covers(volumes.getCollision(radius, LayerIndex(first), true), center));
    const Polygons &avoidance = volumes.getAvoidance(radius, LayerIndex(first), type, false, true);
    CHECK(covers(avoidance, center));
    CHECK_FALSE(covers(avoidance, center + Point::new_scale(0., 20.)));
}

// On a slope a tree rests its foot beside the slice of the model under it: a branch placed on it within the least XY
// distance of its top, a foot dropped beside it within the XY distance. A body there stands on the model, not on the
// slice alone.
TEST_CASE("Organic bodies stand on a sloping model where a branch may rest beside its slice", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    // Layers 0.1 mm, a bottom Z distance of a layer, an XY distance of 0.35 mm, and a top face sloping 1 in 2, 0.2 mm a
    // layer: a branch on a layer may rest within the least XY distance, 0.11 mm, half the outer wall, of the slice two
    // layers below, but not within it of the slice of its own layer, so up to that distance beyond the slice under the
    // bottom Z distance, and a foot dropped there lies up to the XY distance beyond it.
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    settings.set_deserialize_strict({{"layer_height", 0.1}, {"initial_layer_print_height", 0.1},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", 0.1}, {"support_object_xy_distance", 0.35}});
    TriangleMesh mesh = make_cube(10., 10., 10.);
    mesh.rotate_y(float(std::atan(0.5)));
    const BoundingBoxf3 extents = mesh.bounding_box();
    mesh.translate(float(50. - extents.min.x()), float(100. - extents.min.y()), float(- extents.min.z()));
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{mesh}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    REQUIRE(config.support_rests_on_model);
    REQUIRE(config.z_distance_bottom_layers == 1);
    REQUIRE(config.raft_layers.empty());
    const coord_t half_gap = config.xy_min_distance / 2, mid_gap = (config.xy_min_distance + config.xy_distance) / 2;
    REQUIRE(half_gap > 0);
    REQUIRE(config.xy_distance > config.xy_min_distance);
    // A layer over the top face, whose slice two layers below reaches 0.4 mm farther on one side.
    size_t layer = 0;
    Point  beside, dropped, past, inside;
    for (size_t i = 2; i < object.layer_count() && layer == 0; ++ i) {
        const ExPolygons &under = object.get_layer(i - 2)->lslices, &own = object.get_layer(i)->lslices;
        if (under.size() != 1 || own.size() != 1)
            continue;
        const BoundingBox below = get_extents(under.front()), here = get_extents(own.front());
        if (here.size().x() < scaled<coord_t>(3.))
            continue;
        const coord_t y = here.center().y();
        if (std::abs(unscaled<double>(here.min.x() - below.min.x()) - 0.4) < 0.03)
        {
            beside  = Point(below.min.x() - half_gap, y);
            dropped = Point(below.min.x() - mid_gap, y);
            past    = Point(below.min.x() - config.xy_distance - scaled<coord_t>(0.05), y);
        }
        else if (std::abs(unscaled<double>(below.max.x() - here.max.x()) - 0.4) < 0.03)
        {
            beside  = Point(below.max.x() + half_gap, y);
            dropped = Point(below.max.x() + mid_gap, y);
            past    = Point(below.max.x() + config.xy_distance + scaled<coord_t>(0.05), y);
        }
        else
            continue;
        inside = here.center();
        layer  = i;
    }
    REQUIRE(layer > 0);
    CAPTURE(layer);
    const auto covers = [](const Polygons &polygons, const Point &point) {
        const ExPolygons parts = union_ex(polygons);
        return std::any_of(parts.begin(), parts.end(), [&point](const ExPolygon &part) { return part.contains(point); });
    };
    // The slices under the bottom Z distance leave the band beside them,
    Polygons slices;
    for (size_t i = layer - 2; i < layer; ++ i)
        append(slices, to_polygons(object.get_layer(i)->lslices));
    REQUIRE_FALSE(covers(slices, beside));
    REQUIRE_FALSE(covers(slices, dropped));
    BuildVolume bed({Vec2d(0., 0.), Vec2d(200., 0.), Vec2d(200., 200.), Vec2d(0., 200.)}, 200., {}, {});
    TreeModelVolumes volumes(object, bed, config.maximum_move_distance, config.maximum_move_distance_slow, 0,
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        1., 0.,
#endif
        {});
    volumes.precalculate(object, LayerIndex(object.layer_count() - 1), [] {});
    // The slices are in the coordinates of the object, around its centre.
    const BoundingBox box(Point::new_scale(-200., -200.), Point::new_scale(200., 200.));
    const Polygons    under = organic_model_under(object, volumes, config, layer - 1, box);
    // which a body on the layer stands on, but not on the model under its own slice, which the gap covers.
    CHECK(covers(under, beside));
    CHECK(covers(under, dropped));
    // Farther than the XY distance a body stands on nothing.
    CHECK_FALSE(covers(under, past));
    CHECK_FALSE(covers(under, inside));
}

// The model a body stands on reaches no farther from the model than the XY distance, not even at an edge, where a
// mitered corner of the areas a branch may rest on, or of the collision, would, by an amount that depends on the angle
// of the edge only.
TEST_CASE("Organic bodies stand on the model within the XY distance of it at an edge", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    // Layers 0.1 mm and an XY distance of 0.35 mm; a prism 3 mm tall standing on a triangle with a corner of 43.6 to
    // 120 degrees, a body over its top right on it or a bottom Z distance of a layer above it, and a pillar 6 mm tall
    // far from it; with no raft or on one, whose layers come before those of the object.
    const double angle = GENERATE(43.6, 75., 90., 100., 120.);
    const double gap   = GENERATE(0., 0.1);
    const int    raft  = GENERATE(0, 2);
    CAPTURE(angle, gap, raft);
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    settings.set_deserialize_strict({{"layer_height", 0.1}, {"initial_layer_print_height", 0.1},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", gap}, {"support_object_xy_distance", 0.35},
        {"raft_layers", raft}});
    TriangleMesh mesh = make_prism(4.f, 3.f, float(2. / std::tan(0.5 * angle * PI / 180.)));
    mesh.rotate_x(float(PI / 2.));
    const BoundingBoxf3 extents = mesh.bounding_box();
    mesh.translate(float(50. - extents.min.x()), float(100. - extents.min.y()), float(- extents.min.z()));
    TriangleMesh pillar = make_cube(1., 1., 6.);
    pillar.translate(70.f, 100.f, 0.f);
    mesh.merge(pillar);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{mesh}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    REQUIRE(config.support_rests_on_model);
    const size_t gap_layers = config.z_distance_bottom_layers;
    REQUIRE(gap_layers == (gap > 0. ? 1 : 0));
    const size_t num_raft = config.raft_layers.size();
    REQUIRE((num_raft > 0) == (raft > 0));
    REQUIRE(config.xy_distance > config.xy_min_distance);
    // The layer over the top beyond the bottom Z distance, the body on it standing on the top of the prism.
    size_t top = 0;
    for (size_t i = 0; i < object.layer_count(); ++ i)
        if (object.get_layer(i)->lslices.size() == 2)
            top = i;
    REQUIRE(top > 0);
    REQUIRE(top + 3 < object.layer_count());
    BuildVolume bed({Vec2d(0., 0.), Vec2d(200., 0.), Vec2d(200., 200.), Vec2d(0., 200.)}, 200., {}, {});
    TreeModelVolumes volumes(object, bed, config.maximum_move_distance, config.maximum_move_distance_slow, 0,
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        1., 0.,
#endif
        {});
    volumes.precalculate(object, LayerIndex(num_raft + object.layer_count() - 1), [] {});
    // The slices are in the coordinates of the object, around its centre.
    const BoundingBox box(Point::new_scale(-200., -200.), Point::new_scale(200., 200.));
    const Polygons    under = organic_model_under(object, volumes, config, num_raft + top + gap_layers, box);
    // The body stands on the top,
    REQUIRE_FALSE(under.empty());
    const ExPolygons &slices = object.get_layer(top)->lslices;
    const auto        left   = [](const ExPolygon &a, const ExPolygon &b) {
        return a.contour.bounding_box().min.x() < b.contour.bounding_box().min.x();
    };
    const ExPolygon  &prism  = *std::min_element(slices.begin(), slices.end(), left);
    CHECK(diff(to_polygons(prism), under).empty());
    // and no farther from it than the XY distance, which the collision of its layer reaches too.
    const Polygons within = offset(to_polygons(prism), float(config.xy_distance) + scaled<float>(0.005), jtRound,
        scaled<double>(0.002));
    CHECK(diff(under, within).empty());
    const Polygons &collision = volumes.getCollision(0, LayerIndex(num_raft + top + gap_layers), false);
    CHECK(diff(under, offset(collision, scaled<float>(0.005))).empty());
    // Over a bottom contact, which takes the layer of the body and is not printed, the body stands on the model under
    // the contact, but not where the contact runs past the model.
    const size_t over = num_raft + top + gap_layers + 1;
    CHECK(organic_model_under(object, volumes, config, over, box).empty());
    const Point    middle  = get_extents(under).center();
    const Polygons contact = { Polygon({ get_extents(under).min - Point::new_scale(1., 1.),
        Point(middle.x(), get_extents(under).min.y() - scaled<coord_t>(1.)),
        Point(middle.x(), get_extents(under).max.y() + scaled<coord_t>(1.)),
        Point(get_extents(under).min.x() - scaled<coord_t>(1.), get_extents(under).max.y() + scaled<coord_t>(1.)) }) };
    const Polygons rest = organic_model_under_contact(object, volumes, config, over, box, contact);
    CHECK(area(rest) > 0.2 * area(under));
    CHECK(diff(rest, intersection(contact, under)).empty());
    CHECK(diff(intersection(contact, under), rest).empty());
    // The same against the slices of the model, which organic_model_under() has no part in.
    CHECK(diff(intersection(contact, to_polygons(prism)), rest).empty());
    CHECK(diff(rest, intersection(contact, within)).empty());
}

// The model a body stands on is within the box it is asked for the same with what it is found from kept from call to
// call as without, whether it is asked for near a part of the model first or all over it, on a layer and on another,
// and it is what it is all over there.
TEST_CASE("Organic bodies stand on the same model with what it is found from kept", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    // Layers 0.1 mm, a bottom Z distance of a layer and an XY distance of 0.35 mm; a round table 3 mm tall, two smaller
    // ones 2 mm tall 10 mm apart, whose slices have many points, a U 1.5 mm tall and 4 mm across, and a pillar 6 mm
    // tall far from them.
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    settings.set_deserialize_strict({{"layer_height", 0.1}, {"initial_layer_print_height", 0.1},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", 0.1}, {"support_object_xy_distance", 0.35}});
    TriangleMesh mesh = make_cylinder(3., 3.);
    mesh.translate(50.f, 100.f, 0.f);
    for (const float x : {50.f, 60.f}) {
        TriangleMesh small = make_cylinder(1.5, 2.);
        small.translate(x, 110.f, 0.f);
        mesh.merge(small);
    }
    for (const float x : {50.f, 53.f}) {
        TriangleMesh arm = make_cube(1., 4., 1.5);
        arm.translate(x, 116.f, 0.f);
        mesh.merge(arm);
    }
    TriangleMesh base = make_cube(4., 1., 1.5);
    base.translate(50.f, 116.f, 0.f);
    mesh.merge(base);
    TriangleMesh pillar = make_cube(1., 1., 6.);
    pillar.translate(70.f, 100.f, 0.f);
    mesh.merge(pillar);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{mesh}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    REQUIRE(config.support_rests_on_model);
    REQUIRE(config.z_distance_bottom_layers == 1);
    REQUIRE(config.xy_distance > config.xy_min_distance);
    // The top layers of the tables and of the U, a body a bottom Z distance over each standing on it.
    size_t top = 0, low = 0, lowest = 0;
    for (size_t i = 0; i < object.layer_count(); ++ i) {
        const size_t islands = object.get_layer(i)->lslices.size();
        if (islands == 2)
            top = i;
        if (islands == 4)
            low = i;
        if (islands == 5)
            lowest = i;
    }
    REQUIRE(lowest > 0);
    REQUIRE(low > lowest);
    REQUIRE(top > low);
    REQUIRE(top + 3 < object.layer_count());
    const ExPolygons &slices = object.get_layer(top)->lslices;
    const ExPolygon  &table  = *std::max_element(slices.begin(), slices.end(),
        [](const ExPolygon &a, const ExPolygon &b) { return a.area() < b.area(); });
    REQUIRE(table.contour.size() > 32);
    // The smaller table on the left.
    const ExPolygon *small = nullptr;
    for (const ExPolygon &island : object.get_layer(low)->lslices)
        if (const double area = island.area() * SCALING_FACTOR * SCALING_FACTOR; area > 3. && area < 20. &&
            (small == nullptr || get_extents(island.contour).min.x() < get_extents(small->contour).min.x()))
            small = &island;
    REQUIRE(small != nullptr);
    REQUIRE(small->contour.size() > 32);
    BuildVolume bed({Vec2d(0., 0.), Vec2d(200., 0.), Vec2d(200., 200.), Vec2d(0., 200.)}, 200., {}, {});
    TreeModelVolumes volumes(object, bed, config.maximum_move_distance, config.maximum_move_distance_slow, 0,
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        1., 0.,
#endif
        {});
    volumes.precalculate(object, LayerIndex(object.layer_count() - 1), [] {});
    const size_t layer = top + config.z_distance_bottom_layers, lower = low + config.z_distance_bottom_layers;
    // Near the rim of the larger table on one side, over most of it, and all over; over the right of the smaller table
    // on the left, and over the left of it and past it: the slices are in the coordinates of the object, around its
    // centre.
    const BoundingBox around = get_extents(table);
    const Point       rim(around.max.x(), around.center().y());
    const BoundingBox at_rim(rim - Point::new_scale(0.5, 0.5), rim + Point::new_scale(0.5, 0.5));
    const BoundingBox most(Point(around.min.x() + around.size().x() / 5, around.min.y()), around.max);
    const BoundingBox everywhere(Point::new_scale(-200., -200.), Point::new_scale(200., 200.));
    const BoundingBox side = get_extents(small->contour);
    const coord_t     cut  = side.size().x() * 2 / 5;
    const BoundingBox small_right(Point(side.min.x() + cut, side.min.y()), side.max);
    const BoundingBox small_left(side.min - Point::new_scale(1., 0.), Point(side.max.x() - cut, side.max.y()));
    const Polygons all       = organic_model_under(object, volumes, config, layer, everywhere);
    const Polygons all_lower = organic_model_under(object, volumes, config, lower, everywhere);
    // The boxes asked for one after another, and whether the model under all the areas of the layer is found by then:
    // once finding it near the boxes has gone through as many points as finding it all at once does, or near a box half
    // as many.
    struct Ask
    {
        size_t             at;
        const BoundingBox *box;
        bool               whole;
    };
    const std::vector<std::vector<Ask>> orders{
        {{layer, &at_rim, false}, {layer, &most, true}, {layer, &everywhere, true}, {layer, &at_rim, true},
            {lower, &small_right, false}, {lower, &small_left, false}, {lower, &everywhere, true}},
        {{layer, &everywhere, true}, {layer, &most, true}, {layer, &at_rim, true}, {lower, &everywhere, true},
            {lower, &small_left, true}}};
    for (size_t order = 0; order < orders.size(); ++ order) {
        OrganicModelUnderCache cache;
        for (size_t pass = 0; pass < orders[order].size(); ++ pass) {
            CAPTURE(order, pass);
            const Ask         &ask   = orders[order][pass];
            const BoundingBox &box   = *ask.box;
            const Polygons     asked = { box.polygon() };
            const Polygons     fresh = intersection(organic_model_under(object, volumes, config, ask.at, box), asked);
            const Polygons     kept  =
                intersection(organic_model_under(object, volumes, config, ask.at, box, &cache), asked);
            REQUIRE(ask.at < cache.layers.size());
            CHECK(cache.layers[ask.at].found == ask.whole);
            const Polygons     there = intersection(ask.at == layer ? all : all_lower, asked);
            REQUIRE_FALSE(there.empty());
            CHECK(diff(kept, offset(fresh, scaled<float>(0.001))).empty());
            CHECK(diff(fresh, offset(kept, scaled<float>(0.001))).empty());
            CHECK(diff(fresh, offset(there, scaled<float>(0.001))).empty());
            CHECK(diff(there, offset(fresh, scaled<float>(0.001))).empty());
        }
    }
    // A ninth of the larger table each, one after another: the model under all the areas is not found for the first,
    // and is by the last.
    {
        OrganicModelUnderCache cache;
        const coord_t          width = around.size().x() / 3, depth = around.size().y() / 3;
        for (coord_t row = 0; row < 3; ++ row)
            for (coord_t column = 0; column < 3; ++ column) {
                CAPTURE(row, column);
                const BoundingBox cell(around.min + Point(column * width, row * depth),
                    around.min + Point((column + 1) * width, (row + 1) * depth));
                const Polygons    asked = { cell.polygon() };
                const Polygons    kept  =
                    intersection(organic_model_under(object, volumes, config, layer, cell, &cache), asked);
                const Polygons    there = intersection(all, asked);
                CHECK(diff(kept, offset(there, scaled<float>(0.001))).empty());
                CHECK(diff(there, offset(kept, scaled<float>(0.001))).empty());
                REQUIRE(layer < cache.layers.size());
                if (row == 0 && column == 0)
                    CHECK_FALSE(cache.layers[layer].found);
            }
        CHECK(cache.layers[layer].found);
    }
    // A box over the right of the smaller table on the left and the gap past it takes in much of the extent of the
    // areas but few of their points: the model under all of them is not found for it.
    {
        const BoundingBox      right_and_gap(Point(side.center().x(), side.min.y()),
            Point(side.max.x() + scaled<coord_t>(6.), side.max.y()));
        const Polygons         asked = { right_and_gap.polygon() };
        OrganicModelUnderCache cache;
        const Polygons         kept  =
            intersection(organic_model_under(object, volumes, config, lower, right_and_gap, &cache), asked);
        const Polygons         there = intersection(all_lower, asked);
        REQUIRE_FALSE(there.empty());
        CHECK(diff(kept, offset(there, scaled<float>(0.001))).empty());
        CHECK(diff(there, offset(kept, scaled<float>(0.001))).empty());
        REQUIRE(lower < cache.layers.size());
        CHECK_FALSE(cache.layers[lower].found);
    }
    // A box inside the U, near none of it though the U passes it on both sides, goes through none of the areas, asked
    // for as often as it may.
    {
        const ExPolygons &lows  = object.get_layer(lowest)->lslices;
        const auto        upper = [](const ExPolygon &a, const ExPolygon &b) {
            return get_extents(a.contour).max.y() < get_extents(b.contour).max.y();
        };
        const ExPolygon  &u     = *std::max_element(lows.begin(), lows.end(), upper);
        const size_t      at_u  = lowest + config.z_distance_bottom_layers;
        const BoundingBox around_u = get_extents(u.contour);
        REQUIRE(around_u.size().x() > scaled<coord_t>(3.5));
        const coord_t     middle   = around_u.center().x();
        const BoundingBox inside(Point(middle - scaled<coord_t>(0.4), around_u.min.y() + scaled<coord_t>(2.2)),
            Point(middle + scaled<coord_t>(0.4), around_u.min.y() + scaled<coord_t>(3.4)));
        OrganicModelUnderCache cache;
        for (int i = 0; i < 100; ++ i)
            CHECK(intersection(organic_model_under(object, volumes, config, at_u, inside, &cache),
                Polygons{ inside.polygon() }).empty());
        REQUIRE(at_u < cache.layers.size());
        CHECK_FALSE(cache.layers[at_u].found);
    }
    // A box between the smaller tables, over nothing a branch may rest on, goes through none of the areas, asked for as
    // often as it may.
    {
        const BoundingBox      gap(Point(side.max.x() + scaled<coord_t>(1.), side.min.y()),
            Point(side.max.x() + scaled<coord_t>(6.), side.max.y()));
        OrganicModelUnderCache cache;
        for (int i = 0; i < 3; ++ i)
            CHECK(organic_model_under(object, volumes, config, lower, gap, &cache).empty());
        CHECK_FALSE(organic_model_under(object, volumes, config, lower, small_right, &cache).empty());
        REQUIRE(lower < cache.layers.size());
        CHECK_FALSE(cache.layers[lower].found);
    }
    // Near the rim, the far side of the table is none of it.
    CHECK(get_extents(organic_model_under(object, volumes, config, layer, at_rim)).min.x() > around.center().x());
    // Past the rim, farther from the table than the areas a branch may rest on reach but within the XY distance of it,
    // it is what the model all over is there.
    const coord_t     past = around.max.x() + (config.xy_min_distance + config.xy_distance) / 2;
    const BoundingBox past_rim(Point(past, rim.y() - scaled<coord_t>(0.25)),
        Point(past + scaled<coord_t>(0.5), rim.y() + scaled<coord_t>(0.25)));
    const Polygons    past_box = { past_rim.polygon() };
    const Polygons    there    = intersection(organic_model_under(object, volumes, config, layer, past_rim), past_box);
    const Polygons    over     = intersection(all, past_box);
    REQUIRE_FALSE(over.empty());
    CHECK(diff(there, offset(over, scaled<float>(0.001))).empty());
    CHECK(diff(over, offset(there, scaled<float>(0.001))).empty());
}

// A body over a ledge low on the side of a model whose slice has many points far from it finds the model under all the
// areas of its layer at once: that costs no more than finding it near the ledge.
TEST_CASE("Organic bodies over a ledge of a detailed model find the model under all of it at once", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    // Layers 0.1 mm, a bottom Z distance of a layer and an XY distance of 0.35 mm; a plate 14.4 mm square and 4 mm tall
    // with 36 holes 0.65 mm square through it, and on one side of it a ledge 4 mm out and 8.64 mm wide, 2 mm tall.
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    settings.set_deserialize_strict({{"layer_height", 0.1}, {"initial_layer_print_height", 0.1},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", 0.1}, {"support_object_xy_distance", 0.35}});
    const double extent    = 14.4;
    const auto   rectangle = [](const double x0, const double y0, const double x1, const double y1) {
        return Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1)});
    };
    ExPolygon plate(rectangle(0., 0., extent, extent));
    for (int x = 0; x < 6; ++ x)
        for (int y = 0; y < 6; ++ y) {
            Polygon hole = rectangle(3. + 1.4 * x, 3. + 1.4 * y, 3.65 + 1.4 * x, 3.65 + 1.4 * y);
            hole.reverse();
            plate.holes.push_back(std::move(hole));
        }
    ExPolygon with_ledge = plate;
    with_ledge.contour   = Polygon({Point::new_scale(0., 0.), Point::new_scale(extent, 0.),
        Point::new_scale(extent, extent), Point::new_scale(0., extent), Point::new_scale(0., 0.8 * extent),
        Point::new_scale(-4., 0.8 * extent), Point::new_scale(-4., 0.2 * extent), Point::new_scale(0., 0.2 * extent)});
    TriangleMesh mesh(slices_to_mesh({ExPolygons{with_ledge}, ExPolygons{plate}}, 0., 2., 2.));
    mesh.translate(50.f, 100.f, 0.f);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{mesh}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    REQUIRE(config.support_rests_on_model);
    REQUIRE(config.z_distance_bottom_layers == 1);
    // The top layer of the ledge, the last one whose slice reaches out past the plate.
    size_t top = 0;
    for (size_t i = 0; i < object.layer_count(); ++ i)
        if (const ExPolygons &slices = object.get_layer(i)->lslices;
            slices.size() == 1 && get_extents(slices.front().contour).size().x() > scaled<coord_t>(extent + 2.))
            top = i;
    REQUIRE(top > 0);
    REQUIRE(top + 3 < object.layer_count());
    REQUIRE(object.get_layer(top)->lslices.front().holes.size() == 36);
    BuildVolume bed({Vec2d(0., 0.), Vec2d(200., 0.), Vec2d(200., 200.), Vec2d(0., 200.)}, 200., {}, {});
    TreeModelVolumes volumes(object, bed, config.maximum_move_distance, config.maximum_move_distance_slow, 0,
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        1., 0.,
#endif
        {});
    volumes.precalculate(object, LayerIndex(object.layer_count() - 1), [] {});
    const size_t layer = top + config.z_distance_bottom_layers;
    // A box over all the areas a branch may rest on, the top of the ledge.
    const Polygons &placeable = volumes.getPlaceableAreas(0, LayerIndex(layer + 1), [] {});
    REQUIRE_FALSE(placeable.empty());
    const BoundingBox box = get_extents(placeable).inflated(scaled<coord_t>(0.5));
    REQUIRE(box.size().x() < scaled<coord_t>(6.));
    const Polygons         asked = { box.polygon() };
    OrganicModelUnderCache cache;
    const Polygons kept  = intersection(organic_model_under(object, volumes, config, layer, box, &cache), asked);
    const Polygons fresh = intersection(organic_model_under(object, volumes, config, layer, box), asked);
    REQUIRE_FALSE(fresh.empty());
    CHECK(diff(kept, offset(fresh, scaled<float>(0.001))).empty());
    CHECK(diff(fresh, offset(kept, scaled<float>(0.001))).empty());
    REQUIRE(layer < cache.layers.size());
    CHECK(cache.layers[layer].found);
}

// A body asked for again near a tip of an island that only a cut reaching as much farther out as the XY distance widens
// as it is counts all the points of that cut, and finding the model under all the areas at once counts the points of
// the island as much farther out than them: the model is found all at once after a few boxes next to a plate with few
// such points, but not after two next to a plate along the whole row of areas with many. An island no cut of which is
// widened as it is, or which that cut takes in half the points of, is widened whole and kept the first time, which
// counts all its points: then the model is found all at once the second.
TEST_CASE("Organic bodies asked for again near a tip of an island count its farther cuts against finding the model all at once", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    // A needle off a plate beside the first pillar, off a plate under the whole row, too thin to keep off a plate
    // beside the first pillar, or off a plate beside it with fewer points.
    const int layout = GENERATE(0, 1, 2, 3);
    // Layers 0.1 mm, a bottom Z distance of a layer and an XY distance of 0.35 mm; a plate 19 mm by 40 mm and 4 mm
    // tall, and in a row along it twelve pillars 2 mm wide, 2 mm tall and 4 mm apart, the first 30 mm long and the
    // others 2 mm.
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    settings.set_deserialize_strict({{"layer_height", 0.1}, {"initial_layer_print_height", 0.1},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", 0.1}, {"support_object_xy_distance", 0.35}});
    const auto rectangle = [](const double x0, const double y0, const double x1, const double y1) {
        return Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1)});
    };
    const ExPolygon plate(rectangle(-20., -20., -1., 20.));
    ExPolygons      lower{ plate, ExPolygon(rectangle(3., -15., 5., 15.)) };
    for (int k = 1; k < 12; ++ k)
        lower.emplace_back(rectangle(3. + 4. * k, -1., 5. + 4. * k, 1.));
    TriangleMesh mesh(slices_to_mesh({lower, ExPolygons{plate}}, 0., 2., 2.));
    mesh.translate(50.f, 100.f, 0.f);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{mesh}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    REQUIRE(config.support_rests_on_model);
    // The top layer of the pillars.
    size_t top = 0;
    for (size_t i = 0; i < object.layer_count(); ++ i)
        if (object.get_layer(int(i))->lslices.size() == 13)
            top = i;
    REQUIRE(top > 0);
    BuildVolume bed({Vec2d(0., 0.), Vec2d(200., 0.), Vec2d(200., 200.), Vec2d(0., 200.)}, 200., {}, {});
    TreeModelVolumes volumes(object, bed, config.maximum_move_distance, config.maximum_move_distance_slow, 0,
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        1., 0.,
#endif
        {});
    volumes.precalculate(object, LayerIndex(object.layer_count() - 1), [] {});
    const size_t layer  = top + config.z_distance_bottom_layers;
    Layer       &slices = *object.get_layer(int(top));
    REQUIRE(slices.lslices_bboxes.size() == slices.lslices.size());
    // The plate, the island reaching farthest along -x, and the first pillar, the next one.
    std::vector<size_t> order(slices.lslices.size());
    for (size_t i = 0; i < order.size(); ++ i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&slices](const size_t l, const size_t r) {
        return slices.lslices_bboxes[l].min.x() < slices.lslices_bboxes[r].min.x();
    });
    const BoundingBox plate_box = slices.lslices_bboxes[order[0]];
    const BoundingBox box       = slices.lslices_bboxes[order[1]].inflated(scaled<coord_t>(0.5));
    // The box organic_model_under() cuts the islands by: the areas near the box asked for, widened.
    const Polygons   &placeable = volumes.getPlaceableAreas(0, LayerIndex(layer + 1), [] {});
    const coord_t     wider     = std::max<coord_t>(0, config.xy_distance - config.xy_min_distance);
    const BoundingBox near_box  = box.inflated(wider);
    Polygons          near      = ClipperUtils::clip_clipper_polygons_with_subject_bbox(placeable, near_box);
    if (! near_box.contains(get_extents(near)))
        near = intersection(near, Polygons{ near_box.polygon() });
    REQUIRE_FALSE(near.empty());
    const BoundingBox slice_box = get_extents(near).inflated(wider + config.xy_distance);
    // The slices of the plate on that layer replaced, as organic_model_under() reads them, by a plate beside the first
    // pillar reaching out to 0.2 mm short of that box, with a needle 10 um across there reaching 1 um into the box and
    // holes 0.1 mm across along its edge next to the needle, as far from the box as the XY distance; by a plate under
    // the whole row 0.2 mm short of that box, with such a needle and such holes along all of its edge; or by a plate
    // beside the first pillar 0.72 mm short of that box, with a needle 2 um across there; or by the first plate with
    // fewer points. The plates beside the pillar have thirty holes 0.6 mm across away from it, or ten.
    const auto hole = [](const Point &center, const double radius) {
        Polygon round;
        for (int k = 0; k < 64; ++ k)
            round.points.emplace_back(center + Point::new_scale(radius * std::cos(PI * k / 32.),
                - radius * std::sin(PI * k / 32.)));
        return round;
    };
    ExPolygon fine;
    if (layout == 1) {
        coord_t xmax = 0;
        for (const BoundingBox &extents : slices.lslices_bboxes)
            xmax = std::max(xmax, extents.max.x());
        xmax += scaled<coord_t>(3.);
        const coord_t xmin = plate_box.min.x();
        const coord_t xc   = slice_box.center().x();
        const coord_t ytop = slice_box.min.y() - scaled<coord_t>(0.2);
        const coord_t ybot = ytop - scaled<coord_t>(10.);
        fine.contour = Polygon({Point(xmin, ybot), Point(xmax, ybot), Point(xmax, ytop), Point(xc + 5000, ytop),
            Point(xc, slice_box.min.y() + 1000), Point(xc - 5000, ytop), Point(xmin, ytop)});
        for (coord_t x = xmin + scaled<coord_t>(0.1); x < xmax - scaled<coord_t>(0.1); x += scaled<coord_t>(0.15))
            if (std::abs(x - xc) > scaled<coord_t>(0.1))
                fine.holes.push_back(hole(Point(x, ytop - scaled<coord_t>(0.075)), 0.05));
    } else {
        const coord_t x0   = slice_box.min.x() - scaled<coord_t>(layout == 2 ? 0.72 : 0.2);
        const coord_t yc   = slice_box.center().y();
        const coord_t half = layout == 2 ? 1000 : 5000;
        fine.contour = Polygon({plate_box.min, Point(x0, plate_box.min.y()), Point(x0, yc - half),
            Point(slice_box.min.x() + 1000, yc), Point(x0, yc + half), Point(x0, plate_box.max.y()),
            Point(plate_box.min.x(), plate_box.max.y())});
        if (layout != 2)
            for (int k = - 10; k <= 10; ++ k)
                if (k != 0)
                    fine.holes.push_back(
                        hole(Point(x0 - scaled<coord_t>(0.075), yc + k * scaled<coord_t>(0.15)), 0.05));
        for (int k = 0; k < (layout == 0 ? 30 : 10); ++ k)
            fine.holes.push_back(hole(Point(plate_box.min + Point::new_scale(2. + 1.5 * (k % 10), 2. + 2. * (k / 10))),
                0.3));
    }
    REQUIRE(fine.contour.is_counter_clockwise());
    slices.lslices[order[0]]        = fine;
    slices.lslices_bboxes[order[0]] = get_extents(fine.contour);
    // Cut by that box, or by a box a little larger, the widening drops the needle; cut by a box as much larger as the
    // XY distance, it keeps the wider needles as they are, with the holes next to them, but not the thinner one. That
    // cut takes in less than half the points of the first two plates, and half or more of the last, which widening
    // whole keeps as it is.
    const Polygons part       = ClipperUtils::clip_clipper_polygons_with_subject_bbox(fine, slice_box);
    size_t         far_points = 0;
    REQUIRE(organic_widen_part(fine, get_extents(fine.contour), part, slice_box, float(config.xy_distance), &far_points)
                .has_value() == (layout != 2));
    REQUIRE((far_points > 1000) == (layout != 2));
    if (layout != 2)
        REQUIRE((2 * far_points >= count_points(fine)) == (layout == 3));
    if (layout == 3)
        REQUIRE(organic_widens_cut_as_it_is(to_polygons(fine), float(config.xy_distance)));
    // Asked for near the first pillar, the model under all the areas is found at once by the third time next to the
    // first plate, not by the second next to the second, and by the second next to the last two, widened whole and
    // kept the first time; the model near the pillar is the same as found anew.
    const Polygons asked = { box.polygon() };
    const Polygons fresh = intersection(organic_model_under(object, volumes, config, layer, box), asked);
    REQUIRE_FALSE(fresh.empty());
    OrganicModelUnderCache cache;
    for (int k = 0; k < (layout == 0 ? 3 : 2); ++ k) {
        const Polygons kept = intersection(organic_model_under(object, volumes, config, layer, box, &cache), asked);
        CHECK(diff(kept, offset(fresh, scaled<float>(0.001))).empty());
        CHECK(diff(fresh, offset(kept, scaled<float>(0.001))).empty());
        REQUIRE(layer < cache.layers.size());
        if (k == 0) {
            REQUIRE(top < cache.island_known.size());
            REQUIRE(order[0] < cache.island_known[top].size());
            CHECK(cache.island_known[top][order[0]] == (layout >= 2));
            // The last plate widened whole counts all its points past the part of it near the box, as its cut that far
            // out does, and none farther out than the box around the areas.
            if (layout == 3) {
                CHECK(cache.layers[layer].spent >= far_points + count_points(fine) - 2 * count_points(part));
                CHECK(cache.layers[layer].points < far_points);
            }
        }
    }
    CHECK(cache.layers[layer].found == (layout != 1));
}

TEST_CASE("Organic merges move a branch only as far as the other body covers it", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    Model model;
    Print print;
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    // Up to this distance to the top a body grows by the distance, while the collision radius of a branch beside the
    // model stays behind.
    REQUIRE(config.increase_radius_until_layer >= 20);
    struct Row { const char *name; uint32_t thin_collision, thin_top, thick_collision, thick_top; bool thin_moves; };
    const Row row = GENERATE(
        Row{"both clear of the model", 5, 5, 20, 20, true},
        Row{"both beside the model with equal collision radii", 5, 5, 5, 20, true},
        Row{"the thick body beside the model with the smaller collision radius", 10, 10, 5, 20, false});
    CAPTURE(row.name);
    SupportElementState thin{}, thick{};
    thin.effective_radius_height  = row.thin_collision;
    thin.distance_to_top          = row.thin_top;
    thick.effective_radius_height = row.thick_collision;
    thick.distance_to_top         = row.thick_top;
    const coord_t thin_radius  = support_element_radius(config, thin);
    const coord_t thick_radius = support_element_radius(config, thick);
    REQUIRE(thin_radius < thick_radius);
    // Whichever comes first, the same branch moves: a thin one until the thick one just covers it, a thick one not
    // at all.
    for (const bool thin_first : {true, false}) {
        CAPTURE(thin_first);
        const BranchMergeReach reach = thin_first ? branch_merge_reach(config, thin, thick) :
                                                    branch_merge_reach(config, thick, thin);
        CHECK((reach.first_moves == thin_first) == row.thin_moves);
        CHECK(reach.distance == (row.thin_moves ? thick_radius - thin_radius : 0));
    }
}

TEST_CASE("Organic branches merge where the thicker one covers the thinner one whichever comes first", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    Model model;
    Print print;
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    const BuildVolume bed({Vec2d(0., 0.), Vec2d(200., 0.), Vec2d(200., 200.), Vec2d(0., 200.)}, 200., {}, {});
    TreeModelVolumes volumes(object, bed, config.maximum_move_distance, config.maximum_move_distance_slow, 0,
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        1., 0.,
#endif
        {});
    volumes.precalculate(object, object.layer_count() - 1, [] {});
    // Two branches clear of the model, whose axes may lie anywhere in a circle each. The circles are apart, but a body
    // of the thicker branch in its circle covers the thinner one where that stands: they merge there. Twice as far
    // apart it does not, and they stay two.
    const LayerIndex layer_idx = 40;
    REQUIRE(config.increase_radius_until_layer >= 20);
    SupportElementState thin{}, thick{};
    thin.effective_radius_height  = thin.distance_to_top  = 5;
    thick.effective_radius_height = thick.distance_to_top = 20;
    const coord_t covered = support_element_radius(config, thick) - support_element_radius(config, thin);
    const bool    merges  = GENERATE(true, false);
    CAPTURE(merges, unscaled<double>(covered));
    const Point thin_at  = Point::new_scale(100., 100.);
    const Point thick_at = thin_at + Point(merges ? covered : 2 * covered, coord_t(0));
    for (SupportElementState *state : {&thin, &thick}) {
        state->layer_idx       = layer_idx - 1;
        state->target_height   = state->layer_idx + state->distance_to_top;
        state->to_buildplate   = true;
        state->target_position = state->next_position = state == &thin ? thin_at : thick_at;
    }
    const auto element = [covered](const SupportElementState &state) {
        Polygon circle = make_circle_num_segments(double(covered) / 3., 64);
        circle.translate(state.next_position);
        SupportElementMerging out;
        out.state                 = state;
        out.areas.influence_areas = out.areas.to_bp_areas = out.areas.to_model_areas = { circle };
        out.set_bbox(get_extents(circle));
        return out;
    };
    const Polygons thick_circle = element(thick).areas.to_bp_areas;
    for (const bool thin_first : {true, false}) {
        CAPTURE(thin_first);
        SupportElementMerging into = element(thin_first ? thin : thick), from = element(thin_first ? thick : thin);
        CHECK(merge_influence_areas_two_elements(volumes, config, layer_idx, into, from) == merges);
        if (! merges)
            continue;
        CHECK(support_element_radius(config, into.state) == support_element_radius(config, thick));
        for (const Polygons *areas : {&into.areas.influence_areas, &into.areas.to_bp_areas}) {
            REQUIRE_FALSE(areas->empty());
            CHECK(diff(*areas, offset(thick_circle, float(SCALED_EPSILON))).empty());
        }
    }
}

TEST_CASE("Organic branches of a wide support merge with those within reach of them only", "[TreeSupport][Organic]")
{
    using namespace Slic3r::TreeSupport3D;
    Model model;
    Print print;
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    const BuildVolume bed({Vec2d(0., 0.), Vec2d(200., 0.), Vec2d(200., 200.), Vec2d(0., 200.)}, 200., {}, {});
    TreeModelVolumes volumes(object, bed, config.maximum_move_distance, config.maximum_move_distance_slow, 0,
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        1., 0.,
#endif
        {});
    volumes.precalculate(object, object.layer_count() - 1, [] {});
    const LayerIndex layer_idx = 40;
    REQUIRE(config.increase_radius_until_layer >= 20);
    SupportElementState thin{}, thick{};
    thin.effective_radius_height  = thin.distance_to_top  = 5;
    thick.effective_radius_height = thick.distance_to_top = 20;
    const coord_t covered = support_element_radius(config, thick) - support_element_radius(config, thin);
    // A grid of 12 x 12 places 10 mm apart, by turns a thick branch with a thin one its body covers, though their areas
    // lie apart, a thick branch with a thin one out of its reach, and a chain of a thin, a thick and a thin one.
    std::vector<SupportElementMerging> branches;
    const auto add = [&](SupportElementState state, const Point &at) {
        state.layer_idx       = layer_idx - 1;
        state.target_height   = state.layer_idx + state.distance_to_top;
        state.to_buildplate   = true;
        state.target_position = state.next_position = at;
        Polygon circle = make_circle_num_segments(double(covered) / 3., 64);
        circle.translate(at);
        SupportElementMerging &added = branches.emplace_back();
        added.state                 = state;
        added.areas.influence_areas = added.areas.to_bp_areas = added.areas.to_model_areas = { circle };
        added.parents.emplace_back(int32_t(branches.size() - 1));
        added.set_bbox(get_extents(circle));
    };
    const Point beside(covered, coord_t(0)), apart(2 * covered, coord_t(0));
    std::vector<size_t> expected;
    for (int i = 0; i < 12; ++ i)
        for (int j = 0; j < 12; ++ j) {
            const Point at = Point::new_scale(60. + 10. * i, 60. + 10. * j);
            add(thick, at);
            switch ((i + j) % 3) {
            case 0: add(thin, at + beside); expected.push_back(2); break;
            case 1: add(thin, at + apart); expected.insert(expected.end(), { 1, 1 }); break;
            case 2: add(thin, at + beside); add(thin, at - beside); expected.push_back(3); break;
            }
        }
    const size_t total = branches.size();
    merge_influence_areas(volumes, config, layer_idx, branches, [] {});
    std::vector<size_t>  found;
    std::vector<int32_t> parents;
    for (const SupportElementMerging &branch : branches)
        if (! branch.areas.influence_areas.empty()) {
            found.push_back(branch.parents.size());
            parents.insert(parents.end(), branch.parents.begin(), branch.parents.end());
        }
    std::sort(expected.begin(), expected.end());
    std::sort(found.begin(), found.end());
    std::sort(parents.begin(), parents.end());
    CHECK(found == expected);
    CHECK(parents.size() == total);
    CHECK(std::adjacent_find(parents.begin(), parents.end()) == parents.end());
}

TEST_CASE("Organic repeated propagation keeps influence areas compact while they grow", "[TreeSupport][Network][AreaComplexity]")
{
    using namespace Slic3r::TreeSupport3D;
    const double translation = GENERATE(20., 1000.);
    DynamicPrintConfig settings = organic_tdd::config("hollow");
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    // The branch movement of a 0.02 mm layer at 40 degrees.
    config.maximum_move_distance = 16781;
    config.maximum_move_distance_slow = 8000;
    BuildVolume bed({Vec2d(0., 0.), Vec2d(2000., 0.), Vec2d(2000., 2000.), Vec2d(0., 2000.)}, 200., {}, {});
    TreeModelVolumes volumes(object, bed, config.maximum_move_distance, config.maximum_move_distance_slow, 0,
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        1., 0.,
#endif
        {});
    volumes.precalculate(object, object.layer_count() - 1, [] {});
    SupportElementState state{};
    state.layer_idx = 40;
    state.distance_to_top = state.effective_radius_height = 100;
    state.target_height = state.layer_idx + state.distance_to_top;
    state.to_buildplate = true;
    const Point center = Point::new_scale(translation, translation);
    state.target_position = state.next_position = center;
    const coord_t seed_radius = 10000;
    Polygon circle = make_circle_num_segments(seed_radius, 64);
    circle.translate(center);
    Polygons region{std::move(circle)};
    const coord_t radius = support_element_radius(config, state);
    const AreaIncreaseSettings increase(TreeModelVolumes::AvoidanceType::Fast, config.maximum_move_distance,
                                        false, true, true, true);
    const coord_t step_distance = config.maximum_move_distance + 5;
    for (int step = 1; step <= 32; ++step) {
        CAPTURE(translation, step);
        const coord_t envelope = seed_radius + 1 + step * (step_distance + 2);
        const Polygons swept_box{Polygon{center + Point(-envelope, -envelope), center + Point(envelope, -envelope),
                                        center + Point(envelope, envelope), center + Point(-envelope, envelope)}};
        REQUIRE(intersection(swept_box, volumes.getCollision(radius, state.layer_idx - 1, true)).empty());
        REQUIRE(intersection(swept_box, volumes.getAvoidance(radius, state.layer_idx - 1,
            TreeModelVolumes::AvoidanceType::Fast, false, true)).empty());
        REQUIRE(intersection(swept_box, volumes.getWallRestriction(radius, state.layer_idx, state.use_min_xy_dist)).empty());
        const SupportElement parent(state, Polygons(region));
        Polygons to_bed, to_model, domain;
        const auto accepted = increase_single_area(volumes, config, increase, state.layer_idx, parent,
            region, to_bed, to_model, domain, step_distance);
        REQUIRE(accepted.has_value());
        REQUIRE_FALSE(to_bed.empty());
        CHECK(support_element_radius(config, *accepted) == radius);
        CHECK(contains(to_bed, center));
        // The arc and simplification tolerances remove at most 3/16 of a step,
        // so a diagonal at three quarters of every step stays inside.
        const coord_t diagonal = coord_t(0.75 * double(step_distance) / std::sqrt(2.));
        const Point witness = center + Point(step * diagonal, step * diagonal);
        CHECK(contains(to_bed, witness));
        size_t vertices = 0;
        for (const Polygon &polygon : to_bed) {
            vertices += polygon.points.size();
            for (const Point &point : polygon.points)
                CHECK((point - center).cast<double>().norm() <= double(envelope) + 2.);
        }
        // A round offset at the step's arc tolerance needs this many segments for a
        // full circle; repeated offsets must not accumulate intermediate arcs.
        const double arc_tolerance = double(step_distance) / 16.;
        const size_t circle_resolution = size_t(std::ceil(PI / std::acos(1. - arc_tolerance / double(envelope))));
        CAPTURE(vertices, circle_resolution);
        CHECK(vertices <= 8 * circle_resolution);
        state = *accepted;
        region = std::move(to_bed);
    }
}

// A tip that cannot get its roof layers directly gets them from the slices of its own
// branch. A branch path that leaves a junction sideways also slices the round end of the
// junction's trunk up to the tip's layers; that part stays the trunk's body.
TEST_CASE("Organic recovered tip roofs keep the junction cap out of the roof", "[TreeSupport][Interface][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    DynamicPrintConfig settings = organic_tdd::config("default");
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const TreeSupportSettings config(TreeSupportMeshGroupSettings(object), object.slicing_parameters());
    SupportParameters parameters(object);
    REQUIRE(parameters.has_top_contacts);
    REQUIRE(parameters.num_top_interface_layers == 2);
    const size_t num_layers = 40;
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr contacts(num_layers, nullptr), interfaces(num_layers, nullptr), base_interfaces(num_layers, nullptr);
    InterfacePlacer placer(object.slicing_parameters(), parameters, config, storage, contacts, interfaces, base_interfaces);

    // A junction at layer 27 joins a trunk at the origin; the tip at layer 30 is 1.5 mm to the side
    // and still misses its contact and both interface layers.
    const LayerIndex junction_layer = 27, tip_layer = 30;
    const Point junction_center(0, 0), tip_center = Point::new_scale(1.5, 0.);
    const coord_t cap_radius = scaled<coord_t>(1.5);
    SupportElements elements;
    std::vector<const SupportElement*> path;
    for (LayerIndex layer = junction_layer; layer <= tip_layer; ++layer) {
        SupportElementState state{};
        state.layer_idx = layer;
        state.distance_to_top = state.effective_radius_height = uint32_t(layer == junction_layer ? 300 : tip_layer - layer);
        state.result_on_layer = state.next_position = state.target_position = layer == junction_layer ? junction_center : tip_center;
        state.target_height = tip_layer;
        state.to_buildplate = true;
        if (layer > junction_layer)
            state.set_pending_roof_recovery(uint32_t(layer - junction_layer), uint32_t(tip_layer - layer));
        elements.emplace_back(state, Polygons{});
        path.push_back(&elements.back());
    }
    auto disc = [](const Point &center, coord_t radius) {
        Polygon circle = make_circle_num_segments(radius, 256);
        circle.translate(center);
        return Polygons{std::move(circle)};
    };
    // The cap of the junction's trunk reaches up through every layer of the tip's path.
    std::vector<Polygons> slices;
    for (const SupportElement *el : path)
        slices.push_back(union_(disc(junction_center, cap_radius), disc(el->state.result_on_layer, support_element_radius(config, *el))));

    recover_pending_branch_roofs(placer, path, junction_layer, slices);

    for (LayerIndex layer = junction_layer + 1; layer <= tip_layer; ++layer) {
        CAPTURE(layer);
        const SupportElement &el = *path[size_t(layer - junction_layer)];
        Polygons roof;
        for (const SupportGeneratorLayersPtr *layers : {&contacts, &interfaces, &base_interfaces})
            if (const SupportGeneratorLayer *l = (*layers)[size_t(layer)]; l != nullptr)
                append(roof, l->polygons);
        // The element's own disc becomes roof,
        const Polygons own = disc(tip_center, support_element_radius(config, el));
        CHECK(area(intersection(roof, own)) >= 0.99 * area(own));
        // the far side of the trunk's cap does not
        CHECK(intersection(roof, disc(junction_center, scaled<coord_t>(0.8))).empty());
        // and remains branch body.
        CHECK(contains(slices[size_t(layer - junction_layer)], junction_center));
    }
}

TEST_CASE("Organic annular contacts retain a real opening around an independent inner load", "[TreeSupport][Organic][Control]")
{
    using namespace organic_tdd;
    TriangleMesh mesh = annular_pad();
    CHECK_FALSE(MeshBoolean::cgal::does_self_intersect(mesh));
    const double polygon_factor = 128. * std::sin(2. * PI / 128.) / 2.;
    CHECK_THAT(mesh.volume(), Catch::Matchers::WithinAbs(polygon_factor * (16. - 6.25), 0.001));
    const auto planes = slice_mesh_ex(mesh.its, {6.5f});
    REQUIRE(planes.size() == 1);
    REQUIRE(planes.front().size() == 1);
    CHECK(planes.front().front().contains(Point::new_scale(53.25, 100.)));
    CHECK_FALSE(planes.front().front().contains(Point::new_scale(50., 100.)));
    CHECK(planes.front().front().holes.size() == 1);
}

TEST_CASE("Organic material checks reject absorbed shells and repeated loads above a roof", "[TreeSupport][Organic][Control]")
{
    using namespace organic_tdd;
    const Polygons forbidden = cylinder_forbidden_core(2.5);
    const Bead wall{Point::new_scale(3.89, -0.05), Point::new_scale(3.89, 0.05), 2.5, layer_height, line_width, erSupportMaterial};
    CHECK(intersection(footprint(wall), forbidden).empty());
    Bead inner = wall;
    inner.a.x() = inner.b.x() = scale_(1.5);
    CHECK_FALSE(intersection(footprint(inner), forbidden).empty());
    const Bead repeated_load{Point::new_scale(2.3, 0.), Point::new_scale(2.9, 0.), 2.5, layer_height, line_width, erSupportMaterialInterface};
    CHECK_FALSE(intersection(footprint(repeated_load), forbidden).empty());
    // The same local load is permitted at its actual assigned height.
    CHECK(intersection(footprint(repeated_load), cylinder_forbidden_core(2.)).empty());
    const Polygons skin = diff(Polygons{make_circle_num_segments(scale_(4.), 512)},
                               Polygons{make_circle_num_segments(scale_(4. - line_width), 512)});
    CHECK(cylinder_wall_is_closed(skin));
    const Polygon cut = Contact{3.9, 0., 1., 0.0042}.polygon();
    CHECK_FALSE(cylinder_wall_is_closed(diff(skin, Polygons{cut})));
    const Polygons absorbed = union_(skin, diff(Polygons{make_circle_num_segments(scale_(1.5), 128)},
                                               Polygons{make_circle_num_segments(scale_(1.5 - line_width), 128)}));
    const double reach = layer_height * std::tan(40. * PI / 180.) + line_width + geometry_tolerance;
    CHECK(exterior_step_is_bounded(skin, absorbed, reach));
    CHECK_FALSE(exterior_step_is_bounded(Polygons{make_circle_num_segments(scale_(4.5), 512)}, skin, reach));
}

TEST_CASE("Organic common wall coverage survives interface ownership at a curved edge", "[TreeSupport][Organic][Seam][Regression]")
{
    using namespace organic_tdd;
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    const char *pattern = GENERATE("rectilinear", "spiralinset");
    const auto beads = cylinder_paths(base, false, true, pattern, true);
    for (double z : {1.96, 2.}) {
        CAPTURE(base, pattern, z);
        // The wall is not printed as a dash into a pore of the fill on the wall line, so a pore
        // narrower than half a bead may remain there.
        CHECK(cylinder_wall_is_closed(at_z(beads, z), 0.25 * line_width));
    }
}

TEST_CASE("Organic extended meshes preserve the independently requested free faces", "[TreeSupport][Organic][Control]")
{
    using namespace organic_tdd;
    const std::string name = GENERATE("dense", "ring", "obstacle", "model-root");
    const Fixture input = extended_fixture(name);
    TriangleMesh mesh = input.mesh();
    CAPTURE(name);
    REQUIRE(mesh.volume() > 0.);
    CHECK_FALSE(MeshBoolean::cgal::does_self_intersect(mesh));
    for (const Contact &contact : input.contacts) {
        const auto planes = slice_mesh_ex(mesh.its, {float(contact.bottom_z - 0.01), float(contact.bottom_z + 0.01)});
        REQUIRE(planes.size() == 2);
        const Polygons patch{contact.polygon(0.001)};
        CHECK(intersection(patch, to_polygons(planes[0])).empty());
        CHECK(diff(patch, to_polygons(planes[1])).empty());
    }
}

TEST_CASE("Organic short vertical trees terminate with finite supported contacts", "[TreeSupport][Organic][Limits][Regression]")
{
    using namespace organic_tdd;
    const double bottom = GENERATE(0.3, 0.5);
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    Fixture input{"short-" + std::to_string(bottom), {{50., 100., 2., 2., bottom}}};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"tree_support_branch_angle_organic", 0}, {"tree_support_angle_slow", 0},
                                      {"tree_support_branch_diameter_angle", 0}});
    Print print;
    CAPTURE(bottom, base);
    const auto beads = process(input, base, print, &overrides);
    REQUIRE_FALSE(beads.empty());
    check_contacts(input, beads, print);
    check_anchoring(slices(beads));
}

TEST_CASE("Organic contact and clearance invariants survive placement and thread changes", "[TreeSupport][Organic][Metamorphic][Regression]")
{
    using namespace organic_tdd;
    const int placement = GENERATE(0, 1, 2);
    // On one thread and on four in turn, so that every pair of values comes up.
    const auto [base, turn] = GENERATE(table<const char*, int>(
        { { "default", 0 }, { "rectilinear", 1 }, { "rectilinear-grid", 0 }, { "honeycomb", 1 } }));
    const int threads = (placement + turn) % 2 == 0 ? 1 : 4;
    name_tbb_thread_pool_threads_set_locale();
    const tbb::global_control limit(tbb::global_control::max_allowed_parallelism, size_t(threads));
    Fixture input = fixture("unequal");
    input.name = "placement-" + std::to_string(placement) + "-threads" + std::to_string(threads);
    for (Contact &contact : input.contacts) {
        if (placement == 1) {
            const double x = contact.x;
            contact.x = 50. - (contact.y - 100.);
            contact.y = 100. + (x - 50.);
        } else if (placement == 2) {
            contact.x += 20.;
            contact.y += 10.;
        }
    }
    Print print;
    CAPTURE(placement, threads, base);
    const auto beads = process(input, base, print);
    REQUIRE_FALSE(beads.empty());
    check_contacts(input, beads, print);
    check_model_clearance(*print.objects().front(), slices(beads), 0., false);
}

TEST_CASE("Organic common cylinders do not retain absorbed inner shells or become solid", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    const char *base = GENERATE("default", "rectilinear");
    const auto single = cylinder_paths(base, false, false);
    const auto many = cylinder_paths(base, true, false);
    const Flow flow(float(line_width), float(layer_height), 0.2f);
    const double maximum = cylinder_length_bound(base);
    // A solid fallback exceeds the independently derived chord-and-wall bound.
    CHECK(PI * 16. * layer_height > maximum * flow.mm3_per_mm());
    for (int i = 0; i < 50; ++i) {
        const double z = 1. + i * layer_height;
        CAPTURE(base, z);
        CHECK(bead_length(single, z) <= maximum);
        CHECK(bead_length(many, z) <= maximum);
        CHECK(std::abs(bead_length(single, z) - bead_length(many, z)) <= 12. * flow.spacing());
        if (std::string(base) != "rectilinear") {
            const Polygons core{make_circle_num_segments(scale_(4. - 2.5 * line_width), 256)};
            CHECK(intersection(at_z(many, z), core).empty());
        }
    }
}

// A small roof inside a hollow trunk. Walls-only bases carry nothing under the interior of the
// trunk, so the lowest interface layer of the roof rests on the empty interior.
// Tips are placed in the overhang widened by the tip radius, beside the model. A branch on
// its way down from higher tips can pass there and cover such a tip, so the tip's roof lies
// inside the branch, which continues above the roof as base.
TEST_CASE("Organic roofs do not lie under a branch that continues above them", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    const double slope = GENERATE(10., 15.);
    CAPTURE(slope);
    // A plate sloping up along X: every layer has a thin overhang next to the model.
    Fixture input{"ramp", {}};
    TriangleMesh plate = make_cube(10., 6., 0.8);
    plate.rotate_y(float(-slope * PI / 180.));
    const BoundingBoxf3 box = plate.bounding_box();
    plate.translate(float(45. - box.min.x()), float(97. - box.min.y()), float(3. - box.min.z()));
    input.extra_solids.push_back(std::move(plate));
    Print print;
    // A filled base shows the branch body that continues above a roof.
    const auto beads = process(input, "rectilinear", print);
    std::vector<Bead> interface_beads, base_beads;
    for (const Bead &bead : beads)
        (bead.role == erSupportMaterialInterface ? interface_beads : base_beads).push_back(bead);
    REQUIRE_FALSE(interface_beads.empty());
    std::map<long long, Polygons> bases;
    for (const Slice &slice : slices(base_beads))
        bases[std::llround(slice.z / geometry_tolerance)] = slice.material;
    size_t checked = 0;
    for (const Slice &roof : slices(interface_beads)) {
        const auto above = bases.find(std::llround((roof.z + layer_height) / geometry_tolerance));
        if (above == bases.end())
            continue;
        ++ checked;
        CAPTURE(roof.z);
        // Close the gaps between base lines. A roof reaching outside that body must remain,
        // including a thin edge that can still carry a printable interface line.
        const auto gap = float(scale_(0.1));
        const Polygons body = closing(above->second, gap);
        for (const ExPolygon &part : union_ex(roof.material))
            CHECK_FALSE(diff(to_polygons(part), body).empty());
    }
    CHECK(checked > 0);
}

TEST_CASE("Organic narrow contacts survive a distant continuing branch", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    const double width = GENERATE(.4, .6, .75, 1.);
    const bool remote = GENERATE(false, true);
    CAPTURE(width, remote);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"initial_layer_line_width", .22}, {"raft_first_layer_expansion", 0.}, {"tree_support_tip_diameter", .4},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_branch_angle_organic", 35},
        {"tree_support_branch_diameter_angle", 0}, {"support_top_z_distance", .1}, {"support_bottom_z_distance", .1},
        {"support_interface_top_layers", 2}, {"support_interface_bottom_layers", 2},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}, {"nozzle_diameter", "0.2,0.8"},
        {"line_width", 0.}, {"support_line_width", 0.}, {"support_filament", 2}, {"support_interface_filament", 1},
        {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"printer_extruder_id", "1,2"},
        {"printer_extruder_variant", "Direct Drive Standard,Direct Drive Standard"},
        {"single_extruder_multi_material", 0}, {"filament_map", "1,2"}});
    // Fixed outer posts keep object coordinates identical when the distant overhang is added.
    TriangleMesh mesh = make_cube(1., 1., 4.), post = make_cube(1., 1., 4.);
    mesh.translate(-20.5f, -.5f, 0.f);
    post.translate(19.5f, -.5f, 0.f);
    mesh.merge(post);
    TriangleMesh plate = make_cube(width, 4., .5);
    plate.translate(float(-width / 2.), -2.f, 1.5f);
    mesh.merge(plate);
    if (remote) {
        TriangleMesh overhang = make_cube(5., 5., .5);
        overhang.translate(10.f, -2.5f, 5.f);
        mesh.merge(overhang);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    const auto validation = print.validate();
    INFO(validation.string);
    REQUIRE(validation.string.empty());
    print.process();
    const auto beads = path_beads(*print.get_object(0));
    std::vector<Bead> contacts;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface)
            contacts.push_back(bead);
    const Polygons target{Polygon({Point::new_scale(-width / 2., -2.), Point::new_scale(width / 2., -2.),
        Point::new_scale(width / 2., 2.), Point::new_scale(-width / 2., 2.)})};
    CHECK_FALSE(intersection(at_z(contacts, 1.4), target).empty());
}

TEST_CASE("Organic tips smaller than the minimum roof area carry interfaces at fine layers", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // At 0.02 mm a gentle slope overhangs each layer by a sliver thinner than an interface line, so
    // only the tips can carry its interface. A 0.8 mm tip covers 0.50 mm², less than the minimum roof
    // area of 1 mm², a 1.2 mm tip covers 1.13 mm².
    const std::string shape = GENERATE("plate", "comb", "strip");
    CAPTURE(shape);
    // A slope 2.5 mm long, tilted by 10 degrees, whose underside rises from 1 mm over the bed through some 20 layers.
    // Strips 0.5 mm wide and 0.4 mm apart split the sliver it overhangs on every layer into pieces, as an organic
    // surface does. A lone strip overhangs as small a piece on every layer, as the tip of a horn does.
    TriangleMesh slope;
    if (shape == "plate")
        slope = make_cube(2.5, 2., 0.8);
    else
        for (double y = 0.; y < (shape == "comb" ? 1. : 0.5); y += 0.9) {
            TriangleMesh strip = make_cube(2.5, 0.5, 0.8);
            strip.translate(0.f, float(y), 0.f);
            slope.merge(strip);
        }
    slope.rotate_y(float(-10. * PI / 180.));
    const BoundingBoxf3 box = slope.bounding_box();
    slope.translate(float(45. - box.min.x()), float(97. - box.min.y()), float(1. - box.min.z()));
    const Fixture input{"ramp", {}, {std::move(slope)}};
    auto interface_layers = [&input](double tip) {
        DynamicPrintConfig overrides;
        overrides.set_deserialize_strict({{"layer_height", 0.02}, {"tree_support_tip_diameter", tip}});
        Print print;
        std::set<long long> layers;
        for (const Bead &bead : process(input, "default", print, &overrides))
            if (bead.role == erSupportMaterialInterface)
                layers.insert(std::llround(bead.z / geometry_tolerance));
        return layers;
    };
    const std::set<long long> large = interface_layers(1.2);
    // The interfaces go up the slope: those at its lowest edge, which hangs over nothing, alone would tell little.
    REQUIRE(large.size() > 10);
    const std::set<long long> small = interface_layers(0.8);
    std::vector<long long> missing;
    std::set_difference(large.begin(), large.end(), small.begin(), small.end(), std::back_inserter(missing));
    CAPTURE(large.size(), small.size());
    CHECK(missing.empty());
}

TEST_CASE("Organic interfaces at fine layers bridge no wider than the base pattern between their bodies", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // At Branch Density 20 % tips 0.8 mm across stand 0.88 mm apart under a flat interface, a bridge that does not
    // print at 0.02 mm. Every point of the lowest interface layer is to lie no farther from the material below than a
    // line across the gap of the base, half of that gap plus half a line, but over stretches shorter than a line. At this
    // layer height the gap of a hollow base is one line.
    const std::string base = GENERATE("default", "rectilinear");
    CAPTURE(base);
    // Wide enough for tips at its corners, along its edges and on the lattice inside, and for the trees to stay apart:
    // its corners lie too far from each other for one trunk 1.9 mm high, so tips of different trunks face each other
    // across a gap. The roof under a part over nothing is 0.2 mm wider than the part all round, so along an edge the
    // tips lie 1.59 mm apart, close to the 1.68 mm Branch Density allows. A pad wider than 4.86 mm gets one more along
    // each edge, and narrower gaps. Under the hollow base half of the widening below is enough here, under the filled
    // one it takes all of it.
    const Fixture input{"pad", {{50., 100., 4.6, 4.6, 2.}}};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"layer_height", 0.02}, {"tree_support_tip_diameter", 0.8}, {"tree_support_top_rate", 20}});
    Print print;
    const auto beads = process(input, base.c_str(), print, &overrides);
    const double reach = 0.5 * (unscaled(organic_base_span(*print.objects().front())) + line_width);
    if (base == "default")
        REQUIRE_THAT(reach, Catch::Matchers::WithinAbs(line_width, 1e-5));
    double lowest = std::numeric_limits<double>::max();
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface)
            lowest = std::min(lowest, bead.z);
    REQUIRE(lowest < std::numeric_limits<double>::max());
    Polylines axes;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface && std::abs(bead.z - lowest) <= geometry_tolerance)
            axes.emplace_back(Polyline({bead.a, bead.b}));
    // The longest stretch of that layer farther than reach from the material at z. One shorter than a line bridges
    // nothing: the bead is wider.
    const auto longest_over = [&](const double z) {
        const Polygons material = at_z(beads, z);
        REQUIRE_FALSE(material.empty());
        double longest = 0.;
        for (const Polyline &piece : diff_pl(axes, offset(material, scaled<float>(reach + geometry_tolerance))))
            longest = std::max(longest, unscaled<double>(piece.length()));
        return longest;
    };
    CAPTURE(lowest);
    // The bodies widen toward the interface by two and a half lines at most, by the branch angle a layer. Under these
    // flares the trees leave gaps it would not bridge, so the flares are what holds it. The tips are the same under
    // both bases, and a hollow body leaves its inside open as well, so the filled one tells.
    if (base == "rectilinear") {
        const double angle = print.objects().front()->config().tree_support_branch_angle_organic.value * PI / 180.;
        const double flare = 0.02 * std::ceil(2.5 * line_width / (0.02 * std::tan(angle)));
        CAPTURE(flare);
        REQUIRE(longest_over(lowest - 0.02 - flare) > line_width);
    }
    CHECK(longest_over(lowest - 0.02) < line_width);
    check_anchoring(slices(beads));
}

TEST_CASE("Organic roofs of an overhang a few layers over the bed stand on it", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A pad 0.26 mm over the bed has its contact on the third layer, at 0.18 mm, and three roof layers fill every
    // layer up to it: no branch has room under them. The roofs are to reach the bed, not leave the contact alone over
    // two empty layers, whether the pad is wide enough for a roof of its own or carried by the roofs of single tips.
    const double  size = GENERATE(4., .5);
    CAPTURE(size);
    const Fixture input{"low", {{50., 100., size, size, 0.26}}};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_interface_top_layers", 3}, {"raft_first_layer_density", "90%"}});
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    // Clear of the XY distance at the edges of the wide pad.
    const Polygons inside{input.contacts.front().polygon(size > 2. ? 1. : 0.)};
    for (int layer = 0; layer < 3; ++ layer) {
        const double z = first_layer_height + layer * layer_height;
        CAPTURE(z);
        CHECK_FALSE(intersection(at_z(beads, z), inside).empty());
    }
    // No flange reaches the roof of the wide pad: it prints on the bed as roof.
    if (size > 2.) {
        Polygons roof;
        for (const Bead &bead : beads)
            if (std::abs(bead.z - first_layer_height) <= geometry_tolerance && bead.role == erSupportMaterialInterface)
                append(roof, footprint(bead));
        CHECK(area(intersection(union_(roof), inside)) > .9 * area(inside));
    }
}

TEST_CASE("Organic tips low over the bed leave the first layer to the body they land on", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A pad 0.26 mm over the bed is carried by the roofs of single tips down to the second layer, see the test above,
    // and a pad 0.22 mm over the bed by its contact on the second layer, whose interface layers reach the first. The
    // tips stand a disc of roof and a circle of body on the first layer, and a pad wide enough for a roof of its own
    // has that down to the first layer. Here the pad lies under the middle of a wide one 2 mm over the bed, whose body
    // covers the first layer round it. Roof there would cut the flange, leaving a ring of it round the roof, and the
    // layer above would lie on the sparse roof instead of the flange: the flange prints under the pad, and no roof.
    // So it does with lines 0.5 mm wide leaving 0.1 mm open between them, less than half a line of the roof, 0.22 mm.
    struct Pad { double bottom, size; int density; double first_width; };
    const Pad pad = GENERATE(Pad{ .26, .5, 90, line_width }, Pad{ .22, .5, 90, line_width },
        Pad{ .26, 2., 90, line_width }, Pad{ .26, 2., 80, .5 });
    CAPTURE(pad.bottom, pad.size, pad.density, pad.first_width);
    const Contact low{50., 100., pad.size, pad.size, pad.bottom};
    const Fixture input{"low_on_body", {{50., 100., 6., 6., 2.}, low}};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"raft_first_layer_density", pad.density}, {"raft_first_layer_expansion", 2.},
        {"initial_layer_line_width", pad.first_width}});
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    double roof = 0., roof_under = 0.;
    for (const Bead &bead : beads)
        if (std::abs(bead.z - first_layer_height) <= geometry_tolerance && bead.role == erSupportMaterialInterface) {
            roof += unscaled<double>(Line(bead.a, bead.b).length());
            for (const Polyline &run : intersection_pl(Polylines{ Polyline({ bead.a, bead.b }) },
                     Polygons{low.polygon()}))
                roof_under += unscaled<double>(run.length());
        }
    CHECK_THAT(roof_under, Catch::Matchers::WithinAbs(0., geometry_tolerance));
    CHECK_THAT(roof, Catch::Matchers::WithinAbs(0., geometry_tolerance));
    // The flange of the wide pad takes the low one in: a circle of body of its own reaches 2.6 mm from its middle.
    const ExPolygons first = closing_ex(at_z(beads, first_layer_height), scaled<float>(.1));
    const Point      middle = Point::new_scale(low.x, low.y);
    REQUIRE(std::any_of(first.begin(), first.end(), [&middle](const ExPolygon &part) {
        return part.contains(middle) && get_extents(part).contains(BoundingBox(middle, middle).inflated(scaled(4.)));
    }));
    // The first layer under the low pad prints all the same, as dense as asked for.
    const Polygons under = intersection(at_z(beads, first_layer_height), Polygons{low.polygon()});
    CHECK(area(under) > .01 * pad.density * low.polygon().area());
}

TEST_CASE("Organic tips low over the bed print the first layer under them alone or in a hole of the flange", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // As above, but the flange widens by 0.6 mm only: the body leaves a hole round the low pad wider than that. The
    // tips under the pad stand a circle of body on the bed, which the flange widens round and which takes in their
    // discs of roof: the first layer under the pad prints, alone or in the hole.
    const Contact low{50., 100., .5, .5, 0.26};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"raft_first_layer_expansion", 0.6}});
    const Fixture input = GENERATE_COPY(Fixture{"low_alone", {low}},
        Fixture{"low_in_flange", {{50., 100., 10., 10., 2.}, low}});
    CAPTURE(input.name);
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    const Polygons under = intersection(at_z(beads, first_layer_height), Polygons{low.polygon()});
    CHECK(area(under) > .9 * low.polygon().area());
}

TEST_CASE("Organic tips low over the bed in a row print the first layer the flange leaves farther than its rim", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A shelf 0.26 mm over the bed along a wall is carried by a row of single tips, closer than their width at the top
    // rate set here: the discs of roof under them merge into a strip narrower than two lines of the first layer, 0.7 mm
    // wide here, over the circles of body the tips stand on the bed. The flange of a wide pad reaches the near end of
    // the strip. The first layer prints under the strip to its far end, and the near end is left to the flange: a roof
    // cut out of it there would leave slivers of it.
    Fixture input{"shelf_by_flange", {{49.25, 100., .5, 6., 0.26}, {55., 110., 10., 10., 2.}}};
    TriangleMesh wall = make_cube(3., 8., 3.);
    wall.translate(46.f, 96.f, 0.f);
    input.extra_solids.push_back(std::move(wall));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"initial_layer_line_width", 0.7}, {"tree_support_top_rate", "300%"}});
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    Polygons roof;
    for (const Bead &bead : beads)
        if (std::abs(bead.z - first_layer_height) <= geometry_tolerance && bead.role == erSupportMaterialInterface)
            append(roof, footprint(bead));
    const auto shelf = [](double y0, double y1) {
        return Polygon({Point::new_scale(49., y0), Point::new_scale(49.5, y0), Point::new_scale(49.5, y1),
                        Point::new_scale(49., y1)});
    };
    const Polygon far_end = shelf(97., 99.), near_end = shelf(102.8, 103.);
    CHECK(area(intersection(at_z(beads, first_layer_height), Polygons{far_end})) > .5 * far_end.area());
    CHECK(area(intersection(roof, Polygons{near_end})) < .1 * near_end.area());
}

TEST_CASE("Organic roofs low over the bed stand on the flange that takes in the rim of the disc under them", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // The shelf of the test above at the top rate of the fixture: its tips stand apart, and the flange of the pad
    // covers the disc of roof under the nearest one but for a rim narrower than two lines. The flange takes in that
    // rim: left out, it would leave the roof of the second layer over it standing on nothing. In a first layer gap
    // wider than the shelf, under wider lines of the first layer, the rim keeps off the wall by the gap as the flange
    // does, and the roofs over the gap keep off what it leaves empty.
    const bool   wide_gap    = GENERATE(false, true);
    const double gap         = wide_gap ? .6 : .2;
    const double first_width = wide_gap ? .35 : .22;
    CAPTURE(gap, first_width);
    Fixture input{"shelf_rim", {{49.25, 100., .5, 6., 0.26}, {55., wide_gap ? 106. : 110., 10., 10., 2.}}};
    TriangleMesh wall = make_cube(3., 8., 3.);
    wall.translate(46.f, 96.f, 0.f);
    input.extra_solids.push_back(std::move(wall));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_object_first_layer_gap", gap},
                                      {"initial_layer_line_width", first_width}});
    Print print;
    const auto                   beads        = process(input, "default", print, &overrides);
    const PrintObject           &object       = *print.objects().front();
    const double                 second_layer = first_layer_height + layer_height;
    const std::vector<coordf_t>  floating     = floating_support_islands(object, organic_sliver_area(object));
    CAPTURE(floating);
    CHECK(std::none_of(floating.begin(), floating.end(),
        [second_layer](const coordf_t z) { return std::abs(z - second_layer) <= geometry_tolerance; }));
    // The base of the first layer keeps off the wall by the gap, but for a foot the gap leaves nothing of a line wide,
    // which is kept whole.
    const Polygon wall_box({Point::new_scale(46., 96.), Point::new_scale(49., 96.), Point::new_scale(49., 104.),
                            Point::new_scale(46., 104.)});
    Polylines first_base;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterial && std::abs(bead.z - first_layer_height) <= geometry_tolerance)
            first_base.emplace_back(Polyline({bead.a, bead.b}));
    const double in_gap = unscaled<double>(total_length(intersection_pl(first_base,
        offset(Polygons{wall_box}, scaled<float>(gap)))));
    CHECK(in_gap < first_width);
}

TEST_CASE("Organic roofs low over the bed in the first layer gap stand on the disc of roof under them", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A ledge 0.26 mm over the bed along a wall standing on it is carried by the roofs of single tips down to the
    // second layer, and by the disc of roof under them on the first, see above. The first layer keeps a gap of 0.6 mm
    // from the wall, and the layers over it keep off the gap but where they stand on the first layer: on the disc, as
    // on any roof there, though it is placed after the bodies are done. A ledge wide enough for a roof of its own down
    // to the first layer, all in a gap wider than it, stands on that roof the same way.
    struct Ledge { double width, gap; };
    const Ledge ledge = GENERATE(Ledge{ .5, .6 }, Ledge{ 2., 2.6 });
    CAPTURE(ledge.width, ledge.gap);
    Fixture input{"ledge_by_wall", {{49. + .5 * ledge.width, 100., ledge.width, 2., 0.26}}};
    TriangleMesh wall = make_cube(3., 6., 3.);
    wall.translate(46.f, 97.f, 0.f);
    input.extra_solids.push_back(std::move(wall));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict(
        {{"support_object_first_layer_gap", ledge.gap}, {"raft_first_layer_density", "90%"}});
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    const auto roof_area = [&beads](double z) {
        Polygons roof;
        for (const Bead &bead : beads)
            if (std::abs(bead.z - z) <= geometry_tolerance && bead.role == erSupportMaterialInterface)
                append(roof, footprint(bead));
        return area(union_(roof)) * SCALING_FACTOR * SCALING_FACTOR;
    };
    const double disc = roof_area(first_layer_height);
    REQUIRE(disc > 0.);
    for (int layer = 1; layer < 3; ++ layer) {
        const double z = first_layer_height + layer * layer_height;
        CAPTURE(z);
        CHECK(roof_area(z) > .9 * disc);
    }
    if (ledge.width > 1.)
        return;
    // The tips stand on the bed as well, on a flange that reaches past the disc by its expansion: the bodies do not
    // widen, to half a line past the roof over the disc, for that roof, which the disc holds. On the second layer the
    // disc prints whole, where on the first only the strip of it that the flange leaves open does.
    BoundingBox disc_box, flange_box;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface) {
            if (std::abs(bead.z - first_layer_height - layer_height) <= geometry_tolerance)
                disc_box.merge(get_extents(footprint(bead)));
        } else if (std::abs(bead.z - first_layer_height) <= geometry_tolerance)
            flange_box.merge(get_extents(footprint(bead)));
    REQUIRE(disc_box.defined);
    REQUIRE(flange_box.defined);
    const double expansion = print.objects().front()->config().raft_first_layer_expansion.value;
    const double past      = unscaled<double>(flange_box.max.y() - disc_box.max.y()) - expansion;
    CAPTURE(expansion, past);
    CHECK(past < .25 * line_width);
}

TEST_CASE("Organic roofs low over the bed keep off the first layer gap of the flange that takes in the roof under them", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A ledge 0.26 mm over the bed along a wall standing on it, wide enough for a roof of its own down to the first
    // layer. The flange of a wide pad beside it takes in that roof, and keeps a gap of 0.6 mm from the wall, wider than
    // the XY distance: the roofs over it keep off the gap but for what a branch leans over it a layer, where
    // over a roof on the bed only the XY distance would keep them from the wall.
    Fixture input{"ledge_by_flange", {{50., 100., 2., 4., 0.26}, {56., 100., 10., 10., 2.}}};
    TriangleMesh wall = make_cube(3., 6., 3.);
    wall.translate(46.f, 97.f, 0.f);
    input.extra_solids.push_back(std::move(wall));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_object_first_layer_gap", 0.6}, {"raft_first_layer_density", "90%"},
        {"raft_first_layer_expansion", 2.}});
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    Polylines  second;
    double     roof_on_bed = 0.;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface) {
            if (std::abs(bead.z - first_layer_height) <= geometry_tolerance)
                roof_on_bed += unscaled<double>(Line(bead.a, bead.b).length());
            else if (std::abs(bead.z - first_layer_height - layer_height) <= geometry_tolerance)
                second.emplace_back(Polyline({bead.a, bead.b}));
        }
    CHECK_THAT(roof_on_bed, Catch::Matchers::WithinAbs(0., geometry_tolerance));
    REQUIRE_FALSE(second.empty());
    const double hanging = unscaled<double>(total_length(diff_pl(second, at_z(beads, first_layer_height))));
    CHECK(hanging < line_width);
}

TEST_CASE("Organic roofs low over the bed do not hang between the lines of a sparse flange", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A pad 0.26 mm over the bed, wide enough for a roof of its own down to the first layer, under the middle of a wide
    // one. A line of the roof over the flange, 0.22 mm wide, would hang between the lines of the flange, which leave
    // more than half its width open here: 0.44 mm between lines as wide as it, and 0.21 mm between wider ones at a
    // density that would hold it if they were as wide as it. The roof on the first layer stays, whatever the base.
    struct Flange { const char *density; double width; };
    const Flange flange = GENERATE(Flange{ "30%", .22 }, Flange{ "67%", .5 });
    const char  *base   = GENERATE("default", "rectilinear");
    CAPTURE(base, flange.density, flange.width);
    const Contact low{50., 100., 2., 2., 0.26};
    const Fixture input{"low_on_sparse", {{50., 100., 6., 6., 2.}, low}};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict(
        {{"raft_first_layer_density", flange.density}, {"initial_layer_line_width", flange.width}});
    Print print;
    const auto beads = process(input, base, print, &overrides);
    Polygons   roof, flange_lines;
    for (const Bead &bead : beads)
        if (std::abs(bead.z - first_layer_height) <= geometry_tolerance)
            append(bead.role == erSupportMaterialInterface ? roof : flange_lines, footprint(bead));
    // The flange lies beside the low pad on every side: where it does not reach, the roof prints whatever it holds.
    for (const Point &side : { Point::new_scale(1.2, 0.), Point::new_scale(-1.2, 0.), Point::new_scale(0., 1.2),
             Point::new_scale(0., -1.2) }) {
        Polygon beside = low.polygon();
        beside.translate(side);
        REQUIRE_FALSE(intersection(flange_lines, diff(Polygons{beside}, Polygons{low.polygon()})).empty());
    }
    CHECK(area(intersection(union_(roof), Polygons{low.polygon()})) > .5 * low.polygon().area());
    Polylines  second;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface &&
            std::abs(bead.z - first_layer_height - layer_height) <= geometry_tolerance)
            second.emplace_back(Polyline({bead.a, bead.b}));
    second = intersection_pl(second, Polygons{low.polygon()});
    REQUIRE_FALSE(second.empty());
    double longest = 0.;
    for (const Polyline &piece : diff_pl(second, at_z(beads, first_layer_height)))
        longest = std::max(longest, unscaled<double>(piece.length()));
    CHECK(longest < 2. * line_width);
}

TEST_CASE("Organic tips print the roofs the lines of a sparse interface miss", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // Four steep spikes point down far apart: only their points need support, a single tip each, its roof a disc 0.8 mm
    // across. The lines of the interface, 2.9 mm apart on one grid for the whole layer, miss most of the discs. The
    // support of each point is to end at its contact all the same, not two roof layers below it.
    const std::string pattern = GENERATE("auto", "rectilinear", "rectilinear_interlaced", "grid");
    CAPTURE(pattern);
    Fixture input{"spikes", {}};
    std::vector<Vec2d> points;
    for (int i = 0; i < 2; ++ i)
        for (int j = 0; j < 2; ++ j) {
            points.emplace_back(50. + 8.3 * i + .4 * j, 92. + 8.3 * j - .3 * i);
            TriangleMesh spike = make_cone(2., 4.);
            spike.rotate_x(float(PI));
            spike.translate(float(points.back().x()), float(points.back().y()), float(contact_bottom + 4.));
            input.extra_solids.push_back(std::move(spike));
        }
    DynamicPrintConfig overrides;
    // The line widths go by the nozzle.
    const double height = .2;
    overrides.set_deserialize_strict({{"nozzle_diameter", "0.4"}, {"max_layer_height", "0.3"}, {"layer_height", height},
        {"initial_layer_print_height", height}, {"line_width", 0}, {"initial_layer_line_width", 0},
        {"outer_wall_line_width", 0}, {"inner_wall_line_width", 0}, {"support_line_width", 0},
        {"support_top_z_distance", height}, {"tree_support_tip_diameter", .8}, {"support_interface_spacing", 2.5},
        {"support_interface_pattern", pattern}});
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    for (const Vec2d &point : points) {
        double top = 0.;
        for (const Bead &bead : beads)
            if (Line(bead.a, bead.b).distance_to(Point::new_scale(point.x(), point.y())) < scale_(.5))
                top = std::max(top, bead.z);
        CAPTURE(point.x(), point.y(), top);
        CHECK(contact_bottom - top < 1.5 * height);
    }
}

TEST_CASE("Organic roofs print the outline only of the islands their pattern laid nothing on", "[TreeSupport][Organic][Interface][Regression]")
{
    const Flow flow(.42f, .2f, .4f);
    const auto square = [](double x, double size) {
        return ExPolygon(Polygon({Point::new_scale(x, 0.), Point::new_scale(x + size, 0.),
            Point::new_scale(x + size, size), Point::new_scale(x, size)}));
    };
    // A wide island with a line of the pattern, a narrow one without, and one whose outline would be a dot.
    const ExPolygons islands{square(0., 10.), square(20., .8), square(30., .45)};
    ExtrusionEntityCollection pattern;
    extrusion_entities_append_paths(pattern.entities,
        Polylines{Polyline({Point::new_scale(5., .2), Point::new_scale(5., 9.8)})}, erSupportMaterialInterface,
        flow.mm3_per_mm(), flow.width(), flow.height());
    const Polylines outlines = organic_missed_outlines(islands, pattern, flow);
    REQUIRE(outlines.size() == 1);
    const BoundingBox box = get_extents(outlines.front());
    CHECK_THAT(unscaled<double>(box.min.x()), Catch::Matchers::WithinAbs(20. + .5 * flow.spacing(), .01));
    CHECK_THAT(unscaled<double>(box.max.x()), Catch::Matchers::WithinAbs(20.8 - .5 * flow.spacing(), .01));
    CHECK(unscaled<double>(outlines.front().length()) > 3.5 * (.8 - flow.spacing()));
}

// What the beads of a layer cover but for the round ends of their paths: where a wall goes over from one material to
// the other, cut at the edge of a contact, the round ends of its two parts lie over each other.
static Polygons covered_but_ends(const std::vector<organic_tdd::Bead> &beads, const double z)
{
    using namespace organic_tdd;
    Polygons result;
    Polyline path;
    double   width = 0.;
    const auto add = [&] {
        if (path.size() > 1)
            append(result, offset(path, scaled<float>(width / 2.), jtRound, scale_(geometry_tolerance / 4.),
                                  etOpenButt));
    };
    for (const Bead &bead : beads) {
        if (std::abs(bead.z - z) > geometry_tolerance)
            continue;
        if (path.empty() || path.points.back() != bead.a || width != bead.width) {
            add();
            path.points = { bead.a };
            width       = bead.width;
        }
        path.points.push_back(bead.b);
    }
    add();
    return union_(result);
}

TEST_CASE("Organic base interfaces leave the top contact of their layer to the interface material", "[TreeSupport][Organic][Interface][Material][Regression]")
{
    using namespace organic_tdd;
    // Two ledges side by side, the second one higher by a few layers or by more than the first is thick, with a contact
    // and a base interface under each. The body or the base interface under one ledge reaches into the layer of the
    // contact of the other or its own, where the contact prints alone: the two materials are not to print over each
    // other. With no top Z distance they print side by side as well.
    struct Case { double beside, higher, gap; int top_layers; const char *base; };
    const Case c = GENERATE(Case{ 0., .4, top_gap, 2, "default" }, Case{ .5, .4, top_gap, 2, "default" },
                            Case{ 1., .4, top_gap, 2, "default" }, Case{ 0., 1.5, top_gap, 2, "default" },
                            Case{ 0., 2. * layer_height, 0., 3, "rectilinear" }, Case{ 0., .4, 0., 3, "default" });
    CAPTURE(c.beside, c.higher, c.gap, c.top_layers, c.base);
    // Low over the bed, as only the layers of the contacts matter here.
    const double side = 4., z = 2.;
    const Fixture input{"ledges", {{50., 100., side, side, z},
                                   {50. + side + c.beside, 100., side, side, z + c.higher}}};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_filament", 1}, {"support_interface_filament", 2},
        {"support_interface_top_layers", c.top_layers}, {"support_top_z_distance", c.gap},
        {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    Print print;
    const auto beads = process(input, c.base, print, &overrides);
    std::vector<Bead> base_beads, interface_beads;
    for (const Bead &bead : beads)
        (bead.role == erSupportMaterialInterface ? interface_beads : base_beads).push_back(bead);
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    const auto covered = covered_but_ends;
    double contact_area = 0.;
    size_t with_base    = 0;
    for (const Slice &contact : slices(interface_beads)) {
        contact_area += mm2(contact.material);
        CAPTURE(contact.z);
        const Polygons base_material = covered(base_beads, contact.z);
        if (! base_material.empty())
            ++ with_base;
        // Beads side by side along the outlines of both ledges may overlap by the rounding of their points.
        CHECK(mm2(intersection(base_material, covered(interface_beads, contact.z))) <
              2. * 4. * side * geometry_tolerance);
    }
    // More than half of the two ledges together has a contact: the lower one whole, and the higher one whole where it
    // touches nothing. Where its first layer touches the lower one, its fill is a bridge shorter than the max bridge
    // length, which gets no support, and only its walls have a contact.
    CHECK(contact_area > .5 * 2. * side * side);
    // The base prints on the layer of a contact, where the two could meet.
    REQUIRE(with_base > 0);
}

TEST_CASE("Organic interfaces set to the only filament of their plate have no filament of their own", "[TreeSupport][Organic][Interface][Material][Regression]")
{
    // The object prints with the first filament. The second one is on the plate as its infill, in another object or as
    // a tool change. The current filament, set as 0, may be any of the plate: the first where it has no other.
    enum class Second { No, Infill, Object, ToolChange };
    struct Case { int base, interface; Second second; bool own; };
    const Case c = GENERATE(Case{ 0, 0, Second::No, false }, Case{ 1, 1, Second::No, false },
        Case{ 0, 1, Second::No, false }, Case{ 1, 0, Second::No, false }, Case{ 1, 2, Second::No, true },
        Case{ 0, 2, Second::No, true }, Case{ 2, 0, Second::No, true }, Case{ 2, 2, Second::No, false },
        Case{ 0, 0, Second::Infill, false }, Case{ 0, 1, Second::Infill, true }, Case{ 0, 0, Second::Object, false },
        Case{ 1, 1, Second::Object, false }, Case{ 0, 1, Second::Object, true }, Case{ 1, 0, Second::Object, true },
        Case{ 0, 1, Second::ToolChange, true }, Case{ 1, 0, Second::ToolChange, true });
    CAPTURE(c.base, c.interface, int(c.second));
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_filament", c.base}, {"support_interface_filament", c.interface},
        {"sparse_infill_filament", c.second == Second::Infill ? 2 : 1}, {"filament_diameter", "1.75,1.75"},
        {"filament_colour", "#FF0000;#00FF00"}, {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., 2.)}, print, model, settings, nullptr, false);
    if (c.second == Second::Object) {
        ModelObject *other = model.add_object(*model.objects.front());
        other->instances.front()->set_offset(other->instances.front()->get_offset() + Vec3d(20., 0., 0.));
        other->config.set_key_value("extruder", new ConfigOptionInt(2));
    } else if (c.second == Second::ToolChange)
        model.plates_custom_gcodes[model.curr_plate_index].gcodes = {{1., CustomGCode::ToolChange, 2, {}, {}}};
    print.apply(model, settings);
    CHECK(SupportParameters(*print.get_object(0)).own_interface_filament == c.own);
}

TEST_CASE("Organic supports are generated again where a second filament on the plate may print their base or interface", "[TreeSupport][Organic][Interface][Material][Regression]")
{
    // Interfaces set to the only filament of the plate print with the base, set to the current one. With a second
    // filament on the plate they may not, and the support is laid out for that, the other way round as well. Supports
    // whose base and interfaces both print with the current filament, or in another style, are kept.
    struct Case { int base, interface; const char *style; bool again; };
    const Case c = GENERATE(Case{ 0, 1, "organic", true }, Case{ 1, 0, "organic", true },
        Case{ 0, 0, "organic", false }, Case{ 1, 1, "organic", false }, Case{ 0, 1, "tree_slim", false });
    const bool tool_change = GENERATE(false, true);
    CAPTURE(c.base, c.interface, c.style, tool_change);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", c.style}, {"support_filament", c.base}, {"support_interface_filament", c.interface},
        {"support_on_build_plate_only", 1}, {"filament_diameter", "1.75,1.75"},
        {"filament_colour", "#FF0000;#00FF00"}, {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0},
        {"layer_change_gcode", "G92 E0\n"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., 1.)}, print, model, settings, nullptr, false);
    print.process();
    const auto supported = [&print]() { return print.get_object(0)->is_step_done(posSupportMaterial); };
    REQUIRE(supported());
    auto &gcodes = model.plates_custom_gcodes[model.curr_plate_index].gcodes;
    if (tool_change)
        gcodes = {{.5, CustomGCode::ToolChange, 2, {}, {}}};
    else {
        ModelObject *other = model.add_object(*model.objects.front());
        other->instances.front()->set_offset(other->instances.front()->get_offset() + Vec3d(20., 0., 0.));
        other->config.set_key_value("extruder", new ConfigOptionInt(2));
    }
    print.apply(model, settings);
    CHECK(supported() != c.again);
    print.process();
    REQUIRE(supported());
    if (tool_change)
        gcodes.clear();
    else
        model.delete_object(size_t(1));
    print.apply(model, settings);
    CHECK(supported() != c.again);
}

TEST_CASE("Organic roofs on the bed print the base interface beside the interface of another tip and not under it", "[TreeSupport][Organic][Interface][Material][Regression]")
{
    using namespace organic_tdd;
    // Two ledges side by side along a wall, low over the bed, the second one a layer higher. The roofs of their tips
    // lie on the bed in the first layer gap of the wall, which the flange leaves open: an interface under the first
    // ledge and a base interface under the second, of another filament. Where they overlap, the interface prints, as on
    // the layers above, and what it leaves of the base interface narrower than a line prints with it: the roofs of the
    // second layer lie on the first one.
    const double apart = GENERATE(.25, .5, 1.);
    const char  *base  = GENERATE("default", "rectilinear");
    CAPTURE(apart, base);
    Fixture input{"ledges_by_wall",
        {{49.25, 100. - .5 * apart, .5, apart, .22}, {49.25, 100. + .5 * apart, .5, apart, .26}}};
    TriangleMesh wall = make_cube(3., 6., 3.);
    wall.translate(46.f, 97.f, 0.f);
    input.extra_solids.push_back(std::move(wall));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_object_first_layer_gap", 2.6}, {"raft_first_layer_density", "90%"},
        {"support_filament", 1}, {"support_interface_filament", 2}, {"support_interface_top_layers", 3},
        {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    Print print;
    const auto beads = process(input, base, print, &overrides);
    std::vector<Bead> base_beads, interface_beads;
    for (const Bead &bead : beads)
        (bead.role == erSupportMaterialInterface ? interface_beads : base_beads).push_back(bead);
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    const double   second         = first_layer_height + layer_height;
    const Polygons interface_bed  = covered_but_ends(interface_beads, first_layer_height);
    const Polygons base_bed       = covered_but_ends(base_beads, first_layer_height);
    const Polygons interface_over = covered_but_ends(interface_beads, second);
    REQUIRE(mm2(interface_bed) > .5);
    REQUIRE(mm2(interface_over) > .5);
    CAPTURE(mm2(interface_bed), mm2(base_bed), mm2(interface_over));
    CHECK(mm2(intersection(base_bed, interface_bed)) < .01);
    const double bare = mm2(diff(interface_over,
        offset(union_(interface_bed, base_bed), scaled<float>(.25 * line_width))));
    CHECK(bare < .02 * mm2(interface_over));
}

TEST_CASE("Organic base interfaces leave out the contact and the interface of their layer", "[TreeSupport][Organic][Interface][Material][Regression]")
{
    using namespace organic_tdd;
    // A base interface 6 mm long given with the roofs, a contact over the first third of it and an interface over the
    // second on the same layer: only the last third is the base's to print, with a body on the layer or without. The
    // layer is to come out once, as a layer listed twice would be cut by two threads at a time.
    const bool with_body = GENERATE(false, true);
    CAPTURE(with_body);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"support_interface_top_layers", 3}, {"support_top_z_distance", 0},
        {"nozzle_diameter", "0.2,0.2"}, {"filament_diameter", "1.75,1.75"}, {"support_filament", 1},
        {"support_interface_filament", 2}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters parameters(object);
    REQUIRE(parameters.has_base_interfaces());
    SupportGeneratorLayerStorage storage;
    const auto part = [](const double from, const double to) {
        return Polygon({ Point::new_scale(from, 0.), Point::new_scale(to, 0.), Point::new_scale(to, 4.),
                         Point::new_scale(from, 4.) });
    };
    const auto layer = [&](const SupporLayerType type, const double from, const double to) {
        SupportGeneratorLayer &result = storage.allocate(type);
        result.print_z  = 2.;
        result.height   = layer_height;
        result.bottom_z = result.print_z - result.height;
        result.polygons = { part(from, to) };
        return SupportGeneratorLayersPtr{ &result };
    };
    const SupportGeneratorLayersPtr contacts = layer(SupporLayerType::TopContact, 0., 2.);
    SupportGeneratorLayersPtr interfaces = layer(SupporLayerType::TopInterface, 2., 4.), none,
                              base_interfaces = layer(SupporLayerType::Base, 0., 6.),
                              bodies = with_body ? layer(SupporLayerType::Base, 0., 6.) : none;
    const auto [interface, left] = generate_interface_layers(object.config(), parameters, none, contacts, interfaces,
                                                             base_interfaces, bodies, storage);
    CHECK(interface.size() == 1);
    REQUIRE(left.size() == 1);
    CHECK_THAT(unscaled<double>(unscaled<double>(area(left.front()->polygons))),
               Catch::Matchers::WithinAbs(2. * 4., .001));
    CHECK(intersection(left.front()->polygons, offset(part(0., 4.), - scaled<float>(geometry_tolerance))).empty());
}

TEST_CASE("Organic support lies the same whatever filament prints its interface", "[TreeSupport][Organic][Interface][Material][Regression]")
{
    using namespace organic_tdd;
    // The body of a layer prints round the interface of a pad inside it, 0.4 mm below a wider pad, or beside the one of
    // a ledge 0.4 mm lower. A single interface layer, as another filament takes a base interface under two or more.
    struct Row { bool inside; const char *base; double gap; const char *pattern; };
    const Row row = GENERATE(Row{ true, "rectilinear", top_gap, "concentric" },
                             Row{ false, "rectilinear", 0., "rectilinear" },
                             Row{ false, "default", 0., "concentric" });
    CAPTURE(row.inside, row.base, row.gap, row.pattern);
    const double  z = 2.;
    const Fixture input = row.inside ? Fixture{ "inside", {{50., 100., 2., 2., z}, {50., 100., 8., 8., z + .4}} } :
                                       Fixture{ "ledges", {{50., 100., 4., 4., z}, {54., 100., 4., 4., z + .4}} };
    const auto printed = [&](int interface_filament) {
        DynamicPrintConfig overrides;
        overrides.set_deserialize_strict({{"support_filament", 1}, {"support_interface_filament", interface_filament},
            {"support_interface_top_layers", 1}, {"support_interface_pattern", row.pattern},
            {"support_top_z_distance", row.gap},
            {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
            {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
        Print print;
        return process(input, row.base, print, &overrides);
    };
    const std::vector<Bead> own = printed(1), other = printed(2);
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    for (const ExtrusionRole role : {erSupportMaterial, erSupportMaterialInterface}) {
        CAPTURE(int(role));
        const auto of_role = [role](const std::vector<Bead> &beads) {
            std::vector<Bead> result;
            std::copy_if(beads.begin(), beads.end(), std::back_inserter(result),
                [role](const Bead &bead) { return bead.role == role; });
            return slices(result);
        };
        const std::vector<Slice> expected = of_role(own), actual = of_role(other);
        REQUIRE_FALSE(expected.empty());
        REQUIRE(actual.size() == expected.size());
        double missing = 0., added = 0.;
        for (size_t i = 0; i < expected.size(); ++ i) {
            missing = std::max(missing, mm2(diff(expected[i].material, actual[i].material)));
            added   = std::max(added, mm2(diff(actual[i].material, expected[i].material)));
        }
        CHECK_THAT(missing, Catch::Matchers::WithinAbs(0., .01));
        CHECK_THAT(added, Catch::Matchers::WithinAbs(0., .01));
    }
}

TEST_CASE("Organic tips hold a flat interface up to its edges beside a foot", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // An 8 mm pad 6 mm above the bed stands on a 1.2 mm foot under one corner. Support rests on the bed only, so the
    // avoidance of the foot cuts a notch out of the interface under the pad.
    Fixture input{"foot", {{50., 100., 8., 8.}}};
    TriangleMesh foot = make_cube(1.2, 1.2, contact_bottom);
    foot.translate(46.f, 96.f, 0.f);
    input.extra_solids.push_back(std::move(foot));
    // Tips small and sparse enough to stay apart on their layer, under all of the pad rather than a band at its edges
    // beyond which it could bridge.
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"tree_support_tip_diameter", 0.8}, {"tree_support_top_rate", 20}, {"max_bridge_length", 0}});
    Print print;
    const std::vector<Bead> beads = process(input, "rectilinear", print, &overrides);
    double lowest = std::numeric_limits<double>::max();
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface)
            lowest = std::min(lowest, bead.z);
    REQUIRE(lowest < contact_bottom);
    double below = 0.;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterial && bead.z < lowest - geometry_tolerance)
            below = std::max(below, bead.z);
    REQUIRE(below > 0.);
    CHECK_THAT(lowest - below, Catch::Matchers::WithinAbs(layer_height, geometry_tolerance));
    const Polygons tips = at_z(beads, below);
    Polylines      edges;
    for (const ExPolygon &part : union_ex(at_z(beads, lowest)))
        edges.push_back(to_polyline(part.contour));
    // How far the edges of the lowest interface, its corners too, lie from the tips below it, to 0.01 mm.
    double covered = 4., uncovered = 0.;
    REQUIRE(diff_pl(edges, offset(tips, scaled<float>(covered))).empty());
    while (covered - uncovered > 0.01)
        if (const double reach = (covered + uncovered) / 2.; diff_pl(edges, offset(tips, scaled<float>(reach))).empty())
            covered = reach;
        else
            uncovered = reach;
    const double reach = covered;
    // Branch Density 20 % spaces the tips connect_length = 0.22 mm * 100 / 20 + (0.8 mm - 0.22 mm) = 1.68 mm apart. Along
    // the edges they lie at most that far apart, half a line inside, so every point of an edge lies within half of it of
    // the centre of a tip of radius 0.4 mm, give or take a line for the beads.
    const double spacing = 0.22 * 100. / 20. + (0.8 - 0.22);
    CAPTURE(reach);
    CHECK(reach <= spacing / 2. - 0.4 + line_width);
}

TEST_CASE("Organic support islands standing on nothing are found on the extrusions", "[TreeSupport][Organic][Material]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters parameters(object);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases;
    const SupportGeneratorLayersPtr none;
    auto disc = [](double x, double y, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 128);
        circle.translate(Point::new_scale(x, y));
        return circle;
    };
    // Beside the model, a trunk standing on the bed, a branch starting in the air at layer 20 and a speck in the air at
    // layer 10, smaller than a bead a millimetre long.
    for (int i = 0; i < 30; ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.bottom_z = i * layer_height;
        layer.print_z = layer.bottom_z + layer_height;
        layer.height = layer_height;
        layer.polygons.push_back(disc(-6., 0., 2.));
        if (i >= 20)
            layer.polygons.push_back(disc(6., 0., 1.));
        if (i == 10)
            layer.polygons.push_back(disc(0., 6., .2));
        bases.push_back(&layer);
    }
    generate_support_layers(object, none, none, none, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(), none, none,
                               none, bases, none, none);
    // Only the lowest layer of the branch stands on nothing; the layers above it stand on it. Each island is found at the
    // height of its layer, for the warning to tell where to look.
    const std::vector<coordf_t> all = floating_support_islands(object, 0.);
    REQUIRE(all.size() == 2);
    CHECK_THAT(all.front(), Catch::Matchers::WithinAbs(11 * layer_height, 1e-6));
    CHECK_THAT(all.back(), Catch::Matchers::WithinAbs(21 * layer_height, 1e-6));
    const std::vector<coordf_t> large = floating_support_islands(object, scaled<double>(1.) * scaled<double>(line_width));
    REQUIRE(large.size() == 1);
    CHECK_THAT(large.front(), Catch::Matchers::WithinAbs(21 * layer_height, 1e-6));
}

TEST_CASE("The first layer of Organic supports widens by the raft expansion without spikes at sharp corners", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    const double expansion = 3.;
    settings.set_deserialize_strict({{"raft_layers", "0"}, {"raft_first_layer_expansion", "3"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters    parameters(object);
    const SlicingParameters   &slicing = object.slicing_parameters();
    SupportGeneratorLayerStorage storage;
    const SupportGeneratorLayersPtr none;
    // The foot of a body with a corner of 50 degrees, away from the model. A mitered offset moves such a corner
    // 1 / sin(25 deg), 2.4 times, as far as an edge on every step of the widening.
    const Polygon foot({ Point::new_scale(10., -2.), Point::new_scale(10. + 2. / std::tan(PI * 25. / 180.), 0.), Point::new_scale(10., 2.) });
    SupportGeneratorLayer &base = storage.allocate(SupporLayerType::Base);
    base.bottom_z = 0.;
    base.print_z  = slicing.first_print_layer_height;
    base.height   = slicing.first_print_layer_height;
    base.polygons = { foot };
    generate_raft_base(object, parameters, slicing, none, none, none, SupportGeneratorLayersPtr{ &base }, storage);
    // Widened all around by the expansion, as a rounded offset, and no farther.
    CHECK(area(base.polygons) > area(offset(foot, scaled<float>(0.9 * expansion), jtRound, scaled<double>(0.01))));
    CHECK(diff(base.polygons, offset(foot, scaled<float>(expansion + 0.05), jtRound, scaled<double>(0.01))).empty());
}

TEST_CASE("Organic support beside the model on the bed stands on its first layer kept off the model by the first layer gap", "[TreeSupport][Organic][Regression]")
{
    // A stem 3 mm square standing stem mm high on the bed under a square frustum widening going up by run mm on every
    // side over height mm: a shallow overhang right over the foot of the model. The support under it comes within the
    // least XY distance of the stem, half a line, but its first layer keeps the first layer gap, 0.4 mm, from the
    // model, see generate_raft_base(). Each of the layers above stands on the one below: no bead of them within the gap
    // round the foot of the model lies over nothing.
    using namespace organic_tdd;
    struct Shape { double stem, run, height; };
    const Shape shape = GENERATE(Shape{ .2, 1.5, .3 }, Shape{ .4, 1., .3 });
    CAPTURE(shape.stem, shape.run, shape.height);
    const double gap = .4;
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"support_object_xy_distance", .8}, {"support_object_first_layer_gap", gap},
        {"raft_first_layer_expansion", 2.}});
    const float b = 1.5f, t = float(1.5 + shape.run), s = float(shape.stem), h = float(shape.stem + shape.height);
    indexed_triangle_set frustum;
    frustum.vertices = { { -b, -b, s }, { b, -b, s }, { b, b, s }, { -b, b, s },
                         { -t, -t, h }, { t, -t, h }, { t, t, h }, { -t, t, h } };
    frustum.indices  = { { 0, 2, 1 }, { 0, 3, 2 }, { 4, 5, 6 }, { 4, 6, 7 }, { 0, 1, 5 }, { 0, 5, 4 }, { 1, 2, 6 },
                         { 1, 6, 5 }, { 2, 3, 7 }, { 2, 7, 6 }, { 3, 0, 4 }, { 3, 4, 7 } };
    TriangleMesh mesh(std::move(frustum));
    TriangleMesh foot = make_cube(3., 3., shape.stem);
    foot.translate(-1.5f, -1.5f, 0.f);
    mesh.merge(foot);
    mesh.translate(100.f, 100.f, 0.f);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    print.process();
    const PrintObject &object = *print.get_object(0);
    const Polygons     stem   = to_polygons(object.layers().front()->lslices);
    REQUIRE(! stem.empty());
    const Polygons kept = offset(stem, scaled<float>(gap));
    const std::vector<Bead> beads = path_beads(object);
    // By layer going up from the first, the material its beads print.
    std::vector<Polygons> material(4);
    for (const Bead &bead : beads)
        if (const int layer = int(std::lround((bead.z - first_layer_height) / layer_height)); layer >= 0 && layer < 4)
            append(material[layer], footprint(bead));
    REQUIRE(! material.front().empty());
    // The support of the layers checked comes up to the foot of the model, a line beyond the gap at most.
    const Polygons beside = offset(kept, scaled<float>(line_width));
    for (size_t layer = 1; layer < material.size(); ++ layer) {
        CAPTURE(layer);
        CHECK(! intersection(material[layer], beside).empty());
    }
    // By layer, what the beads of the layer above may lie on.
    std::vector<Polygons> held;
    for (size_t layer = 0; layer + 1 < material.size(); ++ layer)
        held.push_back(offset(union_(material[layer]), scaled<float>(geometry_tolerance)));
    double hanging = 0.;
    for (const Bead &bead : beads)
        if (const int layer = int(std::lround((bead.z - first_layer_height) / layer_height)); layer >= 1 && layer < 4)
            for (const Polyline &run :
                 diff_pl(intersection_pl(Polylines{ Polyline({ bead.a, bead.b }) }, kept), held[layer - 1]))
                hanging += unscaled<double>(run.length());
    CHECK(hanging < .05);
    // Nor does the warning find anything standing on nothing there.
    for (const coordf_t z : floating_support_islands(object, 0.))
        CHECK(z > first_layer_height + 3. * layer_height + EPSILON);
}

TEST_CASE("Organic roofs keep off the first layer gap over a roof on the bed too narrow to print", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // Two islands of roof lie on the bed within the first layer gap of the model, with the same islands on the layers
    // above: a disc, which prints, and beside it a strip. The fill takes a strip narrower than its spacing in to
    // nothing: it holds nothing over it, unless the flange prints it as a rim.
    // The width of the strip in lines.
    struct Case { double width; bool rim, kept; };
    const auto [width, rim, kept] = GENERATE(Case{.7, false, false}, Case{.7, true, true}, Case{1.5, false, true});
    CAPTURE(width, rim);
    const size_t count = 5;
    const auto   rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                        Point::new_scale(x0, y1)});
    };
    const Polygons model{ rectangle(-4., -4., 0., 4.) };
    Polygons       disc{ make_circle_num_segments(scale_(.8), 64) };
    disc.front().translate(Point::new_scale(1.5, -1.));
    const Polygons strip{ rectangle(1., 1., 2.5, 1. + width * line_width) };
    SupportGeneratorLayerStorage           storage;
    SupportGeneratorLayersPtr              bodies(count, nullptr);
    std::vector<SupportGeneratorLayersPtr> roof_layers(count);
    std::vector<Polygons>                  roofs(count);
    for (size_t i = 1; i < count; ++ i) {
        SupportGeneratorLayer &roof = storage.allocate(SupporLayerType::TopInterface);
        roof.bottom_z = i * layer_height;
        roof.print_z  = roof.bottom_z + layer_height;
        roof.height   = layer_height;
        roof.polygons = union_(disc, strip);
        roof_layers[i].push_back(&roof);
        roofs[i] = roof.polygons;
    }
    roofs.front() = rim ? disc : union_(disc, strip);
    const Polygons on_bed = roofs.front();
    TreeSupport3D::organic_keep_off_first_layer_gap(bodies, roof_layers, roofs, rim ? strip : Polygons{}, model,
        scaled<coord_t>(3.), scaled<coord_t>(line_width), scaled<coord_t>(.2), scaled<coord_t>(line_width),
        scaled<coord_t>(layer_height), 0, true);
    CHECK(diff(on_bed, roofs.front()).empty());
    for (size_t i = 1; i < count; ++ i) {
        CAPTURE(i);
        CHECK(intersection(roofs[i], strip).empty() == ! kept);
        CHECK(intersection(roof_layers[i].front()->polygons, strip).empty() == ! kept);
        CHECK(diff(disc, offset(roofs[i], scaled<float>(.001))).empty());
    }
}

TEST_CASE("Organic supports in a hole narrower than the first layer gap leaves stand on the bed", "[TreeSupport][Organic][Regression]")
{
    // A frame round a hole 5 mm square under a lid. The gap of the first layer, 3 mm, takes in the whole hole, and is
    // crossed by the reach of the support only 2.4 mm up: the support in the hole ends below that or above it. Its foot
    // prints on the bed, off the frame by half a line, and nothing of the support starts in the air.
    using namespace organic_tdd;
    const double height = GENERATE(1., 5.);
    const char  *base   = GENERATE("default", "rectilinear-grid");
    CAPTURE(height, base);
    DynamicPrintConfig settings = config(base);
    settings.set_deserialize_strict({{"support_object_first_layer_gap", 3.}, {"raft_first_layer_expansion", 2.},
        {"max_bridge_length", 0.}});
    TriangleMesh mesh = make_cube(10., 10., 1.);
    mesh.translate(95.f, 95.f, float(height));
    struct Side { double x, y, width, depth; };
    for (const Side &wall : { Side{ 95., 95., 10., 2.5 }, Side{ 95., 102.5, 10., 2.5 }, Side{ 95., 97.5, 2.5, 5. },
             Side{ 102.5, 97.5, 2.5, 5. } }) {
        TriangleMesh side = make_cube(wall.width, wall.depth, height);
        side.translate(float(wall.x), float(wall.y), 0.f);
        mesh.merge(side);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    print.process();
    const PrintObject &object = *print.get_object(0);
    REQUIRE(object.layers().front()->lslices.size() == 1);
    REQUIRE(object.layers().front()->lslices.front().holes.size() == 1);
    Polygon hole = object.layers().front()->lslices.front().holes.front();
    hole.reverse();
    Polygons first, top;
    for (const Bead &bead : path_beads(object))
        if (std::abs(bead.z - first_layer_height) <= geometry_tolerance)
            append(first, footprint(bead));
        else if (bead.z > height - 4. * layer_height)
            append(top, footprint(bead));
    REQUIRE_FALSE(intersection(top, Polygons{hole}).empty());
    first = intersection(union_(first), Polygons{hole});
    CHECK(area(first) * SCALING_FACTOR * SCALING_FACTOR > 1.);
    CHECK(diff(first, offset(Polygons{hole}, - scaled<float>(.45 * line_width))).empty());
    CHECK(floating_support_islands(object, organic_sliver_area(object)).empty());
}

TEST_CASE("The first raft layer under Organic supports keeps the square corners of the raft under the model", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    const double expansion = 2.;
    settings.set_deserialize_strict({{"raft_layers", "3"}, {"raft_first_layer_expansion", "2"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters    parameters(object);
    const SlicingParameters   &slicing = object.slicing_parameters();
    REQUIRE(slicing.raft_layers() > 1);
    SupportGeneratorLayerStorage storage;
    const SupportGeneratorLayersPtr none;
    // The raft under a square part of the model, as with supports off, and the foot of an Organic body standing on the
    // bed beside it, with a corner of 50 degrees.
    const Polygon square({ Point::new_scale(-14., -2.), Point::new_scale(-10., -2.), Point::new_scale(-10., 2.), Point::new_scale(-14., 2.) });
    SupportGeneratorLayer &contact = storage.allocate(SupporLayerType::TopContact);
    contact.print_z  = slicing.raft_contact_top_z;
    contact.height   = slicing.contact_raft_layer_height;
    contact.bottom_z = contact.print_z - contact.height;
    contact.polygons = { square };
    const Polygon foot({ Point::new_scale(10., -2.), Point::new_scale(10. + 2. / std::tan(PI * 25. / 180.), 0.), Point::new_scale(10., 2.) });
    SupportGeneratorLayer &base = storage.allocate(SupporLayerType::Base);
    base.bottom_z = 0.;
    base.print_z  = slicing.first_print_layer_height;
    base.height   = slicing.first_print_layer_height;
    base.polygons = { foot };
    const SupportGeneratorLayersPtr raft = generate_raft_base(object, parameters, slicing, SupportGeneratorLayersPtr{ &contact }, none, none,
        SupportGeneratorLayersPtr{ &base }, storage);
    REQUIRE_FALSE(raft.empty());
    REQUIRE_THAT(raft.front()->print_z, Catch::Matchers::WithinAbs(slicing.first_print_layer_height, EPSILON));
    const Polygons &first = raft.front()->polygons;
    // The raft widens by the expansion as under other supports: half a millimetre squared off its corners, the rest
    // mitered, which leaves them cut square across. A point 1.95 mm out of one edge of a corner and 0.8 mm out of the
    // other, 2.1 mm from it, lies on the raft; a round widening would leave it out.
    CHECK(contains(first, Point::new_scale(-10. + 1.95, 2. + .8)));
    // The foot of the body widens round, with no spike at its sharp corner.
    CHECK(diff(intersection(first, Polygons{ BoundingBox(Point::new_scale(0., -20.), Point::new_scale(40., 20.)).polygon() }),
        offset(foot, scaled<float>(expansion + 0.05), jtRound, scaled<double>(0.01))).empty());
}

TEST_CASE("Organic support walls chosen by area do not add a second wall over a body of one wall", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"tree_support_wall_count", "0"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters      parameters(object);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr    bases;
    const SupportGeneratorLayersPtr none;
    // A trunk beside the model whose area swings around the one that takes a second wall, pi 2.5 mm squared, from layer
    // to layer, measured half a line inside it, where the first wall lies: the radius alternates between 2.59 and 2.63 mm.
    const int layers = 12;
    for (int i = 0; i < layers; ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.bottom_z = i == 0 ? 0. : first_layer_height + (i - 1) * layer_height;
        layer.print_z  = first_layer_height + i * layer_height;
        layer.height   = layer.print_z - layer.bottom_z;
        Polygon trunk = make_circle_num_segments(scale_(i % 2 == 0 ? 2.59 : 2.63), 256);
        trunk.translate(Point::new_scale(-8., 0.));
        layer.polygons.push_back(trunk);
        bases.push_back(&layer);
    }
    generate_support_layers(object, none, none, none, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(), none, none,
                               none, bases, none, none);
    REQUIRE(object.support_layers().size() == size_t(layers));
    // Above the first layer, which prints all of the trunk, and the layer on it, no wall prints in the air: a second wall
    // over the inside of a trunk of one wall would hang along all of its 14 mm.
    for (int i = 3; i < layers; ++i) {
        Polygons below;
        for (const ExtrusionEntity *entity : object.support_layers()[i - 1]->support_fills.entities)
            for_each_extrusion_path(*entity, [&below](const ExtrusionPath &path) {
                polygons_append(below, organic_bead(path.as_polyline(), scale_(path.width)));
            });
        Polylines axes;
        for (const ExtrusionEntity *entity : object.support_layers()[i]->support_fills.entities)
            for_each_extrusion_path(*entity, [&axes](const ExtrusionPath &path) { axes.emplace_back(path.as_polyline()); });
        CAPTURE(i);
        CHECK(total_length(diff_pl(axes, union_(below))) < scaled<double>(0.01));
    }
}

TEST_CASE("Organic support trunks on the model start a second wall as those on the bed do", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"tree_support_wall_count", "0"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters      parameters(object);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr    bases;
    // Beside a thin trunk on the bed, a trunk wide enough for two walls from a layer up: on the model, with no body
    // below, or over a body of one wall, inside which a second one would print in the air.
    const bool on_model = GENERATE(true, false);
    CAPTURE(on_model);
    const int first = 4, layers = 9;
    for (int i = 0; i < layers; ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.bottom_z = i == 0 ? 0. : first_layer_height + (i - 1) * layer_height;
        layer.print_z  = first_layer_height + i * layer_height;
        layer.height   = layer.print_z - layer.bottom_z;
        layer.polygons.push_back(make_circle_num_segments(scale_(1.), 64));
        layer.polygons.back().translate(Point::new_scale(-8., 0.));
        if (i >= first || ! on_model) {
            layer.polygons.push_back(make_circle_num_segments(scale_(i >= first ? 3. : 2.), 128));
            layer.polygons.back().translate(Point::new_scale(8., 0.));
        }
        bases.push_back(&layer);
    }
    organic_mark_double_walls(bases, parameters, {});
    for (int i = 0; i < layers; ++i) {
        CAPTURE(i);
        CHECK(bases[i]->double_walls.empty() == (i < first || ! on_model));
    }
}

TEST_CASE("Organic support trunks print two walls where they are wide and one where they are thin", "[TreeSupport][Organic]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"tree_support_wall_count", "0"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters      parameters(object);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr    bases;
    const SupportGeneratorLayersPtr none;
    // Two trunks on the bed, one on each side of the model, wide enough for a second wall and too thin for one.
    const int    layers = 6;
    const double wide = 3., thin = 1.2;
    for (int i = 0; i < layers; ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.bottom_z = i == 0 ? 0. : first_layer_height + (i - 1) * layer_height;
        layer.print_z  = first_layer_height + i * layer_height;
        layer.height   = layer.print_z - layer.bottom_z;
        for (const double radius : { wide, thin }) {
            layer.polygons.push_back(make_circle_num_segments(scale_(radius), 128));
            layer.polygons.back().translate(Point::new_scale(radius == wide ? -8. : 8., 0.));
        }
        bases.push_back(&layer);
    }
    generate_support_layers(object, none, none, none, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(), none,
                               none, none, bases, none, none);
    REQUIRE(object.support_layers().size() == size_t(layers));
    // The walls run half a line and a line and a half inside the outline. The first layer prints all of a trunk.
    const double width = unscaled<double>(parameters.support_material_flow.scaled_width());
    for (int i = 1; i < layers; ++i) {
        double on_wide = 0., on_thin = 0.;
        for (const ExtrusionEntity *entity : object.support_layers()[i]->support_fills.entities)
            for_each_extrusion_path(*entity, [&on_wide, &on_thin](const ExtrusionPath &path) {
                (path.first_point().x() < 0 ? on_wide : on_thin) += unscaled<double>(path.length());
            });
        CAPTURE(i, width);
        CHECK_THAT(on_wide, Catch::Matchers::WithinRel(2. * PI * (2. * wide - 2. * width), 0.02));
        CHECK_THAT(on_thin, Catch::Matchers::WithinRel(2. * PI * (thin - 0.5 * width), 0.02));
    }
}

TEST_CASE("Organic second walls go on over the second walls right below them only", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"tree_support_wall_count", "0"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters parameters(object);
    // Many bodies side by side, each growing or narrowing by a part of a line a layer. The axis of a second wall lies
    // on the bead below, half a line wide to either side, or beside it. The first two layers stand on the bed and on
    // the first layer, which prints all of a body, so each of them starts one.
    const double              width  = unscaled<double>(parameters.support_material_flow.scaled_width());
    const std::vector<double> growth = { 0.4, -0.4, 0.7, -0.7, 0. };
    constexpr int             layers = 6, bodies = 35;
    const auto at = [](const int k) { return Point::new_scale(-40. + 13. * (k % 7), -30. + 13. * (k / 7)); };
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr    bases;
    for (int i = 0; i < layers; ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.bottom_z = i == 0 ? 0. : first_layer_height + (i - 1) * layer_height;
        layer.print_z  = first_layer_height + i * layer_height;
        layer.height   = layer.print_z - layer.bottom_z;
        for (int k = 0; k < bodies; ++k) {
            layer.polygons.push_back(make_circle_num_segments(scale_(4.5 + i * growth[k % growth.size()] * width), 97));
            layer.polygons.back().translate(at(k));
        }
        bases.push_back(&layer);
    }
    organic_mark_double_walls(bases, parameters, {});
    for (int i = 0; i < layers; ++i)
        for (int k = 0; k < bodies; ++k) {
            Polygon middle = make_circle_num_segments(scale_(1.), 16);
            middle.translate(at(k));
            const bool marked = ! intersection(bases[i]->double_walls, Polygons{ middle }).empty();
            CAPTURE(i, k, growth[k % growth.size()]);
            CHECK(marked == (i < 2 || std::abs(growth[k % growth.size()]) < 0.5));
        }
}

TEST_CASE("Organic bodies beside the raft contact do not widen under it", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    // A pad over the edge of the raft contact, which reaches 1.5 mm out of a post beside it: the body under the pad
    // goes down through the raft. The raft holds its contact, though it is laid once the bodies are done, so the body
    // goes on as wide under the contact as it is over it.
    const bool on_model = GENERATE(false, true);
    CAPTURE(on_model);
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"raft_layers", 3}, {"raft_expansion", 1.5}, {"raft_first_layer_expansion", 0.},
        {"support_on_build_plate_only", on_model ? 0 : 1}, {"tree_support_branch_diameter_angle", 0}});
    Print print;
    const Fixture input{"raft-contact-side", {{43., 100.5, 2., 2., 6.}}, {}};
    REQUIRE_FALSE(process(input, "default", print, &overrides).empty());
    const PrintObject &object  = *print.objects().front();
    const double       contact = object.slicing_parameters().raft_contact_top_z;
    // The left end of the base, which is the body alone but on the first layer, by layer.
    std::map<double, double> left;
    for (const Bead &bead : path_beads(object))
        if (bead.role == erSupportMaterial && bead.z > first_layer_height + EPSILON) {
            const double x = unscaled<double>(std::min(bead.a.x(), bead.b.x())) - .5 * bead.width;
            const auto   it = left.emplace(bead.z, x).first;
            it->second = std::min(it->second, x);
        }
    const auto over = left.upper_bound(contact + EPSILON);
    REQUIRE(over != left.end());
    size_t below = 0;
    for (const auto &[z, x] : left)
        if (z < contact - EPSILON) {
            CAPTURE(z, x, over->first, over->second);
            CHECK(x > over->second - .5 * line_width);
            ++ below;
        }
    CHECK(below > 0);
}

TEST_CASE("Organic support walls through a raft add no second wall over a raft layer of one wall", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"raft_layers", 4}, {"raft_first_layer_expansion", 0.}, {"raft_expansion", 1.},
        {"layer_height", .1}, {"initial_layer_print_height", .1}, {"tree_support_wall_count", 0},
        {"tree_support_branch_angle_organic", 0}, {"tree_support_branch_diameter_angle", 0},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // The model and its raft contact lie well away from the trunk.
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    const SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    REQUIRE(tree.raft_layers.size() >= 3);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops;
    const SupportGeneratorLayersPtr none;
    // A trunk through the raft whose area, measured half a line inside it, takes a second wall on the first two layers,
    // standing on the bed, and drops under that area from the third, a raft layer, up: the radius goes from 2.63 to 2.59 mm.
    const size_t count = tree.raft_layers.size() + 4;
    for (size_t i = 0; i < count; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = { make_circle_num_segments(scale_(i < 2 ? 2.63 : 2.59), 256) };
        bases.push_back(&layer);
    }
    size_t contact = tree.raft_layers.size() - 1;
    while (contact > 0 && tree.raft_layers[contact] > sp.raft_contact_top_z + EPSILON)
        -- contact;
    auto &roof = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, contact);
    roof.polygons = offset(to_polygons(object.layers().front()->lslices), scale_(1.));
    tops.push_back(&roof);
    auto raft = generate_raft_base(object, params, sp, tops, none, none, bases, storage);
    generate_support_layers(object, raft, none, tops, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, raft, none, tops, bases, none, none);
    REQUIRE(object.support_layers().size() == count);
    // Above the first layer and the layer on it, no wall of the trunk prints in the air, in the raft or above it: a second
    // wall over the inside of a layer of one wall would hang along all of its 14 mm.
    const Polygons trunk{ make_circle_num_segments(scale_(3.), 256) };
    auto trunk_paths = [&](size_t i, auto &&visit) {
        for_each_extrusion_path(object.support_layers()[i]->support_fills, [&](const ExtrusionPath &path) {
            for (const Polyline &axis : intersection_pl(Polylines{ path.as_polyline() }, trunk))
                visit(axis, path.width);
        });
    };
    for (size_t i = 2; i < count; ++ i) {
        Polygons below;
        trunk_paths(i - 1, [&below](const Polyline &axis, double width) { polygons_append(below, organic_bead(axis, scale_(width))); });
        Polylines axes;
        trunk_paths(i, [&axes](const Polyline &axis, double) { axes.push_back(axis); });
        CAPTURE(i, object.support_layers()[i]->print_z);
        REQUIRE_FALSE(axes.empty());
        CHECK(total_length(diff_pl(axes, union_(below))) < scaled<double>(0.01));
    }
}

TEST_CASE("Organic walls start their seams without an anchor over the inside of a hollow body", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    // The walls chosen by area.
    settings.set_deserialize_strict({{"tree_support_wall_count", "0"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters parameters(object);
    REQUIRE(parameters.support_style == smsTreeOrganic);
    const Flow flow(float(line_width), float(layer_height), 0.2f);
    // A body of one wall and one of two, chosen by area: a second one half a line inside a body pi 2.5 mm squared.
    // Inside its innermost wall a hollow body prints nothing, but a tree where one stands: a seam anchor turning in a line
    // off that wall, as along an infill, would print a hook in the air whose end nothing holds up.
    const double radius = GENERATE(1.2, 3.);
    const int    walls  = radius < 2.6 ? 1 : 2;
    CAPTURE(radius, walls);
    const Polygons body{ make_circle_num_segments(scale_(radius), 256) };
    ExtrusionEntitiesPtr paths;
    tree_supports_generate_paths(paths, body, flow, parameters);
    const ScopeGuard release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    Polylines axes;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&axes](const ExtrusionPath &path) { axes.emplace_back(path.as_polyline()); });
    REQUIRE(axes.size() == size_t(walls));
    // The first wall lies half a line inside the outline, the second a line inside the first.
    CHECK(total_length(intersection_pl(axes, offset(body, - scaled<float>((walls - 0.25) * line_width)))) < scaled<double>(0.01));
}

TEST_CASE("Organic inner trees grown into one leave no gap wider than a line inside", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    const Flow    flow(float(line_width), float(layer_height), 0.2f);
    const coord_t width = flow.scaled_width();
    // Seven trees overlapping on a hexagonal lattice, as a lattice of tips under a load grows them. A loop round their union
    // alone would leave its middle open, where what the layer above prints over it, a solid part or a wall, hangs.
    const double radius = GENERATE(0.3, 0.45);
    CAPTURE(radius);
    Polygons discs;
    for (int i = -1; i < 6; ++ i) {
        Polygon disc = make_circle_num_segments(scale_(radius), 64);
        if (i >= 0)
            disc.translate(Point::new_scale(1.5 * radius * std::cos(i * PI / 3.), 1.5 * radius * std::sin(i * PI / 3.)));
        discs.push_back(std::move(disc));
    }
    const Polygons trees = union_(discs);
    ExtrusionEntitiesPtr paths;
    organic_generate_inner_tree_paths(paths, trees, Polygons(), flow);
    const ScopeGuard release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    Polygons beads;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&beads](const ExtrusionPath &path) {
            polygons_append(beads, organic_bead(path.as_polyline(), scale_(path.width)));
        });
    // A bead of the layer above over a gap no wider than a line touches the beads on both sides of it, wherever the gap
    // lies on that layer.
    CHECK(offset(diff(trees, union_(beads)), - float(0.5 * width + SCALED_EPSILON)).empty());
}

TEST_CASE("Organic walls do not pass over themselves round the neck of a small branch merging into a body", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters parameters(object);
    const Flow              flow(float(line_width), float(layer_height), 0.2f);
    // A body 3 mm square and a branch 0.4 mm across merging into it through a neck 0.34 mm wide, between one line and two:
    // a wall half a line inside the outline would run into the neck and out again 0.12 mm apart, over its own bead.
    Polygon branch = make_circle_num_segments(scale_(0.2), 64);
    branch.translate(Point::new_scale(3.45, 1.5));
    const Polygons body = union_(Polygons{
        Polygon({ Point::new_scale(0., 0.), Point::new_scale(3., 0.), Point::new_scale(3., 3.), Point::new_scale(0., 3.) }),
        Polygon({ Point::new_scale(2.9, 1.33), Point::new_scale(3.4, 1.33), Point::new_scale(3.4, 1.67), Point::new_scale(2.9, 1.67) }),
        branch });
    ExtrusionEntitiesPtr paths;
    tree_supports_generate_paths(paths, body, flow, parameters);
    const ScopeGuard release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    Polygons beads;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&](const ExtrusionPath &path) {
            polygons_append(beads, organic_bead(path.as_polyline(), scale_(path.width)));
            // Where a path round the neck comes back near itself, more than half a turn of a line later, it stays three
            // quarters of a line away rather than passing over the bead it has just laid.
            const Points points = path.as_polyline().points;
            std::vector<std::pair<Vec2d, double>> samples;
            double along = 0.;
            for (size_t i = 0; i + 1 < points.size(); ++ i) {
                const Vec2d  a = unscaled(points[i]), b = unscaled(points[i + 1]);
                const double length = (b - a).norm();
                const int    steps  = std::max(1, int(std::ceil(length / (line_width / 16.))));
                for (int k = 0; k < steps; ++ k)
                    if (const Vec2d p = a + (b - a) * (double(k) / steps); p.x() > 2.6 && std::abs(p.y() - 1.5) < 0.6)
                        samples.emplace_back(p, along + length * k / steps);
                along += length;
            }
            double closest = std::numeric_limits<double>::max();
            Vec2d  at      = Vec2d::Zero();
            for (size_t i = 0; i < samples.size(); ++ i)
                for (size_t j = i + 1; j < samples.size(); ++ j) {
                    if (samples[j].second - samples[i].second >= 0.5 * PI * line_width &&
                        (samples[j].first - samples[i].first).norm() < closest) {
                        closest = (samples[j].first - samples[i].first).norm();
                        at      = samples[i].first;
                    }
                }
            CAPTURE(path.width, along, at.transpose());
            CHECK(closest >= 0.75 * line_width);
        });
    // The branch and its neck are printed.
    for (const Vec2d &point : { Vec2d(3.1, 1.5), Vec2d(3.3, 1.5), Vec2d(3.45, 1.5) }) {
        CAPTURE(point.transpose());
        CHECK(contains(union_(beads), Point::new_scale(point.x(), point.y())));
    }
}

TEST_CASE("Organic walls stay inside a body where a bump on its outline narrows to a short top", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters parameters(object);
    const Flow              flow(float(line_width), float(layer_height), 0.2f);
    // A body 2 mm square with a bump 0.3 mm high on its edge: one side upright, the other at 45 degrees, a top 0.28 mm
    // wide. Half a line inside the outline the bump is too narrow for a wall to go round, yet its sides, carried on to
    // where they meet, point a line past its top: a wall going round them would print out of the body, into the model
    // where the body lies at its least distance from it.
    const Polygons body = union_(Polygons{
        Polygon({ Point::new_scale(0., 0.), Point::new_scale(2., 0.), Point::new_scale(2., 2.), Point::new_scale(0., 2.) }),
        Polygon({ Point::new_scale(0.54, 1.99), Point::new_scale(1.12, 1.99), Point::new_scale(1.12, 2.3), Point::new_scale(0.84, 2.3) }) });
    ExtrusionEntitiesPtr paths;
    tree_supports_generate_paths(paths, body, flow, parameters);
    const ScopeGuard release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    Polygons walls, beads;
    for (const ExtrusionEntity *entity : paths) {
        const bool middle = dynamic_cast<const ExtrusionMultiPath*>(entity) != nullptr;
        for_each_extrusion_path(*entity, [&](const ExtrusionPath &path) {
            Polygons bead = organic_bead(path.as_polyline(), scale_(path.width));
            if (! middle)
                polygons_append(walls, bead);
            polygons_append(beads, std::move(bead));
        });
    }
    // A wall going round a body lies half a line inside its outline, its bead inside the body.
    CHECK(diff(walls, offset(body, scaled<float>(0.002))).empty());
    // The bump is printed all the same.
    CHECK(contains(union_(beads), Point::new_scale(0.95, 2.15)));
}

TEST_CASE("Organic bodies print a strip narrower than a line between a hole and their outline", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    // The distance the support keeps from the model: the default, and one less than a quarter of a line.
    const double xy_distance = GENERATE(0.35, 0.05);
    CAPTURE(xy_distance);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"support_object_xy_distance", xy_distance}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters parameters(object);
    const Flow              flow(float(line_width), float(layer_height), 0.2f);
    // A body 3 mm square with a hole 0.12 mm from its edge: a strip a little more than half a line wide, as where a
    // body keeps its distance from the model on one side and goes round a hole on the other. Half a line inside the
    // outline it leaves no axis for a wall, yet the layer above prints over it.
    const Polygon  square({ Point::new_scale(0., 0.), Point::new_scale(3., 0.), Point::new_scale(3., 3.),
                            Point::new_scale(0., 3.) });
    const Polygon  hole({ Point::new_scale(0.5, 1.), Point::new_scale(2.5, 1.), Point::new_scale(2.5, 2.88),
                          Point::new_scale(0.5, 2.88) });
    const Polygons body = diff(Polygons{ square }, Polygons{ hole });
    ExtrusionEntitiesPtr paths;
    tree_supports_generate_paths(paths, body, flow, parameters);
    const ScopeGuard release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    Polygons beads;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&beads](const ExtrusionPath &path) {
            polygons_append(beads, organic_bead(path.as_polyline(), scale_(path.width)));
        });
    const Polygons printed = union_(beads);
    // The strip is printed all along.
    for (const double x : { 0.55, 1., 1.5, 2., 2.45 }) {
        CAPTURE(x);
        CHECK(contains(printed, Point::new_scale(x, 2.94)));
    }
    // By a bead wider than the strip by a quarter of a line at most, and out of it by half the distance kept from the
    // model at most, with what a bead is wider than its spacing, unless half that excess takes it further: a bead a
    // line wide would print a quarter of one out, into the model where the body keeps its least distance from it.
    const double over = layer_height * (1. - 0.25 * PI);
    const float  out  =
        float(scale_(std::max(0.5 * over, std::min(0.125 * line_width + 0.5 * over, 0.5 * xy_distance)) + 0.005));
    CHECK(area(diff(printed, offset(body, out))) < scaled<double>(0.01) * scaled<double>(0.01));
}

TEST_CASE("Organic necks keep the width of their bead where a body shares its walls with an interface", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters parameters(object);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops, bottoms, interfaces, base_interfaces;
    // The body of the neck test, and a dense contact in its far corner on the same layer: the body then prints its walls
    // in common with the interface, split between the two by where each lies.
    Polygon branch = make_circle_num_segments(scale_(0.2), 64);
    branch.translate(Point::new_scale(3.45, 1.5));
    const Polygons body = union_(Polygons{
        Polygon({ Point::new_scale(0., 0.), Point::new_scale(3., 0.), Point::new_scale(3., 3.), Point::new_scale(0., 3.) }),
        Polygon({ Point::new_scale(2.9, 1.33), Point::new_scale(3.4, 1.33), Point::new_scale(3.4, 1.67), Point::new_scale(2.9, 1.67) }),
        branch });
    for (int i = 0; i < 3; ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.print_z  = 1. + i * layer_height;
        layer.height   = layer_height;
        layer.bottom_z = layer.print_z - layer.height;
        layer.polygons = body;
        bases.push_back(&layer);
    }
    SupportGeneratorLayer &contact = storage.allocate(SupporLayerType::TopContact);
    contact.print_z  = bases.back()->print_z;
    contact.height   = layer_height;
    contact.bottom_z = contact.print_z - contact.height;
    contact.polygons = { Polygon({ Point::new_scale(0.2, 0.2), Point::new_scale(1., 0.2), Point::new_scale(1., 1.), Point::new_scale(0.2, 1.) }) };
    tops.push_back(&contact);
    const SupportGeneratorLayersPtr raft;
    generate_support_layers(object, raft, bottoms, tops, bases, interfaces, base_interfaces);
    generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(),
                               raft, bottoms, tops, bases, interfaces, base_interfaces);
    REQUIRE(object.support_layers().size() == 3);
    // On every layer, with the contact or without, the neck and the branch print as one bead as wide as they are.
    const Polygons neck{ Polygon({ Point::new_scale(3.05, 1.2), Point::new_scale(3.7, 1.2), Point::new_scale(3.7, 1.8), Point::new_scale(3.05, 1.8) }) };
    for (const SupportLayer *layer : object.support_layers()) {
        double widest = 0.;
        for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
            if (! intersection_pl(Polylines{ path.as_polyline() }, neck).empty())
                widest = std::max(widest, double(path.width));
        });
        CAPTURE(layer->print_z);
        CHECK(widest > 1.3 * line_width);
    }
}

TEST_CASE("Organic bodies print no wall along a sparse interface inside them", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // A hollow body 6 mm across with a contact over its half on the top layer, and in one case a contact within it as
    // well. The trees inside the body are grown for its own walls only, so a wall along the edge of a contact would
    // hang: beside a contact, sparse or dense, the walls of the body end at it.
    // A body printed solid is filled up to the contact and no farther. With no body below, as one standing on the
    // model, it would get a second wall if the walls went by its size.
    const double spacing = GENERATE(.5, 0.);
    const bool   within  = GENERATE(false, true);
    const bool   solid   = GENERATE(false, true);
    CAPTURE(spacing, within, solid);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"support_interface_spacing", spacing}, {"tree_support_wall_count", 1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters parameters(object);
    REQUIRE((parameters.top_interface_density < 1.) == (spacing > 0.));
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops;
    const SupportGeneratorLayersPtr none;
    const auto box = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const Polygons body{ box(0., 0., 6., 6.) };
    for (int i = 0; i < 3; ++ i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.print_z  = 1. + i * layer_height;
        layer.height   = layer_height;
        layer.bottom_z = layer.print_z - layer.height;
        layer.polygons = body;
        bases.push_back(&layer);
    }
    SupportGeneratorLayer &contact = storage.allocate(SupporLayerType::TopContact);
    contact.print_z  = bases.back()->print_z;
    contact.height   = layer_height;
    contact.bottom_z = contact.print_z - contact.height;
    contact.polygons = { box(3., -1., 7., 7.) };
    if (within)
        contact.polygons.emplace_back(box(1., 2., 2., 4.));
    if (solid)
        bases.back()->solid_polygons = body;
    tops.push_back(&contact);
    generate_support_layers(object, none, none, tops, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(),
                               none, none, tops, bases, none, none);
    REQUIRE(object.support_layers().size() == 3);
    Polylines walls, contacts;
    for_each_extrusion_path(object.support_layers().back()->support_fills, [&](const ExtrusionPath &path) {
        (path.role() == erSupportMaterial ? walls : contacts).emplace_back(path.as_polyline());
    });
    CHECK_FALSE(contacts.empty());
    const Polygons within_contact = offset(contact.polygons, - scaled<float>(line_width));
    CHECK(total_length(intersection_pl(walls, within_contact)) <= scaled<double>(line_width));
    // The base prints the walls of the body beside the contact, 12 mm of them round the half, and nothing else.
    const Polygons along_outline = diff(body, offset(body, - scaled<float>(line_width)));
    const double   inside        = unscaled<double>(total_length(diff_pl(walls, along_outline)));
    if (solid) {
        CHECK(inside > 12.);
    } else {
        CHECK(inside <= line_width);
        CHECK_THAT(unscaled<double>(total_length(walls)), Catch::Matchers::WithinAbs(12., 3. * line_width));
    }
}

TEST_CASE("Organic walls run on through an island of a sparse interface lying in them", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // A hollow body 6 mm across under a sparse interface with a part in the middle, and a dot 0.6 mm long and hardly
    // wider than a line where the body has its wall. The wall, and the tree inside the body that stands against it
    // there, print as if the dot was not there, but not where the dot may touch the model and another filament prints
    // the interface: on a top contact, and over the model, also on a layer that holds parts under a contact as well.
    // The object prints with the second filament, so a base with the default one may print with it too.
    struct Row { SupporLayerType type; bool over_model; int base_filament; int interface_filament; bool in_wall; };
    const Row row = GENERATE(Row{SupporLayerType::TopInterface, false, 1, 1, true},
                             Row{SupporLayerType::TopInterface, false, 1, 2, true},
                             Row{SupporLayerType::TopInterface, true, 1, 1, true},
                             Row{SupporLayerType::TopInterface, true, 1, 2, false},
                             Row{SupporLayerType::BottomInterface, false, 1, 2, false},
                             Row{SupporLayerType::TopContact, false, 1, 1, true},
                             Row{SupporLayerType::TopContact, false, 1, 2, false},
                             Row{SupporLayerType::TopContact, false, 0, 1, false},
                             // A base interface, which prints with the filament of the walls, over the model as well.
                             Row{SupporLayerType::Base, true, 1, 2, true});
    CAPTURE(int(row.type), row.over_model, row.base_filament, row.interface_filament);
    const auto box = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const Polygons body{ box(0., 0., 6., 6.) };
    const Polygons dot{ box(2.4, 0., 3., 1.1 * line_width) };
    const Polygons middle{ box(2., 2., 4., 4.) };
    // The paths of the base and those of the interface on the top layer.
    const auto printed = [&](const bool with_dot) {
        DynamicPrintConfig settings = config("default");
        settings.set_deserialize_strict({{"support_interface_spacing", .5}, {"support_bottom_interface_spacing", .5},
            {"support_interface_bottom_layers", 1}, {"tree_support_wall_count", 1}, {"nozzle_diameter", "0.2,0.2"},
            {"filament_diameter", "1.75,1.75"}, {"support_filament", row.base_filament},
            {"support_interface_filament", row.interface_filament}});
        Model model;
        Print print;
        init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
        model.objects.front()->config.set("extruder", 2);
        print.apply(model, settings);
        PrintObject &object = *print.get_object(0);
        object.slice();
        const SupportParameters parameters(object);
        REQUIRE(parameters.top_interface_density < 1.);
        SupportGeneratorLayerStorage storage;
        SupportGeneratorLayersPtr bases, tops, interfaces, base_interfaces;
        const SupportGeneratorLayersPtr none;
        for (int i = 0; i < 3; ++ i) {
            SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
            layer.print_z  = 1. + i * layer_height;
            layer.height   = layer_height;
            layer.bottom_z = layer.print_z - layer.height;
            layer.polygons = body;
            bases.push_back(&layer);
        }
        bases.back()->inner_trees = { box(2.4, .5 * line_width, 3., 1.) };
        SupportGeneratorLayer &interface = storage.allocate(row.type);
        interface.print_z  = bases.back()->print_z;
        interface.height   = layer_height;
        interface.bottom_z = interface.print_z - interface.height;
        interface.polygons = with_dot ? union_(dot, middle) : middle;
        if (with_dot && row.over_model)
            interface.bottom_interface_polygons = dot;
        (row.type == SupporLayerType::TopContact ? tops :
         row.type == SupporLayerType::Base       ? base_interfaces : interfaces).push_back(&interface);
        generate_support_layers(object, none, none, tops, bases, interfaces, base_interfaces);
        generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(),
                                   none, none, tops, bases, interfaces, base_interfaces);
        REQUIRE(object.support_layers().size() == 3);
        std::pair<Polylines, Polylines> paths;
        for_each_extrusion_path(object.support_layers().back()->support_fills, [&paths](const ExtrusionPath &path) {
            (path.role() == erSupportMaterial ? paths.first : paths.second).emplace_back(path.as_polyline());
        });
        return paths;
    };
    const auto [walls, roofs]             = printed(true);
    const auto [walls_alone, roofs_alone] = printed(false);
    // A base interface prints in the role of the base.
    CHECK(total_length(intersection_pl(row.type == SupporLayerType::Base ? walls : roofs, middle)) >
        scaled<double>(2.));
    CHECK(unscaled<double>(total_length(intersection_pl(walls_alone, dot))) > .5);
    CHECK((walls == walls_alone) == row.in_wall);
    CHECK((roofs == roofs_alone) == row.in_wall);
    CHECK(intersection_pl(roofs, dot).empty() == row.in_wall);
}

TEST_CASE("Organic branches do not hang between the lines of a sparse roof they pass", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A low pad beside the branches of a high one: the roof of its wide tips reaches under them, and they pass over its
    // rim. The gaps between the lines of the roof are 0.5 mm wide.
    const double tip = GENERATE(2., 3.);
    CAPTURE(tip);
    const Fixture input{"passed_roof", {{50., 100., 3., 3., 3.}, {52.7, 100., 2., 4., 6.}}};
    DynamicPrintConfig settings;
    settings.set_deserialize_strict({{"support_interface_spacing", .5}, {"tree_support_tip_diameter", tip},
        {"tree_support_branch_diameter_organic", 3.}});
    Print print;
    const auto beads = process(input, "default", print, &settings);
    std::map<long long, std::vector<const Bead *>> layers;
    for (const Bead &bead : beads)
        layers[std::llround(bead.z / geometry_tolerance)].push_back(&bead);
    // Of the axes of the base over a roof of the layer below, what lies on none of its beads.
    double   hanging = 0.;
    size_t   roofs   = 0;
    Polygons below, roof_below;
    for (const auto &[z, layer] : layers) {
        Polygons roof;
        for (const Bead *bead : layer)
            if (bead->role == erSupportMaterialInterface)
                append(roof, footprint(*bead));
        roofs += ! roof.empty();
        // The roof with the gaps between its lines.
        const Polygons area = closing(roof_below, scaled<float>(.3));
        if (! area.empty())
            for (const Bead *bead : layer)
                if (bead->role == erSupportMaterial)
                    hanging += unscaled<double>(total_length(
                        intersection_pl(diff_pl(Polylines{Polyline({bead->a, bead->b})}, below), area)));
        below      = material_of(layer);
        roof_below = union_(roof);
    }
    REQUIRE(roofs >= 4);
    CHECK(hanging < line_width);
}

TEST_CASE("Organic support crumbs standing on nothing are dropped", "[TreeSupport][Organic][Material]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    const bool plate_only = GENERATE(false, true);
    CAPTURE(plate_only);
    settings.set_deserialize_strict({{"support_on_build_plate_only", plate_only ? "1" : "0"}});
    Model model;
    Print print;
    // A model 0.18 mm tall, three layers.
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .18)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    print.process();
    object.clear_support_layers();
    SupportParameters parameters(object);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases;
    const SupportGeneratorLayersPtr none;
    auto disc = [](double x, double y, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 128);
        circle.translate(Point::new_scale(x, y));
        return circle;
    };
    // Beside the model, a trunk and a column of specks standing on the bed, a speck in the air at layer 10 and a branch
    // starting in the air at layer 20; over the model, a speck 0.06 mm above it, which a bead sags across, though the
    // bottom Z distance is 0. The specks are smaller than a bead a millimetre long, the branch is not.
    for (int i = 0; i < 30; ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.bottom_z = i * layer_height;
        layer.print_z = layer.bottom_z + layer_height;
        layer.height = layer_height;
        layer.polygons.push_back(disc(-6., 0., 2.));
        if (i < 12)
            layer.polygons.push_back(disc(0., -6., .2));
        if (i == 10)
            layer.polygons.push_back(disc(0., 6., .2));
        if (i == 6)
            layer.polygons.push_back(disc(0., 0., .2));
        if (i >= 20)
            layer.polygons.push_back(disc(6., 0., 1.));
        bases.push_back(&layer);
    }
    generate_support_layers(object, none, none, none, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(), none, none,
                               none, bases, none, none);
    const double crumb = scaled<double>(1.) * scaled<double>(line_width);
    auto paths_near = [&object](double x, double y) {
        size_t count = 0;
        for (const SupportLayer *layer : object.support_layers())
            for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
                if (BoundingBox box = get_extents(path.as_polyline().points); box.inflated(scale_(.5)).contains(Point::new_scale(x, y)))
                    ++count;
            });
        return count;
    };
    const size_t column = paths_near(0., -6.);
    const size_t over_model = paths_near(0., 0.);
    const size_t branch = paths_near(6., 0.);
    REQUIRE(column > 0);
    REQUIRE(over_model > 0);
    REQUIRE(branch > 0);
    REQUIRE(paths_near(0., 6.) > 0);
    // With support on the build plate only, nothing of it is to stand on the model, which then holds nothing up: the speck
    // over it is a crumb too.
    std::vector<coordf_t> floating;
    CHECK(remove_floating_support_crumbs(object, crumb, &floating) >= (plate_only ? 2 : 1));
    // What is left standing on nothing is what the warning check finds.
    CHECK(floating == floating_support_islands(object, crumb, true));
    // Bed-only cleanup also drops the unused floating branch. The column on the bed stays;
    // with model roots allowed, the speck on the model and the larger diagnostic island stay.
    CHECK(paths_near(0., 6.) == 0);
    CHECK(paths_near(0., -6.) == column);
    CHECK(paths_near(0., 0.) == (plate_only ? 0 : over_model));
    CHECK(paths_near(6., 0.) == (plate_only ? 0 : branch));
    CHECK(floating_support_islands(object, 0.).size() == size_t(!plate_only));
}

TEST_CASE("Organic support dots with their axis over nothing are dropped though they touch a bead", "[TreeSupport][Organic][Material]")
{
    using namespace organic_tdd;
    // A dot shorter than a line beside a bead standing on another: nine tenths of a line off its axis, it touches both
    // beads by its edge only, and half a line off, it lies on the bead below. The bead beside it is no longer than
    // three lines: beside a longer one, a wall, a dot goes whatever it lies on.
    const double off = GENERATE(.5, .9);
    CAPTURE(off);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1}, {"support_on_build_plate_only", 0},
        {"layer_change_gcode", "G92 E0\n"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(2., 2., .5)}, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(float(line_width), .1f, .2f);
    // Beside the model, which lies within a millimetre of the origin.
    for (int i = 0; i < 2; ++ i) {
        const double half = i == 0 ? 2. : 1.4 * line_width;
        extrusion_entities_append_paths(object.add_support_layer(i, 0, .1, .1 * (i + 1))->support_fills.entities,
            Polylines{ Polyline({ Point::new_scale(8. - half, 0.), Point::new_scale(8. + half, 0.) }) },
            erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    }
    SupportLayer &top = *object.support_layers().back();
    extrusion_entities_append_paths(top.support_fills.entities,
        Polylines{ Polyline({ Point::new_scale(7.94, off * line_width), Point::new_scale(8.06, off * line_width) }) },
        erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    CHECK(remove_floating_support_crumbs(object, scaled<double>(1.) * scaled<double>(line_width)) == size_t(off > .5));
    size_t paths = 0;
    for_each_extrusion_path(top.support_fills, [&paths](const ExtrusionPath &) { ++ paths; });
    CHECK(paths == (off > .5 ? 1 : 2));
}

TEST_CASE("Organic support dots standing on one another go with the lowest of them", "[TreeSupport][Organic][Material]")
{
    using namespace organic_tdd;
    // On each layer over the first a bead no longer than three lines on the one below, and nine tenths of a line off it
    // a dot, touching it by its edge only, over the dot of the layer below.
    struct Case
    {
        const char *name;
        bool        dots_stay;
        bool        post;          // whether a bead lies under the lowest dot
        bool        contoured;     // whether that one leaves the height of its layer
        bool        beside_model;  // half a line off the model, which holds none of them
        bool        crumb;         // whether a crumb hangs on a layer in the middle
        // Whether a bead there, too long for a dot, stands on the dot below only, and whether that is the last dot.
        bool        bead     = false;
        bool        last_dot = false;
    };
    const Case &c = GENERATE(values<Case>({
        { "over nothing", false, false, false, false, false },
        { "over a bead", true, true, false, false, false },
        { "over a contoured bead", true, true, true, false, false },
        { "beside the model", false, false, false, true, false },
        { "beside a crumb", false, false, false, false, true },
        { "over a bead beside a crumb", true, true, false, false, true },
        { "under a bead", false, false, false, false, false, true },
        { "over a bead and under one", true, true, false, false, false, true },
        { "ending under a bead", false, false, false, false, false, true, true },
        { "over a bead and ending under one", true, true, false, false, false, true, true },
    }));
    const int plate_only = GENERATE(0, 1);
    CAPTURE(c.name, plate_only);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", plate_only}, {"layer_change_gcode", "G92 E0\n"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(2., 2., 1.)}, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(float(line_width), .1f, .2f);
    // The model lies within a millimetre of the origin.
    const double dots_y = c.beside_model ? 1. + .5 * line_width : 8.;
    const auto   add    = [&flow](SupportLayer &layer, const double x, const double half, const double y) {
        extrusion_entities_append_paths(layer.support_fills.entities,
            Polylines{ Polyline({ Point::new_scale(x - half, y), Point::new_scale(x + half, y) }) },
            erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    };
    constexpr size_t layers = 8;
    const size_t     dots   = c.last_dot ? layers / 2 - 1 : layers - 1;
    for (size_t i = 0; i < layers; ++ i) {
        SupportLayer &layer = *object.add_support_layer(int(i), 0, .1, .1 * double(i + 1));
        add(layer, 0., i == 0 ? 2. : 1.4 * line_width, dots_y + .9 * line_width);
        if (i > 0 && i <= dots)
            add(layer, 0., .06, dots_y);
        else if (i == 0 && c.post) {
            add(layer, 0., .4, dots_y);
            dynamic_cast<ExtrusionPath&>(*layer.support_fills.entities.back()).z_contoured = c.contoured;
        }
        if (c.crumb && i == layers / 2)
            add(layer, 8., .06, 8.);
        if (c.bead && i == layers / 2)
            add(layer, 0., 1.4 * line_width, dots_y - .9 * line_width);
    }
    std::vector<coordf_t> floating;
    CHECK(remove_floating_support_crumbs(object, scaled<double>(1.) * scaled<double>(line_width), &floating) ==
        (c.dots_stay ? 0 : dots + size_t(c.bead)) + size_t(c.crumb));
    for (size_t i = 1; i < layers; ++ i)
        CHECK(object.support_layers()[i]->support_fills.entities.size() ==
            1 + (c.dots_stay ? size_t(i <= dots) + size_t(c.bead && i == layers / 2) : 0));
    CHECK(floating == floating_support_islands(object, 0., true));
}

TEST_CASE("Organic support stubs hanging beside a wall and dots there are dropped where nothing needs them", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // A wall on three layers, with a stub going out of its side on the second one, lengths in lines from the axis of
    // the wall. The wall below holds the stub as far as half a line out. On the third layer the wall runs on straight,
    // or goes round a corner that comes out there. A stub no longer than a line is a dot. A dot may lie beside the
    // stub, touching it but not the wall, over a bead of the layer below.
    struct Case
    {
        const char *name;
        size_t      left;                       // stubs left on the second layer
        double      stub;                       // how far the stub goes out on it
        double      stub_above   = 0.;          // and one over it on the third, 0 for none
        size_t      left_above   = 0;           // stubs left there
        double      corner       = 0.;          // how far the wall over it goes out, 0 for straight on
        double      corner_width = 1.;
        double      gap          = 0.;          // of the wall of the second layer around the stub
        double      model_z      = -1.;         // bottom of a slab of the model over all of it, none below 0
        double      other_wall   = 0.;          // how far off another wall runs on the two lower layers, 0 for none
        bool        interface    = false;       // whether an interface over the stub bridges from the wall to the other
        size_t      goes_on      = 0;           // at how many ends of the stub an interface goes on, a seam off
        bool        base         = true;        // whether the stub prints as base
        const char *pattern      = "default";
        double      from         = .1;          // where the stub starts on the wall of its layer
        double      dot          = 0.;          // how far along the wall a dot beside the stub lies, 0 for none
        bool        dot_first    = false;       // whether it prints before the stub
        double      post         = 0.;          // where a bead beside the wall starts on the first layer, 0 for none
        bool        closed       = false;       // whether the walls are closed, over the stub with the seam over it
        double      gap_from     = 0.;          // where a gap of the wall of the second layer beside the stub starts
        double      gap_to       = 0.;          // and where it ends, 0 for none
        double      wide         = 1.;          // how wide the wall over it is on both sides of the corner
    };
    const auto with = [](Case c, auto set) { set(c); return c; };
    const std::vector<Case> cases{
        { "over nothing", 0, 2. },
        { "resting on the edge of the wall below", 0, 1.03 },
        with({ "under a corner the wall goes round without it", 0, 2.5 }, [](Case &c) { c.corner = .7; }),
        with({ "under a corner that would hang for longer than a line and a half", 1, 2.5 },
            [](Case &c) { c.corner = .9; }),
        with({ "under a corner going round without touching it", 0, 1.03 },
            [](Case &c) { c.corner = 2.5; c.corner_width = 2.4; }),
        with({ "under a corner more of which would hang", 1, 1.03 }, [](Case &c) { c.corner = .7; }),
        with({ "reaching into the air under a corner more of which would hang", 1, 1.6 },
            [](Case &c) { c.corner = .7; }),
        with({ "under a corner the model holds", 0, 1.03 }, [](Case &c) { c.corner = 1.; c.model_z = .1; }),
        with({ "under a corner that would hang so that it is reported", 1, 2.9 },
            [](Case &c) { c.corner = 2.5; c.corner_width = .6; }),
        with({ "beside a corner whose sides it holds", 1, 1.9 },
            [](Case &c) { c.corner = 2.6; c.corner_width = 1.3; }),
        with({ "under a stub that stood on it", 0, 2. }, [](Case &c) { c.stub_above = 2.8; }),
        with({ "under a stub that carries the model", 1, 2. },
            [](Case &c) { c.stub_above = 2.; c.left_above = 1; c.model_z = .4; }),
        with({ "under the model", 1, 2. }, [](Case &c) { c.model_z = .3; }),
        with({ "on the model", 1, 2. }, [](Case &c) { c.model_z = 0.; }),
        with({ "under an interface", 1, 2. },
            [](Case &c) { c.interface = true; c.left_above = 1; c.other_wall = 4.; }),
        with({ "bridging a narrow gap to another wall", 1, 1.85 }, [](Case &c) { c.other_wall = 2.05; }),
        with({ "bridging to the edge of another wall", 1, 2.9 }, [](Case &c) { c.other_wall = 3.6; }),
        with({ "going on in an interface", 1, 2. }, [](Case &c) { c.goes_on = 1; }),
        with({ "of an interface", 1, 2. }, [](Case &c) { c.base = false; }),
        with({ "under a bend of the wall held without it", 0, 1.03 },
            [](Case &c) { c.corner = .5; c.corner_width = .8; }),
        with({ "apart from the wall", 1, 2. }, [](Case &c) { c.gap = 3.; }),
        with({ "in a filled base", 1, 2. }, [](Case &c) { c.pattern = "rectilinear"; }),
        with({ "more than half of it over the wall below", 1, 1.4 }, [](Case &c) { c.from = -.5; }),
        with({ "over the wall below, a little longer than a dot", 1, .7 }, [](Case &c) { c.from = -.5; }),
        { "a dot over the wall below", 0, .8 },
        with({ "a dot going on at one end", 0, .8 }, [](Case &c) { c.goes_on = 1; }),
        with({ "a dot going on at both ends", 1, .8 }, [](Case &c) { c.goes_on = 2; }),
        with({ "a dot under a corner more of which would hang", 1, .8 }, [](Case &c) { c.corner = .7; }),
        with({ "a dot under an interface", 1, .8 },
            [](Case &c) { c.interface = true; c.left_above = 1; c.other_wall = 4.; }),
        with({ "a dot in a filled base", 1, .8 }, [](Case &c) { c.pattern = "rectilinear"; }),
        { "longer than a stub", 1, 3.6 },
        with({ "a dot a hair off the wall", 0, 1.9 }, [](Case &c) { c.from = 1.01; c.post = -.5; }),
        with({ "over nothing, with a dot beside it", 0, 2. }, [](Case &c) { c.dot = .9; c.post = 1.2; }),
        with({ "over nothing, with a dot printed before it beside it", 0, 2. },
            [](Case &c) { c.dot = .9; c.dot_first = true; c.post = 1.2; }),
        with({ "held by a bead below, with a dot beside it", 2, 2. }, [](Case &c) { c.dot = .9; c.post = -.5; }),
        with({ "under a corner that would hang, with a dot beside it that the corner does without", 1, 2.5 },
            [](Case &c) { c.corner = .9; c.dot = .9; c.post = 1.2; }),
        with({ "under a corner that would hang, with a dot overlapping it", 1, 2.5 },
            [](Case &c) { c.corner = .9; c.dot = .4; c.post = .7; }),
        with({ "under the seam at a corner that would hang for longer than a line and a half", 1, 2.5 },
            [](Case &c) { c.corner = .9; c.closed = true; }),
        with({ "under the seam at a corner the wall goes round without it", 0, 2.5 },
            [](Case &c) { c.corner = .7; c.closed = true; }),
        with({ "at the edge of a gap the wall over it bridges without it", 0, 2. },
            [](Case &c) { c.gap_from = -.2; c.gap_to = 2.; }),
        with({ "beside a corner whose sides it holds, narrower than the rest of the wall", 1, 1.9 },
            [](Case &c) { c.corner = 2.5; c.corner_width = 1.3; c.wide = 4.; }) };
    REQUIRE(cases.size() == 41);
    const Case c = cases[GENERATE(range(size_t(0), size_t(41)))];
    CAPTURE(c.name);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 0}, {"support_base_pattern", c.pattern}, {"support_top_z_distance", 0},
        {"support_bottom_z_distance", 0}, {"layer_change_gcode", "G92 E0\n"}});
    TriangleMesh mesh = make_cube(2., 2., .5);
    if (c.model_z >= 0.) {
        // Around the cube on both sides, as far as over the wall.
        TriangleMesh slab = make_cube(20., 2., .1);
        slab.translate(-9.f, 0.f, float(c.model_z));
        mesh.merge(slab);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{ mesh }, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(float(line_width), .1f, .2f);
    // Beside the cube, which lies within a millimetre of the origin.
    const auto at  = [](double x, double out) { return Point::new_scale(8. + x * line_width, out * line_width); };
    const auto add = [&](size_t layer, Polyline line, ExtrusionRole role) {
        extrusion_entities_append_paths(object.support_layers()[layer]->support_fills.entities,
            Polylines{ std::move(line) }, role, flow.mm3_per_mm(), flow.width(), flow.height());
    };
    for (int i = 0; i < 3; ++ i) {
        object.add_support_layer(i, 0, .1, .1 * (i + 1));
        if (c.other_wall > 0. && i < 2)
            add(i, Polyline({ at(-5., c.other_wall), at(5., c.other_wall) }), erSupportMaterial);
        if (i == 1 && c.gap > 0.) {
            add(i, Polyline({ at(-5., 0.), at(-.5 * c.gap, 0.) }), erSupportMaterial);
            add(i, Polyline({ at(.5 * c.gap, 0.), at(5., 0.) }), erSupportMaterial);
        } else if (i == 1 && c.gap_to > 0.) {
            add(i, Polyline({ at(-5., 0.), at(c.gap_from, 0.) }), erSupportMaterial);
            add(i, Polyline({ at(c.gap_to, 0.), at(5., 0.) }), erSupportMaterial);
        } else if (i == 2 && c.corner > 0.) {
            const double side = .5 * c.corner_width;
            if (c.closed)
                add(i, Polyline({ at(0., c.corner), at(side, c.corner), at(side, 0.), at(5., 0.), at(5., -4.),
                    at(-5., -4.), at(-5., 0.), at(-side, 0.), at(-side, c.corner), at(0., c.corner) }),
                    erSupportMaterial);
            else if (c.wide != 1.) {
                const Flow         wide(float(c.wide * line_width), .1f, .2f);
                ExtrusionMultiPath wall;
                const auto         add_path = [&wall](const Points &points, const Flow &flow) {
                    wall.paths.emplace_back(erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
                    wall.paths.back().polyline = Polyline3(Polyline(points));
                };
                add_path({ at(-5., 0.), at(-side, 0.) }, wide);
                add_path({ at(-side, 0.), at(-side, c.corner), at(side, c.corner), at(side, 0.) }, flow);
                add_path({ at(side, 0.), at(5., 0.) }, wide);
                object.support_layers()[i]->support_fills.append(std::move(wall));
            } else
                add(i, Polyline({ at(-5., 0.), at(-side, 0.), at(-side, c.corner), at(side, c.corner), at(side, 0.),
                    at(5., 0.) }), erSupportMaterial);
        } else if (c.closed)
            add(i, Polyline({ at(-5., 0.), at(5., 0.), at(5., -4.), at(-5., -4.), at(-5., 0.) }), erSupportMaterial);
        else
            add(i, Polyline({ at(-5., 0.), at(5., 0.) }), erSupportMaterial);
    }
    if (c.post != 0.)
        add(0, Polyline({ at(c.post, 1.65), at(4., 1.65) }), erSupportMaterial);
    const auto add_dot = [&]() {
        if (c.dot > 0.)
            add(1, Polyline({ at(c.dot, 1.3), at(c.dot, 2.) }), erSupportMaterial);
    };
    if (c.dot_first)
        add_dot();
    add(1, Polyline({ at(0., c.from), at(0., c.stub) }), c.base ? erSupportMaterial : erSupportMaterialInterface);
    if (! c.dot_first)
        add_dot();
    if (c.goes_on > 0)
        add(1, Polyline({ at(.15, c.stub), at(5., c.stub) }), erSupportMaterialInterface);
    if (c.goes_on > 1)
        add(1, Polyline({ at(-5., c.from), at(-.15, c.from) }), erSupportMaterialInterface);
    if (c.stub_above > 0.)
        add(2, Polyline({ at(0., .1), at(0., c.stub_above) }), erSupportMaterial);
    if (c.interface)
        add(2, Polyline({ at(0., -1.), at(0., 5.) }), erSupportMaterialInterface);
    const auto stubs = [&object](size_t layer) {
        size_t count = 0;
        for_each_extrusion_path(object.support_layers()[layer]->support_fills, [&count](const ExtrusionPath &path) {
            count += ! path.is_closed() && std::abs(path.first_point().x() - path.last_point().x()) < SCALED_EPSILON;
        });
        return count;
    };
    REQUIRE(stubs(1) == (c.dot > 0. ? 2 : 1));
    remove_floating_support_crumbs(object, scaled<double>(1.) * scaled<double>(line_width));
    CHECK(stubs(1) == c.left);
    CHECK(stubs(2) == c.left_above);
}

TEST_CASE("Organic walls trimmed back to the edge of the beads below are not taken for standing on nothing", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // A wall loop on lines a line apart bulges past the outermost of them, farther than a wall touching it reaches, and
    // for longer than a line of the base spans. The bulge carries nothing: the trim cuts it and joins the cut ends along
    // the edge of what the wall reaches touching that line, where it stands on it.
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1}, {"layer_change_gcode", "G92 E0\n"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(2., 2., .5)}, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(float(line_width), .1f, .2f);
    // Beside the model, which lies within a millimetre of the origin.
    Polylines lines;
    for (int k = 0; k < 4; ++ k)
        lines.emplace_back(Point::new_scale(6., -line_width * k), Point::new_scale(10., -line_width * k));
    extrusion_entities_append_paths(object.add_support_layer(0, 0, .1, .1)->support_fills.entities, lines, erSupportMaterial,
        flow.mm3_per_mm(), flow.width(), flow.height());
    const double bulge = 2. * line_width;
    const Polyline wall({ Point::new_scale(6.5, -.5), Point::new_scale(9.5, -.5), Point::new_scale(9.5, 0.), Point::new_scale(8.8, 0.),
        Point::new_scale(8.6, bulge), Point::new_scale(7.4, bulge), Point::new_scale(7.2, 0.), Point::new_scale(6.5, 0.),
        Point::new_scale(6.5, -.5) });
    SupportLayer &top = *object.add_support_layer(1, 0, .1, .2);
    extrusion_entities_append_paths(top.support_fills.entities, Polylines{ wall }, erSupportMaterial, flow.mm3_per_mm(), flow.width(),
        flow.height());
    std::vector<coordf_t> floating;
    CHECK(remove_floating_support_crumbs(object, scaled<double>(1.) * scaled<double>(line_width), &floating) == 1);
    // The bulge is cut back to where the wall touches the outermost line: its axis a line and the reach of a touch from it.
    double farthest = 0.;
    for_each_extrusion_path(top.support_fills, [&farthest](const ExtrusionPath &path) {
        for (const Point &point : path.as_polyline().points)
            farthest = std::max(farthest, unscale<double>(point.y()));
    });
    CHECK(farthest < line_width + .011);
    CHECK(farthest > line_width);
    CHECK(floating.empty());
    CHECK(floating_support_islands(object, 0.).empty());
}

TEST_CASE("Organic support on a belt printer is not taken for crumbs or for standing on nothing", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // On a belt the floor slopes, and a branch ends on it at any height: what stands on nothing over a flat bed may rest on
    // the belt, which the check does not model.
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"belt_printer", 1}, {"belt_slice_rotation", "x"}, {"belt_slice_rotation_angle", 45}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters parameters(object);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases;
    const SupportGeneratorLayersPtr none;
    auto disc = [](double x, double y, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 128);
        circle.translate(Point::new_scale(x, y));
        return circle;
    };
    // A column and, on one layer, a speck beside it with nothing under it on the layers of the support.
    for (int i = 0; i < 12; ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.bottom_z = i * layer_height;
        layer.print_z = layer.bottom_z + layer_height;
        layer.height = layer_height;
        layer.polygons.push_back(disc(0., -6., 1.));
        if (i == 8)
            layer.polygons.push_back(disc(0., 6., .2));
        bases.push_back(&layer);
    }
    generate_support_layers(object, none, none, none, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(), none, none,
                               none, bases, none, none);
    CHECK(remove_floating_support_crumbs(object, scaled<double>(1.) * scaled<double>(line_width)) == 0);
    CHECK(floating_support_islands(object, 0.).empty());
}

TEST_CASE("Organic trees inside a hollow body are printed beside its walls, not over them", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"tree_support_wall_count", 1}, {"support_angle", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters parameters(object);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops, bottoms, interfaces, base_interfaces;
    // A trunk 8 mm across printed as its wall, with a tree 1.2 mm across in its middle and one reaching over its wall, as
    // the outline of a body may change after the trees are grown in it.
    const Polygon body = make_circle_num_segments(scale_(4.), 512);
    Polygon middle = make_circle_num_segments(scale_(0.6), 128);
    Polygon over = make_circle_num_segments(scale_(0.6), 128);
    over.translate(Point::new_scale(3.6, 0.));
    for (int i = 0; i < 5; ++i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.print_z = 1. + i * layer_height;
        layer.height = layer_height;
        layer.bottom_z = layer.print_z - layer.height;
        layer.polygons.push_back(body);
        layer.inner_trees = {middle, over};
        bases.push_back(&layer);
    }
    const SupportGeneratorLayersPtr raft;
    generate_support_layers(object, raft, bottoms, tops, bases, interfaces, base_interfaces);
    generate_support_toolpaths(object.support_layers(), object.config(), parameters, object.slicing_parameters(),
                               raft, bottoms, tops, bases, interfaces, base_interfaces);
    REQUIRE(object.support_layers().size() == 5);
    for (const SupportLayer *layer : object.support_layers()) {
        Polylines walls, trees;
        for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
            Polyline polyline = path.as_polyline();
            (polyline.length() > scale_(20.) ? walls : trees).push_back(std::move(polyline));
        });
        CAPTURE(layer->print_z, walls.size(), trees.size());
        // The tree reaching the wall prints as a part of it, the wall running round the loop of the tree in the body; the
        // tree in the middle prints its loops apart.
        REQUIRE(walls.size() == 1);
        REQUIRE_FALSE(trees.empty());
        CHECK(diff_pl(trees, Polygons{ middle }).empty());
        CHECK_FALSE(intersection_pl(walls, intersection(Polygons{ over }, offset(body, - scaled<float>(2. * line_width)))).empty());
        // A tree fuses with the wall it meets by a quarter of a line, a nozzle passing over the other would plough it.
        CHECK(intersection_pl(trees, offset(walls, scaled<float>(0.75 * line_width - geometry_tolerance))).empty());
    }
}

TEST_CASE("Organic roof loads inside a hollow trunk stand on trees grown inside it", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    const char *base = "default";
    const char *pattern = GENERATE("rectilinear", "spiralinset");
    const auto beads = cylinder_paths(base, false, true, pattern);
    const auto layers = slices(beads);
    REQUIRE(layers.size() == 50);
    // cylinder_paths() requests two top interface layers below the roof at layer 25, over a load 0.9 mm across 2.6 mm
    // from the axis of a trunk of radius 4, printed as one wall.
    const double roof_z = 1. + 25 * layer_height;
    const double lowest_interface_z = roof_z - layer_height;
    const double reach = 0.5 * (0.25 + line_width);
    const Polygons core{make_circle_num_segments(scale_(4. - 2.5 * line_width), 256)};
    bool grown = false;
    for (size_t i = 1; i < layers.size(); ++i) {
        const Slice &layer = layers[i];
        CAPTURE(base, pattern, layer.z);
        CHECK(unanchored_components(layer.material, layers[i - 1].material) == 0);
        if (layer.z > roof_z + geometry_tolerance) {
            CHECK(bead_length(beads, layer.z) <= cylinder_length_bound(base));
            CHECK(intersection(layer.material, core).empty());
        } else if (layer.z < lowest_interface_z - geometry_tolerance) {
            // The trees under the load stand in the trunk below it.
            grown = grown || ! intersection(layer.material, core).empty();
        } else if (std::abs(layer.z - lowest_interface_z) <= geometry_tolerance) {
            // The lowest layer of the interface lies within reach of the material below, but for stretches shorter
            // than a line, which bridge nothing.
            Polylines axes;
            for (const Bead &bead : beads)
                if (bead.role == erSupportMaterialInterface && std::abs(bead.z - layer.z) <= geometry_tolerance)
                    axes.emplace_back(Polyline({bead.a, bead.b}));
            REQUIRE_FALSE(axes.empty());
            for (const Polyline &piece : diff_pl(axes, offset(layers[i - 1].material, scaled<float>(reach + geometry_tolerance))))
                CHECK(unscaled<double>(piece.length()) < line_width);
        }
    }
    CHECK(grown);
}

TEST_CASE("Organic sparse bottom interfaces carry inner trees between their pattern lines", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    const double spacing = GENERATE(0., 1., 2.5);
    const double phase = GENERATE(0., .25, .5, .75, 1., 1.25);
    const bool wide_interface = GENERATE(false, true);
    CAPTURE(spacing, phase, wide_interface);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"initial_layer_line_width", .22}, {"tree_support_wall_count", 1}, {"tree_support_tip_diameter", .22},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_branch_angle_organic", 0}, {"tree_support_branch_diameter_angle", 0},
        {"support_on_build_plate_only", 0}, {"support_interface_bottom_layers", 1}, {"support_bottom_interface_spacing", spacing},
        {"support_bottom_z_distance", .1}, {"support_top_z_distance", .1}, {"support_angle", 0},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    if (wide_interface) {
        settings.set_deserialize_strict({{"nozzle_diameter", "0.2,0.8"}, {"line_width", 0.}, {"support_line_width", 0.},
            {"support_filament", 1}, {"support_interface_filament", 2}, {"filament_diameter", "1.75,1.75"},
            {"filament_colour", "#FF0000;#00FF00"}, {"flush_volumes_matrix", "0,280,280,0"},
            {"printer_extruder_id", "1,2"}, {"printer_extruder_variant", "Direct Drive Standard,Direct Drive Standard"},
            {"single_extruder_multi_material", 0}, {"filament_map", "1,2"}});
    }
    TriangleMesh mesh = make_cube(16., 16., .2), load_mesh = make_cube(.4, .4, .5);
    mesh.translate(-8.f, -8.f, 0.f);
    load_mesh.translate(float(phase - .2), float(phase - .2), 1.2f);
    mesh.merge(load_mesh);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    print.process();
    object.clear_support_layers();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const Polygons body{make_circle_num_segments(scale_(8.), 256)};
    Polygon load = make_circle_num_segments(scale_(wide_interface ? 1.1 : .2), 256);
    Polygon roi = make_circle_num_segments(scale_(wide_interface ? 1.5 : .7), 256);
    load.translate(Point::new_scale(phase, phase));
    roi.translate(Point::new_scale(phase, phase));
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops, interfaces, indexed(11, nullptr);
    std::vector<Polygons> roofs(11), masks(11);
    // Prescribed sections isolate an internal tree ending on a sparse interface, with a real model and Z gap below it.
    for (size_t i = 3; i < 10; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = body;
        bases.push_back(&layer);
        indexed[i] = &layer;
    }
    auto &lower = TreeSupport3D::layer_allocate(storage, SupporLayerType::BottomInterface, sp, tree, 3);
    lower.polygons = body;
    interfaces.push_back(&lower);
    roofs[3] = body;
    auto &top = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, 10);
    top.polygons = {load};
    tops.push_back(&top);
    roofs[10] = top.polygons;
    TreeSupport3D::organic_grow_trees_inside_hollow_bodies(indexed, roofs, masks, tree, scale_(.235), params.first_layer_flow.scaled_width(),
                                                           TreeSupport3D::organic_roof_angles(object, params));
    const SupportGeneratorLayersPtr none;
    auto raft = generate_raft_base(object, params, sp, tops, interfaces, none, bases, storage);
    trim_support_layers_by_exclusion_volumes(object, raft, none, tops, bases, interfaces, none);
    generate_support_layers(object, raft, none, tops, bases, interfaces, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, raft, none, tops, bases, interfaces, none);
    const auto before = path_beads(object);
    const Polygons first_tree = intersection(at_z(before, .5), Polygons{roi});
    REQUIRE_FALSE(first_tree.empty());
    CHECK(unanchored_components(first_tree, at_z(before, .4)) == 0);
    CHECK(remove_floating_support_crumbs(object, scaled<double>(1.) * params.support_material_flow.scaled_width()) == 0);
    CHECK_FALSE(intersection(at_z(path_beads(object), 1.1), Polygons{load}).empty());
}

TEST_CASE("Organic inner trees fuse with the walls of a body that shares them with an interface", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // An interface on the layer of a hollow body makes the two share their walls. A tree beside the wall, fusing with it by
    // a quarter of a line as organic_grow_trees_inside_hollow_bodies() grows it and a little more than a line across beyond
    // that, prints a loop all the same, which the layer above may stand on.
    const bool interface = GENERATE(false, true);
    CAPTURE(interface);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 0}, {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .2)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    print.process();
    object.clear_support_layers();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const double radius = 2.;
    Polygon body = make_circle_num_segments(scale_(radius), 256);
    body.translate(Point::new_scale(5., 0.));
    // A tree from three quarters of a line inside the outline to 0.24 mm farther in, over a sixth of a turn.
    Polygon tree_shape;
    for (int i = 0; i <= 32; ++ i) {
        const double angle = PI + (i / 32. - .5) * PI / 3.;
        tree_shape.points.push_back(Point::new_scale(5. + (radius - .75 * line_width) * std::cos(angle), (radius - .75 * line_width) * std::sin(angle)));
    }
    for (int i = 32; i >= 0; -- i) {
        const double angle = PI + (i / 32. - .5) * PI / 3.;
        tree_shape.points.push_back(Point::new_scale(5. + (radius - .75 * line_width - .24) * std::cos(angle),
            (radius - .75 * line_width - .24) * std::sin(angle)));
    }
    Polygon contact = make_circle_num_segments(scale_(.5), 64);
    contact.translate(Point::new_scale(8.5, 0.));
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, interfaces;
    for (size_t i = 3; i < 7; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = { body };
        if (i == 5)
            layer.inner_trees = { tree_shape };
        bases.push_back(&layer);
    }
    if (interface) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopInterface, sp, tree, 5);
        layer.polygons = { contact };
        interfaces.push_back(&layer);
    }
    const SupportGeneratorLayersPtr none;
    auto raft = generate_raft_base(object, params, sp, none, interfaces, none, bases, storage);
    generate_support_layers(object, raft, none, none, bases, interfaces, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, raft, none, none, bases, interfaces, none);
    const double z = bases[2]->print_z;
    REQUIRE(at_z(path_beads(object), z).size() > 0);
    // The middle of the tree lies more than half a line from the axis of the wall: a loop of the tree covers it.
    CHECK(contains(at_z(path_beads(object), z), Point::new_scale(5. - radius + .75 * line_width + .12, 0.)));
}

TEST_CASE("Organic inner trees print beside the corners and the hairs of the interfaces of their layer", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // Rounded where it passes a corner of an interface, a tree reaches a few microns into it, and an interface may
    // have hairs as narrow, which print nothing. A loop not much longer than a line prints all the same: what the layer
    // above prints stands on it.
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1},
        {"initial_layer_print_height", .1}, {"support_on_build_plate_only", 0},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .2)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    print.process();
    object.clear_support_layers();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const double width = params.support_material_flow.width();
    const float  half  = .5f * float(scale_(width));
    // Discs of the least radius of a tree in a wide body, each cut and rounded as
    // organic_grow_trees_inside_hollow_bodies() does it, with a corner of an interface reaching into it, from beside
    // its middle to its edge. In the last row smaller ones, which print a loop less than two lines long, with a hair
    // that they were not cut by reaching as far into them.
    Polygons roofs, trees;
    for (int row = 0; row < 9; ++ row)
        for (int column = 0; column < 12; ++ column) {
            const Vec2d  center(5. + 3. * column, 3. * row);
            const auto   point  = [&center](const double x, const double y) {
                return Point::new_scale(center.x() + x, center.y() + y);
            };
            const double from   = (.05 + .08 * column) * width;
            const double spread = (20. + 8. * row) * PI / 180.;
            const bool   hair   = row == 8;
            const Polygon roof  = hair ?
                Polygon({point(from, 0.), point(1.2, -.002), point(1.2, .002)}) :
                Polygon({point(from, 0.), point(from + std::cos(spread), -std::sin(spread)),
                         point(from + std::cos(spread), std::sin(spread))});
            Polygon disc = make_circle(scale_((hair ? .73 : 1.) * width), scaled<double>(.005));
            disc.translate(point(0., 0.));
            const Polygons shape = opening(hair ? Polygons{disc} : diff(Polygons{disc}, Polygons{roof}), half, jtRound,
                scaled<double>(.005));
            for (ExPolygon &part : union_ex(shape)) {
                const Polygons loops = offset(part, -half);
                if (std::any_of(loops.begin(), loops.end(),
                                [width](const Polygon &loop) { return loop.length() >= 1.15 * scale_(width); }))
                    append(trees, to_polygons(std::move(part)));
            }
            roofs.push_back(roof);
        }
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, interfaces;
    for (size_t i = 3; i < 7; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = { Polygon({Point::new_scale(2., -3.), Point::new_scale(41., -3.), Point::new_scale(41., 27.),
                                    Point::new_scale(2., 27.)}) };
        if (i == 5)
            layer.inner_trees = trees;
        bases.push_back(&layer);
    }
    auto &interface = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopInterface, sp, tree, 5);
    interface.polygons = roofs;
    interfaces.push_back(&interface);
    const SupportGeneratorLayersPtr none;
    generate_support_layers(object, none, none, none, bases, interfaces, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, none, bases,
        interfaces, none);
    Polygons beads;
    for (const Bead &bead : path_beads(object))
        if (bead.role == erSupportMaterial && std::abs(bead.z - bases[2]->print_z) <= geometry_tolerance)
            append(beads, footprint(bead));
    beads = union_(beads);
    REQUIRE(trees.size() > 60);
    for (const Polygon &shape : trees) {
        const Point middle = get_extents(shape).center();
        CAPTURE(unscaled(middle.x()), unscaled(middle.y()), unscaled(unscaled(shape.area())));
        CHECK(area(intersection(Polygons{shape}, beads)) > .5 * shape.area());
    }
}

TEST_CASE("Organic leaning roots acquire a printable interface under their bead edge", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    const double lean = GENERATE(.28, .34, .40, .46, .50, .54);
    CAPTURE(lean);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_interface_bottom_layers", 1}, {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", .1}});
    Model model;
    Print print;
    TriangleMesh pedestal = make_cube(16., 16., .2);
    pedestal.translate(-8.f, -8.f, 0.f);
    init_print(std::vector<TriangleMesh>{std::move(pedestal)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    print.process();
    object.clear_support_layers();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    SupportLayer &lower = *object.add_support_layer(0, 0, .1, .4);
    SupportLayer &upper = *object.add_support_layer(1, 1, .1, .5);
    Polygon root = make_circle_num_segments(scale_(.12), 256);
    root.translate(Point::new_scale(lean, 0.));
    const Flow base(.2f, .1f, .2f);
    extrusion_entities_append_paths(upper.support_fills.entities, Polylines{root.split_at_first_point()},
        erSupportMaterial, base.mm3_per_mm(), base.width(), base.height());
    std::vector<SupportGeneratorLayer> interfaces(1);
    interfaces.front().layer_type = SupporLayerType::BottomInterface;
    interfaces.front().print_z = .4;
    interfaces.front().height = .1;
    interfaces.front().polygons = {make_circle_num_segments(scale_(.4), 256)};
    organic_anchor_interfaces({&lower, &upper}, interfaces, params);
    const auto material = [](const SupportLayer &layer) {
        Polygons result;
        for_each_extrusion_path(layer.support_fills, [&](const ExtrusionPath &path) {
            append(result, organic_bead(path.as_polyline(), scale_(path.width)));
        });
        return union_(result);
    };
    const Polygons below = material(lower);
    REQUIRE_FALSE(below.empty());
    CHECK(unanchored_components(material(upper), below) == 0);
    CHECK(diff(below, offset(interfaces.front().polygons, scaled<float>(geometry_tolerance))).empty());
    for_each_extrusion_path(lower.support_fills, [](const ExtrusionPath &path) {
        CHECK(path.as_polyline().length() >= scale_(path.width) - SCALED_EPSILON);
        CHECK_THAT(path.width, Catch::Matchers::WithinAbs(.4, EPSILON));
    });
    // The lower interface has permitted model footing; cleanup must retain the upper stem as well as classify contact.
    CHECK(remove_floating_support_crumbs(object, scaled<double>(1.) * params.support_material_flow.scaled_width()) == 0);
    CHECK_FALSE(upper.support_fills.empty());
}

TEST_CASE("Organic bottom interfaces anchor the run of a load hanging on from where it stands", "[TreeSupport][Organic][Material][Regression]")
{
    // A base path 0.2 mm wide and 10 mm long stands at its start on an interface path 1 mm long, its run beyond in the air
    // over a strip of bottom interface, across the lines of the bottom interface at an angle. Lines 2.5 mm apart under a
    // strip 0.5 mm wide, and 0.2 mm apart under a strip a little wider, where a grid of short lines touching the path
    // takes the place of an anchor along it.
    struct Case { double angle, width, spacing; };
    const Case c = GENERATE(Case{ 0., .5, 2.5 }, Case{ PI / 4., .5, 2.5 }, Case{ PI / 12., .504822, .2 },
        Case{ PI / 10., .525152, .2 });
    CAPTURE(c.angle, c.width, c.spacing);
    const double angle = c.angle;
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_interface_bottom_layers", 1}, {"support_on_build_plate_only", 0}, {"layer_height", .1},
        {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.bottom_interface_spacing = c.spacing;
    SupportLayer &lower = *object.add_support_layer(0, 0, .1, .4);
    SupportLayer &upper = *object.add_support_layer(1, 1, .1, .5);
    const Flow base(.2f, .1f, .4f), interface(.4f, .1f, .4f);
    Polyline load(Point::new_scale(0., 0.), Point::new_scale(10., 0.));
    Polyline footing(Point::new_scale(0., 0.), Point::new_scale(1., 0.));
    Polygon  strip({ Point::new_scale(-.3, -.5 * c.width), Point::new_scale(10.3, -.5 * c.width), Point::new_scale(10.3, .5 * c.width),
        Point::new_scale(-.3, .5 * c.width) });
    load.rotate(angle);
    footing.rotate(angle);
    strip.rotate(angle);
    extrusion_entities_append_paths(upper.support_fills.entities, Polylines{load}, erSupportMaterial, base.mm3_per_mm(), base.width(),
        base.height());
    extrusion_entities_append_paths(lower.support_fills.entities, Polylines{footing}, erSupportMaterialInterface, interface.mm3_per_mm(),
        interface.width(), interface.height());
    std::vector<SupportGeneratorLayer> interfaces(1);
    interfaces.front().layer_type = SupporLayerType::BottomInterface;
    interfaces.front().print_z = .4;
    interfaces.front().height = .1;
    interfaces.front().polygons = {strip};
    organic_anchor_interfaces({&lower, &upper}, interfaces, params);
    Polygons material;
    for_each_extrusion_path(lower.support_fills, [&](const ExtrusionPath &path) {
        append(material, organic_bead(path.as_polyline(), scale_(path.width)));
    });
    // What of the load lies farther than half its width from the interface below.
    double hanging = 0.;
    for (const Polyline &run : diff_pl(Polylines{load}, offset(union_(material), scale_(.11), jtRound, SCALED_EPSILON)))
        hanging += unscale<double>(run.length());
    CHECK_THAT(hanging, Catch::Matchers::WithinAbs(0., 1e-6));
}

TEST_CASE("Organic bottom interfaces anchor each load by what its own width reaches", "[TreeSupport][Organic][Material][Regression]")
{
    // Base paths 4 mm apart, each of a width of its own from 0.45 to 0.94 mm, start on an interface path 0.4 mm wide
    // and run on beside it. The beads of the even rows overlap that of the interface all along, those of the odd rows
    // run 0.04 mm beside it: only the odd rows get an anchor.
    constexpr int rows = 50;
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_interface_bottom_layers", 1}, {"support_on_build_plate_only", 0},
        {"layer_height", .1}, {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.bottom_interface_spacing = 2.5;
    SupportLayer &lower = *object.add_support_layer(0, 0, .1, .4);
    SupportLayer &upper = *object.add_support_layer(1, 1, .1, .5);
    const Flow interface(.4f, .1f, .4f);
    const auto row = [](const int i, const double beside) {
        return Polyline({ Point::new_scale(0., 4. * i), Point::new_scale(.5, 4. * i + beside),
            Point::new_scale(3.5, 4. * i + beside) });
    };
    for (int i = 0; i < rows; ++ i) {
        const Flow   base(float(.45 + .01 * i), .1f, .4f);
        const double beside = .5 * (double(base.width()) + .4) + (i % 2 == 0 ? -.02 : .04);
        extrusion_entities_append_paths(lower.support_fills.entities, Polylines{row(i, 0.)}, erSupportMaterialInterface,
            interface.mm3_per_mm(), interface.width(), interface.height());
        extrusion_entities_append_paths(upper.support_fills.entities, Polylines{row(i, beside)}, erSupportMaterial,
            base.mm3_per_mm(), base.width(), base.height());
    }
    std::vector<SupportGeneratorLayer> interfaces(1);
    interfaces.front().layer_type = SupporLayerType::BottomInterface;
    interfaces.front().print_z = .4;
    interfaces.front().height = .1;
    interfaces.front().polygons = {Polygon({ Point::new_scale(-2., -2.), Point::new_scale(5., -2.),
        Point::new_scale(5., 4. * rows), Point::new_scale(-2., 4. * rows) })};
    organic_anchor_interfaces({&lower, &upper}, interfaces, params);
    std::vector<int> paths(rows, 0);
    for_each_extrusion_path(lower.support_fills, [&paths](const ExtrusionPath &path) {
        ++ paths.at(size_t(std::lround(unscale<double>(path.first_point().y()) / 4.)));
    });
    for (int i = 0; i < rows; ++ i) {
        CAPTURE(i);
        CHECK(paths[i] == (i % 2 == 0 ? 1 : 2));
    }
}

TEST_CASE("Organic bottom interfaces lay one anchor under the loads it holds together", "[TreeSupport][Organic][Material][Regression]")
{
    // Rows 4 mm apart of two base paths 0.45 mm wide crossing in the air over a bottom interface. An anchor along
    // either holds the other too, all but less than a width at each end of it, though anchors of its own would fit
    // there. The loads near a new anchor are checked again, and those of the other rows left as they hang: each row
    // takes one anchor, and no more.
    constexpr int rows = 20;
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_interface_bottom_layers", 1}, {"support_on_build_plate_only", 0},
        {"layer_height", .1}, {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.bottom_interface_spacing = 2.5;
    SupportLayer &lower = *object.add_support_layer(0, 0, .1, .4);
    SupportLayer &upper = *object.add_support_layer(1, 1, .1, .5);
    const Flow base(.45f, .1f, .4f), interface(.4f, .1f, .4f);
    // A line of the interface far from the rows.
    extrusion_entities_append_paths(lower.support_fills.entities,
        Polylines{Polyline(Point::new_scale(0., 4. * rows), Point::new_scale(3., 4. * rows))},
        erSupportMaterialInterface, interface.mm3_per_mm(), interface.width(), interface.height());
    for (int i = 0; i < rows; ++ i)
        extrusion_entities_append_paths(upper.support_fills.entities,
            Polylines{Polyline(Point::new_scale(.64, 4. * i), Point::new_scale(2.36, 4. * i)),
                Polyline(Point::new_scale(1.5, 4. * i - .86), Point::new_scale(1.5, 4. * i + .86))}, erSupportMaterial,
            base.mm3_per_mm(), base.width(), base.height());
    std::vector<SupportGeneratorLayer> interfaces(1);
    interfaces.front().layer_type = SupporLayerType::BottomInterface;
    interfaces.front().print_z = .4;
    interfaces.front().height = .1;
    interfaces.front().polygons = {Polygon({ Point::new_scale(-3., -3.), Point::new_scale(6., -3.),
        Point::new_scale(6., 4. * rows + 2.), Point::new_scale(-3., 4. * rows + 2.) })};
    organic_anchor_interfaces({&lower, &upper}, interfaces, params);
    std::vector<int> anchors(rows + 1, 0);
    for_each_extrusion_path(lower.support_fills, [&anchors](const ExtrusionPath &path) {
        ++ anchors.at(size_t(std::lround(unscale<double>(path.first_point().y()) / 4.)));
    });
    CHECK(anchors == std::vector<int>(rows + 1, 1));
}

TEST_CASE("Organic bottom interfaces lay no anchor over another", "[TreeSupport][Organic][Material][Regression]")
{
    // Two base paths cross in the air over a bottom interface. The anchor along one of them takes the space where they
    // cross, and the other gets one on each side of it.
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_interface_bottom_layers", 1}, {"support_on_build_plate_only", 0},
        {"layer_height", .1}, {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.bottom_interface_spacing = 2.5;
    SupportLayer &lower = *object.add_support_layer(0, 0, .1, .4);
    SupportLayer &upper = *object.add_support_layer(1, 1, .1, .5);
    const Flow base(.5f, .1f, .4f), interface(.4f, .1f, .4f);
    // A line of the interface far from them.
    extrusion_entities_append_paths(lower.support_fills.entities,
        Polylines{Polyline(Point::new_scale(0., 10.), Point::new_scale(3., 10.))}, erSupportMaterialInterface,
        interface.mm3_per_mm(), interface.width(), interface.height());
    extrusion_entities_append_paths(upper.support_fills.entities,
        Polylines{Polyline(Point::new_scale(0., 0.), Point::new_scale(3., 0.)),
            Polyline(Point::new_scale(1.5, -1.5), Point::new_scale(1.5, 1.5))}, erSupportMaterial,
        base.mm3_per_mm(), base.width(), base.height());
    std::vector<SupportGeneratorLayer> interfaces(1);
    interfaces.front().layer_type = SupporLayerType::BottomInterface;
    interfaces.front().print_z = .4;
    interfaces.front().height = .1;
    interfaces.front().polygons = {Polygon({ Point::new_scale(-3., -3.), Point::new_scale(6., -3.),
        Point::new_scale(6., 12.), Point::new_scale(-3., 12.) })};
    organic_anchor_interfaces({&lower, &upper}, interfaces, params);
    // A little narrower than printed: the anchors beside the first one touch it.
    std::vector<Polygons> beads;
    for_each_extrusion_path(lower.support_fills, [&beads](const ExtrusionPath &path) {
        beads.emplace_back(organic_bead(path.as_polyline(), scale_(path.width - .01)));
    });
    CHECK(beads.size() == 4);
    for (size_t i = 0; i < beads.size(); ++ i)
        for (size_t j = i + 1; j < beads.size(); ++ j) {
            CAPTURE(i, j);
            CHECK(intersection(beads[i], beads[j]).empty());
        }
}

TEST_CASE("Organic top interfaces anchor a body wall running between their lines", "[TreeSupport][Organic][Material][Regression]")
{
    // A wall of a body 0.2 mm wide and 10 mm long stands at its start on an interface path 1 mm long, its run beyond in
    // the air over a strip of a roof receding going up: the top interface or the top contact of the layer below, which
    // the bodies stand on as on solid material while its lines are 2.5 mm apart. Its lines anchor the wall as those of a
    // bottom interface do, where the body under the roof prints a wall under the anchor. Where it prints a gap there,
    // the anchor would stand on nothing, and the wall hangs as it did, with a bottom interface elsewhere on the layer
    // too. On a belt the anchor may rest on the sloping floor, and is kept.
    const SupporLayerType type = GENERATE(SupporLayerType::TopInterface, SupporLayerType::TopContact);
    const bool body_under = GENERATE(true, false);
    const bool beside_bottom = GENERATE(false, true);
    const bool belt = GENERATE(false, true);
    CAPTURE(int(type), body_under, beside_bottom, belt);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_interface_bottom_layers", 0}, {"support_on_build_plate_only", 0}, {"layer_height", .1},
        {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.top_interface_spacing = 2.5;
    SupportLayer &body  = *object.add_support_layer(0, 0, .1, .3);
    SupportLayer &lower = *object.add_support_layer(1, 1, .1, .4);
    SupportLayer &upper = *object.add_support_layer(2, 2, .1, .5);
    const Flow base(.2f, .1f, .4f), interface(.4f, .1f, .4f);
    const Polyline body_wall(Point::new_scale(0., body_under ? 0. : 1.), Point::new_scale(10., body_under ? 0. : 1.));
    extrusion_entities_append_paths(body.support_fills.entities, Polylines{body_wall}, erSupportMaterial, interface.mm3_per_mm(),
        interface.width(), interface.height());
    const Polyline load(Point::new_scale(0., 0.), Point::new_scale(10., 0.));
    const Polyline footing(Point::new_scale(0., 0.), Point::new_scale(1., 0.));
    const Polygon  strip({ Point::new_scale(-.3, -.25), Point::new_scale(10.3, -.25), Point::new_scale(10.3, .25),
        Point::new_scale(-.3, .25) });
    extrusion_entities_append_paths(upper.support_fills.entities, Polylines{load}, erSupportMaterial, base.mm3_per_mm(), base.width(),
        base.height());
    extrusion_entities_append_paths(lower.support_fills.entities, Polylines{footing}, erSupportMaterialInterface, interface.mm3_per_mm(),
        interface.width(), interface.height());
    SupportGeneratorLayer roof;
    roof.layer_type = type;
    roof.print_z = .4;
    roof.height = .1;
    roof.polygons = {strip};
    SupportGeneratorLayer bottom;
    bottom.layer_type = SupporLayerType::BottomInterface;
    bottom.print_z    = .4;
    bottom.height     = .1;
    bottom.polygons   = { Polygon({ Point::new_scale(50., 0.), Point::new_scale(51., 0.), Point::new_scale(51., 1.),
        Point::new_scale(50., 1.) }) };
    const SupportGeneratorLayersPtr roofs{&roof}, none;
    std::vector<SupportGeneratorLayer> interfaces = type == SupporLayerType::TopContact ?
        organic_interface_layers(none, roofs) : organic_interface_layers(roofs, none);
    if (beside_bottom)
        interfaces.push_back(std::move(bottom));
    organic_anchor_interfaces({&body, &lower, &upper}, interfaces, params, belt);
    Polygons material;
    for_each_extrusion_path(lower.support_fills, [&](const ExtrusionPath &path) {
        append(material, organic_bead(path.as_polyline(), scale_(path.width)));
    });
    // What of the wall lies farther than half its width from the interface below.
    double hanging = 0.;
    for (const Polyline &run : diff_pl(Polylines{load}, offset(union_(material), scale_(.11), jtRound, SCALED_EPSILON)))
        hanging += unscale<double>(run.length());
    if (body_under || belt)
        CHECK_THAT(hanging, Catch::Matchers::WithinAbs(0., 1e-6));
    else
        CHECK(lower.support_fills.entities.size() == 1);
}

TEST_CASE("Organic interfaces anchor a load over a roof and a bottom interface by the line spacing of each", "[TreeSupport][Organic][Material][Regression]")
{
    // A wall 6 mm long stands on three interface paths 1 mm long and 1.5 mm apart, on a layer whose interface is a roof
    // under the first half of the wall and a bottom interface under the second. Of the runs of the wall between the
    // paths, 0.88 mm over nothing each, the one over the roof spans less than the 2.5 mm between the lines of the roof
    // and gets no anchor, the one over the bottom interface more than the 0.5 mm between its lines and gets one, of
    // interface, as its lines are. The body below prints a wall under all of it, which an anchor over the roof would
    // stand on. The two are layers of their own, or one layer that records which part of it is a bottom interface.
    const bool one_layer = GENERATE(false, true);
    CAPTURE(one_layer);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_interface_bottom_layers", 0}, {"support_on_build_plate_only", 0},
        {"layer_height", .1}, {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.top_interface_spacing           = 2.5;
    params.bottom_interface_spacing        = .5;
    SupportLayer &body  = *object.add_support_layer(0, 0, .1, .3);
    SupportLayer &lower = *object.add_support_layer(1, 1, .1, .4);
    SupportLayer &upper = *object.add_support_layer(2, 2, .1, .5);
    const Flow base(.2f, .1f, .4f), interface(.4f, .1f, .4f);
    const auto line = [](double from, double to) {
        return Polyline(Point::new_scale(from, 0.), Point::new_scale(to, 0.));
    };
    extrusion_entities_append_paths(body.support_fills.entities, Polylines{line(0., 6.)}, erSupportMaterial,
        interface.mm3_per_mm(), interface.width(), interface.height());
    extrusion_entities_append_paths(lower.support_fills.entities, Polylines{line(0., 1.), line(2.5, 3.5), line(5., 6.)},
        erSupportMaterialInterface, interface.mm3_per_mm(), interface.width(), interface.height());
    extrusion_entities_append_paths(upper.support_fills.entities, Polylines{line(0., 6.)}, erSupportMaterial,
        base.mm3_per_mm(), base.width(), base.height());
    const auto rectangle = [](double x0, double x1) {
        return Polygon({Point::new_scale(x0, -.25), Point::new_scale(x1, -.25), Point::new_scale(x1, .25),
            Point::new_scale(x0, .25)});
    };
    SupportGeneratorLayer roof;
    roof.layer_type = SupporLayerType::TopInterface;
    roof.print_z    = .4;
    roof.height     = .1;
    roof.polygons   = {rectangle(-.3, one_layer ? 6.3 : 3.)};
    if (one_layer)
        roof.bottom_interface_polygons = {rectangle(3., 6.3)};
    SupportGeneratorLayer bottom;
    bottom.layer_type = SupporLayerType::BottomInterface;
    bottom.print_z    = .4;
    bottom.height     = .1;
    bottom.polygons   = {rectangle(3., 6.3)};
    const SupportGeneratorLayersPtr    roofs{&roof}, none;
    std::vector<SupportGeneratorLayer> interfaces = organic_interface_layers(roofs, none);
    if (! one_layer)
        interfaces.push_back(std::move(bottom));
    organic_anchor_interfaces({&body, &lower, &upper}, interfaces, params);
    // The paths of the layer by their middle: the three it had lie elsewhere.
    size_t over_roof = 0, over_bottom = 0;
    for_each_extrusion_path(lower.support_fills, [&](const ExtrusionPath &path) {
        const double middle = unscaled<double>(get_extents(path.as_polyline()).center().x());
        over_roof += middle > 1. && middle < 2.5 ? 1 : 0;
        over_bottom += middle > 3.5 && middle < 5. ? 1 : 0;
        CHECK(path.role() == erSupportMaterialInterface);
    });
    CHECK(over_roof == 0);
    CHECK(over_bottom > 0);
}

TEST_CASE("Organic roofs carry none of their pattern down to the roof below", "[TreeSupport][Organic][Material][Regression]")
{
    // A wall 10 mm long stands on a line of the top interface of the layer below, which lies over another layer of top
    // interface printing no line there. The roof prints its pattern whatever lies over it: the line holding the wall is
    // no load of the roof below, which gets no anchor. So it is where a bottom interface lies elsewhere on the layer of
    // the line, whose own pattern goes down.
    const bool beside_bottom = GENERATE(false, true);
    CAPTURE(beside_bottom);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 0}, {"layer_height", .1}, {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.top_interface_spacing = 2.5;
    params.bottom_interface_spacing = 2.5;
    SupportLayer &lowest = *object.add_support_layer(0, 0, .1, .4);
    SupportLayer &lower  = *object.add_support_layer(1, 1, .1, .5);
    SupportLayer &upper  = *object.add_support_layer(2, 2, .1, .6);
    const Flow base(.2f, .1f, .4f), interface(.4f, .1f, .4f);
    const Polyline line(Point::new_scale(0., 0.), Point::new_scale(10., 0.));
    const Polygon  strip({ Point::new_scale(-.3, -.25), Point::new_scale(10.3, -.25), Point::new_scale(10.3, .25),
        Point::new_scale(-.3, .25) });
    extrusion_entities_append_paths(upper.support_fills.entities, Polylines{line}, erSupportMaterial, base.mm3_per_mm(), base.width(),
        base.height());
    extrusion_entities_append_paths(lower.support_fills.entities, Polylines{line}, erSupportMaterialInterface, interface.mm3_per_mm(),
        interface.width(), interface.height());
    SupportGeneratorLayer roof_upper, roof_lower, bottom;
    for (auto [roof, z] : { std::make_pair(&roof_upper, .5), std::make_pair(&roof_lower, .4) }) {
        roof->layer_type = SupporLayerType::TopInterface;
        roof->print_z    = z;
        roof->height     = .1;
        roof->polygons   = { strip };
    }
    bottom.layer_type = SupporLayerType::BottomInterface;
    bottom.print_z    = .5;
    bottom.height     = .1;
    bottom.polygons   = { Polygon({ Point::new_scale(50., 0.), Point::new_scale(51., 0.), Point::new_scale(51., 1.),
        Point::new_scale(50., 1.) }) };
    SupportGeneratorLayersPtr roofs{ &roof_upper, &roof_lower };
    if (beside_bottom)
        roofs.push_back(&bottom);
    organic_anchor_interfaces({&lowest, &lower, &upper}, organic_interface_layers(roofs, {}), params);
    CHECK(lowest.support_fills.entities.empty());
    CHECK(lower.support_fills.entities.size() == 1);
}

TEST_CASE("Organic anchors on a stack of roofs are left out where the lowest would hang", "[TreeSupport][Organic][Material][Regression]")
{
    // A wall 10 mm long over three layers of top interface whose patterns print nothing under it. The anchor holding it
    // is carried down from roof to roof. Where the support below the lowest one prints a wall under all of it, all
    // three stay, and so they do on walls across it 1.2 mm apart: the support spans 0.7 mm between its beads and a
    // line more on both sides. On a wall 0.25 mm beside it, which a body leaning by a layer or two gives, they stay
    // too. Of a wall under one half of it, that half stays. Where the wall runs elsewhere, along the side of the
    // anchor, reaching under its edge only, or across one end of it, the lowest anchor would hang, and so would those
    // above it. Where the lowest roof prints lines across it 2.1 mm apart, a line every 2.5 mm as the roofs are to,
    // they hold the anchors over them, and none is laid between them.
    enum class Below { Under, Crossing, Shifted, Half, Elsewhere, Beside, Across, Roof };
    const Below below = GENERATE(Below::Under, Below::Crossing, Below::Shifted, Below::Half, Below::Elsewhere,
        Below::Beside, Below::Across, Below::Roof);
    CAPTURE(int(below));
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_on_build_plate_only", 0}, {"layer_height", .1},
        {"initial_layer_print_height", .1}, {"support_base_pattern", "default"}, {"support_line_width", .4}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.top_interface_spacing = 2.5;
    const Flow base(.4f, .1f, .4f);
    const auto line = [](double x0, double y0, double x1, double y1) {
        return Polyline(Point::new_scale(x0, y0), Point::new_scale(x1, y1));
    };
    const Polygon strip({ Point::new_scale(-.3, -.25), Point::new_scale(10.3, -.25), Point::new_scale(10.3, .25),
        Point::new_scale(-.3, .25) });
    std::vector<SupportLayer*>         layers;
    std::vector<SupportGeneratorLayer> storage(3);
    SupportGeneratorLayersPtr          roofs;
    for (int i = 0; i < 5; ++ i)
        layers.push_back(object.add_support_layer(i, i, .1, .4 + .1 * i));
    for (int i = 0; i < 3; ++ i) {
        storage[i].layer_type = SupporLayerType::TopInterface;
        storage[i].print_z    = layers[i + 1]->print_z;
        storage[i].height     = .1;
        storage[i].polygons   = { strip };
        roofs.push_back(&storage[i]);
    }
    extrusion_entities_append_paths(layers.back()->support_fills.entities, Polylines{line(0., 0., 10., 0.)},
        erSupportMaterial, base.mm3_per_mm(), base.width(), base.height());
    Polylines walls;
    switch (below) {
    case Below::Under:     walls = { line(0., 0., 10., 0.) }; break;
    case Below::Crossing:
        for (const double x : { .4, 2., 3.6, 5.2, 6.8, 8.4, 10. })
            walls.push_back(line(x, -1., x, 1.));
        break;
    case Below::Roof:
        for (const double x : { 0., 2.5, 5., 7.5, 10. })
            extrusion_entities_append_paths(layers[1]->support_fills.entities, Polylines{line(x, -.25, x, .25)},
                erSupportMaterialInterface, base.mm3_per_mm(), base.width(), base.height());
        break;
    case Below::Shifted:   walls = { line(0., .25, 10., .25) }; break;
    case Below::Half:      walls = { line(0., 0., 5., 0.) }; break;
    case Below::Elsewhere: walls = { line(0., 3., 10., 3.) }; break;
    case Below::Beside:    walls = { line(0., .39, 10., .39) }; break;
    case Below::Across:    walls = { line(.5, -1., .5, 1.) }; break;
    }
    extrusion_entities_append_paths(layers.front()->support_fills.entities, std::move(walls), erSupportMaterial,
        base.mm3_per_mm(), base.width(), base.height());
    organic_anchor_interfaces(layers, organic_interface_layers(roofs, {}), params);
    const double length = below == Below::Half ? 5. :
        below == Below::Elsewhere || below == Below::Beside || below == Below::Across ? 0. : 10.;
    if (below == Below::Roof)
        CHECK(layers[1]->support_fills.entities.size() == 5);
    // An end may reach up to a line past what it lies on.
    for (int i = below == Below::Roof ? 2 : 1; i < 4; ++ i) {
        CAPTURE(i);
        double laid = 0.;
        for (const ExtrusionEntity *entity : layers[i]->support_fills.entities)
            laid += unscale<double>(entity->length());
        CHECK_THAT(laid, Catch::Matchers::WithinAbs(length, .8));
    }
}

TEST_CASE("Organic anchors on a roof get an anchor under them where a line below only touches them",
    "[TreeSupport][Organic][Material][Regression]")
{
    // A wall 2.4 mm long over two layers of top interface, the upper of which prints nothing under it and gets an
    // anchor there. On the lower one a line of its pattern runs along the anchor. Where they only touch, 0.35 mm
    // apart, the anchor does not stand on the line: it was left out as hanging, and the wall hung, for no anchor went
    // under it. It gets one beside the line, and stays, also where the free space is wide enough for a bead across it
    // or along its middle, which would hold little of the anchor, and where it is hardly wider than a bead and closed
    // at one end: a bead goes into it once, not there and back, also where the line on one side of it, whichever, is
    // the shorter one, so that the way back is but a part of the way. Where it lies on half of the line, it needs none,
    // nor where it bridges two lines across it 1.7 mm from middle to middle, no farther than any load may over a roof
    // that prints a line every millimetre, nor on a belt, where nothing is left out, nor where it lies on a bottom
    // interface, and so on the model, though there is a roof elsewhere on its layer.
    enum class Lines { Touching, Apart, Closed, ShortBelow, ShortAbove, Under, Across, OnBottom };
    const Lines pattern = GENERATE(Lines::Touching, Lines::Apart, Lines::Closed, Lines::ShortBelow, Lines::ShortAbove,
        Lines::Under, Lines::Across, Lines::OnBottom);
    const bool  on_belt = GENERATE(false, true);
    CAPTURE(int(pattern), on_belt);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_on_build_plate_only", 0}, {"layer_height", .1},
        {"initial_layer_print_height", .1}, {"support_base_pattern", "default"}, {"support_line_width", .4}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.top_interface_spacing = 1.;
    std::vector<SupportLayer*> layers;
    for (int i = 0; i < 4; ++ i)
        layers.push_back(object.add_support_layer(i, i, .1, .4 + .1 * i));
    std::vector<SupportGeneratorLayer> storage(2);
    SupportGeneratorLayersPtr          roofs;
    for (int i = 0; i < 2; ++ i) {
        storage[i].layer_type = SupporLayerType::TopInterface;
        storage[i].print_z    = layers[i + 1]->print_z;
        storage[i].height     = .1;
        const double y = pattern >= Lines::Apart && pattern <= Lines::ShortAbove ? -1.3 : -.5;
        storage[i].polygons   = { Polygon({ Point::new_scale(-.3, y), Point::new_scale(2.7, y),
            Point::new_scale(2.7, .6), Point::new_scale(-.3, .6) }) };
        roofs.push_back(&storage[i]);
    }
    SupportGeneratorLayer elsewhere;
    if (pattern == Lines::OnBottom) {
        storage.back().layer_type = SupporLayerType::BottomInterface;
        elsewhere.layer_type      = SupporLayerType::TopInterface;
        elsewhere.print_z         = storage.back().print_z;
        elsewhere.height          = .1;
        elsewhere.polygons        = storage.back().polygons;
        elsewhere.polygons.front().translate(Point::new_scale(50., 0.));
        roofs.push_back(&elsewhere);
    }
    const auto add = [](SupportLayer &layer, const Vec2d &from, const Vec2d &to, const ExtrusionRole role) {
        const Flow flow(.4f, .1f, .4f);
        extrusion_entities_append_paths(layer.support_fills.entities,
            Polylines{ Polyline(Point::new_scale(from.x(), from.y()), Point::new_scale(to.x(), to.y())) }, role,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    // Lines side by side all over the support below the roofs, the lines of the lower roof, and the wall.
    for (int i = -3; i <= 3; ++ i)
        add(*layers[0], { -1., .4 * i }, { 3.4, .4 * i }, erSupportMaterial);
    if (pattern == Lines::Across)
        for (const double x : { .35, 2.05 })
            add(*layers[1], { x, -.3 }, { x, .4 }, erSupportMaterialInterface);
    else if (pattern == Lines::ShortBelow || pattern == Lines::ShortAbove) {
        const double side = pattern == Lines::ShortBelow ? 1. : -1.;
        add(*layers[1], { 0., .35 * side }, { 2.8, .35 * side }, erSupportMaterialInterface);
        add(*layers[1], { 1.6, -.48 * side }, { 2.8, -.48 * side }, erSupportMaterialInterface);
        add(*layers[1], { 2.8, -.48 * side }, { 2.8, .35 * side }, erSupportMaterialInterface);
    } else {
        const double y = pattern == Lines::Under ? .2 : .35;
        add(*layers[1], { 0., y }, { 2.4, y }, erSupportMaterialInterface);
        if (pattern == Lines::Apart)
            add(*layers[1], { 0., -1. }, { 2.4, -1. }, erSupportMaterialInterface);
        if (pattern == Lines::Closed) {
            add(*layers[1], { 0., -.48 }, { 2.4, -.48 }, erSupportMaterialInterface);
            add(*layers[1], { 2.2, -.48 }, { 2.2, .35 }, erSupportMaterialInterface);
        }
    }
    const size_t lines = layers[1]->support_fills.entities.size();
    add(*layers[3], { 0., 0. }, { 2.4, 0. }, erSupportMaterial);
    organic_anchor_interfaces(layers, organic_interface_layers(roofs, {}), params, on_belt);
    const bool touching = pattern <= Lines::ShortAbove;
    const ExtrusionEntitiesPtr &printed = layers[1]->support_fills.entities;
    // Of the two ways into the gap the one farther back goes first. Where that is the short one, the rest of the long
    // one follows as a bead of its own.
    REQUIRE(printed.size() == lines + (! touching || on_belt ? 0 : pattern == Lines::ShortAbove ? 2 : 1));
    // Laid once: they cover all they are long and wide, but for the square of a width.
    double   laid_twice = 0.;
    Polygons covered;
    for (size_t i = lines; i < printed.size(); ++ i) {
        const Polyline anchor = printed[i]->as_polyline();
        laid_twice += .4 * unscale<double>(anchor.length()) + .04 * PI;
        append(covered, organic_bead(anchor, scale_(.4)));
    }
    laid_twice -= area(union_(covered)) * SCALING_FACTOR * SCALING_FACTOR;
    CHECK(laid_twice < .16);
    // The anchor under the wall, all along it, and what of it lies on nothing of the lower roof.
    Polygons lower;
    for_each_extrusion_path(layers[1]->support_fills, [&lower](const ExtrusionPath &path) {
        append(lower, organic_bead(path.as_polyline(), scale_(path.width)));
    });
    double laid = 0., hanging = 0.;
    for_each_extrusion_path(layers[2]->support_fills, [&](const ExtrusionPath &path) {
        const Polyline axis = path.as_polyline();
        laid += unscale<double>(axis.length());
        for (const Polyline &part : diff_pl(Polylines{ axis }, offset(union_(lower), scaled<float>(.06))))
            hanging += unscale<double>(part.length());
    });
    CHECK_THAT(laid, Catch::Matchers::WithinAbs(2.4, .4));
    if (touching && ! on_belt)
        CHECK(hanging < .4);
}

TEST_CASE("Organic anchors on a roof print as the support they hold", "[TreeSupport][Organic][Material][Regression]")
{
    // A wall 10 mm long over a strip of roof whose pattern prints nothing under it, on a line of the support below. The
    // anchor holding the wall stands on that line and is printed as the support it holds, a piece of the wall's support
    // under it rather than a piece of interface in it. Over a strip of bottom interface it stands on the model instead,
    // and is printed as the interface. Where the interface is printed by an extruder of its own, the anchor laid out
    // for it is printed as the interface as well. An interface of the other kind 40 mm away on the same layer holds
    // nothing of the wall and changes none of it.
    const bool bottom = GENERATE(false, true);
    const bool merge  = GENERATE(true, false);
    const bool beside = GENERATE(false, true);
    CAPTURE(bottom, merge, beside);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 0}, {"layer_height", .1}, {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    params.can_merge_support_regions = merge;
    params.top_interface_spacing = 2.5;
    params.bottom_interface_spacing = 2.5;
    SupportLayer &lowest = *object.add_support_layer(0, 0, .1, .4);
    SupportLayer &lower  = *object.add_support_layer(1, 1, .1, .5);
    SupportLayer &upper  = *object.add_support_layer(2, 2, .1, .6);
    const Flow base(.4f, .1f, .4f);
    const Polyline line(Point::new_scale(0., 0.), Point::new_scale(10., 0.));
    const Polygon  strip({ Point::new_scale(-.3, -.25), Point::new_scale(10.3, -.25), Point::new_scale(10.3, .25),
        Point::new_scale(-.3, .25) });
    extrusion_entities_append_paths(upper.support_fills.entities, Polylines{line}, erSupportMaterial, base.mm3_per_mm(), base.width(),
        base.height());
    extrusion_entities_append_paths(lowest.support_fills.entities, Polylines{line}, erSupportMaterial, base.mm3_per_mm(), base.width(),
        base.height());
    SupportGeneratorLayer interface, other;
    for (SupportGeneratorLayer *layer : { &interface, &other }) {
        layer->layer_type = bottom == (layer == &interface) ? SupporLayerType::BottomInterface :
                                                              SupporLayerType::TopInterface;
        layer->print_z    = .5;
        layer->height     = .1;
    }
    interface.polygons = { strip };
    other.polygons     = { Polygon({ Point::new_scale(50., 0.), Point::new_scale(51., 0.), Point::new_scale(51., 1.),
        Point::new_scale(50., 1.) }) };
    SupportGeneratorLayersPtr interfaces{ &interface };
    if (beside)
        interfaces.push_back(&other);
    organic_anchor_interfaces({&lowest, &lower, &upper}, organic_interface_layers(interfaces, {}), params);
    REQUIRE_FALSE(lower.support_fills.entities.empty());
    for_each_extrusion_path(lower.support_fills, [bottom, merge](const ExtrusionPath &path) {
        CHECK(path.role() == (bottom || ! merge ? erSupportMaterialInterface : erSupportMaterial));
    });
}

TEST_CASE("Organic support loaded with its object warns of what stands on nothing as when generated", "[TreeSupport][Organic][Material][Regression]")
{
    // A plate 1 mm thick at 2 mm over a post. The first layer prints nothing, so its Organic support stands on nothing from
    // the second layer up, whatever the trees and the base pattern. Over a hollow base a filled one is suggested.
    const char *base = GENERATE("default", "hollow", "rectilinear-grid");
    CAPTURE(base);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 0}, {"support_threshold_angle", 30}, {"raft_layers", 0}, {"layer_height", .2},
        {"tree_support_tip_diameter", .8}, {"support_interface_spacing", .5}, {"tree_support_branch_angle_organic", 40.},
        {"support_base_pattern", base}, {"set_other_flow_ratios", 1}, {"first_layer_flow_ratio", 0.}});
    TriangleMesh mesh = make_cube(20., 20., 1.);
    mesh.translate(0.f, 0.f, 2.f);
    mesh.merge(make_cube(1., 1., 2.5));
    Model model;
    Print print;
    init_print({mesh}, print, model, settings);
    print.set_status_silent();
    print.process();
    const auto generated = organic_support_warning_statuses(print);
    REQUIRE(generated.size() == 1);
    const bool suggested = generated.front().text.find("filled base pattern") != std::string::npos;
    CHECK(suggested == (std::string_view(base) != "rectilinear-grid"));
    // Loaded with the object from a cache, the support keeps no warning.
    PrintObject &object = *print.get_object(0);
    object.compose_step_warning(posSupportMaterial, PrintStateBase::WarningLevel::NON_CRITICAL, [] { return ""; },
        PrintStateBase::SlicingOrganicSupportWarning);
    REQUIRE(organic_support_warning_statuses(print).empty());
    organic_update_loaded_support_warning(object);
    const auto loaded = organic_support_warning_statuses(print);
    REQUIRE(loaded.size() == 1);
    CHECK(loaded.front().text == generated.front().text);
}

TEST_CASE("Organic branches keep every layer of the bottom interface they stand on", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A branch 6 mm across stands on the model with two bottom interface layers, the upper one of the filament of the
    // base where another one prints the interface. No roof lies in it. Another branch beside it starts a layer lower.
    const bool own_filament = GENERATE(false, true);
    CAPTURE(own_filament);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"support_on_build_plate_only", 0}, {"support_interface_top_layers", 2},
        {"support_interface_bottom_layers", 2}, {"support_interface_spacing", .5},
        {"support_bottom_interface_spacing", .5}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters parameters(object);
    REQUIRE(parameters.num_bottom_interface_layers == 2);
    parameters.num_bottom_base_interface_layers = own_filament ? 1 : 0;
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops, bottoms, interfaces, base_interfaces;
    const Polygons body{ make_circle_num_segments(scale_(3.), 128) };
    Polygons       aside = body;
    aside.front().translate(Point::new_scale(20., 0.));
    for (int i = -1; i < 6; ++ i) {
        SupportGeneratorLayer &layer = storage.allocate(SupporLayerType::Base);
        layer.bottom_z = 1. + i * layer_height;
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = i < 0 ? aside : union_(body, aside);
        bases.push_back(&layer);
    }
    SupportGeneratorLayer &foot = storage.allocate(SupporLayerType::BottomContact);
    foot.bottom_z = 1. - layer_height;
    foot.print_z  = 1.;
    foot.height   = layer_height;
    foot.polygons = body;
    bottoms.push_back(&foot);
    std::tie(interfaces, base_interfaces) = generate_interface_layers(object.config(), parameters, bottoms, tops,
        interfaces, base_interfaces, bases, storage);
    TreeSupport3D::organic_remove_roofs_inside_branches(tops, interfaces, base_interfaces, bases,
        parameters.support_material_flow.scaled_width(), true, own_filament);
    CHECK(interfaces.size() == size_t(own_filament ? 1 : 2));
    CHECK(base_interfaces.size() == size_t(own_filament ? 1 : 0));
    for (const SupportGeneratorLayersPtr *layers : {&interfaces, &base_interfaces})
        for (const SupportGeneratorLayer *layer : *layers) {
            CAPTURE(layer->print_z);
            CHECK(layer->print_z < 1. + 2.5 * layer_height);
            CHECK(diff(body, offset(layer->polygons, scaled<float>(.01))).empty());
        }
}

TEST_CASE("Organic model roots retain a chain through sparse bottom interface layers", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    const double spacing = GENERATE(0., 1.5, 2.5, 4.);
    const double tip = GENERATE(.4, .8);
    const bool neighbor = GENERATE(false, true);
    CAPTURE(spacing, tip, neighbor);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"initial_layer_line_width", .22}, {"raft_first_layer_expansion", 0.}, {"tree_support_tip_diameter", tip},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_branch_angle_organic", 35}, {"tree_support_branch_diameter_angle", 0},
        {"support_on_build_plate_only", 0}, {"support_interface_bottom_layers", 2}, {"support_bottom_interface_spacing", spacing},
        {"support_bottom_z_distance", .1}, {"support_top_z_distance", .1},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    TriangleMesh mesh = make_cube(24., 24., 1.), plate = make_cube(4., 4., .5);
    mesh.translate(-12.f, -12.f, 0.f);
    plate.translate(-2.f, -2.f, 4.f);
    mesh.merge(plate);
    if (neighbor) {
        TriangleMesh adjacent = make_cube(3., 3., .5);
        adjacent.translate(13.f, -1.5f, 1.5f);
        mesh.merge(adjacent);
    }
    for (float x : {-20.5f, 19.5f}) {
        TriangleMesh post = make_cube(1., 1., 4.);
        post.translate(x, -.5f, 0.f);
        mesh.merge(post);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    print.process();
    const PrintObject &object = *print.get_object(0);
    const auto beads = path_beads(object);
    const auto layers = slices(beads);
    REQUIRE_FALSE(layers.empty());
    Polygons grounded;
    double previous_z = 0.;
    for (const Slice &layer : layers) {
        const double bottom = layer.z - layer.height;
        Polygons footing;
        if (std::abs(bottom - previous_z) < geometry_tolerance)
            footing = std::move(grounded);
        if (bottom < EPSILON)
            append(footing, layer.material);
        for (const Layer *model_layer : object.layers())
            if (model_layer->print_z > bottom - .1 - geometry_tolerance && model_layer->print_z < bottom + geometry_tolerance)
                append(footing, to_polygons(model_layer->lslices));
        footing = offset(footing, scaled<float>(geometry_tolerance));
        grounded.clear();
        for (const ExPolygon &part : union_ex(layer.material))
            if (! intersection(to_polygons(part), footing).empty())
                append(grounded, to_polygons(part));
        previous_z = layer.z;
    }
    // Every part of the final contact, not just a local root ROI, must have a chain to the permitted model footing.
    REQUIRE(layers.back().z >= 4. - .1 - geometry_tolerance);
    CHECK(diff(layers.back().material, offset(grounded, scaled<float>(geometry_tolerance))).empty());
    CHECK_FALSE(at_z(beads, 1.2).empty());
    CHECK_FALSE(at_z(beads, 1.3).empty());
}

TEST_CASE("Organic model footing follows printed shells and infill", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // The height of the pedestal counts only under contouring, and a flow only at zero. A closed top shows a gap in the
    // first slice, an open one in the slices that close it, so each takes the cases of a gap it can show.
    const auto [open, pedestal_height, contoured, top_flow] = GENERATE(table<bool, double, bool, double>({
        {false, 1., false, 1.}, {false, .96, true, 1.}, {false, 1.04, true, .7}, {false, 1., true, .7}, {false, 1., false, 0.},
        {true, 1., false, 1.}, {true, .96, true, .7}, {true, 1.04, true, 1.}, {true, 1., true, 1.}, {true, 1., true, 0.},
        {true, .96, false, 1.}, {true, 1.04, false, .7}}));
    CAPTURE(open, pedestal_height, contoured, top_flow);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"initial_layer_line_width", .22}, {"raft_first_layer_expansion", 0.}, {"tree_support_tip_diameter", .4},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_branch_angle_organic", 35},
        {"tree_support_branch_diameter_angle", 0}, {"support_on_build_plate_only", 0},
        {"support_interface_top_layers", 2}, {"support_interface_bottom_layers", 2},
        {"support_bottom_interface_spacing", 0.}, {"support_top_z_distance", .1}, {"support_bottom_z_distance", .1},
        {"top_shell_layers", open ? 0 : 2}, {"top_shell_thickness", 0.},
        {"bottom_shell_layers", 2}, {"bottom_shell_thickness", 0.}, {"sparse_infill_density", 0},
        {"zaa_enabled", contoured}, {"zaa_min_z", .025}, {"top_solid_infill_flow_ratio", top_flow},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // Nearly all of the slicing goes into the trees, so the plate is small and low: 2 mm over the pedestal leave them a
    // body between the interfaces at both ends. The trees lean out by less than 2 mm on the way down, so they end on
    // the pedestal, well inside its walls, which print whatever its top does. The posts keep the layers between the
    // pedestal and the plate from being empty.
    TriangleMesh mesh = make_cube(14., 14., pedestal_height), plate = make_cube(2., 2., .5);
    mesh.translate(-7.f, -7.f, 0.f);
    plate.translate(-1.f, -1.f, 3.f);
    mesh.merge(plate);
    for (float x : {-20.5f, 19.5f}) {
        TriangleMesh post = make_cube(1., 1., 3.);
        post.translate(x, -.5f, 0.f);
        mesh.merge(post);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    const auto validation = print.validate();
    INFO(validation.string);
    REQUIRE(validation.string.empty());
    print.process();
    PrintObject &object = *print.get_object(0);
    const SupportParameters params(object);
    const double crumb = scaled<double>(1.) * params.support_material_flow.scaled_width();
    const bool height_gap = (contoured && std::abs(pedestal_height - 1.) > EPSILON) || top_flow == 0.;
    CHECK(floating_support_islands(object, crumb).empty() == !(open || height_gap));
    CHECK(object.step_state_with_warnings(posSupportMaterial).warnings.empty() == !(open || height_gap));
    // A small independent bead inside the pedestal's outline has footing only when its top is actually printed.
    const auto layer = std::find_if(object.support_layers().begin(), object.support_layers().end(),
        [](const SupportLayer *layer) {
            bool central_interface = false;
            for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
                if (path.role() == erSupportMaterialInterface)
                    for (const Point3 &point : path.polyline.points)
                        if (std::abs(unscale<double>(point.x())) < 3. && std::abs(unscale<double>(point.y())) < 3.)
                            central_interface = true;
            });
            return central_interface;
        });
    REQUIRE(layer != object.support_layers().end());
    // The interface the trees stand on the pedestal with, not the one under the plate.
    REQUIRE((*layer)->print_z < pedestal_height + .35);
    const Flow flow(.22f, .1f, .2f);
    extrusion_entities_append_paths((*layer)->support_fills.entities,
        Polylines{Polyline({Point::new_scale(5., 0.), Point::new_scale(5.12, 0.)})},
        erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    // Use the real root's plane: contouring can move the bottom interface to 1.3 mm on the 1.04 mm pedestal.
    CHECK(remove_floating_support_crumbs(object, .1 * scaled<double>(1.) * scaled<double>(1.)) == size_t(open || height_gap));
    // Changing the printed top must also refresh support cleanup and its warning on a repeated slice.
    settings.set_deserialize_strict({{"top_shell_layers", open ? 2 : 0}});
    print.apply(model, settings);
    CHECK_FALSE(print.get_object(0)->is_step_done(posSupportMaterial));
    print.process();
    CHECK(print.get_object(0)->step_state_with_warnings(posSupportMaterial).warnings.empty() == (open && !height_gap));
    // Enabling or disabling contouring changes the actual footing without changing the mesh.
    settings.set_deserialize_strict({{"zaa_enabled", !contoured}});
    print.apply(model, settings);
    CHECK_FALSE(print.get_object(0)->is_step_done(posSupportMaterial));
    print.process();
    const bool changed_height_gap = (!contoured && std::abs(pedestal_height - 1.) > EPSILON) || top_flow == 0.;
    CHECK(print.get_object(0)->step_state_with_warnings(posSupportMaterial).warnings.empty() == (open && !changed_height_gap));
    // Flow-only changes must restore crumbs as well as refresh warnings on the next slice.
    settings.set_deserialize_strict({{"top_solid_infill_flow_ratio", top_flow == 0. ? 1. : 0.}});
    print.apply(model, settings);
    CHECK_FALSE(print.get_object(0)->is_step_done(posSupportMaterial));
    print.process();
    const bool final_height_gap = !contoured && std::abs(pedestal_height - 1.) > EPSILON;
    CHECK(print.get_object(0)->step_state_with_warnings(posSupportMaterial).warnings.empty() ==
        (open && !final_height_gap && top_flow == 0.));
}

TEST_CASE("Organic support follows a flow ratio only across zero", "[TreeSupport][Organic][Material][Regression]")
{
    // The footing of the trees asks only whether a path delivers material: calibrating a flow leaves the support as it is.
    const std::string key = GENERATE("top_solid_infill_flow_ratio", "bottom_solid_infill_flow_ratio", "outer_wall_flow_ratio",
        "inner_wall_flow_ratio", "overhang_flow_ratio", "sparse_infill_flow_ratio", "internal_solid_infill_flow_ratio",
        "gap_fill_flow_ratio", "support_flow_ratio", "support_interface_flow_ratio", "first_layer_flow_ratio");
    CAPTURE(key);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"support_on_build_plate_only", 0}, {"layer_height", .1}, {"initial_layer_print_height", .1}, {key, 1.}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(8., 8., 1.)}, print, model, settings, nullptr, false);
    print.process();
    const auto kept_at = [&](const double ratio) {
        settings.set_deserialize_strict({{key, ratio}});
        print.apply(model, settings);
        const bool kept = print.get_object(0)->is_step_done(posSupportMaterial);
        print.process();
        return kept;
    };
    CHECK(kept_at(.97));
    CHECK_FALSE(kept_at(0.));
    CHECK_FALSE(kept_at(.5));
}

TEST_CASE("Organic support stays as it is when the Scarf seams change", "[TreeSupport][Organic][Material][Regression]")
{
    // Their ramps count as footing even where they deliver nothing, so the seams decide nothing about the support.
    const auto [key, value] = GENERATE(table<const char *, const char *>({{"seam_slope_min_length", "30"}, {"seam_slope_steps", "5"},
        {"seam_slope_conditional", "0"}, {"scarf_angle_threshold", "100"}, {"seam_slope_type", "none"},
        {"scarf_joint_flow_ratio", "1"}}));
    CAPTURE(key);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"support_on_build_plate_only", 0}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"seam_slope_type", "all"}, {"seam_slope_conditional", 1}, {"seam_slope_min_length", 20.}, {"seam_slope_steps", 10},
        {"scarf_angle_threshold", 155}, {"scarf_joint_flow_ratio", 0.}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(8., 8., 1.)}, print, model, settings, nullptr, false);
    print.process();
    settings.set_deserialize_strict({{key, value}});
    REQUIRE(print.apply(model, settings) != PrintBase::APPLY_STATUS_UNCHANGED);
    CHECK(print.get_object(0)->is_step_done(posSupportMaterial));
}

TEST_CASE("Organic support ignores a custom G-code mode that moves no tool", "[TreeSupport][Organic][Material][Regression]")
{
    auto settings = multifilament_config(2, {{"filament_map_mode", "Manual"}, {"filament_map", "1,2"}, {"layer_height", .1},
        {"initial_layer_print_height", .1}, {"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(8., 8., 1.)}, print, model, settings, nullptr, false);
    auto &codes = model.plates_custom_gcodes[model.curr_plate_index];
    codes.mode = CustomGCode::MultiExtruder;
    codes.gcodes = {{.5, CustomGCode::ColorChange, 2, {}, {}}};
    print.apply(model, settings);
    print.process();
    print.apply(model, settings);
    REQUIRE(print.get_object(0)->is_step_done(posSupportMaterial));
    codes.mode = CustomGCode::MultiAsSingle;
    print.apply(model, settings);
    CHECK(print.get_object(0)->is_step_done(posSupportMaterial));
}

TEST_CASE("Organic model footing holds trees at the bottom Z distance they round to", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // With an independent support layer height the slicing keeps the bottom Z distance as set, 0.2 mm, but the trees
    // round it to whole layers: 0.24 mm at layers 0.08 and 0.12 mm high. A tree ending there stands on the model.
    const double layer = GENERATE(.08, .12);
    CAPTURE(layer);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", layer}, {"initial_layer_print_height", layer},
        {"initial_layer_line_width", .22}, {"raft_first_layer_expansion", 0.}, {"tree_support_tip_diameter", .4},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_branch_angle_organic", 35},
        {"tree_support_branch_diameter_angle", 0}, {"support_on_build_plate_only", 0},
        {"support_interface_top_layers", 2}, {"support_interface_bottom_layers", 2}, {"support_bottom_interface_spacing", 0.},
        {"support_top_z_distance", layer}, {"support_bottom_z_distance", .2}, {"independent_support_layer_height", 1},
        {"top_shell_layers", 2}, {"top_shell_thickness", 0.}, {"bottom_shell_layers", 2}, {"bottom_shell_thickness", 0.},
        {"sparse_infill_density", 0}, {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // A pedestal a whole number of layers high under a plate 4 mm up, and two posts that keep the plate on the bed.
    TriangleMesh mesh = make_cube(24., 24., .96), plate = make_cube(4., 4., .5);
    mesh.translate(-12.f, -12.f, 0.f);
    plate.translate(-2.f, -2.f, 4.f);
    mesh.merge(plate);
    for (float x : {-20.5f, 19.5f}) {
        TriangleMesh post = make_cube(1., 1., 4.);
        post.translate(x, -.5f, 0.f);
        mesh.merge(post);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    const auto validation = print.validate();
    INFO(validation.string);
    REQUIRE(validation.string.empty());
    print.process();
    const PrintObject &object = *print.get_object(0);
    const SupportParameters params(object);
    // The trees under the plate stand on the pedestal: cleanup leaves their bottom layers.
    CHECK(std::any_of(object.support_layers().begin(), object.support_layers().end(), [](const SupportLayer *layer) {
        return layer->print_z < .96 + .5 && ! layer->support_fills.empty();
    }));
    CHECK(floating_support_islands(object, scaled<double>(1.) * params.support_material_flow.scaled_width()).empty());
    CHECK(object.step_state_with_warnings(posSupportMaterial).warnings.empty());
}

TEST_CASE("Organic model footing uses the printed height of contoured segments", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    const double nominal_z = GENERATE(.2, .5);
    const bool contoured = GENERATE(false, true);
    const bool sloped = GENERATE(false, true);
    CAPTURE(nominal_z, contoured, sloped);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(10., 2., .5)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    for (Layer *layer : object.layers())
        for (LayerRegion *region : layer->regions()) {
            region->perimeters.clear();
            region->fills.clear();
        }
    Layer &model_layer = *object.layers().front();
    model_layer.print_z = nominal_z;
    const Flow model_flow(.22f, .1f, .2f), support_flow(.04f, .1f, .2f);
    ExtrusionPath path(erExternalPerimeter, model_flow.mm3_per_mm(), model_flow.width(), model_flow.height());
    path.z_contoured = contoured;
    for (const auto &point : {Vec2d(0., sloped ? .2 : .35), Vec2d(4., sloped ? .5 : .35), Vec2d(8., sloped ? .2 : .35)})
        path.polyline.points.emplace_back(scale_(point.x()), 0., scale_(point.y() - nominal_z));
    model_layer.regions().front()->perimeters.entities.push_back(new ExtrusionPath(std::move(path)));
    object.clear_support_layers();
    SupportLayer &support = *object.add_support_layer(0, 0, .1, .5);
    // The admissible model band is [0.3, 0.4]. Both nominal layer heights lie outside it.
    // A sloped path enters and leaves that band twice; its high middle must not bridge the two runs.
    const std::vector<double> probes = sloped ? std::vector<double>{.5, 1.5, 4., 6., 7.5} : std::vector<double>{-.22, -.10, 2., 6.};
    size_t unsupported = 0;
    for (double x : probes) {
        extrusion_entities_append_paths(support.support_fills.entities,
            Polylines{Polyline({Point::new_scale(x, 0.), Point::new_scale(x + .04, 0.)})},
            erSupportMaterial, support_flow.mm3_per_mm(), support_flow.width(), support_flow.height());
        const bool grounded = contoured && (sloped ? (x == 1.5 || x == 6.) : x > -.15);
        unsupported += !grounded;
    }
    CHECK(floating_support_islands(object, 0.).size() == unsupported);
    CHECK(remove_floating_support_crumbs(object, .1 * scaled<double>(1.) * scaled<double>(1.)) == unsupported);
    CHECK(floating_support_islands(object, 0.).empty());
}

TEST_CASE("Organic model footing rounds a bottom Z distance of half layers as the trees do", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // One and a half layers: the trees, rounding the scaled values, make it two and end two layers over the model. A part
    // three layers over it stands on nothing.
    const auto sample = GENERATE(std::make_pair(.2, .3), std::make_pair(.1, .15));
    const double layer = sample.first;
    const int layers_over_model = GENERATE(2, 3);
    CAPTURE(layer, sample.second, layers_over_model);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_height", layer}, {"initial_layer_print_height", layer},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", sample.second}, {"independent_support_layer_height", 1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(10., 2., 1.)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    for (Layer *model_layer : object.layers())
        for (LayerRegion *region : model_layer->regions()) {
            region->perimeters.clear();
            region->fills.clear();
        }
    Layer &model_layer = *object.layers().front();
    const Flow model_flow(.22f, .1f, .2f), support_flow(.04f, .1f, .2f);
    ExtrusionPath path(erExternalPerimeter, model_flow.mm3_per_mm(), model_flow.width(), model_flow.height());
    path.polyline.points.emplace_back(scale_(0.), 0., 0.);
    path.polyline.points.emplace_back(scale_(8.), 0., 0.);
    model_layer.regions().front()->perimeters.entities.push_back(new ExtrusionPath(std::move(path)));
    object.clear_support_layers();
    SupportLayer &support = *object.add_support_layer(0, 0, layer, model_layer.print_z + (layers_over_model + 1) * layer);
    extrusion_entities_append_paths(support.support_fills.entities,
        Polylines{Polyline({Point::new_scale(2., 0.), Point::new_scale(2.04, 0.)})},
        erSupportMaterial, support_flow.mm3_per_mm(), support_flow.width(), support_flow.height());
    CHECK(floating_support_islands(object, 0.).empty() == (layers_over_model == 2));
}

TEST_CASE("Organic model footing excludes paths with zero effective role flow", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    const auto sample = GENERATE(std::make_pair(erTopSolidInfill, "top_solid_infill_flow_ratio"),
        std::make_pair(erBottomSurface, "bottom_solid_infill_flow_ratio"),
        std::make_pair(erInternalBridgeInfill, "internal_bridge_flow"),
        std::make_pair(erExternalPerimeter, "outer_wall_flow_ratio"), std::make_pair(erPerimeter, "inner_wall_flow_ratio"),
        std::make_pair(erOverhangPerimeter, "overhang_flow_ratio"), std::make_pair(erInternalInfill, "sparse_infill_flow_ratio"),
        std::make_pair(erSolidInfill, "internal_solid_infill_flow_ratio"), std::make_pair(erGapFill, "gap_fill_flow_ratio"),
        std::make_pair(erSolidInfill, "first_layer_flow_ratio"));
    const auto [role, key] = sample;
    const bool enabled = GENERATE(false, true);
    const bool contoured = GENERATE(false, true);
    const double ratio = GENERATE(0., .7);
    CAPTURE(key, enabled, contoured, ratio);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", .1},
        {"layer_change_gcode", "G92 E0\n"}, {"set_other_flow_ratios", enabled}, {key, ratio}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(10., 2., .5)}, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    PrintObject &object = *print.get_object(0);
    for (Layer *layer : object.layers())
        for (LayerRegion *region : layer->regions()) {
            region->perimeters.clear();
            region->fills.clear();
        }
    Layer &layer = *object.layers().front();
    const bool first_layer = std::string(key) == "first_layer_flow_ratio";
    layer.print_z = first_layer ? .1 : (contoured ? .2 : .35);
    const Flow model_flow(.22f, .1f, .2f), root_flow(.04f, .1f, .2f);
    ExtrusionPath path(role, model_flow.mm3_per_mm(), model_flow.width(), model_flow.height());
    path.z_contoured = contoured;
    path.polyline = Polyline3(Polyline({Point::new_scale(0., 0.), Point::new_scale(8., 0.)}),
        contoured ? scaled<coord_t>(first_layer ? .05 : .15) : 0);
    layer.regions().front()->fills.entities.push_back(new ExtrusionPath(std::move(path)));
    object.clear_support_layers();
    SupportLayer &root = *object.add_support_layer(0, 0, .1, first_layer ? .3 : .5);
    extrusion_entities_append_paths(root.support_fills.entities,
        Polylines{Polyline({Point::new_scale(2., 0.), Point::new_scale(2.04, 0.)})},
        erSupportMaterial, root_flow.mm3_per_mm(), root_flow.width(), root_flow.height());
    const bool always_applied = role == erTopSolidInfill || role == erBottomSurface || role == erInternalBridgeInfill;
    const size_t expected = ratio == 0. && (always_applied || enabled) ? 1 : 0;
    CHECK(floating_support_islands(object, 0.).size() == expected);
    CHECK(remove_floating_support_crumbs(object, .1 * scaled<double>(1.) * scaled<double>(1.)) == expected);
}

TEST_CASE("Organic model footing uses the top surface flow of its nozzle", "[TreeSupport][Organic][Material][Regression]")
{
    const int filament = GENERATE(1, 2);
    const std::string ratios = GENERATE("0,0", "0,1", "1,0", "1,1");
    const bool mixed_volume = GENERATE(false, true);
    const bool fixed_standard = GENERATE(false, true);
    const int volume = GENERATE(0, 1);
    CAPTURE(filament, ratios, mixed_volume, fixed_standard, volume);
    auto settings = multifilament_config(2, {{"nozzle_diameter", "0.2,0.2"}, {"filament_map", "1,2"}, {"filament_map_mode", "Manual"},
        {"print_extruder_id", "1,2"}, {"print_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"line_width", .22}, {"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", .1}, {"top_shell_layers", 2},
        {"top_shell_thickness", 0.}, {"top_surface_filament_id", filament},
        {"top_solid_infill_flow_ratio", ratios}});
    if (mixed_volume)
        settings.set_deserialize_strict({{"nozzle_diameter", .2}, {"filament_map", "1,1"},
            {"print_extruder_id", "1,1"}, {"print_extruder_variant", "Direct Drive Standard;Direct Drive High Flow"},
            {"extruder_variant_list", "Direct Drive Standard,Direct Drive High Flow"},
            {"extruder_nozzle_stats", "Standard#1|High Flow#1"},
            {"filament_volume_map", volume == 0 ? "0,0" : "1,1"},
            {"nozzle_volume_type", fixed_standard ? "Standard" : "Hybrid"},
            {"extruder_max_nozzle_count", fixed_standard ? "1" : "2"}, {"default_nozzle_volume_type", "Standard"}});
    size_flush_to_nozzles(settings);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(8., 8., 1.)}, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    SupportLayer &root = *object.add_support_layer(0, 0, .1, 1.2);
    const auto &region_config = object.layers().back()->regions().front()->region().config();
    INFO("top flow " << region_config.top_solid_infill_flow_ratio.serialize() << ", print slots " << region_config.print_extruder_id.serialize()
         << ", map " << print.config().filament_map.serialize() << ", mode " << print.config().filament_map_mode.serialize()
         << ", BBL " << print.is_BBL_printer());
    const Flow flow(.22f, .1f, .2f);
    extrusion_entities_append_paths(root.support_fills.entities,
        Polylines{Polyline({Point::new_scale(0., 0.), Point::new_scale(.1, 0.)})},
        erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    const size_t column = mixed_volume ? (fixed_standard ? 0 : size_t(volume)) : size_t(filament - 1);
    const size_t expected = ratios[2 * column] == '0' ? 1 : 0;
    CHECK(floating_support_islands(object, 0.).size() == expected);
    CHECK(remove_floating_support_crumbs(object, .1 * scaled<double>(1.) * scaled<double>(1.)) == expected);
    // The prime tower may print the tops of an object it flushes into with another filament, so the support takes a
    // top as printed where any nozzle column delivers material on it, even one the printer has not installed.
    settings.set_deserialize_strict({{"flush_into_objects", 1}});
    print.apply(model, settings);
    REQUIRE(object.config().flush_into_objects);
    object.clear_support_layers();
    SupportLayer &flushed_root = *object.add_support_layer(0, 0, .1, 1.2);
    extrusion_entities_append_paths(flushed_root.support_fills.entities,
        Polylines{Polyline({Point::new_scale(0., 0.), Point::new_scale(.1, 0.)})},
        erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    CHECK(floating_support_islands(object, 0.).size() == size_t(ratios == "0,0"));
}

TEST_CASE("Print applies the layer tool overrides of custom G-codes", "[TreeSupport][Organic][Regression]")
{
    // The support step asks whether the plate's custom G-codes switch tools by layer, while apply() can replace them.
    // The tool plan of a print by layer applies their tool changes only in the MultiAsSingle mode: a change of the mode
    // alone, which leaves the tool changes as they are, plans the tools again where it switches the overrides.
    const std::string sequence = GENERATE("by layer", "by object");
    const bool tool_change = GENERATE(false, true);
    CAPTURE(sequence, tool_change);
    auto settings = multifilament_config(2, {{"print_sequence", sequence}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(8., 8., 1.)}, print, model, settings, nullptr, false);
    CHECK_FALSE(print.has_custom_tool_overrides());
    auto &codes = model.plates_custom_gcodes[model.curr_plate_index];
    codes.mode = CustomGCode::MultiExtruder;
    codes.gcodes = {{.5, tool_change ? CustomGCode::ToolChange : CustomGCode::ColorChange, 2, {}, {}}};
    print.apply(model, settings);
    print.process();
    REQUIRE_FALSE(print.has_custom_tool_overrides());
    REQUIRE(print.is_step_done(psWipeTower));
    codes.mode = CustomGCode::MultiAsSingle;
    print.apply(model, settings);
    const bool overrides = tool_change && sequence == "by layer";
    CHECK(print.has_custom_tool_overrides() == overrides);
    CHECK(print.is_step_done(psWipeTower) == !overrides);
    CHECK(print.is_step_done(psSkirtBrim) == !overrides);
    model.plates_custom_gcodes[model.curr_plate_index].gcodes.clear();
    print.apply(model, settings);
    CHECK_FALSE(print.has_custom_tool_overrides());
}

TEST_CASE("Organic final check runs only where the nozzle assignment can change the top surface flow", "[TreeSupport][Organic][Material][Regression]")
{
    const std::string ratios = GENERATE("0,0", "0,1", "1,0", "1,1");
    const bool bbl = GENERATE(false, true);
    const bool flush = GENERATE(false, true);
    CAPTURE(ratios, bbl, flush);
    auto settings = multifilament_config(2, {{"nozzle_diameter", "0.2,0.2"}, {"filament_map", "1,2"},
        {"filament_map_mode", "Auto For Flush"}, {"print_extruder_id", "1,2"},
        {"print_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"line_width", .22}, {"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 0}, {"top_solid_infill_flow_ratio", ratios}, {"flush_into_objects", flush}});
    size_flush_to_nozzles(settings);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(8., 8., 1.)}, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.set_machine(Machine::from_bambu_flag(bbl));
    PrintObject &object = *print.get_object(0);
    object.add_support_layer(0, 0, .1, 1.2);
    // A BBL printer assigns the filaments to its nozzles automatically only after the support is generated, and the
    // tool plan picks the filaments of an object the prime tower may flush into only then too. That final plan decides
    // the footing only where some nozzle's top surface delivers nothing and another's does.
    const bool nozzle_decides = ratios == "0,1" || ratios == "1,0";
    const bool expected = (bbl || flush) && nozzle_decides;
    CHECK(organic_support_needs_final_check(object) == expected);
}

TEST_CASE("Model role flow changes refresh only Organic support with model roots", "[TreeSupport][Organic][Regression]")
{
    const auto mode = GENERATE(std::make_pair("tree(auto)", "organic"), std::make_pair("tree(auto)", "default"),
        std::make_pair("tree(auto)", "tree_slim"), std::make_pair("tree(auto)", "tree_strong"),
        std::make_pair("tree(auto)", "tree_hybrid"), std::make_pair("normal(auto)", "default"),
        std::make_pair("normal(auto)", "grid"), std::make_pair("normal(auto)", "snug"));
    const bool bed_only = GENERATE(false, true);
    // Enforced support layers generate support with the support itself off.
    const bool enforced = GENERATE(false, true);
    CAPTURE(mode.first, mode.second, bed_only, enforced);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_type", mode.first}, {"support_style", mode.second}, {"support_on_build_plate_only", bed_only},
        {"enable_support", !enforced}, {"enforce_support_layers", enforced ? 5 : 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., .5)}, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    REQUIRE(print.get_object(0)->is_step_done(posSupportMaterial));
    const bool organic = std::string(mode.first) == "tree(auto)" &&
        (std::string(mode.second) == "organic" || std::string(mode.second) == "default");
    for (double flow : {0., 1.}) {
        settings.set_deserialize_strict({{"top_solid_infill_flow_ratio", flow}});
        print.apply(model, settings);
        CHECK(print.get_object(0)->is_step_done(posSupportMaterial) == !(organic && !bed_only));
        print.process();
        CHECK(print.get_object(0)->is_step_done(posSupportMaterial));
    }
}

TEST_CASE("Model path edits regenerate Organic support only where it stands on the model", "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    // Trees under a plate 4 mm up, kept on the bed by two posts, stand on the bed, or on a pedestal 1.96 mm high under
    // the plate. Another wall or another infill density changes the paths of the model, which the support standing on
    // the bed never reads: it is kept, and generated again only where it stands on the pedestal. Fuzzy walls leave the
    // slices by as much as their noise adds up to, as the sacrificial layer over a counterbore leaves them where they
    // have its hole, and the support is generated again whatever it stands on, as it is after a change of the walls
    // where it leaves out the bridges, which it finds from them.
    const bool pedestal = GENERATE(false, true);
    const auto [fuzzy, sacrificial] = GENERATE(table<bool, bool>({
        { false, false }, { true, false }, { false, true } }));
    const double max_bridge_length = GENERATE(0., 10.);
    CAPTURE(pedestal, fuzzy, sacrificial, max_bridge_length);
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .2}, {"initial_layer_print_height", .2},
        {"support_on_build_plate_only", 0}, {"wall_loops", 2}, {"sparse_infill_density", "15%"},
        {"max_bridge_length", max_bridge_length},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}, {"fuzzy_skin", fuzzy ? "external" : "none"},
        {"counterbore_hole_bridging", sacrificial ? "sacrificiallayer" : "none"}});
    // Over the pedestal a plate 2 mm wide has trees enough, and none leans out past a pedestal 10 mm wide. Over the bed
    // it is 4 mm wide: with fuzzy walls or the sacrificial layer that support is generated again only because the
    // cleanup asks for the model somewhere over the first layer, which another plate may not make it do.
    const float  width = pedestal ? 2.f : 4.f;
    TriangleMesh mesh  = make_cube(width, width, .5);
    mesh.translate(-width / 2.f, -width / 2.f, 4.f);
    if (pedestal) {
        TriangleMesh base = make_cube(10., 10., 1.96);
        base.translate(-5.f, -5.f, 0.f);
        mesh.merge(base);
    }
    for (float x : {-20.5f, 19.5f}) {
        TriangleMesh post = make_cube(1., 1., 4.);
        post.translate(x, -.5f, 0.f);
        mesh.merge(post);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    const auto validation = print.validate();
    INFO(validation.string);
    REQUIRE(validation.string.empty());
    print.process();
    // The lowest paths of the support stand on the bed, or right on the pedestal, sliced 2 mm high.
    const auto &layers = print.get_object(0)->support_layers();
    const auto  lowest = std::find_if(layers.begin(), layers.end(),
        [](const SupportLayer *layer) { return ! layer->support_fills.empty(); });
    REQUIRE(lowest != layers.end());
    REQUIRE_THAT((*lowest)->print_z, Catch::Matchers::WithinAbs(pedestal ? 2.2 : .2, .3));
    // Where the bridges are left out, one slice serves both edits, the walls being changed after the infill.
    std::vector<std::pair<std::string, std::string>> edits{ { "wall_loops", "3" } };
    if (max_bridge_length > 0.)
        edits.emplace(edits.begin(), "sparse_infill_density", "40%");
    for (const auto &[key, value] : edits) {
        CAPTURE(key, value);
        REQUIRE(print.get_object(0)->is_step_done(posSupportMaterial));
        REQUIRE_FALSE(print.get_object(0)->support_layers().empty());
        settings.set_deserialize_strict({{key, value}});
        print.apply(model, settings);
        CHECK_FALSE(print.get_object(0)->is_step_done(posInfill));
        const bool bridges = key == "wall_loops" && max_bridge_length > 0.;
        CHECK(print.get_object(0)->is_step_done(posSupportMaterial) ==
            ! (pedestal || fuzzy || sacrificial || bridges));
        print.process();
        CHECK(print.get_object(0)->is_step_done(posSupportMaterial));
        CHECK_FALSE(print.get_object(0)->support_layers().empty());
    }
}

TEST_CASE("Infill filament edits regenerate support printed with the filament at hand", "[TreeSupport][Regression]")
{
    // Support whose base or interface alone prints with the filament at hand merges the two only while the object
    // prints with one filament: another infill filament changes that, and the support is generated again. Support
    // printed with the filament at hand keeps off the collision volumes of every filament of the plate, which another
    // infill filament changes too. With both of their own, both at hand and no collision volumes, or no support at all,
    // nothing changes.
    const int  base_filament      = GENERATE(0, 1);
    const int  interface_filament = GENERATE(0, 1);
    const bool supported          = GENERATE(false, true);
    const bool collision_volumes  = GENERATE(false, true);
    CAPTURE(base_filament, interface_filament, supported, collision_volumes);
    auto settings = multifilament_config(2, {{"filament_map_mode", "Manual"}, {"filament_map", "1,2"},
        {"enable_support", supported}, {"support_type", "normal(auto)"}, {"support_filament", base_filament},
        {"support_interface_filament", interface_filament},
        {"bed_exclude_volumes", collision_volumes ? "0..10;0x0,5x0,5x5,0x5" : ""}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(8., 8., 1.)}, print, model, settings, nullptr, false);
    print.process();
    REQUIRE(print.get_object(0)->is_step_done(posSupportMaterial));
    settings.set_deserialize_strict({{"sparse_infill_filament_id", 2}});
    print.apply(model, settings);
    CHECK_FALSE(print.get_object(0)->is_step_done(posInfill));
    const bool regenerated = supported &&
        (base_filament != interface_filament || (collision_volumes && base_filament == 0));
    CHECK(print.get_object(0)->is_step_done(posSupportMaterial) == !regenerated);
}

TEST_CASE("Organic support footing follows delivered body and first layer material", "[TreeSupport][Organic][Material][Regression]")
{
    const std::string key = GENERATE("support_flow_ratio", "first_layer_flow_ratio");
    const bool enabled = GENERATE(false, true);
    CAPTURE(key, enabled);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"initial_layer_line_width", .22}, {"support_on_build_plate_only", 1}, {"support_interface_top_layers", 2},
        {"support_top_z_distance", .1}, {"tree_support_branch_diameter_organic", 1.},
        {"tree_support_tip_diameter", .8}, {"set_other_flow_ratios", enabled},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // A small plate low over the bed, as nearly all of the slicing goes into the trees. It leaves layers of the body
    // alone between the first layer and the interface: the one ratio takes their material as well, the other only that
    // of the first layer.
    TriangleMesh mesh = make_cube(2., 2., .5);
    mesh.translate(-1.f, -1.f, 2.f);
    for (float x : {-20.5f, 19.5f}) {
        TriangleMesh post = make_cube(1., 1., 2.);
        post.translate(x, -.5f, 0.f);
        mesh.merge(post);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    for (double flow : {1., 0., .7, 0., 1.}) {
        CAPTURE(flow);
        settings.set_deserialize_strict({{key, flow}});
        print.apply(model, settings);
        CHECK_FALSE(print.get_object(0)->is_step_done(posSupportMaterial));
        print.process();
        PrintObject &object = *print.get_object(0);
        const SupportParameters params(object);
        const double min_area = scaled<double>(1.) * params.support_material_flow.scaled_width();
        // Layers of the body alone over the first layer, counted where all of the support delivers material: the
        // cleanup may drop parts of one that does not.
        const auto body_alone = [](const SupportLayer *layer) {
            bool body = false, roof = false;
            for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
                body |= path.role() == erSupportMaterial;
                roof |= path.role() == erSupportMaterialInterface;
            });
            return layer->print_z > .15 && body && !roof;
        };
        if (flow > 0.)
            REQUIRE(std::count_if(object.support_layers().begin(), object.support_layers().end(), body_alone) > 5);
        CHECK(floating_support_islands(object, min_area).empty() == !(enabled && flow == 0.));
        CHECK(object.step_state_with_warnings(posSupportMaterial).warnings.empty() == !(enabled && flow == 0.));
    }
}

TEST_CASE("Organic cleanup cascades through material suppressed by flow settings", "[TreeSupport][Organic][Material][Regression]")
{
    const bool body = GENERATE(false, true);
    const bool enabled = GENERATE(false, true);
    const bool zero_volume = GENERATE(false, true);
    CAPTURE(body, enabled, zero_volume);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}, {"set_other_flow_ratios", enabled},
        {body ? "support_flow_ratio" : "support_interface_flow_ratio", 0.}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(.04f, .1f, .2f);
    const Polylines probe{Polyline({Point::new_scale(0., 0.), Point::new_scale(.04, 0.)})};
    for (size_t i = 0; i < 3; ++i) {
        SupportLayer &layer = *object.add_support_layer(int(i), int(i), .1, .1 * (i + 1));
        const ExtrusionRole role = (i == 0) == body ? erSupportMaterial : erSupportMaterialInterface;
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines(probe), role,
            i == 0 && zero_volume ? 0. : flow.mm3_per_mm(), flow.width(), flow.height());
    }
    const bool unsupported = enabled || zero_volume;
    CHECK(floating_support_islands(object, 0.).size() == size_t(unsupported));
    CHECK(remove_floating_support_crumbs(object, .1 * scaled<double>(1.) * scaled<double>(1.)) == (unsupported ? 2 : 0));
    CHECK(floating_support_islands(object, 0.).empty());
}

TEST_CASE("Organic diagnostic refresh preserves completed geometry and unrelated warnings", "[TreeSupport][Organic][Regression]")
{
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1},
        {"initial_layer_print_height", .1}, {"support_on_build_plate_only", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., .5)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    const auto timestamp = object.step_state_with_timestamp(posSupportMaterial).timestamp;
    object.compose_step_warning(posSupportMaterial, PrintStateBase::WarningLevel::NON_CRITICAL,
        [] { return "Another diagnostic"; }, PrintStateBase::SlicingNeedSupportOn);
    std::vector<PrintBase::SlicingStatus> notifications;
    print.set_status_callback([&notifications](const auto &status) { notifications.push_back(status); });
    organic_update_support_warning(object, {1.2});
    CHECK(object.is_step_done(posSupportMaterial));
    CHECK(object.step_state_with_timestamp(posSupportMaterial).timestamp == timestamp);
    REQUIRE(object.step_state_with_warnings(posSupportMaterial).warnings.size() == 2);
    organic_update_support_warning(object, {});
    REQUIRE(notifications.size() == 2);
    CHECK(notifications.back().message_type == PrintStateBase::SlicingOrganicSupportWarning);
    CHECK(notifications.back().warning_object_id == object.id());
    CHECK(notifications.back().text.empty());
    const auto warnings = object.step_state_with_warnings(posSupportMaterial).warnings;
    REQUIRE(warnings.size() == 1);
    CHECK(warnings.front().message_id == PrintStateBase::SlicingNeedSupportOn);
    CHECK(object.step_state_with_timestamp(posSupportMaterial).timestamp == timestamp);
    settings.set_deserialize_strict({{"top_solid_infill_flow_ratio", 0.}});
    print.apply(model, settings);
    organic_update_support_warning(object, {1.2});
    CHECK_FALSE(object.is_step_done(posSupportMaterial));
    CHECK(object.step_state_with_warnings(posSupportMaterial).warnings.size() == 1);
}

TEST_CASE("Organic warnings remain available across cached slices of different plates", "[TreeSupport][Organic][Regression]")
{
    const auto settings = organic_tdd::config("default");
    Model first_model, second_model;
    Print first, second;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., .5)}, first, first_model, settings, nullptr, false);
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., .5)}, second, second_model, settings, nullptr, false);
    first.process();
    PrintObject &object = *first.get_object(0);
    organic_update_support_warning(object, {1.04});
    object.compose_step_warning(posSupportMaterial, PrintStateBase::WarningLevel::NON_CRITICAL,
        [] { return "Unrelated warning"; }, PrintStateBase::SlicingNeedSupportOn);
    const auto timestamp = object.step_state_with_timestamp(posSupportMaterial).timestamp;
    std::vector<PrintBase::SlicingStatus> events;
    first.set_status_callback([&events](const auto &status) { events.push_back(status); });
    second.process();
    first.process();
    // Cached support did not emit the original warning event again.
    CHECK(std::none_of(events.begin(), events.end(), [](const auto &status) {
        return status.message_type == PrintStateBase::SlicingOrganicSupportWarning;
    }));
    CHECK(organic_support_warning_statuses(second).empty());
    const auto saved = organic_support_warning_statuses(first);
    REQUIRE(saved.size() == 1);
    CHECK(saved.front().warning_object_id == object.id());
    CHECK(saved.front().warning_object_id != second.get_object(0)->id());
    CHECK(saved.front().message_type == PrintStateBase::SlicingOrganicSupportWarning);
    CHECK(saved.front().warning_step == posSupportMaterial);
    CHECK(saved.front().flags == PrintBase::SlicingStatus::UPDATE_PRINT_OBJECT_STEP_WARNINGS);
    CHECK(saved.front().text.find("1.04") != std::string::npos);
    CHECK(object.step_state_with_timestamp(posSupportMaterial).timestamp == timestamp);
    REQUIRE(organic_support_warning_statuses(first).size() == 1);
    organic_update_support_warning(object, {});
    CHECK(organic_support_warning_statuses(first).empty());
    organic_update_support_warning(object, {1.04});
    auto changed = settings;
    changed.set_deserialize_strict({{"support_line_width", .3}});
    first.apply(first_model, changed);
    CHECK_FALSE(first.get_object(0)->is_step_done(posSupportMaterial));
    CHECK(organic_support_warning_statuses(first).empty());
}

TEST_CASE("The Organic support warning names an object renamed after slicing", "[TreeSupport][Organic][Regression]")
{
    // The warning about support over nothing names the object. Renaming it changes neither the support nor what the
    // plater shows of the print: apply() names the object anew in the warning and reports no change, which would make
    // the plater load the shells of the plate again.
    const auto settings = organic_tdd::config("default");
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., .5)}, print, model, settings, nullptr, false);
    model.objects.front()->name = "Before rename";
    print.apply(model, settings);
    print.process();
    PrintObject &object = *print.get_object(0);
    organic_update_support_warning(object, {1.04});
    const auto message = [&print] {
        const auto statuses = organic_support_warning_statuses(print);
        return statuses.size() == 1 ? statuses.front().text : std::string();
    };
    REQUIRE(message().find("Before rename") != std::string::npos);
    model.objects.front()->name = "After rename";
    REQUIRE(print.apply(model, settings) == Print::APPLY_STATUS_UNCHANGED);
    CHECK(object.is_step_done(posSupportMaterial));
    CHECK(message().find("After rename") != std::string::npos);
    CHECK(message().find("Before rename") == std::string::npos);
    CHECK(message().find("1.04") != std::string::npos);
}

TEST_CASE("Changes to the model paths regenerate only Organic support that may stand on the model", "[TreeSupport][Organic][Regression]")
{
    // Organic cleanup and its warning read the paths printed on the model below the support. The other styles, and
    // Organic support on the build plate only, do not: a change of the walls or the infill leaves their support as it
    // is, but for a change of the walls where tree support leaves out the bridges, which it finds from them.
    // Support under a plate 4 mm up stands on a pedestal 0.96 mm high, two posts keeping the plate on the bed.
    const int kind = GENERATE(0, 1, 2, 3); // normal, tree default (Organic), Organic, Tree Slim
    const bool plate_only = GENERATE(false, true);
    // Enforced support layers generate support with the support itself off.
    const bool enforced = GENERATE(false, true);
    // The infill direction changes the infill only, which by itself leaves the skirt and brim as they are.
    const auto [key, value, max_bridge_length] = GENERATE(table<std::string, std::string, double>({
        {"wall_loops", "3", 0.}, {"wall_loops", "3", 10.}, {"infill_direction", "30", 10.}}));
    CAPTURE(kind, plate_only, enforced, key, max_bridge_length);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"support_type", kind == 0 ? "normal(auto)" : "tree(auto)"},
        {"support_style", kind == 2 ? "organic" : kind == 3 ? "tree_slim" : "default"}, {"support_on_build_plate_only", plate_only},
        // How many layers there are does not matter here, so they are 0.2 mm thick. The enforced ones end 1.2 mm up,
        // over the pedestal and well below the plate.
        {"layer_height", .2}, {"initial_layer_print_height", .2},
        {"enable_support", !enforced}, {"enforce_support_layers", enforced ? 6 : 0},
        {"max_bridge_length", max_bridge_length}, {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // No branch leans out past a pedestal 12 mm wide, so on the build plate only the plate gets no support.
    TriangleMesh mesh = make_cube(12., 12., .96), plate = make_cube(4., 4., .5);
    mesh.translate(-6.f, -6.f, 0.f);
    plate.translate(-2.f, -2.f, 4.f);
    mesh.merge(plate);
    for (float x : {-20.5f, 19.5f}) {
        TriangleMesh post = make_cube(1., 1., 4.);
        post.translate(x, -.5f, 0.f);
        mesh.merge(post);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    print.process();
    REQUIRE(print.get_object(0)->is_step_done(posSupportMaterial));
    // Enforced layers that reach no overhang, and support on the build plate only under the plate, generate none.
    const bool none          = print.get_object(0)->support_layers().empty();
    const bool generate_none = plate_only || enforced;
    if (kind == 1 || kind == 2)
        REQUIRE(none == generate_none);
    else if (! generate_none)
        // Without any support, the checks below could not tell these styles from Organic.
        REQUIRE_FALSE(none);
    settings.set_deserialize_strict({{key, value}});
    print.apply(model, settings);
    // Support that is not there reads nothing of the model.
    const bool bridges = key == "wall_loops" && max_bridge_length > 0. && kind != 0;
    const bool kept    = !bridges && (kind == 0 || kind == 3 || plate_only || none);
    CHECK(print.get_object(0)->is_step_done(posSupportMaterial) == kept);
    // The brim and the lift read the support and the overhangs it finds: both follow it.
    if (!kept) {
        CHECK_FALSE(print.is_step_done(psSkirtBrim));
        CHECK_FALSE(print.get_object(0)->is_step_done(posDetectOverhangsForLift));
    }
}

TEST_CASE("Organic warning translates its template before formatting object and heights", "[TreeSupport][Organic][Regression]")
{
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., .5)}, print, model, organic_tdd::config("default"), nullptr, false);
    print.process();
    const auto previous = I18N::translate_fn;
    const ScopeGuard restore([previous] { I18N::set_translate_callback(previous); });
    I18N::set_translate_callback([](const char *text) {
        const std::string_view message(text);
        return std::string(message.find("Z (mm)") != std::string_view::npos ? "Translated heights %1%." :
            message.find("base pattern") != std::string_view::npos ? "Translated hint." : "Translated object %1%.");
    });
    organic_update_support_warning(*print.get_object(0), {1.04, 1.2});
    const auto warnings = organic_support_warning_statuses(print);
    REQUIRE(warnings.size() == 1);
    CHECK(warnings.front().text ==
        "Translated object " + model.objects.front()->name + ". Translated hint. Translated heights 1.04, 1.20.");
}

TEST_CASE("The Organic support warning counts the places where it lists only the lowest heights", "[TreeSupport][Organic][Regression]")
{
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., .5)}, print, model, organic_tdd::config("default"), nullptr, false);
    print.process();
    const auto text = [&print](std::vector<coordf_t> heights) {
        organic_update_support_warning(*print.get_object(0), std::move(heights));
        const auto warnings = organic_support_warning_statuses(print);
        return warnings.size() == 1 ? warnings.front().text : std::string();
    };
    const auto ends_with = [](const std::string &message, const std::string &end) {
        return message.size() > end.size() && message.compare(message.size() - end.size(), end.size(), end) == 0;
    };
    // Every height is listed once, however many places start there.
    CHECK(ends_with(text({.3, .1, .2, .1}), " They start at Z (mm): 0.10, 0.20, 0.30"));
    CHECK(ends_with(text({.1, .1, .2, .3, .4, .5, .5}), " They start at Z (mm): 0.10, 0.20, 0.30, 0.40, 0.50"));
    CHECK(ends_with(text({.1, .1, .2, .3, .4, .5, .6, .6}),
        " The lowest of them start at Z (mm): 0.10, 0.20, 0.30, 0.40, 0.50, ... (total places: 8)"));
}

TEST_CASE("Copies of an object count a place of the Organic support they share once", "[TreeSupport][Organic][Regression]")
{
    std::vector<coordf_t> heights;
    organic_add_copy_heights(heights, {.2, .2, .6});
    CHECK(heights == std::vector<coordf_t>{.2, .2, .6});
    organic_add_copy_heights(heights, {.2, .4, .6, .6});
    CHECK(heights == std::vector<coordf_t>{.2, .2, .4, .6, .6});
    organic_add_copy_heights(heights, {});
    CHECK(heights == std::vector<coordf_t>{.2, .2, .4, .6, .6});
}

TEST_CASE("Organic cleanup removes unused floating appendages while preserving contact loads", "[TreeSupport][Organic][Material][Regression]")
{
    const int load = GENERATE(0, 1, 2); // unused, interface, model contact without an interface
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}, {"support_top_z_distance", .1}});
    TriangleMesh mesh = make_cube(1., 1., .1);
    if (load == 2) {
        TriangleMesh roof = make_cube(2., 2., .2);
        roof.translate(6., 0., .5);
        mesh.merge(roof);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{mesh}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(.4f, .2f, .2f);
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    for (int i = 0; i < 3; ++i) {
        SupportLayer &layer = *object.add_support_layer(i, i, .2, .2 * (i + 1));
        extrusion_entities_append_paths(layer.support_fills.entities,
            Polylines{Polyline({point(0., 0.), point(.8, 0.)})}, erSupportMaterial,
            flow.mm3_per_mm(), flow.width(), flow.height());
        if (i == 1)
            extrusion_entities_append_paths(layer.support_fills.entities,
                Polylines{Polyline({point(6.2, 1.), point(7.5, 1.)})},
                load == 1 ? erSupportMaterialInterface : erSupportMaterial,
                flow.mm3_per_mm(), flow.width(), flow.height());
        if (i == 2)
            extrusion_entities_append_paths(layer.support_fills.entities,
                Polylines{Polyline({point(.4, 0.), point(7.5, 1.)})}, erSupportMaterial,
                flow.mm3_per_mm(), flow.width(), flow.height());
    }
    // The appendage stands on nothing, and the line above bridges 4.7 mm to it from its rooted end; once the unused
    // appendage is gone, the part of that line ending in the air carries nothing either and is cut back.
    REQUIRE(floating_support_islands(object, 0.).size() == 2);
    CHECK(remove_floating_support_crumbs(object, .4 * scaled<double>(1.) * scaled<double>(1.)) == (load == 0 ? 2 : 0));
    CHECK(floating_support_islands(object, 0.).size() == (load != 0 ? 2 : 0));
    CHECK(object.support_layers().back()->support_fills.entities.size() == 2);
}

TEST_CASE("Organic contacts standing on nothing are dropped with their ironing where they hold nothing",
    "[TreeSupport][Organic][Interface][Material][Regression]")
{
    // The contact of a lone tip, a loop 0.8 mm across and so no crumb, starts in the air: beside it, 0.1 mm away, lies
    // a step of the model that the lines ironing it reach over. Ironing holds nothing, so the contact does not stand on
    // the step by it. Where nothing lies over the contact, or the model does so by a twentieth of a line only, it is
    // dropped with its ironing. Where it holds the model or support, it stays, and is told of as standing on nothing,
    // and so it is in a raft, which holds the model across a gap of its own. On a line of support it stays whatever
    // lies over it. A line ironing the layer elsewhere stays.
    enum class Over { Nothing, Edge, Model, Support, Standing, Raft };
    const Over over       = GENERATE(Over::Nothing, Over::Edge, Over::Model, Over::Support, Over::Standing, Over::Raft);
    const bool plate_only = GENERATE(false, true);
    CAPTURE(int(over), plate_only);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", plate_only ? 1 : 0}, {"support_top_z_distance", .1},
        {"support_bottom_z_distance", 0.}, {"support_line_width", .4}, {"support_ironing", 1},
        {"raft_layers", over == Over::Raft ? 2 : 0}});
    TriangleMesh mesh = make_cube(1., 1., .2);
    TriangleMesh step = make_cube(1., 2., .2);
    step.translate(4.5, 0., 0.);
    mesh.merge(step);
    // Its outline goes 0.4 mm round the middle of the contact.
    const double middle = 6.;
    if (over == Over::Edge || over == Over::Model) {
        TriangleMesh roof = make_cube(3., 2., .2);
        roof.translate(over == Over::Edge ? middle + .38 : middle - .4, 0., .5);
        mesh.merge(roof);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{mesh}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(.4f, .2f, .2f);
    const auto line = [&](double x0, double y0, double x1, double y1) {
        return Polyline(Point::new_scale(x0, y0) - object.center_offset(),
            Point::new_scale(x1, y1) - object.center_offset());
    };
    const auto add = [&flow](SupportLayer &layer, Polylines axes, const ExtrusionRole role, const double part) {
        extrusion_entities_append_paths(layer.support_fills.entities, std::move(axes), role, part * flow.mm3_per_mm(),
            flow.width(), flow.height());
    };
    std::vector<SupportLayer*> layers;
    for (int i = 0; i < 3; ++ i)
        layers.push_back(object.add_support_layer(i, i, .2, .2 * (i + 1)));
    if (over == Over::Standing)
        add(*layers[0], { line(middle, .6, middle, 1.4) }, erSupportMaterial, 1.);
    Polygon loop = make_circle_num_segments(scale_(.2), 64);
    loop.translate(Point::new_scale(middle, 1.) - object.center_offset());
    add(*layers[1], { loop.split_at_first_point() }, erSupportMaterialInterface, 1.);
    // Four lines, whose beads end 0.1 mm over the step.
    for (const double y : { .85, .95, 1.05, 1.15 })
        add(*layers[1], { line(middle - .4, y, middle + .3, y) }, erIroning, .1);
    add(*layers[1], { line(0., .5, 1., .5) }, erIroning, .1);
    if (over == Over::Support)
        add(*layers[2], { line(middle - .3, 1., middle + .3, 1.) }, erSupportMaterial, 1.);
    std::vector<coordf_t> floating;
    const bool            dropped = over == Over::Nothing || over == Over::Edge;
    const size_t          left    = over == Over::Model || over == Over::Support || over == Over::Raft ? 1 : 0;
    const size_t          removed = remove_floating_support_crumbs(object, scale_(1.) * scale_(.4), &floating);
    CHECK(removed == size_t(dropped));
    CHECK(layers[1]->support_fills.entities.size() == (dropped ? 1 : 6));
    CHECK(floating.size() == left);
    CHECK(floating_support_islands(object, 0.).size() == left);
}

TEST_CASE("Organic cleanup climbing from an appendage takes what the cleanup has left below as the support it stands on",
    "[TreeSupport][Organic][Material][Regression]")
{
    // A crumb on nothing goes, and a line standing on it alone is left on nothing, with a roof over it. Climbing from
    // the line, the cleanup takes the roof for its load, which stands on the line alone now, though the line stood on
    // the crumb when all the layers were first checked: the line stays. So does a line on nothing higher up, over a
    // layer rooted all over, with a roof on it. But a line on nothing beside a column rooted all over, which it joins
    // on the layer above, under a roof on the column, goes: climbing from it, the cleanup finds the join rooted through
    // the layers below it, taken whole as they were when first checked.
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}, {"support_top_z_distance", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(.4f, .2f, .2f);
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    std::vector<SupportLayer*> layers;
    for (int i = 0; i < 7; ++i)
        layers.push_back(object.add_support_layer(i, i, .2, .2 * (i + 1)));
    const auto add = [&](const int layer, const double from, const double to, const ExtrusionRole role) {
        extrusion_entities_append_paths(layers[layer]->support_fills.entities,
            Polylines{Polyline({point(from, 0.), point(to, 0.)})}, role,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    // A column on the bed beside them.
    for (int i = 0; i < 5; ++i)
        add(i, 0., .8, erSupportMaterial);
    // The crumb, 0.37 mm2, below the 0.39 mm2 of a crumb, the line, 0.41 mm2, and the roof.
    add(1, 3., 3.6, erSupportMaterial);
    add(2, 3., 3.7, erSupportMaterial);
    add(3, 3.2, 4., erSupportMaterialInterface);
    add(5, 6., 6.8, erSupportMaterial);
    add(6, 6., 6.8, erSupportMaterialInterface);
    REQUIRE(floating_support_islands(object, 0.).size() == 2);
    CHECK(remove_floating_support_crumbs(object, .39 * scaled<double>(1.) * scaled<double>(1.)) == 1);
    CHECK(layers[1]->support_fills.entities.size() == 1);
    CHECK(layers[2]->support_fills.entities.size() == 2);
    CHECK(layers[3]->support_fills.entities.size() == 2);
    CHECK(layers[5]->support_fills.entities.size() == 1);
    CHECK(layers[6]->support_fills.entities.size() == 1);
    // The column, the line on nothing, 0.41 mm2, joined to it on the layer above, and the roof on the column.
    object.clear_support_layers();
    layers.clear();
    for (int i = 0; i < 8; ++i)
        layers.push_back(object.add_support_layer(i, i, .2, .2 * (i + 1)));
    for (int i = 0; i < 7; ++i)
        add(i, 0., .8, erSupportMaterial);
    add(5, 2., 2.7, erSupportMaterial);
    add(6, .4, 2.7, erSupportMaterial);
    add(7, 0., .8, erSupportMaterialInterface);
    REQUIRE(floating_support_islands(object, 0.).size() == 1);
    remove_floating_support_crumbs(object, .39 * scaled<double>(1.) * scaled<double>(1.));
    CHECK(layers[5]->support_fills.entities.size() == 1);
}

// The gap of the hollow base the warning tests below measure their hanging runs from: they lay their beads by hand.
static constexpr double organic_warning_gap = .25;

// The settings of those tests: one support line of organic_warning_gap at layers too fine for a wider gap, see
// organic_base_span().
static DynamicPrintConfig organic_warning_settings()
{
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .02}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}, {"support_line_width", organic_warning_gap}});
    return settings;
}

// Requires the gap of the hollow base of object to be organic_warning_gap.
static void require_organic_warning_gap(const PrintObject &object)
{
    REQUIRE_THAT(unscaled(organic_base_span(object)), Catch::Matchers::WithinAbs(organic_warning_gap, 1e-6));
}

TEST_CASE("Organic warnings detect beads hanging beside a rooted body", "[TreeSupport][Organic][Material][Regression]")
{
    // Returning wall, straight bridge, small overhang, interface, closed wall, wide return, gentle bridge,
    // returning wall inside a hollow body, straight bridge across that body's cavity, small returning wall, a wall
    // ending in the air, and straight bridges whose hanging run is 0.5 mm and 0.8 mm long. A straight run may hang
    // as far as a line across the gap of its base spans, 0.65 mm with a gap of 0.25 mm and beads 0.4 mm wide, and no
    // farther: measured beyond half a bead and 0.01 mm from what holds it, so across a gap in the material up to
    // 1.07 mm wide. On the model as well, which lies far from these beads.
    const int shape = GENERATE(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12);
    const bool model_roots = GENERATE(false, true);
    // Snug and Grid with a tree support type generate Organic support too.
    const char *style = GENERATE("organic", "default", "snug", "grid", "tree_slim", "tree_strong", "tree_hybrid");
    const bool warning = shape != 2 && shape != 11 && std::string_view(style).substr(0, 5) != "tree_";
    CAPTURE(shape, model_roots, style);
    auto settings = organic_warning_settings();
    settings.set_deserialize_strict({{"support_on_build_plate_only", !model_roots}, {"support_style", style}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    require_organic_warning_gap(object);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(shape == 9 ? .22f : .4f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const Polyline &axis, ExtrusionRole role = erSupportMaterial) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, role,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    SupportLayer &lower = *object.add_support_layer(0, 0, .2, .2);
    if (shape == 1 || shape == 6) {
        add(lower, Polyline({point(0., 0.), point(.5, 0.)}));
        add(lower, Polyline({point(3.5, 0.), point(4., 0.)}));
    } else if (shape == 11 || shape == 12) {
        // The bearings reach 0.41 mm past the ends of the beads below.
        const double gap = shape == 11 ? 1.32 : 1.62;
        add(lower, Polyline({point(0., 0.), point(2. - .5 * gap, 0.)}));
        add(lower, Polyline({point(2. + .5 * gap, 0.), point(4., 0.)}));
    } else if (shape == 7 || shape == 8)
        add(lower, Polyline({point(0., 0.), point(4., 0.), point(4., 4.), point(0., 4.), point(0., 0.)}));
    else
        add(lower, Polyline({point(0., 0.), point(4., 0.)}));
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    if (shape == 8)
        add(upper, Polyline({point(0., 2.), point(4., 2.)}));
    else if (shape == 1 || shape == 2 || shape == 11 || shape == 12)
        add(upper, Polyline({point(0., shape == 2 ? .39 : 0.), point(4., shape == 2 ? .39 : 0.)}));
    else if (shape == 10)
        add(upper, Polyline({point(0., 0.), point(4., 0.), point(4., 1.2)}));
    else if (shape == 6)
        add(upper, Polyline({point(0., 0.), point(2., .4), point(4., 0.)}));
    else if (shape == 5)
        add(upper, Polyline({point(0., 0.), point(2., 0.), point(2., 2.), point(3., 2.), point(3., 0.), point(4., 0.)}));
    else if (shape == 4)
        // Start inside the unsupported tongue, so clipping must rejoin both sides of the seam.
        add(upper, Polyline({point(2., 2.), point(2.1, 2.), point(2.1, 0.), point(4., 0.),
            point(0., 0.), point(2., 0.), point(2., 2.)}));
    else if (shape == 9)
        add(upper, Polyline({point(0., 0.), point(2., 0.), point(2., .48), point(2.1, .48), point(2.1, 0.), point(4., 0.)}));
    else
        add(upper, Polyline({point(0., 0.), point(2., 0.), point(2., 2.), point(2.1, 2.), point(2.1, 0.), point(4., 0.)}),
            shape == 3 ? erSupportMaterialInterface : erSupportMaterial);
    const size_t paths = upper.support_fills.entities.size();
    // The usual island-area cutoff must not hide a short returning wall.
    const auto heights = floating_support_islands(object, scale_(1.) * scale_(flow.width()));
    CHECK(heights.empty() == !warning);
    if (warning) {
        REQUIRE(heights.size() == 1);
        CHECK_THAT(heights.front(), Catch::Matchers::WithinAbs(.4, EPSILON));
    }
    organic_update_support_warning(object, heights);
    CHECK(organic_support_warning_statuses(print).empty() == !warning);
    CHECK(upper.support_fills.entities.size() == paths);
}

TEST_CASE("Organic warnings leave out what hangs no farther than thicker layers print over nothing", "[TreeSupport][Organic][Material]")
{
    // At layers a fifth of a line high the warning tells of every run that hangs: longer than its bead and ending in
    // the air or bent, or straight and longer than a line across the gap of the base. At layers of 0.27 lines and more
    // it leaves out the first up to five widths long and the second up to ten, and halfway between these heights each
    // limit lies halfway too. All lines are 0.4 mm wide, but for the end of a bead that prints in two widths, each of
    // whose paths counts against its own.
    struct Layers { double height, share; };
    const Layers layers = GENERATE(Layers{ .08, 0. }, Layers{ .094, .5 }, Layers{ .108, 1. }, Layers{ .2, 1. });
    enum Shape { End, TwoWidths, Bent, Straight };
    const Shape shape  = GENERATE(End, TwoWidths, Bent, Straight);
    const bool  longer = GENERATE(false, true);
    const auto  role   = GENERATE(erSupportMaterial, erSupportMaterialInterface);
    CAPTURE(layers.height, int(shape), longer, int(role));
    auto settings = organic_warning_settings();
    settings.set_deserialize_strict({{"layer_height", layers.height}, {"support_line_width", .4}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const auto path = [&](const std::vector<Vec2d> &points, const float width = .4f) {
        const Flow    flow(width, .2f, .2f);
        ExtrusionPath result(role, flow.mm3_per_mm(), flow.width(), flow.height());
        for (const Vec2d &point : points) {
            const Point at = Point::new_scale(point.x(), point.y()) - object.center_offset();
            result.polyline.points.emplace_back(double(at.x()), double(at.y()), 0.);
        }
        return result;
    };
    const auto add = [](SupportLayer &layer, const ExtrusionPaths &paths) {
        auto *bead  = new ExtrusionMultiPath();
        bead->paths = paths;
        layer.support_fills.entities.push_back(bead);
    };
    // What holds a line 0.4 mm wide reaches 0.41 mm from the axis of the line below, and beyond its end.
    const double reach = .41;
    const double hangs = shape == Straight ? unscaled(organic_base_span(object)) + .4 : .4;
    const double limit = hangs + layers.share * ((shape == Straight ? 10. : 5.) * .4 - hangs);
    // A run leaves its corridor, wider than a line, only from 1.12 mm on with a return 0.3 mm wide.
    const double length = (shape == Bent ? std::max(limit, 1.16) : limit) + (longer ? .02 : -.02);
    SupportLayer &lower = *object.add_support_layer(0, 0, .2, .2);
    if (shape == Straight) {
        add(lower, { path({{-5., 0.}, {0., 0.}}) });
        add(lower, { path({{length + 2. * reach, 0.}, {length + 2. * reach + 5., 0.}}) });
    } else
        add(lower, { path({{-5., 0.}, {5., 0.}}) });
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    if (shape == Straight)
        add(upper, { path({{-5., 0.}, {length + 2. * reach + 5., 0.}}) });
    else if (shape == Bent) {
        const double out = reach + .5 * (length - .3);
        add(upper, { path({{-5., 0.}, {0., 0.}, {0., out}, {.3, out}, {.3, 0.}, {5., 0.}}) });
    } else if (shape == End)
        add(upper, { path({{-5., 0.}, {0., 0.}, {0., reach + length}}) });
    else {
        // Half of the widths at 0.4 mm, the other half at 0.2 mm.
        const double wide = reach + .5 * limit, narrow = .5 * (length - .5 * limit);
        add(upper, { path({{-5., 0.}, {0., 0.}, {0., wide}}), path({{0., wide}, {0., wide + narrow}}, .2f) });
    }
    const size_t told = length > limit ? 1 : 0;
    CHECK(floating_support_islands(object, 0.).size() == size_t(length > hangs));
    CHECK(floating_support_islands(object, 0., true).size() == told);
    const ToolOrdering ordering(object, 0);
    REQUIRE_FALSE(ordering.empty());
    CHECK(floating_support_islands(object, 0., ordering).size() == told);
    organic_update_loaded_support_warning(object);
    CHECK(organic_support_warning_statuses(print).size() == told);
    if (shape == Straight)
        // The cleanup, which cannot cut a straight bridge, tells of it alike, also where it drops a dot from the layer.
        for (const size_t dots : { 0, 1 }) {
            if (dots > 0)
                add(upper, { path({{0., 9.}, {.1, 9.}}) });
            std::vector<coordf_t> left;
            CHECK(remove_floating_support_crumbs(object, scaled<double>(.4) * scaled<double>(1.), &left) == dots);
            CHECK(left.size() == told);
        }
}

TEST_CASE("Organic warnings tell of a line that only grazes what is below it at thick layers too", "[TreeSupport][Organic][Interface][Material]")
{
    // An interface line 0.4 mm wide goes on from the end of a line of the layer below. It hangs less than five widths,
    // which the warning leaves out at these layers where the line stands on the one below, 0.1 mm over its end, or on
    // the model beside it. Only 0.02 mm over that end nothing holds the line, and the warning tells of it, be it small
    // enough to count as a whole or not. Three such lines side by side, one island, hold each other no better.
    enum Hold { Edge, End, OnModel };
    const Hold   hold   = GENERATE(Edge, End, OnModel);
    const double length = GENERATE(1.2, 1.6);
    const size_t lines  = GENERATE(1, 3);
    CAPTURE(int(hold), length, lines);
    auto settings = organic_warning_settings();
    settings.set_deserialize_strict({{"layer_height", .2}, {"support_line_width", .4},
        {"support_on_build_plate_only", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const BoundingBox cube = get_extents(object.layers().front()->lslices);
    // The line starts 0.3 mm before the end of the cube, 0.1 mm beside it or far from it.
    const Point start(cube.max.x() - scaled<coord_t>(.3), cube.max.y() + scaled<coord_t>(hold == OnModel ? .1 : 5.));
    const auto  add = [&](SupportLayer &layer, const double from, const double to) {
        const Flow flow(.4f, .2f, .2f);
        Polylines  axes;
        for (size_t line = 0; line < lines; ++ line)
            axes.emplace_back(start + Point::new_scale(from, .38 * line), start + Point::new_scale(to, .38 * line));
        extrusion_entities_append_paths(layer.support_fills.entities, axes, erSupportMaterialInterface,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    const double over = hold == End ? .1 : .02;
    add(*object.add_support_layer(0, 0, .2, .2), over - 5.4, over - .4);
    add(*object.add_support_layer(1, 1, .2, .4), 0., length);
    const size_t told = hold == Edge ? lines : 0;
    CHECK(floating_support_islands(object, 0.).size() == lines);
    CHECK(floating_support_islands(object, 0., true).size() == told);
    const ToolOrdering ordering(object, 0);
    REQUIRE_FALSE(ordering.empty());
    CHECK(floating_support_islands(object, 0., ordering).size() == told);
    organic_update_loaded_support_warning(object);
    CHECK(organic_support_warning_statuses(print).empty() == (told == 0));
    std::vector<coordf_t> left;
    CHECK(remove_floating_support_crumbs(object, scaled<double>(.4) * scaled<double>(1.), &left) == 0);
    CHECK(left.size() == told);
}

TEST_CASE("Organic warnings hold each bead of a layer by the reach of its own width", "[TreeSupport][Organic][Material][Regression]")
{
    // Over a bead 0.4 mm wide, a bead 0.2 mm wide on it and a bead 0.8 mm wide whose axis lies 0.3 mm beyond the edge
    // of what it stands on, within half its width of it, joined to the narrow one by a link 0.4 mm wide: one island
    // standing on the bead below, each bead within the reach of its own width, which the checks of a layer find once
    // for each width and share, or near each bead of the width where those take up little of the layer. With its axis
    // 0.45 mm beyond that edge, the wide bead hangs.
    const bool wide_far = GENERATE(false, true);
    const bool large    = GENERATE(false, true);
    CAPTURE(wide_far, large);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, organic_warning_settings(), nullptr,
        false);
    print.process();
    PrintObject &object = *print.get_object(0);
    require_organic_warning_gap(object);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const auto add = [&](SupportLayer &layer, const Polyline &axis, const float width) {
        const Flow flow(width, .2f, .2f);
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, erSupportMaterial,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    SupportLayer &lower = *object.add_support_layer(0, 0, .2, .2);
    add(lower, Polyline({point(0., 0.), point(4., 0.)}), .4f);
    if (large)
        add(lower, Polyline({point(40., 40.), point(44., 40.)}), .4f);
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    add(upper, Polyline({point(0., 0.), point(4., 0.)}), .2f);
    // The bead below ends 0.2 mm from its axis, and what it holds 0.21 mm. The link leaves the reach of its own width
    // for less than it is wide.
    const double wide_y = .21 + (wide_far ? .45 : .3);
    add(upper, Polyline({point(0., wide_y), point(4., wide_y)}), .8f);
    add(upper, Polyline({point(4., 0.), point(4., wide_y)}), .4f);
    CHECK(floating_support_islands(object, 0.).empty() == ! wide_far);
}

TEST_CASE("Organic warnings tell of a small part that only grazes what is below it", "[TreeSupport][Organic][Material][Regression]")
{
    // A stroke 0.25 mm wide goes 0.2 mm out and back, its turn over the end of a bead of the layer below or beside it.
    // With the turn 0.01 mm over the edge of that bead nothing holds the stroke, though it touches the bead: its ends
    // lie as close as those of a loop, and what the turn leaves of it is too short to hang as a run. A tenth of a
    // millimetre over it, the stroke stands on the edge. As
    // part of a bead that stands on the one below, it is held however little it reaches over that itself. The cleanup
    // of the support, which tells of what it leaves on nothing, tells of the stroke that grazes the bead and prints it.
    // How far the turn reaches over the bead below.
    const double over = GENERATE(-.05, .01, .1);
    CAPTURE(over);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, organic_warning_settings(), nullptr,
        false);
    print.process();
    PrintObject &object = *print.get_object(0);
    require_organic_warning_gap(object);
    object.clear_support_layers();
    const Flow flow(.25f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const std::vector<Vec2d> &points) {
        Polyline axis;
        for (const Vec2d &point : points)
            axis.append(Point::new_scale(point.x(), point.y()) - object.center_offset());
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, erSupportMaterial,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    add(*object.add_support_layer(0, 0, .2, .2), {{0., 0.}, {4., 0.}});
    // The axis of the bead below ends at 4, its material half its width farther.
    const double turn = 4. + .25 - over;
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    add(upper, {{turn + .2, .03}, {turn, 0.}, {turn + .2, -.03}});
    const std::vector<coordf_t> heights(over < .1 ? 1 : 0, .4);
    CHECK_THAT(floating_support_islands(object, 0.), Catch::Matchers::Approx(heights));
    if (over > 0.)
        for (const size_t crumbs : {0, 1}) {
            // Also where the cleanup drops a dot over nothing from the layer.
            if (crumbs > 0)
                add(upper, {{8., 0.}, {8.1, 0.}});
            std::vector<coordf_t> left;
            CHECK(remove_floating_support_crumbs(object, scaled<double>(1.) * scaled<double>(.25), &left) == crumbs);
            CHECK_THAT(left, Catch::Matchers::Approx(heights));
            CHECK(upper.support_fills.entities.size() == 1);
        }
    add(upper, {{0., 0.}, {4., 0.}, {turn, 0.}});
    CHECK(floating_support_islands(object, 0.).empty());
}

TEST_CASE("Organic warnings find support beside what is below it on a bed too large for the usual scale", "[TreeSupport][Organic][Material][Regression]")
{
    // A bead 0.3 mm long, too short to hang as a run, 0.05 mm beside the bead of the layer below: it stands on nothing,
    // on a bed larger than LARGE_BED_THRESHOLD as well, whose coordinates are ten times as coarse.
    const bool large = GENERATE(false, true);
    CAPTURE(large);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, organic_warning_settings(), nullptr,
        false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    // The beads are laid and checked in the scale of the bed, put back however the test ends.
    struct Scale
    {
        const double before = SCALING_FACTOR;
        ~Scale() { SCALING_FACTOR = before; }
    } scale;
    if (large)
        SCALING_FACTOR = SCALING_FACTOR_INTERNAL_LARGE_PRINTER;
    const Flow flow(.4f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const Polyline &axis) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, erSupportMaterial,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    add(*object.add_support_layer(0, 0, .2, .2), Polyline({Point::new_scale(20., 0.), Point::new_scale(24., 0.)}));
    const double apart = flow.width() + .05;
    add(*object.add_support_layer(1, 1, .2, .4),
        Polyline({Point::new_scale(22., apart), Point::new_scale(22.3, apart)}));
    CHECK(floating_support_islands(object, 0.).size() == 1);
}

TEST_CASE("Organic dots split where their width changes stand on what lies under any of their paths", "[TreeSupport][Organic][Material][Regression]")
{
    // A dot 0.2 mm long printed in two paths along a line, 0.3 mm wide from 0 to 0.05 mm and 0.4 mm wide on to 0.2 mm,
    // beside the end of a bead below 0.4 mm wide, its island resting on that bead. With the bead from 0.14 mm on, the
    // second path of the dot lies over it and the dot stays; with the bead from 0.3 mm, no path does and it is dropped.
    const double start = GENERATE(.14, .3);
    CAPTURE(start);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, organic_warning_settings(), nullptr,
        false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.4f, .2f, .2f);
    extrusion_entities_append_paths(object.add_support_layer(0, 0, .2, .2)->support_fills.entities,
        Polylines{Polyline({point(start + .2, 0.), point(3., 0.)})}, erSupportMaterial, flow.mm3_per_mm(), flow.width(),
        flow.height());
    const auto path = [&](double x0, double x1, float width) {
        ExtrusionPath dot(erSupportMaterial, Flow(width, .2f, .2f).mm3_per_mm(), width, .2f);
        for (const Point &at : {point(x0, 0.), point(x1, 0.)})
            dot.polyline.points.emplace_back(double(at.x()), double(at.y()), 0.);
        return dot;
    };
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    auto *dot = new ExtrusionMultiPath();
    dot->paths.push_back(path(0., .05, .3f));
    dot->paths.push_back(path(.05, .2, .4f));
    upper.support_fills.entities.push_back(dot);
    remove_floating_support_crumbs(object, scale_(1.) * scale_(flow.width()));
    CHECK(upper.support_fills.entities.empty() == (start > .2));
}

TEST_CASE("Organic warnings judge a bead printed in several paths as a whole", "[TreeSupport][Organic][Material][Regression]")
{
    // 0: a long end hanging in the air, each of its paths shorter than the bead is wide. 1 and 2: a bridge of 0.5 mm, within
    // the hanging run of 0.65 mm the support may span, with a path ending in the middle of it, of an open bead and of
    // a loop. 3 and 4: a narrow end hanging 0.24 mm past what its own width reaches, whether the far end of the bead is
    // wide or as narrow. 5, 6 and 7: a bridge of 0.76 mm across the seam of a bead closed on itself, past the hanging
    // run of 0.65 mm the support may span, with paths of two widths and ends 0.1 mm apart, of one width, and with ends
    // that meet. 8 and 9: a wide path that barely
    // leaves what it reaches goes on in a free narrow end, shorter than the wide path is wide and far longer than it is
    // itself wide. 10: the same across a bridge of 0.78 mm, too long for the narrow path. 11: a wide path hanging 0.66 mm,
    // less than it is wide, with a narrow end of 0.01 mm, too short to change that. 12 and 13: a free end 0.6 mm wide
    // whose tip lies 0.55 and 0.61 mm from the start of the bead, 0.4 mm wide: the round caps 0.05 and 0.11 mm apart,
    // and the end with the seam, about 2.3 mm across, would pass for a bridge of a closed bead, as a bottom interface
    // 2.5 mm apart, only a setting here, lets a straight run hang as far as a line across it, 2.9 to 3.1 mm for these
    // widths. 14: the same with the tip 0.45 mm from the start, where the bead below holds it: a bridge of about 2 mm,
    // which hangs unless the span is that wide.
    const int shape = GENERATE(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14);
    CAPTURE(shape);
    auto settings = organic_warning_settings();
    if (shape >= 12)
        settings.set_deserialize_strict({{"support_interface_bottom_layers", 1},
            {"support_bottom_interface_spacing", 2.5}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    require_organic_warning_gap(object);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.4f, .2f, .2f);
    const auto bead = [&](const std::vector<Vec2d> &points, const float width = .4f) {
        ExtrusionPath path(erSupportMaterial, flow.mm3_per_mm(), width, flow.height());
        for (const Vec2d &p : points) {
            const Point at = point(p.x(), p.y());
            path.polyline.points.emplace_back(double(at.x()), double(at.y()), 0.);
        }
        return path;
    };
    const auto add = [&](SupportLayer &layer, const Polyline &axis) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, erSupportMaterial,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    SupportLayer &lower = *object.add_support_layer(0, 0, .2, .2);
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    if (shape == 0) {
        add(lower, Polyline({point(0., 0.), point(1., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(1., 0.)}));
        for (double x = 1.; x < 2.9; x += .3)
            multi->paths.push_back(bead({Vec2d(x, 0.), Vec2d(x + .3, 0.)}));
        upper.support_fills.entities.push_back(multi);
    } else if (shape == 1) {
        // The bearings reach 0.41 mm past the ends of the beads below.
        add(lower, Polyline({point(0., 0.), point(1.34, 0.)}));
        add(lower, Polyline({point(2.66, 0.), point(4., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(2.2, 0.)}));
        multi->paths.push_back(bead({Vec2d(2.2, 0.), Vec2d(4., 0.)}));
        upper.support_fills.entities.push_back(multi);
    } else if (shape >= 12) {
        add(lower, Polyline({point(0., 0.), point(0., 3.), point(3., 3.), point(3., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(0., 3.), Vec2d(3., 3.), Vec2d(3., 0.)}));
        multi->paths.push_back(bead({Vec2d(3., 0.), Vec2d(shape == 12 ? .55 : shape == 13 ? .61 : .45, 0.)}, .6f));
        upper.support_fills.entities.push_back(multi);
    } else if (shape == 10) {
        add(lower, Polyline({point(0., 0.), point(1., 0.)}));
        add(lower, Polyline({point(2.7, 0.), point(4., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(1.63, 0.)}, .8f));
        multi->paths.push_back(bead({Vec2d(1.63, 0.), Vec2d(4., 0.)}, .2f));
        upper.support_fills.entities.push_back(multi);
    } else if (shape >= 8) {
        add(lower, Polyline({point(0., 0.), point(4., 0.)}));
        const float  wide  = shape == 9 ? .4f : .8f;
        const double joint = shape == 11 ? 1.1 : shape == 9 ? .42 : .62;
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(1., joint)}, wide));
        multi->paths.push_back(bead({Vec2d(1., joint), Vec2d(1., shape == 11 ? 1.11 : shape == 9 ? .75 : 1.37)}, .2f));
        upper.support_fills.entities.push_back(multi);
    } else if (shape >= 5) {
        add(lower, Polyline({point(2.7902, 0.), point(4., 0.), point(4., 1.), point(0., 1.), point(0., 0.), point(1.2598, 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(2., 0.), Vec2d(4., 0.)}));
        multi->paths.push_back(bead({Vec2d(4., 0.), Vec2d(4., 1.), Vec2d(0., 1.), Vec2d(0., 0.), Vec2d(shape == 7 ? 2. : 1.9, 0.)}, shape == 6 ? .4f : .3f));
        upper.support_fills.entities.push_back(multi);
    } else if (shape >= 3) {
        add(lower, Polyline({point(0., 0.), point(4., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(1., 0.)}, shape == 3 ? .8f : .2f));
        multi->paths.push_back(bead({Vec2d(1., 0.), Vec2d(4., 0.), Vec2d(4., .55)}, .2f));
        upper.support_fills.entities.push_back(multi);
    } else {
        add(lower, Polyline({point(2.66, 0.), point(4., 0.), point(4., 1.), point(0., 1.), point(0., 0.), point(1.34, 0.)}));
        auto *loop = new ExtrusionLoop();
        loop->paths.push_back(bead({Vec2d(0., 0.), Vec2d(2.2, 0.)}));
        loop->paths.push_back(bead({Vec2d(2.2, 0.), Vec2d(4., 0.), Vec2d(4., 1.), Vec2d(0., 1.), Vec2d(0., 0.)}));
        upper.support_fills.entities.push_back(loop);
    }
    const bool held = shape == 1 || shape == 2 || shape == 11 || shape == 14;
    CHECK(floating_support_islands(object, scale_(1.) * scale_(flow.width())).empty() == held);
}

TEST_CASE("Organic cleanup judges a bead printed in several paths as a whole", "[TreeSupport][Organic][Material][Regression]")
{
    // The shapes 0, 1 and 2 of the warnings above, with nothing standing on them. 0: a long end hanging in the air,
    // each of its paths shorter than the bead is wide, is trimmed back to what holds it. 1 and 2: a bridge of 0.5 mm,
    // within the hanging run of 0.65 mm the support may span, with a path ending in the middle of it, of an open bead
    // and of a loop, stays whole, though the run of the path ending there, 0.45 mm, is longer than the bead is wide.
    // 3: that bridge in paths shorter than the bead is wide, with such an end past it trimmed back: what is left of the
    // bead stays whole, though its paths over the gap, taken apart, would be dots standing on nothing. 4: that bridge
    // of a loop starting in it, 0.45 mm past its start, with a wall running out and back where its two paths meet cut
    // off: what is left of the loop stays one bead across its start, closed across the cut. 5: the end of 0 in paths
    // 0.25 mm wide, of a bead of two widths, is trimmed back as well. 6: the bridge of 1 with its far path 0.3 mm wide,
    // 0.87 of the span the support may bridge, stays whole as well. 7: the wall of 4 running out 1 mm wide, with the
    // loop starting at its tip: the loop is closed across the cut, which takes its start out, by a join 1 mm long along
    // the edge of what holds it. 8: an open bead running out and back over a gap where its two paths meet, its bearings
    // 1.18 mm apart over nothing, past the span: no join connects them, so the bead stays whole, and the warning
    // reports it. 9: a bead of two widths whose path 0.3 mm wide ends 0.24 mm past where it is held, less than it is
    // wide, keeps its end. 10: the loop of 7 with one side of its wall a path 0.3 mm wide, held less far than the
    // other: the join steps from where the wider path is held onto the edge of where the narrower one is, and runs
    // along it. 11: the loop of 7 printed as an open bead whose ends lie 0.1 mm apart, closed as a loop is. 12: an
    // open bead running out 14 degrees off the edge of what holds it in a path 0.45 mm wide and back in one 0.3 mm
    // wide, cut across their ends: each is held as far as it is wide, and the join steps onto the narrower edge too.
    // 13: a bead along the edge of what holds it, its axis 0.05 mm past it, in a path 0.3 mm wide and 0.305 mm long
    // ending in a stub 0.35 mm wide: it is no dot, though its paths together are no longer than the stub is wide, and
    // stays whole. 14: an open bead running out 0.8 mm past what holds it and back, in paths 0.45 and 0.4 mm wide,
    // its ends 0.41 mm apart, so closed on itself, under an interface over its seam and clear of the round ends of
    // its paths: the seam prints nothing, so the run round it carries nothing and is trimmed back. 15: that bead in
    // paths 0.4 mm wide, its ends 0.4 mm apart. 16: the bead of 8 out in a path 0.45 mm wide and back in one 0.3 mm
    // wide, over beads 1.42 mm apart: a join is as wide as the narrower path it connects, whose bearings lie 0.7 mm
    // apart, past the span of 0.55 mm a path that wide may bridge, though the bearing of the wider path lies within
    // the 0.7 mm of its own span: no join connects them, so the bead stays whole as 8 does.
    const int shape = GENERATE(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16);
    CAPTURE(shape);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, organic_warning_settings(), nullptr,
        false);
    print.process();
    PrintObject &object = *print.get_object(0);
    require_organic_warning_gap(object);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.4f, .2f, .2f);
    const auto bead = [&](const std::vector<Vec2d> &points, const float width = .4f) {
        ExtrusionPath path(erSupportMaterial, flow.mm3_per_mm(), width, flow.height());
        for (const Vec2d &p : points) {
            const Point at = point(p.x(), p.y());
            path.polyline.points.emplace_back(double(at.x()), double(at.y()), 0.);
        }
        return path;
    };
    const auto add = [&](SupportLayer &layer, const Polyline &axis) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, erSupportMaterial,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    SupportLayer &lower = *object.add_support_layer(0, 0, .2, .2);
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    if (shape == 0 || shape == 5) {
        add(lower, Polyline({point(0., 0.), point(1., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(1., 0.)}));
        for (double x = 1.; x < 2.9; x += .3)
            multi->paths.push_back(bead({Vec2d(x, 0.), Vec2d(x + .3, 0.)}, shape == 5 ? .25f : .4f));
        upper.support_fills.entities.push_back(multi);
    } else if (shape == 1 || shape == 6) {
        // The bearings reach 0.41 mm past the ends of the beads below, 0.36 mm for the narrower path.
        add(lower, Polyline({point(0., 0.), point(1.34, 0.)}));
        add(lower, Polyline({point(2.66, 0.), point(4., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(2.2, 0.)}));
        multi->paths.push_back(bead({Vec2d(2.2, 0.), Vec2d(4., 0.)}, shape == 6 ? .3f : .4f));
        upper.support_fills.entities.push_back(multi);
    } else if (shape == 3) {
        add(lower, Polyline({point(0., 0.), point(1.34, 0.)}));
        add(lower, Polyline({point(2.66, 0.), point(4., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(1.6, 0.)}));
        for (double x = 1.6; x < 2.7; x += .3)
            multi->paths.push_back(bead({Vec2d(x, 0.), Vec2d(x + .3, 0.)}));
        multi->paths.push_back(bead({Vec2d(2.8, 0.), Vec2d(4., 0.)}));
        for (double x = 4.; x < 5.9; x += .3)
            multi->paths.push_back(bead({Vec2d(x, 0.), Vec2d(x + .3, 0.)}));
        upper.support_fills.entities.push_back(multi);
    } else if (shape == 4 || shape == 7 || shape == 10 || shape == 11) {
        add(lower,
            Polyline({point(2.66, 0.), point(4., 0.), point(4., 1.), point(0., 1.), point(0., 0.), point(1.34, 0.)}));
        const double back = shape == 4 ? 2.9 : 2.;
        const double tip  = shape == 11 ? 1.9 : 2.;
        const ExtrusionPath bottom =
            bead({Vec2d(1.8, 0.), Vec2d(4., 0.), Vec2d(4., 1.), Vec2d(3., 1.), Vec2d(3., tip)});
        const ExtrusionPath top =
            bead({Vec2d(3., 2.), Vec2d(back, 2.), Vec2d(back, 1.), Vec2d(0., 1.), Vec2d(0., 0.), Vec2d(1.8, 0.)});
        ExtrusionPaths paths = shape == 4 ? ExtrusionPaths{bottom, top} : ExtrusionPaths{top, bottom};
        if (shape == 10) {
            paths.back().polyline.points.pop_back();
            paths.push_back(bead({Vec2d(3., 1.), Vec2d(3., 2.)}, .3f));
        }
        if (shape == 11) {
            auto *multi = new ExtrusionMultiPath();
            multi->paths = std::move(paths);
            upper.support_fills.entities.push_back(multi);
        } else {
            auto *loop = new ExtrusionLoop();
            loop->paths = std::move(paths);
            upper.support_fills.entities.push_back(loop);
        }
    } else if (shape == 8) {
        add(lower, Polyline({point(0., 0.), point(1., 0.)}));
        add(lower, Polyline({point(3., 0.), point(4., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(2., 0.), Vec2d(2., 1.)}));
        multi->paths.push_back(bead({Vec2d(2., 1.), Vec2d(2.1, 1.), Vec2d(2.1, 0.), Vec2d(4., 0.)}));
        upper.support_fills.entities.push_back(multi);
    } else if (shape == 9) {
        // The path 0.3 mm wide is held to 0.36 mm past the end of the bead below.
        add(lower, Polyline({point(0., 0.), point(1., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(1., 0.)}));
        multi->paths.push_back(bead({Vec2d(1., 0.), Vec2d(1.6, 0.)}, .3f));
        upper.support_fills.entities.push_back(multi);
    } else if (shape == 12) {
        // The paths are held to 0.425 and 0.35 mm off the axis of the bead below.
        add(lower, Polyline({point(0., 0.), point(14., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(2., 0.), Vec2d(7., 1.25)}, .45f));
        multi->paths.push_back(bead({Vec2d(7., 1.25), Vec2d(12., 0.), Vec2d(14., 0.)}, .3f));
        upper.support_fills.entities.push_back(multi);
    } else if (shape == 13) {
        add(lower, Polyline({point(0., 0.), point(1., 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(.3, .25), Vec2d(.605, .25)}, .3f));
        multi->paths.push_back(bead({Vec2d(.605, .25), Vec2d(.643, .25)}, .35f));
        upper.support_fills.entities.push_back(multi);
    } else if (shape == 14 || shape == 15) {
        // The interface lies over the seam, more than 0.03 mm off the round ends of the paths, farther than
        // footing_reach.
        add(lower, Polyline({point(0., 0.), point(1., 0.)}));
        const double side = shape == 14 ? .205 : .2;
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(
            bead({Vec2d(1.8, - side), Vec2d(.3, - side), Vec2d(.3, side)}, shape == 14 ? .45f : .4f));
        multi->paths.push_back(bead({Vec2d(.3, side), Vec2d(1.8, side)}));
        upper.support_fills.entities.push_back(multi);
        ExtrusionPath contact(erSupportMaterialInterface, flow.mm3_per_mm(), .05f, flow.height());
        contact.polyline = bead({Vec2d(2., 0.), Vec2d(2., .02)}, .05f).polyline;
        object.add_support_layer(2, 2, .2, .6)->support_fills.entities.push_back(new ExtrusionPath(contact));
    } else if (shape == 16) {
        add(lower, Polyline({point(0., 0.), point(1., 0.)}));
        add(lower, Polyline({point(2.42, 0.), point(3.42, 0.)}));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({Vec2d(0., 0.), Vec2d(1.7, 0.), Vec2d(1.7, 1.)}, .45f));
        multi->paths.push_back(bead({Vec2d(1.7, 1.), Vec2d(1.8, 1.), Vec2d(1.8, 0.), Vec2d(3.42, 0.)}, .3f));
        upper.support_fills.entities.push_back(multi);
    } else {
        add(lower,
            Polyline({point(2.66, 0.), point(4., 0.), point(4., 1.), point(0., 1.), point(0., 0.), point(1.34, 0.)}));
        auto *loop = new ExtrusionLoop();
        loop->paths.push_back(bead({Vec2d(0., 0.), Vec2d(2.2, 0.)}));
        loop->paths.push_back(bead({Vec2d(2.2, 0.), Vec2d(4., 0.), Vec2d(4., 1.), Vec2d(0., 1.), Vec2d(0., 0.)}));
        upper.support_fills.entities.push_back(loop);
    }
    std::vector<coordf_t> floating;
    remove_floating_support_crumbs(object, scale_(1.) * scale_(flow.width()), &floating);
    Polygons material;
    for_each_extrusion_path(upper.support_fills, [&](const ExtrusionPath &path) {
        append(material, organic_bead(path.as_polyline(), scale_(path.width)));
    });
    material = union_(material);
    const double row = shape == 13 ? .25 : 0.;
    CHECK(contains(material, point(.5, row)));
    const bool trimmed = shape == 0 || shape == 5 || shape == 14 || shape == 15;
    if (shape == 14 || shape == 15) {
        // On the axis of each arm: between them, where the arms of 15 touch, either would do.
        const double side = shape == 14 ? .205 : .2;
        CHECK_FALSE(contains(material, point(1.7, side)));
        CHECK_FALSE(contains(material, point(1.7, - side)));
    } else {
        const double probe = trimmed ? 2.5 : shape == 3 ? 1.85 : shape == 9 ? 1.7 : shape == 13 ? .7 : 2.;
        CHECK(contains(material, point(probe, row)) == ! trimmed);
    }
    if (shape == 3)
        CHECK(! contains(material, point(5.5, 0.)));
    const bool loop = shape == 4 || shape == 7 || shape == 10 || shape == 11;
    if (loop) {
        CHECK(! contains(material, point(2.95, 1.9)));
        CHECK(contains(material, point(2.5, 1.3)) == (shape != 4));
    }
    if (shape == 12) {
        CHECK(! contains(material, point(7., 1.1)));
        CHECK(contains(material, point(7., .35)));
    }
    if (loop || shape == 12) {
        // What is left of the bead is one bead, a loop closed on itself: each of its paths starts where the one before
        // ends.
        REQUIRE(upper.support_fills.entities.size() == 1);
        Points ends;
        for_each_extrusion_path(upper.support_fills, [&](const ExtrusionPath &path) {
            ends.push_back(path.first_point());
            ends.push_back(path.last_point());
        });
        if (loop)
            ends.push_back(ends.front());
        for (size_t i = 1; i + 1 < ends.size(); i += 2)
            CHECK(ends[i] == ends[i + 1]);
    }
    if (shape == 8)
        CHECK(contains(material, point(2.05, .9)));
    if (shape == 16)
        CHECK(contains(material, point(1.75, .9)));
    // The warning finds nothing the cleanup leaves, but for the beads it cannot cut.
    const bool whole = shape == 8 || shape == 16;
    CHECK(floating.empty() == ! whole);
    CHECK(floating == floating_support_islands(object, scale_(1.) * scale_(flow.width()), true));
}

// Paths of a bead given by their points in mm and their widths.
using OrganicTestBead = std::vector<std::pair<std::vector<Vec2d>, float>>;

// How many parts of a bead of several paths over beads one layer below the warning about support over nothing counts. A
// bottom interface spacing span wider than the gap of the base lets a straight run hang as far as a line across it.
static size_t organic_multi_path_warnings(const OrganicTestBead &below, const OrganicTestBead &above, const bool reversed,
    const double span = 0.)
{
    auto settings = organic_warning_settings();
    if (span > 0.)
        settings.set_deserialize_strict({{"support_interface_bottom_layers", 1}, {"support_bottom_interface_spacing", span}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    require_organic_warning_gap(object);
    object.clear_support_layers();
    const Flow flow(.4f, .2f, .2f);
    const auto path = [&](const std::vector<Vec2d> &points, const float width) {
        ExtrusionPath path(erSupportMaterial, flow.mm3_per_mm(), width, flow.height());
        for (const Vec2d &p : points) {
            const Point at = Point::new_scale(p.x(), p.y()) - object.center_offset();
            path.polyline.points.emplace_back(double(at.x()), double(at.y()), 0.);
        }
        return path;
    };
    SupportLayer &lower = *object.add_support_layer(0, 0, .2, .2);
    for (const auto &[points, width] : below)
        lower.support_fills.entities.push_back(new ExtrusionPath(path(points, width)));
    auto *multi = new ExtrusionMultiPath();
    for (const auto &[points, width] : above)
        multi->paths.push_back(path(points, width));
    if (reversed)
        multi->reverse();
    object.add_support_layer(1, 1, .2, .4)->support_fills.entities.push_back(multi);
    return floating_support_islands(object, 0.).size();
}

TEST_CASE("Organic warnings over a bead do not depend on support out of its reach", "[TreeSupport][Organic][Material][Regression]")
{
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_base_pattern", "default"}, {"support_on_build_plate_only", 1},
        {"support_interface_bottom_layers", 0}, {"support_line_width", organic_warning_gap}, {"min_layer_height", "0.02"},
        {"layer_height", .02}, {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    require_organic_warning_gap(object);
    const auto bead = [](const Points &points, const float width) {
        const Flow flow(width, .1f, .4f);
        ExtrusionPath path(erSupportMaterial, flow.mm3_per_mm(), width, .1f);
        for (const Point &p : points)
            path.polyline.points.emplace_back(double(p.x()), double(p.y()), 0.);
        return path;
    };
    // Points in nanometres. A path 0.4 mm wide and 1 mm long, joined to one 0.8 mm wide, runs along the edge of the reach of
    // a long sloped bead below, within nanometres of it, where whether it hangs turns on the last nanometre. A path 0.3 mm
    // wide on the sloped bead has the layer checked. A bead below bent around the far end of the sloped one lies far beyond
    // the reach of the path.
    const auto warnings = [&](const bool far, const bool reversed) {
        object.clear_support_layers();
        SupportLayer &lower = *object.add_support_layer(0, 0, .1, .1);
        SupportLayer &upper = *object.add_support_layer(1, 1, .1, .2);
        lower.support_fills.entities.push_back(new ExtrusionPath(bead({{-20000000, -2530000}, {20000000, 2950000}}, .4f)));
        if (far)
            lower.support_fills.entities.push_back(new ExtrusionPath(bead({{-9000000, 277000}, {2050000, 1790850},
                {2850000, 2400450}, {24000000, 5298000}, {24500000, 4566500}, {25000000, 2435000}, {24000000, 1698000},
                {3250000, -1144750}, {2250000, -781750}, {-9000000, -2323000}}, .4f)));
        upper.support_fills.entities.push_back(new ExtrusionPath(bead({{-5000000, -475000}, {-4000000, -338000}}, .3f)));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({{-1001001, -341169}, {-1001, -204169}}, .8f));
        multi->paths.push_back(bead({{-1001, -204169}, {998999, -67169}}, .4f));
        if (reversed)
            multi->reverse();
        upper.support_fills.entities.push_back(multi);
        return floating_support_islands(object, 0.).size();
    };
    for (const bool reversed : {false, true}) {
        CAPTURE(reversed);
        const size_t near = warnings(false, reversed);
        CHECK(warnings(true, reversed) == near);
        // The path along the edge of the reach leaves the layer with a run hanging.
        CHECK(near == 1);
    }
}

TEST_CASE("Organic warnings over a run of a bead as long as it is wide do not depend on its direction", "[TreeSupport][Organic][Material][Regression]")
{
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_base_pattern", "default"}, {"support_on_build_plate_only", 1},
        {"support_interface_bottom_layers", 0}, {"support_line_width", organic_warning_gap}, {"min_layer_height", "0.02"},
        {"layer_height", .02}, {"initial_layer_print_height", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    require_organic_warning_gap(object);
    const auto bead = [](const Points &points, const float width) {
        const Flow flow(width, .1f, .4f);
        ExtrusionPath path(erSupportMaterial, flow.mm3_per_mm(), width, .1f);
        for (const Point &p : points)
            path.polyline.points.emplace_back(double(p.x()), double(p.y()), 0.);
        return path;
    };
    // Points in nanometres. A bead of paths 0.2, 0.4 and 0.8 mm wide starts in the air, its run before a bead 0.4 mm wide
    // below exactly one width long in the widths of its paths, 112349 / 200000 + 123466 / 400000 + 103672 / 800000, a sum
    // in floating point that differs in its last digit with the order the bead runs in.
    const auto warnings = [&](const bool reversed) {
        object.clear_support_layers();
        SupportLayer &lower = *object.add_support_layer(0, 0, .1, .1);
        SupportLayer &upper = *object.add_support_layer(1, 1, .1, .2);
        lower.support_fills.entities.push_back(new ExtrusionPath(bead({{949687, -2000000}, {949687, 2000000}}, .4f)));
        auto *multi = new ExtrusionMultiPath();
        multi->paths.push_back(bead({{0, 0}, {112349, 0}}, .2f));
        multi->paths.push_back(bead({{112349, 0}, {235815, 0}}, .4f));
        multi->paths.push_back(bead({{235815, 0}, {1000000, 0}}, .8f));
        if (reversed)
            multi->reverse();
        upper.support_fills.entities.push_back(multi);
        return floating_support_islands(object, 0.).size();
    };
    // No longer than a width, the run does not hang.
    CHECK(warnings(false) == 0);
    CHECK(warnings(true) == 0);
}

TEST_CASE("Organic warnings over a bead of several paths do not depend on its direction", "[TreeSupport][Organic][Material][Regression]")
{
    // A bead closed on itself across a seam 0.35 mm long between a path 0.8 mm wide and one 0.2 mm wide, whose round caps
    // touch. The bead 0.4 mm wide below leaves a gap under the seam, its far end at far_end: the free stretches on both
    // sides of the seam, joined, span no farther than the support may with the far end at 2.12 mm, and farther at
    // 2.2602 and 2.5 mm.
    const auto [far_end, expected] = GENERATE(table<double, size_t>({ { 2.12, 0 }, { 2.2602, 1 }, { 2.5, 1 } }));
    CAPTURE(far_end);
    const OrganicTestBead below{{{{.6898, 0.}, {0., 0.}, {0., 3.}, {4., 3.}, {4., 0.}, {far_end, 0.}}, .4f}};
    const OrganicTestBead above{{{{1.75, 0.}, {4., 0.}, {4., 3.}, {0., 3.}, {0., 0.}}, .2f}, {{{0., 0.}, {1.4, 0.}}, .8f}};
    const size_t forward = organic_multi_path_warnings(below, above, false);
    CHECK(organic_multi_path_warnings(below, above, true) == forward);
    CHECK(forward == expected);
}

TEST_CASE("Organic warnings count only the part of a seam out of reach of the bead below", "[TreeSupport][Organic][Material][Regression]")
{
    // The bead of the test above, shifted by shift: the far end of the bead below moves by 0.01 mm under the start of the
    // narrow path, which then leaves its last 0.005 mm free and the seam starts hanging on from it. What the seam adds is no
    // more than what of it is out of reach, as for a bead of one width.
    const auto row = GENERATE(table<double, double, double>({ { .1898, 0., 2.055 }, { .2948, .3, 2.355 } }));
    const double near_end = std::get<0>(row), shift = std::get<1>(row), far_end = std::get<2>(row);
    CAPTURE(near_end, shift, far_end);
    const auto warnings = [&](const double end) {
        const OrganicTestBead below{{{{near_end, 0.}, {0., 0.}, {0., 3.}, {4., 3.}, {4., 0.}, {end, 0.}}, .4f}};
        const OrganicTestBead above{{{{1.75 + shift, 0.}, {4., 0.}, {4., 3.}, {0., 3.}, {0., 0.}}, .2f},
            {{{0., 0.}, {1.4 + shift, 0.}}, .8f}};
        return organic_multi_path_warnings(below, above, false);
    };
    const size_t count = warnings(far_end);
    CHECK(warnings(far_end + .01) == count);
    // The bead hangs either way.
    CHECK(count == 1);
}

TEST_CASE("Organic warnings hold the seam of a bead only where the caps of its ends touch the bead below", "[TreeSupport][Organic][Material][Regression]")
{
    // A bead closed on itself across a seam 0.49 mm long between a path 0.2 mm wide and one 0.8 mm wide, whose round caps
    // just touch, over a U-shaped bead 0.4 mm wide below starting at near_end and a post 0.2 mm wide ending at post_end
    // beside the seam. A band 0.5 mm wide along the seam would reach the post at 0.34 mm or the end of the U at -0.4102 mm,
    // which neither cap touches: the bead hangs there as with the post at 0.6 mm. A post at 0.14 mm touches the narrow cap.
    const auto row = GENERATE(table<double, double, size_t>({ { -.5302, .34, 1 }, { -.4102, .6, 1 }, { -.5302, .14, 0 } }));
    const double near_end = std::get<0>(row), post_end = std::get<1>(row);
    const size_t expected = std::get<2>(row);
    CAPTURE(near_end, post_end);
    const OrganicTestBead below{{{{near_end, 0.}, {-3., 0.}, {-3., -3.}, {3., -3.}, {3., 0.}, {1.5002, 0.}}, .4f},
        {{{.06, post_end}, {.06, 1.2}}, .2f}};
    const OrganicTestBead above{{{{0., 0.}, {-3., 0.}, {-3., -3.}, {3., -3.}, {3., 0.}}, .2f}, {{{3., 0.}, {.49, 0.}}, .8f}};
    CHECK(organic_multi_path_warnings(below, above, false) == expected);
    CHECK(organic_multi_path_warnings(below, above, true) == expected);
}

TEST_CASE("Organic warnings join the free stretches on both sides of a seam however short", "[TreeSupport][Organic][Material][Regression]")
{
    // A bead closed on itself, a path 0.4 mm wide and one 0.3 mm wide whose ends lie gap apart, from nothing to well beyond
    // the geometric tolerance. The bead below leaves 0.38 mm of it free on each side of the seam, a bridge of 0.76 mm
    // together, past the hanging run of 0.65 mm the support may span.
    const double gap = GENERATE(0., 1e-6, 5e-5, 1e-4, 1.01e-4, 2e-4, .1);
    CAPTURE(gap);
    const OrganicTestBead below{{{{2.7902, 0.}, {4., 0.}, {4., 1.}, {0., 1.}, {0., 0.}, {1.2598, 0.}}, .4f}};
    const OrganicTestBead above{{{{2., 0.}, {4., 0.}}, .4f}, {{{4., 0.}, {4., 1.}, {0., 1.}, {0., 0.}, {2. - gap, 0.}}, .3f}};
    CHECK(organic_multi_path_warnings(below, above, false) == 1);
    CHECK(organic_multi_path_warnings(below, above, true) == 1);
}

TEST_CASE("Organic warnings over a bead do not depend on how its straight paths are divided", "[TreeSupport][Organic][Material][Regression]")
{
    // A path 0.5 mm wide turns 0.42 mm off the line between two bearings 2.17 mm apart, where a path 0.2 mm wide starts: the
    // narrow path leaves its own corridor and hangs, whether or not a point divides its first straight stretch.
    const bool divided = GENERATE(false, true);
    CAPTURE(divided);
    const OrganicTestBead below{{{{-.46, -1.}, {-.46, 1.}}, .4f}, {{{1.71, -1.}, {1.71, 1.}}, .4f}};
    std::vector<Vec2d> narrow{{.2, .42}};
    if (divided)
        narrow.emplace_back(.68, .252);
    narrow.emplace_back(1.4, 0.);
    narrow.emplace_back(1.8, 0.);
    const OrganicTestBead above{{{{-.65, 0.}, {0., 0.}, {.2, .42}}, .5f}, {narrow, .2f}};
    // A straight run may hang as far as a line across a bottom interface spacing of 2 mm here: the narrow path hangs only
    // by leaving the corridor of its own width.
    CHECK(organic_multi_path_warnings(below, above, false, 2.) == 1);
}

TEST_CASE("Organic warning and cleanup passes stop when the slicing is cancelled", "[TreeSupport][Organic][Regression]")
{
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(.4f, .2f, .2f);
    extrusion_entities_append_paths(object.add_support_layer(0, 0, .2, .2)->support_fills.entities,
        Polylines{Polyline({Point::new_scale(0., 0.), Point::new_scale(1., 0.)})}, erSupportMaterial,
        flow.mm3_per_mm(), flow.width(), flow.height());
    print.cancel();
    CHECK_THROWS_AS(floating_support_islands(object, 0.), CanceledException);
    CHECK_THROWS_AS(remove_floating_support_crumbs(object, 0.), CanceledException);
}

TEST_CASE("Organic cleanup trims unloaded returning walls while retaining their rooted body and contacts", "[TreeSupport][Organic][Material][Regression]")
{
    const int load = GENERATE(0, 1, 2); // unloaded, interface, model contact
    const int closure = GENERATE(0, 1, 2); // open, closed, overlapping bead ends across a seam gap
    const bool closed = closure != 0;
    const bool interior = GENERATE(false, true);
    // Snug with a tree support type generates Organic support too.
    const char *style = GENERATE("default", "snug");
    CAPTURE(load, closure, interior, style);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}, {"support_top_z_distance", .1}, {"support_style", style}});
    TriangleMesh mesh = make_cube(1., 1., .1);
    if (load == 2) {
        TriangleMesh roof = make_cube(.4, .4, .1);
        roof.translate(1.8, 1.8, .5);
        mesh.merge(roof);
    }
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{mesh}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.4f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const Polyline &axis, ExtrusionRole role = erSupportMaterial) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, role,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    SupportLayer &lower = *object.add_support_layer(0, 0, .2, .2);
    if (interior)
        add(lower, Polyline({point(0., 0.), point(4., 0.), point(4., 4.), point(0., 4.), point(0., 0.)}));
    else
        add(lower, Polyline({point(0., 0.), point(4., 0.)}));
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    Polyline wall({point(0., 0.), point(2., 0.), point(2., 2.), point(2.1, 2.), point(2.1, 0.), point(4., 0.)});
    if (closed) {
        wall.append(wall.first_point());
        std::rotate(wall.points.begin(), wall.points.begin() + 2, wall.points.end() - 1);
        wall.points.back() = wall.points.front();
        if (closure == 2)
            wall.points.back().y() -= scale_(.005);
    }
    add(upper, wall);
    if (load == 1)
        add(upper, Polyline({point(1.9, 2.), point(2.2, 2.)}), erSupportMaterialInterface);
    const Polygons tip{Polygon({point(1.5, 1.), point(2.5, 1.), point(2.5, 2.5), point(1.5, 2.5)})};
    const auto tip_length = [&] {
        double length = 0.;
        for_each_extrusion_path(upper.support_fills, [&](const ExtrusionPath &path) {
            length += total_length(intersection_pl(Polylines{path.as_polyline()}, tip));
        });
        return length;
    };
    REQUIRE(tip_length() > 0.);
    std::vector<coordf_t> floating;
    remove_floating_support_crumbs(object, scale_(1.) * scale_(flow.width()), &floating);
    CHECK((tip_length() > 0.) == (load != 0));
    // A returning wall left on its load is what the warning check finds.
    CHECK(floating == floating_support_islands(object, scale_(1.) * scale_(flow.width()), true));
    CHECK(floating.empty() == (load == 0));
    Polygons material;
    for_each_extrusion_path(upper.support_fills, [&](const ExtrusionPath &path) {
        append(material, organic_bead(path.as_polyline(), scale_(path.width)));
    });
    material = union_(material);
    CHECK(contains(material, point(1., 0.)));
    CHECK(contains(material, point(3., 0.)));
    CHECK(floating_support_islands(object, 0.).empty() == (load == 0));
    CHECK(upper.support_fills.entities.size() == (load == 1 ? 2 : 1));
    if (closed) {
        bool closed_wall = true;
        bool continuous_wall = true;
        for_each_extrusion_path(upper.support_fills, [&](const ExtrusionPath &path) {
            if (path.role() == erSupportMaterial) {
                closed_wall = closed_wall && path.as_polyline().is_closed();
                continuous_wall = continuous_wall && path.first_point().distance_to(path.last_point()) <= scale_(flow.width());
            }
        });
        CHECK(continuous_wall);
        if (closure == 1 || load == 0)
            CHECK(closed_wall);
    }
}

TEST_CASE("Organic cleanup keeps a wall excursion that alone holds a load of the layers above", "[TreeSupport][Organic][Material][Regression]")
{
    // A wall leaves the support below, runs out over nothing and returns, with the support on the build plate only. A
    // bead of the layer above stands on the excursion alone: an interface, or a base carrying one a layer higher, which
    // the excursion is kept for, or a base carrying nothing, which goes with it.
    enum { Unloaded, Interface, UnderInterface };
    const int load = GENERATE(Unloaded, Interface, UnderInterface);
    CAPTURE(load);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}, {"support_top_z_distance", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.4f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const Polyline &axis, ExtrusionRole role = erSupportMaterial) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, role,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    add(*object.add_support_layer(0, 0, .2, .2), Polyline({point(0., 0.), point(4., 0.)}));
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    add(upper, Polyline({point(0., 0.), point(2., 0.), point(2., 2.), point(2.1, 2.), point(2.1, 0.), point(4., 0.)}));
    SupportLayer &above = *object.add_support_layer(2, 2, .2, .6);
    const Polyline bead({point(1.9, 2.), point(2.2, 2.)});
    add(above, bead, load == Interface ? erSupportMaterialInterface : erSupportMaterial);
    if (load == UnderInterface)
        add(*object.add_support_layer(3, 3, .2, .8), bead, erSupportMaterialInterface);
    remove_floating_support_crumbs(object, scale_(1.) * scale_(flow.width()));
    Polylines axes;
    for_each_extrusion_path(upper.support_fills,
        [&axes](const ExtrusionPath &path) { axes.push_back(path.as_polyline()); });
    CHECK((get_extents(axes).max.y() > point(0., 1.5).y()) == (load != Unloaded));
    CHECK(above.support_fills.empty() == (load == Unloaded));
}

TEST_CASE("Organic cleanup keeps one of the wall excursions that hold a load of the layers above together", "[TreeSupport][Organic][Material][Regression]")
{
    // Two walls run out over nothing side by side and return, with the support on the build plate only. A bead of the
    // layer above lies on both excursions, an interface or a base carrying one a layer higher: each excursion alone
    // would hold it, and one of them stays. Under a base carrying nothing both go, and it goes with them.
    enum { Unloaded, Interface, UnderInterface };
    const int load = GENERATE(Unloaded, Interface, UnderInterface);
    CAPTURE(load);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}, {"support_top_z_distance", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.4f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const Polyline &axis, ExtrusionRole role = erSupportMaterial) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, role,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    add(*object.add_support_layer(0, 0, .2, .2), Polyline({point(0., 0.), point(5., 0.)}));
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    add(upper, Polyline({point(0., 0.), point(2., 0.), point(2., 2.), point(2.1, 2.), point(2.1, 0.)}));
    add(upper, Polyline({point(2.75, 0.), point(2.75, 2.), point(2.85, 2.), point(2.85, 0.), point(5., 0.)}));
    SupportLayer &above = *object.add_support_layer(2, 2, .2, .6);
    const Polyline bead({point(1.9, 2.), point(2.95, 2.)});
    add(above, bead, load == Interface ? erSupportMaterialInterface : erSupportMaterial);
    if (load == UnderInterface)
        add(*object.add_support_layer(3, 3, .2, .8), bead, erSupportMaterialInterface);
    remove_floating_support_crumbs(object, scale_(1.) * scale_(flow.width()));
    size_t excursions = 0;
    for_each_extrusion_path(upper.support_fills, [&](const ExtrusionPath &path) {
        if (get_extents(path.as_polyline()).max.y() > point(0., 1.5).y())
            ++ excursions;
    });
    CHECK(excursions == (load == Unloaded ? 0 : 1));
    CHECK(above.support_fills.empty() == (load == Unloaded));
}

TEST_CASE("Organic cleanup leaves open a closed wall of which only a run going round nothing is held", "[TreeSupport][Organic][Material][Regression]")
{
    // A closed wall crosses the one bead of the layer below and goes round far over nothing. Cleanup leaves the run on
    // that bead alone: closed again, the wall would go back over it and print it twice. The seam lies out over nothing
    // or on the run, which is then left in one piece from end to end, also across the gap a printed wall has there.
    enum { SeamCutOff, SeamOnRun, SeamGapOnRun };
    const int seam = GENERATE(SeamCutOff, SeamOnRun, SeamGapOnRun);
    CAPTURE(seam);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.4f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const Polyline &axis) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, erSupportMaterial,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    const double length = 4.;
    add(*object.add_support_layer(0, 0, .2, .2), Polyline({point(0., 0.), point(length, 0.)}));
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    const double end = seam == SeamGapOnRun ? 2. - .15 * flow.spacing() : 2.;
    add(upper, seam == SeamCutOff ?
        Polyline({point(-1., 0.), point(5., 0.), point(5., 3.), point(-1., 3.), point(-1., 0.)}) :
        Polyline({point(2., 0.), point(5., 0.), point(5., 3.), point(-1., 3.), point(-1., 0.), point(end, 0.)}));
    remove_floating_support_crumbs(object, 0.);
    Polylines axes;
    for_each_extrusion_path(upper.support_fills,
        [&axes](const ExtrusionPath &path) { axes.push_back(path.as_polyline()); });
    REQUIRE(axes.size() == 1);
    const double run = unscaled<double>(get_extents(axes).size().x());
    CHECK(run > length);
    CHECK(run < length + 3. * flow.width());
    CHECK_THAT(unscaled<double>(axes.front().length()), Catch::Matchers::WithinAbs(run, .05));
}

TEST_CASE("Organic cleanup keeps the wall round a body closed where it cuts off a narrow excursion or a side that hangs", "[TreeSupport][Organic][Material][Regression]")
{
    // A wall round a body 6 mm wide, on the same wall of the layer below, runs out over nothing and returns 0.6 mm from
    // where it left. The join across that neck runs along the round ends of what is kept on both sides, for most of its
    // length where the excursion widens going out: it closes the wall all the same. So does the join along the edge of
    // what a bead below holds, where the wall goes round a thin body and its far side hangs beyond that: its two sides
    // lie nearer each other than a line is wide, as lines side by side do.
    const auto [thin, widens] =
        GENERATE(table<bool, double>({ { false, 0. }, { false, .2 }, { false, 1. }, { false, 2. }, { true, 0. } }));
    CAPTURE(thin, widens);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.4f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const Polyline &axis) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, erSupportMaterial,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    add(*object.add_support_layer(0, 0, .2, .2), thin ? Polyline({point(0., 0.), point(6., 0.)}) :
        Polyline({point(0., 0.), point(6., 0.), point(6., 6.), point(0., 6.), point(0., 0.)}));
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    add(upper, thin ?
        Polyline({point(0., .05), point(6., .05), point(6., .5), point(0., .5), point(0., .05)}) :
        Polyline({point(0., 0.), point(6., 0.), point(6., 6.), point(3.3, 6.), point(3.3 + widens, 8.),
            point(2.7 - widens, 8.), point(2.7, 6.), point(0., 6.), point(0., 0.)}));
    REQUIRE(remove_floating_support_crumbs(object, 0.) > 0);
    Polylines axes;
    for_each_extrusion_path(upper.support_fills,
        [&axes](const ExtrusionPath &path) { axes.push_back(path.as_polyline()); });
    REQUIRE(axes.size() == 1);
    CHECK(get_extents(axes).max.y() < point(0., thin ? .45 : 7.).y());
    CHECK(get_extents(axes).max.y() > point(0., .05 + .5 * flow.width()).y());
    CHECK(axes.front().is_closed());
}

TEST_CASE("Organic repaired walls remain continuous around forbidden support areas", "[TreeSupport][Organic][Material][Regression]")
{
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(.2, .2, .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.2f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const Polyline &axis) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, erSupportMaterial,
            flow.mm3_per_mm(), flow.width(), flow.height());
    };
    SupportLayer &lower = *object.add_support_layer(0, 0, .2, .2);
    add(lower, Polyline({point(0., .3), point(4., .3)}));
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    add(upper, Polyline({point(0., .3), point(1., .3), point(1., 2.), point(3., 2.), point(3., .3), point(4., .3)}));
    const Polygons forbidden{Polygon({point(1.3, .4), point(2.7, .4), point(2.7, .8), point(1.3, .8)})};
    const Polygons area{Polygon({point(-.2, 0.), point(4.2, 0.), point(4.2, 2.2), point(-.2, 2.2)})};
    upper.support_islands = diff_ex(area, forbidden);
    CHECK(remove_floating_support_crumbs(object, scale_(1.) * scale_(flow.width())) > 0);
    REQUIRE(upper.support_fills.entities.size() == 1);
    Polylines axes;
    for_each_extrusion_path(upper.support_fills, [&](const ExtrusionPath &path) { axes.push_back(path.as_polyline()); });
    REQUIRE(axes.size() == 1);
    CHECK(get_extents(axes.front()).max.y() < point(0., .9).y());
    const Polygons printed = organic_bead(axes.front(), scale_(flow.width()));
    CHECK(intersection(printed, offset(forbidden, -scale_(.0005), jtRound, SCALED_EPSILON)).empty());
    CHECK(floating_support_islands(object, 0.).empty());
}

TEST_CASE("Organic walls repaired on the build plate only go round where a join across bridges farther than the base", "[TreeSupport][Organic][Material][Regression]")
{
    // A wall leaves the support below between two arms of it and returns. Cleanup cuts the excursion off and joins the
    // ends it keeps, straight or round along the support below. Support on the build plate only prints no bottom
    // interface, so the joins bridge no farther than a line across the gap of the base, and a route round keeps off
    // the beads the layer keeps. Where that fails, leaves the wall no shorter, leaves more of the layer above on
    // nothing than the other repair, or as much but runs over the wall where it keeps it and the other repair does
    // not, the wall is repaired more widely, with joins as far as a straight bead bridges without hanging, a line
    // across a bottom interface 3 mm apart here, and over the beads kept.
    // The arms are those of a U 1 mm deep, 2.4 mm apart or as far as a join straight across bridges the gap of the
    // base and half a line, or of one 6 mm deep, which a join may go round, or two lines 2 mm apart, which it may not.
    // A bead the layer keeps may run along the bottom of the U, where a route round would run, or the wall itself go on
    // there, with a bead of an interface of the layer above over the route round by an arm of the U, which only that
    // holds, with a bead kept along the bottom of the U nearer that arm, or alone; or such a bead of an interface lie
    // over the middle of a join straight across, or there with another by the arm of the U, which a route round holds
    // for longer than a line, or reach from over the arm of the U to there, with another over the bottom of the U,
    // which only a route round holds, or two short ones lie there with that one, or reach from the join to a bead kept
    // inside the excursion, which holds it but where it stands on nothing itself, or the wall go on on the layer
    // above. A repair leaving more whole islands of the layer above on nothing gives way to one leaving fewer, or only
    // a run of a bead over nothing longer than the bead is wide.
    enum { WideU, NarrowU, DeepU, Lines };
    enum { Alone, KeptBead, OwnLeg, Above, AbovePartly, AboveWall, OwnLegCarries, OwnLegKept, AboveAndBottom,
        AboveHeldAway, AboveAndBeside, AboveTwoAndBottom, AboveHeldAdrift };
    enum { Round, Straight, Kept };
    const auto row = GENERATE(table<int, bool, double, int, int>({ { WideU, false, 0., Alone, Round },
        { WideU, false, 3., Alone, Round }, { WideU, true, 3., Alone, Straight },
        { NarrowU, false, 3., Alone, Straight }, { DeepU, false, 3., Alone, Straight },
        { Lines, false, 3., Alone, Straight }, { Lines, false, 0., Alone, Kept }, { WideU, false, 3., KeptBead, Round },
        { WideU, true, 0., KeptBead, Round }, { WideU, false, 3., OwnLeg, Straight },
        { WideU, false, 3., Above, Straight }, { WideU, false, 3., AbovePartly, Straight },
        { WideU, false, 3., AboveWall, Round }, { WideU, false, 3., OwnLegCarries, Round },
        { WideU, false, 0., OwnLegKept, Round }, { WideU, false, 3., AboveAndBottom, Round },
        { WideU, false, 3., AboveHeldAway, Round }, { WideU, false, 3., AboveAndBeside, Straight },
        { WideU, false, 3., AboveTwoAndBottom, Straight }, { WideU, false, 3., AboveHeldAdrift, Straight } }));
    const int    arms = std::get<0>(row), extra = std::get<3>(row), join = std::get<4>(row);
    const bool   on_model       = std::get<1>(row);
    const double bottom_spacing = std::get<2>(row);
    CAPTURE(arms, on_model, bottom_spacing, extra);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", on_model ? 0 : 1}, {"support_interface_bottom_layers", 2},
        {"support_bottom_interface_spacing", bottom_spacing}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(.2, .2, .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const auto point = [&](double x, double y) -> Point { return Point::new_scale(x, y) - object.center_offset(); };
    const Flow flow(.4f, .2f, .2f);
    const auto add = [&](SupportLayer &layer, const Polyline &axis, const ExtrusionRole role = erSupportMaterial) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{axis}, role, flow.mm3_per_mm(),
            flow.width(), flow.height());
    };
    const double width = flow.width();
    // How far a line across the gap of the base bridges, and how far a line across the bottom interface does.
    const double base  = unscaled(organic_base_span(object)) + width;
    const double span  = std::max(base, bottom_spacing + width);
    // The axes of the arms, from x = 1, where the wall leaves them and comes back, and how far a join straight across
    // leaves their reach, half a line beyond their beads.
    Polylines below;
    double    right = 0., left = 1., straight = 0.;
    if (arms == Lines) {
        right    = 3.;
        straight = right - left;
        below.emplace_back(Polyline({point(0., 0.), point(left, 0.)}));
        below.emplace_back(Polyline({point(right, 0.), point(right + 1.4, 0.)}));
    } else {
        const double apart = arms == NarrowU ? base - .5 * width + width : 2.4;
        const double depth = arms == DeepU ? 6. : 1.;
        straight = apart - width;
        below.emplace_back(Polyline({point(0., 0.), point(1., 0.), point(1., -depth), point(1. + apart, -depth),
            point(1. + apart, 0.), point(2.4 + apart, 0.)}));
        left  = 1. + .5 * width;
        right = 1. + apart - .5 * width;
        // Room inside the U, between the reach of its arms, to go round.
        REQUIRE(apart > 2. * width + .1);
    }
    REQUIRE((straight <= base) == (arms == NarrowU));
    REQUIRE((straight <= span) == (arms == NarrowU || bottom_spacing > 0.));
    // Inside the excursion, farther from it than the reach of its bead, a bead kept on a line of the support below, or
    // a longer one on nothing, not cut as a tongue as it carries what lies over it, which cleanup drops once the join
    // straight across holds that.
    const Polyline inside = extra == AboveHeldAdrift ? Polyline({point(1.7, 1.5), point(2.7, 1.5)}) :
                                                       Polyline({point(2., 1.5), point(2.4, 1.5)});
    SupportLayer  &lower = *object.add_support_layer(0, 0, .2, .2);
    for (const Polyline &axis : below)
        add(lower, axis);
    if (extra == AboveHeldAway)
        add(lower, inside);
    SupportLayer &upper = *object.add_support_layer(1, 1, .2, .4);
    // The wall goes on beyond the U, or down its arm and back along its bottom, held by it, for longer than a line
    // beside a route round, which is shorter than the excursion going round a bead kept there as well.
    const bool     own_leg   = extra == OwnLeg || extra == OwnLegCarries || extra == OwnLegKept;
    const Polyline wall_axis = own_leg ?
        Polyline({point(0., 0.), point(left, 0.), point(left, 2.), point(right, 2.), point(right, 0.),
            point(right, -.65), point(extra == OwnLegKept ? 2.7 : 1.9, -.65)}) :
        Polyline({point(0., 0.), point(left, 0.), point(left, 2.), point(right, 2.), point(right, 0.),
            point(right + 1.2, 0.)});
    add(upper, wall_axis);
    // Over the bottom of the U, held by it, where a route round along the inner edge of its reach would run: away from
    // the wall, or before it goes on there, its bead touching that of the wall, and an interface, as cleanup drops a
    // short bead of the base there.
    const Polyline kept_bead = extra == OwnLegKept ? Polyline({point(1.8, -.65), point(2.3, -.65)}) :
                                                     Polyline({point(1.9, -.65), point(2.5, -.65)});
    const bool     kept      = extra == KeptBead || extra == OwnLegKept;
    if (kept)
        add(upper, kept_bead, extra == OwnLegKept ? erSupportMaterialInterface : erSupportMaterial);
    if (extra == AboveHeldAway || extra == AboveHeldAdrift)
        add(upper, inside);
    // Over the middle of a join straight across, which holds it, not over the excursion, or from over the arm there; or
    // the wall again, which stands on its arms where a join straight across leaves them as where a route round does; or
    // beside the left arm of the U, over a route round, nearer neither a join straight across nor the wall where it is
    // kept than half a line but a run longer than a line; or over the bottom of the U, held by a route round only,
    // with two short ones over the middle of a join straight across; or from just over a join straight across to the
    // bead kept inside the excursion, beyond the box of the join, or to the bead on nothing there.
    const bool    held_above = extra == Above || extra == AbovePartly || extra == OwnLegCarries ||
                               extra == AboveAndBottom || extra == AboveHeldAway || extra == AboveAndBeside ||
                               extra == AboveTwoAndBottom || extra == AboveHeldAdrift;
    SupportLayer *top        = nullptr;
    if (held_above || extra == AboveWall) {
        top = object.add_support_layer(2, 2, .2, .6);
        if (extra == AboveWall)
            add(*top, wall_axis);
        else if (extra == OwnLegCarries || extra == AboveAndBeside)
            add(*top, Polyline({point(left + .25, -.2), point(left + .25, -.8)}), erSupportMaterialInterface);
        else if (extra == AboveHeldAway || extra == AboveHeldAdrift)
            add(*top, Polyline({point(2.2, .7), point(2.2, 1.5)}), erSupportMaterialInterface);
        else if (extra == AboveTwoAndBottom) {
            add(*top, Polyline({point(1.7, .5), point(1.95, .5)}), erSupportMaterialInterface);
            add(*top, Polyline({point(2.45, .5), point(2.7, .5)}), erSupportMaterialInterface);
        }
        else
            add(*top, Polyline({point(extra == Above ? 1.95 : .9, .35), point(2.45, .35)}), erSupportMaterialInterface);
        if (extra == AboveAndBeside)
            add(*top, Polyline({point(1.95, .35), point(2.45, .35)}), erSupportMaterialInterface);
        if (extra == AboveAndBottom || extra == AboveTwoAndBottom)
            add(*top, Polyline({point(1.8, -.5), point(2.6, -.5)}), erSupportMaterialInterface);
        // The interface over the bottom of the U holds another: one that holds nothing is dropped where it hangs.
        if (extra == AboveTwoAndBottom)
            add(*object.add_support_layer(3, 3, .2, .8), Polyline({point(1.8, -.5), point(2.6, -.5)}),
                erSupportMaterialInterface);
    }
    const bool trimmed = join != Kept;
    CHECK((remove_floating_support_crumbs(object, scale_(1.) * scale_(flow.width())) > 0) == trimmed);
    Polylines axes;
    for_each_extrusion_path(upper.support_fills, [&](const ExtrusionPath &path) {
        axes.push_back(path.as_polyline());
    });
    REQUIRE(axes.size() == (kept || extra == AboveHeldAway ? 2 : 1));
    std::sort(axes.begin(), axes.end(), [](const Polyline &a, const Polyline &b) { return a.length() > b.length(); });
    const Polyline &wall = axes.front();
    const BoundingBox extents = get_extents(wall);
    CHECK((extents.max.y() < point(0., 1.).y()) == trimmed);
    // The wall going on along the bottom of the U lies there anyway.
    if (!own_leg)
        CHECK((extents.min.y() < point(0., -.2).y()) == (join == Round));
    if (kept) {
        CHECK(axes.back() == kept_bead);
        // The route round runs beside the bead kept, its bead at most touching it: no strip of the two 0.01 mm wide.
        CHECK(offset(intersection(organic_bead(wall, scale_(width)), organic_bead(kept_bead, scale_(width))),
            - scale_(.005)).empty());
    }
    if (held_above)
        CHECK(top->support_fills.entities.size() ==
            (extra == AboveTwoAndBottom ? 3 : extra == AboveAndBottom || extra == AboveAndBeside ? 2 : 1));
    if (extra == OwnLeg) {
        // A route round would run over the wall where it keeps it, so the wall is joined straight across: no point of
        // the wall below the bearings lies nearer its kept part than half a line, but on it.
        const Polylines kept_part = diff_pl(Polylines{wall_axis},
            Polygons{Polygon({point(-1., .3), point(5., .3), point(5., 3.), point(-1., 3.)})});
        size_t beside = 0;
        for (const Point &at : wall.equally_spaced_points(scale_(.01)))
            if (at.y() < point(0., .25).y()) {
                double nearest = std::numeric_limits<double>::max();
                for (const Polyline &part : kept_part)
                    for (const Line &line : part.lines())
                        nearest = std::min(nearest, line.distance_to(at));
                if (nearest > scale_(.005) && nearest < scale_(.5 * width - .005))
                    ++ beside;
            }
        CHECK(beside == 0);
    }
    if (trimmed) {
        Polygons material;
        for (const Polyline &axis : below)
            append(material, organic_bead(axis, scale_(width)));
        double longest = 0.;
        for (const Polyline &run : diff_pl(Polylines{wall}, offset(union_(material), scale_(.5 * width + .02))))
            longest = std::max(longest, unscaled(run.length()));
        // The joins bridge no farther than a line across the gap of the base, but where the wall is repaired as on the
        // model.
        const bool first = join == Round || arms == NarrowU;
        CHECK(longest <= (first ? base : span) + EPSILON);
    }
    // What hangs is only an excursion kept whole, or the bead of the layer above that hangs from where it stands
    // over the join straight across or over the route round the repair does not take, or from the join it stands on
    // once the bead on nothing that held it is dropped.
    const bool held = trimmed && extra != AboveAndBottom && extra != AboveAndBeside && extra != AboveTwoAndBottom &&
        extra != AboveHeldAdrift;
    CHECK(floating_support_islands(object, 0.).empty() == held);
}

// Support layers 0.2 mm high of paths 0.4 mm wide, printed on a hollow base whose interface lines lie spacing apart.
struct OrganicSparseRoof
{
    Model        model;
    Print        print;
    PrintObject *object = nullptr;

    explicit OrganicSparseRoof(const double spacing)
    {
        const DynamicPrintConfig settings = config(spacing);
        init_print(std::vector<TriangleMesh>{make_cube(1., 1., .2)}, print, model, settings, nullptr, false);
        object = print.get_object(0);
        object->slice();
    }
    static DynamicPrintConfig config(const double spacing)
    {
        DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
        settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
            {"support_style", "organic"}, {"support_base_pattern", "default"}, {"support_on_build_plate_only", 0},
            {"support_interface_top_layers", 2}, {"support_interface_bottom_layers", 0}, {"support_ironing", 0},
            {"support_interface_spacing", spacing}, {"support_line_width", .4}, {"raft_layers", 0},
            {"layer_height", .2}, {"initial_layer_print_height", .2}});
        return settings;
    }
    SupportLayer &layer(const int i, const std::vector<Points> &paths, const ExtrusionRole role)
    {
        SupportLayer &added = *object->add_support_layer(i, i, .2, .2 * (i + 1));
        const Flow    flow(.4f, .2f, .4f);
        for (const Points &points : paths)
            extrusion_entities_append_paths(added.support_fills.entities, Polylines{Polyline(points)}, role,
                flow.mm3_per_mm(), flow.width(), flow.height());
        return added;
    }
    static Polylines axes(const SupportLayer &layer)
    {
        Polylines lines;
        for_each_extrusion_path(layer.support_fills, [&lines](const ExtrusionPath &path) {
            lines.emplace_back(path.as_polyline());
        });
        return lines;
    }
};

TEST_CASE("Organic lines of a sparse roof run round over nothing no longer than they have to", "[TreeSupport][Organic][Interface][Regression]")
{
    // Interface lines 4 mm apart, and on the two layers over them the same lines joined by a run bending out over
    // nothing. It goes straight from line to line; where that would leave the support, print past its outline or run
    // beside a line there already, it is left out, and on the layer over that goes straight a line farther out, but
    // for the first of these. It stays where the lines lie farther apart than they are set to, where it reaches
    // farther out than the middle between two lines lies from them, where it ends in the air, where it is most of a
    // ring held on one side or would leave less than a line within it, and where the lines are set closer than the base
    // bridges.
    enum Case { Straight, Outside, Beside, Retraced, Loop, SmallLoop, FlatLoop, Far, FarOut, OpenEnd, Dense };
    const Case c =
        GENERATE(Straight, Outside, Beside, Retraced, Loop, SmallLoop, FlatLoop, Far, FarOut, OpenEnd, Dense);
    CAPTURE(int(c));
    OrganicSparseRoof roof(c == Dense ? .5 : 4.);
    const auto        at    = [](double x, double y) { return Point::new_scale(20. + x, 20. + y); };
    const double      right = c == Far ? 6. : c == Dense ? 1.4 : 4.;
    const double      turn  = c == Dense ? .35 : 1.;
    const double      out   = c == FarOut ? -3. : c == Dense ? -1.1 : -1.5;
    std::vector<Points> below{{at(0., 6.), at(0., 0.)}, {at(right, 6.), at(right, 0.)}};
    std::vector<Points> lines{
        {at(0., 6.), at(0., 0.), at(turn, out), at(right - turn, out), at(right, 0.), at(right, 6.)}};
    if (c == OpenEnd)
        lines.front().resize(4);
    else if (c == Retraced) {
        below = {{at(0., 4.), at(0., 0.)}, {at(0., 4.), at(3., 4.)}, {at(0., 0.), at(3., 0.)}};
        lines = {{at(0., 3.7), at(0., .3)},
            {at(3., 4.), at(0., 4.), at(-1.5, 3.5), at(-1.5, .5), at(0., 0.), at(3., 0.)}};
    } else if (c == Loop) {
        below = {{at(0., 3.), at(0., -3.)}};
        lines = {{at(2.5, .5), at(1.5, 1.5), at(-.3, 1.5), at(-.3, -1.5), at(1.5, -1.5), at(2.5, -.5), at(2.5, .5)}};
    } else if (c == SmallLoop) {
        below = {{at(.55, -.24), at(.55, .24)}};
        lines = {{}};
        for (int i = 0; i <= 16; ++ i)
            lines.front().push_back(at(.6 * std::cos(i * PI / 8.), .6 * std::sin(i * PI / 8.)));
    } else if (c == FlatLoop) {
        below = {{at(-.2, .5), at(1.4, .5)}};
        lines = {{at(0., .45), at(1.2, .45), at(1.2, -.6), at(0., -.6), at(0., .45)}};
    }
    roof.layer(0, below, erSupportMaterialInterface);
    Polygons islands{Polygon({at(-3., -3.), at(9., -3.), at(9., 9.), at(-3., 9.)})};
    // A post of the model on the straight way, or just past its axis.
    if (c == Outside || c == Beside) {
        const double edge = c == Outside ? -1. : -.25;
        islands = diff(islands, Polygons{Polygon({at(1.5, edge), at(2.5, edge), at(2.5, 5.), at(1.5, 5.)})});
    }
    SupportLayer *upper[2];
    for (int i = 0; i < 2; ++ i) {
        upper[i] = &roof.layer(i + 1, lines, erSupportMaterialInterface);
        upper[i]->support_islands = union_ex(islands);
    }
    std::vector<coordf_t> floating;
    remove_floating_support_crumbs(*roof.object, scale_(1.) * scale_(.4), &floating);
    CHECK(floating == floating_support_islands(*roof.object, 0., true));
    const bool stays = c == Far || c == FarOut || c == OpenEnd || c == Dense || c == SmallLoop ||
        c == FlatLoop;
    // The upper of the two stands on the lower, as it was. What stays hangs farther than the warning leaves out at
    // layers this thick.
    CHECK(floating_support_islands(*roof.object, 0.).size() == size_t(stays));
    CHECK(floating.size() == size_t(stays));
    for (const SupportLayer *layer : upper) {
        const Polylines axes = OrganicSparseRoof::axes(*layer);
        if (stays) {
            REQUIRE(axes.size() == 1);
            CHECK(axes.front().points == lines.front());
            continue;
        }
        const BoundingBox box = get_extents(axes);
        // No farther out than a line past what the layer below prints.
        const double past = layer == upper[0] ? .5 : 1.;
        if (c == Retraced)
            CHECK(box.min.x() > at(- past, 0.).x());
        else if (c == Loop)
            CHECK(box.max.x() < at(past, 0.).x());
        else
            CHECK(box.min.y() > at(0., - past).y());
        const bool left_out = c == Outside || ((c == Beside || c == Retraced) && layer == upper[0]);
        CHECK(axes.size() == size_t(1 + (c == Retraced) + left_out));
        // The lines themselves stay whole.
        double length = 0.;
        for (const Polyline &line : axes)
            length += unscaled(line.length());
        const double kept = c == Retraced ? 3.4 + 2. * 3. : c == Loop ? 3. + 2. * .5 + 3. : 12.;
        CHECK(length > kept);
        CHECK(length < kept + (left_out || c == Loop ? 0. : 4.) + 4. * past);
    }
}

TEST_CASE("Organic lines of a sparse roof go straight from the support to the model", "[TreeSupport][Organic][Interface][Regression]")
{
    // Two interface lines 4 mm apart joined by a run bending out over nothing, one line on the support below and the
    // other one on the top of a block of the model: the run goes straight, unless the support may not stand on it.
    // The model is not looked at where the run bridges from support to support, however near the block.
    enum Case { ToModel, OnPlateOnly, Bridging };
    const Case c = GENERATE(ToModel, OnPlateOnly, Bridging);
    CAPTURE(int(c));
    DynamicPrintConfig settings = OrganicSparseRoof::config(4.);
    settings.set_deserialize_strict({{"support_bottom_z_distance", 0.}});
    TriangleMesh blocks = make_cube(2., 8., .2), under = make_cube(2., 8., .2);
    under.translate(10.f, 1.f, 0.f);
    blocks.merge(under);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{blocks}, print, model, settings, nullptr, false);
    print.set_status_silent();
    print.process();
    settings.set_deserialize_strict({{"support_on_build_plate_only", c == OnPlateOnly}});
    print.apply(model, settings);
    PrintObject &object = *print.get_object(0);
    object.slice();
    object.clear_support_layers();
    const Flow flow(.4f, .2f, .4f);
    const auto at    = [&object](double x, double y) { return Point(Point::new_scale(x, y) - object.center_offset()); };
    const auto print_line = [&flow](SupportLayer &layer, Points points) {
        extrusion_entities_append_paths(layer.support_fills.entities, Polylines{Polyline(std::move(points))},
            erSupportMaterialInterface, flow.mm3_per_mm(), flow.width(), flow.height());
    };
    SupportLayer &below = *object.add_support_layer(0, 0, .2, .2);
    SupportLayer &roof  = *object.add_support_layer(1, 1, .2, .4);
    Points        line{at(7., 7.), at(7., 1.), at(8., -.5), at(10., -.5), at(11., 1.), at(11., 7.)};
    if (c == Bridging) {
        line = {at(7., -6.), at(7., .8), at(11., .8), at(11., -6.)};
        print_line(below, {line[0], line[1]});
        print_line(below, {line[2], line[3]});
    } else
        print_line(below, {line[0], line[1]});
    print_line(roof, line);
    roof.support_islands = union_ex(Polygons{Polygon({at(4., -9.), at(14., -9.), at(14., 9.), at(4., 9.)})});
    std::vector<coordf_t> floating;
    bool                  read_model = false;
    remove_floating_support_crumbs(object, scale_(1.) * scale_(.4), &floating, &read_model);
    CHECK(floating.size() == size_t(c == OnPlateOnly));
    CHECK(read_model == (c == ToModel));
    const Polylines axes = OrganicSparseRoof::axes(roof);
    REQUIRE(axes.size() == 1);
    CHECK((axes.front().points == line) == (c != ToModel));
    if (c == ToModel)
        CHECK(get_extents(axes).min.y() > at(0., .5).y());
}

TEST_CASE("Organic lines of a roof bridge as far as they lie apart", "[TreeSupport][Organic][Interface][Regression]")
{
    // A line 4 mm long from one interface line to the next, set 4 mm apart or closer: a longer bridge than the base
    // makes, it hangs where the lines are set closer, and as a line of the base.
    const bool sparse    = GENERATE(false, true);
    const bool interface = GENERATE(false, true);
    CAPTURE(sparse, interface);
    OrganicSparseRoof roof(sparse ? 4. : .5);
    const auto        at = [](double x, double y) { return Point::new_scale(20. + x, 20. + y); };
    roof.layer(0, {{at(0., 0.), at(0., 6.)}, {at(4., 0.), at(4., 6.)}}, erSupportMaterialInterface);
    roof.layer(1, {{at(0., 3.), at(4., 3.)}}, interface ? erSupportMaterialInterface : erSupportMaterial);
    CHECK(floating_support_islands(*roof.object, 0.).empty() == (sparse && interface));
}

TEST_CASE("Organic interfaces on the model bridge no farther than the base where they may be bottom ones", "[TreeSupport][Organic][Interface][Regression]")
{
    // A line 9 mm long over the tops of two blocks 3 mm apart, farther than the base bridges and nearer than the lines
    // of the roofs lie apart. Without bottom interfaces it is one of a roof; else it may be one of a bottom interface,
    // over which no model lies that bridges as far.
    const int bottom_layers = GENERATE(0, 1);
    CAPTURE(bottom_layers);
    DynamicPrintConfig settings = OrganicSparseRoof::config(4.);
    settings.set_deserialize_strict({{"support_interface_bottom_layers", bottom_layers},
        {"support_bottom_interface_spacing", 0.}, {"support_bottom_z_distance", 0.}});
    TriangleMesh blocks = make_cube(4., 8., .2), beside = make_cube(4., 8., .2);
    beside.translate(7.f, 0.f, 0.f);
    blocks.merge(beside);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{blocks}, print, model, settings, nullptr, false);
    print.set_status_silent();
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(.4f, .2f, .4f);
    const auto at = [&object](double x, double y) { return Point(Point::new_scale(x, y) - object.center_offset()); };
    extrusion_entities_append_paths(object.add_support_layer(0, 0, .2, .4)->support_fills.entities,
        Polylines{Polyline(at(1., 4.), at(10., 4.))}, erSupportMaterialInterface, flow.mm3_per_mm(), flow.width(),
        flow.height());
    CHECK(floating_support_islands(object, 0.).size() == size_t(bottom_layers));
}

TEST_CASE("Organic support of a copy sharing the layers of its object warns as that of the object", "[TreeSupport][Organic][Material][Regression]")
{
    // A ledge on a post, and a copy sharing the mesh, so that it takes over the layers of the object and generates no
    // support of its own. The ledge is supported from the bed, and the first layer prints nothing, so that support
    // stands on nothing from the second layer up, whatever the trees.
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.apply(organic_tdd::config("default"));
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", .1}, {"support_top_z_distance", .1},
        {"support_interface_bottom_layers", 2}, {"support_bottom_interface_spacing", 0.}, {"support_line_width", .7},
        {"tree_support_tip_diameter", .7}, {"tree_support_branch_diameter_organic", 1.4},
        {"tree_support_branch_diameter_angle", 0}, {"set_other_flow_ratios", 1}, {"first_layer_flow_ratio", 0.},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}, {"use_relative_e_distances", 1},
        {"layer_change_gcode", "G92 E0\n"}});
    TriangleMesh mesh = make_cube(1., 1., 4.);
    mesh.translate(-20.5, -.5, 0.);
    TriangleMesh ledge = make_cube(3., 1., .5);
    ledge.translate(-20.5, -.5, 3.5);
    mesh.merge(ledge);
    Model model;
    ModelObject *source = model.add_object();
    source->name = "object";
    source->add_volume(mesh);
    source->config.set_key_value("extruder", new ConfigOptionInt(1));
    source->add_instance()->set_offset(Vec3d(0., -10., 0.));
    ModelObject *copy = model.add_object(*source);
    copy->name = "copy";
    copy->instances.front()->set_offset(Vec3d(0., 10., 0.));
    Print print;
    print.apply(model, settings);
    print.set_status_silent();
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    REQUIRE(print.objects().size() == 2);
    REQUIRE(print.get_object(1)->layers().front()->object() == print.get_object(0));
    // The heights the warning of an object lists.
    const auto heights = [&print](size_t idx) {
        for (const PrintBase::SlicingStatus &status : organic_support_warning_statuses(print))
            if (status.warning_object_id == print.get_object(idx)->id()) {
                const size_t from = status.text.find("Z (mm): ");
                REQUIRE(from != std::string::npos);
                return status.text.substr(from + 8, status.text.find(". ", from + 8) - from - 8);
            }
        return std::string();
    };
    REQUIRE_FALSE(heights(0).empty());
    CHECK(heights(1) == heights(0));
    // Slicing again, with nothing changed, the copy takes over the layers again, and the warning with them.
    print.process();
    CHECK(heights(1) == heights(0));
}

TEST_CASE("Organic support of a copy sharing the layers of its object keeps the warning found for it",
    "[TreeSupport][Organic][Material][Regression]")
{
    // Two cubes, one a copy sharing the mesh and so the layers of the other. The check by the tool plan may find a
    // place over nothing for one of them only, as their tops may print with different filaments.
    const size_t warned = GENERATE(size_t(0), size_t(1));
    CAPTURE(warned);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_top_z_distance", .1}, {"print_sequence", "by layer"},
        {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"printable_area", "-100x-100,100x-100,100x100,-100x100"}, {"use_relative_e_distances", 1},
        {"layer_change_gcode", "G92 E0\n"}});
    Model model;
    ModelObject *source = model.add_object();
    source->name = "object";
    source->add_volume(make_cube(10., 10., 1.));
    source->config.set_key_value("extruder", new ConfigOptionInt(1));
    source->add_instance()->set_offset(Vec3d(0., 25., 0.));
    ModelObject *copy = model.add_object(*source);
    copy->name = "copy";
    copy->instances.front()->set_offset(Vec3d(0., -25., 0.));
    Print print;
    print.apply(model, settings);
    print.set_status_silent();
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    REQUIRE(print.get_object(1)->get_shared_object() == print.get_object(0));
    for (const size_t i : {size_t(0), size_t(1)})
        organic_update_support_warning(*print.get_object(i), std::vector<coordf_t>(size_t(i == warned), 1.2));
    const auto warns = [&print](size_t idx) {
        const auto statuses = organic_support_warning_statuses(print);
        return std::any_of(statuses.begin(), statuses.end(),
            [&](const PrintBase::SlicingStatus &status) { return status.warning_object_id == print.get_object(idx)->id(); });
    };
    REQUIRE(warns(0) == (warned == 0));
    REQUIRE(warns(1) == (warned == 1));
    // Slicing again, with nothing changed, each keeps its own warning.
    print.process();
    CHECK(warns(0) == (warned == 0));
    CHECK(warns(1) == (warned == 1));
    // Once the support of the object is generated again, which finds nothing, the copy takes the warning of the object
    // rather than keep its own from before.
    settings.set_deserialize_strict({{"support_top_z_distance", .2}});
    print.apply(model, settings);
    print.process();
    REQUIRE(print.get_object(1)->get_shared_object() == print.get_object(0));
    CHECK_FALSE(warns(0));
    CHECK_FALSE(warns(1));
}

TEST_CASE("A sliver of Organic support is no island, a short bead is", "[TreeSupport][Organic][Material][Regression]")
{
    // Far narrower and shorter than a support line, the first is no bead but a piece the union of the beads leaves apart.
    const bool sliver = GENERATE(false, true);
    CAPTURE(sliver);
    auto settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_on_build_plate_only", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    const Flow flow(sliver ? .04f : .22f, .02f, .2f);
    extrusion_entities_append_paths(object.add_support_layer(0, 0, .2, .4)->support_fills.entities,
        Polylines{Polyline({Point::new_scale(10., 10.), Point::new_scale(sliver ? 10.04 : 11., 10.)})}, erSupportMaterial,
        flow.mm3_per_mm(), flow.width(), flow.height());
    CHECK(floating_support_islands(object, organic_sliver_area(object)).empty() == sliver);
}

TEST_CASE("Organic support is generated again when another object changes the extruder of the tops", "[TreeSupport][Organic][Material][Regression]")
{
    // The tool changes of a plate override the extruder of the only object extruder there is, which removing or adding
    // an object of another extruder changes. Trees on the build plate only stand on no top, whichever extruder prints
    // it, and tops both extruders print hold the trees the same.
    const bool adding = GENERATE(false, true);
    const bool plate_only = GENERATE(false, true);
    const std::string ratios = GENERATE("1,0", "1,1");
    CAPTURE(adding, plate_only, ratios);
    auto settings = multifilament_config(2, {{"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"line_width", .22}, {"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", plate_only}, {"print_extruder_id", "1,2"},
        {"print_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"top_solid_infill_flow_ratio", ratios}});
    size_flush_to_nozzles(settings);
    Model model;
    Print print;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{}, {{"extruder", 2}}};
    std::vector<TriangleMesh> meshes{make_cube(8., 8., 1.)};
    if (!adding)
        meshes.push_back(make_cube(8., 8., 1.));
    init_print(std::move(meshes), print, model, settings, &overrides, true);
    auto &codes = model.plates_custom_gcodes[model.curr_plate_index];
    codes.mode = CustomGCode::MultiAsSingle;
    codes.gcodes = {{.5, CustomGCode::ToolChange, 2, {}, {}}};
    print.apply(model, settings);
    REQUIRE(print.has_custom_tool_overrides() == adding);
    print.process();
    REQUIRE(print.get_object(0)->is_step_done(posSupportMaterial));
    if (adding)
        model.add_object(*model.objects.front())->config.set_key_value("extruder", new ConfigOptionInt(2));
    else
        model.delete_object(size_t(1));
    print.apply(model, settings);
    REQUIRE(print.has_custom_tool_overrides() != adding);
    const bool regenerated = !plate_only && ratios == "1,0";
    CHECK(print.get_object(0)->is_step_done(posSupportMaterial) == !regenerated);
}

namespace {
// Trees under a plate 2.7 mm up stand on the 1 mm top of a pedestal. With a top_solid_infill_flow_ratio of "0,1" only
// the second nozzle delivers material there, so whether the trees stand on it depends on the nozzle the final plan gives
// the top.
DynamicPrintConfig nozzle_footing_config(std::initializer_list<ConfigBase::SetDeserializeItem> extra)
{
    auto settings = multifilament_config(3, {{"nozzle_diameter", "0.2,0.2"}, {"filament_map_mode", "Manual"},
        {"filament_map", "1,2,1"}, {"print_extruder_id", "1,2"},
        {"print_extruder_variant", "Direct Drive Standard;Direct Drive Standard"}, {"filament_mixed_components", ";;1,2"},
        {"use_relative_e_distances", 1}, {"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"line_width", .22}, {"outer_wall_line_width", .22}, {"inner_wall_line_width", .22},
        {"initial_layer_line_width", .22}, {"support_line_width", .22},
        {"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", .1}, {"support_top_z_distance", .1},
        {"support_interface_bottom_layers", 2}, {"support_bottom_interface_spacing", 0.},
        {"top_shell_layers", 2}, {"top_shell_thickness", 0.}, {"bottom_shell_layers", 2},
        {"bottom_shell_thickness", 0.}, {"sparse_infill_density", 0}, {"tree_support_tip_diameter", .4},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_branch_diameter_angle", 0},
        {"top_solid_infill_flow_ratio", "0,1"}, {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    settings.set_deserialize_strict(extra);
    size_flush_to_nozzles(settings);
    return settings;
}

// Only the trees between the plate and the top of the pedestal matter, so all of it is small. The posts keep the layers
// between the two from being empty.
TriangleMesh nozzle_footing_mesh(double width = 10., double depth = 10.)
{
    TriangleMesh mesh = make_cube(width, depth, 1.);
    mesh.translate(float(-width / 2.), float(-depth / 2.), 0.f);
    TriangleMesh plate = make_cube(2., 2., .5);
    plate.translate(-1.f, -1.f, 2.7f);
    mesh.merge(plate);
    for (float x : {-20.5f, 19.5f}) {
        TriangleMesh post = make_cube(1., 1., 2.7);
        post.translate(x, -.5f, 0.f);
        mesh.merge(post);
    }
    return mesh;
}

// With tool changes the second filament prints the top at 1 mm, in the By layer sequence only.
void init_nozzle_footing_print(Print &print, Model &model, const DynamicPrintConfig &settings, bool tool_changes)
{
    init_print(std::vector<TriangleMesh>{nozzle_footing_mesh()}, print, model, settings, nullptr, false);
    if (tool_changes) {
        auto &codes = model.plates_custom_gcodes[model.curr_plate_index];
        codes.mode = CustomGCode::MultiAsSingle;
        codes.gcodes = {{.99, CustomGCode::ToolChange, 2, {}, {}}, {1.01, CustomGCode::ToolChange, 1, {}, {}}};
    }
}

// Whether the Organic support of the object warns of parts printed with nothing under them.
bool organic_warns(const PrintObject &object)
{
    const auto warnings = object.step_state_with_warnings(posSupportMaterial).warnings;
    return std::any_of(warnings.begin(), warnings.end(), [](const PrintStateBase::Warning &warning) {
        return warning.current && warning.message_id == PrintStateBase::SlicingOrganicSupportWarning;
    });
}

// Whether the G-code of the print extrudes the top of the pedestal, at 1 mm.
bool prints_pedestal_top(Print &print, const DynamicPrintConfig &settings)
{
    GCodeReader reader;
    reader.apply_config(settings);
    bool top = false, printed = false;
    reader.parse_buffer(gcode(print), [&](GCodeReader &state, const GCodeReader::GCodeLine &line) {
        if (line.comment().find("TYPE:") == 0)
            top = line.comment().find("Top surface") != std::string_view::npos;
        if (top && std::abs(line.new_Z(state) - 1.) < EPSILON && line.dist_XY(state) > EPSILON && line.extruding(state))
            printed = true;
    });
    return printed;
}

// Whether the G-code extrudes the top of each of two copies of the pedestal set apart along Y, the lower one first.
std::pair<bool, bool> prints_pedestal_tops(Print &print, const DynamicPrintConfig &settings)
{
    GCodeReader reader;
    reader.apply_config(settings);
    bool top = false;
    std::vector<std::pair<double, bool>> moves;
    reader.parse_buffer(gcode(print), [&](GCodeReader &state, const GCodeReader::GCodeLine &line) {
        if (line.comment().find("TYPE:") == 0)
            top = line.comment().find("Top surface") != std::string_view::npos;
        if (top && std::abs(line.new_Z(state) - 1.) < EPSILON && line.dist_XY(state) > EPSILON)
            moves.emplace_back(line.new_Y(state), line.extruding(state));
    });
    std::pair<bool, bool> printed{false, false};
    if (moves.size() < 2)
        return printed;
    // The copies are alike, so the median Y of the moves lies between their tops.
    std::sort(moves.begin(), moves.end());
    const double middle = .5 * (moves[moves.size() / 2 - 1].first + moves[moves.size() / 2].first);
    for (const auto &[y, extruding] : moves)
        (y < middle ? printed.first : printed.second) |= extruding;
    return printed;
}
} // namespace

// Two plates on columns beside each other, whose supports widen on the bed into flanges that overlap.
static std::vector<TriangleMesh> plates_with_flanges()
{
    TriangleMesh plate = make_cube(16., 16., 1.);
    TriangleMesh column = make_cube(4., 4., 4.);
    plate.translate(80.f, 90.f, 3.f);
    column.translate(86.f, 96.f, 0.f);
    plate.merge(column);
    TriangleMesh beside = plate;
    beside.translate(18.f, 0.f, 0.f);
    return { plate, beside };
}

static DynamicPrintConfig flange_settings(const char *density)
{
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_base_pattern", "rectilinear"}, {"support_threshold_angle", 30},
        {"layer_height", .2}, {"initial_layer_print_height", .2}, {"initial_layer_line_width", .5}, {"raft_layers", 0},
        {"raft_first_layer_expansion", 3.}, {"raft_first_layer_density", density}, {"brim_type", "no_brim"},
        {"skirt_loops", 0}, {"gcode_label_objects", 1}, {"enable_arc_fitting", 0}, {"layer_change_gcode", "G92 E0\n"}});
    return settings;
}

TEST_CASE("Organic supports of neighbouring instances print no place of the bed twice", "[TreeSupport][Organic][Regression]")
{
    // Two objects or two copies of one, printed by layers or one after the other, with a dense first layer or one of
    // lines far apart. The first of two dense ones on one layer prints both.
    struct Case { const char *sequence; const char *density; bool copies; };
    const Case c = GENERATE(Case{ "by layer", "90%", false }, Case{ "by layer", "90%", true },
        Case{ "by layer", "30%", false }, Case{ "by object", "90%", false }, Case{ "by object", "90%", true });
    CAPTURE(c.sequence, c.density, c.copies);
    DynamicPrintConfig settings = flange_settings(c.density);
    settings.set_deserialize_strict({{"print_sequence", c.sequence}});
    std::vector<TriangleMesh> plates = plates_with_flanges();
    if (c.copies)
        plates.pop_back();
    Model model;
    Print print;
    init_print(std::move(plates), print, model, settings, nullptr, false);
    if (c.copies) {
        ModelInstance &copy = *model.objects.front()->add_instance(*model.objects.front()->instances.front());
        copy.set_offset(copy.get_offset() + Vec3d(18., 0., 0.));
        print.apply(model, settings);
    }
    print.set_status_silent();
    print.process();
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    // What the support of each instance would cover by itself.
    std::vector<Polygons> alone;
    for (const PrintObject *object : print.objects())
        for (const PrintInstance &instance : object->instances()) {
            Polygons covered = object->support_layers().front()->support_fills.polygons_covered_by_spacing();
            for (Polygon &polygon : covered)
                polygon.translate(instance.shift);
            alone.push_back(union_(covered));
        }
    REQUIRE(alone.size() == 2);
    REQUIRE(mm2(intersection(alone[0], alone[1])) > 5.);
    // What each instance prints.
    std::map<std::string, Polygons> printed;
    std::string label;
    bool        support = false;
    GCodeReader reader;
    reader.apply_config(settings);
    reader.parse_buffer(gcode(print), [&](GCodeReader &state, const GCodeReader::GCodeLine &line) {
        const std::string raw = line.raw();
        if (raw.rfind("; printing object", 0) == 0)
            label = raw;
        else if (line.comment().find("TYPE:") == 0)
            support = line.comment().find("Support") != std::string_view::npos;
        else if (support && line.new_Z(state) < .2 + EPSILON && line.extruding(state) && line.dist_XY(state) > EPSILON)
            append(printed[label], offset(Polyline(Point::new_scale(state.x(), state.y()),
                Point::new_scale(line.new_X(state), line.new_Y(state))), scaled<float>(.22), jtMiter, 3., etOpenButt));
    });
    const bool dense  = std::string_view(c.density) == "90%";
    const bool as_one = dense && std::string_view(c.sequence) == "by layer";
    REQUIRE(printed.size() == (as_one ? 1 : 2));
    const Polygons first = union_(printed.begin()->second);
    const Polygons second = as_one ? Polygons() : union_(printed.rbegin()->second);
    const Polygons both = union_(first, second), expected = union_(alone[0], alone[1]);
    CAPTURE(mm2(first), mm2(second), mm2(expected));
    CHECK(mm2(intersection(first, second)) < .2);
    const auto missing = [&mm2](const Polygons &whole, const Polygons &part, double width) {
        return mm2(opening(diff(whole, part), scaled<float>(.5 * width)));
    };
    // One of the two flanges is whole.
    const auto [whole, cut] = std::minmax({missing(alone[0], first, .3), missing(alone[1], second, .3)});
    CHECK(whole < .2);
    CHECK(cut > 5.);
    // No gap is left between them that a line would fit into, but for the lines the other one would print between those
    // of a sparse one.
    if (dense)
        CHECK(missing(expected, both, .5) < .01);
}

TEST_CASE("Organic solid flanges of neighbouring instances that overlap print as one", "[TreeSupport][Organic][Interface][Regression]")
{
    // Two supports of one layer whose flanges overlap print one outline round both and one fill in it, all with the
    // first of them, but round an interface or a line of a base interface one of them prints on the bed. Printed of
    // another filament, the second one keeps the rest of its flange, and each prints what it stands on itself.
    enum class Second { Same, Interface, BaseInterface, BaseInterfaceOfFirst };
    const bool other_filament = GENERATE(false, true);
    CAPTURE(other_filament);
    DynamicPrintConfig settings = flange_settings("90%");
    settings.set_deserialize_strict({{"support_filament", 1}, {"support_interface_filament", 1}, {"support_angle", 0.},
        {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    Model model;
    Print print;
    init_print(plates_with_flanges(), print, model, settings, nullptr, false);
    if (other_filament) {
        model.objects.back()->config.set_key_value("support_filament", new ConfigOptionInt(2));
        print.apply(model, settings);
    }
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 2);
    std::vector<const PrintInstance*>       ordering;
    std::vector<ExtrusionEntityCollection*> fills;
    std::vector<Polygons>                   alone;
    const auto covered_by = [](const ExtrusionEntityCollection &entities, const Point &shift) {
        Polygons covered = entities.polygons_covered_by_spacing();
        for (Polygon &polygon : covered)
            polygon.translate(shift);
        return union_(covered);
    };
    for (PrintObject *object : print.objects()) {
        ordering.push_back(&object->instances().front());
        fills.push_back(&object->support_layers().front()->support_fills);
        alone.push_back(covered_by(*fills.back(), ordering.back()->shift));
    }
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    const Polygons shared = intersection(alone[0], alone[1]);
    REQUIRE(mm2(shared) > 5.);
    if (other_filament) {
        const OrganicJoinedFlanges joined = organic_join_flanges(ordering, false);
        REQUIRE(joined.count({ fills[1], ordering[1] }) == 1);
        REQUIRE(joined.count({ fills[0], ordering[0] }) == 1);
        std::vector<Polygons> feet, prints;
        for (size_t i = 0; i < 2; ++ i) {
            feet.push_back(closing(covered_by(print.objects()[i]->support_layers()[1]->support_fills,
                ordering[i]->shift), scaled<float>(.3)));
            prints.push_back(covered_by(joined.at({ fills[i], ordering[i] }), ordering[i]->shift));
        }
        for (size_t i = 0; i < 2; ++ i) {
            CAPTURE(i);
            REQUIRE(mm2(intersection(feet[i], alone[1 - i])) > 1.);
            CHECK(mm2(intersection(feet[i], prints[1 - i])) < .3);
            CHECK(mm2(opening(diff(feet[i], closing(prints[i], scaled<float>(.3))), scaled<float>(.25))) < .01);
        }
        CHECK(mm2(intersection(prints[0], prints[1])) < .3);
        CHECK(mm2(diff(prints[1], alone[0])) > 5.);
        return;
    }
    // One slice for all the cases: what a case adds to its first layer is taken away again after it.
    for (const Second second :
         { Second::Same, Second::Interface, Second::BaseInterface, Second::BaseInterfaceOfFirst }) {
        CAPTURE(int(second));
        const std::vector<size_t> printed_before{ fills[0]->entities.size(), fills[1]->entities.size() };
        const ScopeGuard restore([&] {
            for (size_t i = 0; i < 2; ++ i)
                while (fills[i]->entities.size() > printed_before[i])
                    fills[i]->remove(fills[i]->entities.size() - 1);
        });
        Polygons interface;
        if (second == Second::Interface) {
            const Point              middle = get_extents(shared).center() - ordering[1]->shift;
            ExtrusionEntityCollection patch;
            patch.append(ExtrusionPath(Polyline3(Polyline(middle, middle + Point::new_scale(0., 2.))),
                ExtrusionPath(erSupportMaterialInterface, .1, .5f, .2f)));
            interface = covered_by(patch, ordering[1]->shift);
            fills[1]->append(patch.entities);
        }
        Polyline     line;
        const size_t by = second == Second::BaseInterfaceOfFirst ? 0 : 1;
        if (second == Second::BaseInterface || second == Second::BaseInterfaceOfFirst) {
            const Point from = get_extents(shared).center() - ordering[by]->shift;
            line = Polyline(from, from + Point::new_scale(0., 40.));
            ExtrusionEntityCollection patch;
            patch.append(ExtrusionPath(Polyline3(line), ExtrusionPath(erSupportMaterial, .1, .5f, .2f)));
            interface = covered_by(patch, ordering[by]->shift);
            fills[by]->append(patch.entities);
        }
        const OrganicJoinedFlanges joined = organic_join_flanges(ordering, false);
        CHECK(joined.count({ fills[0], ordering[0] }) == 1);
        CHECK(joined.count({ fills[1], ordering[1] }) == 1);
        if (joined.size() != 2)
            continue;
        const ExtrusionEntityCollection &rest = joined.at({ fills[1], ordering[1] });
        // The second one prints nothing but its interface.
        CHECK(rest.entities.size() == size_t(second == Second::Interface || second == Second::BaseInterface));
        ExtrusionEntityCollection one = joined.at({ fills[0], ordering[0] });
        if (! line.empty()) {
            // The line is the last of what its owner prints, and stays but for what it ends off the outline by.
            const Polyline left = (by == 0 ? one : rest).entities.back()->as_polyline();
            CHECK(diff_pl(Polylines{left}, offset(line, scaled<float>(.05))).empty());
            CHECK(left.length() > line.length() - scaled<double>(.25));
            if (by == 0) {
                delete one.entities.back();
                one.entities.pop_back();
            }
        }
        const Polygons                   printed = covered_by(one, ordering[0]->shift);
        const Polygons                   both    = union_(alone[0], alone[1]);
        CHECK(mm2(opening(diff(both, union_(printed, interface)), scaled<float>(.25))) < .01);
        // It fills the pores each of them would leave between its lines and its outline, and goes no farther out.
        Polygons whole = closing(alone[0], scaled<float>(.3));
        append(whole, closing(alone[1], scaled<float>(.3)));
        CHECK(mm2(diff(printed, offset(whole, scaled<float>(.05)))) < .1);
        CHECK(mm2(intersection(printed, interface)) < .05);
        // More than two lines off their common outline, and off the interface, there are but the lines of the fill,
        // all of one direction: no outline of either.
        const Polygons inside = diff(offset(closing(both, scaled<float>(.3)), - scaled<float>(1.)),
            offset(interface, scaled<float>(1.)));
        const auto lengths = [&](const Polygons &where) {
            Vec2d along(0., 0.);
            for_each_extrusion_path(one, [&](const ExtrusionPath &path) {
                Polyline axis = path.as_polyline();
                axis.translate(ordering[0]->shift);
                for (const Polyline &part : intersection_pl(Polylines{axis}, where))
                    for (const Line &line : part.lines())
                        along += unscaled(line.vector()).cwiseAbs();
            });
            return along;
        };
        const Vec2d fill = lengths(inside);
        CAPTURE(fill.x(), fill.y());
        CHECK(fill.maxCoeff() > 100.);
        CHECK(fill.minCoeff() < .1);
        // Round the interface, half a millimeter wide, there is an outline as well: lines of both directions.
        if (! interface.empty()) {
            const Vec2d round = lengths(offset(interface, scaled<float>(.4)));
            CAPTURE(round.x(), round.y());
            CHECK(round.minCoeff() > 1.);
        }
    }
}

TEST_CASE("Organic flanges of two filaments leave no gap under the feet of three supports", "[TreeSupport][Organic][Regression]")
{
    // Three supports whose flanges overlap, the third one almost in the place of the second. Either the flanges of the
    // first and the third one print as one, and the second one, of another filament, has a foot where the third one has
    // one. Or both of the others print another filament than the first, each its own flange, as the density differs.
    // The first one leaves out what stands on the others, so one of these prints there.
    const bool other_between = GENERATE(true, false);
    CAPTURE(other_between);
    DynamicPrintConfig settings = flange_settings("90%");
    settings.set_deserialize_strict({{"support_filament", 1}, {"support_interface_filament", 1}, {"support_angle", 0.},
        {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    std::vector<TriangleMesh> plates = plates_with_flanges();
    plates.push_back(plates.back());
    plates.back().translate(0.f, 3.f, 0.f);
    Model model;
    Print print;
    init_print(std::move(plates), print, model, settings, nullptr, false);
    model.objects[1]->config.set_key_value("support_filament", new ConfigOptionInt(2));
    if (! other_between) {
        model.objects[1]->config.set_key_value("raft_first_layer_density", new ConfigOptionPercent(100));
        model.objects[2]->config.set_key_value("support_filament", new ConfigOptionInt(2));
    }
    print.apply(model, settings);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 3);
    std::vector<const PrintInstance*> ordering;
    for (const PrintObject *object : print.objects())
        ordering.push_back(&object->instances().front());
    const OrganicJoinedFlanges joined = organic_join_flanges(ordering, false);
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    // What each one would print alone, what stands on it, and what all of them print.
    std::vector<Polygons> alone, feet;
    Polygons              printed;
    for (size_t i = 0; i < 3; ++ i) {
        const auto  covered_by = [&](const ExtrusionEntityCollection &entities) {
            Polygons covered = entities.polygons_covered_by_spacing();
            for (Polygon &polygon : covered)
                polygon.translate(ordering[i]->shift);
            return closing(covered, scaled<float>(.3));
        };
        const auto &layers = print.objects()[i]->support_layers();
        alone.push_back(covered_by(layers[0]->support_fills));
        feet.push_back(covered_by(layers[1]->support_fills));
        const auto  it = joined.find({ &layers[0]->support_fills, ordering[i] });
        append(printed, it == joined.end() ? alone.back() : covered_by(it->second));
    }
    // Where the first one leaves out a foot, and the second one alone would leave it to the first or to the third.
    REQUIRE(mm2(intersection(alone[0], alone[2])) > 5.);
    REQUIRE(mm2(other_between ? intersection(feet[1], feet[2]) :
        diff(intersection(feet[2], intersection(alone[0], alone[1])), feet[1])) > 1.);
    CHECK(mm2(opening(diff(union_(union_(feet[0], feet[1]), feet[2]), union_(printed)), scaled<float>(.25))) < .01);
}

TEST_CASE("Organic flanges printed as one run their lines as each of them does", "[TreeSupport][Organic][Regression]")
{
    // The lines of the first layer run across the angle of the support, beside a single raft layer as well, but along
    // it in the first of two raft layers.
    const int raft = GENERATE(0, 1, 2);
    CAPTURE(raft);
    DynamicPrintConfig settings = flange_settings("90%");
    settings.set_deserialize_strict({{"raft_layers", raft}, {"support_angle", 90.}, {"support_filament", 1},
        {"support_interface_filament", 1}});
    Model model;
    Print print;
    init_print(plates_with_flanges(), print, model, settings, nullptr, false);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 2);
    std::vector<const PrintInstance*> ordering;
    for (const PrintObject *object : print.objects())
        ordering.push_back(&object->instances().front());
    const ExtrusionEntityCollection &fills = print.objects().front()->support_layers().front()->support_fills;
    // How far the lines of the base run along X and along Y.
    const auto lengths = [](const ExtrusionEntityCollection &entities) {
        Vec2d along(0., 0.);
        for_each_extrusion_path(entities, [&along](const ExtrusionPath &path) {
            if (path.role() == erSupportMaterial)
                for (const Line &line : path.as_polyline().lines())
                    along += unscaled(line.vector()).cwiseAbs();
        });
        return along;
    };
    const OrganicJoinedFlanges joined = organic_join_flanges(ordering, false);
    REQUIRE(joined.count({ &fills, ordering.front() }) == 1);
    const Vec2d alone = lengths(fills), one = lengths(joined.at({ &fills, ordering.front() }));
    CAPTURE(alone.x(), alone.y(), one.x(), one.y());
    // Along one of the two runs little but the outline.
    REQUIRE(alone.maxCoeff() > 2. * alone.minCoeff());
    CHECK(one.maxCoeff() > 2. * one.minCoeff());
    CHECK((one.x() > one.y()) == (alone.x() > alone.y()));
}

TEST_CASE("Organic flanges print as one only where the bed gets the same of both", "[TreeSupport][Organic][Interface][Regression]")
{
    // Two flanges that overlap, their filament left to the layer, which keeps off that of the interface of each: one
    // filament where the interfaces have one, and where the same one is flushed into both. Else, or at another
    // density or another flow, the second one keeps its own. The flow ratios count only where they are switched on.
    enum class Second { Same, OtherInterface, Denser, OtherFlow, OtherFirstLayerFlow, UnusedFlow };
    const Second second = GENERATE(Second::Same, Second::OtherInterface, Second::Denser, Second::OtherFlow,
        Second::OtherFirstLayerFlow, Second::UnusedFlow);
    CAPTURE(int(second));
    DynamicPrintConfig settings = flange_settings("90%");
    settings.set_deserialize_strict({{"support_filament", 0}, {"support_interface_filament", 2},
        {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}, {"set_other_flow_ratios", 0},
        {"support_flow_ratio", 1.}, {"first_layer_flow_ratio", second == Second::OtherFirstLayerFlow ? .5 : 1.}});
    Model model;
    Print print;
    init_print(plates_with_flanges(), print, model, settings, nullptr, false);
    if (second == Second::OtherInterface)
        model.objects.back()->config.set_key_value("support_interface_filament", new ConfigOptionInt(1));
    if (second == Second::Denser)
        model.objects.back()->config.set_key_value("raft_first_layer_density", new ConfigOptionPercent(100));
    if (second == Second::OtherFlow || second == Second::OtherFirstLayerFlow)
        model.objects.back()->config.set_key_value("set_other_flow_ratios", new ConfigOptionBool(true));
    if (second == Second::OtherFlow || second == Second::UnusedFlow)
        model.objects.back()->config.set_key_value("support_flow_ratio", new ConfigOptionFloat(.5));
    print.apply(model, settings);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 2);
    std::vector<const PrintInstance*> ordering;
    for (const PrintObject *object : print.objects())
        ordering.push_back(&object->instances().front());
    const bool about_filament = second == Second::Same || second == Second::OtherInterface;
    const bool own_flange = second == Second::Denser || second == Second::OtherFlow ||
        second == Second::OtherFirstLayerFlow;
    // Nothing flushed into them, then the one filament into both where their interfaces differ, and different ones
    // where they do not.
    for (const bool flush : { false, true }) {
        if (flush && ! about_filament)
            continue;
        CAPTURE(flush);
        const OrganicFlushedFilament flushed = [&](const PrintObject &object, const ExtrusionRole role) {
            if (role != erSupportMaterial || ! flush)
                return -1;
            return second == Second::Same && &object == print.objects().back() ? 1 : 0;
        };
        const OrganicJoinedFlanges joined = organic_join_flanges(ordering, false, flushed);
        const auto joined_with = [&](const size_t i) {
            return joined.count({ &print.objects()[i]->support_layers().front()->support_fills, ordering[i] }) == 1;
        };
        // The second one gives way in any case, and the first one changes where it prints both or leaves out what the
        // second one, of another filament, stands on.
        CHECK(joined_with(1));
        CHECK(joined_with(0) == ! own_flange);
    }
}

TEST_CASE("Supports are searched for flanges to join only where there are two and one is Organic", "[TreeSupport][Organic][Interface]")
{
    // None of the two is Organic, the second one or both. The filament a layer flushes into a support is asked for only
    // for the supports looked at.
    const int organic = GENERATE(0, 1, 2);
    CAPTURE(organic);
    DynamicPrintConfig settings = flange_settings("90%");
    settings.set_deserialize_strict({{"support_type", organic == 2 ? "tree(auto)" : "normal(auto)"},
        {"support_style", organic == 2 ? "organic" : "default"}, {"support_filament", 0}});
    Model model;
    Print print;
    init_print(plates_with_flanges(), print, model, settings, nullptr, false);
    if (organic == 1) {
        ModelConfigObject &config = model.objects.back()->config;
        config.set_key_value("support_type", new ConfigOptionEnum<SupportType>(stTreeAuto));
        config.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(smsTreeOrganic));
    }
    print.apply(model, settings);
    print.set_status_silent();
    print.process();
    std::vector<const PrintInstance*> ordering;
    for (const PrintObject *object : print.objects()) {
        REQUIRE_FALSE(object->support_layers().empty());
        REQUIRE(object->support_layers().front()->print_z < .2 + EPSILON);
        REQUIRE_FALSE(object->support_layers().front()->support_fills.empty());
        ordering.push_back(&object->instances().front());
    }
    REQUIRE(ordering.size() == 2);
    size_t asked = 0;
    const OrganicFlushedFilament flushed = [&asked](const PrintObject &, ExtrusionRole) {
        ++ asked;
        return -1;
    };
    CHECK(organic_join_flanges({ ordering.front() }, false, flushed).empty());
    CHECK(asked == 0);
    CHECK(organic_join_flanges(ordering, false, flushed).empty() == (organic == 0));
    CHECK((asked > 0) == (organic > 0));
}

TEST_CASE("An Organic flange giving way to another support keeps a closed outline", "[TreeSupport][Organic][Interface][Regression]")
{
    // The second of two supports whose flanges overlap is of another filament, or prints when the first one stands
    // already: its outline runs along that, also where a third one beside it prints as one with the first, or after
    // both. So does that of the first one where the second one prints interfaces on the bed or is of another style,
    // which all give way to. The first one changes too where it leaves out what one of another filament stands on.
    enum class Second { OtherFilament, BesideThird, ByObject, Interfaces, OtherStyle };
    const Second second = GENERATE(Second::OtherFilament, Second::BesideThird, Second::ByObject, Second::Interfaces,
        Second::OtherStyle);
    CAPTURE(int(second));
    DynamicPrintConfig settings = flange_settings("90%");
    // The lines of the flange run across the seam.
    settings.set_deserialize_strict({{"support_filament", 1}, {"support_interface_filament", 1}, {"support_angle", 90.},
        {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    std::vector<TriangleMesh> plates = plates_with_flanges();
    const bool third = second == Second::BesideThird || second == Second::ByObject;
    if (third) {
        plates.push_back(plates.back());
        plates.back().translate(18.f, 0.f, 0.f);
    }
    Model model;
    Print print;
    init_print(std::move(plates), print, model, settings, nullptr, false);
    ModelConfigObject &config = model.objects.back()->config;
    if (second == Second::OtherFilament || second == Second::BesideThird)
        config.set_key_value("support_filament", new ConfigOptionInt(2));
    if (second == Second::OtherStyle) {
        config.set_key_value("support_type", new ConfigOptionEnum<SupportType>(stNormalAuto));
        config.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(smsGrid));
    }
    print.apply(model, settings);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == (third ? 3 : 2));
    std::vector<const PrintInstance*>       ordering;
    std::vector<ExtrusionEntityCollection*> fills;
    for (PrintObject *object : print.objects()) {
        ordering.push_back(&object->instances().front());
        fills.push_back(&object->support_layers().front()->support_fills);
    }
    if (second == Second::BesideThird) {
        // The one between the two others goes last.
        std::swap(ordering[1], ordering[2]);
        std::swap(fills[1], fills[2]);
    }
    if (second == Second::Interfaces) {
        const ExtrusionEntityCollection base = fills.back()->flatten();
        ExtrusionEntityCollection       interfaces;
        for (const ExtrusionEntity *entity : base.entities)
            for (const Polyline &line : entity->as_polylines())
                interfaces.append(ExtrusionPath(Polyline3(line),
                    ExtrusionPath(erSupportMaterialInterface, .1, .5f, .2f)));
        *fills.back() = std::move(interfaces);
    }
    const auto covered_by = [](const ExtrusionEntityCollection &entities, const Point &shift) {
        Polygons covered = entities.polygons_covered_by_spacing();
        for (Polygon &polygon : covered)
            polygon.translate(shift);
        return union_(covered);
    };
    const size_t cut = second == Second::Interfaces || second == Second::OtherStyle ? 0 : 1, whole = 1 - cut;
    const Point  shift = ordering[cut]->shift;
    // A foot of its own in the flange, two millimeters off its outline and three off the other one.
    Polyline foot;
    if (second == Second::OtherFilament) {
        const Polygons room = offset(diff(closing(covered_by(*fills[cut], shift), scaled<float>(.3)),
            offset(closing(covered_by(*fills[whole], ordering[whole]->shift), scaled<float>(.3)), scaled<float>(3.))),
            - scaled<float>(2.));
        REQUIRE(! room.empty());
        const Point at = room.front().points.front() - shift;
        foot = Polyline(at, at + Point::new_scale(1., 0.));
        ExtrusionEntityCollection part;
        part.append(ExtrusionPath(Polyline3(foot), ExtrusionPath(erSupportMaterial, .1, .5f, .2f)));
        fills[cut]->append(part);
    }
    const OrganicJoinedFlanges joined = organic_join_flanges(ordering, second == Second::ByObject);
    const auto   other = joined.find({ fills[whole], ordering[whole] });
    CHECK((other != joined.end()) == (second == Second::OtherFilament || second == Second::BesideThird));
    if (second == Second::ByObject) {
        // The third one prints its own flange, as the second one stands already.
        REQUIRE(joined.count({ fills[2], ordering[2] }) == 1);
        CHECK(! joined.at({ fills[2], ordering[2] }).empty());
    }
    REQUIRE(joined.count({ fills[cut], ordering[cut] }) == 1);
    const ExtrusionEntityCollection &rest    = joined.at({ fills[cut], ordering[cut] });
    const Polygons                   alone   = closing(covered_by(*fills[cut], shift), scaled<float>(.3));
    const Polygons                   printed = covered_by(rest, shift);
    const Polygons                   first   = closing(
        covered_by(other == joined.end() ? *fills[whole] : other->second, ordering[whole]->shift), scaled<float>(.3));
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    REQUIRE(mm2(intersection(alone, first)) > 5.);
    CHECK(mm2(intersection(printed, first)) < .3);
    // Nothing else of it is lost.
    CHECK(mm2(opening(diff(alone, union_(first, printed)), scaled<float>(.25))) < .01);
    // Half a line off the first one, a millimeter and more within the second one, runs a bead of the second one.
    const Polygons  within = offset(alone, - scaled<float>(1.));
    const Polylines seam   = intersection_pl(to_polylines(offset(first, scaled<float>(.25))), within);
    const Polygons  along  = intersection(within,
        diff(offset(first, scaled<float>(.33)), offset(first, scaled<float>(.17))));
    double length = 0., beads = 0.;
    for (const Polyline &line : seam)
        length += unscaled(line.length());
    for_each_extrusion_path(rest, [&](const ExtrusionPath &path) {
        Polyline axis = path.as_polyline();
        axis.translate(shift);
        for (const Polyline &line : intersection_pl(Polylines{axis}, along))
            beads += unscaled(line.length());
    });
    CAPTURE(length, beads);
    REQUIRE(length > 5.);
    // Where the seam runs round a foot of the second one, the first one ends a little farther off in the corners beside
    // it.
    CHECK(beads > (second == Second::OtherFilament || second == Second::BesideThird ? .8 : .95) * length);
    // The foot is printed as it was, and nothing over it.
    if (! foot.empty()) {
        size_t   feet = 0;
        Polygons lines;
        for_each_extrusion_path(rest, [&](const ExtrusionPath &path) {
            if (path.as_polyline().points == foot.points)
                ++ feet;
            else
                path.polygons_covered_by_spacing(lines, 0.f);
        });
        CHECK(feet == 1);
        CHECK(intersection_pl(Polylines{foot}, union_(lines)).empty());
    }
}

TEST_CASE("Organic flanges print nothing between the lines of a base interface printed before them", "[TreeSupport][Organic][Interface][Regression]")
{
    // The first of two supports that overlap on the bed prints a base interface there, lines 0.5 mm wide with gaps of
    // 0.6 mm between them. The flange of the second one, of another filament or printed after the first, has no room
    // for an outline in such a gap, whose two sides would print over each other and over the lines. Lines set to no
    // flow take no place: the flange then gives way only to a line of the interface, which does print.
    const bool by_object = GENERATE(false, true);
    const bool prints    = GENERATE(true, false);
    CAPTURE(by_object, prints);
    DynamicPrintConfig settings = flange_settings("90%");
    settings.set_deserialize_strict({{"support_filament", 1}, {"support_interface_filament", 1},
        {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    Model model;
    Print print;
    init_print(plates_with_flanges(), print, model, settings, nullptr, false);
    if (! by_object)
        model.objects.back()->config.set_key_value("support_filament", new ConfigOptionInt(2));
    if (! prints) {
        model.objects.front()->config.set_key_value("set_other_flow_ratios", new ConfigOptionBool(true));
        model.objects.front()->config.set_key_value("support_flow_ratio", new ConfigOptionFloat(0.));
        model.objects.front()->config.set_key_value("support_interface_flow_ratio", new ConfigOptionFloat(1.));
    }
    print.apply(model, settings);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 2);
    std::vector<const PrintInstance*>       ordering;
    std::vector<ExtrusionEntityCollection*> fills;
    for (PrintObject *object : print.objects()) {
        ordering.push_back(&object->instances().front());
        fills.push_back(&object->support_layers().front()->support_fills);
    }
    const auto covered_by = [](const ExtrusionEntityCollection &entities, const Point &shift) {
        Polygons covered = entities.polygons_covered_by_spacing();
        for (Polygon &polygon : covered)
            polygon.translate(shift);
        return union_(covered);
    };
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    ExtrusionEntityCollection lines;
    const BoundingBox         box = get_extents(fills.front()->polygons_covered_by_spacing());
    for (coord_t x = box.min.x(); x <= box.max.x(); x += scaled<coord_t>(1.1))
        lines.append(ExtrusionPath(Polyline3(Polyline(Point(x, box.min.y()), Point(x, box.max.y()))),
            ExtrusionPath(erSupportMaterial, .1, .5f, .2f)));
    ExtrusionEntityCollection interface;
    interface.append(ExtrusionPath(Polyline3(Polyline(Point(box.min.x(), box.center().y()),
        Point(box.max.x(), box.center().y()))), ExtrusionPath(erSupportMaterialInterface, .1, .5f, .2f)));
    const Polygons alone = covered_by(*fills.back(), ordering.back()->shift);
    const Polygons place = closing(covered_by(prints ? lines : interface, ordering.front()->shift), scaled<float>(.35));
    REQUIRE(mm2(intersection(alone, place)) > 1.);
    if (! prints)
        lines.append(interface.entities);
    *fills.front() = std::move(lines);
    const OrganicJoinedFlanges joined = organic_join_flanges(ordering, by_object);
    CHECK(joined.count({ fills.front(), ordering.front() }) == 0);
    REQUIRE(joined.count({ fills.back(), ordering.back() }) == 1);
    const Polygons printed = covered_by(joined.at({ fills.back(), ordering.back() }), ordering.back()->shift);
    CHECK(mm2(intersection(printed, place)) < .3);
    // The rest of its flange it prints.
    CHECK(mm2(opening(diff(alone, union_(place, printed)), scaled<float>(.25))) < .01);
}

TEST_CASE("Organic sparse flanges print no line between those of an interface beside them", "[TreeSupport][Organic][Interface][Regression]")
{
    // The second of two supports that overlap on the bed prints an interface there, a line 0.55 mm to each side of
    // every line of the sparse flange of the first one: those would run in gaps of 0.6 mm between lines 0.5 mm wide.
    DynamicPrintConfig settings = flange_settings("30%");
    settings.set_deserialize_strict({{"support_filament", 1}, {"support_interface_filament", 1},
        {"support_angle", 0.}});
    Model model;
    Print print;
    init_print(plates_with_flanges(), print, model, settings, nullptr, false);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 2);
    std::vector<const PrintInstance*>       ordering;
    std::vector<ExtrusionEntityCollection*> fills;
    for (PrintObject *object : print.objects()) {
        ordering.push_back(&object->instances().front());
        fills.push_back(&object->support_layers().front()->support_fills);
    }
    const auto covered_by = [](const ExtrusionEntityCollection &entities, const Point &shift) {
        Polygons covered = entities.polygons_covered_by_spacing();
        for (Polygon &polygon : covered)
            polygon.translate(shift);
        return union_(covered);
    };
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    ExtrusionEntityCollection lines;
    for_each_extrusion_path(*fills.front(), [&](const ExtrusionPath &path) {
        for (Line line : path.as_polyline().lines())
            if (line.length() > scaled<double>(3.) && std::abs(line.vector().x()) < SCALED_EPSILON) {
                line.translate(ordering.front()->shift - ordering.back()->shift);
                for (const double side : { -.55, .55 }) {
                    const Point beside = Point::new_scale(side, 0.);
                    lines.append(ExtrusionPath(Polyline3(Polyline(line.a + beside, line.b + beside)),
                        ExtrusionPath(erSupportMaterialInterface, .1, .5f, .2f)));
                }
            }
    });
    *fills.back() = std::move(lines);
    const Polygons place = closing(covered_by(*fills.back(), ordering.back()->shift), scaled<float>(.35));
    REQUIRE(mm2(intersection(covered_by(*fills.front(), ordering.front()->shift), place)) > 5.);
    const OrganicJoinedFlanges joined = organic_join_flanges(ordering, false);
    REQUIRE(joined.count({ fills.front(), ordering.front() }) == 1);
    const Polygons printed = covered_by(joined.at({ fills.front(), ordering.front() }), ordering.front()->shift);
    CHECK(mm2(intersection(printed, place)) < .3);
}

TEST_CASE("Organic flanges another filament is purged into are not printed as one with others", "[TreeSupport][Organic][Regression]")
{
    // Two objects of a filament each, the filament of their supports left to the layer, or of the base alone. The
    // change to the second one is purged into the support of the first object, and into both supports where that does
    // not take all of it.
    const bool both      = GENERATE(false, true);
    const int  interface = GENERATE(0, 1);
    CAPTURE(both, interface);
    DynamicPrintConfig settings = flange_settings("90%");
    settings.set_deserialize_strict({{"support_filament", 0}, {"support_interface_filament", interface},
        {"support_interface_not_for_body", 0}, {"flush_into_support", 1}, {"flush_into_infill", 0},
        {"flush_into_objects", 0}, {"flush_multiplier", "1"}, {"filament_diameter", "1.75,1.75"},
        {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 1}, {"wipe_tower_x", "20"},
        {"wipe_tower_y", "20"}, {"wipe_tower_type", "type2"}, {"single_extruder_multi_material", 1},
        {"purge_in_prime_tower", 1}, {"filament_minimal_purge_on_wipe_tower", "15,15"}});
    Model model;
    Print print;
    init_print(plates_with_flanges(), print, model, settings, nullptr, false);
    model.objects.back()->config.set_key_value("extruder", new ConfigOptionInt(2));
    print.apply(model, settings);
    print.set_status_silent();
    print.process();
    REQUIRE(print.has_wipe_tower());
    REQUIRE(print.objects().size() == 2);
    const double flange = print.objects().front()->support_layers().front()->support_fills.total_volume();
    const double purged = (both ? 10. : .5) * flange;
    settings.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({ 0., purged, purged, 0. }));
    print.apply(model, settings);
    // The objects that print support on the first layer.
    std::set<std::string> printing;
    std::string           label;
    bool                  support = false;
    GCodeReader           reader;
    reader.apply_config(settings);
    reader.parse_buffer(gcode(print), [&](GCodeReader &state, const GCodeReader::GCodeLine &line) {
        const std::string raw = line.raw();
        if (raw.rfind("; printing object", 0) == 0)
            label = raw;
        else if (line.comment().find("TYPE:") == 0)
            support = line.comment().find("Support") != std::string_view::npos;
        else if (support && line.new_Z(state) < .2 + EPSILON && line.extruding(state) && line.dist_XY(state) > EPSILON)
            printing.insert(label);
    });
    CHECK(printing.size() == (both ? 1 : 2));
}

TEST_CASE("Organic flanges printed as one keep off a thin wall of the model", "[TreeSupport][Organic][Regression]")
{
    // A wall 0.45 mm thick under the first of two plates, 0.1 mm off the flange on both sides, whose lines lie 0.76 mm
    // apart: closing the gaps between these alone would fill the place of the wall.
    DynamicPrintConfig settings = flange_settings("60%");
    settings.set_deserialize_strict({{"support_object_first_layer_gap", .1}, {"support_object_xy_distance", .1},
        {"elefant_foot_compensation", 0.}});
    std::vector<TriangleMesh> plates = plates_with_flanges();
    TriangleMesh              wall   = make_cube(.45, 6., 3.5);
    wall.translate(93.f, 95.f, 0.f);
    plates.front().merge(wall);
    Model model;
    Print print;
    init_print(std::move(plates), print, model, settings, nullptr, false);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 2);
    std::vector<const PrintInstance*> ordering;
    for (const PrintObject *object : print.objects())
        ordering.push_back(&object->instances().front());
    const PrintObject &object = *print.objects().front();
    const Polygons     model_on_bed = to_polygons(object.layers().front()->lslices);
    const ExtrusionEntityCollection &fills = object.support_layers().front()->support_fills;
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    // The flange lies on both sides of the wall.
    Polygons thin;
    for (const Polygon &part : model_on_bed)
        if (unscaled<double>(get_extents(part).size().x()) < 1.)
            thin.push_back(part);
    REQUIRE(thin.size() == 1);
    for (const double side : { -.6, .6 }) {
        Polygons beside = thin;
        beside.front().translate(Point::new_scale(side, 0.));
        REQUIRE(mm2(intersection(beside, fills.polygons_covered_by_width())) > .5);
    }
    REQUIRE(mm2(intersection(thin, fills.polygons_covered_by_width())) < .01);
    const OrganicJoinedFlanges joined = organic_join_flanges(ordering, false);
    REQUIRE(joined.count({ &fills, ordering.front() }) == 1);
    CHECK(mm2(intersection(thin, joined.at({ &fills, ordering.front() }).polygons_covered_by_width())) < .01);
}

TEST_CASE("Organic flanges give way to interfaces, to supports of other styles and to what is printed before them", "[TreeSupport][Organic][Interface][Regression]")
{
    // The second of two supports whose flanges overlap prints interfaces on the bed, is of another style, or is a
    // flange as the first one, of lines far apart, which are cut one by one. Printed one after the other, the first is
    // on the bed already.
    enum class Second { Interfaces, OtherStyle, Sparse };
    const Second second = GENERATE(Second::Interfaces, Second::OtherStyle, Second::Sparse);
    CAPTURE(int(second));
    const DynamicPrintConfig settings = flange_settings(second == Second::Sparse ? "30%" : "90%");
    Model model;
    Print print;
    init_print(plates_with_flanges(), print, model, settings, nullptr, false);
    if (second == Second::OtherStyle) {
        ModelConfigObject &config = model.objects.back()->config;
        config.set_key_value("support_type", new ConfigOptionEnum<SupportType>(stNormalAuto));
        config.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(smsGrid));
        print.apply(model, settings);
    }
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 2);
    std::vector<const PrintInstance*>       ordering;
    std::vector<ExtrusionEntityCollection*> fills;
    for (PrintObject *object : print.objects()) {
        ordering.push_back(&object->instances().front());
        fills.push_back(&object->support_layers().front()->support_fills);
    }
    if (second == Second::Interfaces) {
        const ExtrusionEntityCollection base = fills.back()->flatten();
        ExtrusionEntityCollection       interfaces;
        for (const ExtrusionEntity *entity : base.entities)
            for (const Polyline &line : entity->as_polylines())
                interfaces.append(ExtrusionPath(Polyline3(line),
                    ExtrusionPath(erSupportMaterialInterface, .1, .5f, .2f)));
        *fills.back() = std::move(interfaces);
    }
    for (const bool by_object : { false, true }) {
        CAPTURE(by_object);
        const OrganicJoinedFlanges joined = organic_join_flanges(ordering, by_object);
        const auto is_cut = [&](size_t i) { return joined.count({ fills[i], ordering[i] }) == 1; };
        const auto printed = [&](size_t i) {
            const ExtrusionEntityCollection &entities = is_cut(i) ? joined.at({ fills[i], ordering[i] }) : *fills[i];
            Polygons covered = entities.polygons_covered_by_spacing();
            for (Polygon &polygon : covered)
                polygon.translate(ordering[i]->shift);
            return union_(covered);
        };
        const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
        const double overlap = mm2(intersection(printed(0), printed(1)));
        // Only the Organic ones are cut, and by object never the one printed first.
        CHECK(is_cut(0) == (second != Second::Sparse && ! by_object));
        CHECK(is_cut(1) == (second == Second::Sparse || (second == Second::Interfaces && by_object)));
        if (second == Second::OtherStyle && by_object)
            CHECK(overlap > 5.);
        else
            CHECK(overlap < .2);
        // The lines of a sparse flange do not print between those of the one it gives way to.
        if (second == Second::Sparse)
            CHECK(mm2(intersection(printed(1), closing(printed(0), scaled<float>(.6)))) < .3);
    }
}

TEST_CASE("Another nozzle for the tops regenerates Organic support only where one nozzle prints them and another does not", "[TreeSupport][Organic][Material][Regression]")
{
    // The trees stand on the top of the pedestal where its nozzle delivers material there, however much: where each
    // nozzle does, or none, another nozzle leaves the support as it is. Kept or generated again, it warns as a fresh
    // one.
    const std::string ratios = GENERATE("1,1", "0.9,1.1", "0,0", "1,0", "0,1");
    const bool tool_changes = GENERATE(false, true);
    CAPTURE(ratios, tool_changes);
    auto settings = nozzle_footing_config({{"filament_is_mixed", "0,0,0"}, {"top_surface_filament_id", 1},
        {"top_solid_infill_flow_ratio", ratios}});
    Model model;
    Print print;
    init_nozzle_footing_print(print, model, settings, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    REQUIRE(print.get_object(0)->is_step_done(posSupportMaterial));
    if (tool_changes) {
        auto &codes = model.plates_custom_gcodes[model.curr_plate_index];
        codes.mode = CustomGCode::MultiAsSingle;
        codes.gcodes = {{.99, CustomGCode::ToolChange, 2, {}, {}}, {1.01, CustomGCode::ToolChange, 1, {}, {}}};
    } else
        settings.set_deserialize_strict({{"filament_map", "2,1,2"}});
    print.apply(model, settings);
    const bool nozzle_decides = ratios == "1,0" || ratios == "0,1";
    CHECK(print.get_object(0)->is_step_done(posSupportMaterial) == !nozzle_decides);
    print.process();
    const bool printed = prints_pedestal_top(print, settings);
    // The second nozzle prints the top now.
    CHECK(printed == (ratios.back() != '0'));
    CHECK(organic_warns(*print.get_object(0)) == !printed);
}

TEST_CASE("Organic warnings follow the material selected by the final layer plan", "[TreeSupport][Organic][Material][Regression]")
{
    // The shares and the sublayers are those of the mixed filament, which the tool changes of the last row do without.
    const auto [shares, sublayers, custom_override] = GENERATE(table<std::string, bool, bool>({
        {";;0.25,0.75", false, false}, {";;0.25,0.75", true, false}, {";;0.5,0.5", false, false},
        {";;0.5,0.5", true, false}, {";;0.25,0.75", false, true}}));
    const std::string sequence = GENERATE("by layer", "by object");
    CAPTURE(shares, sequence, sublayers, custom_override);
    auto settings = nozzle_footing_config({{"filament_is_mixed", custom_override ? "0,0,0" : "0,0,1"},
        {"filament_mixed_sublayer_ratios", shares}, {"enable_mixed_color_sublayer", sublayers}, {"print_sequence", sequence},
        {"top_surface_filament_id", custom_override ? 1 : 3}});
    Model model;
    Print print;
    init_nozzle_footing_print(print, model, settings, custom_override);
    REQUIRE(print.validate().string.empty());
    size_t printed_cases = 0, empty_cases = 0;
    for (const char *map : {"1,2,1", "2,1,2", "1,2,1"}) {
        CAPTURE(map);
        settings.set_deserialize_strict({{"filament_map", map}});
        print.apply(model, settings);
        print.process();
        const bool warning = !print.get_object(0)->step_state_with_warnings(posSupportMaterial).warnings.empty();
        const bool printed = prints_pedestal_top(print, settings);
        printed_cases += printed;
        empty_cases += !printed;
        CHECK(warning == !printed);
        CHECK(print.get_object(0)->step_state_with_warnings(posSupportMaterial).warnings.empty() == printed);
    }
    CHECK(printed_cases > 0);
    CHECK(empty_cases > 0);
    if (custom_override && sequence == "by layer") {
        for (const auto mode : {CustomGCode::MultiExtruder, CustomGCode::MultiAsSingle}) {
            const auto timestamp = print.get_object(0)->step_state_with_timestamp(posSupportMaterial).timestamp;
            model.plates_custom_gcodes[model.curr_plate_index].mode = mode;
            print.apply(model, settings);
            CHECK_FALSE(print.get_object(0)->is_step_done(posSupportMaterial));
            print.process();
            CHECK(print.get_object(0)->step_state_with_timestamp(posSupportMaterial).timestamp > timestamp);
        }
    }
}

TEST_CASE("The final Organic check counts a top as printed by a filament changed to inside its layer", "[TreeSupport][Organic][Material][Regression]")
{
    // The layer of the top the trees stand on starts with the first filament, whose nozzle delivers nothing there, and
    // changes to the second one, of the other nozzle, before anything of it is printed.
    const std::string ratios = GENERATE("0,1", "0,0");
    CAPTURE(ratios);
    const auto settings = nozzle_footing_config({{"filament_is_mixed", "0,0,0"}, {"top_surface_filament_id", 1},
        {"top_solid_infill_flow_ratio", ratios}});
    Model model;
    Print print;
    init_nozzle_footing_print(print, model, settings, false);
    auto &codes = model.plates_custom_gcodes[model.curr_plate_index];
    codes.mode = CustomGCode::MultiAsSingle;
    codes.gcodes = {{1., CustomGCode::ToolChange, 2, {}, {}, CustomGCode::LayerPosition{0., 0., 0.}}};
    print.apply(model, settings);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    const bool printed = prints_pedestal_top(print, settings);
    REQUIRE(printed == (ratios == "0,1"));
    CHECK(organic_warns(*print.get_object(0)) == !printed);
}

TEST_CASE("The final Organic check reads the support paths as the G-code prints them, once simplified", "[TreeSupport][Organic][Material][Regression]")
{
    // Arc fitting moves a path enough to change what stands on nothing. A slicing that makes only the skirt and brim
    // again finds the paths simplified, so a fresh one checks them simplified too.
    const std::string sequence = GENERATE("by layer", "by object");
    CAPTURE(sequence);
    size_t checked = 0;
    for (const char *map : {"1,2,1", "2,1,2"}) {
        CAPTURE(map);
        auto settings = nozzle_footing_config({{"filament_is_mixed", "0,0,1"}, {"top_surface_filament_id", 3},
            {"print_sequence", sequence}, {"filament_map", map}});
        Model model;
        Print print;
        init_nozzle_footing_print(print, model, settings, false);
        REQUIRE(print.validate().string.empty());
        std::vector<bool> simplified;
        print.set_status_callback([&print, &simplified](const PrintBase::SlicingStatus &status) {
            // Generating the support warns before the wipe tower is made, the final check after it.
            if (status.message_type == PrintStateBase::SlicingOrganicSupportWarning && print.is_step_done(psWipeTower))
                simplified.push_back(print.get_object(0)->is_step_done(posSimplifySupportPath));
        });
        print.process();
        checked += simplified.size();
        for (const bool done : simplified)
            CHECK(done);
    }
    CHECK(checked > 0);
}

TEST_CASE("The final Organic check counts a place two copies printed by object share once", "[TreeSupport][Organic][Material][Regression]")
{
    // By object the check goes over the copies one by one. The same filaments print both, so the support stands on
    // nothing in both of them or in neither.
    size_t warned = 0;
    for (const char *map : {"1,2,1", "2,1,2"}) {
        CAPTURE(map);
        const auto settings = nozzle_footing_config({{"filament_is_mixed", "0,0,1"}, {"top_surface_filament_id", 3},
            {"print_sequence", "by object"}, {"filament_map", map},
            {"printable_area", "-100x-100,100x-100,100x100,-100x100"}});
        const auto places = [&settings](const size_t copies) {
            Model model;
            Print print;
            init_nozzle_footing_print(print, model, settings, false);
            ModelObject &pedestal = *model.objects.front();
            while (pedestal.instances.size() < copies)
                pedestal.add_instance()->set_offset(pedestal.instances.front()->get_offset() + Vec3d(0., 60., 0.));
            print.apply(model, settings);
            INFO(print.validate().string);
            REQUIRE(print.validate().string.empty());
            print.process();
            const PrintObject &object = *print.get_object(0);
            REQUIRE(object.instances().size() == copies);
            return object.organic_support_heights().heights;
        };
        const std::vector<coordf_t> alone = places(1);
        const std::vector<coordf_t> both  = places(2);
        CHECK(both == alone);
        warned += alone.size();
    }
    CHECK(warned > 0);
}

TEST_CASE("Organic warnings follow the filament the prime tower flushes into the object", "[TreeSupport][Organic][Material][Regression]")
{
    // The pedestal, of the first filament, is flushed into, a cube beside it is not. The plan of a layer leaves out the
    // filaments of an object it may flush into, so with the cube printed with the second filament alone, of the second
    // nozzle, that filament prints the pedestal too. With the cube printed with the first filament and with the second
    // and the third, which share the second nozzle and flush it on every layer, the filament that nozzle changes to
    // prints the pedestal instead of its own. Its top at 1 mm prints from the second nozzle either way, and from the
    // first, of its own filament, without flushing. Sliced again with flushing switched, the pedestal finds the warning
    // of a fresh slice: switched off where the nozzle decides the flow of the top, flushing leaves a warning that only
    // the support generated again finds anew. Flushed into, the support stands on the top where any nozzle delivers
    // material there, so flushing switched either way generates it again where its own nozzle delivers none. The
    // support is kept else.
    const bool own_planned = GENERATE(false, true);
    const std::string ratios = GENERATE("1,0", "0,1", "1,1");
    const bool flush = GENERATE(false, true);
    CAPTURE(own_planned, ratios, flush);
    auto settings = nozzle_footing_config({{"filament_is_mixed", "0,0,0"}, {"filament_map", "1,2,2"},
        {"top_surface_filament_id", 1}, {"top_solid_infill_flow_ratio", ratios}, {"flush_into_objects", flush},
        {"flush_volumes_matrix", "0,60,60,60,0,60,60,60,0"}, {"enable_prime_tower", 1}, {"wipe_tower_type", "type1"},
        {"prime_tower_width", 35}, {"wipe_tower_x", 30}, {"wipe_tower_y", 20},
        {"printable_area", "-100x-100,100x-100,100x100,-100x100"}});
    // The plan matters at the top of the pedestal, at 1 mm, so the cube ends just above it, yet prints sparse infill
    // there, between its shells.
    TriangleMesh cube = make_cube(8., 8., 1.5);
    cube.translate(-4.f, -40.f, 0.f);
    const std::string inner = own_planned ? "3" : "2", fill = own_planned ? "1" : "2";
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{},
        {{"flush_into_objects", "0"}, {"enable_support", "0"}, {"sparse_infill_density", "15%"},
         {"outer_wall_filament_id", "2"}, {"inner_wall_filament_id", inner}, {"sparse_infill_filament_id", fill},
         {"internal_solid_filament_id", fill}, {"top_surface_filament_id", fill},
         {"bottom_surface_filament_id", fill}}};
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{nozzle_footing_mesh(), std::move(cube)}, print, model, settings, &overrides,
        false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    const bool regenerated = ratios != "1,1" && (flush || ratios == "0,1");
    for (const bool flushed : {flush, !flush}) {
        CAPTURE(flushed);
        settings.set_deserialize_strict({{"flush_into_objects", flushed}});
        print.apply(model, settings);
        if (flushed != flush)
            CHECK(print.get_object(0)->is_step_done(posSupportMaterial) == !regenerated);
        print.process();
        const bool printed = prints_pedestal_top(print, settings);
        // Only the nozzle that prints the top decides whether it delivers material.
        CHECK(printed == (ratios[flushed ? 2 : 0] == '1'));
        CHECK(organic_warns(*print.get_object(0)) == !printed);
    }
}

TEST_CASE("Organic warnings follow the filament the prime tower flushes into each copy", "[TreeSupport][Organic][Material][Regression]")
{
    // Two copies of the pedestal are flushed into, a cube beside them is not: it prints with the first filament and
    // with the second and the third, which share the second nozzle and flush it on every layer. Each copy is checked
    // with the filament that prints its top, and the support the copies share warns where any of them leaves it on
    // nothing.
    const std::string ratios = GENERATE("1,0", "0,1");
    CAPTURE(ratios);
    auto settings = nozzle_footing_config({{"filament_is_mixed", "0,0,0"}, {"filament_map", "1,2,2"},
        {"top_surface_filament_id", 1}, {"top_solid_infill_flow_ratio", ratios}, {"flush_into_objects", 1},
        {"flush_volumes_matrix", "0,60,60,60,0,60,60,60,0"}, {"flush_multiplier", "0.3"}, {"enable_prime_tower", 1},
        {"wipe_tower_type", "type1"}, {"prime_tower_width", 35}, {"wipe_tower_x", 30}, {"wipe_tower_y", 20},
        {"printable_area", "-100x-100,100x-100,100x100,-100x100"}});
    TriangleMesh cube = make_cube(8., 8., 4.);
    cube.translate(-4.f, -40.f, 0.f);
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{},
        {{"flush_into_objects", "0"}, {"enable_support", "0"}, {"sparse_infill_density", "15%"},
         {"outer_wall_filament_id", "2"}, {"inner_wall_filament_id", "3"}, {"sparse_infill_filament_id", "1"},
         {"internal_solid_filament_id", "1"}, {"top_surface_filament_id", "1"}, {"bottom_surface_filament_id", "1"}}};
    Model model;
    Print print;
    // A change of filaments flushes 60 x 0.3 = 18 mm3. The top of one pedestal as large as this takes all of it, so the
    // top of the other is given its filament another way.
    init_print(std::vector<TriangleMesh>{nozzle_footing_mesh(22., 18.), std::move(cube)}, print, model, settings,
        &overrides, false);
    ModelObject &pedestal = *model.objects.front();
    pedestal.add_instance();
    pedestal.instances[1]->set_offset(pedestal.instances[0]->get_offset() + Vec3d(0., 45., 0.));
    print.apply(model, settings);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    REQUIRE(print.get_object(0)->instances().size() == 2);
    const auto [first_copy, second_copy] = prints_pedestal_tops(print, settings);
    // The second nozzle prints the tops of both copies.
    CHECK(first_copy == (ratios == "0,1"));
    CHECK(second_copy == (ratios == "0,1"));
    const bool both_printed = first_copy && second_copy;
    CHECK(organic_warns(*print.get_object(0)) == !both_printed);
}

TEST_CASE("Organic support flushed into is generated again with flushing switched off only where its warning is checked no more", "[TreeSupport][Organic][Material][Regression]")
{
    // A mixed filament set up, though unused, has the warning checked again once the tool plan is known whether the
    // pedestal is flushed into or not: switching flushing off keeps the support as it was generated.
    const bool mixed = GENERATE(false, true);
    CAPTURE(mixed);
    auto settings = nozzle_footing_config({{"filament_is_mixed", mixed ? "0,0,1" : "0,0,0"},
        {"top_surface_filament_id", 1}, {"top_solid_infill_flow_ratio", "1,0"}, {"flush_into_objects", 1}});
    Model model;
    Print print;
    init_nozzle_footing_print(print, model, settings, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    REQUIRE(print.get_object(0)->is_step_done(posSupportMaterial));
    REQUIRE_FALSE(print.get_object(0)->support_layers().empty());
    settings.set_deserialize_strict({{"flush_into_objects", 0}});
    print.apply(model, settings);
    CHECK(print.get_object(0)->is_step_done(posSupportMaterial) == mixed);
}

TEST_CASE("Organic support sliced again after a change of print sequence is that of a fresh slice", "[TreeSupport][Organic][Material][Regression]")
{
    // The tool changes print the top the trees stand on with the second filament in the By layer sequence only. The support
    // generation and the final check of its warning both read which nozzle prints that top.
    const std::string ratios = GENERATE("0,1", "1,0");
    CAPTURE(ratios);
    struct Result {
        std::vector<std::string> warnings;
        double                   support_length = 0.;
    };
    // Sliced in the one sequence, then again in the other: what each of the slices gives.
    const auto slice = [&](std::initializer_list<std::string> sequences) {
        auto settings = nozzle_footing_config({{"filament_is_mixed", "0,0,0"}, {"top_surface_filament_id", 1},
            {"top_solid_infill_flow_ratio", ratios}});
        Model model;
        Print print;
        init_nozzle_footing_print(print, model, settings, true);
        std::vector<Result> results;
        for (const std::string &sequence : sequences) {
            settings.set_deserialize_strict({{"print_sequence", sequence}});
            print.apply(model, settings);
            print.process();
            const PrintObject &object = *print.get_object(0);
            Result            &result = results.emplace_back();
            for (const PrintStateBase::Warning &warning : object.step_state_with_warnings(posSupportMaterial).warnings)
                result.warnings.push_back(warning.message);
            for (const SupportLayer *layer : object.support_layers())
                for (const ExtrusionEntity *entity : layer->support_fills.flatten().entities)
                    result.support_length += entity->length();
        }
        return results;
    };
    const std::vector<Result> by_layer_first = slice({"by layer", "by object"});
    const std::vector<Result> by_object_first = slice({"by object", "by layer"});
    // The nozzle that prints the top decides whether the trees stand on it.
    REQUIRE(by_layer_first.front().warnings != by_object_first.front().warnings);
    const auto check_again = [](const Result &again, const Result &fresh) {
        CHECK(again.warnings == fresh.warnings);
        CHECK_THAT(again.support_length, Catch::Matchers::WithinRel(fresh.support_length, 1e-9));
    };
    {
        INFO("by layer, then by object");
        check_again(by_layer_first.back(), by_object_first.front());
    }
    {
        INFO("by object, then by layer");
        check_again(by_object_first.back(), by_layer_first.front());
    }
}

TEST_CASE("Organic support is generated again when the custom tool overrides switch only where the nozzle of the tops decides", "[TreeSupport][Organic][Material][Regression]")
{
    // Enforced support layers generate support with the support itself off. The overrides pick the nozzle that prints a
    // top, which decides whether the trees stand on it only where the top flow of one nozzle is zero and of the other
    // not.
    const bool enforced = GENERATE(false, true);
    const std::string ratios = GENERATE("1,1", "1,0");
    CAPTURE(enforced, ratios);
    auto settings = multifilament_config(2, {{"enable_support", enforced ? 0 : 1}, {"enforce_support_layers", enforced ? 5 : 0},
        {"support_type", "tree(auto)"}, {"support_style", "organic"}, {"support_on_build_plate_only", 0},
        {"print_sequence", "by object"}, {"print_extruder_id", "1,2"},
        {"print_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"top_solid_infill_flow_ratio", ratios}});
    size_flush_to_nozzles(settings);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(8., 8., 1.), make_cube(8., 8., 1.)}, print, model, settings, nullptr, true);
    auto &codes = model.plates_custom_gcodes[model.curr_plate_index];
    codes.mode = CustomGCode::MultiAsSingle;
    codes.gcodes = {{.5, CustomGCode::ToolChange, 2, {}, {}}};
    print.apply(model, settings);
    print.process();
    REQUIRE_FALSE(print.has_custom_tool_overrides());
    settings.set_deserialize_strict({{"print_sequence", "by layer"}});
    print.apply(model, settings);
    REQUIRE(print.has_custom_tool_overrides());
    for (const PrintObject *object : print.objects()) {
        CHECK(object->is_step_done(posSupportMaterial) == (ratios == "1,1"));
        // validate() compares them for the wipe tower before anything is processed again.
        CHECK(object->slicing_parameters().valid);
    }
    // Switched off again, they generate the support again where they did when switched on.
    print.process();
    settings.set_deserialize_strict({{"print_sequence", "by object"}});
    print.apply(model, settings);
    REQUIRE_FALSE(print.has_custom_tool_overrides());
    for (const PrintObject *object : print.objects())
        CHECK(object->is_step_done(posSupportMaterial) == (ratios == "1,1"));
}

TEST_CASE("Organic support is generated again when mixed filaments switch off or where the nozzle of the tops decides", "[TreeSupport][Organic][Material][Regression]")
{
    // Mixed filaments call for the final check of the warning. Switched on, they leave the support as it is where each
    // nozzle delivers material on the top the trees stand on, or none does: the check finds the warning anew. Switched
    // off, they leave the warning of the last check, which put the tops a mixed filament prints at the heights of its
    // sublayers, so the support is generated again.
    const bool mixed = GENERATE(false, true);
    const std::string ratios = GENERATE("1,1", "0,0", "1,0");
    CAPTURE(mixed, ratios);
    const auto config = [&ratios](bool with_mixed) {
        return nozzle_footing_config({{"filament_is_mixed", with_mixed ? "0,0,1" : "0,0,0"},
            {"top_surface_filament_id", 1}, {"top_solid_infill_flow_ratio", ratios}});
    };
    auto settings = config(mixed);
    Model model;
    Print print;
    init_nozzle_footing_print(print, model, settings, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    REQUIRE(print.get_object(0)->is_step_done(posSupportMaterial));
    settings = config(!mixed);
    print.apply(model, settings);
    CHECK(print.get_object(0)->is_step_done(posSupportMaterial) == (!mixed && ratios != "1,0"));
    print.process();
    Model fresh_model;
    Print fresh;
    init_nozzle_footing_print(fresh, fresh_model, settings, false);
    fresh.process();
    // The first nozzle prints the top the trees stand on.
    REQUIRE(organic_warns(*fresh.get_object(0)) == (ratios == "0,0"));
    CHECK(organic_warns(*print.get_object(0)) == organic_warns(*fresh.get_object(0)));
}

TEST_CASE("Organic support generated again reads the overhangs of a fresh slice", "[TreeSupport][Organic][Regression]")
{
    // The layers hold the overhangs the support finds, and after it those the nozzle lift finds. Support generated again
    // starts from neither: with the support off and only the first layers enforced it finds none above them.
    const bool enabled = GENERATE(false, true);
    // The tip diameter generates the support again and keeps the walls; the walls generate both again.
    const auto change = GENERATE(table<const char *, const char *, const char *>({
        {"tree_support_tip_diameter", "0.4", "0.5"}, {"wall_loops", "2", "3"}}));
    const char *key = std::get<0>(change);
    CAPTURE(enabled, key);
    struct Result {
        double support_length = 0.;
        double overhang_area  = 0.;
    };
    const auto slice = [&](std::initializer_list<const char *> values) {
        auto settings = nozzle_footing_config({{"filament_is_mixed", "0,0,0"}, {"enable_support", enabled},
            {"enforce_support_layers", enabled ? 0 : 5}});
        Model model;
        Print print;
        init_nozzle_footing_print(print, model, settings, false);
        for (const char *value : values) {
            settings.set_deserialize_strict({{key, value}});
            print.apply(model, settings);
            print.process();
        }
        const PrintObject &object = *print.get_object(0);
        Result result;
        for (const SupportLayer *layer : object.support_layers())
            for (const ExtrusionEntity *entity : layer->support_fills.flatten().entities)
                result.support_length += entity->length();
        for (const Layer *layer : object.layers())
            result.overhang_area += area(layer->loverhangs);
        return result;
    };
    const Result again = slice({std::get<1>(change), std::get<2>(change)}), fresh = slice({std::get<2>(change)});
    // The plate 2.7 mm up overhangs.
    REQUIRE(fresh.overhang_area > 0.);
    if (enabled)
        REQUIRE(fresh.support_length > 0.);
    CHECK_THAT(again.support_length, Catch::Matchers::WithinRel(fresh.support_length, 1e-9));
    CHECK_THAT(again.overhang_area, Catch::Matchers::WithinRel(fresh.overhang_area, 1e-9));
}

TEST_CASE("Organic model footing retains possible material from mixed filament components", "[TreeSupport][Organic][Material][Regression]")
{
    const bool mixed_top = GENERATE(false, true);
    const std::string ratios = GENERATE("0,0", "0,1", "1,0");
    const bool swapped = GENERATE(false, true);
    CAPTURE(mixed_top, ratios, swapped);
    auto settings = multifilament_config(3, {{"nozzle_diameter", "0.2,0.2"}, {"filament_map_mode", "Manual"},
        {"filament_map", swapped ? "2,1,2" : "1,2,1"}, {"print_extruder_id", "1,2"},
        {"print_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"filament_is_mixed", "0,0,1"}, {"filament_mixed_components", ";;1,2"},
        {"filament_mixed_sublayer_ratios", ";;0.25,0.75"}, {"enable_mixed_color_sublayer", 0},
        {"layer_change_gcode", "G92 E0\n"}, {"layer_height", .1}, {"initial_layer_print_height", .1}, {"line_width", .22},
        {"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", .1}, {"top_shell_layers", 2},
        {"top_shell_thickness", 0.}, {"top_surface_filament_id", mixed_top ? 3 : 1}, {"top_solid_infill_flow_ratio", ratios}});
    size_flush_to_nozzles(settings);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(8., 8., 1.)}, print, model, settings, nullptr, false);
    INFO(print.validate().string);
    REQUIRE(print.validate().string.empty());
    print.process();
    PrintObject &object = *print.get_object(0);
    object.clear_support_layers();
    SupportLayer &root = *object.add_support_layer(0, 0, .1, 1.2);
    const Flow flow(.22f, .1f, .2f);
    extrusion_entities_append_paths(root.support_fills.entities,
        Polylines{Polyline({Point::new_scale(0., 0.), Point::new_scale(.1, 0.)})},
        erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    const bool possible_material = mixed_top ? ratios != "0,0" : ratios[swapped ? 2 : 0] != '0';
    CHECK(floating_support_islands(object, 0.).empty() == possible_material);
    CHECK(remove_floating_support_crumbs(object, .1 * scaled<double>(1.) * scaled<double>(1.)) == size_t(!possible_material));
}

TEST_CASE("Organic inner trees remain supported through every raft layer", "[TreeSupport][Organic][Material][Regression]")
{
    const int raft = GENERATE(0, 1, 2, 3, 4, 5);
    const double width = GENERATE(.22, .44);
    CAPTURE(raft, width);
    organic_tdd::check_inner_tree_footing(raft, width, 90, Vec2d::Zero(), true);
}

TEST_CASE("Organic solid bodies are printed solid through every raft layer", "[TreeSupport][Organic][Material][Regression]")
{
    // The trees inside the bodies take a solid body for material to stand on: unprinted, it would hold nothing.
    const int raft = GENERATE(2, 3, 5);
    const double width = GENERATE(.22, .44);
    CAPTURE(raft, width);
    organic_tdd::check_inner_tree_footing(raft, width, 90, Vec2d::Zero(), false, 12, true);
}

TEST_CASE("Organic solid bodies under a dense interface of the same material print each place once", "[TreeSupport][Organic][Material][Regression]")
{
    // A dense interface printed with the base material shares the shell of the body it lies on. Where the body is solid
    // under it, as a body widened under a roof is, the solid fill of the body is not to run under the beads of the
    // interface, and the rest of the body stays solid: beside the interface, between its beads and its outline, and all
    // under it where its flow is set to nothing. The interface covers the body left of the cut: less than half of it, more,
    // or all of it but a strip narrower than two lines; or two islands of it cover it but for a corridor a line wide between
    // them. The body is solid all over, printed as a spiral, or along a band across the cut, printed as a wall around a
    // solid core. The interface is printed in lines or in loops, which run along the corridor.
    using namespace organic_tdd;
    const auto [cut, band, two] = GENERATE(table<double, bool, bool>({{-1.5, false, false}, {1.5, false, false},
        {3.76, false, false}, {-1.5, true, false}, {1.5, true, false}, {-.12, false, true}}));
    const bool no_flow = GENERATE(false, true);
    const std::string pattern = GENERATE("rectilinear", "concentric");
    CAPTURE(cut, band, two, no_flow, pattern);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1}, {"support_interface_spacing", 0.},
        {"support_interface_pattern", pattern}, {"support_filament", 0}, {"support_interface_filament", 0},
        {"tree_support_wall_count", 1}, {"set_other_flow_ratios", no_flow}, {"support_interface_flow_ratio", no_flow ? 0. : 1.},
        {"layer_change_gcode", "G92 E0\n"}, {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // Posts far from the bodies, to have an object to slice.
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const Polygons body{make_circle_num_segments(scale_(4.), 256)};
    const auto strip = [&body](double x0, double x1) {
        return intersection(body, Polygons{Polygon({Point::new_scale(x0, -5.), Point::new_scale(x1, -5.), Point::new_scale(x1, 5.),
            Point::new_scale(x0, 5.)})});
    };
    const Polygons left  = strip(-5., cut);
    // A corridor a line wide: the beads of the interfaces on either side reach into it, to leave less than a line between
    // them.
    const double corridor = params.support_material_flow.width();
    // Less than half of the body, as organic_solid_fill() takes for a wall around a solid core.
    const Polygons solid = band ? strip(cut - 1., cut + 1.) : body;
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops;
    const size_t count = 6, roof_layer = 3;
    for (size_t i = 0; i < count; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons       = body;
        layer.solid_polygons = solid;
        bases.push_back(&layer);
    }
    auto &roof = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, roof_layer);
    roof.polygons = two ? union_(left, strip(cut + corridor, 5.)) : left;
    tops.push_back(&roof);
    const SupportGeneratorLayersPtr none;
    generate_support_layers(object, none, none, tops, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, tops, bases, none, none);
    // Beads of either role side by side touch along their edges: only more than a quarter of a line inside counts. The
    // interface beads print nothing where its flow is set to nothing.
    const float width  = float(params.support_material_flow.scaled_width());
    const float inside = -0.25f * width;
    Polygons    support, interface, material;
    size_t      interface_beads = 0;
    for (const Bead &bead : path_beads(object))
        if (std::abs(bead.z - roof.print_z) <= geometry_tolerance) {
            interface_beads += bead.role == erSupportMaterialInterface;
            if (no_flow && bead.role == erSupportMaterialInterface)
                continue;
            append(material, footprint(bead));
            append(bead.role == erSupportMaterialInterface ? interface : support, offset(footprint(bead), inside));
        }
    // The interface has its paths, printing nothing where its flow is set to nothing.
    REQUIRE(interface_beads > 0);
    REQUIRE_FALSE(support.empty());
    material = union_(material);
    // A wall ends round where it goes on as interface, a few hundredths of a square millimetre over it, and the spiral leaves
    // specks where its loops run out, as it does in the middle a loop of the interface leaves open, a few tenths of a square
    // millimetre for each island printed in loops. A band printed twice under the interface covers square millimetres, and
    // so does a band a line wide left unprinted, as the corridor between two islands would be all along.
    const double mm2 = scaled<double>(1.) * scaled<double>(1.);
    CHECK(area(intersection(union_(support), union_(interface))) < .05 * mm2);
    if (two)
        CHECK(area(diff(intersection(offset(body, -0.5f * width), strip(cut, cut + corridor)), material)) < .05 * mm2);
    if (! band) {
        CHECK(area(diff(offset(body, -0.5f * width), material)) < (two && pattern == "concentric" ? 1. : .5) * mm2);
    } else {
        // Under an interface printing nothing the walls of a hollow body print nothing either, as anywhere else, but its solid
        // core, two lines in from its outline, does.
        if (no_flow)
            CHECK(area(diff(offset(intersection(intersection(solid, offset(body, -2.f * width)), left), -0.5f * width), material)) <
                .5 * mm2);
        else
            CHECK(area(diff(offset(left, -0.5f * width), material)) < .5 * mm2);
        // A wall around a solid core leaves a ring between them hollow, where inner trees grow: the band is less than half
        // of the body, though, with the interface over most of it, more than half of what is left beside the interface.
        CHECK(area(diff(offset(diff(body, left), -0.5f * width), material)) > 1. * mm2);
    }
}

TEST_CASE("Organic solid slivers no tree reaches are left out wherever the bodies are printed", "[TreeSupport][Organic][Material][Regression]")
{
    // A body with two solid parts: a square, and a strip narrower than a line, which the trees inside the body take for
    // no material, see organic_solid_material(), and no tree reaches. Above the first layer, which the bed holds, the
    // strip is left out and the square printed, whether the body is printed over a raft, in a shell shared with a
    // dense interface of the base material, or as the base.
    using namespace organic_tdd;
    const int place = GENERATE(0, 1, 2); // the base, a raft of three layers, a shell shared with a dense interface
    CAPTURE(place);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"raft_layers", place == 1 ? 3 : 0}, {"raft_first_layer_expansion", 0.},
        {"raft_expansion", 1.}, {"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_interface_spacing", 0.}, {"support_filament", 0}, {"support_interface_filament", 0},
        {"tree_support_wall_count", 1}, {"layer_change_gcode", "G92 E0\n"},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // Posts far from the body, to have an object to slice.
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1)});
    };
    const Polygons body{make_circle_num_segments(scale_(4.), 256)};
    // The strip is 0.15 mm wide, under a line of 0.22 mm.
    const Polygons solid{rectangle(-.5, -.5, .5, .5), rectangle(1.5, -1., 1.65, 1.)};
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr    bases, tops;
    const size_t                 count = tree.raft_layers.size() + 6;
    for (size_t i = 0; i < count; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons       = body;
        layer.solid_polygons = solid;
        bases.push_back(&layer);
    }
    if (place == 1) {
        // The contact of the raft, as check_inner_tree_footing() lays it.
        size_t contact = tree.raft_layers.size() - 1;
        while (contact > 0 && tree.raft_layers[contact] > sp.raft_contact_top_z + EPSILON)
            -- contact;
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, contact);
        layer.polygons = offset(to_polygons(object.layers().front()->lslices), scale_(1.));
        tops.push_back(&layer);
    } else if (place == 2) {
        // A dense interface of the base material over the left of the body, clear of both solid parts.
        auto &roof = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, 3);
        roof.polygons = intersection(body, Polygons{rectangle(-5., -5., -1.5, 5.)});
        tops.push_back(&roof);
    }
    const SupportGeneratorLayersPtr none;
    auto raft = generate_raft_base(object, params, sp, tops, none, none, bases, storage);
    trim_support_layers_by_exclusion_volumes(object, raft, none, tops, bases, none, none);
    generate_support_layers(object, raft, none, tops, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, raft, none, tops, bases, none,
        none);
    const auto layers = slices(path_beads(object));
    REQUIRE(layers.size() == count);
    const Polylines strip{Polyline(Point::new_scale(1.575, -.9), Point::new_scale(1.575, .9))};
    for (size_t i = 1; i < layers.size(); ++ i) {
        CAPTURE(i, layers[i].z);
        CHECK(intersection_pl(strip, layers[i].material).empty());
        CHECK(contains(layers[i].material, Point::new_scale(.39, 0.)));
    }
}

TEST_CASE("Organic walls shared with a dense interface print over none of its loops on many strips", "[TreeSupport][Organic][Material][Regression]")
{
    // A body prints the wall it shares with a dense interface only where the interface lays no beads. On each of the 40
    // strips of a layer, all alike, the interface lays one loop where the wall would run.
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_interface_spacing", 0.}, {"support_interface_pattern", "concentric"}, {"support_filament", 0},
        {"support_interface_filament", 0}, {"tree_support_wall_count", 1}, {"layer_change_gcode", "G92 E0\n"},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // Posts far from the bodies, to have an object to slice.
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const Point        apart  = Point::new_scale(4., 4.);
    const size_t       count  = 40, roof_layer = 3;
    std::vector<Point> centers;
    Polygons           strips;
    for (size_t i = 0; i < count; ++ i) {
        centers.emplace_back((coord_t(i % 8) - 4) * apart.x(), (coord_t(i / 8) - 2) * apart.y());
        strips.push_back(Polygon({ Point::new_scale(-1.2, -.35), Point::new_scale(1.2, -.35),
            Point::new_scale(1.2, .35), Point::new_scale(-1.2, .35) }));
        strips.back().translate(centers.back());
    }
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr    bases, tops;
    for (size_t i = 0; i <= roof_layer; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = strips;
        bases.push_back(&layer);
    }
    auto &roof = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, roof_layer);
    roof.polygons = strips;
    tops.push_back(&roof);
    const SupportGeneratorLayersPtr none;
    generate_support_layers(object, none, none, tops, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, tops, bases, none,
        none);
    std::vector<double> lengths(count, 0.);
    for (const Bead &bead : path_beads(object))
        if (std::abs(bead.z - roof.print_z) <= geometry_tolerance)
            for (size_t i = 0; i < count; ++ i)
                if ((bead.a - centers[i]).cast<double>().norm() < scale_(1.3))
                    lengths[i] += unscaled((bead.b - bead.a).cast<double>().norm());
    REQUIRE(lengths.front() > 1.);
    for (size_t i = 1; i < count; ++ i) {
        CAPTURE(i);
        CHECK_THAT(lengths[i], Catch::Matchers::WithinAbs(lengths.front(), 0.05));
    }
}

TEST_CASE("Organic interfaces sharing a shell print across a strip of the body narrower than a line", "[TreeSupport][Organic][Interface][Regression]")
{
    // Two parts of a dense interface printed with the base material, as the disc of a tip and the roof beside it, may
    // leave a strip of the body between them, hollow or filled. The shell lays no wall along it, and the lines of the
    // interface crossing a strip narrower than a line are not to break over it, nor is the fill of the body to run
    // there. A wider strip stays the body's, and a slit the body leaves too, as the clearance around the model does,
    // stays empty. Where the strip meets the outline at a slant, the wall runs in it farther than a line: that stretch
    // stays the base's, and the interface does not run over it. Nor does it run over another interface printing the
    // strip, as the base interface beside a roof whose interface is of a filament of its own.
    using namespace organic_tdd;
    const auto [lines, slit, edge, based] = GENERATE(table<double, bool, bool, bool>({{.5, false, false, false},
        {.9, false, false, false}, {2.5, false, false, false}, {.5, true, false, false}, {.9, false, true, false},
        {.5, false, false, true}}));
    const std::string pattern = GENERATE("rectilinear", "concentric");
    const std::string base    = GENERATE("default", "rectilinear");
    CAPTURE(lines, slit, edge, based, pattern, base);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_interface_spacing", 0.}, {"support_interface_pattern", pattern}, {"support_base_pattern", base},
        {"support_base_pattern_spacing", .5}, {"support_angle", 45}, {"support_filament", 0},
        {"support_interface_filament", 0}, {"tree_support_wall_count", 1}, {"layer_change_gcode", "G92 E0\n"},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // Posts far from the bodies, to have an object to slice.
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const double width = params.support_material_flow.width();
    // A strip across the body, upright, or lying near its top, where it meets the outline at a slant.
    const double cut = edge ? 3.6 : .3, gap = lines * width;
    const auto band = [edge = edge](double from, double to) {
        Polygon rectangle({Point::new_scale(from, -5.), Point::new_scale(to, -5.), Point::new_scale(to, 5.),
            Point::new_scale(from, 5.)});
        if (edge)
            rectangle.rotate(.5 * PI);
        return Polygons{rectangle};
    };
    const Polygons disc{make_circle_num_segments(scale_(4.), 256)};
    const Polygons body = slit ? diff(disc, band(cut, cut + gap)) : disc;
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops;
    const size_t count = 6, roof_layer = 3;
    for (size_t i = 0; i < count; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = body;
        bases.push_back(&layer);
    }
    auto &roof = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, roof_layer);
    roof.polygons = union_(diff(body, band(cut, 5.)), intersection(body, band(cut + gap, 5.)));
    tops.push_back(&roof);
    // The base interface takes the upper half of the body, and the strip between the parts of the roof below it.
    SupportGeneratorLayersPtr base_interfaces;
    if (based) {
        roof.polygons = intersection(roof.polygons, Polygons{Polygon({Point::new_scale(-5., -5.),
            Point::new_scale(5., -5.), Point::new_scale(5., 0.), Point::new_scale(-5., 0.)})});
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, roof_layer);
        layer.polygons = diff(body, roof.polygons);
        base_interfaces.push_back(&layer);
    }
    const SupportGeneratorLayersPtr none;
    generate_support_layers(object, none, none, tops, bases, none, base_interfaces);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, tops, bases, none,
        base_interfaces);
    Polylines axes, body_axes;
    Polygons  interface, support;
    for (const Bead &bead : path_beads(object))
        if (std::abs(bead.z - roof.print_z) <= geometry_tolerance) {
            const bool on_interface = bead.role == erSupportMaterialInterface;
            (on_interface ? axes : body_axes).emplace_back(Polyline({bead.a, bead.b}));
            append(on_interface ? interface : support, footprint(bead));
        }
    REQUIRE_FALSE(axes.empty());
    // The strip, clear of the walls along the outline of the body, is covered by the beads of the interface, which run
    // across or along it. Else no line of the interface runs in it: the lines beside it end short of it.
    const Polygons strip = intersection(band(cut + .1 * gap, cut + .9 * gap), offset(disc, -float(scale_(width))));
    if (lines < 1. && ! slit && ! based) {
        CHECK(area(diff(strip, union_(interface))) < .05 * area(strip));
        CHECK(intersection_pl(body_axes, strip).empty());
    } else
        CHECK(intersection_pl(axes, strip).empty());
    if (edge) {
        // The stretches of the wall in the strip, about 0.7 mm each, keep their role, and the lines of the interface
        // end at their edge, not at their axis. Only what lies more than a quarter of a line inside both beads counts:
        // beads side by side touch along their edges. The round ends of the lines ending at a wall still reach into it,
        // by about a hundredth of a square millimetre all together; ending at its axis, three to seven times as much.
        double length = 0.;
        for (const Polyline &axis : intersection_pl(body_axes, band(cut, cut + gap)))
            length += unscaled<double>(axis.length());
        CHECK(length > 1.);
        const float    inside = -.25f * float(scale_(width));
        const Polygons twice  = intersection(offset(union_(support), inside), offset(union_(interface), inside));
        CHECK(area(intersection(twice, band(cut, cut + gap))) < .025 * scaled<double>(1.) * scaled<double>(1.));
    }
}

TEST_CASE("Organic walls are split where an interface far larger than them meets them", "[TreeSupport][Organic][Interface][Regression]")
{
    // Each wall is clipped against the outlines near it only. The interface is a frame around an island, and beside it
    // two squares with a gap narrower than a line between them and a strip as narrow. A wall may cross all of it, run
    // inside the frame or in its hole with no outline near, or pass the gap and the strip, which do not part it.
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1)});
    };
    Polygon hole = rectangle(20., 20., 80., 80.);
    hole.reverse();
    Polygons interface{rectangle(0., 0., 100., 100.), hole, rectangle(40., 40., 60., 60.),
        rectangle(120., 40., 130., 60.), rectangle(130.1, 40., 140., 60.), rectangle(145., 40., 145.1, 60.)};
    using Spans = std::vector<std::pair<double, double>>;
    const auto [from, to, inside, outside] = GENERATE(table<double, double, Spans, Spans>({
        {-10., 110., {{0., 20.}, {40., 60.}, {80., 100.}}, {{-10., 0.}, {20., 40.}, {60., 80.}, {100., 110.}}},
        {5., 15., {{5., 15.}}, {}},
        {25., 35., {}, {{25., 35.}}},
        {115., 143., {{120., 140.}}, {{115., 120.}, {140., 143.}}},
        {125., 150., {{125., 140.}}, {{140., 150.}}},
        {142., 150., {}, {{142., 150.}}}}));
    const bool upright = GENERATE(false, true);
    CAPTURE(from, to, upright);
    Polyline axis({Point::new_scale(from, 50.), Point::new_scale(to, 50.)});
    if (upright) {
        for (Point &point : axis.points)
            std::swap(point.x(), point.y());
        for (Polygon &outline : interface) {
            for (Point &point : outline.points)
                std::swap(point.x(), point.y());
            outline.reverse();
        }
    }
    const auto check = [upright = upright](const Polylines &parts, const Spans &expected) {
        Spans spans;
        for (const Polyline &part : parts) {
            const BoundingBox box = get_extents(part);
            const int         along = upright ? 1 : 0;
            spans.emplace_back(unscale<double>(box.min[along]), unscale<double>(box.max[along]));
        }
        std::sort(spans.begin(), spans.end());
        REQUIRE(spans.size() == expected.size());
        for (size_t i = 0; i < spans.size(); ++ i) {
            CHECK_THAT(spans[i].first, Catch::Matchers::WithinAbs(expected[i].first, .01));
            CHECK_THAT(spans[i].second, Catch::Matchers::WithinAbs(expected[i].second, .01));
        }
    };
    const coord_t width = scale_(.4);
    const auto [on_interface, beside] = organic_split_wall_axis(axis, interface, width);
    check(on_interface, inside);
    check(beside, outside);
    check(organic_uncovered_wall_parts(axis, interface, width), outside);
}

TEST_CASE("Organic beads clear of an interface sharing their shell print as on a layer without one", "[TreeSupport][Organic][Material][Regression]")
{
    // A dense interface printed with the base material shares the shell of the bodies of its layer, which goes to it
    // where it runs under it. A bead of the shell running under no interface is printed as on a layer without one: a
    // strip tapering out as one bead of a path for each width, which the warning and the cleanup judge as a whole, and
    // the walls of a body as they are, two in a collection kept in order.
    using namespace organic_tdd;
    const int wall_count = GENERATE(1, 2);
    CAPTURE(wall_count);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_interface_spacing", 0.}, {"support_filament", 0}, {"support_interface_filament", 0},
        {"tree_support_wall_count", wall_count},
        {"layer_change_gcode", "G92 E0\n"}, {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    // Posts far from the bodies, to have an object to slice.
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    // The body under the roof, a strip from 0.7 to 0.3 mm wide beside it, narrower than two lines, and a body of walls.
    const Polygons body{make_circle_num_segments(scale_(4.), 256)};
    const Polygons strip{Polygon({Point::new_scale(6., -.35), Point::new_scale(9., -.15), Point::new_scale(9., .15),
        Point::new_scale(6., .35)})};
    Polygon walls = make_circle_num_segments(scale_(1.5), 64);
    walls.translate(Point::new_scale(0., 7.));
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops;
    const size_t count = 6, roof_layer = 3;
    for (size_t i = 0; i < count; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = union_(body, union_(strip, Polygons{walls}));
        bases.push_back(&layer);
    }
    auto &roof = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, roof_layer);
    roof.polygons = intersection(body, Polygons{Polygon({Point::new_scale(-5., -5.), Point::new_scale(-1.5, -5.),
        Point::new_scale(-1.5, 5.), Point::new_scale(-5., 5.)})});
    tops.push_back(&roof);
    const SupportGeneratorLayersPtr none;
    generate_support_layers(object, none, none, tops, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, tops, bases, none,
        none);
    // An entity as text: its kind, its parts in order, and the role, width, direction and points of each path.
    std::function<std::string(const ExtrusionEntity &)> describe = [&describe](const ExtrusionEntity &entity) {
        std::string text;
        if (const auto *collection = dynamic_cast<const ExtrusionEntityCollection*>(&entity)) {
            text = collection->no_sort ? "in order {" : "{";
            for (const ExtrusionEntity *inner : collection->entities)
                text += describe(*inner);
            return text + "} ";
        }
        if (const auto *bead = dynamic_cast<const ExtrusionMultiPath*>(&entity)) {
            text = "bead [";
            for (const ExtrusionPath &path : bead->paths)
                text += describe(path);
            return text + "] ";
        }
        if (const auto *loop = dynamic_cast<const ExtrusionLoop*>(&entity)) {
            text = "loop [";
            for (const ExtrusionPath &path : loop->paths)
                text += describe(path);
            return text + "] ";
        }
        const auto &path = dynamic_cast<const ExtrusionPath&>(entity);
        text = (path.can_reverse() ? "path " : "oriented path ") + std::to_string(int(path.role())) + " " +
            std::to_string(path.width) + " (";
        for (const Point &point : path.as_polyline().points)
            text += std::to_string(point.x()) + "," + std::to_string(point.y()) + " ";
        return text + ") ";
    };
    // The entities of the layer printed at the height of a layer, all in a box.
    const auto entities = [&object, &describe](const SupportGeneratorLayer &at, const BoundingBox &box) {
        std::vector<std::string> found;
        for (const SupportLayer *layer : object.support_layers())
            if (std::abs(layer->print_z - at.print_z) <= geometry_tolerance)
                for (const ExtrusionEntity *entity : layer->support_fills.entities) {
                    bool inside = true;
                    for_each_extrusion_path(*entity, [&](const ExtrusionPath &path) {
                        for (const Point &point : path.as_polyline().points)
                            inside = inside && box.contains(point);
                    });
                    if (inside)
                        found.push_back(describe(*entity));
                }
        std::sort(found.begin(), found.end());
        return found;
    };
    // The interface shares the shell: the wall of the body is an arc in a band a tenth of a millimetre wide round its
    // axis, its ends far apart where it goes on under the roof. A wall of its own would close round the rest of the
    // body.
    const float width = float(params.support_material_flow.scaled_width());
    const Polygons axis_band = diff(offset(body, float(scale_(.05)) - .5f * width),
        offset(body, -float(scale_(.05)) - .5f * width));
    size_t shared = 0;
    for (const SupportLayer *layer : object.support_layers())
        if (std::abs(layer->print_z - roof.print_z) <= geometry_tolerance)
            for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
                const Polyline axis = path.as_polyline();
                shared += path.role() == erSupportMaterial &&
                    axis.first_point().distance_to(axis.last_point()) > scale_(1.) &&
                    diff_pl(Polylines{axis}, axis_band).empty();
            });
    REQUIRE(shared > 0);
    const SupportGeneratorLayer &below = *bases[roof_layer - 1];
    for (const Polygons &part : {strip, Polygons{walls}}) {
        const BoundingBox box = get_extents(part).inflated(scale_(.5));
        const std::vector<std::string> plain = entities(below, box);
        CAPTURE(plain);
        REQUIRE_FALSE(plain.empty());
        CHECK(entities(roof, box) == plain);
    }
    // Two walls print in a collection kept in order, the inner wall first.
    if (wall_count == 2) {
        const std::vector<std::string> plain = entities(below, get_extents(walls).inflated(scale_(.5)));
        REQUIRE(plain.size() == 1);
        CHECK(plain.front().rfind("in order {", 0) == 0);
    }
    // The strip prints as one bead of several paths.
    const BoundingBox strip_box = get_extents(strip).inflated(scale_(.5));
    size_t several = 0;
    for (const SupportLayer *layer : object.support_layers())
        if (std::abs(layer->print_z - below.print_z) <= geometry_tolerance)
            for (const ExtrusionEntity *entity : layer->support_fills.entities)
                if (const auto *bead = dynamic_cast<const ExtrusionMultiPath*>(entity))
                    several += bead->paths.size() > 1 && strip_box.contains(bead->first_point());
    CHECK(several == 1);
}

TEST_CASE("The bodies and trees of a hollow Organic base do not depend on the base pattern spacing", "[TreeSupport][Organic][Regression]")
{
    // The base pattern spacing sets how far apart a filled base lays its lines. A hollow base lays none: a roof line spans
    // the gap of the base between the bodies it lies on, whatever the spacing, which main ignored there as well, and so does
    // the check of what stands on nothing. A filled base still lays its lines that far apart. A raft takes the spacing
    // as on main. A cap over a stem, as a roof wider than the trees under it.
    const std::string base = GENERATE("default", "hollow", "rectilinear");
    CAPTURE(base);
    TriangleMesh mesh = make_cube(3., 3., 8.5), cap = make_cube(12., 12., 1.5);
    mesh.translate(4.5f, 4.5f, 0.f);
    cap.translate(0.f, 0.f, 8.f);
    mesh.merge(cap);
    struct Sliced {
        Points                points;
        std::vector<coordf_t> floating;
    };
    const auto slice_at = [&mesh, &base](const double spacing) {
        Slic3r::Print print;
        slice_with_tree_support(mesh, print, "organic", 30, 1, 0,
            {{"support_base_pattern", base}, {"support_base_pattern_spacing", spacing}});
        return Sliced{ support_points(print), floating_support_islands(*print.objects().front(), 0.) };
    };
    const Sliced reference = slice_at(2.5);
    REQUIRE(reference.points.size() > 500);
    for (const double spacing : {0., .4, 10.}) {
        CAPTURE(spacing);
        const Sliced other = slice_at(spacing);
        if (base == "rectilinear") {
            const bool same = other.points == reference.points;
            CHECK_FALSE(same);
        } else {
            REQUIRE(other.points.size() == reference.points.size());
            CHECK(first_difference(reference.points, other.points) == reference.points.size());
            CHECK(other.floating == reference.floating);
        }
    }
}

TEST_CASE("The tips of a hollow Organic base keep one pattern whatever the base pattern spacing", "[TreeSupport][Organic][Regression]")
{
    // Under an overhang no roof covers, the tips of the trees lie along lines of a pattern a branch distance apart. A
    // filled base takes the pattern of its own lines, which a spacing of nearly nothing makes Rectilinear; a hollow
    // base lays none and does not read the spacing, so it keeps the pattern of any wider one. Walls around the trees
    // make it Rectilinear either way.
    const std::string base = GENERATE("default", "hollow", "rectilinear");
    const int         walls = GENERATE(0, 1);
    CAPTURE(base, walls);
    const auto pattern = [&](const double spacing) {
        DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
        settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
            {"support_style", "organic"}, {"support_base_pattern", base}, {"support_base_pattern_spacing", spacing},
            {"tree_support_wall_count", walls}});
        Model model;
        Print print;
        init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, model, settings, nullptr, false);
        return SupportParameters(*print.get_object(0)).organic_tip_fill_pattern;
    };
    const InfillPattern dense = pattern(0.), sparse = pattern(2.5);
    CHECK(sparse == (walls > 0 ? ipRectilinear : ipSupportBase));
    const bool kept = base != "rectilinear" || walls > 0;
    CHECK((dense == sparse) == kept);
}

TEST_CASE("The trees of a hollow Organic base with no roofs do not depend on the base pattern spacing", "[TreeSupport][Organic][Regression]")
{
    // With no top interface layers no roof covers an overhang: all the tips lie along lines of the pattern a hollow
    // base keeps, see the test above, whatever the spacing. A cap over a stem.
    TriangleMesh mesh = make_cube(3., 3., 8.5), cap = make_cube(12., 12., 1.5);
    mesh.translate(4.5f, 4.5f, 0.f);
    cap.translate(0.f, 0.f, 8.f);
    mesh.merge(cap);
    const auto slice_at = [&mesh](const double spacing) {
        Slic3r::Print print;
        slice_with_tree_support(mesh, print, "organic", 30, 1, 0,
            {{"support_base_pattern", "default"}, {"support_base_pattern_spacing", spacing},
             {"support_interface_top_layers", 0}, {"tree_support_wall_count", 0}});
        return support_points(print);
    };
    const Points reference = slice_at(2.5);
    REQUIRE(reference.size() > 100);
    const Points dense = slice_at(0.);
    REQUIRE(dense.size() == reference.size());
    CHECK(first_difference(reference, dense) == reference.size());
}

TEST_CASE("The gap of a hollow Organic base grows with the layer height from one support line to three", "[TreeSupport][Organic]")
{
    // A hollow base lays no lines of the base pattern: the gap its roofs span between the bodies and trees under them is
    // one support line at fine layers, seven layer heights above that, and three lines from layers about half a line high.
    // A filled base keeps the spacing of its lines.
    const std::string base = GENERATE("default", "hollow", "rectilinear");
    const auto [line_width, layer_height, gap] = GENERATE(table<double, double, double>({
        {.22, .02, .22}, {.22, .04, .28}, {.22, .06, .42}, {.22, .1, .66}, {.42, .04, .42}, {.42, .08, .56}, {.42, .2, 1.26}}));
    CAPTURE(base, line_width, layer_height);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_base_pattern", base}, {"support_base_pattern_spacing", 2.5}, {"support_line_width", line_width},
        {"nozzle_diameter", "0.4"}, {"min_layer_height", "0.01"}, {"layer_height", layer_height},
        {"initial_layer_print_height", .2}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., 2.)}, print, model, config, nullptr, false);
    const PrintObject &object = *print.objects().front();
    REQUIRE_THAT(unscaled(support_material_flow(&object).scaled_width()), Catch::Matchers::WithinAbs(line_width, 1e-4));
    CHECK_THAT(unscaled(organic_base_span(object)), Catch::Matchers::WithinAbs(base == "rectilinear" ? 2.5 : gap, 1e-4));
}

TEST_CASE("The gap of a hollow Organic base follows the layers of the support under a variable layer height", "[TreeSupport][Organic]")
{
    // A style of normal supports left with a tree support type, which the settings tab resets but a project or the command
    // line may carry, generates Organic support too and escapes the check against a variable layer height. The support
    // keeps its layers 0.2 mm high beside a stretch of the object sliced at 0.04 mm: under lines 0.42 mm wide they bridge
    // three lines, as without the stretch.
    const char *style = GENERATE("snug", "grid");
    CAPTURE(style);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", style},
        {"support_base_pattern", "default"}, {"support_line_width", .42}, {"nozzle_diameter", "0.4"},
        {"min_layer_height", "0.04"}, {"layer_height", .2}, {"initial_layer_print_height", .2},
        {"layer_change_gcode", "G92 E0"}});
    // A slab 1 mm thick over a column, overhanging it by 4 mm on every side, with the column sliced at 0.04 mm from
    // 1 mm to 1.4 mm.
    TriangleMesh mesh = make_cube(4., 4., 6.);
    TriangleMesh slab = make_cube(12., 12., 1.);
    slab.translate(-4.f, -4.f, 5.5f);
    mesh.merge(slab);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, config, nullptr, false);
    DynamicPrintConfig range;
    range.set_key_value("layer_height", new ConfigOptionFloat(.04));
    model.objects.front()->layer_config_ranges[{1., 1.4}].assign_config(std::move(range));
    print.apply(model, config);
    // The style escapes the check against a variable layer height for Organic support; once Print::validate() refuses
    // it as well, this case is gone.
    const std::string error = print.validate().string;
    CAPTURE(error);
    REQUIRE(error.empty());
    print.process();
    const PrintObject &object = *print.objects().front();
    double thinnest = std::numeric_limits<double>::max();
    for (const Layer *layer : object.layers())
        thinnest = std::min(thinnest, layer->height);
    REQUIRE_THAT(thinnest, Catch::Matchers::WithinAbs(.04, 1e-3));
    // Each layer of the support above the first is 0.2 mm high.
    size_t checked = 0;
    for (const SupportLayer *layer : object.support_layers())
        if (layer->print_z > .2 + EPSILON) {
            CAPTURE(layer->print_z);
            CHECK_THAT(layer->height, Catch::Matchers::WithinAbs(.2, 1e-3));
            ++ checked;
        }
    CHECK(checked > 0);
    CHECK_THAT(unscaled(organic_base_span(object)), Catch::Matchers::WithinAbs(1.26, 1e-4));
}

TEST_CASE("The gap of a hollow Organic base keeps the layer height of the object under a profile painted next to the first layer", "[TreeSupport][Organic]")
{
    // The layer height tool leaves a single pair for a first layer of a fixed height where it paints the layers right above
    // it: 0.02 mm at the top of a first layer 0.1 mm high, growing to 0.2 mm at the top of an object 3 mm high. The support
    // a normal-support style left with a tree support type generates keeps its layers 0.2 mm high whatever the profile,
    // see the test above: three lines of 0.42 mm.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "grid"},
        {"support_base_pattern", "default"}, {"support_line_width", .42}, {"nozzle_diameter", "0.4"},
        {"min_layer_height", "0.02"}, {"layer_height", .2}, {"initial_layer_print_height", .1}, {"layer_change_gcode", "G92 E0"}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., 3.)}, print, model, config, nullptr, false);
    model.objects.front()->layer_height_profile.set(std::vector<coordf_t>{0., .1, .1, .02, 3., .2});
    print.apply(model, config);
    PrintObject &object = *print.get_object(0);
    object.slice();
    double thinnest = std::numeric_limits<double>::max();
    for (size_t i = 1; i < object.layers().size(); ++ i)
        thinnest = std::min(thinnest, object.layers()[i]->height);
    REQUIRE(thinnest < .03);
    CHECK_THAT(unscaled(organic_base_span(object)), Catch::Matchers::WithinAbs(1.26, 1e-4));
}

TEST_CASE("The gap of a hollow Organic base does not follow the top layers the precise Z height adjusts", "[TreeSupport][Organic]")
{
    // The precise Z height squeezes the top layers of an object 3.07 mm high at 0.08 mm layers to meet its height: the gap
    // stays at seven layer heights, 0.56 mm under lines 0.42 mm wide, with or without a range of settings over the object
    // that keeps the layer height, and whatever the height of the first layer.
    const bool   range       = GENERATE(false, true);
    const double first_layer = GENERATE(.2, .05);
    CAPTURE(range, first_layer);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_base_pattern", "default"}, {"support_line_width", .42}, {"nozzle_diameter", "0.4"},
        {"min_layer_height", "0.04"}, {"layer_height", .08}, {"initial_layer_print_height", first_layer}, {"precise_z_height", 1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(4., 4., 3.07)}, print, model, config, nullptr, false);
    if (range) {
        DynamicPrintConfig settings;
        settings.set_key_value("layer_height", new ConfigOptionFloat(.08));
        settings.set_key_value("sparse_infill_density", new ConfigOptionPercent(40));
        model.objects.front()->layer_config_ranges[{1., 2.}].assign_config(std::move(settings));
        print.apply(model, config);
    }
    PrintObject &object = *print.get_object(0);
    object.slice();
    double thinnest = std::numeric_limits<double>::max();
    for (size_t i = 1; i < object.layers().size(); ++ i)
        thinnest = std::min(thinnest, object.layers()[i]->height);
    REQUIRE(thinnest < .079);
    CHECK_THAT(unscaled(organic_base_span(object)), Catch::Matchers::WithinAbs(.56, 1e-4));
}

TEST_CASE("Organic trees inside a hollow body hold an Auto roof printed in loops as a concentric one", "[TreeSupport][Organic][Interface][Regression]")
{
    // With no gap above it the Auto interface pattern prints a roof in loops, as Concentric does, see
    // SupportParameters::contact_fill_pattern: the trees inside the hollow bodies under it hold its loops, not the
    // lines of a direction it does not print. With a gap above it Auto prints lines, held line by line, and so does a
    // base interface under a roof whose interface is set to a filament of its own. A plate 12 mm square on a pillar
    // 2 mm above the bed, under a roof of one layer or two, placed on the bed: arranged, it would stand around a corner
    // of the bed, which clips the support grown under it. The bodies under the roof stand apart along gaps its loops
    // run along: of the Auto and the concentric roof with no gap above them no bead stands on nothing, as in the next
    // test.
    const int top_layers = GENERATE(1, 2);
    CAPTURE(top_layers);
    struct Result
    {
        bool                  loops          = false;
        bool                  base_interface = false;
        size_t                angles         = 0;
        size_t                base_angles    = 0;
        double                roof   = 0.;
        double                base   = 0.;
        std::vector<coordf_t> floating;
    };
    const auto run = [top_layers](const char *pattern, const double gap, const int interface_filament = 0) {
        TriangleMesh mesh   = make_cube(12., 12., 1.);
        TriangleMesh pillar = make_cube(1., 1., 2.5);
        mesh.translate(0.f, 0.f, 2.f);
        pillar.translate(5.5f, 5.5f, 0.f);
        mesh.merge(pillar);
        mesh.translate(90.f, 90.f, 0.f);
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
            {"support_style", "organic"}, {"support_on_build_plate_only", 1}, {"support_base_pattern", "default"},
            {"support_threshold_angle", 30}, {"raft_layers", 0}, {"layer_height", .2}, {"support_top_z_distance", gap},
            {"support_interface_top_layers", top_layers}, {"support_interface_pattern", pattern},
            {"support_interface_spacing", .2}, {"tree_support_branch_angle_organic", 40.},
            {"support_interface_filament", interface_filament}});
        Print print;
        Model model;
        Slic3r::Test::init_print(std::vector<TriangleMesh>{mesh}, print, model, config, nullptr, false);
        print.process();
        const PrintObject      &object = *print.get_object(0);
        const SupportParameters params{object};
        Result                  result;
        result.loops  = params.contact_fill_pattern == ipConcentric;
        result.base_interface = params.num_top_base_interface_layers > 0;
        result.angles = TreeSupport3D::organic_roof_angles(object, params).size();
        result.base_angles = TreeSupport3D::organic_base_roof_angles(object, params).size();
        for (const SupportLayer *layer : object.support_layers())
            for_each_extrusion_path(layer->support_fills, [&result](const ExtrusionPath &path) {
                if (path.role() == erSupportMaterialInterface)
                    result.roof += path.total_volume();
                else if (path.role() == erSupportMaterial)
                    result.base += path.total_volume();
            });
        // Every island counted, however small.
        result.floating = floating_support_islands(object, 0.);
        return result;
    };
    const Result automatic  = run("auto", 0.);
    const Result concentric = run("concentric", 0.);
    REQUIRE(automatic.loops);
    REQUIRE(concentric.loops);
    REQUIRE(concentric.roof > 0.);
    CHECK(automatic.angles == 0);
    CHECK_THAT(automatic.roof, Catch::Matchers::WithinRel(concentric.roof, 1e-9));
    CHECK_THAT(automatic.base, Catch::Matchers::WithinRel(concentric.base, 1e-9));
    CHECK(automatic.floating.empty());
    CHECK(concentric.floating.empty());
    CHECK(automatic.base_angles == 0);
    const Result gapped = run("auto", .2);
    REQUIRE_FALSE(gapped.loops);
    CHECK(gapped.angles == 1);
    CHECK(gapped.base_angles == 0);
    // An interface set to a filament of its own, the first, while the base prints with the current one, gets a base
    // interface under it, see SupportParameters, whatever its pattern: concentric, a spiral or Auto, which prints
    // loops above it. The base interface prints lines, the roof over it loops all the same, as where the model cuts
    // its stack short before the base interface.
    if (top_layers > 1)
        for (const char *pattern : {"auto", "concentric", "spiralinset"}) {
            CAPTURE(pattern);
            const Result based = run(pattern, 0., 1);
            if (std::string(pattern) == "auto")
                REQUIRE(based.loops);
            REQUIRE(based.base_interface);
            CHECK(based.angles == 0);
            CHECK(based.base_angles == 1);
        }
}

TEST_CASE("Organic trees inside a hollow body hold a roof printed in loops along the gaps between the bodies", "[TreeSupport][Organic][Interface][Regression]")
{
    // A loop of a roof running along a gap between two bodies under it passes over neither, as a line does, though
    // every point of it lies within reach of them; and a loop bends, and the bend of a bead over nothing hangs. A plate
    // 12 mm square on a pillar, its roof of one layer or two printed in loops right under it, concentric, as a spiral
    // or by the Auto pattern: no bead of the support stands on nothing. At 2 mm the bodies under the roof stand apart
    // along gaps the loops run along: the test above checks the concentric and the Auto pattern there. On the bed:
    // arranged, the plate would stand around a corner of it, which clips the support.
    const auto [height, top_layers, pattern] = GENERATE(table<double, int, const char *>({{2., 1, "spiralinset"},
        {2., 2, "spiralinset"}, {4., 1, "concentric"}, {4., 1, "spiralinset"}, {4., 1, "auto"}}));
    CAPTURE(height, top_layers, pattern);
    TriangleMesh mesh   = make_cube(12., 12., 1.);
    TriangleMesh pillar = make_cube(1., 1., height + .5);
    mesh.translate(0.f, 0.f, float(height));
    pillar.translate(5.5f, 5.5f, 0.f);
    mesh.merge(pillar);
    mesh.translate(90.f, 90.f, 0.f);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", 1}, {"support_base_pattern", "default"}, {"support_threshold_angle", 30},
        {"raft_layers", 0}, {"layer_height", .2}, {"support_top_z_distance", 0.},
        {"support_interface_top_layers", top_layers}, {"support_interface_pattern", pattern},
        {"support_interface_spacing", .2}, {"tree_support_branch_angle_organic", 40.}});
    Print print;
    Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{mesh}, print, model, config, nullptr, false);
    print.process();
    const PrintObject      &object = *print.get_object(0);
    const SupportParameters params{object};
    REQUIRE(TreeSupport3D::organic_roof_angles(object, params).empty());
    bool roof = false;
    for (const SupportLayer *layer : object.support_layers())
        for_each_extrusion_path(layer->support_fills, [&roof](const ExtrusionPath &path) {
            roof = roof || path.role() == erSupportMaterialInterface;
        });
    REQUIRE(roof);
    // Every island counted, however small.
    const std::vector<coordf_t> floating = floating_support_islands(object, 0.);
    CHECK(floating.empty());
}

TEST_CASE("Organic inner trees have feet between sparse first layer lines", "[TreeSupport][Organic][Material][Regression]")
{
    const int density = GENERATE(10, 25, 90);
    const double width = GENERATE(.22, .4);
    const int phase = GENERATE(0, 1, 2, 3, 4, 5);
    const size_t body_layers = GENERATE(1, 2, 12);
    CAPTURE(density, width, phase, body_layers);
    organic_tdd::check_inner_tree_footing(0, width, density, Vec2d::Constant(.35 * phase), false, body_layers);
}

TEST_CASE("Organic first layers print no foot apart where their lines hold what lies over it", "[TreeSupport][Organic][Material][Regression]")
{
    // A body of radius 9 mm on the first layer, under bodies of radius 8 mm: tips grow on the first layer under the walls
    // and the solid parts of the second, and start no tree. A foot printed apart prints loops on the first layer between
    // the feet of the trees coming down from the roof in the middle and its outline. Lines 25 % dense leave gaps a bead
    // over them misses: the feet stay. Lines 60 % dense leave such gaps only between the outline loop and the first line,
    // or around a foot printed apart: fewer feet stay. Lines 90 % dense and about as wide as those of the base hold what
    // lies over them: no foot is printed apart. Lines twice as wide as those of the base leave wider gaps along the
    // outline; no denser flange prints more feet apart. With a raft or without one, nothing is left hanging. The raft
    // has a sparse interface, whose pattern fills its first layer too, but for the feet printed apart: those are filled
    // solid, in lines as on the bed.
    const int    raft  = GENERATE(0, 2);
    const double width = GENERATE(.22, .44);
    const bool   solid = GENERATE(false, true);
    CAPTURE(raft, width, solid);
    const auto loops = [&](const int density) {
        Polylines paths;
        organic_tdd::check_inner_tree_footing(raft, width, density, Vec2d::Zero(), false, 2, solid, 9., &paths,
            raft > 0 ? .5 : 0.);
        REQUIRE_FALSE(paths.empty());
        return std::count_if(paths.begin(), paths.end(), [](const Polyline &path) {
            return (path.first_point() - path.last_point()).cast<double>().norm() < scale_(.1) &&
                std::all_of(path.points.begin(), path.points.end(), [](const Point &point) {
                    const double radius = unscaled(point).norm();
                    return radius > 3. && radius < 8.6;
                });
        });
    };
    const auto sparse = loops(25), half = loops(60), dense = loops(90);
    CAPTURE(sparse, half, dense);
    CHECK(half <= sparse);
    CHECK(dense <= half);
    if (width < .3) {
        CHECK(sparse > 0);
        CHECK(half < sparse);
        CHECK(dense == 0);
    }
}

TEST_CASE("Organic first layers print no foot of a tree apart where their lines hold the tree", "[TreeSupport][Organic][Material][Regression]")
{
    // Trees come down from a roof in the middle of a body of radius 8 mm onto its first layer. A foot printed apart
    // from the flange prints a loop round it, and the flange another round the hole it leaves. Lines 25 % dense leave
    // gaps a bead of the tree over them misses: the feet stay. Lines 90 % dense, whether as wide as those of the base
    // or twice as wide, leave gaps far narrower than a bead, which touches a line wherever it lies: no foot is printed
    // apart, and the trees stand on the lines all the same, see check_inner_tree_footing().
    const double width = GENERATE(.22, .44);
    const int    phase = GENERATE(0, 1, 2);
    CAPTURE(width, phase);
    const auto loops = [&](const int density) {
        Polylines paths;
        organic_tdd::check_inner_tree_footing(0, width, density, Vec2d::Constant(.35 * phase), false, 12, false, 8.,
            &paths);
        REQUIRE_FALSE(paths.empty());
        return std::count_if(paths.begin(), paths.end(), [](const Polyline &path) {
            return (path.first_point() - path.last_point()).cast<double>().norm() < scale_(.1) &&
                std::all_of(path.points.begin(), path.points.end(),
                    [](const Point &point) { return unscaled(point).norm() < 4.; });
        });
    };
    const auto sparse = loops(25), dense = loops(90);
    CAPTURE(sparse, dense);
    CHECK(sparse > 0);
    CHECK(dense == 0);
}

namespace {

// A square first layer of Organic support 6 mm across and 60 % dense, of lines 0.22 mm wide under a 0.2 mm nozzle,
// moved by shift along both axes against the grid its lines fall on, filled as generate_support_toolpaths() fills it.
// Its lines lie a little closer than a line and the bead of a tree apart: a bead over them touches one wherever it
// lies, but where the fill leaves a wider gap, along a side the lines run parallel to, between the loop round the
// flange and the first line, as wide as where the lines fall on their grid makes it.
class SparseFlange
{
public:
    explicit SparseFlange(const double shift) : shift(shift)
    {
        DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
        settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
            {"support_style", "organic"}, {"support_base_pattern", "default"}, {"support_on_build_plate_only", 1},
            {"nozzle_diameter", "0.2"}, {"min_layer_height", "0.02"}, {"initial_layer_line_width", .22},
            {"initial_layer_print_height", .1}, {"layer_height", .1}, {"line_width", .22}, {"support_line_width", .22},
            {"tree_support_wall_count", 1}, {"tree_support_tip_diameter", .22}, {"support_angle", 90},
            {"raft_first_layer_density", 60}, {"raft_layers", 0}, {"layer_change_gcode", "G92 E0\n"},
            {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
        TriangleMesh mesh = make_cube(1., 1., 4.);
        mesh.translate(-20.5f, -.5f, 0.f);
        init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
        REQUIRE(print.validate().string.empty());
        object = print.get_object(0);
        object->slice();
        params.emplace(*object);
        filler.reset(Fill::new_from_type(ipRectilinear));
        filler->set_bounding_box(BoundingBox(Point::new_scale(-10., -10.), Point::new_scale(10., 10.)));
        filler->angle           = float(Geometry::deg2rad(object->config().support_angle.value + 90.));
        filler->spacing         = params->first_layer_flow.spacing();
        filler->link_max_length = 0;
        width                   = params->support_material_flow.width();
        // The narrowest bead a tree prints, see organic_fill_first_layer().
        bead   = std::min(width, .85 * .2);
        const double low = -3. + shift, high = 3. + shift;
        flange = {Polygon({Point::new_scale(low, low), Point::new_scale(high, low), Point::new_scale(high, high),
            Point::new_scale(low, high)})};
    }

    // A foot 0.7 mm across centred at x, y from the middle of the flange.
    Polygon disc(const double x, const double y) const
    {
        Polygon circle = make_circle_num_segments(scale_(.35), 64);
        circle.translate(Point::new_scale(x + shift, y + shift));
        return circle;
    }

    // Where the paths printed with the feet of trees and the lone feet given hold a bead touching them, the reach of
    // each long enough to print, see bead_reach(). loops takes the loops printed inside the flange half a millimetre
    // off its outline, the rings of feet printed apart, and rings every loop printed, wherever it lies.
    Polygons fill(const Polygons &feet, const Polygons &lone_feet, Polylines *loops = nullptr,
        Polylines *rings = nullptr) const
    {
        ExtrusionEntityCollection paths;
        organic_fill_first_layer(paths.entities, flange, feet, lone_feet, filler.get(), .6f,
            ExtrusionRole::erSupportMaterial, params->first_layer_flow, *params, *object);
        const Polygons inside = offset(flange, - float(scale_(.5)));
        Polygons       held;
        for_each_extrusion_path(paths, [&](const ExtrusionPath &path) {
            const Polyline axis = path.as_polyline();
            if (path.length() >= .25 * scale_(std::min(double(path.width), width)))
                append(held, offset(axis, float(scale_(.5 * (path.width + bead)) + 2 * SCALED_EPSILON), jtRound,
                    scale_(.005), etOpenRound));
            const bool closed = (axis.first_point() - axis.last_point()).cast<double>().norm() < scale_(.1);
            if (loops != nullptr && closed && diff_pl(Polylines{axis}, inside).empty())
                loops->push_back(axis);
            if (rings != nullptr && closed)
                rings->push_back(axis);
        });
        return held;
    }

    // The length of the loop a tree prints half a line inside its foot, see organic_inward_loops(), out of held.
    double unheld(const Polygon &foot, const Polygons &held) const
    {
        double length = 0.;
        for (const Polygon &loop : offset(Polygons{foot}, - float(scale_(.5 * width))))
            for (const Polyline &piece : diff_pl(Polylines{loop.split_at_first_point()}, held))
                length += unscaled(piece.length());
        return length;
    }

    double      shift;
    double      width = 0.;
    double      bead  = 0.;
    Polygons    flange;
    PrintObject *object = nullptr;

private:
    Model                            model;
    Print                            print;
    std::optional<SupportParameters> params;
    std::unique_ptr<Fill>            filler;
};

} // namespace

TEST_CASE("Organic first layers keep the foot of a tree apart where their lines leave it over nothing", "[TreeSupport][Organic][Material][Regression]")
{
    // The gap of a sparse flange along a side, see SparseFlange, crosses the loop a tree prints over its foot by that
    // side. The feet are printed apart where needed: the loop of the tree over each foot lies within reach of a bead
    // printed.
    const double shift = GENERATE(.08, .12, .16, .2, .24);
    CAPTURE(shift);
    const SparseFlange flange(shift);
    const Polygons     feet{flange.disc(-2.6, 0.), flange.disc(2.6, 0.), flange.disc(0., -2.6), flange.disc(0., 2.6)};
    const Polygons     alone = flange.fill(Polygons(), Polygons());
    REQUIRE(std::any_of(feet.begin(), feet.end(),
        [&](const Polygon &foot) { return flange.unheld(foot, alone) > .01; }));
    const Polygons held = flange.fill(feet, Polygons());
    for (const Polygon &foot : feet) {
        CAPTURE(unscaled(foot.centroid()));
        CHECK(flange.unheld(foot, held) < .005);
    }
}

TEST_CASE("Organic first layers print no lone foot apart for a gap beside the foot of a tree", "[TreeSupport][Organic][Material][Regression]")
{
    // The gap of a sparse flange along a side, see SparseFlange, lies beside the feet of two trees near those sides,
    // within the band a foot printed apart holds around it with its loop and the loop of the flange around the hole it
    // leaves: a line and half a bead wide. The trees took their feet to hold what lies there, see
    // organic_fill_first_layer(): the band stays held, and so does the loop of each tree. The gap is far from the lone
    // foot in the middle, which is not printed apart.
    const double shift = GENERATE(.08, .12, .2, .24);
    CAPTURE(shift);
    const SparseFlange flange(shift);
    const Polygons     trees{flange.disc(0., -2.1), flange.disc(0., 2.1)};
    const Polygon      lone = flange.disc(0., 0.);
    const Polygons     band =
        intersection(diff(offset(trees, float(scale_(.22 + .5 * flange.bead))), trees), flange.flange);
    Polylines          none;
    const Polygons     alone = flange.fill(Polygons(), Polygons(), &none);
    REQUIRE(none.empty());
    REQUIRE_FALSE(offset(diff(band, alone), - float(scale_(.005))).empty());
    Polylines      loops;
    const Polygons held = flange.fill(trees, Polygons{lone}, &loops);
    CHECK(offset(diff(band, held), - float(scale_(.005))).empty());
    for (const Polygon &tree : trees) {
        CAPTURE(unscaled(tree.centroid()));
        CHECK(flange.unheld(tree, held) < .005);
    }
    const Polygons around_lone = offset(Polygons{lone}, float(scale_(.3)));
    CHECK(std::none_of(loops.begin(), loops.end(),
        [&around_lone](const Polyline &loop) { return diff_pl(Polylines{loop}, around_lone).empty(); }));
}

TEST_CASE("Organic first layers print apart the feet on an island refilled for a lone foot on the island beside it", "[TreeSupport][Organic][Material][Regression]")
{
    // The flange of SparseFlange cut along its lines by a crack, an island on each side. A lone foot on the lower
    // island by the crack reaches across it with its cover into the gap the upper island leaves along the crack, over
    // nothing: the trees took the lone foot to hold what lies there, see organic_fill_first_layer(). No foot on the
    // upper island is printed apart for it, so the last round prints the lone foot apart and fills the lower island
    // again round it, and the foot of a tree on that island, held by its lines as they were, is printed apart too: what
    // the lone foot takes from the lines of its island is not checked again. Where the lines fall on their grid decides
    // whether the upper island leaves such a gap and the lower none: these shifts and cracks are where they do. The
    // tree stays held by the lines refilled round the lone foot even without its own ring here: what is pinned is the
    // precaution, that its foot is printed apart, not a tree left on nothing.
    struct Case { double shift, crack; };
    const Case   c     = GENERATE(Case{ .08, .04 }, Case{ .08, .08 }, Case{ .12, .04 });
    const double shift = c.shift, crack = c.crack;
    CAPTURE(shift, crack);
    SparseFlange flange(shift);
    const auto rectangle = [shift](double x0, double y0, double x1, double y1) {
        return Polygon({Point::new_scale(x0 + shift, y0 + shift), Point::new_scale(x1 + shift, y0 + shift),
            Point::new_scale(x1 + shift, y1 + shift), Point::new_scale(x0 + shift, y1 + shift)});
    };
    const Polygons lower{rectangle(-3., -3., 3., -.5 * crack)}, upper{rectangle(-3., .5 * crack, 3., 3.)};
    flange.flange = {lower.front(), upper.front()};
    const Polygon lone = flange.disc(0., -.5 * crack - .36), tree = flange.disc(0., -.5 * crack - 1.2);
    // The cover of the lone foot, see organic_fill_first_layer().
    const double   cover = std::max(.5 * (unscaled(organic_base_span(*flange.object)) + flange.width),
        1.5 * flange.width);
    const Polygons reach = offset(Polygons{lone}, float(scale_(cover)));
    const Polygons alone = flange.fill(Polygons(), Polygons());
    // Without the feet, it reaches a place over nothing on the upper island, and none on the lower one.
    REQUIRE_FALSE(offset(diff(intersection(reach, upper), alone), - float(scale_(.005))).empty());
    REQUIRE(offset(diff(intersection(reach, lower), alone), - float(scale_(.005))).empty());
    // A foot printed apart prints a ring of its own.
    const auto ring_in = [](const Polylines &rings, const Polygon &foot) {
        const Polygons around = offset(Polygons{foot}, float(scale_(.01)));
        return std::any_of(rings.begin(), rings.end(),
            [&around](const Polyline &ring) { return diff_pl(Polylines{ring}, around).empty(); });
    };
    // The foot of the tree alone is held by the lines of its island, not printed apart.
    Polylines tree_alone;
    flange.fill(Polygons{tree}, Polygons(), nullptr, &tree_alone);
    REQUIRE_FALSE(ring_in(tree_alone, tree));
    Polylines      rings;
    const Polygons held = flange.fill(Polygons{tree}, Polygons{lone}, nullptr, &rings);
    CHECK(ring_in(rings, lone));
    CHECK(ring_in(rings, tree));
    CHECK(flange.unheld(tree, held) < .005);
}

TEST_CASE("Organic first layers keep a foot apart under a bead narrower than a line", "[TreeSupport][Organic][Material][Regression]")
{
    // A solid strip a third of a millimetre wide on the second layer, which Arachne prints as one line narrower than a base
    // line, over a first layer about half dense: a line of base width there would touch its lines, the narrower one does
    // not, so the foot under it stays and nothing hangs. A little denser, the lines are checked against that narrower one.
    const int density = GENERATE(45, 46, 47, 50, 52, 55);
    CAPTURE(density);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_base_pattern", "default"}, {"support_on_build_plate_only", 1}, {"nozzle_diameter", "0.2"},
        {"min_layer_height", "0.02"}, {"initial_layer_line_width", .22}, {"initial_layer_print_height", .1}, {"layer_height", .1},
        {"line_width", .22}, {"support_line_width", .22}, {"tree_support_wall_count", 1}, {"tree_support_tip_diameter", .22},
        {"support_angle", 90}, {"raft_first_layer_density", density}, {"raft_layers", 0}, {"layer_change_gcode", "G92 E0\n"},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    const SupportParameters params(object);
    const TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1), Point::new_scale(x0, y1)})};
    };
    SupportGeneratorLayerStorage storage;
    auto &lower = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, 0);
    auto &upper = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, 1);
    lower.polygons = upper.polygons = rectangle(-4., -4., 4., 4.);
    upper.solid_polygons = rectangle(-2., -.02, 2., .30);
    SupportGeneratorLayersPtr layers{&lower, &upper};
    const coord_t base_width = params.support_material_flow.scaled_width();
    TreeSupport3D::organic_grow_trees_inside_hollow_bodies(layers, std::vector<Polygons>(2), std::vector<Polygons>(2), tree,
        (organic_base_span(object) + base_width) / 2, params.first_layer_flow.scaled_width(),
        TreeSupport3D::organic_roof_angles(object, params));
    REQUIRE_FALSE(lower.lone_feet.empty());
    const SupportGeneratorLayersPtr none;
    generate_support_layers(object, none, none, none, layers, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, none, layers, none, none);
    REQUIRE(object.support_layers().size() == 2);
    float narrowest = 1.f;
    for_each_extrusion_path(object.support_layers().back()->support_fills,
        [&narrowest](const ExtrusionPath &path) { narrowest = std::min(narrowest, path.width); });
    REQUIRE(narrowest < .2f);
    CHECK(floating_support_islands(object, scaled<double>(1.) * base_width).empty());
}

TEST_CASE("Organic first layers hold a narrow bead beside a foot printed apart only by what it prints", "[TreeSupport][Organic][Material][Regression]")
{
    // A foot of a tree printed apart, lone feet beside it and over them a solid strip of the second layer a third of a
    // millimetre wide, which Arachne prints as one line narrower than a base line, over a first layer 60 % dense. A part of
    // a lone foot reserved beside the strip prints its outline loop, and inside it lines no closer to the loop than to the
    // lines of the flange: only what is printed holds the strip, so nothing of it hangs, wherever the lines fall.
    const double shift = GENERATE(0., .05, .1, .15);
    CAPTURE(shift);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_base_pattern", "default"}, {"support_on_build_plate_only", 1}, {"nozzle_diameter", "0.2"},
        {"min_layer_height", "0.02"}, {"initial_layer_line_width", .22}, {"initial_layer_print_height", .1}, {"layer_height", .1},
        {"line_width", .22}, {"support_line_width", .22}, {"tree_support_wall_count", 1}, {"tree_support_tip_diameter", .22},
        {"support_angle", 90}, {"raft_first_layer_density", 60}, {"raft_layers", 0}, {"layer_change_gcode", "G92 E0\n"},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    const SupportParameters params(object);
    const TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const auto rectangle = [shift](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0 + shift), Point::new_scale(x1, y0 + shift), Point::new_scale(x1, y1 + shift),
            Point::new_scale(x0, y1 + shift)})};
    };
    const auto disc = [shift](double x, double y, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, y + shift));
        return Polygons{std::move(circle)};
    };
    Polygons lone;
    for (const double x : {-1., -.5, 0., .5, 1.})
        append(lone, disc(x, 1.26, .45));
    SupportGeneratorLayerStorage storage;
    auto &lower = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, 0);
    auto &upper = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, 1);
    lower.polygons = upper.polygons = rectangle(-3., -3., 3., 3.);
    lower.inner_trees = union_(union_(rectangle(-1.5, .21, 1.5, .81), disc(-1.5, .51, .3)), disc(1.5, .51, .3));
    lower.lone_feet = union_(lone);
    upper.solid_polygons = rectangle(-1.19805, 1.00608, 1.19805, 1.32608);
    SupportGeneratorLayersPtr layers{&lower, &upper};
    const SupportGeneratorLayersPtr none;
    generate_support_layers(object, none, none, none, layers, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, none, layers, none, none);
    REQUIRE(object.support_layers().size() == 2);
    float narrowest = 1.f;
    for_each_extrusion_path(object.support_layers().back()->support_fills,
        [&narrowest](const ExtrusionPath &path) { narrowest = std::min(narrowest, path.width); });
    REQUIRE(narrowest < .2f);
    CHECK(floating_support_islands(object, scaled<double>(1.) * params.support_material_flow.scaled_width()).empty());
}

TEST_CASE("Organic first layers hold the foot of a tree by the roof they print beside it", "[TreeSupport][Organic][Interface][Regression]")
{
    // A first layer 90 % dense around a roof of two parts printed on it in loops, which leave between them a strip of
    // the flange narrower than a line: the flange prints nothing in it, and the loops of the roof hold all of it. The
    // foot of a tree beside the end of the strip reaches into it with its cover, see organic_fill_first_layer(): the
    // roof holds what lies there, so the foot is not printed apart, with no ring of its own, and its tree stands on
    // what is printed. So it is with the roof laid as a top contact, and as a base interface, which prints lines: as
    // dense as a roof prints no loop apart, they hold the strip as the loops do.
    struct Case { double shift; int as; }; // the roof as 0: an interface, 1: a top contact, 2: a base interface
    const Case c = GENERATE(Case{ 0., 0 }, Case{ .05, 0 }, Case{ .1, 0 }, Case{ .15, 0 }, Case{ 0., 1 }, Case{ 0., 2 });
    const double shift = c.shift;
    CAPTURE(shift, c.as);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_base_pattern", "default"}, {"support_on_build_plate_only", 1},
        {"nozzle_diameter", "0.2"}, {"min_layer_height", "0.02"}, {"initial_layer_line_width", .22},
        {"initial_layer_print_height", .1}, {"layer_height", .1}, {"line_width", .22}, {"support_line_width", .22},
        {"tree_support_wall_count", 1}, {"tree_support_tip_diameter", .22}, {"support_angle", 90},
        {"raft_first_layer_density", 90}, {"raft_layers", 0}, {"support_interface_top_layers", 2},
        {"support_interface_pattern", "concentric"}, {"support_interface_spacing", .2},
        {"layer_change_gcode", "G92 E0\n"}, {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    if (c.as == 2)
        settings.set_deserialize_strict({{"support_interface_spacing", 0.}});
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    const SupportParameters params(object);
    const TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const auto rectangle = [shift](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0 + shift), Point::new_scale(x1, y0 + shift),
            Point::new_scale(x1, y1 + shift), Point::new_scale(x0, y1 + shift)})};
    };
    // The strip runs from x = 1.5 mm to 1.62 mm, narrower than a line, the foot below its lower end.
    const Polygons roof = union_(rectangle(.5, -1., 1.5, 1.), rectangle(1.62, -1., 2.6, 1.));
    Polygon        foot = make_circle_num_segments(scale_(.35), 64);
    foot.translate(Point::new_scale(1.56, -1.5 + shift));
    SupportGeneratorLayerStorage storage;
    auto &base = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, 0);
    // The trees lay a base interface as an interface layer too.
    auto &top = TreeSupport3D::layer_allocate(storage,
        c.as == 1 ? SupporLayerType::TopContact : SupporLayerType::TopInterface, sp, tree, 0);
    base.polygons    = diff(rectangle(-3., -3., 3., 3.), roof);
    base.inner_trees = {foot};
    top.polygons     = roof;
    SupportGeneratorLayersPtr bases{&base}, tops, interfaces, base_interfaces;
    (c.as == 1 ? tops : c.as == 2 ? base_interfaces : interfaces).push_back(&top);
    const SupportGeneratorLayersPtr none;
    generate_support_layers(object, none, none, tops, bases, interfaces, base_interfaces);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, tops, bases,
        interfaces, base_interfaces);
    REQUIRE(object.support_layers().size() == 1);
    // What the paths printed hold, see bead_reach(): a bead as narrow as a tree prints touching one of them.
    const double width = params.support_material_flow.width();
    const double bead  = std::min(width, .85 * .2);
    const Polygons around = offset(Polygons{foot}, scaled<float>(.3));
    Polygons       held;
    bool           roof_printed = false;
    size_t         rings        = 0;
    // A base interface prints with the role of the base, within the roof.
    const Polygons roof_area = offset(roof, scaled<float>(.01));
    for_each_extrusion_path(object.support_layers().front()->support_fills, [&](const ExtrusionPath &path) {
        const Polyline axis = path.as_polyline();
        roof_printed = roof_printed || path.role() == erSupportMaterialInterface ||
            (c.as == 2 && diff_pl(Polylines{axis}, roof_area).empty());
        if (path.length() >= .25 * scale_(std::min(double(path.width), width)))
            append(held, offset(axis, float(scale_(.5 * (path.width + bead)) + 2 * SCALED_EPSILON), jtRound,
                scale_(.005), etOpenRound));
        if ((axis.first_point() - axis.last_point()).cast<double>().norm() < scale_(.1) &&
            diff_pl(Polylines{axis}, around).empty())
            ++ rings;
    });
    REQUIRE(roof_printed);
    // What is printed holds the strip as far as the cover of the foot reaches into it, see organic_fill_first_layer().
    const double   cover = std::max(.5 * (unscaled(organic_base_span(object)) + width), 1.5 * width);
    const Polygons strip = intersection(rectangle(1.5, -1., 1.62, 1.), offset(Polygons{foot}, scaled<float>(cover)));
    REQUIRE_FALSE(strip.empty());
    REQUIRE(offset(diff(strip, held), - float(scale_(.005))).empty());
    CHECK(rings == 0);
    double unheld = 0.;
    for (const Polygon &loop : offset(Polygons{foot}, - float(scale_(.5 * width))))
        for (const Polyline &piece : diff_pl(Polylines{loop.split_at_first_point()}, held))
            unheld += unscaled(piece.length());
    CHECK(unheld < .005);
}

// Far off the support the tests below lay by hand, the model holds nothing of it up.
static void organic_far_model(Print &print, Model &model, DynamicPrintConfig settings)
{
    settings.set_deserialize_strict({{"layer_change_gcode", "G92 E0\n"},
        {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    TriangleMesh mesh = make_cube(1., 1., 4.), other = mesh;
    mesh.translate(-20.5f, -.5f, 0.f);
    other.translate(19.5f, -.5f, 0.f);
    mesh.merge(other);
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    REQUIRE(print.validate().string.empty());
    print.get_object(0)->slice();
}

static Polygons organic_rectangle(double x0, double y0, double x1, double y1)
{
    return Polygons{Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
        Point::new_scale(x0, y1)})};
}

// The beads of a hollow body with a dense base interface of its own material: lines wide along the left half of the
// outline, and as the disc of a tip beside the body. The layers above the interface are inset, in lines.
struct OrganicNarrowInterface
{
    double    width;
    Polygons  disc, tip, band;
    // The middles of the beads of the layer of the interface and of the layer above, and what the first ones cover.
    Polylines axes, above;
    Polygons  material;
    // The trees inside the body on the layer of the interface.
    Polygons  trees;
};

static OrganicNarrowInterface organic_narrow_interface(const double lines, const double angle, const double inset,
    const int walls)
{
    using namespace organic_tdd;
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_interface_spacing", 0.}, {"support_interface_pattern", "rectilinear"}, {"support_angle", angle},
        {"support_filament", 0}, {"support_interface_filament", 0}, {"tree_support_wall_count", walls}});
    Model model;
    Print print;
    organic_far_model(print, model, settings);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    SupportParameters params(object);
    TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    OrganicNarrowInterface out;
    out.width = params.support_material_flow.width();
    out.disc  = {make_circle_num_segments(scale_(4.), 256)};
    out.tip   = {make_circle_num_segments(scale_(out.width), 64)};
    out.tip.front().translate(Point::new_scale(6., 0.));
    out.band  = intersection(diff(out.disc, offset(out.disc, - float(scale_(lines * out.width)))),
        organic_rectangle(-5., -5., 0., 5.));
    SupportGeneratorLayerStorage storage;
    const size_t                 count = 6, roof_layer = 3;
    SupportGeneratorLayersPtr    bases, interface_of(count, nullptr);
    std::vector<Polygons>        roofs(count), base_roofs(count);
    for (size_t i = 0; i < count; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = i > roof_layer ? offset(out.disc, - float(scale_(inset * out.width))) : out.disc;
        if (i < roof_layer)
            append(layer.polygons, out.tip);
        bases.push_back(&layer);
    }
    auto &roof = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopInterface, sp, tree, roof_layer);
    roof.polygons = out.band;
    append(roof.polygons, out.tip);
    interface_of[roof_layer] = &roof;
    roofs[roof_layer] = base_roofs[roof_layer] = roof.polygons;
    TreeSupport3D::organic_take_narrow_base_interfaces(bases, interface_of, roofs, base_roofs, tree.support_line_width);
    TreeSupport3D::organic_grow_trees_inside_hollow_bodies(bases, roofs, std::vector<Polygons>(count), tree,
        scaled<coord_t>(.235), params.first_layer_flow.scaled_width(), {}, {}, base_roofs,
        TreeSupport3D::organic_base_roof_angles(object, params));
    const SupportGeneratorLayersPtr none;
    SupportGeneratorLayersPtr       base_interfaces;
    if (! roof.polygons.empty())
        base_interfaces.push_back(&roof);
    generate_support_layers(object, none, none, none, bases, none, base_interfaces);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, none, bases, none,
        base_interfaces);
    for (const Bead &bead : path_beads(object))
        if (std::abs(bead.z - bases[roof_layer]->print_z) <= geometry_tolerance) {
            out.axes.emplace_back(Polyline({bead.a, bead.b}));
            append(out.material, footprint(bead));
        } else if (std::abs(bead.z - bases[roof_layer + 1]->print_z) <= geometry_tolerance)
            out.above.emplace_back(Polyline({bead.a, bead.b}));
    out.material = union_(out.material);
    out.trees    = bases[roof_layer]->inner_trees;
    return out;
}

static double organic_length(const Polylines &lines)
{
    double length = 0.;
    for (const Polyline &line : lines)
        length += unscaled(line.length());
    return length;
}

TEST_CASE("Organic hollow bodies print the narrow parts of a base interface with their walls", "[TreeSupport][Organic][Interface][Regression]")
{
    // Lines across a band a few lines wide would be dashes breaking the wall: the wall runs on through it, and beads
    // along it fill what it leaves, where at least a line wide: a thinner strip would print as crumbs. A wide
    // interface prints its lines, up to the outline.
    const double lines = GENERATE(1.8, 2.2, 3., 9.);
    const double angle = GENERATE(0., 45.);
    const int    walls = GENERATE(1, 2);
    CAPTURE(lines, angle, walls);
    const OrganicNarrowInterface printed = organic_narrow_interface(lines, angle, 0., walls);
    REQUIRE_FALSE(printed.axes.empty());
    const double width = printed.width;
    // What of the middle of the wall round a part no bead runs along, in millimetres.
    const auto broken = [&printed, width](const Polygons &part) {
        return organic_length(diff_pl(to_polylines(offset(part, - float(scale_(.5 * width)))),
            offset(printed.axes, float(scale_(.1 * width)))));
    };
    CHECK(broken(printed.tip) < .1);
    // The beads in the band beside the wall: the lines of a wide one run across it.
    double across = 0., along = 0.;
    for (const Polyline &axis : intersection_pl(printed.axes, intersection(printed.band,
             offset(printed.disc, - float(scale_(.75 * width)))))) {
        const Vec2d way = (axis.last_point() - axis.first_point()).cast<double>();
        const Vec2d out = axis.first_point().cast<double>().normalized();
        (std::abs(way.dot(out)) > .7 * way.norm() ? across : along) += unscaled(way.norm());
    }
    const Polygons inside = intersection(offset(printed.band, - float(scale_(.1 * width))),
        organic_rectangle(-5., -5., -.5, 5.));
    if (lines > 2.)
        CHECK(area(diff(inside, printed.material)) < .1 * area(inside));
    else if (walls == 1)
        CHECK(across + along < .1);
    // Nor is any of it printed twice.
    const double laid = organic_length(intersection_pl(printed.axes, printed.band)) * width;
    CHECK(laid < 1.15 * area(printed.band) * SCALING_FACTOR * SCALING_FACTOR);
    if (lines < 4.) {
        CHECK(broken(printed.disc) < .1);
        CHECK(across < .05 * (across + along) + .1);
    } else
        CHECK(across > .3 * (across + along));
}

TEST_CASE("Organic hollow bodies hold the walls over the narrow parts of a base interface", "[TreeSupport][Organic][Interface][Regression]")
{
    // The wall of the layer above lies two lines farther in than the wall that takes the band. A band three lines wide
    // is filled under it; of a band 1.9 lines wide the wall leaves less than a line, which prints nothing: the trees
    // inside the body take it for nothing too and hold the wall.
    const double lines = GENERATE(1.9, 3.);
    CAPTURE(lines);
    const OrganicNarrowInterface printed = organic_narrow_interface(lines, 0., 2., 1);
    const Polylines wall = intersection_pl(printed.above, organic_rectangle(-5., -5., -.5, 5.));
    REQUIRE(organic_length(wall) > 8.);
    CHECK(organic_length(diff_pl(wall, offset(printed.material, float(scale_(.51 * printed.width))))) < .5);
    // No tree stands in what is filled.
    if (lines > 2.)
        CHECK(area(intersection(printed.trees, printed.band)) < .01 * area(printed.band));
}

TEST_CASE("Organic inner trees go on beside a small solid part of a narrow base interface", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A tree under a small roof leans toward the wall of its body and ends in it. On two layers of its way a plate lies
    // before it, what the walls leave of a base interface given to the body. On its next move the plate would leave
    // less of the tree than prints, but not where it stands. The plate is no wall for it to end in: it goes on beside.
    const double lines = GENERATE(1.15, 1.25);
    const size_t plate = GENERATE(size_t(10), size_t(12));
    CAPTURE(lines, plate);
    DynamicPrintConfig settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"tree_support_tip_diameter", .4}});
    Model model;
    Print print;
    organic_far_model(print, model, settings);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters params(object);
    const TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object},
        object.slicing_parameters()};
    const double   width = unscaled(tree.support_line_width);
    const size_t   count = 20, top = 16;
    const Polygons body  = organic_rectangle(-5., -5., 5., 5.);
    // The inner trees by layer, with a plate over the layers plate and the one below it.
    const auto grow = [&](const Polygons &solid) {
        SupportGeneratorLayerStorage storage;
        SupportGeneratorLayersPtr    bases;
        std::vector<Polygons>        roofs(count), trees;
        for (size_t i = 0; i < count; ++ i) {
            auto &layer =
                TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, object.slicing_parameters(), tree, i);
            layer.polygons = body;
            if (i == plate || i + 1 == plate)
                layer.narrow_interface = solid;
            bases.push_back(&layer);
        }
        roofs[top] = {make_circle_num_segments(scale_(.3), 32)};
        roofs[top].front().translate(Point::new_scale(3.9, 0.));
        TreeSupport3D::organic_grow_trees_inside_hollow_bodies(bases, roofs, std::vector<Polygons>(count), tree,
            scaled<coord_t>(.235), params.first_layer_flow.scaled_width());
        for (const SupportGeneratorLayer *layer : bases)
            trees.push_back(layer->inner_trees);
        return trees;
    };
    const Polygons free = grow({})[plate + 1];
    REQUIRE_FALSE(free.empty());
    const double x = unscaled<double>(get_extents(free).min.x()) + lines * width;
    REQUIRE(x + 2. * width < 5. - width);
    const std::vector<Polygons> trees = grow(organic_rectangle(x, -.8, x + 2. * width, .8));
    const Polygons walls = diff(body, offset(body, - float(scale_(width))));
    REQUIRE_FALSE(trees[plate + 1].empty());
    for (size_t i = 1; i <= plate + 1; ++ i) {
        const Polygons below = offset(union_(trees[i - 1], walls), float(scale_(.3 * width)));
        for (const ExPolygon &part : union_ex(trees[i])) {
            CAPTURE(i);
            CHECK_FALSE(intersection(to_polygons(part), below).empty());
        }
    }
}

TEST_CASE("Organic hollow supports print the base interface under a narrow contact along it", "[TreeSupport][Organic][Interface][Material][Regression]")
{
    using namespace organic_tdd;
    // A ledge 8 mm long and 0.8 mm, some four lines, wide with interfaces of a filament of their own: whichever way
    // their lines run, the base under them prints beads along the ledge, not dashes across it.
    const bool along_x = GENERATE(false, true);
    CAPTURE(along_x);
    const Contact ledge{50., 100., along_x ? 8. : .8, along_x ? .8 : 8.};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_filament", 1}, {"support_interface_filament", 2},
        {"support_interface_top_layers", 2}, {"support_interface_spacing", 0.}, {"support_angle", 0.},
        {"tree_support_tip_diameter", .6},
        {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    Print print;
    const std::vector<Bead> beads = process({"narrow_ledge", {ledge}}, "default", print, &overrides);
    double lowest = std::numeric_limits<double>::max();
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface)
            lowest = std::min(lowest, bead.z - bead.height);
    double along = 0., across = 0.;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterial && std::abs(bead.z - lowest) < geometry_tolerance) {
            const Point way = bead.b - bead.a;
            along += unscaled(double(std::abs(along_x ? way.x() : way.y())));
            across += unscaled(double(std::abs(along_x ? way.y() : way.x())));
        }
    CAPTURE(along, across);
    CHECK(along > 2. * 8.);
    CHECK(across < .4 * along);
}

TEST_CASE("Organic hollow bodies leave the narrow base interfaces on a raft to it", "[TreeSupport][Organic][Interface][Raft][Regression]")
{
    // A strip of a base interface two lines wide beside a body, on the top layer of a raft, which is laid under its
    // interfaces, and on the layer over it: the body takes the upper one only. Without a raft, the layer on the bed
    // keeps its interface.
    const bool raft = GENERATE(false, true);
    CAPTURE(raft);
    // The top of the raft, or of the first layer.
    const double          bottom = raft ? .3 : 0.;
    const Polygons        strip  = organic_rectangle(4., 0., 4.8, 4.);
    SupportGeneratorLayer body[2], roof[2];
    std::vector<Polygons> roofs(2, strip), base_roofs(2, strip);
    for (int i = 0; i < 2; ++ i) {
        body[i].layer_type = SupporLayerType::Base;
        roof[i].layer_type = SupporLayerType::TopInterface;
        for (SupportGeneratorLayer *layer : { &body[i], &roof[i] }) {
            layer->bottom_z = bottom + .2 * i;
            layer->height   = .2;
            layer->print_z  = layer->bottom_z + layer->height;
        }
        body[i].polygons = organic_rectangle(0., 0., 4., 4.);
        roof[i].polygons = strip;
    }
    TreeSupport3D::organic_take_narrow_base_interfaces({ &body[0], &body[1] }, { &roof[0], &roof[1] }, roofs,
        base_roofs, scaled<coord_t>(.4), raft ? .5 : 0.);
    const auto mm2 = [](const Polygons &polygons) { return unscaled(unscaled(area(polygons))); };
    CHECK_THAT(mm2(roof[0].polygons), Catch::Matchers::WithinAbs(3.2, 1e-3));
    CHECK_THAT(mm2(body[0].polygons), Catch::Matchers::WithinAbs(16., 1e-3));
    CHECK(body[0].narrow_interface.empty());
    CHECK(roof[1].polygons.empty());
    CHECK_THAT(mm2(body[1].polygons), Catch::Matchers::WithinAbs(19.2, 1e-3));
    CHECK_THAT(mm2(body[1].narrow_interface), Catch::Matchers::WithinAbs(3.2, 1e-3));
}

TEST_CASE("Organic base interfaces bridging from body to body keep their lines", "[TreeSupport][Organic][Interface][Regression]")
{
    // A strip of a base interface two lines wide across two bodies and the gap between them, and another one on a body
    // alone, which that body takes though it lies less than three lines off the gap. The bodies take all of the first
    // one where the gap is narrower than a line, and else what of it lies three lines off the gap.
    const double gap = GENERATE(.3, 1.);
    CAPTURE(gap);
    const Polygons bodies = union_(organic_rectangle(0., 0., 4., 6.), organic_rectangle(4. + gap, 0., 8. + gap, 6.));
    const Polygons across = organic_rectangle(1., 1., 7. + gap, 1.8), alone = organic_rectangle(1., 2.9, 3.9, 3.7);
    Polygons       strips = across;
    append(strips, alone);
    SupportGeneratorLayer body[2], roof;
    for (int i = 0; i < 2; ++ i) {
        body[i].layer_type = SupporLayerType::Base;
        body[i].bottom_z   = .2 * (i + 1);
        body[i].height     = .2;
        body[i].print_z    = body[i].bottom_z + body[i].height;
        body[i].polygons   = bodies;
    }
    body[1].polygons = diff(bodies, strips);
    roof.layer_type  = SupporLayerType::TopInterface;
    roof.bottom_z    = body[1].bottom_z;
    roof.height      = body[1].height;
    roof.print_z     = body[1].print_z;
    roof.polygons    = strips;
    std::vector<Polygons> roofs{Polygons(), strips}, base_roofs = roofs;
    TreeSupport3D::organic_take_narrow_base_interfaces({ &body[0], &body[1] }, { nullptr, &roof }, roofs, base_roofs,
        scaled<coord_t>(.4));
    const auto     mm2  = [](const Polygons &polygons) { return unscaled(unscaled(area(polygons))); };
    const Polygons left = gap < .4 ? Polygons() : organic_rectangle(2.8, 1., 5.2 + gap, 1.8);
    CHECK(roof.polygons.empty() == left.empty());
    CHECK(mm2(diff(roof.polygons, left)) < 1e-3);
    CHECK(mm2(diff(left, roof.polygons)) < 1e-3);
    CHECK_THAT(mm2(roofs[1]), Catch::Matchers::WithinAbs(mm2(left), 1e-3));
    CHECK_THAT(mm2(base_roofs[1]), Catch::Matchers::WithinAbs(mm2(left), 1e-3));
    CHECK_THAT(mm2(body[1].narrow_interface), Catch::Matchers::WithinAbs(mm2(strips) - mm2(left), 1e-3));
    CHECK(mm2(diff(alone, body[1].polygons)) < 1e-3);
}

TEST_CASE("Organic bodies do not widen under a neck narrower than a line the loop of a roof crosses from pad to pad", "[TreeSupport][Organic][Regression]")
{
    // Lines 0.4 mm wide at layers 0.2 mm high, and a roof printed in loops: two pads over two trunks 0.8 mm apart, and
    // between them a neck 0.38 mm wide, too narrow for a loop of its own. The fill takes the roof in by half its
    // spacing, 0.18 mm, which leaves the neck 0.02 mm wide, joined to both pads, and its loop crosses the gap along it
    // from pad to pad, no farther than the base bridges: the bodies do not widen under the neck.
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_base_pattern", "default"}, {"support_on_build_plate_only", 1},
        {"nozzle_diameter", "0.4"}, {"initial_layer_line_width", .4}, {"initial_layer_print_height", .2},
        {"layer_height", .2}, {"line_width", .4}, {"support_line_width", .4}, {"raft_layers", 0},
        {"support_interface_top_layers", 2}, {"support_interface_pattern", "concentric"},
        {"support_interface_spacing", 0}});
    Model model;
    Print print;
    organic_far_model(print, model, settings);
    PrintObject &object = *print.get_object(0);
    const auto &sp = object.slicing_parameters();
    const SupportParameters params(object);
    const TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const Polygons roof = union_(union_(organic_rectangle(-2.5, -1., 0., 1.), organic_rectangle(.8, -1., 3.3, 1.)),
        organic_rectangle(0., -.19, .8, .19));
    // The fill prints a path along the neck from pad to pad.
    SupportGeneratorLayerStorage storage;
    auto &top = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopInterface, sp, tree, 5);
    top.polygons = roof;
    SupportGeneratorLayersPtr       interfaces{&top};
    const SupportGeneratorLayersPtr none;
    generate_support_layers(object, none, none, none, none, interfaces, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, none, none, none, none,
        interfaces, none);
    REQUIRE(object.support_layers().size() == 1);
    const Polygons neck   = organic_rectangle(.05, -.19, .75, .19);
    bool           across = false;
    for_each_extrusion_path(object.support_layers().front()->support_fills, [&](const ExtrusionPath &path) {
        if (path.role() == erSupportMaterialInterface)
            for (const Polyline &piece : intersection_pl(Polylines{path.as_polyline()}, neck))
                across = across || unscaled(piece.length()) > .69;
    });
    REQUIRE(across);
    // The layers below it, over trunks under the pads.
    const double   width  = .4;
    const Polygons trunks = union_(organic_rectangle(-3., -5., 0., 5.), organic_rectangle(.8, -5., 3.8, 5.));
    const size_t   num_layers = 20, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> layers(roof_layer);
    std::vector<Polygons>              roofs(num_layers), model_of(num_layers);
    roofs[roof_layer] = roof;
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < layers.size(); ++ i) {
        layers[i].bottom_z = .2 * double(i);
        layers[i].print_z  = layers[i].bottom_z + .2;
        layers[i].height   = .2;
        layers[i].polygons = trunks;
        bodies[i]          = &layers[i];
    }
    const double reach = .5 * (unscaled(organic_base_span(object)) + width);
    REQUIRE(diff(roof, offset(trunks, scaled<float>(reach))).empty());
    TreeSupport3D::organic_widen_bodies_under_roofs(bodies, roofs, model_of, {}, true, scaled<coord_t>(width),
        scaled<coord_t>(.4), scaled<coord_t>(std::tan(40. * PI / 180.) * .2), scaled<coord_t>(reach));
    CHECK(intersection(layers.back().polygons, organic_rectangle(.05, -.39, .75, .39)).empty());
}

TEST_CASE("Organic trees inside hollow bodies hold nothing under a Spiral Inset contact too small to print", "[TreeSupport][Organic][Regression]")
{
    // Lines 0.42 mm wide at layers 0.12 mm high, and a contact printed as a Spiral Inset with 0.5 mm between its lines:
    // an island of it inside a hollow body, 0.4 by 0.64 mm, narrower than a line, or 0.46 by 0.52 mm, wider than one.
    // Taken in by half the spacing of the fill, the first is a loop 0.5 mm round, which the spiral clips 0.45 mm off,
    // and the dot left is not printed; the second is a loop 0.38 mm round, which the spiral clips off whole, and its
    // outline, clipped by 0.06 mm at its seam, is shorter than a line, which the fill leaves out too. No tree grows
    // under either.
    const bool wide = GENERATE(false, true);
    CAPTURE(wide);
    DynamicPrintConfig settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"nozzle_diameter", "0.4"}, {"line_width", .42},
        {"initial_layer_line_width", .42}, {"outer_wall_line_width", .42}, {"inner_wall_line_width", .42},
        {"support_line_width", .42}, {"layer_height", .12}, {"initial_layer_print_height", .12},
        {"max_layer_height", .3}, {"tree_support_wall_count", 1}, {"tree_support_tip_diameter", .8},
        {"support_interface_pattern", "spiralinset"}, {"support_interface_spacing", .5}});
    Model model;
    Print print;
    organic_far_model(print, model, settings);
    PrintObject &object = *print.get_object(0);
    const auto &sp = object.slicing_parameters();
    const SupportParameters params(object);
    const TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    const Polygons body   = organic_rectangle(0., 0., 4., 10.);
    const Polygons island = wide ? organic_rectangle(.40, 4.74, .86, 5.26) : organic_rectangle(.52, 4.68, .92, 5.32);
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr    bases, tops;
    const size_t                 count = 14;
    for (size_t i = 0; i < count; ++ i) {
        auto &layer    = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = body;
        bases.push_back(&layer);
    }
    auto indexed = bases;
    indexed.push_back(nullptr);
    std::vector<Polygons> roofs(indexed.size()), masks(indexed.size());
    auto &roof    = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, count);
    roof.polygons = island;
    tops.push_back(&roof);
    roofs.back() = island;
    const double reach = .5 * (unscaled(organic_base_span(object)) + .42);
    TreeSupport3D::organic_grow_trees_inside_hollow_bodies(indexed, roofs, masks, tree, scaled<coord_t>(reach),
        params.first_layer_flow.scaled_width(), TreeSupport3D::organic_roof_angles(object, params), {}, {}, {}, {},
        TreeSupport3D::organic_roof_loop_clip(params));
    const SupportGeneratorLayersPtr none;
    auto raft = generate_raft_base(object, params, sp, tops, none, none, bases, storage);
    trim_support_layers_by_exclusion_volumes(object, raft, none, tops, bases, none, none);
    generate_support_layers(object, raft, none, tops, bases, none, none);
    generate_support_toolpaths(object.support_layers(), object.config(), params, sp, raft, none, tops, bases, none,
        none);
    // The contact prints nothing.
    const Polygons around = offset(island, scaled<float>(.05));
    bool           printed = false;
    for (const SupportLayer *layer : object.support_layers())
        if (std::abs(layer->print_z - roof.print_z) < EPSILON)
            for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
                printed = printed || (path.role() == erSupportMaterialInterface &&
                    ! intersection_pl(Polylines{path.as_polyline()}, around).empty());
            });
    REQUIRE_FALSE(printed);
    const Polygons near = offset(island, scaled<float>(reach));
    for (size_t i = 0; i < count; ++ i) {
        CAPTURE(i);
        CHECK(intersection(bases[i]->inner_trees, near).empty());
    }
}

TEST_CASE("Organic trees grow in both legs of a hollow body round a plate", "[TreeSupport][Organic][Regression]")
{
    // A hollow body round the end of a thin plate, two legs along it joined at the far end, with a small solid part in
    // the middle of each leg near its free end on the topmost layer. The outlines of the walls are cut near these, and
    // by its area an outline cut so may wind the other way: what is hollow under them would count as filled, and
    // nothing hold them.
    const double length = GENERATE(46., 54., 62.);
    CAPTURE(length);
    DynamicPrintConfig settings = organic_tdd::config("default");
    settings.set_deserialize_strict({{"nozzle_diameter", "0.4"}, {"line_width", .42},
        {"initial_layer_line_width", .42}, {"outer_wall_line_width", .42}, {"inner_wall_line_width", .42},
        {"support_line_width", .42}, {"layer_height", .2}, {"initial_layer_print_height", .2},
        {"max_layer_height", .3}, {"tree_support_wall_count", 1}, {"tree_support_tip_diameter", .8}});
    Model model;
    Print print;
    organic_far_model(print, model, settings);
    PrintObject &object = *print.get_object(0);
    const auto &sp = object.slicing_parameters();
    const SupportParameters params(object);
    const TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    // The sides away from the plate are uneven, as those of many branches grown together.
    Polygons solid{ organic_rectangle(0., 0., 13.9, length + 6.) };
    for (double y = 1.; y < length + 5.; y += 1.5)
        for (const double x : { .2, 13.7 })
            solid.push_back(make_circle_num_segments(scale_(1.), 32)), solid.back().translate(Point::new_scale(x, y));
    const Polygons body  = diff(union_(solid), organic_rectangle(6., -5., 7.9, length));
    const Polygons part  = union_(organic_rectangle(2.4, 2.4, 3.6, 3.6), organic_rectangle(10.3, 2.4, 11.5, 3.6));
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr    bases;
    const size_t                 count = 14;
    for (size_t i = 0; i < count; ++ i) {
        bases.push_back(&TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i));
        bases.back()->polygons = body;
    }
    bases.back()->solid_polygons = part;
    const std::vector<Polygons> none(count);
    TreeSupport3D::organic_grow_trees_inside_hollow_bodies(bases, none, none, tree,
        scaled<coord_t>(.5 * (unscaled(organic_base_span(object)) + .42)), params.first_layer_flow.scaled_width(),
        TreeSupport3D::organic_roof_angles(object, params));
    for (const ExPolygon &solid_part : union_ex(part))
        CHECK_FALSE(intersection(bases[count - 2]->inner_trees, to_polygons(solid_part)).empty());
}

TEST_CASE("Organic solid parts closed on themselves print as loops of paths", "[TreeSupport][Organic][Regression]")
{
    // A ring 0.28 mm across, which Arachne prints as one bead going round as wide as the ring: its ends meet, and the
    // solid part prints as a loop. The checks of the support toolpaths take each loop for one of non-empty paths.
    // Arachne prints the spiral in beads down to 85 % of the nozzle wide and leaves out features narrower than a
    // quarter of it, whatever min_bead_width and min_feature_size say, see concentric_walls().
    const auto settings = organic_tdd::config("default");
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, model, settings, nullptr, false);
    const PrintObject &object = *print.get_object(0);
    Polygon outer = make_circle_num_segments(scale_(2.), 128), inner = make_circle_num_segments(scale_(1.72), 128);
    inner.reverse();
    ExtrusionEntityCollection fills;
    organic_extrude_solid_fill(fills.entities, Polygons{outer, inner}, Flow(.4f, .2f, .4f), print.config(),
        object.config());
    size_t loops = 0;
    for (const ExtrusionEntity *entity : fills.entities)
        if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(entity)) {
            ++ loops;
            REQUIRE_FALSE(loop->paths.empty());
            for (const ExtrusionPath &path : loop->paths)
                CHECK(path.polyline.size() >= 2);
            CHECK(loop->paths.front().first_point() == loop->paths.back().last_point());
        }
    CHECK(loops >= 1);
}

TEST_CASE("Organic first layers with lone feet stop filling when the slicing is cancelled", "[TreeSupport][Organic][Regression]")
{
    // A first layer 60 % dense with lone feet beside a foot printed apart, as in "Organic first layers hold a narrow
    // bead beside a foot printed apart only by what it prints": the lone feet are checked island by island, which on a
    // plate of thousands of separate supports runs for seconds. Lines 20 % dense lie so far apart that every foot is
    // printed apart at once, with no foot checked: the layer is only filled, which on such a plate takes seconds too.
    const float density = GENERATE(.6f, .2f);
    CAPTURE(density);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"support_base_pattern", "default"}, {"support_on_build_plate_only", 1},
        {"nozzle_diameter", "0.2"}, {"min_layer_height", "0.02"}, {"initial_layer_line_width", .22},
        {"initial_layer_print_height", .1}, {"layer_height", .1}, {"line_width", .22}, {"support_line_width", .22},
        {"tree_support_wall_count", 1}, {"tree_support_tip_diameter", .22}, {"support_angle", 90},
        {"raft_first_layer_density", 60}, {"raft_layers", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 4.)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const SupportParameters params(object);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1)})};
    };
    Polygons lone;
    for (const double x : {-1., -.5, 0., .5, 1.}) {
        Polygon circle = make_circle_num_segments(scale_(.45), 64);
        circle.translate(Point::new_scale(x, 1.26));
        lone.emplace_back(std::move(circle));
    }
    // Filled on its own: generate_support_toolpaths() stops before it comes to the layer.
    const std::unique_ptr<Fill> filler(Fill::new_from_type(ipRectilinear));
    filler->set_bounding_box(BoundingBox(Point::new_scale(-10., -10.), Point::new_scale(10., 10.)));
    filler->angle           = float(Geometry::deg2rad(object.config().support_angle.value + 90.));
    filler->spacing         = params.first_layer_flow.spacing();
    filler->link_max_length = 0;
    ExtrusionEntityCollection paths;
    const auto fill = [&] {
        organic_fill_first_layer(paths.entities, rectangle(-3., -3., 3., 3.), rectangle(-1.5, .21, 1.5, .81),
            union_(lone), filler.get(), density, ExtrusionRole::erSupportMaterial, params.first_layer_flow, params,
            object);
    };
    print.cancel();
    CHECK_THROWS_AS(fill(), CanceledException);
    CHECK(paths.empty());
    print.restart();
    fill();
    CHECK_FALSE(paths.empty());
}

TEST_CASE("Support toolpaths stop at the next layer when the slicing is cancelled",
    "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    // A trunk on the bed or through a raft, its base printed in lines, which nothing but the loops over the layers
    // checks for cancelling: the GUI waits for the slicing to stop, and at thin layers the toolpaths take seconds.
    // Cancelled before them, no layer gets any, those of the raft neither.
    const int  raft_layers = GENERATE(0, 4);
    const bool cancelled   = GENERATE(false, true);
    CAPTURE(raft_layers, cancelled);
    DynamicPrintConfig settings = config("rectilinear");
    settings.set_deserialize_strict({{"raft_layers", raft_layers}, {"layer_height", .1},
        {"initial_layer_print_height", .1}, {"printable_area", "-40x-40,40x-40,40x40,-40x40"}});
    TriangleMesh mesh = make_cube(1., 1., 4.);
    mesh.translate(-20.5f, -.5f, 0.f);
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    const auto &sp = object.slicing_parameters();
    const SupportParameters params(object);
    const TreeSupport3D::TreeSupportSettings tree{TreeSupport3D::TreeSupportMeshGroupSettings{object}, sp};
    SupportGeneratorLayerStorage storage;
    SupportGeneratorLayersPtr bases, tops, raft;
    const SupportGeneratorLayersPtr none;
    const size_t count = tree.raft_layers.size() + 4;
    for (size_t i = 0; i < count; ++ i) {
        auto &layer = TreeSupport3D::layer_allocate(storage, SupporLayerType::Base, sp, tree, i);
        layer.polygons = { make_circle_num_segments(scale_(2.6), 64) };
        bases.push_back(&layer);
    }
    if (raft_layers > 0) {
        size_t contact = tree.raft_layers.size() - 1;
        while (contact > 0 && tree.raft_layers[contact] > sp.raft_contact_top_z + EPSILON)
            -- contact;
        auto &roof = TreeSupport3D::layer_allocate(storage, SupporLayerType::TopContact, sp, tree, contact);
        roof.polygons = offset(to_polygons(object.layers().front()->lslices), scale_(1.));
        tops.push_back(&roof);
        raft = generate_raft_base(object, params, sp, tops, none, none, bases, storage);
        REQUIRE(raft.size() >= 2);
    }
    generate_support_layers(object, raft, none, tops, bases, none, none);
    REQUIRE(object.support_layers().size() == count);
    const auto generate = [&] {
        generate_support_toolpaths(object.support_layers(), object.config(), params, sp, raft, none, tops, bases, none,
            none);
    };
    if (cancelled) {
        print.cancel();
        CHECK_THROWS_AS(generate(), CanceledException);
    } else
        generate();
    for (const SupportLayer *layer : object.support_layers()) {
        CAPTURE(layer->print_z);
        CHECK(layer->support_fills.empty() == cancelled);
        if (cancelled)
            CHECK(layer->support_islands.empty());
    }
    // A hollow base marks its second walls before them, several layers at once, each asking whether to stop.
    std::atomic<size_t> asked = 0;
    organic_mark_double_walls(bases, params, [&asked] { ++ asked; });
    CHECK(asked == bases.size());
}

TEST_CASE("Organic interfaces stop anchoring what hangs over them when the slicing is cancelled",
    "[TreeSupport][Organic][Regression]")
{
    using namespace organic_tdd;
    // A thin root over a bottom interface printing nothing under it, which gets an anchor there: none once cancelled.
    auto settings = config("default");
    settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
        {"support_interface_bottom_layers", 1}, {"support_on_build_plate_only", 0}, {"support_bottom_z_distance", .1}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., .1)}, print, model, settings, nullptr, false);
    PrintObject &object = *print.get_object(0);
    object.slice();
    SupportParameters params(object);
    params.support_material_interface_flow = Flow(.4f, .1f, .4f);
    SupportLayer &lower = *object.add_support_layer(0, 0, .1, .4);
    SupportLayer &upper = *object.add_support_layer(1, 1, .1, .5);
    const Flow base(.2f, .1f, .2f);
    extrusion_entities_append_paths(upper.support_fills.entities,
        Polylines{make_circle_num_segments(scale_(.12), 64).split_at_first_point()}, erSupportMaterial,
        base.mm3_per_mm(), base.width(), base.height());
    std::vector<SupportGeneratorLayer> interfaces(1);
    interfaces.front().layer_type = SupporLayerType::BottomInterface;
    interfaces.front().print_z    = .4;
    interfaces.front().height     = .1;
    interfaces.front().polygons   = {make_circle_num_segments(scale_(.6), 64)};
    print.cancel();
    CHECK_THROWS_AS(organic_anchor_interfaces({&lower, &upper}, interfaces, params), CanceledException);
    CHECK(lower.support_fills.empty());
    print.restart();
    organic_anchor_interfaces({&lower, &upper}, interfaces, params);
    CHECK_FALSE(lower.support_fills.empty());
}

TEST_CASE("Organic solid first layers fill across inner tree feet without ring boundaries", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    const int raft = GENERATE(0, 3);
    const double width = GENERATE(.22, .4);
    CAPTURE(raft, width);
    const auto beads = check_inner_tree_footing(raft, width, 100, Vec2d::Zero(), false, 2);
    REQUIRE_FALSE(beads.empty());
    const double first_z = beads.front().z;
    // The body perimeter lies 8 mm from the centre. Inside it, the solid first
    // layer must carry the tree with uninterrupted rectilinear fill.
    const Polygons centre{make_circle_num_segments(scale_(1.5), 64)};
    double fill_length = 0., off_axis_length = 0.;
    for (const Bead &bead : beads)
        if (std::abs(bead.z - first_z) <= geometry_tolerance &&
            !intersection_pl(Polylines{Polyline{bead.a, bead.b}}, centre).empty()) {
            const double dx = unscaled<double>(bead.b.x() - bead.a.x());
            const double dy = unscaled<double>(bead.b.y() - bead.a.y());
            fill_length += std::hypot(dx, dy);
            if (std::min(std::abs(dx), std::abs(dy)) > geometry_tolerance)
                off_axis_length += std::hypot(dx, dy);
        }
    CHECK(fill_length > width);
    CHECK(off_axis_length < geometry_tolerance);
}

TEST_CASE("Organic roof loads stand on trees inside the trunk wherever they grow", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // A load 0.9 mm across over the middle of a hole 3 mm across in a trunk, the hole of a ring as branches merging around it
    // leave, where the trees grow as in the rest of the inside: under the load they stand in the hole on every layer, with
    // an interface on all of the ring on one of them too, and with tips wider than the trunk diameter, which two nozzles
    // allow, down to the bed, also where the first layer prints lines twice as wide as the tips with no expansion. And a
    // load beside the axis of a trunk with no hole, its tips no wider than a line, as some profiles set them, too thin to
    // print a loop of their own.
    const std::string variant = GENERATE("ring", "ring contact", "wide tips", "wide first layer", "thin tips");
    CAPTURE(variant);
    CylinderExtras extras;
    if (variant != "thin tips")
        extras.hole = 1.5;
    if (variant == "ring contact")
        extras.ring_contact = 20;
    if (variant == "thin tips")
        extras.overrides.set_deserialize_strict({{"tree_support_tip_diameter", line_width}});
    double width = line_width;
    if (variant == "wide tips" || variant == "wide first layer") {
        // Lines 0.82 mm wide from a 0.8 mm nozzle and an interface from a 0.2 mm one: tips 0.82 mm across and a trunk
        // diameter of 1 mm pass the check of the branch diameter against the narrower line.
        width          = 0.82;
        extras.on_bed  = true;
        extras.overrides.set_deserialize_strict({{"nozzle_diameter", "0.8,0.2"}, {"filament_diameter", "1.75,1.75"}, {"support_line_width", "102.5%"},
            {"support_filament", 1}, {"support_interface_filament", 2}, {"tree_support_tip_diameter", 0.82},
            {"tree_support_branch_diameter_organic", 1}, {"tree_support_trunk_diameter", 1}});
        // The fixture leaves the first layer as it is, as generate_raft_base() does with no expansion.
        if (variant == "wide first layer")
            extras.overrides.set_deserialize_strict({{"initial_layer_line_width", 1.6}});
    }
    const auto beads = cylinder_paths("default", false, true, "rectilinear", false, extras);
    const auto layers = slices(beads);
    REQUIRE(layers.size() == 50);
    const double lowest_interface_z = (extras.on_bed ? first_layer_height : 1.) + 24 * layer_height;
    // The middle of the hole, or the inside of the trunk a line and a half off its wall.
    const Polygons core{extras.hole > 0. ? make_circle_num_segments(scale_(extras.hole - width), 256) :
                                           make_circle_num_segments(scale_(4. - 2.5 * line_width), 256)};
    bool grown = false;
    for (const Slice &layer : layers)
        if (layer.z < lowest_interface_z - geometry_tolerance) {
            const bool held = ! intersection(layer.material, core).empty();
            grown = grown || held;
            if (extras.hole > 0.) {
                CAPTURE(layer.z);
                CHECK(held);
            }
        }
    CHECK(grown);
}

TEST_CASE("Organic walls in a hollow trunk lie the same whatever filament prints a contact inside it", "[TreeSupport][Organic][Material][Regression]")
{
    using namespace organic_tdd;
    // A contact right under the model inside a hollow trunk, or over the wall round a hole of it: the walls of the
    // trunk go over to its filament where they run under it, and none runs round it, as the trees inside the trunk are
    // grown for no such wall. Nor do the trunk and the trees in the hole keep farther off a contact of another
    // filament.
    const bool hole = GENERATE(false, true);
    CAPTURE(hole);
    const auto printed = [hole](const int interface_filament) {
        CylinderExtras extras;
        if (hole) {
            extras.hole         = 1.5;
            extras.side_contact = true;
        }
        extras.overrides.set_deserialize_strict({{"support_top_z_distance", 0}, {"support_interface_top_layers", 1},
            {"nozzle_diameter", "0.2,0.2"}, {"filament_diameter", "1.75,1.75"}, {"support_filament", 1},
            {"support_interface_filament", interface_filament}});
        return cylinder_paths("default", false, true, "rectilinear", false, extras);
    };
    const std::vector<Bead> own = printed(1), other = printed(2);
    REQUIRE(own.size() > 0);
    REQUIRE(other.size() == own.size());
    size_t differing = 0;
    for (size_t i = 0; i < own.size(); ++ i)
        if (own[i].a != other[i].a || own[i].b != other[i].b || own[i].z != other[i].z ||
            own[i].width != other[i].width || own[i].role != other[i].role)
            ++ differing;
    CHECK(differing == 0);
}

TEST_CASE("Organic support irons what its contact prints, over gaps narrower than a line between its parts too", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A contact in two parts 0.2 mm apart, closer than a line, on top of the trunk, ironed: the interface prints over
    // the gap between them as over the parts, and the iron passes over the gap as well (0). With the flow of the
    // interface set to nothing, it prints nothing, and nothing is ironed (1).
    const int kind = GENERATE(0, 1);
    CAPTURE(kind);
    const auto box = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const double   spacing = .1;
    CylinderExtras extras;
    extras.contact = { box(1., -.8, 2., .8), box(2.2, -.8, 3.2, .8) };
    extras.overrides.set_deserialize_strict({{"support_ironing", 1}, {"support_ironing_spacing", spacing}});
    if (kind == 1)
        extras.overrides.set_deserialize_strict({{"set_other_flow_ratios", 1}, {"support_interface_flow_ratio", 0}});
    const auto   beads = cylinder_paths("default", false, true, "rectilinear", false, extras);
    const double z     = 1. + 25 * layer_height;
    Polygons     printed;
    std::vector<Bead> ironing;
    for (const Bead &bead : beads)
        if (std::abs(bead.z - z) <= geometry_tolerance) {
            if (bead.role == erSupportMaterialInterface)
                append(printed, footprint(bead));
            else if (bead.role == erIroning)
                ironing.push_back(bead);
        }
    REQUIRE_FALSE(printed.empty());
    if (kind == 1) {
        CHECK(ironing.empty());
        return;
    }
    REQUIRE_FALSE(ironing.empty());
    printed = union_(printed);
    // The iron passes over the interface only, and within half its spacing of every point of the gap.
    Polylines axes;
    Polygons  ironed;
    for (Bead bead : ironing) {
        axes.emplace_back(Polyline({ bead.a, bead.b }));
        bead.width = spacing + 2. * geometry_tolerance;
        append(ironed, footprint(bead));
    }
    CHECK(diff_pl(axes, offset(printed, scaled<float>(geometry_tolerance))).empty());
    const Polylines gap{ Polyline({ Point::new_scale(2.1, -.5), Point::new_scale(2.1, .5) }) };
    CHECK(diff_pl(gap, printed).empty());
    CHECK(diff_pl(gap, union_(ironed)).empty());
}

TEST_CASE("Organic bodies do not widen over the model under a roof that lies on its bottom contact", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A pad half over a plate, so close that its lowest roof lies right over the layer of the bottom contact: the plate
    // under the contact holds that roof, and the bodies beside the plate widen under the other half of it only.
    Fixture      input{"roof_on_contact", {{54., 100., 6., 4., 2.26}}};
    TriangleMesh plate = make_cube(4., 8., 2.02);
    plate.translate(50.f, 96.f, 0.f);
    input.extra_solids.push_back(std::move(plate));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_on_build_plate_only", 0}, {"support_interface_bottom_layers", 1},
        {"tree_support_tip_diameter", .8}});
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    // Over the plate farther from its edge than the bodies beside it may reach in.
    const Polygons over{Polygon({Point::new_scale(50., 96.), Point::new_scale(53.4, 96.), Point::new_scale(53.4, 104.),
        Point::new_scale(50., 104.)})};
    double base = 0., roof = 0.;
    for (const Bead &bead : beads)
        if (bead.z > 2.02 + geometry_tolerance)
            (bead.role == erSupportMaterial ? base : roof) +=
                unscaled<double>(total_length(intersection_pl(Polylines{ Polyline({bead.a, bead.b}) }, over)));
    CAPTURE(base, roof);
    CHECK(roof > 50.);
    CHECK(base < .1 * roof);
}

TEST_CASE("Organic bodies hold the model beside a bottom interface where no interface is on top", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A plate over a pedestal, half over it and half beside it, held by bodies alone, those on the pedestal with a
    // bottom interface all the way up: right under the plate the ones beside it print as much as with no interface.
    const auto beside = [](const int bottom_layers) {
        DynamicPrintConfig settings = config("default");
        settings.set_deserialize_strict({{"layer_height", .1}, {"initial_layer_print_height", .1},
            {"support_top_z_distance", .1}, {"support_bottom_z_distance", .1}, {"support_interface_top_layers", 0},
            {"support_interface_bottom_layers", bottom_layers}, {"support_bottom_interface_spacing", .5},
            {"support_on_build_plate_only", 0}, {"tree_support_tip_diameter", .8}, {"tree_support_top_rate", 100},
            {"tree_support_branch_distance_organic", .5}});
        TriangleMesh mesh = make_cube(12., 24., 1.), plate = make_cube(4., 4., .5);
        mesh.translate(-12.f, -12.f, 0.f);
        plate.translate(-2.f, -2.f, 3.f);
        mesh.merge(plate);
        mesh.translate(100.f, 100.f, 0.f);
        Model model;
        Print print;
        init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
        print.process();
        // Of the mesh, centered on the object: the pedestal ends at 5 and the plate at 7.
        double length = 0., interface = 0.;
        for (const Bead &bead : path_beads(*print.get_object(0)))
            if (bead.z > 2.65) {
                const bool   beside = unscaled<double>(bead.a.x() + bead.b.x()) > 10.;
                const double bead_length = unscaled<double>((bead.b - bead.a).cast<double>().norm());
                (beside ? length : interface) += beside || bead.role == erSupportMaterialInterface ? bead_length : 0.;
            }
        return std::pair<double, double>(length, interface);
    };
    const auto [alone, no_interface]             = beside(0);
    const auto [over_interfaces, with_interface] = beside(20);
    CAPTURE(alone, no_interface, over_interfaces, with_interface);
    REQUIRE(no_interface == 0.);
    REQUIRE(with_interface > 10.);
    REQUIRE(alone > 10.);
    CHECK(over_interfaces > .8 * alone);
}

TEST_CASE("Organic bottom interfaces print right on the model where no support stands on the bed", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A pad over a plate its support stands on, with bottom interfaces of another filament than the base, one of them a
    // base interface: the lowest layers of all the support print the interface, and the base interface lies over them.
    const int only = GENERATE(1, 2);
    CAPTURE(only);
    Fixture      input{"bottom_interface_on_model", {{50., 100., 1., 1.}}};
    TriangleMesh plate = make_cube(10., 10., 2.02);
    plate.translate(45.f, 95.f, 0.f);
    input.extra_solids.push_back(std::move(plate));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_on_build_plate_only", 0}, {"support_interface_bottom_layers", only + 1},
        {"support_filament", 1}, {"support_interface_filament", 2}, {"filament_diameter", "1.75,1.75"},
        {"filament_colour", "#FF0000;#00FF00"}, {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    REQUIRE_FALSE(beads.empty());
    std::map<double, bool> interface_at;
    for (const Bead &bead : beads)
        interface_at[bead.z] |= bead.role == erSupportMaterialInterface;
    REQUIRE(interface_at.size() > 4);
    REQUIRE(interface_at.begin()->first > 2.02);
    int layer = 0;
    for (const auto &[z, interface] : interface_at) {
        if (layer > only)
            break;
        CAPTURE(z);
        CHECK(interface == (layer ++ < only));
    }
}

TEST_CASE("Organic narrow base interfaces print a wall over a bottom interface with none on top", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // A pad over a plate, held by a trunk some four lines wide that stands on the plate with a dense interface of
    // another filament and a base interface over it. Too narrow for lines of its own, the base interface prints as the
    // trunk does, a wall round it, not lines of one direction.
    Fixture      input{"narrow_bottom_base_interface", {{50., 100., 1., 1.}}};
    TriangleMesh plate = make_cube(10., 10., 2.02);
    plate.translate(45.f, 95.f, 0.f);
    input.extra_solids.push_back(std::move(plate));
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_on_build_plate_only", 0}, {"support_interface_top_layers", 0},
        {"support_interface_bottom_layers", 2}, {"support_bottom_interface_spacing", 0.}, {"support_filament", 1},
        {"support_interface_filament", 2}, {"support_angle", 0.}, {"tree_support_wall_count", 1},
        {"tree_support_branch_diameter_organic", 1.}, {"tree_support_branch_diameter_angle", 0.},
        {"tree_support_tip_diameter", .4}, {"filament_diameter", "1.75,1.75"}, {"filament_colour", "#FF0000;#00FF00"},
        {"flush_volumes_matrix", "0,280,280,0"}, {"enable_prime_tower", 0}});
    Print print;
    const auto beads = process(input, "default", print, &overrides);
    double interface_z = 0.;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface)
            interface_z = std::max(interface_z, bead.z);
    REQUIRE(interface_z > 2.02);
    Vec2d along(0., 0.);
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterial && std::abs(bead.z - interface_z - layer_height) < geometry_tolerance)
            along += unscaled(Point(bead.b - bead.a)).cwiseAbs();
    CAPTURE(interface_z, along.x(), along.y());
    REQUIRE(along.maxCoeff() > 1.);
    CHECK(along.minCoeff() > .5 * along.maxCoeff());
}

TEST_CASE("Organic overhangs keep their area interface beside a speck the interface cannot reach", "[TreeSupport][Interface][Regression]")
{
    using namespace organic_tdd;
    // A 4 mm overhang and, 0.3 mm beside it, one 0.4 mm across, too small for an interface line of its own. Grown for
    // routing they make one roof.
    const Fixture input{"speck", {{50., 100., 4., 4.}, {52.5, 100., 0.4, 0.4}}};
    Print print;
    const auto beads = process(input, "default", print);
    REQUIRE_FALSE(beads.empty());
    // Under an area interface the interface stays within the routing allowance of the overhangs. Lost, it would give
    // way to a disc of interface at the top of every tip, and the beads of those on the edge reach out a tip radius,
    // 0.6 mm, less half a line.
    Polygons overhangs;
    for (const Contact &contact : input.contacts)
        overhangs.push_back(contact.polygon());
    const Polygons reach = offset(overhangs, scale_(0.6 - line_width / 2. - geometry_tolerance));
    const double   top   = contact_top_z(*print.objects().front(), input.contacts.front());
    Polygons       contact;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface && std::abs(bead.z - top) <= geometry_tolerance)
            append(contact, footprint(bead));
    const Polygons wide = { input.contacts.front().polygon(line_width) };
    CHECK(area(diff(wide, union_(contact))) < 0.02 * area(wide));
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface) {
            CAPTURE(bead.z, unscaled(bead.a).x(), unscaled(bead.a).y());
            CHECK(diff_pl(Polylines{ Polyline(bead.a, bead.b) }, reach).empty());
        }
}

TEST_CASE("Organic routing preserves contacts around obstacles and permitted model roots", "[TreeSupport][Organic][Extended][Paths][Regression]")
{
    using namespace organic_tdd;
    const std::string name = GENERATE("dense", "ring", "obstacle", "model-root");
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    Fixture input = extended_fixture(name);
    DynamicPrintConfig overrides;
    const bool model_roots = name == "model-root";
    if (model_roots)
        overrides.set_deserialize_strict({{"support_on_build_plate_only", 0}, {"support_bottom_z_distance", 0.08},
                                          {"support_interface_bottom_layers", 2}});
    Print print;
    GCodeProcessorResult output;
    CAPTURE(name, base);
    const auto beads = process(input, base, print, &overrides, {}, &output);
    REQUIRE_FALSE(beads.empty());
    check_contacts(input, beads, print);
    check_paths(*print.objects().front(), output);
    const auto layers = slices(beads);
    check_model_clearance(*print.objects().front(), layers, model_roots ? 0.08 : 0., model_roots);
    if (model_roots) check_bottom_gap(*print.objects().front(), layers, 0.08);
    // Standing on the bed, on each other and on the model across the bottom gap, no island of the support larger than a
    // bead a millimetre long stands on nothing, and no warning tells of one.
    CHECK(floating_support_islands(*print.objects().front(), scaled<double>(1.) * scaled<double>(line_width)).empty());
    CHECK(print.objects().front()->step_state_with_warnings(posSupportMaterial).warnings.empty());
    if (name == "dense") {
        size_t previous_bodies = 0;
        for (size_t i = 1; i < layers.size(); ++i) {
            // Inclined branches are drawn wider than the discs the routing keeps apart, so branches of different
            // subtrees may come within a few microns of each other. Bodies closer than a line, which a bead joins
            // anyway, count as one.
            Polygons outlines;
            for (const ExPolygon &part : union_ex(closing(layers[i].material, scaled<float>(0.5 * line_width)))) outlines.push_back(part.contour);
            const size_t bodies = union_ex(outlines).size();
            const bool interface = std::any_of(beads.begin(), beads.end(), [&](const Bead &b) {
                return b.role == erSupportMaterialInterface && b.z >= layers[i - 1].z - geometry_tolerance &&
                       b.z <= layers[i].z + geometry_tolerance;
            });
            // Under an interface the tips flare by the branch angle, up to two and a half lines, and merge to hold it between
            // them.
            const double flare = 2.5 * line_width / std::tan(40. * PI / 180.);
            const bool   flared = std::any_of(beads.begin(), beads.end(), [&](const Bead &b) {
                return b.role == erSupportMaterialInterface && b.z > layers[i].z + geometry_tolerance &&
                       b.z <= layers[i].z + flare + layer_height + geometry_tolerance;
            });
            CAPTURE(layers[i].z, bodies, previous_bodies, flared);
            // An interface may intentionally bridge several separate supporting tips.
            if (i > 1 && !interface && !flared) CHECK(bodies >= previous_bodies);
            previous_bodies = bodies;
            if (i < 2 || interface) continue;
            const double reach = (layers[i].z - layers[i - 1].z) * std::tan(40. * PI / 180.) + line_width + geometry_tolerance;
            CHECK(exterior_step_is_bounded(layers[i].material, layers[i - 1].material, reach));
        }
    }
}

TEST_CASE("Organic tip coverage follows the interface request across base and ironing patterns", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    // Every base with every number of interface layers; the pattern and the ironing change so that every pair of values
    // comes up.
    const auto [base, turn] = GENERATE(table<const char*, int>(
        { { "default", 0 }, { "rectilinear", 1 }, { "rectilinear-grid", 2 }, { "honeycomb", 3 } }));
    const int count = GENERATE(0, 1, 2);
    const char *pattern = (turn + count) % 2 == 0 ? "rectilinear" : "spiralinset";
    const bool ironing = (turn / 2 + count) % 2 == 1;
    Fixture input = fixture("pair");
    input.name = std::string("tips-") + pattern + "-i" + std::to_string(count) + "-iron" + std::to_string(ironing);
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_interface_pattern", pattern}, {"support_interface_top_layers", count},
                                      {"support_ironing", ironing ? 1 : 0}});
    Print print;
    CAPTURE(base, pattern, count, ironing);
    const auto beads = process(input, base, print, &overrides);
    REQUIRE_FALSE(beads.empty());
    if (count > 0)
        check_contacts(input, beads, print);
    else
        for (const Contact &contact : input.contacts)
            CHECK_FALSE(intersection(at_z(beads, contact_top_z(*print.objects().front(), contact)), Polygons{contact.polygon()}).empty());
    check_anchoring(slices(beads));
    const auto paths = path_beads(*print.objects().front());
    const bool ironed = ironing && count > 0;
    CHECK(std::any_of(paths.begin(), paths.end(), [](const Bead &b) { return b.role == erIroning; }) == ironed);
}

TEST_CASE("Organic narrow contact edges survive the physical layer phase", "[TreeSupport][Organic][Interface][Regression]")
{
    using namespace organic_tdd;
    const double bottom = GENERATE(2.82, 4.02);
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    Fixture input{"edge-" + std::to_string(bottom), {{50., 100., 0.6, 2., bottom}}};
    Print print;
    CAPTURE(bottom, base);
    const auto beads = process(input, base, print);
    REQUIRE_FALSE(beads.empty());
    check_contacts(input, beads, print);
    check_anchoring(slices(beads));
}

TEST_CASE("Organic spiral interfaces pass over no interface of their layer and leave no dots between travels", "[TreeSupport][Organic][Interface][Paths]")
{
    // Lines are checked on the slices of "Organic trees retain free contacts and connected branching" and "Organic
    // routing preserves contacts around obstacles and permitted model roots".
    using namespace organic_tdd;
    const std::string name = GENERATE("pair", "triangle", "roof", "dense", "ring", "obstacle");
    const char *base = GENERATE("default", "rectilinear");
    CAPTURE(name, base);
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict("support_interface_pattern", "spiralinset");
    Fixture input = name == "dense" || name == "ring" || name == "obstacle" ? extended_fixture(name) : fixture(name);
    input.name += "-spiralinset";
    // An interface is laid out from what it holds, however far below it the bed is, and the bases are checked at their
    // full height with the lines. So the pads hang 2 mm over the bed, a whole number of layers lower. Left as they
    // were: the obstacle, whose wall stands on the bed, and the roof over the filled base, the only support here seen
    // to print a dot with organic_remove_dots() left out.
    if (name != "obstacle" && ! (name == "roof" && std::string_view(base) == "rectilinear")) {
        const double lower = input.contacts.front().bottom_z - 2.;
        for (Contact &contact : input.contacts)
            contact.bottom_z -= lower;
        for (TriangleMesh &pad : input.extra_solids)
            pad.translate(0.f, 0.f, float(-lower));
    }
    Print print;
    GCodeProcessorResult output;
    const std::vector<Bead> beads = process(input, base, print, &overrides, {}, &output);
    REQUIRE(std::any_of(beads.begin(), beads.end(),
        [](const Bead &bead) { return bead.role == erSupportMaterialInterface; }));
    check_paths(*print.objects().front(), output);
}

// An external 3MF project, kept out of the committed test data, named by ORCA_ORGANIC_TEST_PROJECT. Select
// [OrganicProject] to slice it with each of four base patterns, or with the one ORCA_ORGANIC_TEST_BASE names. An
// ORGANIC_TIME row tells the seconds slicing and the export took. With ORCA_ORGANIC_TEST_STOP set a run ends once its
// files are written, before the checks, for scripts that measure the speed.
TEST_CASE("Organic project supports preserve physical continuity over the full height", "[TreeSupport][OrganicProject][.]")
{
    using namespace organic_tdd;
    const unsigned previous_logging_level = get_logging_level();
    const ScopeGuard restore_logging([&] { set_logging_level(previous_logging_level); });
    set_logging_level(3);
    const char *path = std::getenv("ORCA_ORGANIC_TEST_PROJECT");
    if (path == nullptr) SKIP("Set ORCA_ORGANIC_TEST_PROJECT to the external regression 3MF");
    const std::vector<std::string> bases{"default", "rectilinear", "rectilinear-grid", "honeycomb"};
    const std::vector<std::string> interfaces{"auto", "rectilinear", "concentric", "spiralinset", "rectilinear_interlaced", "grid"};
    const char *selected_base = std::getenv("ORCA_ORGANIC_TEST_BASE");
    const char *selected_interface = std::getenv("ORCA_ORGANIC_TEST_INTERFACE");
    if (selected_base != nullptr)
        REQUIRE(std::find(bases.begin(), bases.end(), selected_base) != bases.end());
    if (selected_interface != nullptr)
        REQUIRE(std::find(interfaces.begin(), interfaces.end(), selected_interface) != interfaces.end());
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    if (selected_base != nullptr && std::string(selected_base) != base)
        return;
    CAPTURE(base);
    const std::string previous_resources = resources_dir();
    const ScopeGuard restore_resources([&] { set_resources_dir(previous_resources); });
    set_resources_dir((boost::filesystem::path(TEST_DATA_DIR).parent_path().parent_path() / "resources").string());
    ScopedTemporaryDir backup("organic-project");
    Model model;
    model.set_backup_path(backup.string());
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig imported;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    PlateDataPtrs plates;
    std::vector<Preset *> presets;
    const ScopeGuard cleanup([&] {
        release_PlateData_list(plates);
        for (Preset *preset : presets) delete preset;
    });
    bool bbl = false, orca = false;
    Semver version;
    REQUIRE(load_bbs_3mf(path, &imported, &substitutions, &model, &plates, &presets, &bbl, &orca, &version,
                         nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig | LoadStrategy::Silence));
    // The objects of all plates are sliced together; ORCA_ORGANIC_TEST_OBJECT selects one of them by name and
    // moves it from its plate onto the first one. Plates lie side by side, 1.2 bed sizes apart.
    if (const char *selected_object = std::getenv("ORCA_ORGANIC_TEST_OBJECT")) {
        for (size_t i = model.objects.size(); i -- > 0;)
            if (model.objects[i]->name != selected_object)
                model.delete_object(i);
        REQUIRE(imported.has("printable_area"));
        const BoundingBoxf bed(imported.option<ConfigOptionPoints>("printable_area")->values);
        const Vec2d stride = 1.2 * bed.size();
        for (ModelObject *object : model.objects)
            for (ModelInstance *instance : object->instances) {
                Vec3d offset = instance->get_offset();
                for (int axis = 0; axis < 2; ++ axis)
                    offset[axis] -= std::floor((offset[axis] - bed.min[axis]) / stride[axis]) * stride[axis];
                instance->set_offset(offset);
            }
    }
    REQUIRE_FALSE(model.objects.empty());
    settings.apply(imported);
    settings.normalize_fdm();
    settings.set_deserialize_strict("support_base_pattern", base);
    if (selected_interface != nullptr)
        settings.set_deserialize_strict("support_interface_pattern", selected_interface);
    // Preserve imported settings except the explicitly selected options.
    DynamicPrintConfig pattern;
    pattern.set_deserialize_strict("support_base_pattern", base);
    if (selected_interface != nullptr)
        pattern.set_deserialize_strict("support_interface_pattern", selected_interface);
    // ORCA_ORGANIC_TEST_SET overrides further settings of the project and its objects: "key=value;key=value".
    if (const char *overrides = std::getenv("ORCA_ORGANIC_TEST_SET"))
        for (std::string rest = overrides; ! rest.empty();) {
            const size_t end = rest.find(';');
            const std::string item = rest.substr(0, end);
            rest = end == std::string::npos ? std::string() : rest.substr(end + 1);
            const size_t equals = item.find('=');
            REQUIRE(equals != std::string::npos);
            settings.set_deserialize_strict(item.substr(0, equals), item.substr(equals + 1));
            pattern.set_deserialize_strict(item.substr(0, equals), item.substr(equals + 1));
        }
    for (ModelObject *object : model.objects) object->config.apply(pattern);
    Print print;
    for (ModelObject *object : model.objects) print.auto_assign_extruders(object);
    print.apply(model, settings);
    for (const PrintObject *object : print.objects()) {
        REQUIRE(object->config().support_base_pattern.serialize() == base);
        if (selected_interface != nullptr)
            REQUIRE(object->config().support_interface_pattern.serialize() == selected_interface);
    }
    print.set_status_silent();
    GCodeProcessorResult output;
    const auto start = std::chrono::steady_clock::now();
    const std::string text = gcode(print, &output);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::cout << "ORGANIC_TIME," << seconds << std::endl;
    const auto beads = support_beads(output);
    REQUIRE_FALSE(beads.empty());
    const std::string name = std::string("project-") + base;
    write_beads(name + "-beads", beads);
    const auto all = support_beads(output, true);
    std::vector<Bead> ironing;
    for (const Bead &bead : all) if (bead.role == erIroning) ironing.push_back(bead);
    write_beads(name + "-ironing", ironing);
    if (const char *directory = std::getenv("ORCA_ORGANIC_TEST_ARTIFACTS")) {
        const boost::filesystem::path root(directory);
        std::ofstream((root / (name + ".gcode")).string()) << text;
        std::ofstream effective((root / (name + "-effective.config")).string());
        for (const std::string &key : settings.keys()) effective << key << "=" << settings.opt_serialize(key) << '\n';
        for (size_t i = 0; i < model.objects.size(); ++i) {
            effective << "[object " << i << "]\n";
            for (const std::string &key : model.objects[i]->config.keys())
                effective << key << "=" << model.objects[i]->config.opt_serialize(key) << '\n';
        }
        for (size_t i = 0; i < print.objects().size(); ++i) {
            const auto &config = print.objects()[i]->config();
            effective << "[print_object " << i << "]\n"
                      << "support_base_pattern=" << config.support_base_pattern.serialize() << '\n'
                      << "support_interface_pattern=" << config.support_interface_pattern.serialize() << '\n';
        }
        effective.flush();
        REQUIRE(effective.good());
        std::ofstream slices_file((root / (name + "-model.csv")).string());
        slices_file << std::setprecision(12) << "object,z,height,loop,hole,x,y\n";
        for (size_t object_id = 0; object_id < print.objects().size(); ++object_id) {
            const PrintObject &object = *print.objects()[object_id];
            for (const PrintInstance &instance : object.instances())
                for (const Layer *layer : object.layers()) {
                    size_t loop_id = 0;
                    for (const ExPolygon &part : layer->lslices)
                        for (size_t loop = 0; loop < part.num_contours(); ++loop, ++loop_id)
                            for (const Point &point : part.contour_or_hole(loop).points) {
                                const Point world = point + instance.shift;
                                slices_file << object_id << ',' << layer->print_z << ',' << layer->height << ','
                                            << loop_id << ',' << (loop != 0) << ',' << unscaled<double>(world.x()) << ','
                                            << unscaled<double>(world.y()) << '\n';
                            }
                }
        }
    }
    // The warnings of supports standing on nothing the user would see.
    for (const PrintObject *object : print.objects())
        std::cout << "ORGANIC_WARNINGS," << object->model_object()->name << ','
                  << object->step_state_with_warnings(posSupportMaterial).warnings.size() << std::endl;
    for (const auto &status : organic_support_warning_statuses(print))
        std::cout << "ORGANIC_SAVED_WARNING," << status.warning_object_id.id << ',' << status.text << std::endl;
    if (std::getenv("ORCA_ORGANIC_TEST_STOP") != nullptr)
        return;
    // check_anchoring() takes the bed as the only ground, so the project is to put its supports on the build plate
    // only; the fixtures with roots on the model check them against the anchors they allow.
    REQUIRE(settings.opt_bool("support_on_build_plate_only"));
    const auto layers = slices(beads);
    print_metrics(name, base, print.objects().front()->config().support_interface_pattern.serialize(), 0.,
                  layers.size(), floating_metrics(beads), path_metrics(output));
    check_anchoring(layers);
    for (const PrintObject *object : print.objects())
        for (const Slice &layer : layers) {
            CAPTURE(layer.z);
            CHECK(avoids_model_solid(*object, layer));
        }
}

// Diagnostic only, hidden: prints floating-material and toolpath-continuity metrics
// (ORGANIC_METRICS rows) so that changes to Organic supports can be compared on the
// same fixtures. Run with [OrganicMetrics] and collect the rows from the output.
TEST_CASE("Organic support metrics are reported for the analytical fixtures", "[TreeSupport][OrganicMetrics][.]")
{
    using namespace organic_tdd;
    const unsigned previous_logging_level = get_logging_level();
    const ScopeGuard restore_logging([&] { set_logging_level(previous_logging_level); });
    // Info level reports the Organic stage durations next to each row.
    set_logging_level(3);
    const std::string name = GENERATE("single", "pair", "unequal", "triangle", "roof", "dense", "ring", "obstacle", "plate");
    const auto [base, interface_pattern] = GENERATE(table<const char *, const char *>({
        {"default", "rectilinear"}, {"default", "spiralinset"}, {"rectilinear", "rectilinear"}}));
    CAPTURE(name, base, interface_pattern);
    Fixture input;
    if (name == "plate")
        // One broad, high contact: many tips merge into a wide trunk.
        input = Fixture{name, {{50., 100., 12., 12., 10.}}};
    else if (name == "dense" || name == "ring" || name == "obstacle")
        input = extended_fixture(name);
    else
        input = fixture(name);
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict("support_interface_pattern", interface_pattern);
    Print print;
    GCodeProcessorResult output;
    const auto start = std::chrono::steady_clock::now();
    const auto beads = process(input, base, print, &overrides, {}, &output);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    REQUIRE_FALSE(beads.empty());
    print_metrics(name, base, interface_pattern, seconds, slices(beads).size(), floating_metrics(beads), path_metrics(output));
}

TEST_CASE("Organic curved interface paths remain connected to support below", "[TreeSupport][Organic][Seam][Regression]")
{
    using namespace organic_tdd;
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    const char *pattern = GENERATE("rectilinear", "spiralinset");
    const auto layers = slices(cylinder_paths(base, false, true, pattern, true));
    REQUIRE(layers.size() > 1);
    for (size_t i = 1; i < layers.size(); ++i) {
        CAPTURE(base, pattern, layers[i].z);
        CHECK(unanchored_components(layers[i].material, layers[i - 1].material) == 0);
    }
}

TEST_CASE("Organic dense interfaces retain their contact area beside a common wall", "[TreeSupport][Organic][Seam][Regression]")
{
    using namespace organic_tdd;
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    const char *pattern = GENERATE("rectilinear", "spiralinset");
    const auto beads = cylinder_paths(base, false, true, pattern, true);
    // Exclude the half-bead edge of the requested 0.45 mm radius contact.
    // Fixed-width pattern corners may leave small voids, but a dense core must
    // cover at least 95% of its area, including beside the shared body wall.
    Polygon core = make_circle_num_segments(scale_(0.45 - line_width / 2.), 512);
    core.translate(Point::new_scale(3.9, 0.));
    Polygons material;
    for (const Bead &bead : beads)
        if (std::abs(bead.z - 2.) < geometry_tolerance && bead.role == erSupportMaterialInterface)
            append(material, footprint(bead));
    const double missing = area(diff(Polygons{core}, union_(material)));
    CAPTURE(base, pattern, missing, core.area());
    CHECK(missing <= 0.05 * core.area());
}

TEST_CASE("Organic tips hold the narrow arms of an overhang beside a wide spot", "[TreeSupport][Organic][Regression]")
{
    // The parts of a ledge that leave the support 0.3 mm to stand under are too narrow for the lines that spread the
    // tips. A spot beside them that is wide enough for the lines must not cost them their tips.
    using namespace organic_tdd;
    name_tbb_thread_pool_threads_set_locale();
    struct Row { int interface_layers; double height, spot_depth, spot_length; };
    const Row row = GENERATE(Row{2, .12, 1.8, 1.}, Row{2, .12, 2.4, 1.}, Row{2, .12, 6., 1.}, Row{0, .2, 5., 3.});
    CAPTURE(row.interface_layers, row.height, row.spot_depth, row.spot_length);
    const double width = .42, underside = 2.4;
    // On the side of a block on the bed, at x 104, that the support keeps 0.62 mm clear of: a ledge 8 mm long and
    // 0.92 mm deep, with a deeper spot in its middle.
    const double from_y = 100. - row.spot_length / 2., to_y = 100. + row.spot_length / 2.;
    const double spot_x = 104. + row.spot_depth;
    const Points outline{Point::new_scale(103.9, 96.), Point::new_scale(104.92, 96.), Point::new_scale(104.92, from_y),
        Point::new_scale(spot_x, from_y), Point::new_scale(spot_x, to_y), Point::new_scale(104.92, to_y),
        Point::new_scale(104.92, 104.), Point::new_scale(103.9, 104.)};
    TriangleMesh mesh = make_cube(4., 8., 3.);
    mesh.translate(100.f, 96.f, 0.f);
    mesh.merge(TriangleMesh{slices_to_mesh(std::vector<ExPolygons>{{ExPolygon(outline)}}, underside, .6, .6)});
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"printable_area", "0x0,200x0,200x200,0x200"}, {"layer_height", row.height},
        {"initial_layer_print_height", .2}, {"line_width", width}, {"outer_wall_line_width", width},
        {"support_line_width", width}, {"support_threshold_angle", 30}, {"support_object_xy_distance", .35},
        {"tree_support_tip_diameter", .8}, {"support_interface_pattern", "rectilinear"},
        {"support_interface_spacing", 0.}, {"support_interface_top_layers", row.interface_layers},
        {"support_top_z_distance", .2}, {"support_base_pattern", "hollow"},
        {"tree_support_branch_distance_organic", 1.}, {"tree_support_top_rate", 30},
        {"independent_support_layer_height", 0}, {"max_bridge_length", 0.}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    print.process();
    const PrintObject &object = *print.objects().front();
    // All that prints on the layer under the gap of 0.2 mm.
    Polygons contact;
    for (const SupportLayer *layer : object.support_layers())
        if (layer->print_z < underside - .2 + EPSILON && layer->print_z > underside - .2 - row.height + EPSILON)
            for_each_extrusion_path(layer->support_fills, [&contact](const ExtrusionPath &path) {
                append(contact, organic_bead(path.as_polyline(), scale_(path.width)));
            });
    contact = union_(contact);
    // The support under an arm along its length. The tips are 0.8 mm wide and stand 1.78 mm apart at most. Without an
    // interface the lines of the spot are about 1.4 mm apart, and that far from them the arm goes without a tip.
    for (const auto &[from, to] : {std::pair{96., from_y}, std::pair{to_y, 104.}}) {
        Polygon arm{Point::new_scale(104.62, from), Point::new_scale(104.92, from), Point::new_scale(104.92, to),
            Point::new_scale(104.62, to)};
        arm.translate(-object.center_offset());
        std::vector<std::pair<coord_t, coord_t>> held;
        for (const Polygon &part : intersection(Polygons{arm}, contact)) {
            const BoundingBox box = get_extents(part);
            held.emplace_back(box.min.y(), box.max.y());
        }
        std::sort(held.begin(), held.end());
        const BoundingBox box = get_extents(arm);
        coord_t end = box.min.y(), longest = 0;
        for (const auto &[begin, up_to] : held) {
            longest = std::max(longest, begin - end);
            end     = std::max(end, up_to);
        }
        const double longest_bare = unscaled<double>(std::max(longest, box.max.y() - end));
        CAPTURE(from, longest_bare);
        CHECK(longest_bare < (row.interface_layers > 0 ? 1. : 1.6));
    }
}

TEST_CASE("Organic supports stand under the first line of a sharp edge", "[TreeSupport][Organic][Regression]")
{
    // The lowest slice of an edge 10 mm long is 0.25 mm wide, narrower than a wall, and the next one 0.75 mm. Classic
    // walls print nothing of the lowest one, which kept the support clear of it all the same and so out from under the
    // first line. Arachne and thin walls print it, and it hung over nothing as well.
    using namespace organic_tdd;
    name_tbb_thread_pool_threads_set_locale();
    const auto [walls, thin_walls] =
        GENERATE(table<const char *, bool>({{"classic", false}, {"classic", true}, {"arachne", false}}));
    const bool painted         = GENERATE(false, true);
    const int interface_layers = GENERATE(0, 2);
    CAPTURE(walls, thin_walls, painted, interface_layers);
    const double height = .2, edge_z = 5., from = 95., to = 105., width = .42, gap = .2;
    // The sides of the edge step out by 0.25 mm a layer.
    const auto corner = [](double x, double y, double z) { return Vec3f(float(x), float(y), float(z)); };
    TriangleMesh mesh{std::vector<Vec3f>{corner(100., from, edge_z), corner(100., to, edge_z),
        corner(97.5, from, edge_z + 2.), corner(102.5, from, edge_z + 2.), corner(102.5, to, edge_z + 2.),
        corner(97.5, to, edge_z + 2.)}, std::vector<Vec3i32>{{0, 2, 5}, {0, 5, 1}, {0, 1, 4}, {0, 4, 3}, {0, 3, 2},
        {1, 5, 4}, {2, 3, 4}, {2, 4, 5}}};
    REQUIRE(mesh.volume() > 0.);
    const size_t wedge_facets = 8;
    TriangleMesh anchor = make_cube(1., 1., 1.);
    anchor.translate(80.f, 100.f, 0.f);
    mesh.merge(anchor);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", painted ? "tree(manual)" : "tree(auto)"},
        {"support_style", "organic"}, {"printable_area", "0x0,200x0,200x200,0x200"}, {"layer_height", height},
        {"initial_layer_print_height", height}, {"line_width", width}, {"outer_wall_line_width", width},
        {"support_line_width", width}, {"wall_generator", walls}, {"detect_thin_wall", thin_walls},
        {"support_threshold_angle", 30}, {"support_object_xy_distance", .35}, {"tree_support_tip_diameter", .8},
        {"support_interface_pattern", "rectilinear"}, {"support_interface_spacing", 0.},
        {"support_interface_top_layers", interface_layers}, {"support_top_z_distance", gap},
        {"support_base_pattern", "hollow"}, {"tree_support_branch_distance_organic", 1.},
        {"tree_support_top_rate", 30}, {"independent_support_layer_height", 0}, {"max_bridge_length", 0.}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    if (painted) {
        ModelVolume &volume = *model.objects.front()->volumes.front();
        TriangleSelector selector(volume.mesh());
        for (size_t i = 0; i < wedge_facets; ++i)
            if (its_face_normal(volume.mesh().its, int(i)).z() < -.1f)
                selector.set_facet(int(i), EnforcerBlockerType::ENFORCER);
        volume.supported_facets.set(selector);
        print.apply(model, settings);
    }
    print.process();
    const PrintObject &object = *print.objects().front();
    Polygon line{Point::new_scale(100. - width / 2., from + .5), Point::new_scale(100. + width / 2., from + .5),
        Point::new_scale(100. + width / 2., to - .5), Point::new_scale(100. - width / 2., to - .5)};
    line.translate(-object.center_offset());
    // The bottom of the first layer that prints a wall of the edge.
    double first = 0.;
    for (const Layer *layer : object.layers())
        if (layer->print_z > edge_z + EPSILON) {
            Polylines paths;
            for (const LayerRegion *region : layer->regions())
                region->perimeters.collect_polylines(paths);
            if (! intersection_pl(paths, line).empty()) {
                first = layer->bottom_z();
                break;
            }
        }
    const bool prints_edge = thin_walls || std::string(walls) == "arachne";
    REQUIRE_THAT(first, Catch::Matchers::WithinAbs(edge_z + (prints_edge ? 0. : height), EPSILON));
    Polygons contact;
    for (const SupportLayer *layer : object.support_layers())
        if (std::abs(layer->print_z - (first - gap)) < EPSILON)
            for_each_extrusion_path(layer->support_fills, [&contact](const ExtrusionPath &path) {
                append(contact, organic_bead(path.as_polyline(), scale_(path.width)));
            });
    std::vector<std::pair<coord_t, coord_t>> held;
    for (const Polygon &part : intersection(Polygons{line}, union_(contact))) {
        const BoundingBox box = get_extents(part);
        held.emplace_back(box.min.y(), box.max.y());
    }
    std::sort(held.begin(), held.end());
    const BoundingBox box = get_extents(line);
    coord_t end = box.min.y(), longest = 0;
    for (const auto &[begin, up_to] : held) {
        longest = std::max(longest, begin - end);
        end     = std::max(end, up_to);
    }
    // Without an interface the line lies on the tips, 0.8 mm wide and 1.78 mm apart at most, whose loops are narrower
    // at their ends.
    const double longest_bare = unscaled<double>(std::max(longest, box.max.y() - end));
    CAPTURE(longest_bare);
    CHECK(longest_bare < (interface_layers > 0 ? 1. : 2.));
}

TEST_CASE("Islands the walls leave out count as printed only in a region without walls",
          "[TreeSupport][Organic][Regression]")
{
    // Classic walls print nothing of what is 0.25 mm wide: an L with arms 6 mm long and two strips between them. A
    // modifier without walls holds one strip and half of the other, and the infill prints what it can of these. It
    // lies between the arms of the L and holds no part of it.
    struct Part { double x, y, size_x, size_y; };
    TriangleMesh mesh = make_cube(4., 4., .4);
    mesh.translate(10.f, 0.f, 0.f);
    for (const Part &part : {Part{0., 0., 6., .25}, Part{0., 0., .25, 6.}, Part{2., 2., .25, 2.},
                             Part{3., 4., 4., .25}}) {
        TriangleMesh cube = make_cube(part.size_x, part.size_y, .4);
        cube.translate(float(part.x), float(part.y), 0.f);
        mesh.merge(cube);
    }
    TriangleMesh modifier = make_cube(4., 4., 2.);
    modifier.translate(1.f, 1.f, -.5f);
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"layer_height", .2}, {"initial_layer_print_height", .2}, {"wall_loops", 2},
        {"outer_wall_line_width", .42}, {"wall_generator", "classic"}, {"detect_thin_wall", 0}, {"enable_support", 0}});
    DynamicPrintConfig no_walls;
    no_walls.set_deserialize_strict({{"wall_loops", 0}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    model.objects.front()->add_volume(std::move(modifier), ModelVolumeType::PARAMETER_MODIFIER, false)
        ->config.apply(no_walls);
    print.apply(model, settings);
    print.process();
    Layer &layer = *print.get_object(0)->get_layer(1);
    // The L, the strips and a block wide enough for walls.
    REQUIRE(layer.lslices.size() == 4);
    const TreeSupport3D::NarrowIslands narrow = TreeSupport3D::narrow_islands(layer);
    REQUIRE(narrow.left_out.size() == 1);
    CHECK_THAT(unscaled<double>(get_extents(narrow.left_out.front()).size().x()), Catch::Matchers::WithinAbs(6., .01));
    CHECK(narrow.printed.size() == 2);
    // Nothing prints in an island no region has a slice of.
    for (LayerRegion *region : layer.regions()) {
        region->slices.clear();
        region->perimeters.clear();
    }
    CHECK(TreeSupport3D::narrow_islands(layer, scaled<float>(.42)).left_out.size() == 3);
}

TEST_CASE("Organic tips of a wide overhang stand along the lines of the base pattern only", "[TreeSupport][Organic][Regression]")
{
    // The lines, 5.4 mm apart, end just short of the outline when the support has walls. The strip left there is no arm
    // of the overhang: tips along it would only add trees, even where it is almost as wide as the lines are apart.
    using namespace organic_tdd;
    name_tbb_thread_pool_threads_set_locale();
    struct Row { double from_x, from_y, to_x, to_y; };
    const Row row = GENERATE(Row{92.3, 92.3, 108.1, 107.6}, Row{89.4, 89.4, 110.6, 110.6});
    CAPTURE(row.from_x, row.to_x);
    const double width = .42, height = .2, underside = 5.;
    TriangleMesh mesh = make_cube(4., 4., underside);
    mesh.translate(98.f, 98.f, 0.f);
    const ExPolygon plate(Points{Point::new_scale(row.from_x, row.from_y), Point::new_scale(row.to_x, row.from_y),
        Point::new_scale(row.to_x, row.to_y), Point::new_scale(row.from_x, row.to_y)});
    mesh.merge(TriangleMesh{slices_to_mesh(std::vector<ExPolygons>{{plate}}, underside, 1., 1.)});
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"printable_area", "0x0,200x0,200x200,0x200"}, {"layer_height", height},
        {"initial_layer_print_height", height}, {"line_width", width}, {"support_line_width", width},
        {"support_threshold_angle", 30}, {"support_interface_top_layers", 0}, {"support_top_z_distance", height},
        {"support_base_pattern", "hollow"}, {"tree_support_wall_count", 1},
        {"tree_support_branch_distance_organic", 5.}, {"tree_support_top_rate", 30},
        {"independent_support_layer_height", 0}, {"max_bridge_length", 0.}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    print.process();
    // The outer lines lie more than 2 mm inside the edges parallel to them, so all that prints on the layer under the
    // gap keeps off these edges, while tips in the strip would reach the corners.
    Polygons contact;
    for (const SupportLayer *layer : print.objects().front()->support_layers())
        if (std::abs(layer->print_z - (underside - height)) < EPSILON)
            for_each_extrusion_path(layer->support_fills, [&contact](const ExtrusionPath &path) {
                append(contact, organic_bead(path.as_polyline(), scale_(path.width)));
            });
    REQUIRE_FALSE(contact.empty());
    BoundingBox plate_box = get_extents(plate);
    plate_box.translate(-print.objects().front()->center_offset());
    const BoundingBox held = get_extents(contact);
    const Point low = held.min - plate_box.min, high = plate_box.max - held.max;
    const double inset_x = unscaled<double>(std::min(low.x(), high.x()));
    const double inset_y = unscaled<double>(std::min(low.y(), high.y()));
    CAPTURE(inset_x, inset_y);
    CHECK(std::max(inset_x, inset_y) > 1.);
}

TEST_CASE("Organic dense contacts cover an overhang whose corners their beads cannot reach", "[TreeSupport][Organic][Interface][Regression]")
{
    // The round end of a bead leaves the tip of a sharp corner bare, and so do the loops of a loop pattern at a square
    // one: such a corner must not cost the overhang the rest of its dense contact. A strip that the loops leave bare
    // along a bar does, and so do arms narrower than a bead and longer than two lines: tips hold more of these. Shorter
    // ones stay bare, as the ends of corners do, and a short arm that only the contact grown by half a bead reaches is
    // still reached.
    using namespace organic_tdd;
    name_tbb_thread_pool_threads_set_locale();
    enum Shape { Ledge, Wedge, Bar, Arms, Pad };
    struct Row { const char *pattern; double height; Shape shape; double arm = 3.5; };
    const Row row = GENERATE(Row{"rectilinear", .2, Wedge}, Row{"concentric", .12, Ledge},
        Row{"spiralinset", .12, Ledge}, Row{"rectilinear", .12, Ledge}, Row{"concentric", .2, Bar},
        Row{"rectilinear", .2, Arms}, Row{"rectilinear", .2, Arms, 1.2}, Row{"rectilinear", .2, Arms, .6},
        Row{"rectilinear", .2, Pad});
    CAPTURE(row.pattern, row.height, int(row.shape), row.arm);
    const double width = .42, underside = 2.4;
    // On the side of a block on the bed, at x 104: a ledge 3 mm deep, a wedge of 19 degrees 9 mm long, a bar 1.75 mm
    // deep, or a spot 1.8 mm deep between arms 1.02 mm deep. The support keeps 0.62 mm clear of the block. Or a pad that
    // floats clear of it, 3 mm square, with an arm 0.8 mm long and 0.32 mm wide.
    const double free_x = 104.62, depth = row.shape == Bar ? 1.75 : row.shape == Arms ? 1.02 : 3.;
    const double from_y = row.shape == Arms ? 99.5 - row.arm : 96., to_y = row.shape == Arms ? 100.5 + row.arm : 104.;
    Points outline = row.shape == Wedge ?
        Points{Point::new_scale(103.9, 98.5), Point::new_scale(104., 98.5), Point::new_scale(113., 100.),
            Point::new_scale(104., 101.5), Point::new_scale(103.9, 101.5)} :
        Points{Point::new_scale(103.9, from_y), Point::new_scale(104. + depth, from_y),
            Point::new_scale(104. + depth, to_y), Point::new_scale(103.9, to_y)};
    if (row.shape == Arms) {
        const Points spot{Point::new_scale(105.02, 99.5), Point::new_scale(105.8, 99.5), Point::new_scale(105.8, 100.5),
            Point::new_scale(105.02, 100.5)};
        outline.insert(outline.begin() + 2, spot.begin(), spot.end());
    }
    if (row.shape == Pad)
        outline = {Point::new_scale(106., 98.5), Point::new_scale(109., 98.5), Point::new_scale(109., 99.84),
            Point::new_scale(109.8, 99.84), Point::new_scale(109.8, 100.16), Point::new_scale(109., 100.16),
            Point::new_scale(109., 101.5), Point::new_scale(106., 101.5)};
    const double model_line = row.shape == Pad ? .22 : width;
    TriangleMesh mesh = make_cube(4., 8., 3.);
    mesh.translate(100.f, 96.f, 0.f);
    mesh.merge(TriangleMesh{slices_to_mesh(std::vector<ExPolygons>{{ExPolygon(outline)}}, underside, .6, .6)});
    DynamicPrintConfig settings = DynamicPrintConfig::full_print_config();
    settings.set_deserialize_strict({{"enable_support", 1}, {"support_type", "tree(auto)"},
        {"support_style", "organic"}, {"printable_area", "0x0,200x0,200x200,0x200"}, {"layer_height", row.height},
        {"initial_layer_print_height", .2}, {"line_width", model_line}, {"outer_wall_line_width", model_line},
        {"support_line_width", width}, {"support_threshold_angle", 30}, {"support_object_xy_distance", .35},
        {"tree_support_tip_diameter", .8}, {"support_interface_pattern", row.pattern},
        {"support_interface_spacing", 0.}, {"support_interface_top_layers", 2}, {"support_top_z_distance", .2},
        {"support_base_pattern", "hollow"}, {"tree_support_branch_distance_organic", 1.},
        {"tree_support_top_rate", 30}, {"independent_support_layer_height", 0}, {"max_bridge_length", 0.}});
    Model model;
    Print print;
    init_print(std::vector<TriangleMesh>{std::move(mesh)}, print, model, settings, nullptr, false);
    print.process();
    const PrintObject &object = *print.objects().front();
    // All that prints on the layer under the gap of 0.2 mm.
    Polygons contact;
    for (const SupportLayer *layer : object.support_layers())
        if (layer->print_z < underside - .2 + EPSILON && layer->print_z > underside - .2 - row.height + EPSILON)
            for_each_extrusion_path(layer->support_fills, [&contact](const ExtrusionPath &path) {
                append(contact, organic_bead(path.as_polyline(), scale_(path.width)));
            });
    contact = union_(contact);
    if (row.shape == Arms && row.arm < 2. * width) {
        // The dense contact, which keeps to the overhang, rather than the tips, which reach out of it.
        Polygons overhang{Polygon(outline)};
        overhang.front().translate(-object.center_offset());
        const Polygons outside = diff(contact, offset(overhang, scale_(.5 * width + .02)));
        CAPTURE(area(outside) * SCALING_FACTOR * SCALING_FACTOR);
        REQUIRE_FALSE(contact.empty());
        CHECK(area(outside) * SCALING_FACTOR * SCALING_FACTOR < .01);
        return;
    }
    if (row.shape == Arms || row.shape == Pad) {
        Polyline axis = row.shape == Arms ?
            Polyline{Point::new_scale(104.82, from_y + .4), Point::new_scale(104.82, to_y - .4)} :
            Polyline{Point::new_scale(109., 100.), Point::new_scale(109.6, 100.)};
        axis.translate(-object.center_offset());
        const double bare = unscaled<double>(total_length(diff_pl(Polylines{axis}, contact)));
        CAPTURE(bare);
        CHECK(bare < .2);
        return;
    }
    // What the contact must cover: the overhang a line clear of its edge, or all of the bar.
    const double inset = row.shape == Bar ? 0. : width;
    Polygon free_part(outline);
    Polygon beside{Point::new_scale(free_x + inset, 90.), Point::new_scale(120., 90.), Point::new_scale(120., 110.),
        Point::new_scale(free_x + inset, 110.)};
    for (Polygon *polygon : {&free_part, &beside})
        polygon->translate(-object.center_offset());
    const Polygons core = intersection(offset(Polygons{free_part}, -scale_(inset)), Polygons{beside});
    REQUIRE(area(core) > 0.);
    const double uncovered = area(diff(core, contact)) / area(core);
    CAPTURE(uncovered);
    CHECK(uncovered < (row.shape == Bar ? .2 : .05));
}

TEST_CASE("Organic free forks retain a common base under rotated and taller loads", "[TreeSupport][Organic][Fork]")
{
    using namespace organic_tdd;
    // The pair of "Organic trees retain free contacts and connected branching", with several tips under each of its
    // wider pads, is the upright one 6 mm high.
    const auto [angle, height] = GENERATE(table<double, double>({{0., 8.}, {PI / 2., 6.}, {PI / 2., 8.}}));
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    CAPTURE(angle, height, base);
    Fixture input{std::string(angle == 0. ? "fork-upright-" : "fork-rotated-") + std::to_string(int(height)), {}};
    // A common base at Z1.5 admits straight, collision-free carriers to both contact centres at less than the
    // configured 25 degree slow angle, and rotation preserves this witness. The pads stand nearly as far apart as it
    // allows, the higher ones farther, and each is small enough for a single tip in its middle: two trees that did
    // not merge would stand more than a line apart at Z1.5, however their feet widen towards the bed.
    const double away = height > 6. ? 2.8 : 2.;
    for (double side : {-1., 1.})
        input.contacts.push_back({60. - side * away * std::sin(angle), 100. + side * away * std::cos(angle),
                                  1.2, 1.2, height});
    Print print;
    const auto beads = process(input, base, print);
    REQUIRE_FALSE(beads.empty());
    check_contacts(input, beads, print);
    const auto layers = slices(beads);
    check_anchoring(layers);
    const double top = contact_top_z(*print.objects().front(), input.contacts.front());
    CHECK(std::atan2(away, top - 1.5) < 25. * PI / 180.);
    check_common_base(layers);
}

TEST_CASE("Organic narrow roofs retain printable contact through material-domain clipping", "[TreeSupport][Organic][NarrowRoof]")
{
    using namespace organic_tdd;
    name_tbb_thread_pool_threads_set_locale();
    const tbb::global_control limit(tbb::global_control::max_allowed_parallelism, size_t(4));
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    const char *pattern = GENERATE("rectilinear", "spiralinset", "rectilinear_interlaced");
    const int count = GENERATE(1, 2);
    const bool shifted_phase = GENERATE(false, true);
    // The model's .32mm strip survives its .22mm wall flow but is narrower
    // than the .44mm support bead. Its enlarged routing
    // domain can generate infill even when the actual roof mask cannot.
    Fixture input{std::string("narrow-roof-") + pattern + "-" + std::to_string(count) + (shifted_phase ? "-shifted" : ""),
                  {{50., 100., 0.32, 2.4, 2.}}};
    if (shifted_phase) {
        input.contacts.front().x += .13;
        input.contacts.front().y += .07;
        // An earlier independent interface stack changes the final interface
        // phase without changing this pad's own model layer index.
        input.contacts.push_back({55., 100., 1.2, 1.2, 1.});
    }
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_interface_pattern", pattern},
        {"support_interface_top_layers", count}, {"support_interface_loop_pattern", 0},
        {"support_line_width", 0.44}});
    Print print;
    const auto beads = process(input, base, print, &overrides);
    REQUIRE(std::any_of(print.objects().front()->layers().begin(), print.objects().front()->layers().end(),
        [](const Layer *layer) { return !layer->loverhangs.empty(); }));
    const double top = contact_top_z(*print.objects().front(), input.contacts.front());
    const double half_core = input.contacts.front().depth / 2. - line_width;
    const Contact &contact = input.contacts.front();
    const Polyline required{Point::new_scale(contact.x, contact.y - half_core), Point::new_scale(contact.x, contact.y + half_core)};
    for (int i = 0; i < count; ++i) {
        const double z = top - i * layer_height;
        CAPTURE(base, pattern, count, shifted_phase, z);
        Polygons material;
        for (const Bead &bead : beads)
            if (bead.role == erSupportMaterialInterface && std::abs(bead.z - z) <= geometry_tolerance)
                append(material, footprint(bead));
        CHECK(diff_pl(required, offset(union_(material), scale_(geometry_tolerance),
            jtRound, scale_(geometry_tolerance / 4.))).empty());
    }
    check_anchoring(slices(beads));
}

TEST_CASE("Organic sparse roofs retain every disconnected contact beside a broad roof", "[TreeSupport][Organic][SparseContact]")
{
    using namespace organic_tdd;
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    const bool shifted = GENERATE(false, true);
    // Both models print with the .22mm model flow. The small contact is narrower
    // than the .6mm support bead; its routing reserve joins the broad roof.
    Fixture input{std::string("sparse-components") + (shifted ? "-shifted" : ""),
                  {{50., 100., 2., 2., 2.}, {51.38, 100., .48, .48, 2.}}};
    if (shifted)
        for (Contact &contact : input.contacts) { contact.x += .13; contact.y += .07; }
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_interface_pattern", "spiralinset"},
        {"support_interface_top_layers", 2}, {"support_interface_loop_pattern", 0},
        {"support_line_width", .6}, {"support_interface_spacing", .4}});
    Print print;
    const auto beads = process(input, base, print, &overrides);
    const PrintObject &object = *print.objects().front();
    const Contact &small = input.contacts.back();
    Polygons model_material;
    for (const Layer *layer : object.layers())
        if (layer->slice_z >= small.bottom_z - geometry_tolerance &&
            layer->slice_z <= small.bottom_z + layer_height + geometry_tolerance)
            for (const LayerRegion *region : layer->regions())
                for_each_extrusion_path(region->perimeters, [&](const ExtrusionPath &path) {
                    Polyline line = path.as_polyline();
                    line.translate(object.instances().front().shift);
                    append(model_material, offset(line, .5 * scale_(path.width),
                        jtRound, scale_(geometry_tolerance / 4.), etOpenRound));
                });
    // A disappearing test model must not masquerade as lost support contact.
    REQUIRE(area(intersection(union_(model_material), Polygons{small.polygon()})) > 0.);
    const double top = contact_top_z(object, small);
    for (int depth = 0; depth < 2; ++depth) {
        const double z = top - depth * layer_height;
        Polygons material;
        for (const Bead &bead : beads)
            if (bead.role == erSupportMaterialInterface && std::abs(bead.z - z) <= geometry_tolerance)
                append(material, footprint(bead));
        for (const Contact &contact : input.contacts) {
            CAPTURE(base, shifted, z, contact.x, contact.y);
            CHECK(area(intersection(union_(material), Polygons{contact.polygon()})) > 0.);
        }
    }
    check_anchoring(slices(beads));
}

namespace organic_tdd {

Fixture mixed_contact_fixture(bool rotated, bool shifted)
{
    Fixture result{std::string("mixed-contact-") + (rotated ? "vertical" : "horizontal") +
                       (shifted ? "-shifted" : ""),
                   {{50., 100., 2., 2., 2., false}, {52.2, 100., 2.4, .32, 2., false}}};
    TriangleMesh pad = make_cube(2., 2., 1.);
    pad.translate(49.f, 99.f, 2.f);
    TriangleMesh finger = make_cube(2.5, .32, 1.);
    finger.translate(50.9f, 99.84f, 2.f);
    // One watertight prism, including the wide/thin junction; overlapping
    // un-unioned boxes would retain internal faces and change the test input.
    MeshBoolean::cgal::plus(pad, finger);
    if (rotated) {
        pad.translate(-50.f, -100.f, 0.f);
        pad.rotate_z(PI / 2.);
        pad.translate(50.f, 100.f, 0.f);
        for (Contact &contact : result.contacts) {
            const double x = contact.x;
            contact.x = 50. - (contact.y - 100.);
            contact.y = 100. + (x - 50.);
            std::swap(contact.width, contact.depth);
        }
    }
    if (shifted) {
        pad.translate(.13f, .07f, 0.f);
        for (Contact &contact : result.contacts) { contact.x += .13; contact.y += .07; }
        // Change the final interface phase independently of the mixed pad's Z.
        result.contacts.push_back({55., 100., 1.2, 1.2, 1.});
    }
    result.extra_solids.push_back(std::move(pad));
    return result;
}

Polyline mixed_contact_axis(const Contact &broad, const Contact &thin, double support_width)
{
    // Connect the broad-core boundary through the neck to the free tip. Leave
    // one model bead at that tip, as in the isolated narrow-roof test.
    const bool horizontal = thin.width > thin.depth;
    const Vec2d axis = horizontal ? Vec2d(1., 0.) : Vec2d(0., 1.);
    const double root = (horizontal ? broad.width : broad.depth) / 2. - support_width;
    const double tip = (horizontal ? thin.width : thin.depth) / 2. - line_width;
    return Polyline{Point::new_scale(broad.x + root * axis.x(), broad.y + root * axis.y()),
                    Point::new_scale(thin.x + tip * axis.x(), thin.y + tip * axis.y())};
}

} // namespace organic_tdd

TEST_CASE("Organic mixed contact fixtures have a connected printable wide and thin region", "[TreeSupport][Organic][MixedContact][Control]")
{
    using namespace organic_tdd;
    const bool rotated = GENERATE(false, true);
    const bool shifted = GENERATE(false, true);
    Fixture input = mixed_contact_fixture(rotated, shifted);
    TriangleMesh &pad = input.extra_solids.front();
    REQUIRE_FALSE(MeshBoolean::cgal::does_self_intersect(pad));
    REQUIRE(pad.volume() > 0.);
    const auto planes = slice_mesh_ex(pad.its, {1.99f, 2.01f});
    REQUIRE(planes.size() == 2);
    CHECK(planes.front().empty());
    REQUIRE(planes.back().size() == 1);
    Polygons requested{input.contacts[0].polygon(), input.contacts[1].polygon()};
    requested = union_(requested);
    REQUIRE(union_ex(requested).size() == 1);
    const Polygons sliced = to_polygons(planes.back());
    CHECK(diff(requested, offset(sliced, scale_(geometry_tolerance))).empty());
    CHECK(diff(sliced, offset(requested, scale_(geometry_tolerance))).empty());
    // The original component has a broad inset core while the finger does not.
    CHECK_FALSE(offset(requested, -scale_(.44)).empty());
    CHECK(offset(Polygons{input.contacts[1].polygon()}, -scale_(.44)).empty());
    const Polyline required = mixed_contact_axis(input.contacts[0], input.contacts[1], .44);
    CHECK(diff_pl(required, requested).empty());
    CHECK_FALSE(diff_pl(required, Polygons{input.contacts[0].polygon()}).empty());
    const Polygons complete = offset(required, scale_(.44 / 2.), jtRound,
                                    scale_(geometry_tolerance / 4.), etOpenRound);
    CHECK(diff_pl(required, complete).empty());
    const Contact &thin = input.contacts[1];
    const Vec2d half = thin.width > thin.depth ? Vec2d(thin.width / 2. - line_width, 0.) :
                                               Vec2d(0., thin.depth / 2. - line_width);
    const Polyline detached_arm{Point::new_scale(thin.x - half.x(), thin.y - half.y()),
                                Point::new_scale(thin.x + half.x(), thin.y + half.y())};
    Polygons disconnected = offset(detached_arm, scale_(.44 / 2.), jtRound,
                                   scale_(geometry_tolerance / 4.), etOpenRound);
    append(disconnected, offset(requested, -scale_(.44)));
    CHECK_FALSE(diff_pl(required, union_(disconnected)).empty());
    const Point midpoint = required.points.front() + (required.points.back() - required.points.front()) / 2;
    CHECK_FALSE(diff_pl(required, offset(Polyline{midpoint, midpoint + Point::new_scale(.01, .01)},
        scale_(.44 / 2.), jtRound, scale_(geometry_tolerance / 4.), etOpenRound)).empty());
}

TEST_CASE("Organic mixed roofs retain thin appendages beside a surviving broad core", "[TreeSupport][Organic][MixedContact]")
{
    using namespace organic_tdd;
    name_tbb_thread_pool_threads_set_locale();
    const tbb::global_control limit(tbb::global_control::max_allowed_parallelism, size_t(4));
    // Every base with every pattern, and every pair of the other values. The hollow base under a spiral interface with
    // the small pad beside it stays: the bead of a narrow strip of the body once went into that pad.
    const auto [base, pattern, count, rotated, shifted] = GENERATE(table<const char*, std::string, int, bool, bool>({
        { "default",          "rectilinear",            1, true,  false },
        { "default",          "spiralinset",            2, false, true  },
        { "default",          "rectilinear_interlaced", 1, false, true  },
        { "rectilinear",      "rectilinear",            2, true,  true  },
        { "rectilinear",      "spiralinset",            1, false, false },
        { "rectilinear",      "rectilinear_interlaced", 2, false, false },
        { "rectilinear-grid", "rectilinear",            1, false, true  },
        { "rectilinear-grid", "spiralinset",            2, true,  false },
        { "rectilinear-grid", "rectilinear_interlaced", 1, true,  false },
        { "honeycomb",        "rectilinear",            2, false, false },
        { "honeycomb",        "spiralinset",            1, true,  true  },
        { "honeycomb",        "rectilinear_interlaced", 2, true,  true  },
    }));
    Fixture input = mixed_contact_fixture(rotated, shifted);
    input.name += "-" + pattern + "-" + std::to_string(count);
    const double support_width = .44;
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"support_interface_pattern", pattern},
        {"support_interface_top_layers", count}, {"support_interface_loop_pattern", 0},
        {"support_interface_spacing", 0.}, {"support_line_width", support_width}});
    Print print;
    const auto beads = process(input, base, print, &overrides);
    const PrintObject &object = *print.objects().front();
    const Contact &thin = input.contacts[1];
    const Polyline spine = mixed_contact_axis(input.contacts[0], thin, support_width);
    const Polygons target = union_(Polygons{input.contacts[0].polygon(), thin.polygon()});
    const Polygons core = offset(target, -scale_(support_width));
    const Polylines required = diff_pl(spine, core);
    REQUIRE(required.size() == 1);
    Polygons model_material;
    Polygons overhangs;
    for (const Layer *layer : object.layers())
        if (layer->slice_z >= thin.bottom_z - geometry_tolerance &&
            layer->slice_z <= thin.bottom_z + layer_height + geometry_tolerance) {
            append(overhangs, to_polygons(layer->loverhangs));
            for (const LayerRegion *region : layer->regions())
                for (const ExtrusionEntityCollection *paths : {&region->perimeters, &region->fills})
                    for_each_extrusion_path(*paths, [&](const ExtrusionPath &path) {
                        Polyline line = path.as_polyline();
                        line.translate(object.instances().front().shift);
                        append(model_material, offset(line, .5 * scale_(path.width),
                            jtRound, scale_(geometry_tolerance / 4.), etOpenRound));
                    });
        }
    // Certify the thin model itself. The broad model's regular infill may
    // leave gaps; it need not print a continuous copy of the support spine.
    const Vec2d half = thin.width > thin.depth ? Vec2d(thin.width / 2. - line_width, 0.) :
                                               Vec2d(0., thin.depth / 2. - line_width);
    const Polyline model_axis{Point::new_scale(thin.x - half.x(), thin.y - half.y()),
                              Point::new_scale(thin.x + half.x(), thin.y + half.y())};
    REQUIRE(diff_pl(model_axis, offset(union_(model_material), scale_(geometry_tolerance),
        jtRound, scale_(geometry_tolerance / 4.))).empty());
    REQUIRE(area(intersection(union_(model_material), Polygons{input.contacts[0].polygon()})) > 0.);
    Polyline local_spine = spine;
    local_spine.translate(-object.center_offset());
    const Point local_broad = Point::new_scale(input.contacts[0].x, input.contacts[0].y) - object.center_offset();
    const auto source_parts = union_ex(offset(overhangs, scale_(geometry_tolerance), jtRound,
                                               scale_(geometry_tolerance / 4.)));
    REQUIRE(std::any_of(source_parts.begin(), source_parts.end(), [&](const ExPolygon &part) {
        return part.contains(local_broad) && diff_pl(local_spine, to_polygons(part)).empty();
    }));
    const double top = contact_top_z(object, thin);
    for (int depth = 0; depth < count; ++depth) {
        const double z = top - depth * layer_height;
        Polygons material;
        for (const Bead &bead : beads)
            if (bead.role == erSupportMaterialInterface && std::abs(bead.z - z) <= geometry_tolerance)
                append(material, footprint(bead));
        material = offset(union_(material), scale_(geometry_tolerance),
                          jtRound, scale_(geometry_tolerance / 4.));
        CAPTURE(base, pattern, count, rotated, shifted, z);
        // Paths shorter than a quarter bead are not printed: such a dot carries far less material
        // than its round footprint suggests. A pore shorter than that may remain between the beads.
        for (const Polyline &pore : diff_pl(required, material)) {
            CAPTURE(unscaled<double>(pore.length()));
            CHECK(pore.length() < 0.25 * scale_(support_width));
        }
        // The top contact owns the broad core.
        if (depth == 0) {
            if (pattern == "spiralinset")
                CHECK(diff_pl(to_polylines(core), material).empty());
            else
                CHECK(diff(core, material).empty());
        }
    }
    const auto layers = slices(beads);
    check_anchoring(layers);
    check_model_clearance(object, layers, 0., false);
}

TEST_CASE("Organic layer material preserves interleaved finite bead geometry", "[TreeSupport][Organic][BasePatterns]")
{
    using namespace organic_tdd;
    const std::vector<Bead> beads{
        {Point::new_scale(-1., 0.), Point::new_scale(1., 0.), .1, .1, .22, erSupportMaterial},
        {Point::new_scale(0., -1.), Point::new_scale(0., 1.), .18, .04, .44, erSupportMaterialInterface},
        {Point::new_scale(-1., -.5), Point::new_scale(1., .5), .1, .1, .3, erSupportMaterial},
        {Point::new_scale(-1., 1.), Point::new_scale(1., 1.), .14, .04, .22, erSupportMaterial},
        {Point::new_scale(-1., -1.), Point::new_scale(1., 1.), .18001, .06, .22, erSupportMaterialInterface},
        // A path: a sharp turn, back over itself, round to its start and on from there at another width. Then a bead as
        // wide as the last one, apart from it.
        {Point::new_scale(0., 0.), Point::new_scale(3., 0.), .3, .1, .3, erSupportMaterial},
        {Point::new_scale(3., 0.), Point::new_scale(0., .4), .3, .1, .3, erSupportMaterial},
        {Point::new_scale(0., .4), Point::new_scale(2., .4), .3, .1, .3, erSupportMaterial},
        {Point::new_scale(2., .4), Point::new_scale(1., .4), .3, .1, .3, erSupportMaterial},
        {Point::new_scale(1., .4), Point::new_scale(1., 3.), .3, .1, .3, erSupportMaterial},
        {Point::new_scale(1., 3.), Point::new_scale(0., 0.), .3, .1, .3, erSupportMaterial},
        {Point::new_scale(0., 0.), Point::new_scale(-2., 1.), .3, .1, .5, erSupportMaterial},
        {Point::new_scale(-2., 1.), Point::new_scale(-2., 3.), .3, .1, .3, erSupportMaterial},
        {Point::new_scale(0., 3.), Point::new_scale(0., 5.), .3, .1, .3, erSupportMaterial},
    };
    // Independent small all-at-once reference retains the former grouping
    // semantics, including quantized Z buckets and last-bead slab metadata.
    std::map<long long, Slice> expected;
    for (const Bead &bead : beads) {
        Slice &slice = expected[std::llround(bead.z / geometry_tolerance)];
        slice.z = bead.z;
        slice.height = bead.height;
        append(slice.material, footprint(bead));
    }
    const auto actual = slices(beads);
    REQUIRE(actual.size() == expected.size());
    size_t i = 0;
    for (const auto &entry : expected) {
        CHECK_THAT(actual[i].z, Catch::Matchers::WithinAbs(entry.second.z, 1e-12));
        CHECK_THAT(actual[i].height, Catch::Matchers::WithinAbs(entry.second.height, 1e-12));
        // The arcs round the ends of a bead and round the turns of a path have their points elsewhere.
        const Polygons one_by_one = union_(entry.second.material);
        CHECK(diff(actual[i].material, offset(one_by_one, scaled<float>(geometry_tolerance))).empty());
        CHECK(diff(one_by_one, offset(actual[i].material, scaled<float>(geometry_tolerance))).empty());
        ++i;
    }
    CHECK(slices({}).empty());
}

TEST_CASE("Organic base pattern selections survive a project round trip", "[TreeSupport][Organic][BasePatterns]")
{
    using namespace organic_tdd;
    const char *base = GENERATE("default", "hollow", "rectilinear", "rectilinear-grid", "honeycomb", "lightning");
    CAPTURE(base);
    DynamicPrintConfig settings = config(base);
    const std::vector<std::string> patterns{"default", "hollow", "rectilinear", "rectilinear-grid", "honeycomb", "lightning"};
    const auto position = std::find(patterns.begin(), patterns.end(), base);
    REQUIRE(position != patterns.end());
    const std::string &object_base = patterns[(size_t(position - patterns.begin()) + 1) % patterns.size()];
    Model source;
    Print print;
    init_print(std::vector<TriangleMesh>{make_cube(1., 1., 1.)}, print, source, settings, nullptr, false);
    DynamicPrintConfig object_pattern;
    object_pattern.set_deserialize_strict("support_base_pattern", object_base);
    source.objects.front()->config.apply(object_pattern);
    ScopedTemporaryDir source_backup("organic-pattern-source");
    source.set_backup_path(source_backup.string());
    ScopedTemporaryFile file(".3mf");
    PlateData plate;
    plate.plate_index = 0;
    plate.objects_and_instances.emplace_back(0, 0);
    StoreParams params;
    params.path = file.string();
    params.model = &source;
    params.config = &settings;
    params.plate_data_list.push_back(&plate);
    params.strategy = SaveStrategy::Silence;
    REQUIRE(store_bbs_3mf(params));

    Model restored;
    ScopedTemporaryDir restored_backup("organic-pattern-restored");
    restored.set_backup_path(restored_backup.string());
    DynamicPrintConfig imported;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    PlateDataPtrs plates;
    std::vector<Preset *> presets;
    const ScopeGuard cleanup([&] {
        release_PlateData_list(plates);
        for (Preset *preset : presets) delete preset;
    });
    bool bbl = false, orca = false;
    Semver version;
    REQUIRE(load_bbs_3mf(file.string().c_str(), &imported, &substitutions, &restored, &plates, &presets,
        &bbl, &orca, &version, nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig | LoadStrategy::Silence));
    REQUIRE(restored.objects.size() == 1);
    CHECK(imported.opt_serialize("support_base_pattern") == base);
    CHECK(restored.objects.front()->config.opt_serialize("support_base_pattern") == object_base);
}

TEST_CASE("Organic explicit base infill ignores absorbed contours inside the common body", "[TreeSupport][Organic][BasePatterns]")
{
    using namespace organic_tdd;
    const char *base = GENERATE("rectilinear", "rectilinear-grid", "honeycomb");
    const auto single = cylinder_paths(base, false, false);
    const auto many = cylinder_paths(base, true, false);
    const Flow flow(float(line_width), float(layer_height), 0.2f);
    const Polygons core{make_circle_num_segments(scale_(3.), 256)};
    std::optional<bool> previous_horizontal;
    for (int i = 0; i < 50; ++i) {
        const double z = 1. + i * layer_height;
        const Polygons original = at_z(single, z), combined = at_z(many, z);
        CAPTURE(base, z);
        CHECK_FALSE(intersection(combined, core).empty());
        CHECK(diff(original, offset(combined, scale_(geometry_tolerance), jtRound,
            scale_(geometry_tolerance / 4.))).empty());
        CHECK(diff(combined, offset(original, scale_(geometry_tolerance), jtRound,
            scale_(geometry_tolerance / 4.))).empty());
        // Permit only the same two seam anchors as the analytic cylinder test,
        // not a duplicate perimeter for each redundant positive contour.
        CHECK(std::abs(bead_length(single, z) - bead_length(many, z)) <= 12. * flow.spacing());
        if (i == 0) continue; // The first support layer has its own solid base policy.
        double horizontal = 0., vertical = 0., rising = 0., falling = 0.;
        for (const Bead &bead : single) {
            if (std::abs(bead.z - z) > geometry_tolerance) continue;
            const Vec2d a = unscaled(bead.a), b = unscaled(bead.b);
            if (((a + b) / 2.).norm() > 2.5) continue; // Excludes the R4 outer wall and boundary connectors.
            const Vec2d direction = b - a;
            const double length = direction.norm();
            if (std::abs(direction.y()) <= geometry_tolerance) horizontal += length;
            else if (std::abs(direction.x()) <= geometry_tolerance) vertical += length;
            else if (std::abs(std::abs(direction.y()) - std::sqrt(3.) * std::abs(direction.x())) <= 2. * geometry_tolerance) {
                if (direction.x() * direction.y() > 0.) rising += length;
                else falling += length;
            }
        }
        if (std::string(base) == "honeycomb") {
            CHECK(horizontal > line_width);
            CHECK(rising > line_width);
            CHECK(falling > line_width);
        } else if (std::string(base) == "rectilinear-grid") {
            const bool is_horizontal = horizontal > line_width;
            CHECK(is_horizontal != (vertical > line_width));
            if (previous_horizontal) CHECK(is_horizontal != *previous_horizontal);
            previous_horizontal = is_horizontal;
        } else {
            CHECK(horizontal > line_width);
            CHECK(vertical <= geometry_tolerance);
            CHECK(rising <= geometry_tolerance);
            CHECK(falling <= geometry_tolerance);
        }
    }
}

TEST_CASE("Organic hollow selection prints the default base", "[TreeSupport][Organic][BasePatterns]")
{
    using namespace organic_tdd;
    // Both print the walls of the branch bodies, so the tests over the base patterns leave hollow out, and lightning,
    // which prints rectilinear.
    const Fixture input = fixture("pair");
    Print default_print, hollow_print;
    const auto expected = process(input, "default", default_print);
    const auto actual = process(input, "hollow", hollow_print);
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        CAPTURE(i, expected[i].z);
        CHECK(actual[i].a == expected[i].a);
        CHECK(actual[i].b == expected[i].b);
        CHECK_THAT(actual[i].z, Catch::Matchers::WithinAbs(expected[i].z, geometry_tolerance));
        CHECK(actual[i].role == expected[i].role);
    }
}

TEST_CASE("Organic lightning selection retains rectilinear output and its selected setting", "[TreeSupport][Organic][BasePatterns]")
{
    using namespace organic_tdd;
    const int walls = GENERATE(0, 1, 2);
    Fixture input = fixture("pair");
    input.name = "lightning-fallback-walls" + std::to_string(walls);
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict("tree_support_wall_count", std::to_string(walls));
    Print reference_print, selected_print;
    const auto reference = process(input, "rectilinear", reference_print, &overrides);
    const auto selected = process(input, "lightning", selected_print, &overrides);
    CHECK(selected_print.objects().front()->config().support_base_pattern.value == smpLightning);
    const SupportParameters parameters(*selected_print.objects().front());
    CHECK(parameters.base_fill_pattern != ipLightning);
    check_contacts(input, selected, selected_print);
    check_anchoring(slices(selected));
    for (ExtrusionRole role : {erSupportMaterial, erSupportMaterialInterface}) {
        std::vector<Bead> expected_role, actual_role;
        for (const Bead &bead : reference) if (bead.role == role) expected_role.push_back(bead);
        for (const Bead &bead : selected) if (bead.role == role) actual_role.push_back(bead);
        const auto expected = slices(expected_role), actual = slices(actual_role);
        REQUIRE(expected.size() == actual.size());
        for (size_t i = 0; i < expected.size(); ++i) {
            CAPTURE(walls, int(role), expected[i].z);
            CHECK_THAT(actual[i].z, Catch::Matchers::WithinAbs(expected[i].z, geometry_tolerance));
            CHECK_THAT(bead_length(actual_role, actual[i].z),
                Catch::Matchers::WithinAbs(bead_length(expected_role, expected[i].z), geometry_tolerance));
            CHECK(diff(actual[i].material, offset(expected[i].material, scale_(geometry_tolerance), jtRound,
                scale_(geometry_tolerance / 4.))).empty());
            CHECK(diff(expected[i].material, offset(actual[i].material, scale_(geometry_tolerance), jtRound,
                scale_(geometry_tolerance / 4.))).empty());
        }
    }
}

namespace organic_tdd {

void set_contact_modifier(Model &model, const Contact &contact, bool painted, bool enforce)
{
    ModelObject &object = *model.objects.front();
    if (!painted) {
        TriangleMesh box = make_cube(contact.width, contact.depth, 1.6);
        box.translate(float(contact.x - contact.width / 2.), float(contact.y - contact.depth / 2.),
                      float(contact.bottom_z - .2));
        ModelVolume *volume = object.add_volume(std::move(box));
        volume->set_type(enforce ? ModelVolumeType::SUPPORT_ENFORCER : ModelVolumeType::SUPPORT_BLOCKER);
        return;
    }
    ModelVolume &volume = *object.volumes.front();
    const TriangleMesh &mesh = volume.mesh();
    TriangleSelector selector(mesh);
    size_t selected = 0;
    for (size_t i = 0; i < mesh.its.indices.size(); ++i) {
        const auto &face = mesh.its.indices[i];
        bool matches = true;
        for (int j = 0; j < 3; ++j) {
            const Vec3d vertex = volume.get_matrix() * mesh.its.vertices[face[j]].cast<double>();
            matches = matches && std::abs(vertex.z() - contact.bottom_z) < geometry_tolerance &&
                std::abs(vertex.x() - contact.x) <= contact.width / 2. + geometry_tolerance &&
                std::abs(vertex.y() - contact.y) <= contact.depth / 2. + geometry_tolerance;
        }
        if (matches) {
            selector.set_facet(int(i), enforce ? EnforcerBlockerType::ENFORCER : EnforcerBlockerType::BLOCKER);
            ++selected;
        }
    }
    REQUIRE(selected == 2);
    volume.supported_facets.set(selector);
}

Fixture corridor_fixture(double gap, bool rotated)
{
    Fixture result{"corridor-" + std::to_string(gap) + (rotated ? "-rotated" : ""),
                   {{50., 100., 2., 2., 2., false}}};
    // Subtract one through-channel from one solid arch. Unioning three boxes
    // creates degenerate coplanar triangulation at the closed passage's seams.
    TriangleMesh body = make_cube(10., 8., 3.25);
    body.translate(45.f, 96.f, 0.f);
    TriangleMesh channel = make_cube(gap, 8.5, 2.25);
    channel.translate(float(50. - gap / 2.), 95.75f, -.25f);
    MeshBoolean::cgal::minus(body, channel);
    if (rotated) {
        body.translate(-50.f, -100.f, 0.f);
        body.rotate_z(PI / 2.);
        body.translate(50.f, 100.f, 0.f);
    }
    result.extra_solids.push_back(std::move(body));
    return result;
}

} // namespace organic_tdd

TEST_CASE("Organic support modifiers select the requested contacts in their own frame", "[TreeSupport][Organic][Boundary]")
{
    using namespace organic_tdd;
    name_tbb_thread_pool_threads_set_locale();
    const tbb::global_control limit(tbb::global_control::max_allowed_parallelism, size_t(4));
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    const bool painted = GENERATE(false, true);
    const bool enforce = GENERATE(false, true);
    Fixture input{std::string(enforce ? "enforced-" : "blocked-") + (painted ? "paint" : "volume"),
                  {{50., 98., 2., 2., 2.}, {50., 102., 2., 2., 2.}}};
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"max_bridge_length", 0.}, {"bridge_no_support", 0},
        {"support_remove_small_overhang", 0}, {"support_critical_regions_only", 0}});
    if (enforce) overrides.set_deserialize_strict({{"support_type", "tree(manual)"}});
    Print print;
    const auto beads = process(input, base, print, &overrides, [&](Model &model) {
        set_contact_modifier(model, input.contacts.front(), painted, enforce);
    });
    const PrintObject &object = *print.objects().front();
    CAPTURE(base, painted, enforce);
    for (size_t i = 0; i < input.contacts.size(); ++i) {
        const Contact &contact = input.contacts[i];
        const double z = contact_top_z(object, contact);
        Polygons material;
        for (const Bead &bead : beads)
            if (bead.role == erSupportMaterialInterface && std::abs(bead.z - z) <= geometry_tolerance)
                append(material, footprint(bead));
        const Polygon target = contact.polygon(.5);
        const bool requested = enforce ? i == 0 : i == 1;
        CAPTURE(i, z, requested);
        if (requested)
            CHECK(diff_pl(Polyline{Point::new_scale(contact.x, contact.y - .25),
                                   Point::new_scale(contact.x, contact.y + .25)},
                offset(union_(material), scale_(geometry_tolerance), jtRound,
                       scale_(geometry_tolerance / 4.))).empty());
        else
            CHECK(intersection(material, Polygons{target}).empty());
        if (!painted && !enforce && i == 0)
            for (const Bead &bead : beads) {
                if (bead.z - bead.height / 2. <= contact.bottom_z - .2 + geometry_tolerance) continue;
                if (bead.z - bead.height / 2. >= contact.bottom_z + 1.4 - geometry_tolerance) continue;
                CHECK(intersection(footprint(bead), Polygons{contact.polygon(geometry_tolerance)}).empty());
            }
    }
    REQUIRE_FALSE(beads.empty());
    check_model_clearance(object, slices(beads), 0., false);
}

TEST_CASE("Organic corridor fixtures retain a roof above the declared physical passage", "[TreeSupport][Organic][Boundary][Control]")
{
    using namespace organic_tdd;
    const double gap = GENERATE(.375, 4.25);
    const bool rotated = GENERATE(false, true);
    Fixture input = corridor_fixture(gap, rotated);
    TriangleMesh &mesh = input.extra_solids.front();
    CAPTURE(gap, rotated);
    REQUIRE_FALSE(MeshBoolean::cgal::does_self_intersect(mesh));
    REQUIRE(mesh.volume() > 0.);
    const auto planes = slice_mesh_ex(mesh.its, {1.f, 2.5f});
    REQUIRE(planes.size() == 2);
    const Point centre = Point::new_scale(50., 100.);
    CHECK_FALSE(contains(to_polygons(planes.front()), centre));
    CHECK(contains(to_polygons(planes.back()), centre));
    // Declared minimum XY clearance is .22 mm in the integration case. This
    // is an input-derived impossibility witness, not a failed routing result.
    const Polygons forbidden = offset(to_polygons(planes.front()), scale_(.22));
    if (gap < .44) CHECK(contains(forbidden, centre));
    else CHECK_FALSE(contains(forbidden, centre));
}

TEST_CASE("Organic supports use a printable corridor and reject a closed passage", "[TreeSupport][Organic][Boundary]")
{
    using namespace organic_tdd;
    name_tbb_thread_pool_threads_set_locale();
    const tbb::global_control limit(tbb::global_control::max_allowed_parallelism, size_t(4));
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    const double gap = GENERATE(.375, 4.25);
    const bool rotated = GENERATE(false, true);
    Fixture input = corridor_fixture(gap, rotated);
    // Organic's reduced overhang clearance is half the external-perimeter
    // width. Fix both inputs so the declared minimum is .22, not an assumed .35.
    DynamicPrintConfig overrides;
    overrides.set_deserialize_strict({{"outer_wall_line_width", .44}, {"max_bridge_length", 0.},
        {"bridge_no_support", 0}, {"support_remove_small_overhang", 0}, {"support_critical_regions_only", 0}});
    Print print;
    const auto beads = process(input, base, print, &overrides);
    const PrintObject &object = *print.objects().front();
    const TreeSupport3D::TreeSupportMeshGroupSettings mesh_settings(object);
    const TreeSupport3D::TreeSupportSettings tree_settings(mesh_settings, object.slicing_parameters());
    REQUIRE_THAT(unscaled<double>(mesh_settings.support_xy_distance_overhang),
                 Catch::Matchers::WithinAbs(.22, geometry_tolerance));
    REQUIRE_THAT(unscaled<double>(tree_settings.xy_min_distance),
                 Catch::Matchers::WithinAbs(.22, geometry_tolerance));
    const double z = contact_top_z(object, input.contacts.front());
    Polygons material;
    for (const Bead &bead : beads)
        if (bead.role == erSupportMaterialInterface && std::abs(bead.z - z) <= geometry_tolerance)
            append(material, footprint(bead));
    const Polyline target = rotated ? Polyline{Point::new_scale(49.5, 100.), Point::new_scale(50.5, 100.)} :
                                     Polyline{Point::new_scale(50., 99.5), Point::new_scale(50., 100.5)};
    CAPTURE(base, gap, rotated, z);
    if (gap > .44) {
        Polygons source_overhang;
        for (const Layer *layer : object.layers())
            if (layer->slice_z >= 2. - geometry_tolerance && layer->slice_z <= 2. + layer_height + geometry_tolerance)
                append(source_overhang, to_polygons(layer->loverhangs));
        Polyline local = target;
        local.translate(-object.center_offset());
        REQUIRE(diff_pl(local, offset(union_(source_overhang), scale_(geometry_tolerance))).empty());
        REQUIRE_FALSE(beads.empty());
        CHECK(diff_pl(target, offset(union_(material), scale_(geometry_tolerance), jtRound,
                                    scale_(geometry_tolerance / 4.))).empty());
    } else {
        CHECK(intersection_pl(target, union_(material)).empty());
    }
    const auto layers = slices(beads);
    check_model_clearance(object, layers, 0., false);
    for (const Slice &layer : layers) {
        if (layer.z <= first_layer_height + geometry_tolerance) continue;
        const Polygons forbidden = offset(model_at(object, layer.z - layer.height / 2.),
                                          scale_(.22 - geometry_tolerance));
        CHECK(intersection(layer.material, forbidden).empty());
    }
}

TEST_CASE("Organic branches bypass a suspended volume blocker without losing the contact", "[TreeSupport][Organic][Boundary][Routing]")
{
    using namespace organic_tdd;
    name_tbb_thread_pool_threads_set_locale();
    const tbb::global_control limit(tbb::global_control::max_allowed_parallelism, size_t(4));
    const char *base = GENERATE("default", "rectilinear", "rectilinear-grid", "honeycomb");
    const bool rotated = GENERATE(false, true);
    const Polygon obstacle = Contact{50., 100., rotated ? 6. : 1., rotated ? 1. : 6.}.polygon();
    for (const bool blocked : {false, true}) {
        Fixture input{std::string("suspended-blocker-") + (rotated ? "rotated-" : "upright-") +
                      (blocked ? "enabled" : "control"), {{50., 100., 2., 2., 6.}}};
        DynamicPrintConfig overrides;
        overrides.set_deserialize_strict({{"max_bridge_length", 0.}, {"bridge_no_support", 0},
            {"support_remove_small_overhang", 0}, {"support_critical_regions_only", 0}});
        Print print;
        const auto beads = process(input, base, print, &overrides, [&](Model &model) {
            if (!blocked) return;
            TriangleMesh box = rotated ? make_cube(6., 1., 1.) : make_cube(1., 6., 1.);
            box.translate(rotated ? 47.f : 49.5f, rotated ? 99.5f : 97.f, 2.5f);
            model.objects.front()->add_volume(std::move(box))->set_type(ModelVolumeType::SUPPORT_BLOCKER);
        });
        CAPTURE(base, rotated, blocked);
        REQUIRE_FALSE(beads.empty());
        const PrintObject &object = *print.objects().front();
        const double z = contact_top_z(object, input.contacts.front());
        // The volume is sliced at layer midplanes. Align both faces with layer
        // boundaries so a partial physical bead cannot bypass the volume test.
        for (const double face_z : {2.5, 3.5})
            REQUIRE(std::any_of(object.layers().begin(), object.layers().end(), [face_z](const Layer *layer) {
                return std::abs(layer->print_z - face_z) <= geometry_tolerance;
            }));
        Polygons contact_material;
        bool occupied_without_blocker = false;
        for (const Bead &bead : beads) {
            if (bead.role == erSupportMaterialInterface && std::abs(bead.z - z) <= geometry_tolerance)
                append(contact_material, footprint(bead));
            const double overlap_z = std::min(bead.z, 3.5) - std::max(bead.z - bead.height, 2.5);
            if (overlap_z <= geometry_tolerance) continue;
            const bool intersects = !intersection(footprint(bead), Polygons{obstacle}).empty();
            if (blocked) CHECK_FALSE(intersects);
            else occupied_without_blocker |= intersects;
        }
        if (!blocked) REQUIRE(occupied_without_blocker);
        CHECK(diff_pl(Polyline{Point::new_scale(50., 99.75), Point::new_scale(50., 100.25)},
            offset(union_(contact_material), scale_(geometry_tolerance), jtRound,
                   scale_(geometry_tolerance / 4.))).empty());
        check_model_clearance(object, slices(beads), 0., false);
    }
}
