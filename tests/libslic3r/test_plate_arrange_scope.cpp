#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/PlateArrangeScope.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/libslic3r.h"
#include <cstddef>
#include <string>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::arrangement;
using Catch::Matchers::WithinAbs;

namespace {
// A square instance footprint of `side` mm, lower-left corner at its origin.
ArrangePolygon square(double side)
{
    ArrangePolygon item;
    item.poly    = ExPolygon(Polygon({Point(0, 0), Point(scaled(side), 0), Point(scaled(side), scaled(side)),
                                      Point(0, scaled(side))}));
    item.bed_idx = 0;
    return item;
}

ArrangeParams quiet_params(double gap)
{
    ArrangeParams params{scaled(gap)};
    params.progressind = [](unsigned, std::string) {};
    return params;
}

// A bed of `size` mm in its own coordinates, and where it sits on the workspace.
BoundingBox own_bed(double size) { return BoundingBox(Point(0, 0), Point(scaled(size), scaled(size))); }

BoundingBox workspace_bed(const Vec2d& origin, double size)
{
    BoundingBox bed = own_bed(size);
    bed.translate(Point(scaled(origin)));
    return bed;
}

struct WorkspaceInstance
{
    int    owner;          // Plate whose instance this is.
    bool   reaches_active; // Its outline reaches onto the active plate.
    double side;
};
} // namespace

TEST_CASE("Arranging a workspace of independent plates packs only the active plate", "[PlateArrangeScope]")
{
    // The Arrange command and the plate's own Arrange both stay on the active plate.
    const bool whole_workspace = GENERATE(true, false);
    const PlateArrangeScope scope = plate_arrange_scope(true, whole_workspace, 2);

    CHECK(scope.one_plate());
    CHECK(scope.plate == 2);
    CHECK(scope.own_bed);
    CHECK(scope.packs(true, false));
    CHECK(scope.packs(true, true));
    // Another plate's object that reaches onto this bed keeps its own plate and filaments.
    CHECK_FALSE(scope.packs(false, true));
    CHECK_FALSE(scope.packs(false, false));
}

TEST_CASE("Ordinary projects keep Orca's arrangement scope", "[PlateArrangeScope]")
{
    const PlateArrangeScope workspace = plate_arrange_scope(false, true, 2);
    CHECK_FALSE(workspace.one_plate());
    CHECK(workspace.plate == -1);
    CHECK_FALSE(workspace.own_bed);

    const PlateArrangeScope plate = plate_arrange_scope(false, false, 2);
    CHECK(plate.one_plate());
    CHECK(plate.plate == 2);
    CHECK_FALSE(plate.own_bed);
    CHECK(plate.packs(true, false));
    // Orca also packs an object that merely reaches onto the arranged plate.
    CHECK(plate.packs(false, true));
    CHECK_FALSE(plate.packs(false, false));
}

TEST_CASE("A heterogeneous workspace arranges the active plate's own objects on its own bed", "[PlateArrangeScope]")
{
    // Plate 0 is a 256 mm printer at the workspace origin; the active plate 1 is a 350 mm
    // printer the user moved to a free position, away from Orca's uniform plate grid.
    const BoundingBox other_bed = workspace_bed(Vec2d(0., 0.), 256.);
    const Vec2d       active_origin(436.5, -112.25);
    const double      active_size = 350.;
    const BoundingBox active_bed = workspace_bed(active_origin, active_size);

    // Four 150 mm parts fit two by two on the 350 mm bed, but not on the 256 mm one.
    const std::vector<WorkspaceInstance> workspace{
        {1, false, 150.}, {1, false, 150.}, {1, false, 150.}, {1, false, 150.},
        {0, false, 50.},  // another plate's object
        {0, true, 40.},   // another plate's object reaching over onto the active plate
    };

    const PlateArrangeScope scope = plate_arrange_scope(true, true, 1);
    ArrangePolygons packed;
    std::vector<size_t> sources;
    for (size_t i = 0; i < workspace.size(); ++i)
        if (scope.packs(workspace[i].owner == scope.plate, workspace[i].reaches_active)) {
            packed.push_back(square(workspace[i].side));
            sources.push_back(i);
        }
    REQUIRE(packed.size() == 4);
    for (size_t source : sources)
        CHECK(workspace[source].owner == 1);

    // The arranger packs into the active printer's own bed, in bed coordinates.
    arrange(packed, own_bed(active_size), quiet_params(2.));
    place_on_own_bed(packed, active_origin);

    for (const ArrangePolygon& item : packed) {
        REQUIRE(item.is_arranged());
        const BoundingBox placed = item.transformed_poly().contour.bounding_box();
        CHECK(active_bed.contains(placed));
        CHECK_FALSE(other_bed.overlap(placed));
    }
}

TEST_CASE("Objects that do not fit an independent plate's bed keep their place", "[PlateArrangeScope]")
{
    const Vec2d origin(600., -40.);
    ArrangePolygons items(3, square(10.));
    items[0].translation = scaled(Vec2d(20., 30.));
    items[1].translation = scaled(Vec2d(5., 5.)); // the arranger's place on its next, virtual bed
    items[1].bed_idx     = 1;
    items[2].translation = scaled(Vec2d(7., 9.));
    items[2].bed_idx     = UNARRANGED;

    place_on_own_bed(items, origin);

    REQUIRE(items[0].bed_idx == 0);
    CHECK_THAT(unscaled(items[0].translation.x()), WithinAbs(620., 1e-5));
    CHECK_THAT(unscaled(items[0].translation.y()), WithinAbs(-10., 1e-5));
    // Neither is applied to its instance, so neither lands beyond the plate.
    CHECK_FALSE(items[1].is_arranged());
    CHECK_FALSE(items[2].is_arranged());
}

TEST_CASE("A printer's bed exclusion areas become one rectangle per four points", "[PlateArrangeScope]")
{
    const Pointfs area{{0., 0.},     {20., 0.},   {20., 15.},  {0., 15.},
                       {230., 240.}, {256., 240.}, {256., 256.}, {230., 256.},
                       {100., 100.}, {110., 100.}}; // an incomplete run draws nothing
    const std::vector<BoundingBoxf> boxes = bed_exclude_area_boxes(area);

    REQUIRE(boxes.size() == 2);
    CHECK_THAT(boxes[0].min.x(), WithinAbs(0., 1e-12));
    CHECK_THAT(boxes[0].min.y(), WithinAbs(0., 1e-12));
    CHECK_THAT(boxes[0].max.x(), WithinAbs(20., 1e-12));
    CHECK_THAT(boxes[0].max.y(), WithinAbs(15., 1e-12));
    CHECK_THAT(boxes[1].min.x(), WithinAbs(230., 1e-12));
    CHECK_THAT(boxes[1].min.y(), WithinAbs(240., 1e-12));
    CHECK_THAT(boxes[1].max.x(), WithinAbs(256., 1e-12));
    CHECK_THAT(boxes[1].max.y(), WithinAbs(256., 1e-12));
    CHECK(bed_exclude_area_boxes({}).empty());
}
