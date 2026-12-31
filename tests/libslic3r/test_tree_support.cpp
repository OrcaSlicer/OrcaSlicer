#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <math.h>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>
#include <tbb/task_group.h>

#include "libslic3r/Support/OrganicToolpaths.hpp"
#include "libslic3r/Support/SupportCommon.hpp"
#include "libslic3r/Support/SupportLayer.hpp"
#include "libslic3r/Support/TreeSupport3D.hpp"
#include "libslic3r/Support/TreeSupportCommon.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"

TEST_CASE("Organic walls trimmed by fill are not printed as dashes", "[TreeSupport][WallTrim]")
{
    using namespace Slic3r;
    const coord_t  width = scaled<coord_t>(0.44);
    const Polyline axis{ Point(0, 0), Point::new_scale(10., 0.) };
    auto stretch = [](double from, double to) {
        return Polygon{ Point::new_scale(from, -1.), Point::new_scale(to, -1.), Point::new_scale(to, 1.), Point::new_scale(from, 1.) };
    };
    // Covered from 0.2 to 7 mm except for slits of 50 and 100 microns, and for 0.1 mm at 8.5 mm.
    const Polygons covered{ stretch(0.2, 3.), stretch(3.05, 4.5), stretch(4.6, 7.), stretch(8.5, 8.6) };
    std::vector<std::pair<double, double>> parts;
    for (const Polyline &part : organic_uncovered_wall_parts(axis, covered, width)) {
        const BoundingBox box = get_extents(part);
        parts.emplace_back(unscaled<double>(box.min.x()), unscaled<double>(box.max.x()));
    }
    std::sort(parts.begin(), parts.end());
    CAPTURE(parts.size());
    REQUIRE_FALSE(parts.empty());
    for (size_t i = 0; i < parts.size(); ++i) {
        CAPTURE(parts[i].first, parts[i].second);
        // Only a piece continuing the wall beyond an end of the axis may be shorter than a bead.
        if (parts[i].first > 0. && parts[i].second < 10.)
            CHECK(parts[i].second - parts[i].first >= 0.44);
        // Printed parts are not separated by a covered stretch shorter than a bead.
        if (i > 0)
            CHECK(parts[i].first - parts[i - 1].second >= 0.44);
    }
    // Uncovered stretches of a bead or more are printed, across the short covered one at 8.5 mm.
    CHECK_THAT(parts.front().first, Catch::Matchers::WithinAbs(0., 1e-6));
    CHECK_THAT(parts.front().second, Catch::Matchers::WithinAbs(0.2, 1e-6));
    CHECK_THAT(parts.back().first, Catch::Matchers::WithinAbs(7., 1e-6));
    CHECK_THAT(parts.back().second, Catch::Matchers::WithinAbs(10., 1e-6));
}

TEST_CASE("Organic paths shorter than a bead leave an interface to its fill", "[TreeSupport][WallTrim][Regression]")
{
    using namespace Slic3r;
    // A bead of a varying width is trimmed path by path, each shorter than it is wide. One the fill covers all along
    // would print over it. One leaving the fill goes on whole, as a longer wall would.
    const Polyline path{ Point(0, 0), Point::new_scale(.2, 0.) };
    const auto     fill = [](double to) {
        return Polygons{ Polygon{ Point::new_scale(-1., -1.), Point::new_scale(to, -1.), Point::new_scale(to, 1.),
            Point::new_scale(-1., 1.) } };
    };
    CHECK(organic_uncovered_wall_parts(path, fill(1.), scaled<coord_t>(.44)).empty());
    const Polylines leaving = organic_uncovered_wall_parts(path, fill(.1), scaled<coord_t>(.44));
    REQUIRE(leaving.size() == 1);
    CHECK_THAT(unscaled<double>(leaving.front().length()), Catch::Matchers::WithinAbs(.2, 1e-3));
}

TEST_CASE("Organic material of a layer found again is that of the beads it has by then", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using Beads = std::vector<OrganicLayerMaterial::Bead>;
    const double width = scaled<double>(0.4);
    const auto bead = [](const double x0, const double y0, const double x1, const double y1) {
        return Polyline(Point::new_scale(x0, y0), Point::new_scale(x1, y1));
    };
    // A hundred beads: a comb of lines apart from each other, every tenth of them crossing the others. They are united
    // in groups of 32, so in four.
    Beads beads;
    for (int i = 0; i < 100; ++ i)
        beads.emplace_back(i % 10 == 9 ? bead(0.1 * i, -1., 0.1 * i, 51.) : bead(0., 0.5 * i, 10., 0.5 * i), width);
    OrganicLayerMaterial material;
    // Whether it covers what the beads do, each grown by itself, to within microns and in two thirds of the points at
    // most, and how many groups were united for that. The same beads give the very same polygons again.
    const auto check = [&material](const Beads &now, const size_t united) {
        const Polygons found = material.unite(now);
        Polygons       all;
        for (const auto &[axis, width] : now)
            append(all, organic_bead(axis, width));
        all = union_(all);
        // Its arcs lie inside those of the beads by up to about two microns, and by less than a tenth of one outside.
        CHECK(offset(diff(found, all), - float(SCALED_EPSILON)).empty());
        CHECK(offset(diff(all, found), - scaled<float>(0.0012)).empty());
        CHECK(3 * count_points(found) <= 2 * count_points(all));
        CHECK(material.united() == united);
        OrganicLayerMaterial again = material;
        CHECK(again.unite(now) == found);
    };
    check(beads, 4);
    check(beads, 0);
    SECTION("where beads go") {
        beads.erase(beads.begin() + 40);
        check(beads, 1);
        beads.erase(beads.begin() + 10, beads.begin() + 12);
        beads.erase(beads.begin());
        check(beads, 1);
        // The last of what is left of the first group, and all of the second one.
        beads.erase(beads.begin() + 28, beads.begin() + 60);
        check(beads, 1);
        check(beads, 0);
        check({}, 0);
        check(beads, 2);
    }
    SECTION("where few are left") {
        // All in one group, the first one, which is not kept from then on.
        beads.erase(beads.begin() + 32, beads.end());
        check(beads, 0);
        check(beads, 1);
        beads.erase(beads.begin() + 5);
        check(beads, 1);
    }
    SECTION("where a bead changes") {
        beads[5].second *= 1.5;
        check(beads, 1);
        beads[70].first.points.back() = Point::new_scale(4., 35.);
        check(beads, 1);
        std::reverse(beads[20].first.points.begin(), beads[20].first.points.end());
        beads[40].first.points.insert(beads[40].first.points.begin() + 1, Point::new_scale(5., 20.4));
        check(beads, 2);
        check(beads, 0);
    }
    SECTION("where beads come") {
        beads.emplace_back(bead(11., 0., 11., 10.), width);
        check(beads, 1);
        beads.insert(beads.begin() + 50, { bead(12., 0., 12., 10.), width });
        // The group it comes into has one bead too many.
        check(beads, 2);
        check(beads, 0);
    }
    SECTION("where a bead prints twice, and once again") {
        beads.insert(beads.begin() + 3, beads[2]);
        check(beads, 2);
        check(beads, 0);
        beads.erase(beads.begin() + 3);
        check(beads, 1);
    }
    SECTION("where beads print in another order") {
        std::swap(beads[33], beads[35]);
        check(beads, 1);
        std::reverse(beads.begin(), beads.end());
        check(beads, 4);
    }
}

TEST_CASE("Organic beads along the middle leave out only branches the longer ones cover", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r;
    // Lines .4 mm wide: the branches left out may leave 0.024 mm2 bare together.
    const auto middle = [](const Points &points, double width) {
        ThickPolyline result;
        result.points = points;
        result.width.assign(2 * (points.size() - 1), scaled<double>(width));
        return result;
    };
    const double bare = .15 * scaled<double>(.4) * scaled<double>(.4);
    SECTION("those left out are judged together")
    {
        // Two branches .3 mm wide end .05 mm beyond the edge of a straight middle, 0.015 mm2 of each bare. One within
        // the edge leaves nothing bare, though it comes first. Neither does a middle within the edge, longer than its
        // bead is wide, but it is no such branch and stays.
        ThickPolylines middles{ middle({ Point::new_scale(1.5, 0.), Point::new_scale(1.5, .15) }, .3),
            middle({ Point::new_scale(0., 0.), Point::new_scale(2., 0.) }, .4),
            middle({ Point::new_scale(1., 0.), Point::new_scale(1., .25) }, .3),
            middle({ Point::new_scale(.5, 0.), Point::new_scale(.5, .25) }, .3),
            middle({ Point::new_scale(.8, .04), Point::new_scale(1.3, .04) }, .3) };
        organic_drop_covered_branches(middles, bare);
        REQUIRE(middles.size() == 3);
        CHECK(middles[0].points.back() == Point::new_scale(2., 0.));
        CHECK(middles[1].points.front() == Point::new_scale(.5, 0.));
        CHECK(middles[2].points.front() == Point::new_scale(.8, .04));
    }
    SECTION("the outside of a turn is bare")
    {
        // A branch goes .23 mm out of a square turn, 0.047 mm2 of it bare. All but 0.015 mm2 of that would lie in the
        // round join of the two lines.
        const Point    turn = Point::new_scale(2., 0.);
        const double   out  = .23 / std::sqrt(2.);
        ThickPolylines middles{ middle({ Point::new_scale(0., 0.), turn, Point::new_scale(2., 2.) }, .4),
            middle({ turn, Point::new_scale(2. + out, - out) }, .3) };
        organic_drop_covered_branches(middles, bare);
        CHECK(middles.size() == 2);
    }
}

TEST_CASE("Organic beads along the middle of a round part do not lie over one another", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r;
    // The end of a small branch, one to two lines across, joined to a wide body by a neck. Its outline, that of two
    // circles a little apart, has corners at uneven distances, and its middle sends branches shorter than a line
    // towards some of them.
    const coord_t width  = scaled<coord_t>(.22);
    const auto    circle = [](double x, double y, double r, int n) {
        Polygon result = make_circle_num_segments(scale_(r), n);
        result.translate(Point::new_scale(x, y));
        return result;
    };
    double laid = 0., covered = 0.;
    for (const double radius : { .195, .21 })
        for (const int corners : { 16, 20, 26 }) {
            CAPTURE(radius, corners);
            const Polygons head   = union_(Polygons{ circle(0., 0., radius, corners),
                circle(.02, .013, .97 * radius, corners + 3) });
            Polygons       bodies = head;
            bodies.push_back(circle(1.8, 0., 1., 64));
            bodies.push_back(Polygon{ Point::new_scale(0., -.12), Point::new_scale(1.2, -.12),
                Point::new_scale(1.2, .12), Point::new_scale(0., .12) });
            bodies = union_(bodies);
            ExPolygons           regions = offset_ex(union_ex(bodies), -.5f * float(width));
            const ThickPolylines middles = organic_body_middles(bodies, regions, width, 0.);
            REQUIRE_FALSE(middles.empty());
            // What the segments of the middles print, cut square: the round ends of a bead and the outside of its turns
            // print next to nothing.
            Polygons all;
            for (const ThickPolyline &middle : middles)
                for (size_t i = 0; i + 1 < middle.points.size(); ++ i) {
                    const Vec2d from = middle.points[i].cast<double>(), to = middle.points[i + 1].cast<double>();
                    const Vec2d side = .5 * perp((to - from).normalized().eval());
                    const Vec2d first = middle.width[2 * i] * side, last = middle.width[2 * i + 1] * side;
                    all.emplace_back(Points{ (from - first).cast<coord_t>(), (to - last).cast<coord_t>(),
                        (to + last).cast<coord_t>(), (from + first).cast<coord_t>() });
                    laid += .5 * (middle.width[2 * i] + middle.width[2 * i + 1]) * (to - from).norm();
                }
            covered += area(union_(all));
            // What is left of them still fills the end of the branch, but for a third of it at its edge, as all of them
            // did.
            CHECK(area(diff(head, all)) < .4 * area(head));
        }
    // Over all the shapes: which branches a single one has varies with the order the edges of its middle are joined in.
    // All of them printed lay 1.4 times what they cover.
    CHECK(laid < 1.33 * covered);
}

TEST_CASE("Organic beads along the middle keep within the body beside a small hole", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r;
    // Lines .4 mm wide. A strip narrower than a line between the edge of a body and a round hole prints a bead as wide
    // as it is.
    const double strip = GENERATE(.22, .3);
    const double hole  = GENERATE(.3, .5);
    CAPTURE(strip, hole);
    const coord_t width = scaled<coord_t>(.4);
    Polygon       round = make_circle_num_segments(scale_(hole), 64);
    round.translate(Point::new_scale(0., strip + hole));
    const Polygons bodies = diff(Polygons{ Polygon{ Point::new_scale(-4., 0.), Point::new_scale(4., 0.),
        Point::new_scale(4., 4.), Point::new_scale(-4., 4.) } }, Polygons{ round });
    ExPolygons           regions = offset_ex(union_ex(bodies), -.5f * float(width));
    const ThickPolylines middles = organic_body_middles(bodies, regions, width, 0.);
    REQUIRE_FALSE(middles.empty());
    Polygons beads;
    for (const ThickPolyline &middle : middles)
        append(beads, organic_bead(middle));
    // A path takes the wider of the widths at its ends, .05 mm apart at most.
    CHECK(area(diff(beads, offset(bodies, scaled<float>(.03)))) == 0.);
}

TEST_CASE("Organic beads of a varying width cover no more than their paths print", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r;
    // A sleeve .4 mm wide narrowing to .1 mm over 2 mm, as wide as the wider end only within .05 mm of it.
    ThickPolyline middle;
    middle.points = { Point(0, 0), Point::new_scale(1., 0.), Point::new_scale(3., 0.) };
    middle.width  = { scaled<double>(.4), scaled<double>(.4), scaled<double>(.4), scaled<double>(.1) };
    const Polygons bead   = organic_bead(middle);
    const auto     across = [&bead](double from, double to) {
        return unscaled<double>(get_extents(intersection(bead, Polygons{ Polygon{ Point::new_scale(from, -1.),
            Point::new_scale(to, -1.), Point::new_scale(to, 1.), Point::new_scale(from, 1.) } })).size().y());
    };
    CHECK_THAT(across(.2, .8), Catch::Matchers::WithinAbs(.4, 1e-3));
    CHECK(across(2.8, 3.) > .1 - 1e-3);
    CHECK(across(2.8, 3.) < .19);
}

TEST_CASE("Organic walls do not change their role for a sliver", "[TreeSupport][WallTrim]")
{
    using namespace Slic3r;
    const Polyline axis{ Point(0, 0), Point::new_scale(10., 0.) };
    auto stretch = [](double from, double to) {
        return Polygon{ Point::new_scale(from, -1.), Point::new_scale(to, -1.), Point::new_scale(to, 1.), Point::new_scale(from, 1.) };
    };
    auto extents = [](const Polylines &parts) {
        std::vector<std::pair<double, double>> result;
        for (const Polyline &part : parts) {
            const BoundingBox box = get_extents(part);
            result.emplace_back(unscaled<double>(box.min.x()), unscaled<double>(box.max.x()));
        }
        std::sort(result.begin(), result.end());
        return result;
    };
    // Inside up to 6 mm except for a 50 micron slit at 3 mm, outside from there except for 50 microns
    // at 8 mm, and inside again for the last 30 microns of the axis.
    const Polygons region{ stretch(-1., 3.), stretch(3.05, 6.), stretch(8., 8.05), stretch(9.97, 11.) };
    const auto [inside, outside] = organic_split_wall_axis(axis, region, scaled<coord_t>(0.44));
    const auto in = extents(inside), out = extents(outside);
    CAPTURE(in.size(), out.size());
    REQUIRE(in.size() == 2);
    REQUIRE(out.size() == 1);
    CHECK_THAT(in.front().first, Catch::Matchers::WithinAbs(0., 1e-6));
    CHECK_THAT(in.front().second, Catch::Matchers::WithinAbs(6., 1e-6));
    // A piece at an end of the axis continues the wall beyond it.
    CHECK_THAT(in.back().first, Catch::Matchers::WithinAbs(9.97, 1e-6));
    CHECK_THAT(in.back().second, Catch::Matchers::WithinAbs(10., 1e-6));
    CHECK_THAT(out.front().first, Catch::Matchers::WithinAbs(6., 1e-6));
    CHECK_THAT(out.front().second, Catch::Matchers::WithinAbs(9.97, 1e-6));
}

TEST_CASE("Organic wall loops cut elsewhere keep one piece through their seam", "[TreeSupport][WallTrim][Regression]")
{
    using namespace Slic3r;
    // A loop round a 10 mm square, from a corner back to 0.03 mm short of it: its seam is left open so that its end
    // does not print over its start. Cut by a region over the middle of the opposite side, it is one open path, and the
    // two parts that meet at the seam are one piece of it, as the interface splits it and as the fill trims it. A path
    // ending 0.2 mm from its start leaves more open than a seam does, and its ends are not joined across.
    const double opening  = GENERATE(0.03, 0.2);
    const bool   reversed = GENERATE(false, true);
    CAPTURE(opening, reversed);
    Polyline loop{ Point(0, 0), Point::new_scale(10., 0.), Point::new_scale(10., 10.), Point::new_scale(0., 10.),
        Point::new_scale(0., opening) };
    if (reversed)
        loop.reverse();
    const Polygons region{ Polygon{ Point::new_scale(4., 9.), Point::new_scale(6., 9.), Point::new_scale(6., 11.),
        Point::new_scale(4., 11.) } };
    const coord_t width = scaled<coord_t>(0.44);
    const bool    seam  = opening < 0.1;
    // All of the loop but the 2 mm under the region, the seam printed across.
    const double printed = 40. - 2. - (seam ? 0. : opening);
    const auto   length  = [](const Polylines &parts) {
        double sum = 0.;
        for (const Polyline &part : parts)
            sum += unscaled<double>(part.length());
        return sum;
    };
    const auto [inside, outside] = organic_split_wall_axis(loop, region, width);
    CHECK(inside.size() == 1);
    CHECK(outside.size() == (seam ? 1 : 2));
    CHECK_THAT(length(outside), Catch::Matchers::WithinAbs(printed, 1e-3));
    const Polylines uncovered = organic_uncovered_wall_parts(loop, region, width);
    CHECK(uncovered.size() == (seam ? 1 : 2));
    CHECK_THAT(length(uncovered), Catch::Matchers::WithinAbs(printed, 1e-3));
}

TEST_CASE("Organic walls take the islands of a sparse interface they cover and run on past", "[TreeSupport][Organic]")
{
    using namespace Slic3r;
    // The wall round a square of 6 mm, one line wide.
    const coord_t width = scaled<coord_t>(.42);
    const auto    box   = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const auto wall_round = [&box, width](double x0, double y0, double x1, double y1) {
        Polyline  axis = offset(Polygons{ box(x0, y0, x1, y1) }, - 0.5f * float(width)).front().split_at_first_point();
        ExtrusionEntityCollection walls;
        extrusion_entities_append_paths(walls.entities, Polylines{ std::move(axis) }, erSupportMaterial, .05, .42f,
            .2f);
        return walls;
    };
    const ExtrusionEntityCollection walls = wall_round(0., 0., 6., 6.);
    const auto taken = [&walls, width](const Polygon &island) {
        return ! organic_islands_in_walls({ island }, walls, {}, width).empty();
    };
    // In the wall, a hair wider than it and a hair beside it.
    CHECK(taken(box(2., 0., 2.6, .42)));
    CHECK(taken(box(2., 0., 2.6, .5)));
    CHECK(taken(box(2., -.08, 2.6, .34)));
    // Past the edge of the wall, wider than a line and a half, inside the body.
    CHECK_FALSE(taken(box(2., -.2, 2.6, .3)));
    CHECK_FALSE(taken(box(2., 0., 2.8, .7)));
    CHECK_FALSE(taken(box(2., 2., 2.6, 2.4)));
    // Two walls side by side cover more than a line and a half.
    ExtrusionEntityCollection two_walls = wall_round(0., 0., 6., 6.);
    two_walls.append(wall_round(.42, .42, 5.58, 5.58).entities);
    CHECK(organic_islands_in_walls({ box(2., 0., 3., .8) }, two_walls, {}, width).empty());
    CHECK_FALSE(organic_islands_in_walls({ box(2., 0., 2.6, .5) }, two_walls, {}, width).empty());
    // One of two islands, and none of two where the one in the wall is to be kept.
    const Polygons two{ box(2., 0., 2.6, .42), box(2., 2., 4., 4.) };
    CHECK(organic_islands_in_walls(two, walls, {}, width).size() == 1);
    CHECK(organic_islands_in_walls(two, walls, { box(2.5, 0., 5., 1.) }, width).empty());
    // What is to be kept may lie over the middle of the island alone, and beside the island it keeps nothing.
    CHECK(organic_islands_in_walls(two, walls, { box(2.2, .1, 2.4, .3) }, width).empty());
    CHECK(organic_islands_in_walls(two, walls, { box(2.7, 0., 5., 1.) }, width).size() == 1);
    // The tip of a branch hardly wider than a line, the whole of its wall in the island.
    const ExtrusionEntityCollection tip = wall_round(10., 10., 10.5, 10.5);
    CHECK(organic_islands_in_walls({ box(10., 10., 10.5, 10.5) }, tip, {}, width).empty());
}

TEST_CASE("Organic inner tree loops are spliced only into the walls they are given", "[TreeSupport][WallTrim][Regression]")
{
    using namespace Slic3r;
    // A straight raft line runs past a tree inside a body, a wall of which lies farther away. Spliced into the line, the
    // loop of the tree would be printed as a part of the raft's fill.
    const bool walls_given = GENERATE(false, true);
    CAPTURE(walls_given);
    const Flow flow(.4f, .2f, .4f);
    ExtrusionEntityCollection fills;
    extrusion_entities_append_paths(fills.entities, Polylines{ Polyline({ Point::new_scale(-5., .45), Point::new_scale(5., .45) }) },
        erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    extrusion_entities_append_paths(fills.entities, Polylines{ Polyline({ Point::new_scale(-5., -1.), Point::new_scale(5., -1.) }) },
        erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    const ExtrusionEntitiesPtr walls{ fills.entities.back() };
    organic_generate_inner_tree_paths(fills.entities, Polygons{ make_circle_num_segments(scale_(.5), 64) }, Polygons{}, flow,
        walls_given ? &walls : nullptr);
    const auto *line = dynamic_cast<const ExtrusionPath*>(fills.entities.front());
    REQUIRE(line != nullptr);
    CHECK((line->as_polyline().size() == 2) == walls_given);
    // Not spliced, the loop is printed on its own.
    CHECK(fills.entities.size() == (walls_given ? 3 : 2));
}

TEST_CASE("Organic inner trees print the gap their loops leave open along its middle", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r;
    // Lines 0.4 mm wide at layers 0.2 mm. A tree 4 mm long prints a loop half a line inside its outline, which leaves
    // a gap 0.8 mm narrower than the tree open along its middle, too narrow for a second loop. As the tree leans or
    // grows, the layer above prints a loop along the gap, which hangs by more than half its width over a gap half a
    // line wide or more: such a gap prints a bead along its middle as wide as it is, and a narrower one is left open.
    // With a block 2.4 mm square at its end, which takes three loops, the gap of the tree runs on into the gap the
    // first loop leaves in the block, which the loops inside it fill.
    const Flow   flow(0.4f, 0.2f, 0.4f);
    const double gap   = GENERATE(0.1, 0.3);
    const bool   block = GENERATE(false, true);
    CAPTURE(gap, block);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    Polygons tree{ rectangle(-2., -0.5 * (0.8 + gap), 2., 0.5 * (0.8 + gap)) };
    if (block)
        tree = union_(tree, Polygons{ rectangle(2., -1.2, 4.4, 1.2) });
    ExtrusionEntitiesPtr paths;
    const ScopeGuard     release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    organic_generate_inner_tree_paths(paths, tree, Polygons(), flow);
    Polygons beads;
    // The widest of the beads along the middle of the gap, printed apart from the loops.
    double widest = 0.;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&](const ExtrusionPath &path) {
            polygons_append(beads, organic_bead(path.as_polyline(), scale_(path.width)));
            if (dynamic_cast<const ExtrusionMultiPath*>(entity) != nullptr)
                widest = std::max(widest, double(path.width));
        });
    // Nothing half a line wide is left open inside the tree.
    CHECK(opening(diff(tree, union_(beads)), scaled<float>(0.25 * 0.4 + 0.001)).empty());
    if (gap > 0.2) {
        // As wide as the gap, with what a path is wider than the width it fills, see thick_polyline_to_multi_path().
        CHECK(widest > 0.);
        CHECK(widest < gap + 0.2 * (1. - 0.25 * PI) + 0.005);
    } else
        // No bead stands on a gap narrower than half a line, nor hangs over it.
        CHECK_THAT(widest, Catch::Matchers::WithinAbs(0., 1e-9));
}

TEST_CASE("Organic tree loops touching a wall are spliced into it", "[TreeSupport][WallTrim][Regression]")
{
    using namespace Slic3r;
    const coord_t width = scaled<coord_t>(0.22);
    Polylines     walls{ Polyline({ Point::new_scale(0., 0.), Point::new_scale(10., 0.) }) };
    auto square = [](double x, double y, double side) {
        return Polyline({ Point::new_scale(x, y), Point::new_scale(x + side, y), Point::new_scale(x + side, y + side),
                          Point::new_scale(x, y + side) });
    };
    // The loop of the bottom of a tree leaning into the wall, its axis 0.17 mm from the wall's, and a loop 3 mm away.
    const Polyline  touching = square(5., 0.17, 0.3), apart = square(5., 3., 0.3);
    const Polylines left     = organic_splice_loops_into_walls(walls, { touching, apart }, width);
    REQUIRE(left.size() == 1);
    CHECK(left.front().points == apart.points);
    REQUIRE(walls.size() == 1);
    // The wall keeps its ends and goes round the far side of the loop.
    const Polyline &wall = walls.front();
    CHECK(wall.first_point() == Point::new_scale(0., 0.));
    CHECK(wall.last_point() == Point::new_scale(10., 0.));
    for (const Point &point : { Point::new_scale(5.3, 0.17), Point::new_scale(5.3, 0.47), Point::new_scale(5., 0.47) })
        CHECK(std::find(wall.points.begin(), wall.points.end(), point) != wall.points.end());
    // It does not cross itself, going in and out at the same place over what it has just printed.
    const Lines lines = wall.lines();
    for (size_t i = 0; i < lines.size(); ++ i)
        for (size_t j = i + 2; j < lines.size(); ++ j) {
            Point crossing;
            CAPTURE(i, j);
            CHECK_FALSE(lines[i].intersection(lines[j], &crossing));
        }
}

TEST_CASE("Organic parts printed solid leave no gap a line could fill", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    // Lines 0.22 mm wide at layers 0.02 mm from a 0.4 mm nozzle. A tip printed solid, a strip 0.62 mm wide: a spiral of
    // loops a line wide lays one half a line inside its outline and leaves a slit about 0.18 mm wide along its middle,
    // over which the loop the layer above starts there, as the tip widens going up, would hang.
    const double            width = 0.22;
    const Flow              flow(float(width), 0.02f, 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    const double            length = GENERATE(3., 6.);
    CAPTURE(length);
    const Polygon strip({ Point::new_scale(0., 0.), Point::new_scale(length, 0.), Point::new_scale(length, 0.62),
                          Point::new_scale(0., 0.62) });
    ExtrusionEntitiesPtr paths;
    const ScopeGuard     release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    // A strip all solid is printed with no wall.
    CHECK(organic_extrude_solid_islands(paths, { strip }, { strip }, flow, print_config, object_config).empty());
    // The beads, round at their ends as a nozzle lays them, so that the seam of a loop counts as closed.
    Polygons covered;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&covered](const ExtrusionPath &path) {
            polygons_append(covered, organic_bead(path.as_polyline(), scaled<double>(path.width)));
        });
    // What the beads leave of the strip is narrower than half a line everywhere.
    CHECK(opening(diff(Polygons{ strip }, covered), scaled<float>(0.25 * width)).empty());
}

TEST_CASE("Organic layers are taken the heaviest first and each once", "[TreeSupport]")
{
    using namespace Slic3r;
    const std::vector<size_t> weights{ 3, 0, 7, 3, 9, 0, 7 };
    std::vector<size_t>       order;
    // On one thread they run in the order they are taken, those as heavy as each other in their own.
    tbb::task_arena(1).execute([&weights, &order]() {
        parallel_for_heaviest_first(weights, [&order](const size_t i) { order.push_back(i); });
    });
    CHECK(order == std::vector<size_t>{ 4, 2, 6, 0, 3, 1, 5 });

    std::vector<size_t>           many(1000);
    std::vector<std::atomic<int>> runs(many.size());
    for (size_t i = 0; i < many.size(); ++ i)
        many[i] = i * 7919 % 101;
    parallel_for_heaviest_first(many, [&runs](const size_t i) { ++ runs[i]; });
    CHECK(std::all_of(runs.begin(), runs.end(), [](const std::atomic<int> &count) { return count == 1; }));
    const auto fail = [](const size_t i) {
        if (i == 500)
            throw std::runtime_error("layer");
    };
    CHECK_THROWS_AS(parallel_for_heaviest_first(many, fail), std::runtime_error);
}

TEST_CASE("Organic solid parts of many bodies are printed as those of each alone in the order of the bodies", "[TreeSupport][Solid]")
{
    using namespace Slic3r;
    const Flow              flow(0.4f, 0.2f, 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    // Discs side by side, by turns printed solid all over, with a solid core, and with nothing solid.
    Polygons bodies, solid;
    for (int k = 0; k < 24; ++ k) {
        const auto disc = [k](const double radius) {
            Polygon circle = make_circle_num_segments(scale_(radius), 48);
            circle.translate(Point::new_scale(9. * (k % 6), 9. * (k / 6)));
            return circle;
        };
        const double radius = 1.5 + 0.1 * k;
        bodies.push_back(disc(radius));
        if (k % 3 < 2)
            solid.push_back(disc(k % 3 == 0 ? radius : 0.6));
    }
    struct Printed {
        Polylines           axes;
        std::vector<double> widths;
        Polygons            walls;
    };
    const auto print = [&](const Polygons &polygons, Printed &out) {
        ExtrusionEntitiesPtr paths;
        const ScopeGuard     release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
        append(out.walls, organic_extrude_solid_islands(paths, polygons, solid, flow, print_config, object_config));
        for (const ExtrusionEntity *entity : paths)
            for_each_extrusion_path(*entity, [&out](const ExtrusionPath &path) {
                out.axes.emplace_back(path.as_polyline());
                out.widths.emplace_back(path.width);
            });
    };
    Printed together, alone;
    print(bodies, together);
    for (const ExPolygon &body : union_ex(bodies))
        print(to_polygons(body), alone);
    CHECK(together.axes == alone.axes);
    CHECK(together.widths == alone.widths);
    CHECK(together.walls == alone.walls);
    // Each solid part is printed, and each body but those solid all over has a wall.
    CHECK(together.walls.size() == 16);
    for (const Polygon &part : solid)
        CHECK_FALSE(intersection_pl(together.axes, Polygons{ part }).empty());
}

TEST_CASE("Organic solid parts too small for the spiral are printed all the same", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    // Lines 0.22 mm wide at layers 0.1 mm from a 0.4 mm nozzle. A part printed solid a couple of lines across in the middle
    // of a body 3 mm square, as a body widening under a roof leaves in a notch of it: the trees inside the body take it for
    // material, so the layer above, wider there, stands on it.
    const double            width = 0.22;
    const Flow              flow(float(width), 0.1f, 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    const Polygon body({ Point::new_scale(-1.5, -1.5), Point::new_scale(1.5, -1.5), Point::new_scale(1.5, 1.5), Point::new_scale(-1.5, 1.5) });
    const int     shape = GENERATE(0, 1, 2);
    CAPTURE(shape);
    const Polygon part = shape == 0 ? Polygon({ Point::new_scale(0., 0.), Point::new_scale(0.42, 0.), Point::new_scale(0.21, 0.36) }) :
                         shape == 1 ? Polygon({ Point::new_scale(0., 0.), Point::new_scale(0.3, 0.), Point::new_scale(0.3, 0.3), Point::new_scale(0., 0.3) }) :
                                      Polygon({ Point::new_scale(0., 0.), Point::new_scale(0.38, 0.12), Point::new_scale(0.33, 0.34),
                                                Point::new_scale(0.1, 0.3) });
    ExtrusionEntitiesPtr paths;
    const ScopeGuard     release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    organic_extrude_solid_islands(paths, { body }, { part }, flow, print_config, object_config);
    Polygons covered;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&covered](const ExtrusionPath &path) {
            polygons_append(covered, organic_bead(path.as_polyline(), scaled<double>(path.width)));
        });
    // The beads leave no part of it wider than half a line.
    REQUIRE_FALSE(covered.empty());
    CHECK(opening(diff(Polygons{ part }, covered), scaled<float>(0.25 * width)).empty());
}

TEST_CASE("Organic solid parts narrower than a line are printed only where something holds them", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    // Lines 0.4 mm wide at layers 0.2 mm. A body 3 mm square with two solid strips narrower than a line deep inside it,
    // as a body widening under a roof leaves beyond its walls: the trees inside the body below take them for no
    // material, see organic_grow_trees_inside_hollow_bodies(), so a bead along one hangs, unless a tree grows under it.
    const Flow              flow(0.4f, 0.2f, 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const double across = GENERATE(0.3, 0.38);
    CAPTURE(across);
    const Polygons        solid{ rectangle(-0.5, -0.5 * across, 0.5, 0.5 * across),
                                 rectangle(-0.5, 0.5 - 0.5 * across, 0.5, 0.5 + 0.5 * across) };
    const Polygons        bodies{ rectangle(-1.5, -1.5, 1.5, 1.5) };
    SupportGeneratorLayer layer;
    layer.bottom_z       = 0.2;
    layer.print_z        = 0.4;
    layer.polygons       = bodies;
    layer.solid_polygons = solid;
    layer.solid_slivers  = organic_solid_slivers(bodies, solid, flow.scaled_width());
    ExtrusionEntitiesPtr paths;
    const auto           release = [&paths] {
        for (ExtrusionEntity *entity : paths)
            delete entity;
        paths.clear();
    };
    const ScopeGuard release_at_end(release);
    const auto       covered = [&paths] {
        Polygons beads;
        for (const ExtrusionEntity *entity : paths)
            for_each_extrusion_path(*entity, [&beads](const ExtrusionPath &path) {
                polygons_append(beads, organic_bead(path.as_polyline(), scaled<double>(path.width)));
            });
        return beads;
    };
    const auto extrude = [&] {
        release();
        return organic_extrude_solid_islands(paths, bodies, solid, flow, print_config, object_config, &layer).size();
    };
    const Polygons first_end{ rectangle(0.3, -0.05, 0.45, 0.05) };
    const Polygons second_middle{ rectangle(-0.3, 0.47, 0.3, 0.53) };
    // The body is printed as walls, and nothing of the strips solid.
    CHECK(extrude() == 1);
    CHECK(paths.empty());
    // A tree grown under one end of the first strip holds it up: that strip is printed whole, to its other end, and
    // nothing of the other one.
    layer.inner_trees = { rectangle(-0.6, -0.1, -0.3, 0.1) };
    CHECK(extrude() == 1);
    CHECK_FALSE(intersection(covered(), first_end).empty());
    CHECK(intersection(covered(), second_middle).empty());
    // A tree reaching both strips holds both up.
    layer.inner_trees = { rectangle(-0.6, -0.1, -0.3, 0.6) };
    CHECK(extrude() == 1);
    CHECK_FALSE(intersection(covered(), first_end).empty());
    CHECK_FALSE(intersection(covered(), second_middle).empty());
    // Of strips the trees took only half of one for a sliver, as where the outline of the body grew after them, both
    // are printed whole.
    layer.inner_trees.clear();
    layer.solid_slivers =
        organic_solid_slivers(bodies, { rectangle(-0.5, -0.5 * across, 0., 0.5 * across) }, flow.scaled_width());
    REQUIRE_FALSE(layer.solid_slivers->empty());
    CHECK(extrude() == 1);
    CHECK_FALSE(intersection(covered(), first_end).empty());
    CHECK_FALSE(intersection(covered(), second_middle).empty());
    // So is a strip with a band a micrometre wide out of the slivers, as an interface cutting it can leave of the
    // material: far wider than Clipper rounds, though its area is a thousandth of a square millimetre.
    layer.solid_slivers = organic_solid_slivers(bodies, { rectangle(-0.5, -0.5 * across, 0.5, 0.5 * across - 0.001),
        rectangle(-0.5, 0.5 - 0.5 * across, 0.5, 0.5 + 0.5 * across) }, flow.scaled_width());
    CHECK(extrude() == 1);
    CHECK_FALSE(intersection(covered(), first_end).empty());
    CHECK(intersection(covered(), second_middle).empty());
    // But not one with a hair two nanometres wide out of them, as Clipper leaves where it rounds the points edges
    // cross at.
    layer.solid_slivers = organic_solid_slivers(bodies, { rectangle(-0.5, -0.5 * across, 0.5, 0.5 * across - 2e-6),
        rectangle(-0.5, 0.5 - 0.5 * across, 0.5, 0.5 + 0.5 * across) }, flow.scaled_width());
    CHECK(extrude() == 1);
    CHECK(paths.empty());
    // On the print bed, which holds them up, both strips are printed.
    layer.bottom_z      = 0.;
    layer.print_z       = 0.2;
    layer.solid_slivers = organic_solid_slivers(bodies, solid, flow.scaled_width());
    CHECK(extrude() == 1);
    CHECK_FALSE(intersection(covered(), first_end).empty());
    CHECK_FALSE(intersection(covered(), second_middle).empty());
}

TEST_CASE("Organic solid slivers side by side are printed only where a tree reaches each", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    // Lines 0.4 mm wide at layers 0.2 mm. A body 6 mm square with two diagonal solid strips 0.28 mm across side by
    // side, slivers the trees took for no material. Two trees reach the first strip, one at its end beyond the box of
    // the other strip and one in its middle within it, and none reaches the other strip. Mirrored, Clipper returns
    // what the trees reach the other way round. Or a body 12 mm square with three such strips side by side, one above
    // the other: trees reach the lowest at its end beyond the box of the middle one and in its middle within it, and
    // one the highest within the box of the middle one, which no tree reaches; a fourth strip far below them, which no
    // tree reaches either, and above them a solid square 1.2 mm across, material, which holds itself up: Clipper
    // returns them in an order the pieces near the same trees do not follow.
    const Flow              flow(0.4f, 0.2f, 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    const double            mirror = GENERATE(1., -1.);
    const bool              three  = GENERATE(false, true);
    CAPTURE(mirror, three);
    const auto outline = [mirror](const std::vector<Vec2d> &corners) {
        Polygon polygon;
        for (const Vec2d &corner : corners)
            polygon.points.push_back(Point::new_scale(corner.x(), mirror * corner.y()));
        polygon.make_counter_clockwise();
        return polygon;
    };
    const auto rectangle = [&outline](double x0, double y0, double x1, double y1) {
        return outline({ { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 } });
    };
    const auto strip = [&outline](double dx, double dy = 0.) {
        return outline({ { -1. + dx, -1.2 + dy }, { 1. + dx, 0.8 + dy }, { 1. + dx, 1.2 + dy },
                         { -1. + dx, -0.8 + dy } });
    };
    const Polygons        bodies{ three ? rectangle(-6., -6., 6., 6.) : rectangle(-3., -3., 3., 3.) };
    const Polygons        solid = three ?
        Polygons{ strip(0.), strip(0., 0.8), strip(0., 1.6), strip(3., -3.), rectangle(-0.6, 3.4, 0.6, 4.6) } :
        Polygons{ strip(0.), strip(-0.8) };
    SupportGeneratorLayer layer;
    layer.bottom_z       = 0.2;
    layer.print_z        = 0.4;
    layer.polygons       = bodies;
    layer.solid_polygons = solid;
    layer.solid_slivers  = organic_solid_slivers(bodies, solid, flow.scaled_width());
    // Two corners of each lie out of the strip, one on either side, and two on its axis: each cuts across it clean.
    layer.inner_trees = three ? Polygons{ rectangle(-0.92, -0.92, -0.68, -0.68), rectangle(-0.12, -0.12, 0.12, 0.12),
                                          rectangle(-0.12, 1.48, 0.12, 1.72) } :
                                Polygons{ rectangle(0.58, 0.58, 0.82, 0.82), rectangle(-0.32, -0.32, -0.08, -0.08) };
    REQUIRE(layer.solid_slivers->size() == (three ? 4 : 2));
    ExtrusionEntitiesPtr paths;
    const ScopeGuard     release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    CHECK(organic_extrude_solid_islands(paths, bodies, solid, flow, print_config, object_config, &layer).size() == 1);
    Polygons covered;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&covered](const ExtrusionPath &path) {
            polygons_append(covered, organic_bead(path.as_polyline(), scaled<double>(path.width)));
        });
    const auto printed = [&](double x, double y) {
        return ! intersection(covered, Polygons{ rectangle(x - 0.02, y - 0.02, x + 0.02, y + 0.02) }).empty();
    };
    if (three) {
        // The lowest and the highest strips are printed beside their trees and the square, and nothing of the middle
        // strip or of the one far below.
        CHECK(printed(0.5, 0.5));
        CHECK(printed(0.5, 2.1));
        CHECK(printed(0.4, 4.));
        CHECK_FALSE(printed(0., 0.8));
        CHECK_FALSE(printed(3., -3.));
    } else {
        // The first strip is printed between the trees, which keep it off, and nothing of the other.
        CHECK(printed(0.25, 0.25));
        CHECK_FALSE(printed(-0.8, 0.));
    }
}

TEST_CASE("Organic solid rings nested in one another are printed as what lies in each holds it", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    // Lines 0.4 mm wide at layers 0.2 mm. A body 6 mm square, solid two lines inside its walls in a ring 1.2 mm wide,
    // and inside that in a ring 0.2 mm wide, narrower than a line: the trees inside the body take the outer ring for
    // material, and the inner one for a sliver. Or solid in a ring 0.2 mm wide, and inside that in a square 1.4 mm
    // across: the trees take the ring for a sliver, and the square for material.
    const bool              outer_held = GENERATE(true, false);
    CAPTURE(outer_held);
    const Flow              flow(0.4f, 0.2f, 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const auto square_ring = [&rectangle](double outer, double inner) {
        return diff(Polygons{ rectangle(-outer, -outer, outer, outer) },
                    Polygons{ rectangle(-inner, -inner, inner, inner) });
    };
    const Polygons        bodies{ rectangle(-3., -3., 3., 3.) };
    const Polygons        solid = outer_held ? union_(square_ring(2.2, 1.), square_ring(0.7, 0.5)) :
                                               union_(square_ring(1.6, 1.4), { rectangle(-0.7, -0.7, 0.7, 0.7) });
    SupportGeneratorLayer layer;
    layer.bottom_z       = 0.2;
    layer.print_z        = 0.4;
    layer.polygons       = bodies;
    layer.solid_polygons = solid;
    layer.solid_slivers  = organic_solid_slivers(bodies, solid, flow.scaled_width());
    ExtrusionEntitiesPtr paths;
    const ScopeGuard     release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    CHECK(organic_extrude_solid_islands(paths, bodies, solid, flow, print_config, object_config, &layer).size() == 1);
    Polygons covered;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&covered](const ExtrusionPath &path) {
            polygons_append(covered, organic_bead(path.as_polyline(), scaled<double>(path.width)));
        });
    // What is held up is printed, though it lies in the box of the other, and nothing of the sliver.
    const Polygon held   = outer_held ? rectangle(1.5, -0.1, 1.7, 0.1) : rectangle(-0.6, -0.1, -0.4, 0.1);
    const Polygon sliver = outer_held ? rectangle(0.55, -0.1, 0.65, 0.1) : rectangle(1.45, -0.1, 1.55, 0.1);
    CHECK_FALSE(intersection(covered, Polygons{ held }).empty());
    CHECK(intersection(covered, Polygons{ sliver }).empty());
}

TEST_CASE("Organic solid parts left narrow by an interface of their layer are printed as the body holds them", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    // Lines 0.4 mm wide at layers 0.2 mm. A body 3 mm square, solid 1.4 mm square in its middle, two lines inside its
    // walls: the trees inside the body below take all of that solid part for material. An interface of the layer takes
    // the top of the body, and the walls of what it leaves, along the interface too, leave of the solid part a strip
    // 0.3 mm wide, narrower than a line, which the body holds up all the same.
    const Flow              flow(0.4f, 0.2f, 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const Polygons bodies{ rectangle(-1.5, -1.5, 1.5, 1.5) };
    const Polygon  solid = rectangle(-0.7, -0.7, 0.7, 0.7);
    const Polygon  left  = rectangle(-1.5, -1.5, 1.5, 0.4);
    // A layer the trees did not grow in: the paths find the slivers from all of its bodies.
    SupportGeneratorLayer layer;
    layer.bottom_z       = 0.2;
    layer.print_z        = 0.4;
    layer.polygons       = bodies;
    layer.solid_polygons = { solid };
    ExtrusionEntitiesPtr paths;
    const ScopeGuard     release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    const Polygons walls =
        organic_extrude_solid_islands(paths, { left }, { solid }, flow, print_config, object_config, &layer);
    CHECK(walls.size() == 1);
    // The strip is printed solid.
    Polygons covered;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&covered](const ExtrusionPath &path) {
            polygons_append(covered, organic_bead(path.as_polyline(), scaled<double>(path.width)));
        });
    CHECK_FALSE(intersection(covered, Polygons{ rectangle(-0.5, -0.65, 0.5, -0.45) }).empty());
}

TEST_CASE("Organic inner trees leave the paths the slivers they take for no material", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.4 mm wide at layers 0.2 mm, a branch angle of 40 degrees, a preferred one of 25, a diameter angle of 5.
    // A body 3 mm square, three layers tall, its top layer solid two lines inside its outline in a part 0.8 mm across,
    // and beside it in a strip 0.3 mm wide, narrower than a line: the trees inside the body take the part for material,
    // and the strip for a sliver, see organic_solid_material().
    const double        line_width = 0.4, layer_height = 0.2;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const Polygon                      body = rectangle(-1.5, -1.5, 1.5, 1.5);
    const Polygons                     solid{ rectangle(-0.7, -0.7, 0.7, 0.1), rectangle(-0.7, 0.35, 0.7, 0.65) };
    const size_t                       num_layers = 3;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons>              roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr          bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { body };
        bodies[i]      = &layer;
    }
    storage.back().solid_polygons = solid;
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, settings.support_line_width,
        settings.support_line_width);
    SupportGeneratorLayer &top = storage.back();
    REQUIRE(top.solid_slivers.has_value());
    CHECK(contains(*top.solid_slivers, Point::new_scale(0., 0.5)));
    CHECK_FALSE(contains(*top.solid_slivers, Point::new_scale(0., -0.3)));
    const Flow              flow(float(line_width), float(layer_height), 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    ExtrusionEntitiesPtr    paths;
    const auto              release = [&paths] {
        for (ExtrusionEntity *entity : paths)
            delete entity;
        paths.clear();
    };
    const ScopeGuard release_at_end(release);
    const auto       covered = [&paths] {
        Polygons beads;
        for (const ExtrusionEntity *entity : paths)
            for_each_extrusion_path(*entity, [&beads](const ExtrusionPath &path) {
                polygons_append(beads, organic_bead(path.as_polyline(), scaled<double>(path.width)));
            });
        return beads;
    };
    const auto extrude = [&](const SupportGeneratorLayer &layer) {
        release();
        organic_extrude_solid_islands(paths, layer.polygons, layer.solid_polygons, flow, print_config, object_config,
            &layer);
    };
    const Polygons part_middle{ rectangle(-0.1, -0.35, 0.1, -0.25) };
    const Polygons strip_middle{ rectangle(-0.3, 0.47, 0.3, 0.53) };
    // The paths print the part of the top layer, where no tree grows, and nothing of the strip.
    extrude(top);
    CHECK_FALSE(intersection(covered(), part_middle).empty());
    CHECK(intersection(covered(), strip_middle).empty());
    // They take the slivers the trees left them, not those the bodies give again: with none left, the strip is printed.
    top.solid_slivers = Polygons{};
    extrude(top);
    CHECK_FALSE(intersection(covered(), strip_middle).empty());
    // A sliver over the trees grown under the top layer, which reach up to about y 0.4, running out past them to where
    // the walls of the body start, two lines inside its outline, lies on them: the trees print what of it lies over
    // them, and the paths print of it only what lies beside them.
    SupportGeneratorLayer &middle = storage[1];
    const Polygon          sliver = rectangle(0.2, -0.3, 0.5, 0.7);
    REQUIRE_FALSE(intersection(Polygons{ sliver }, middle.inner_trees).empty());
    middle.solid_polygons = { sliver };
    middle.solid_slivers  = organic_solid_slivers(middle.polygons, middle.solid_polygons, settings.support_line_width);
    REQUIRE_FALSE(middle.solid_slivers->empty());
    extrude(middle);
    CHECK_FALSE(intersection(covered(), Polygons{ rectangle(0.33, 0.53, 0.37, 0.57) }).empty());
    // A bead ending at a tree reaches into it by half its width at most.
    CHECK(intersection(covered(), offset(middle.inner_trees, - scaled<float>(0.5 * line_width) - scaled<float>(0.01)))
              .empty());
}

TEST_CASE("Organic solid fill keeps off the trees of its layer, which print their loops there", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    // Lines 0.4 mm wide at layers 0.2 mm. A body 3 mm square with a solid strip 0.3 mm wide, narrower than a line, deep
    // inside it, which the trees inside the body take for no material: one grows on it, a disc as wide as two lines, to
    // hold up what the layer above prints over it. A bead along the strip would cross the disc, and its loop, which
    // keeps off what the layer prints, would find no room left: the tree would print nothing.
    const Flow              flow(0.4f, 0.2f, 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    Polygon tree = make_circle(scaled<double>(0.4), scaled<double>(0.005));
    tree.translate(Point::new_scale(0.1, 0.));
    const Polygons        bodies{ rectangle(-1.5, -1.5, 1.5, 1.5) };
    const Polygons        solid{ rectangle(-0.6, -0.15, 0.6, 0.15) };
    SupportGeneratorLayer layer;
    layer.bottom_z       = 0.2;
    layer.print_z        = 0.4;
    layer.polygons       = bodies;
    layer.solid_polygons = solid;
    layer.solid_slivers  = organic_solid_slivers(bodies, solid, flow.scaled_width());
    layer.inner_trees    = { tree };
    REQUIRE_FALSE(layer.solid_slivers->empty());
    ExtrusionEntitiesPtr paths, loops;
    const ScopeGuard     release([&paths, &loops] {
        for (ExtrusionEntitiesPtr *entities : { &paths, &loops })
            for (ExtrusionEntity *entity : *entities)
                delete entity;
    });
    CHECK(organic_extrude_solid_islands(paths, bodies, solid, flow, print_config, object_config, &layer).size() == 1);
    Polygons covered;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&covered](const ExtrusionPath &path) {
            polygons_append(covered, organic_bead(path.as_polyline(), scaled<double>(path.width)));
        });
    // A bead ending at the tree reaches into it by half its width at most.
    CHECK(intersection(covered, offset(Polygons{ tree }, - scaled<float>(0.21))).empty());
    // The tree prints its loop round its middle.
    organic_generate_inner_tree_paths(loops, layer.inner_trees, covered, flow);
    double length = 0.;
    for (const ExtrusionEntity *entity : loops)
        for_each_extrusion_path(*entity, [&length](const ExtrusionPath &path) {
            length += path.as_polyline().length();
        });
    CHECK(unscaled<double>(length) > 1.);
}

TEST_CASE("Organic inner trees hold up the slivers the paths of the layer above print", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.4 mm wide at layers 0.2 mm, a branch angle of 40 degrees, a preferred one of 25, a diameter angle of 5.
    // A body 6 mm square, three layers tall, its top layer solid two lines inside its outline in a part 1.4 mm by
    // 0.8 mm, with an arm 0.37 mm wide, narrower than a line, going 1.3 mm out of it: the trees inside the body take
    // the arm for a sliver, but the paths print the part whole, arm and all, as the part holds it, the arm as Arachne
    // lays it in the spiral of the part. And in a strip as narrow apart from it, which nothing holds and the paths
    // leave out.
    const double        line_width = 0.4, layer_height = 0.2;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const Polygon body = rectangle(-3., -3., 3., 3.);
    const Polygons solid = union_(
        { rectangle(-0.7, -0.7, 0.7, 0.1), rectangle(0.6, -0.185, 2., 0.185), rectangle(-2., 1.15, -0.8, 1.52) });
    const size_t                       num_layers = 3;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons>              roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr          bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { body };
        bodies[i]      = &layer;
    }
    storage.back().solid_polygons = solid;
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, settings.support_line_width,
        settings.support_line_width);
    // The arm is a sliver of the top layer, which its paths print.
    const Polygons               arm_end{ rectangle(1.6, -0.1, 1.9, 0.1) };
    const SupportGeneratorLayer &top = storage.back();
    REQUIRE(top.solid_slivers.has_value());
    REQUIRE_FALSE(intersection(*top.solid_slivers, arm_end).empty());
    const Flow              flow(float(line_width), float(layer_height), 0.4f);
    const PrintConfig       print_config;
    const PrintObjectConfig object_config;
    ExtrusionEntitiesPtr    paths;
    const ScopeGuard        release([&paths] { for (ExtrusionEntity *entity : paths) delete entity; });
    organic_extrude_solid_islands(paths, top.polygons, top.solid_polygons, flow, print_config, object_config, &top);
    Polygons covered;
    for (const ExtrusionEntity *entity : paths)
        for_each_extrusion_path(*entity, [&covered](const ExtrusionPath &path) {
            polygons_append(covered, organic_bead(path.as_polyline(), scaled<double>(path.width)));
        });
    REQUIRE_FALSE(intersection(covered, arm_end).empty());
    const Polygons strip_middle{ rectangle(-1.5, 1.25, -1.3, 1.4) };
    REQUIRE(intersection(covered, strip_middle).empty());
    // A tree grows under the far end of the arm, which stands on nothing else, and none under the strip.
    CHECK_FALSE(intersection(storage[1].inner_trees, arm_end).empty());
    CHECK(intersection(storage[1].inner_trees, strip_middle).empty());
}

TEST_CASE("Organic footing near a box keeps the edges crossing the box as they are", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    // A thin sloped outline, and one bent around its far end with a corner a fraction of a nanometre off its long edge. Cut
    // short out of the box, the bent outline crosses that edge out of the box, and the crossing rounds to the corner.
    const Polygon sloped{{-20000000, -2740000}, {20000000, 2740000}, {20000000, 3160000}, {-20000000, -2320000}};
    Polygon bent{{-800000, -1800000}, {2200001, 301400}, {22000000, 2540000}, {24000000, 2540000}, {24000000, 4000000},
        {22000000, 4000000}, {2300000, 735100}, {-3000000, 100000}, {-3000000, 300000}, {22000000, 4600000},
        {25000000, 4600000}, {25000000, 1950000}, {22000000, 1950000}, {-800000, -2200000}};
    bent.reverse();
    REQUIRE(sloped.is_counter_clockwise());
    REQUIRE(bent.is_counter_clockwise());
    // The box and the reach of a path of a bead 0.4 mm wide.
    BoundingBox box(Point(-1001, -202207), Point(998999, -65207));
    box.offset(500000.);
    NearPolygons footing;
    footing.append({ sloped, bent });
    const Polygons near = organic_footing_near_box(footing, box, 200200.f, jtRound);
    // The long edge of the sloped outline crosses the box.
    const Point a = sloped.points[0], b = sloped.points[1];
    CHECK(std::any_of(near.begin(), near.end(), [&a, &b](const Polygon &polygon) {
        for (size_t i = 0; i < polygon.size(); ++ i) {
            const Point &p = polygon.points[i], &q = polygon.points[(i + 1) % polygon.size()];
            if ((p == a && q == b) || (p == b && q == a))
                return true;
        }
        return false;
    }));
}

TEST_CASE("Organic footing near a box grows near the box as the whole of it does", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    // offset() drops each vertex closer than a fraction of the offset to the last one it kept, going around a polygon from
    // its first vertex. Each footing has two vertices about 1 um apart out of the box, one of them where a long edge
    // along a path starts and so sets its slope: the path runs within a nanometre of the edge of the reach.
    struct Case { Polygons footing; coord_t y; double width; JoinType join = jtRound; };
    const Polygon sloped{ {-3000000, 300000}, {-600000, 400000}, {-599500, 400700}, {3000000, 400800}, {3000000, 3000000},
        {-3000000, 3000000} };
    std::vector<Case> cases{ { { Polygon{ {-2000000, 500}, {-1999600, 0}, {3000000, 0}, {3000000, 420000}, {-3000000, 420000} } },
        -200050, .4 } };
    for (size_t start = 0; start < sloped.size(); ++ start) {
        Polygon rotated = sloped;
        std::rotate(rotated.points.begin(), rotated.points.begin() + start, rotated.points.end());
        cases.push_back({ { rotated }, 190400, .42 });
    }
    // The footing of a bead 0.2 mm wide, its start bent by nanometres.
    cases.push_back({ offset(organic_bead(Polyline(Points{ {-4000000, 30}, {-2000000, 2}, {-1999500, 0}, {3000000, 0} }),
        scaled<double>(.2)), 10000.f), -310199, .4 });
    // An outline 0.4 um thin, which offset() drops whole, and a hole listed apart from it, which offset() then grows into
    // nothing and a union would fill.
    cases.push_back({ { Polygon{ {-4000000, -200}, {4000000, -200}, {4000000, 200}, {-4000000, 200} },
        Polygon{ {-3000000, -100}, {0, 150}, {3000000, -100} } }, 100000, .4 });
    // offset() unites what it grows and rounds the points where grown pieces cross. The lower edge of a strip, meeting
    // the box, runs grown within a nanometre of the path, and another outline crosses the strip, or comes within reach
    // of it, where the cut changes it out of the box: the crossing, rounded, would turn the edge in the box.
    const auto strip = [](const coord_t end) {
        return Polygon{ {-3000000, 0}, {end, 2}, {end, 200000}, {-3000000, 200000} };
    };
    // A C around the end of the strip, closed inside by a bridge, which a plain cut replaces by a chord at x.
    const auto around_end = [](const coord_t x, const coord_t bridge) {
        return Polygon{ {-1000000, -750000}, {bridge + 500000, -750000}, {bridge + 500000, 350000}, {-1000000, 350000},
            {-1000000, 250000}, {x, 250000}, {bridge, 250000}, {bridge, -650000}, {x, -650000}, {-1000000, -650000} };
    };
    cases.push_back({ { strip(6000000), around_end(4200200, 7000000) }, -200199, .4 });
    cases.push_back({ { strip(3500000), around_end(3600200, 4500000) }, -200199, .4 });
    // Far out of the box, the upright of an L crosses the strip, and a C winds around the end of the strip.
    cases.push_back({ { strip(4000000), Polygon{ {-1000000, -750000}, {4500000, -750000}, {4500000, 1000000},
        {3500000, 1000000}, {3500000, -650000}, {3000000, -650000}, {-1000000, -650000} } }, -200199, .4 });
    cases.push_back({ { strip(4000000), Polygon{ {-1000000, -750000}, {7500000, -750000}, {7500000, 1200000},
        {1000000, 1200000}, {2500000, 900000}, {7000000, 250000}, {7000000, -600000}, {2500000, -600000},
        {1800000, -650000}, {-1000000, -650000} } }, -200199, .4 });
    // A square on the strip that the box does not reach into, and one beside a strip ending in the box.
    const auto square = [](const coord_t x) {
        return Polygon{ {x, -300000}, {x + 400000, -300000}, {x + 400000, 100000}, {x, 100000} };
    };
    cases.push_back({ { strip(4000000), square(3300000) }, -200199, .4 });
    cases.push_back({ { Polygon{ {-400000, 0}, {1400000, 2}, {1400000, 200000}, {-400000, 200000} }, square(1600000) },
        -200199, .4 });
    // Mitered, the corner where the lower edge ends out of the box, which the next point sets, sets the slope of the
    // edge.
    cases.push_back({ { Polygon{ {-3000000, 0}, {4000000, 2}, {4300000, 150000}, {4300000, 250000},
        {-3000000, 250000} } }, -200199, .4, jtMiter });
    // Mitered, a corner reaches up to three times the offset: a spike two and a half offsets below the strip crosses it
    // grown.
    cases.push_back({ { strip(4000000), Polygon{ {2636000, -1500500}, {3364000, -1500500}, {3000000, -500500} } },
        -200199, .4, jtMiter });
    for (size_t i = 0; i < cases.size(); ++ i) {
        const Case &c = cases[i];
        CAPTURE(i);
        const Polyline path(Point(0, c.y), Point(1000000, c.y));
        // The path lies farther inside the box than the offset reaches, mitered up to three times half the width.
        BoundingBox box = get_extents(path);
        box.offset(scaled<double>(c.join == jtRound ? c.width + .1 : DefaultMiterLimit * .5 * c.width + .1));
        const float delta = float(scaled<double>(.5 * c.width) + 2. * SCALED_EPSILON);
        const auto free_length = [&path, delta, &c](const Polygons &footing) {
            const Polygons grown = c.join == jtRound ? offset(footing, delta, jtRound, SCALED_EPSILON) :
                                                       offset(footing, delta);
            double         length = 0.;
            for (const Polyline &free : diff_pl(Polylines{ path }, grown))
                length += free.length();
            return unscale<double>(length);
        };
        NearPolygons footing;
        footing.append(c.footing);
        CHECK_THAT(free_length(organic_footing_near_box(footing, box, delta, c.join)),
            Catch::Matchers::WithinAbs(free_length(c.footing), 1e-6));
    }
}

TEST_CASE("Organic footing near a box leaves out what lies far from the edges meeting the box", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    // The lower edge meets the box, and the outline turns up beyond its end and runs far round to come back. The points
    // near the end of the edge set the corners offset() places there; those far from it are left out.
    const Polygon footing{ {-3000000, 0}, {4000000, 2}, {4300000, 150000}, {4300000, 250000}, {8000000, 5000000},
        {8500000, 5500000}, {9000000, 6000000}, {9500000, 6500000}, {-3000000, 7000000} };
    const JoinType join = GENERATE(jtRound, jtMiter);
    CAPTURE(join);
    BoundingBox box = get_extents(Polyline(Point(0, -200199), Point(1000000, -200199)));
    box.offset(scaled<double>(.5));
    REQUIRE(footing.is_counter_clockwise());
    NearPolygons near;
    near.append({ footing });
    CHECK(count_points(organic_footing_near_box(near, box, 200200.f, join)) < footing.size());
    // A contour with a spike far out of the box, and an L of a hole crossing the box that reaches into the spike beyond
    // the other points of the contour, along an edge out of the box. The cut keeps the point of the spike farthest out,
    // and so the box of the contour, by which offset() grows the hole together with it, see the next test, and leaves
    // out the points beside it.
    const Polygon contour{ {-5000000, -5000000}, {5000000, -5000000}, {5000000, -4000000}, {12000000, 0},
        {5000000, 4000000}, {5000000, 5000000}, {-5000000, 5000000} };
    Polygon       hole{ {500000, 200000}, {600000, 200000}, {600000, 2000000}, {6000000, 2000000},
        {6000000, 2200000}, {500000, 2200000} };
    hole.reverse();
    NearPolygons holed;
    holed.append({ contour, hole });
    CHECK(count_points(organic_footing_near_box(holed, BoundingBox(Point(0, 0), Point(1000000, 1000000)), 200200.f,
        join)) < contour.size() + hole.size());
}

TEST_CASE("Organic footing near a box is taken whole where offset() does not grow it as one group", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    // offset() grows a hole together with its contour only where the box of the hole lies strictly inside the box of
    // a contour; otherwise it grows each outline alone first, uniting what it grows of it, and then unites them. A hole
    // crossing the box, and one touching their contour that passes by the box, which the cut would leave out.
    const Polygon contour{ {-5000000, -5000000}, {5000000, -5000000}, {5000000, 5000000}, {-5000000, 5000000} };
    Polygon       crossing{ {400000, -2000000}, {600000, -2000000}, {600000, 500000}, {400000, 500000} };
    Polygon       touching{ {600000, 1500000}, {1500000, 600000}, {5000000, 600000}, {5000000, 1500000} };
    crossing.reverse();
    touching.reverse();
    const BoundingBox box(Point(0, 0), Point(1000000, 1000000));
    NearPolygons footing;
    footing.append({ contour, crossing, touching });
    CHECK(organic_footing_near_box(footing, box, 200200.f, jtRound) == Polygons{ contour, crossing, touching });
    // Nor where the hole has the larger area: a ring 0.3 mm wide with a corner of it in the box. Of the contour the cut
    // would leave out the corner to the right, which takes more off its area than the ring has.
    const Polygon outer{ {5500000, 4500000}, {5500000, 5500000}, {-5500000, 5500000}, {-5500000, -1500000},
        {-5500000, -3500000}, {-5500000, -5500000}, {-3500000, -5500000}, {-1500000, -5500000}, {500000, -5500000},
        {5500000, -5500000} };
    const Polygon inner{ {-5200000, 5200000}, {5200000, 5200000}, {5200000, -5200000}, {-1200000, -5200000},
        {-3200000, -5200000}, {-5200000, -5200000}, {-5200000, -3200000}, {-5200000, -1200000} };
    REQUIRE(outer.is_counter_clockwise());
    REQUIRE_FALSE(inner.is_counter_clockwise());
    NearPolygons ring;
    ring.append({ outer, inner });
    CHECK(organic_footing_near_box(ring, BoundingBox(Point(-5700000, -5700000), Point(-4500000, -4500000)), 200200.f,
        jtRound) == Polygons{ outer, inner });
}

TEST_CASE("Organic footing near a box keeps the points whose chord would come near an edge meeting the box", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    // A ring around the end of a strip whose lower edge meets the box, its hole closed far out of the box by a bridge
    // beyond the strip. The points beside the bridge lie farther from the edges meeting the box than they reach grown,
    // but the chord that would replace them crosses the strip.
    const Polygon strip{ {-3000000, 0}, {4000000, 2}, {4000000, 200000}, {-3000000, 200000} };
    const Polygon ring{ {-200000, -900000}, {6100000, -900000}, {6100000, 800000}, {-200000, 800000} };
    // Clockwise, from a point where its lowest points start, so that the corner of the bridge below is no extreme.
    const Polygon hole{ {3000000, -800000}, {2000000, -800000}, {-100000, -800000}, {-100000, 700000},
        {2000000, 700000}, {3000000, 700000}, {6000000, 700000}, {6000000, -800000} };
    REQUIRE_FALSE(hole.is_counter_clockwise());
    BoundingBox box = get_extents(Polyline(Point(0, -200199), Point(1000000, -200199)));
    box.offset(scaled<double>(.5));
    // Also among edges meeting the box far from that chord, though the boxes around them hold it.
    const bool    among = GENERATE(false, true);
    CAPTURE(among);
    const Polygon rising{ {600000, -100000}, {9000000, 9000000}, {8900000, 9000000}, {500000, -100000} };
    const Polygon falling{ {500000, 100000}, {8900000, -9000000}, {9000000, -9000000}, {600000, 100000} };
    REQUIRE(rising.is_counter_clockwise());
    REQUIRE(falling.is_counter_clockwise());
    Polygons outlines{ strip, ring, hole };
    if (among)
        append(outlines, Polygons{ rising, falling });
    NearPolygons footing;
    footing.append(outlines);
    CHECK(count_points(organic_footing_near_box(footing, box, 200200.f, jtRound)) == count_points(outlines));
}

TEST_CASE("Organic footing near a box adds no outline out of reach of the edges meeting it", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    // Two strips and a hole crossing the box inside a contour, the hole touching the contour, so that offset() would
    // grow them one by one and they are taken whole. A square out of the box lies just farther from the shorter strip
    // than twice the reach of offset(), though in the box around all the edges meeting the box.
    const Polygon contour{ {-10000000, -10000000}, {10000000, -10000000}, {10000000, 10000000}, {-10000000, 10000000} };
    const Polygon shorter{ {-1000000, 100000}, {2000000, 100000}, {2000000, 200000}, {-1000000, 200000} };
    const Polygon longer{ {-1000000, 700000}, {5000000, 700000}, {5000000, 800000}, {-1000000, 800000} };
    Polygon       hole{ {900000, 950000}, {10000000, 950000}, {10000000, 1050000}, {900000, 1050000} };
    hole.reverse();
    // As organic_footing_near_box() takes them apart, the square half of SCALED_EPSILON beyond.
    const coord_t eps   = coord_t(SCALED_EPSILON);
    const coord_t apart = 2 * 200200 + eps;
    const Polygon square{ {2000000 + apart + eps / 2, -200000}, {2600000, -200000}, {2600000, 0},
        {2000000 + apart + eps / 2, 0} };
    NearPolygons  footing;
    footing.append({ contour, shorter, longer, hole, square });
    CHECK(organic_footing_near_box(footing, BoundingBox(Point(0, 0), Point(1000000, 1000000)), 200200.f, jtRound) ==
        Polygons{ contour, shorter, longer, hole });
}

TEST_CASE("Organic outlines cut at a box leave out those that only pass by it", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    // Strips passing by a corner of the box keep all their points cut at it, and clipping against all of them took a
    // time quadratic in them.
    const BoundingBox box(Point(0, 0), Point(1000000, 1000000));
    Polygons          outlines;
    for (coord_t i = 0; i < 10; ++ i) {
        const coord_t d = 35000 * i;
        outlines.push_back(Polygon{ {600000 + d, 1500000}, {1500000, 600000 + d}, {1500000, 630000 + d},
            {630000 + d, 1500000} });
        REQUIRE(outlines.back().is_counter_clockwise());
    }
    // One crossing the box, and one around it.
    const Polygon crossing{ {-500000, 200000}, {500000, 200000}, {500000, 300000}, {-500000, 300000} };
    const Polygon around{ {-5000000, -5000000}, {5000000, -5000000}, {5000000, 5000000}, {-5000000, 5000000} };
    outlines.push_back(crossing);
    outlines.push_back(around);
    CHECK(organic_outlines_into_box(outlines, box) == Polygons{ crossing, around });
}

TEST_CASE("Organic outlines cut at a box hold the points they wind round", "[TreeSupport]")
{
    using namespace Slic3r;
    // An outline crossing itself, as the cut at a box leaves one, a small part wound to the left and a large one to the
    // right: its area has the sign of the large part, and the small one is still held.
    const Polygon crossing{ { Point::new_scale(0., 0.), Point::new_scale(2., 2.), Point::new_scale(0., 2.),
        Point::new_scale(2., 0.), Point::new_scale(8., -8.), Point::new_scale(-8., -8.) } };
    const Point   small = Point::new_scale(1., 1.5), large = Point::new_scale(0., -4.);
    Polygon       round = make_circle_num_segments(scale_(20.), 16), hole = make_circle_num_segments(scale_(.2), 16);
    hole.reverse();
    hole.translate(small);
    REQUIRE(crossing.area() < 0.);
    NearPolygons alone, together;
    alone.append({ crossing });
    CHECK(alone.hold(small));
    CHECK_FALSE(alone.hold(large));
    CHECK_FALSE(alone.hold(Point::new_scale(30., 0.)));
    together.append({ round, hole });
    CHECK(together.hold(large));
    CHECK_FALSE(together.hold(small));
    CHECK_FALSE(NearPolygons{}.hold(small));
}

TEST_CASE("Organic bodies are told to be wide as the whole of them taken in tells it", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    // Strips of many points, a little narrower and a little wider than twice the inset, with notches from both sides
    // whose mitered corners reach across what is left between them, and rings of the same widths: a small part of such
    // a body may look wide where the whole of it is not.
    const float  inset = scaled<float>(0.5);
    const double d     = double(inset);
    // A side of a strip from left to right at y, its notches going down.
    const auto side = [d](const double y, const double pitch, const double depth, const double half_width) {
        Points points;
        for (double x = 0.; x < 60. * d; x += pitch) {
            for (double at = 0.; at < pitch - 2. * half_width; at += 0.25 * d)
                points.emplace_back(coord_t(x + at), coord_t(y));
            points.emplace_back(coord_t(x + pitch - 2. * half_width), coord_t(y));
            points.emplace_back(coord_t(x + pitch - half_width), coord_t(y - depth));
        }
        return points;
    };
    size_t left = 0, gone = 0;
    for (const double half : { 0.95, 1.02, 1.1, 1.3, 1.6, 2.2 }) {
        for (const double pitch : { 0.6, 0.8, 1.5, 3.1, 4.7, 7.9 })
            for (const double depth : { 0.05, 0.1, 0.2, 0.5, 0.9 })
                for (const double notch : { 0.04, 0.08, 0.12, 0.25 }) {
                    CAPTURE(half, pitch, depth, notch);
                    Polygon strip;
                    strip.points = side(half * d, pitch * d, depth * half * d, notch * d);
                    Points below = strip.points;
                    std::reverse(below.begin(), below.end());
                    for (const Point &point : below)
                        strip.points.emplace_back(point.x(), - point.y());
                    strip.make_counter_clockwise();
                    REQUIRE(strip.size() > 200);
                    const bool leaves = ! offset(strip, - inset).empty();
                    CHECK(organic_inset_leaves_some({ strip }, inset) == leaves);
                    ++ (leaves ? left : gone);
                }
        CAPTURE(half);
        const Polygon outer = make_circle_num_segments(20. * d, 400);
        Polygon       inner = make_circle_num_segments((20. - 2. * half) * d, 400);
        inner.reverse();
        const Polygons ring{ outer, inner };
        CHECK(organic_inset_leaves_some(ring, inset) == ! offset(ring, - inset).empty());
        CHECK(organic_inset_leaves_some({ outer }, inset));
    }
    CHECK(left > 50);
    CHECK(gone > 50);
}

TEST_CASE("Organic islands are printed solid where the solid parts of their layer lie in them", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r;
    const auto square = [](const double x, const double y, const double size) {
        return Polygon{ Point::new_scale(x, y), Point::new_scale(x + size, y), Point::new_scale(x + size, y + size),
            Point::new_scale(x, y + size) };
    };
    // The first island lies in the hole of a solid part of a body around it, the second holds a small solid part, the
    // third one over most of it, and the fourth none.
    Polygon hole = square(-1., -1., 12.);
    hole.reverse();
    const Polygons solid{ square(-2., -2., 14.), hole, square(22., 2., 6.), square(39.5, -1., 10.) };
    const coord_t  width = scaled<coord_t>(0.4);
    const auto     fill  = [&](const double x, bool &walled) {
        return organic_solid_fill(ExPolygon(square(x, 0., 10.)), solid, width, walled);
    };
    bool walled = false;
    CHECK(fill(0., walled).empty());
    CHECK(walled);
    const Polygons part = fill(20., walled);
    CHECK(walled);
    CHECK_THAT(area(part) * SCALING_FACTOR * SCALING_FACTOR, Catch::Matchers::WithinAbs(36., 0.01));
    CHECK(fill(40., walled) == Polygons{ square(40., 0., 10.) });
    CHECK_FALSE(walled);
    CHECK(fill(60., walled).empty());
    CHECK(walled);
}

TEST_CASE("The solid fill of an Organic island is that of the whole solid part reaching over many islands", "[TreeSupport][Solid]")
{
    using namespace Slic3r;
    // A solid comb below a row of islands: a tooth goes up over a part of each second island and bends over the top of
    // the next one, so that an island meets only a few of the many edges. Its zigzag side runs within a millimetre of
    // the outline of the island: a cut that leaves out what lies so near the outline straightens it.
    constexpr int teeth = 20;
    Polygon       comb;
    comb.points.emplace_back(Point::new_scale(-5., -8.));
    comb.points.emplace_back(Point::new_scale(20. * teeth, -8.));
    for (int i = teeth - 1; i >= 0; --i) {
        const double x = 20. * i;
        for (const Vec2d &p : { Vec2d(x + 3., -4.), Vec2d(x + 3., 7.), Vec2d(x + 14., 7.), Vec2d(x + 14., 13.) })
            comb.points.emplace_back(Point::new_scale(p.x(), p.y()));
        for (int y = 12; y > -4; --y)
            comb.points.emplace_back(Point::new_scale(x + (y % 2 == 0 ? 0.85 : 0.95), double(y)));
        comb.points.emplace_back(Point::new_scale(x + 0.85, -4.));
    }
    comb.points.emplace_back(Point::new_scale(-5., -4.));
    REQUIRE(comb.is_counter_clockwise());
    const Polygons solid{ comb };
    const coord_t  width = scaled<coord_t>(0.4);
    for (int i = 0; i < 2 * teeth; ++i) {
        CAPTURE(i);
        const Polygon   outline{ Point::new_scale(10. * i, 0.), Point::new_scale(10. * i + 8., 0.),
            Point::new_scale(10. * i + 8., 10.), Point::new_scale(10. * i, 10.) };
        const ExPolygon island(outline);
        const Polygons  whole = intersection(Polygons{ outline }, solid);
        REQUIRE(2. * area(whole) < island.area());
        bool           walled = false;
        const Polygons part   = organic_solid_fill(island, solid, width, walled);
        CHECK(walled);
        CHECK_FALSE(part.empty());
        const Polygons expected = intersection(whole, offset(Polygons{ outline }, -2.f * float(width)));
        CHECK_THAT(area(part) * SCALING_FACTOR * SCALING_FACTOR,
            Catch::Matchers::WithinAbs(area(expected) * SCALING_FACTOR * SCALING_FACTOR, 1e-6));
        CHECK(diff(part, offset(expected, float(SCALED_EPSILON))).empty());
    }
}

TEST_CASE("Organic material near a part touches it as the whole of it grown does", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    // A wide outline far from a part, with a spike 40 nm thick reaching to 1 um from it. offset() drops each point
    // closer than a fraction of the offset to the last one it kept: of the whole outline, one point of the tip of the
    // spike, which then still reaches the part grown by 0.01 mm. Cut off from the outline where it leaves the box the
    // part is looked for in, the spike would be a strip of its own, which offset() drops whole.
    const coord_t gap = 1000, thick = 40, mid = 100000;
    const Polygon part{ { 0, 0 }, { 2 * mid, 0 }, { 2 * mid, 2 * mid }, { 0, 2 * mid } };
    Polygon       material{ { -2000000, -1000000 }, { -1000000, -1000000 }, { -1000000, mid - thick / 2 },
        { -gap, mid - thick / 2 }, { -gap, mid + thick / 2 }, { -1000000, mid + thick / 2 }, { -1000000, 1000000 },
        { -2000000, 1000000 } };
    // Which point offset() keeps depends on where it starts going around the outline.
    const int start = GENERATE(0, 1, 2, 3, 4, 5, 6, 7);
    CAPTURE(start);
    std::rotate(material.points.begin(), material.points.begin() + start, material.points.end());
    REQUIRE(material.is_counter_clockwise());
    NearPolygons near;
    near.grow = float(scaled<double>(0.01));
    near.append({ material });
    REQUIRE_FALSE(intersection(Polygons{ part }, offset(Polygons{ material }, near.grow)).empty());
    CHECK(near.touch({ part }));
}

TEST_CASE("Organic trees near the bed move no farther a layer than their walls print over the walls below", "[TreeSupport][Radius]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // The settings at a layer height, a line width and a branch angle, the foot growing by up to 40 degrees a layer.
    const auto settings = [](const double layer, const double line, const double angle) {
        TreeSupportSettings result{};
        result.support_line_width           = scaled<coord_t>(line);
        result.maximum_move_distance        = angle < 90. ? coord_t(std::tan(angle * M_PI / 180.) * scaled<double>(layer)) :
                                                            std::numeric_limits<coord_t>::max();
        result.bp_radius_increase_per_layer = std::min(std::tan(0.7) * scaled<double>(layer), 0.5 * scaled<double>(line));
        return result;
    };
    // Layers 0.2 mm and lines 0.42 mm, the defaults: the branch angle moves a tree by 0.168 mm a layer, and near the bed it
    // moves by half a line at most.
    const TreeSupportSettings coarse = settings(0.2, 0.42, 40.);
    CHECK(coarse.maximum_move_distance + coarse.foot_move_increase() <= coarse.support_line_width / 2);
    CHECK(coarse.foot_move_increase() > 0);
    // At fine layers the whole growth of the foot fits within half a line.
    for (const TreeSupportSettings &fine : { settings(0.02, 0.22, 35.), settings(0.04, 0.22, 40.) }) {
        CAPTURE(fine.maximum_move_distance);
        CHECK(fine.foot_move_increase() == coord_t(fine.bp_radius_increase_per_layer));
    }
    // A branch angle moving a tree by half a line or more leaves nothing to add.
    CHECK(settings(0.2, 0.42, 70.).foot_move_increase() == 0);
    CHECK(settings(0.2, 0.42, 90.).foot_move_increase() == 0);
}

TEST_CASE("Organic branches lean by the branch angle and what their radius grows by a layer", "[TreeSupport][Radius]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // The settings at a layer height, a line width, a branch angle and a tip diameter, with branches 1 mm across that
    // widen by 5 degrees below their tips and more on the foot layers over the bed.
    const LayerIndex foot = 10;
    const auto settings = [](const double layer, const double line, const double angle, const double tip) {
        TreeSupportSettings result{};
        result.support_line_width               = scaled<coord_t>(line);
        result.maximum_move_distance            = angle < 90. ?
            coord_t(std::tan(angle * M_PI / 180.) * scaled<double>(layer)) : std::numeric_limits<coord_t>::max();
        result.branch_radius                    = scaled<coord_t>(0.5);
        result.min_radius                       = scaled<coord_t>(tip / 2.);
        result.tip_layers                       = size_t(std::max(1., 0.5 / layer));
        result.branch_radius_increase_per_layer = std::tan(5. * M_PI / 180.) * scaled<double>(layer);
        result.bp_radius_increase_per_layer     = 0.8 * scaled<double>(layer);
        result.layer_start_bp_radius            = foot;
        return result;
    };
    const auto lean = [](const TreeSupportSettings &from, const LayerIndex layer) {
        return unscaled<double>(from.branch_lean(layer));
    };
    const double move = 0.02 * std::tan(40. * M_PI / 180.);
    // The tip widens from 0.5 to 1 mm over 25 layers of 0.02 mm, a hundredth of a millimetre of the radius a layer.
    const TreeSupportSettings fine = settings(0.02, 0.22, 40., 0.5);
    CHECK_THAT(lean(fine, foot), Catch::Matchers::WithinAbs(move + 0.01, 1e-5));
    // As wide as the branch, the tip does not widen, and the branch below it does by its own angle.
    const TreeSupportSettings straight = settings(0.02, 0.22, 40., 1.);
    CHECK_THAT(lean(straight, foot), Catch::Matchers::WithinAbs(move + 0.02 * std::tan(5. * M_PI / 180.), 1e-5));
    // Where a foot may widen, a branch leans by its growth as well.
    for (const LayerIndex layer : { 0, 9 }) {
        CAPTURE(layer);
        CHECK_THAT(lean(fine, layer), Catch::Matchers::WithinAbs(move + 0.01 + 0.016, 1e-5));
    }
    // Nowhere does the radius grow by more a layer than what the lean leaves for it.
    for (const TreeSupportSettings &tree : { fine, straight })
        for (size_t layer = 0; layer < 60; ++ layer) {
            CAPTURE(layer);
            const coord_t growth = tree.getRadius(layer + 1) - tree.getRadius(layer);
            CHECK(growth <= tree.branch_lean(foot) - tree.maximum_move_distance + 1);
        }
    // Layers 0.2 mm and lines 0.42 mm: no more than half a line, or the branch angle where that moves a branch by more.
    for (const LayerIndex layer : { LayerIndex(0), foot }) {
        CAPTURE(layer);
        CHECK(settings(0.2, 0.42, 40., 0.5).branch_lean(layer) == scaled<coord_t>(0.21));
        for (const double angle : { 70., 90. }) {
            const TreeSupportSettings steep = settings(0.2, 0.42, angle, 0.5);
            CHECK(steep.branch_lean(layer) == steep.maximum_move_distance);
        }
    }
}

// A tree is not given a base wider than it is tall, as in PrusaSlicer.
TEST_CASE("Organic base cone of a short tree is limited by its height", "[TreeSupport][Radius]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    TreeSupportSettings settings;
    settings.layer_height = scaled<coord_t>(0.2);
    settings.branch_radius = scaled<coord_t>(1.);
    settings.bp_radius = scaled<coord_t>(3.75);
    settings.bp_radius_increase_per_layer = scaled<double>(0.1);
    settings.layer_start_bp_radius = 27;
    // The tip of this tree is 2 mm above the bed: a base radius of 1 mm at the bed,
    CHECK(settings.recommendedMinRadius(0, 10) == scaled<coord_t>(1.));
    // less one radius increase for every layer above the bed.
    CHECK(settings.recommendedMinRadius(2, 8) == scaled<coord_t>(0.8));
    // A tree taller than the base diameter keeps the full base.
    CHECK(settings.recommendedMinRadius(0, 100) == scaled<coord_t>(3.75));
    // There is no base cone above its start.
    CHECK(settings.recommendedMinRadius(30, 70) == 0);
}

TEST_CASE("Organic bodies fill holes that the body above covers", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    // A trunk 10 mm wide with a hole around a branch 2 mm wide.
    auto hollow = [&disc](double x, double hole_radius = 3.) {
        Polygon hole = disc(x, hole_radius);
        hole.reverse();
        Polygons trunk{disc(x, 5.), hole};
        if (hole_radius > 1.5)
            trunk.push_back(disc(x, 1.));
        return trunk;
    };
    // A trunk with a slit 0.3 mm wide, narrower than two lines.
    auto slit = [&disc](double x) {
        Polygon hole({Point::new_scale(x - 2., -0.15), Point::new_scale(x + 2., -0.15),
                      Point::new_scale(x + 2., 0.15), Point::new_scale(x - 2., 0.15)});
        hole.reverse();
        return Polygons{disc(x, 5.), hole};
    };
    // A trunk with a slit 0.3 mm wide from its centre out through its side.
    auto notched = [&disc](double x) {
        const Polygon cut({Point::new_scale(x, -0.15), Point::new_scale(x + 6., -0.15),
                           Point::new_scale(x + 6., 0.15), Point::new_scale(x, 0.15)});
        return diff(Polygons{disc(x, 5.)}, Polygons{cut});
    };
    // Trunk A merges into a body without a hole on the top layer, as a branch inside a hollow trunk
    // merges into it. The hole of trunk B goes on to the top. The model passes through trunk C. The hole
    // of trunk D narrows on the top layer to 1.5 mm. The slits of trunks E and F close on the top layer,
    // the one of trunk G goes on to the top. The model reaches 0.05 mm into the hole of trunk H, at its side.
    std::vector<SupportGeneratorLayer> storage(3);
    std::vector<Polygons> model(3);
    for (size_t i = 0; i < storage.size(); ++i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        const bool top = i + 1 == storage.size();
        layer.polygons = top ? Polygons{disc(0., 5.)} : hollow(0.);
        append(layer.polygons, hollow(20.));
        append(layer.polygons, top ? Polygons{disc(40., 5.)} : hollow(40.));
        append(layer.polygons, hollow(60., top ? 1.5 : 3.));
        append(layer.polygons, top ? Polygons{disc(80., 5.)} : slit(80.));
        append(layer.polygons, top ? Polygons{disc(100., 5.)} : notched(100.));
        append(layer.polygons, notched(120.));
        append(layer.polygons, top ? Polygons{disc(140., 5.)} : hollow(140.));
        if (! top)
            model[i] = {disc(40., 0.5), disc(143.45, 0.5)};
    }
    SupportGeneratorLayersPtr bodies;
    for (SupportGeneratorLayer &layer : storage)
        bodies.push_back(&layer);
    organic_fill_covered_holes(bodies, model, scaled<coord_t>(0.22), true);
    for (size_t i = 0; i + 1 < storage.size(); ++i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        // Trunk A holds its branch and the hole around it as one solid body,
        CHECK_THAT(area(intersection(body, {disc(0., 5.)})), Catch::Matchers::WithinRel(area(disc(0., 5.)), 0.001));
        // trunk B keeps the hole that goes on above it,
        CHECK_FALSE(contains(body, Point::new_scale(22.5, 0.)));
        // and so do trunk C, through which the model passes, and trunk H, whose hole it only just reaches into.
        CHECK_FALSE(contains(body, Point::new_scale(42.5, 0.)));
        CHECK_FALSE(contains(body, Point::new_scale(138., 0.)));
        // The hole of trunk D narrows to the hole above it.
        CHECK(contains(body, Point::new_scale(62.5, 0.)));
        CHECK_FALSE(contains(body, Point::new_scale(61.25, 0.)));
        // Trunks E and F have no slit left,
        CHECK(contains(body, Point::new_scale(80., 0.)));
        CHECK(contains(body, Point::new_scale(102., 0.)));
        // trunk G keeps the slit that goes on above it.
        CHECK_FALSE(contains(body, Point::new_scale(122., 0.)));
    }
}

TEST_CASE("Organic filled bodies keep the wide room between branches leaning together open", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Branches in a ring round a room 8 mm wide lean together going up, by 0.1 mm a layer, till the room closes. On the
    // lowest layer they stand apart. Of a hollow body the whole of the room is filled, as the walls above it go round
    // no room. In a filled one it stays open, but the last 1.6 mm of it, less than four lines of 0.42 mm. A gap 1 mm
    // wide round a branch in a trunk beside it, which closes on the top layer, is filled in both.
    const bool hollow = GENERATE(true, false);
    CAPTURE(hollow);
    const auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 128);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    const auto ring = [&disc](double x, double inner) {
        Polygon hole = disc(x, inner);
        hole.reverse();
        return Polygons{ disc(x, 8.), hole };
    };
    constexpr size_t                   closed = 41;
    std::vector<SupportGeneratorLayer> storage(closed + 1);
    const std::vector<Polygons>        model(storage.size());
    SupportGeneratorLayersPtr          bodies;
    const auto room_radius = [](size_t i) { return 0.1 * double(closed - i); };
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.2 * double(i);
        layer.print_z  = layer.bottom_z + 0.2;
        layer.height   = 0.2;
        layer.polygons = i < closed ? ring(0., room_radius(i)) : Polygons{ disc(0., 8.) };
        if (i == 0)
            layer.polygons = diff(layer.polygons, Polygons{ Polygon({ Point::new_scale(-9., -1.5),
                Point::new_scale(9., -1.5), Point::new_scale(9., 1.5), Point::new_scale(-9., 1.5) }) });
        append(layer.polygons, i < closed ? ring(20., 3.) : Polygons{ disc(20., 8.) });
        if (i < closed)
            layer.polygons.push_back(disc(20., 2.));
        bodies.push_back(&layer);
    }
    organic_fill_covered_holes(bodies, model, scaled<coord_t>(0.42), hollow);
    for (size_t i = 1; i < closed; ++ i) {
        CAPTURE(i, room_radius(i));
        const Polygons room = diff(Polygons{ disc(0., 7.9) }, storage[i].polygons);
        if (hollow || room_radius(i) < 0.8)
            CHECK(area(room) < scaled<double>(0.01) * scaled<double>(1.));
        else if (room_radius(i) > 0.9)
            CHECK_THAT(area(room), Catch::Matchers::WithinRel(area(disc(0., room_radius(i))), 0.01));
        CHECK_THAT(area(intersection(storage[i].polygons, Polygons{ disc(20., 8.) })),
            Catch::Matchers::WithinRel(area(disc(20., 8.)), 0.001));
    }
}

TEST_CASE("Organic bodies fill the closed bottom of a notch between their branches", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double y, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, y));
        return circle;
    };
    // A hole of width mm in a trunk 10 mm wide, at 2 mm from its centre.
    auto holed = [&disc](double x, double width) {
        Polygon hole = disc(x, 2., width / 2.);
        hole.reverse();
        return Polygons{ disc(x, 0., 5.), hole };
    };
    // The same trunk with a notch as wide from the hole out through its side.
    auto notched = [&disc](double x, double width) {
        const Polygon cut({ Point::new_scale(x - width / 2., 2.), Point::new_scale(x + width / 2., 2.),
                            Point::new_scale(x + width / 2., 6.), Point::new_scale(x - width / 2., 6.) });
        return diff(Polygons{ disc(x, 0., 5.) }, union_(Polygons{ cut, disc(x, 2., width / 2.) }));
    };
    // Where two branches merge going down, the notch between them closes into a hole 0.3 mm wide, narrower than
    // two lines, under which trunk A is solid. In a hollow trunk the wall of that hole stands on nothing. In trunk E
    // the hole goes on down for two layers before it closes. The hole of trunk B instead goes on to the top, the
    // notch of trunk C goes on below it. The hole of trunk D, 1 mm wide, stays under the walls of the branches above
    // it, which would otherwise bridge over it, and so does the narrow hole of trunk F, which opens below into one. The
    // holes of trunk G, two layers deep, open below into a notch.
    std::vector<SupportGeneratorLayer> storage(4);
    std::vector<Polygons> model(4);
    for (size_t i = 0; i < storage.size(); ++i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = i == 0 ? Polygons{ disc(0., 0., 5.) } : i == 1 ? holed(0., 0.3) : notched(0., 0.3);
        append(layer.polygons, i == 0 ? Polygons{ disc(20., 0., 5.) } : holed(20., 0.3));
        append(layer.polygons, i == 1 ? holed(40., 0.3) : notched(40., 0.3));
        append(layer.polygons, i == 0 ? Polygons{ disc(60., 0., 5.) } : i == 1 ? holed(60., 1.) : notched(60., 1.));
        append(layer.polygons, i == 0 ? Polygons{ disc(80., 0., 5.) } : i < 3 ? holed(80., 0.3) : notched(80., 0.3));
        append(layer.polygons, i == 0 ? holed(100., 1.) : i < 3 ? holed(100., 0.3) : notched(100., 0.3));
        append(layer.polygons, i == 1 || i == 2 ? holed(120., 0.3) : notched(120., 0.3));
    }
    SupportGeneratorLayersPtr bodies;
    for (SupportGeneratorLayer &layer : storage)
        bodies.push_back(&layer);
    organic_fill_covered_holes(bodies, model, scaled<coord_t>(0.22), true);
    for (size_t i = 1; i < 3; ++i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        // Trunk A has the hole filled and trunk E the holes over both layers,
        if (i == 1)
            CHECK(contains(body, Point::new_scale(0., 2.)));
        CHECK(contains(body, Point::new_scale(80., 2.)));
        // trunk B keeps the hole that goes on above it,
        CHECK_FALSE(contains(body, Point::new_scale(20., 2.)));
        // trunk C the hole over the notch below,
        CHECK_FALSE(contains(body, Point::new_scale(40., 2.)));
        // trunk D its wide hole, trunk F the narrow hole over a wide one and trunk G the holes over a notch.
        CHECK_FALSE(contains(body, Point::new_scale(60., 2.)));
        CHECK_FALSE(contains(body, Point::new_scale(100., 2.)));
        CHECK_FALSE(contains(body, Point::new_scale(120., 2.)));
    }
}

TEST_CASE("Organic bodies widen under a roof that bridges the gaps between them", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.22 mm wide, tips 0.8 mm across, layers 0.02 mm and a branch angle of 40 degrees, by which a wall may
    // overhang the one below it.
    const coord_t line_width = scaled<coord_t>(0.22), tip_radius = scaled<coord_t>(0.4);
    const double  step       = 0.11;
    const double  move       = std::tan(40. * M_PI / 180.) * 0.02;
    const double  reach      = GENERATE(0.235, 0.18);
    // Vertical bodies widen the same whether the growth is limited or not, as on a belt.
    const bool    limited    = GENERATE(true, false);
    CAPTURE(reach, limited);
    // Two rows of three tips 1.7 mm apart, 0.9 mm between their edges, under strips of roof as wide as the tips,
    // the second row with a sliver of model between two of its tips; a trunk 6 mm wide under a roof reaching
    // 1.5 mm beyond it.
    Polygons tips;
    for (double x : { -1.7, 0., 1.7, 58.3, 60., 61.7 })
        tips.push_back(disc(x, 0.4));
    const Polygons trunk{ disc(20., 3.) };
    const Polygons row{ rectangle(-2.3, -0.4, 4.6, 0.8) };
    const size_t   num_layers = 60, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { row.front(), rectangle(16., -2., 8.5, 4.), rectangle(57.7, -0.4, 4.6, 0.8) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = union_(tips, trunk);
        model[i]       = { rectangle(60.8, -1., 0.1, 2.) };
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, limited, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach));
    const Polygons original = union_(tips, trunk);
    const Polygons &top     = storage.back().polygons;
    // The roof over the first row lies within reach of the tips below it, whose flares merge, being printed solid.
    CHECK(diff(row, offset(top, scaled<float>(reach + 0.005))).empty());
    CHECK(contains(top, Point::new_scale(0.6, 0.)));
    CHECK(contains(storage.back().solid_polygons, Point::new_scale(0.85, 0.)));
    // The trunk widens toward the roof beyond it by a band printed solid.
    CHECK(contains(top, Point::new_scale(23.3, 0.)));
    CHECK(contains(storage.back().solid_polygons, Point::new_scale(23.3, 0.)));
    for (size_t i = 0; i < storage.size(); ++ i) {
        CAPTURE(i);
        const Polygons &body  = storage[i].polygons;
        const Polygons  added = diff(body, original);
        // A layer overhangs the one below it by the branch angle at most.
        if (i > 0)
            CHECK(diff(body, offset(storage[i - 1].polygons, scaled<float>(move + 0.005))).empty());
        // Nothing grows beyond the roof or into the model.
        CHECK(diff(added, offset(roofs[roof_layer], scaled<float>(step + 0.005))).empty());
        CHECK(intersection(added, model[i]).empty());
        // The widened tips are printed solid, the trunk is not.
        if (! added.empty())
            CHECK(diff(intersection(body, offset(tips, scaled<float>(1.))), offset(storage[i].solid_polygons, SCALED_EPSILON)).empty());
        CHECK_FALSE(contains(storage[i].solid_polygons, Point::new_scale(20., 0.)));
    }
    // The tips widen over the layers the branch angle takes them, no more.
    CHECK(diff(storage.front().polygons, original).empty());
    CHECK(diff(original, storage.front().polygons).empty());
}

TEST_CASE("Organic bodies widen under a part of a roof printed in loops too narrow for a loop", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide, layers 0.12 mm and a branch angle of 40 degrees. A tip 0.8 mm across stands under a strip of
    // roof printed in loops, 0.4 mm wide and reaching 1.1 mm beyond the tip: a little narrower than a line, the strip
    // gets no loop, see organic_roof_loops(), though the fill, taking its outermost loop in by half its spacing, may
    // print one there. Its end lying farther than reach from the tip, the tip widens toward it until every point of it
    // lies within reach.
    const coord_t line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double  move       = std::tan(40. * M_PI / 180.) * 0.12;
    const double  reach      = 0.63;
    const size_t  num_layers = 20, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(0., -0.2, 1.5, 0.4) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.12 * double(i);
        layer.print_z  = layer.bottom_z + 0.12;
        layer.height   = 0.12;
        layer.polygons = { disc(0., 0.4) };
        bodies[i]      = &layer;
    }
    REQUIRE_FALSE(diff(roofs[roof_layer], offset(storage.back().polygons, scaled<float>(reach + 0.005))).empty());
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach));
    CHECK(diff(roofs[roof_layer], offset(storage.back().polygons, scaled<float>(reach + 0.005))).empty());
}

TEST_CASE("Organic bodies widen under a roof only as far as it hangs near them", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide, layers 0.12 mm and a branch angle of 40 degrees. A tip 0.8 mm across stands under a strip of
    // roof 0.4 mm wide reaching 1.1 mm beyond it, which the tip widens toward until it holds it. 8 mm away a trunk 2 mm
    // across holds a square of the same roof all over, farther from the strip than the bodies near it widen. The roof
    // printed in lines or in loops, the tip widens as far with the trunk as without it: the part of the roof the trunk
    // holds never hangs, so it keeps the tip widening no step longer. Behind the tip a post 0.8 mm across holds
    // another square all over, a little farther from where the strip hangs than the bodies near it widen, 2.1 mm, and
    // stays as it is.
    const bool lines = GENERATE(false, true);
    CAPTURE(lines);
    const coord_t   line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double    move       = std::tan(40. * M_PI / 180.) * 0.12;
    const double    reach      = 0.63;
    const size_t    num_layers = 20, roof_layer = num_layers - 1;
    const Polygon   strip      = rectangle(0., -0.2, 1.5, 0.4);
    const Polygon   post       = disc(-2.4, 0.4);
    const Polygons  near_tip{ rectangle(-3., -3., 6., 6.) };
    // The layers of the bodies near the tip once widened.
    const auto widen = [&](const bool trunk) {
        std::vector<SupportGeneratorLayer> storage(roof_layer);
        std::vector<Polygons> roofs(num_layers), model(num_layers);
        roofs[roof_layer] = { strip, rectangle(-2.9, -0.5, 1., 1.) };
        if (trunk)
            roofs[roof_layer].push_back(rectangle(-8.5, -0.5, 1., 1.));
        SupportGeneratorLayersPtr bodies(num_layers, nullptr);
        for (size_t i = 0; i < storage.size(); ++ i) {
            SupportGeneratorLayer &layer = storage[i];
            layer.bottom_z = 1. + 0.12 * double(i);
            layer.print_z  = layer.bottom_z + 0.12;
            layer.height   = 0.12;
            layer.polygons = { disc(0., 0.4), post };
            if (trunk)
                layer.polygons.push_back(disc(-8., 1.));
            bodies[i] = &layer;
        }
        organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
            scaled<coord_t>(reach), lines ? std::vector<double>{ 0. } : std::vector<double>{});
        std::vector<Polygons> widened;
        for (const SupportGeneratorLayer &layer : storage)
            widened.push_back(intersection(layer.polygons, near_tip));
        return widened;
    };
    const std::vector<Polygons> alone = widen(false), beside = widen(true);
    REQUIRE(alone.size() == beside.size());
    CHECK(diff(Polygons{ strip }, offset(beside.back(), scaled<float>(reach + 0.005))).empty());
    // Holding the strip, the tip stops short of the widest, two and a half lines out, which reaches 1.4 mm along it.
    CHECK(intersection(beside.back(), Polygons{ rectangle(1.4, -0.2, 0.4, 0.4) }).empty());
    // 0.001 mm2.
    const double tolerance = scaled<double>(scaled<double>(0.001));
    for (size_t i = 0; i < alone.size(); ++ i) {
        CAPTURE(i, area(alone[i]), area(beside[i]));
        CHECK(area(diff(beside[i], alone[i])) < tolerance);
        CHECK(area(diff(alone[i], beside[i])) < tolerance);
        CHECK(area(diff(intersection(beside[i], Polygons{ rectangle(-3., -3., 1.45, 6.) }), Polygons{ post })) <
            tolerance);
    }
}

TEST_CASE("Organic bodies widening under a roof stay as they are far from it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees. A body 40 mm long grows by 0.1 mm a layer on
    // both of its long sides going up, less than a body may. A roof reaches 1 mm past one of its ends, so that the body
    // widens there, over some layers below the roof as well. The other end lies 37 mm from the roof.
    const coord_t line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double  move       = std::tan(40. * M_PI / 180.) * 0.2;
    const double  reach      = 0.63;
    const bool    limited    = GENERATE(true, false);
    CAPTURE(limited);
    const size_t  num_layers = 14, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), original(roof_layer);
    roofs[roof_layer] = { rectangle(-1., -1., 4., 2.) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        const double less = 0.1 * double(storage.size() - 1 - i);
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.2 * double(i);
        layer.print_z  = layer.bottom_z + 0.2;
        layer.height   = 0.2;
        layer.polygons = original[i] = { rectangle(0., less - 3., 40., 6. - 2. * less) };
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, limited, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach));
    // Under the roof the body widens until it holds it, and so does the layer below.
    CHECK(diff(roofs[roof_layer], offset(storage.back().polygons, scaled<float>(reach + 0.005))).empty());
    CHECK(contains(storage.back().polygons, Point::new_scale(-0.3, 0.)));
    CHECK(contains(storage[storage.size() - 2].polygons, Point::new_scale(-0.15, 0.)));
    // Farther than 2 mm from the roof, each layer stays as it was.
    const Polygons near_roof = offset(roofs[roof_layer], scaled<float>(2.));
    for (size_t i = 0; i < storage.size(); ++ i) {
        CAPTURE(i);
        CHECK(diff(diff(storage[i].polygons, offset(original[i], SCALED_EPSILON)), near_roof).empty());
        CHECK(diff(original[i], offset(storage[i].polygons, SCALED_EPSILON)).empty());
    }
}

TEST_CASE("Organic bodies leaning towards a roof from beside it widen over all the layers of the flare", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide, and a tip 1.1 mm wide or a body 2.5 mm wide leaning by the branch angle. It ends 0.2 mm
    // beside a roof 1.4 mm wide, so each layer lower down lies farther from it: with layers of 0.12 mm and 40 degrees
    // 1.2 mm ten layers below the top one, with 0.3 mm and 60 degrees, where the body leans more than a step a layer,
    // 2.3 mm four layers below it. The layers widen as many steps less as they lie below the top one, so that none of
    // them stands out over the one below it. A body leaning towards the roof from its other side ends 1.05 mm beside
    // it, too far to widen, and stays as it is on every layer.
    const coord_t line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double  reach      = 0.63;
    const auto [width, height, angle, num_widened, limited] = GENERATE(table<double, double, double, size_t, bool>({
        { 1.1, 0.12, 40., 11, true }, { 1.1, 0.12, 40., 11, false }, { 2.5, 0.12, 40., 11, true },
        { 2.5, 0.12, 40., 11, false }, { 2.5, 0.3, 60., 5, false } }));
    const double  move       = std::tan(angle * M_PI / 180.) * height;
    CAPTURE(width, angle, limited);
    const size_t  num_layers = 26, roof_layer = num_layers - 1, top = roof_layer - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), original(roof_layer);
    roofs[roof_layer] = { rectangle(0., -1., 1.4, 2.) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        layer.polygons = original[i] = { rectangle(-0.2 - width - move * double(top - i), -3., width, 6.),
                                         rectangle(2.45 + move * double(top - i), -3., 2.5, 6.) };
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, limited, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach));
    CHECK(diff(roofs[roof_layer], offset(storage[top].polygons, scaled<float>(reach + 0.005))).empty());
    // How far a layer may stand out over the one below it: half a line, or unlimited its lean and a step.
    const double beyond = limited ? 0.21 : move + std::min(move, 0.21);
    for (size_t i = top + 1 - num_widened; i <= top; ++ i) {
        CAPTURE(i);
        CHECK_FALSE(diff(storage[i].polygons, offset(original[i], scaled<float>(0.05))).empty());
        CHECK(diff(intersection(storage[i].polygons, Polygons{ rectangle(2., -5., 10., 10.) }),
            offset(original[i], SCALED_EPSILON)).empty());
        CHECK(diff(storage[i].polygons, offset(storage[i - 1].polygons, scaled<float>(beyond + 0.01))).empty());
    }
}

TEST_CASE("Organic bodies growing towards a roof faster than the branch angle widen under it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, layers 0.12 mm and a branch angle of 40 degrees, by which a body leans 0.1 mm a layer. This
    // one grows by half a line a layer over the last eight, as far as a body may, and ends 0.2 mm beside the roof.
    // Below them it goes straight up, 1.9 mm from the roof: only there can the flare begin, as no layer above may grow
    // any faster.
    const coord_t line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double  move       = std::tan(40. * M_PI / 180.) * 0.12;
    const size_t  num_layers = 26, roof_layer = num_layers - 1, top = roof_layer - 1;
    auto rectangle = [](double from, double to, double half_depth) {
        return Polygon({Point::new_scale(from, -half_depth), Point::new_scale(to, -half_depth),
                        Point::new_scale(to, half_depth), Point::new_scale(from, half_depth)});
    };
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), original(roof_layer);
    roofs[roof_layer] = { rectangle(0., 1.4, 1.) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.12 * double(i);
        layer.print_z  = layer.bottom_z + 0.12;
        layer.height   = 0.12;
        layer.polygons = original[i] = { rectangle(-6., -0.2 - 0.21 * double(std::min<size_t>(top - i, 8)), 3.) };
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(0.63));
    CHECK_FALSE(diff(storage[top].polygons, offset(original[top], scaled<float>(0.25))).empty());
    for (size_t i = 1; i <= top; ++ i) {
        CAPTURE(i);
        CHECK(diff(storage[i].polygons, offset(storage[i - 1].polygons, scaled<float>(0.22))).empty());
    }
}

TEST_CASE("Organic bodies widen under a roof printed in loops but where a base interface under it prints lines", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.22 mm wide, tips 0.8 mm across, layers 0.02 mm and a branch angle of 40 degrees. Two trunks 10 mm long,
    // 1 mm and 2 mm wide, 0.27 mm apart under a roof over both printed in loops, a quarter of a line apart from half a
    // line in, some of which run along the gap between them, over neither. Where a base interface prints the lowest
    // layer of the roof, it prints lines across the gap, which bridge it, or along it, which do not; where the model
    // cut the stack of the roof short before its base interface, the lowest layer prints loops, and the bodies widen
    // into the gap under them, but under a part of the roof a base interface prints.
    enum { Base, Loops, Along, Split };
    // Generate ints: GCC rejects a generator over this unnamed enum local to the test case, which has no linkage.
    const int mode = GENERATE(as<int>{}, Base, Loops, Along, Split);
    CAPTURE(mode);
    const coord_t  line_width = scaled<coord_t>(0.22), tip_radius = scaled<coord_t>(0.4);
    const double   move       = std::tan(40. * M_PI / 180.) * 0.02;
    const double   reach      = 0.235;
    const double   gap        = 0.27;
    const Polygons trunks{ rectangle(0., 0., 10., 1.), rectangle(0., 1. + gap, 10., 2.) };
    const size_t   num_layers = 20, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), base_roofs(num_layers);
    roofs[roof_layer] = { rectangle(0., 0., 10., 3. + gap) };
    if (mode == Base || mode == Along)
        base_roofs[roof_layer] = roofs[roof_layer];
    else if (mode == Split)
        base_roofs[roof_layer] = { rectangle(0., 0., 5., 3. + gap) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = trunks;
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach), {}, {}, base_roofs, { mode == Along ? 0. : 0.5 * M_PI });
    // How much of the gap the bodies widen into by bands printed solid, along its middle or that of either half of
    // it, where loops run along it: most of the way across, as under lines along it.
    const auto widened = [&](const double x, const double length) {
        const Polygons gap_area{ rectangle(x, 1., length, gap) };
        return area(intersection(gap_area, storage.back().solid_polygons)) / area(gap_area);
    };
    const double middle = widened(3., 4.), left = widened(1.5, 2.), right = widened(6.5, 2.);
    CAPTURE(middle, left, right);
    if (mode == Split) {
        CHECK(left < 0.5);
        CHECK(right > 0.5);
    } else if (mode == Base)
        CHECK(middle < 0.5);
    else
        CHECK(middle > 0.5);
}

TEST_CASE("Organic bodies widen under the outline of a contact printed in loops beside a base interface of its layer", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.22 mm wide, tips 0.8 mm across, layers 0.02 mm and a branch angle of 40 degrees. Two contacts 4 mm wide
    // and 10 mm long, printed in loops, lie 0.6 mm apart, with a base interface between them, which prints lines. The
    // outermost loop of the first contact runs half a line in from its edge along the base interface, over the middle
    // of a gap 0.27 mm wide between the trunks under the two contacts, touching neither: the bodies widen into the gap
    // under it all along it, so that it stands on them.
    const coord_t  line_width = scaled<coord_t>(0.22), tip_radius = scaled<coord_t>(0.4);
    const double   move       = std::tan(40. * M_PI / 180.) * 0.02;
    const double   reach      = 0.235;
    const double   loop_x     = 4. - 0.11;
    const Polygons trunks{ rectangle(0., 0., loop_x - 0.135, 10.),
                           rectangle(loop_x + 0.135, 0., 8.6 - loop_x - 0.135, 10.) };
    const size_t   num_layers = 20, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), base_roofs(num_layers);
    roofs[roof_layer]      = { rectangle(0., 0., 8.6, 10.) };
    base_roofs[roof_layer] = { rectangle(4., 0., 0.6, 10.) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = trunks;
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach), {}, {}, base_roofs, { 0.5 * M_PI });
    const Polygons stands_on = offset(storage.back().polygons, scaled<float>(0.11 + 0.005));
    for (double y = 0.5; y < 9.6; y += 0.5) {
        CAPTURE(y);
        CHECK(contains(stands_on, Point::new_scale(loop_x, y)));
    }
}

TEST_CASE("Organic bodies widen under a contact printed in loops narrower than a line over a gap between them", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide, layers 0.12 mm and a branch angle of 40 degrees. A contact printed in loops, 0.4 mm wide and
    // 6 mm long, lies over the middle of a gap 0.5 mm wide between two trunks, within reach of them all over. It is a
    // little narrower than a line, too narrow for a loop of the roof, see organic_roof_loops(), but the fill, taking
    // its outermost loop in by half its spacing, prints a bead along its middle, which touches neither trunk: the
    // bodies widen under it, so that the bead stands on them.
    const coord_t  line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double   move       = std::tan(40. * M_PI / 180.) * 0.12;
    const double   reach      = 0.63;
    const Polygons trunks{ rectangle(-1., -2.25, 8., 2.), rectangle(-1., 0.25, 8., 2.) };
    const size_t   num_layers = 20, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(0., -0.2, 6., 0.4) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.12 * double(i);
        layer.print_z  = layer.bottom_z + 0.12;
        layer.height   = 0.12;
        layer.polygons = trunks;
        bodies[i]      = &layer;
    }
    REQUIRE(diff(roofs[roof_layer], offset(trunks, scaled<float>(reach))).empty());
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach));
    const Polygons stands_on = offset(storage.back().polygons, scaled<float>(0.21 + 0.005));
    for (double x = 0.5; x < 5.6; x += 0.5) {
        CAPTURE(x);
        CHECK(contains(stands_on, Point::new_scale(x, 0.)));
    }
}

TEST_CASE("Organic bodies under a contact printed in loops take the spacing of its loops at the layer height", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide at a layer height of 0.12 mm, which the fill spaces its loops for, 0.394 mm apart. A contact
    // printed in loops over the middle of a gap 0.5 mm wide between two trunks on a first layer 0.12 or 0.28 mm high:
    // 0.38 mm wide, it is too narrow for a loop of that spacing and prints nothing the bodies are to widen under, and
    // 0.4 mm wide it prints one along its middle, which they widen under, however high the first layer is. So it does
    // when it lies in three strips side by side, each too narrow for a loop, which the fill prints as one.
    const double   first      = GENERATE(0.12, 0.28);
    const double   width      = GENERATE(0.38, 0.4);
    const int      strips     = GENERATE(1, 3);
    const coord_t  line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double   move       = std::tan(40. * M_PI / 180.) * 0.12;
    const double   reach      = 0.63;
    CAPTURE(first, width, strips);
    const Polygons trunks{ rectangle(-1., -2.25, 8., 2.), rectangle(-1., 0.25, 8., 2.) };
    std::vector<SupportGeneratorLayer> storage(1);
    std::vector<Polygons> roofs(2), model(2);
    // The strips share their edges point for point.
    const auto edge = [&](int k) { return Point::new_scale(0., width * (double(k) / double(strips) - 0.5)).y(); };
    for (int k = 0; k < strips; ++ k)
        roofs[1].push_back(Polygon({ Point(0, edge(k)), Point(scaled<coord_t>(6.), edge(k)),
            Point(scaled<coord_t>(6.), edge(k + 1)), Point(0, edge(k + 1)) }));
    SupportGeneratorLayer &layer = storage.front();
    layer.bottom_z = 0.;
    layer.print_z  = first;
    layer.height   = first;
    layer.polygons = trunks;
    SupportGeneratorLayersPtr bodies{ &layer, nullptr };
    REQUIRE(diff(roofs[1], offset(trunks, scaled<float>(reach))).empty());
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach), {}, {}, {}, {}, 0, 0, scaled<coord_t>(0.12));
    const Polygons stands_on = offset(layer.polygons, scaled<float>(0.21 + 0.005));
    for (double x = 0.5; x < 5.6; x += 0.5) {
        CAPTURE(x);
        CHECK(contains(stands_on, Point::new_scale(x, 0.)) == (width > 0.394));
    }
}

TEST_CASE("Organic bodies do not widen under a contact printed in loops whose only loop the fill clips off", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide at a layer height of 0.12 mm, which the fill spaces its loops for, 0.394 mm apart. A contact
    // printed in loops over the middle of a gap 0.5 mm wide between two trunks holds one loop: 0.8 by 0.4 mm, narrower
    // than a line, one 0.82 mm long along its middle (0); 0.5 by 0.52 mm, wider than a line, one 0.46 mm round it (1);
    // 0.67 by 0.4 mm, one 0.56 mm long along its middle (2). The bodies widen under it unless the fill clips 0.75 mm
    // off its end, which leaves nothing to print, see organic_roof_loop_clip(): then the wider contact holds no loops
    // of the roof either, see organic_roof_loops(). A sparse roof prints the outline of a part its spiral prints
    // nothing of where that is a line long once clipped by 0.15 of the spacing at its seam, as the loop of the third
    // is.
    const double   clip       = GENERATE(0., 0.75);
    const int      shape      = GENERATE(0, 1, 2);
    const coord_t  line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double   move       = std::tan(40. * M_PI / 180.) * 0.12;
    const double   reach      = 0.63;
    CAPTURE(clip, shape);
    const Polygons trunks{ rectangle(-1., -2.25, 8., 2.), rectangle(-1., 0.25, 8., 2.) };
    std::vector<SupportGeneratorLayer> storage(1);
    std::vector<Polygons> roofs(2), model(2);
    roofs[1] = { shape == 0 ? rectangle(2., -0.2, 0.8, 0.4) :
                 shape == 1 ? rectangle(2.15, -0.26, 0.5, 0.52) : rectangle(2.065, -0.2, 0.67, 0.4) };
    SupportGeneratorLayer &layer = storage.front();
    layer.bottom_z = 0.;
    layer.print_z  = 0.12;
    layer.height   = 0.12;
    layer.polygons = trunks;
    SupportGeneratorLayersPtr bodies{ &layer, nullptr };
    REQUIRE(diff(roofs[1], offset(trunks, scaled<float>(reach))).empty());
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach), {}, {}, {}, {}, 0, 0, scaled<coord_t>(0.12), scaled<coord_t>(clip));
    const bool widens = clip == 0. || shape == 2;
    CHECK(contains(offset(layer.polygons, scaled<float>(0.21 + 0.005)), Point::new_scale(2.4, 0.)) == widens);
}

TEST_CASE("Organic bodies widen under a roof over a part of the roof below that the fill prints nothing of", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide at a layer height of 0.12 mm, which the fill spaces its loops for, 0.394 mm apart, and a
    // spiral clipping 0.75 mm off the end of its last loop, over two trunks 0.5 mm apart. A contact 0.5 by 0.52 mm over
    // the gap between them prints nothing, see "Organic bodies do not widen under a contact printed in loops whose only
    // loop the fill clips off", and the roof 1 by 0.4 mm on it, which prints a loop 1.2 mm long along its middle,
    // stands on nothing there: the bodies under it widen across the gap (1). So it does on the tail of a contact 1.2 by
    // 0.8 mm beside the roof, 0.3 mm wide, narrower than the spacing: the fill prints a loop round the head of the
    // contact but nothing of the tail (2). A contact 1.2 by 0.4 mm, which prints a loop 1.6 mm long, holds the roof on
    // it (0).
    const int      kind       = GENERATE(0, 1, 2);
    const coord_t  line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double   move       = std::tan(40. * M_PI / 180.) * 0.12;
    const double   reach      = 0.63;
    CAPTURE(kind);
    const Polygons trunks{ rectangle(-1., -2.25, 8., 2.), rectangle(-1., 0.25, 8., 2.) };
    std::vector<SupportGeneratorLayer> storage(2);
    std::vector<Polygons> roofs(3), model(3);
    roofs[1] = kind == 0 ? Polygons{ rectangle(1.8, -0.2, 1.2, 0.4) } :
               kind == 1 ? Polygons{ rectangle(2.15, -0.26, 0.5, 0.52) } :
                           union_(Polygons{ rectangle(0.5, -0.4, 1.2, 0.8), rectangle(1.6, -0.15, 1.5, 0.3) });
    roofs[2] = { rectangle(1.9, -0.2, 1., 0.4) };
    for (size_t i = 0; i < storage.size(); ++ i) {
        storage[i].bottom_z = 0.12 * double(i);
        storage[i].print_z  = storage[i].bottom_z + 0.12;
        storage[i].height   = 0.12;
        storage[i].polygons = trunks;
    }
    SupportGeneratorLayersPtr bodies{ &storage[0], &storage[1], nullptr };
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach), {}, {}, {}, {}, 0, 0, scaled<coord_t>(0.12), scaled<coord_t>(0.75));
    CHECK(contains(offset(storage[1].polygons, scaled<float>(0.21 + 0.005)), Point::new_scale(2.4, 0.)) == (kind != 0));
}

TEST_CASE("Organic bodies do not widen under a stack of contacts printed in loops that the fill prints nothing of", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide at a layer height of 0.12 mm, which the fill spaces its loops for, 0.394 mm apart, over two
    // trunks 0.5 mm apart ending at x = 7 mm. Over their gap the two top layers of a roof printed in concentric loops,
    // a strip running on 1.1 mm past the ends of the trunks, farther than reach from them. 0.3 mm wide, narrower than
    // that spacing, it prints nothing, and the bodies widen under neither layer. 0.4 mm wide, it prints a loop along
    // its middle, held point by point as well where it is too narrow for a loop of the roof: the bodies under the
    // lower layer widen toward its end, and the layer above stands on it.
    const bool     printed    = GENERATE(false, true);
    const double   width      = printed ? 0.4 : 0.3;
    const coord_t  line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double   move       = std::tan(40. * M_PI / 180.) * 0.12;
    const double   reach      = 0.63;
    CAPTURE(printed);
    const Polygons trunks{ rectangle(-1., -2.25, 8., 2.), rectangle(-1., 0.25, 8., 2.) };
    const size_t   num_layers = 12, lower = num_layers - 2;
    std::vector<SupportGeneratorLayer> storage(num_layers - 1);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[lower] = roofs[lower + 1] = { rectangle(6.5, -0.5 * width, 1.6, width) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        storage[i].bottom_z = 0.12 * double(i);
        storage[i].print_z  = storage[i].bottom_z + 0.12;
        storage[i].height   = 0.12;
        storage[i].polygons = trunks;
        bodies[i]           = &storage[i];
    }
    REQUIRE_FALSE(diff(roofs[lower], offset(trunks, scaled<float>(reach + 0.005))).empty());
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach));
    CHECK(diff(storage[lower - 1].polygons, trunks).empty() == ! printed);
    CHECK(diff(storage[lower].polygons, trunks).empty());
}

TEST_CASE("Organic bodies widen under a narrow part of a roof printed in loops only where the fill prints a loop through it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide at a layer height of 0.12 mm, which the fill spaces its loops for, 0.394 mm apart, a branch
    // angle of 40 degrees and a reach of 0.45 mm. A tip 0.8 mm across stands under the head of a contact printed in
    // concentric loops, 0.8 mm square, with a tail running on 1.1 mm past the tip. 0.4 mm wide, the tail is too narrow
    // for a loop of the roof, see organic_roof_loops(), but the loop the fill prints round the head runs on along its
    // middle: the tip widens until every point of the tail lies within reach, where the loop alone, which may end in
    // the air half a line past what holds it, would leave the end of the tail 0.56 mm off (1). 0.3 mm wide, narrower
    // than that spacing, the tail prints nothing, and the tip does not widen (0), nor beside a tail 0.4 mm wide on the
    // other side of the head, within reach of the tip, the loop runs into: only a part a loop passes over prints (2).
    const int     kind       = GENERATE(0, 1, 2);
    const bool    printed    = kind == 1;
    const double  tail       = printed ? 0.4 : 0.3;
    const coord_t line_width = scaled<coord_t>(0.42), tip_radius = scaled<coord_t>(0.4);
    const double  move       = std::tan(40. * M_PI / 180.) * 0.12;
    const double  reach      = 0.45;
    CAPTURE(kind);
    const Polygons tip{ make_circle_num_segments(scale_(0.4), 64) };
    const size_t   num_layers = 20, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    Polygons contact{ rectangle(-0.4, -0.4, 0.8, 0.8), rectangle(0.3, -0.5 * tail, 1.2, tail) };
    if (kind == 2)
        contact.push_back(rectangle(-0.8, -0.2, 0.5, 0.4));
    roofs[roof_layer] = union_(contact);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.12 * double(i);
        layer.print_z  = layer.bottom_z + 0.12;
        layer.height   = 0.12;
        layer.polygons = tip;
        bodies[i]      = &layer;
    }
    REQUIRE_FALSE(diff(roofs[roof_layer], offset(tip, scaled<float>(reach + 0.005))).empty());
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach));
    if (printed)
        CHECK(diff(roofs[roof_layer], offset(storage.back().polygons, scaled<float>(reach + 0.005))).empty());
    else
        CHECK(diff(storage.back().polygons, tip).empty());
}

TEST_CASE("Organic bodies under a contact printed in loops take its loops from the width of the interface lines", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Support lines 0.42 mm wide at a layer height of 0.12 mm and a spiral clipping 0.45 mm off the end of its last
    // loop, over a contact printed in loops over the middle of a gap 0.5 mm wide between two trunks. With interface
    // lines 0.3 mm wide the fill spaces its loops 0.274 mm apart: a contact 0.518 by 0.3 mm, narrower than a support
    // line, holds a loop 0.54 mm long along its middle, which the clip leaves 0.09 mm of, more than a quarter of an
    // interface line, the narrower, which the paths keep, see organic_remove_dots(): the bodies widen under it (0).
    // Spaced for the support lines, 0.394 mm apart, it would hold no loop, and with a quarter of a support line the dot
    // would be left out. With interface lines 0.5 mm wide, 0.474 mm apart, in concentric loops, which clip nothing, a
    // contact 0.46 by 0.52 mm, wider than a support line, is too narrow for a loop of the fill and prints nothing: they
    // do not widen under it (1). Spaced for the support lines, it would print a loop 0.38 mm round.
    const int      kind       = GENERATE(0, 1);
    const coord_t  line_width = scaled<coord_t>(0.42), roof_width = scaled<coord_t>(kind == 0 ? 0.3 : 0.5);
    const double   clip       = kind == 0 ? 0.45 : 0.;
    const coord_t  tip_radius = scaled<coord_t>(0.4);
    const double   move       = std::tan(40. * M_PI / 180.) * 0.12;
    const double   reach      = 0.63;
    CAPTURE(kind);
    const Polygons trunks{ rectangle(-1., -2.25, 8., 2.), rectangle(-1., 0.25, 8., 2.) };
    std::vector<SupportGeneratorLayer> storage(1);
    std::vector<Polygons> roofs(2), model(2);
    roofs[1] = { kind == 0 ? rectangle(2., -0.15, 0.5184, 0.3) : rectangle(2.03, -0.26, 0.46, 0.52) };
    SupportGeneratorLayer &layer = storage.front();
    layer.bottom_z = 0.;
    layer.print_z  = 0.12;
    layer.height   = 0.12;
    layer.polygons = trunks;
    SupportGeneratorLayersPtr bodies{ &layer, nullptr };
    REQUIRE(diff(roofs[1], offset(trunks, scaled<float>(reach))).empty());
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach), {}, {}, {}, {}, 0, 0, scaled<coord_t>(0.12), scaled<coord_t>(clip), roof_width);
    CHECK(contains(offset(layer.polygons, scaled<float>(0.21 + 0.005)), Point::new_scale(2.26, 0.)) == (kind == 0));
}

TEST_CASE("Organic bodies leaning under a roof widen beyond the layer below by no more than a wall overhangs it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.82 mm wide, tips 1.5 mm across and a branch angle of 40 degrees: at layers 0.4 mm a move of 0.34 mm a
    // layer, and a wall overhangs the one below it by half a line, 0.41 mm, at most; at layers 0.6 mm by the move, 0.5
    // mm, as it is set to. Three tips 6 mm apart, leaning going up by the move a layer, under a strip of roof whose
    // middle between them lies farther than reach from them, with lines along the strip or none known.
    const double  height     = GENERATE(0.4, 0.6);
    const bool    lines      = GENERATE(false, true);
    CAPTURE(height, lines);
    const double  line_width = 0.82, reach = 1.64;
    const double  move       = std::tan(40. * M_PI / 180.) * height;
    const double  overhang   = std::max(0.5 * line_width, move);
    const size_t  num_layers = 13, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), original(roof_layer);
    roofs[roof_layer] = { rectangle(- 1. + move * double(roof_layer), -0.75, 14., 1.5) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        for (const double x : { 0., 6., 12. })
            original[i].push_back(disc(x + move * double(i), 0.75));
        layer.polygons = original[i];
        bodies[i]      = &layer;
    }
    const std::vector<double> roof_angles = lines ? std::vector<double>{ 0. } : std::vector<double>{};
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(0.75), scaled<coord_t>(move), scaled<coord_t>(reach), roof_angles);
    // The bodies widen under the roof, with no lines known until none of its loops hangs, which brings every point of
    // it within reach of them here: the side they lean to gains less a layer, and they widen by a step more,
    CHECK_FALSE(diff(storage.back().polygons, original.back()).empty());
    if (! lines)
        CHECK(diff(roofs[roof_layer], offset(storage.back().polygons, scaled<float>(reach + 0.005))).empty());
    // what they add on a layer lying within that overhang of the layer below, where the walls they print stand: the
    // side the tips lean to moves by the lean already, and the move more would take a wall there farther over nothing.
    for (size_t i = 1; i < storage.size(); ++ i) {
        CAPTURE(i);
        const Polygons added = diff(storage[i].polygons, original[i]);
        CHECK(diff(added, offset(storage[i - 1].polygons, scaled<float>(overhang + 0.01))).empty());
    }
}

TEST_CASE("Organic bodies leaning under a roof take no step more that leaves as much of it hanging", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.82 mm wide, layers 0.6 mm and a branch angle of 40 degrees: a move of 0.5 mm a layer, more than half a
    // line, so that a step is half a line and a wall overhangs the one below it by the move. A tip 1.5 mm across leans
    // going up by the move a layer toward a strip of roof beyond it, which two steps would hold. The side the tip leans
    // to gains nothing a layer, and no step more holds more of the roof. The strip prints lines along it, sampled a
    // quarter of a line apart, each touching what lies within half a line less half that pitch of it, and a line ending
    // in the air hangs no farther than half a line beyond that.
    const double line_width = 0.82, reach = 1.64, step = 0.41;
    const double touch      = 0.5 * (line_width - 0.25 * line_width);
    const double hold       = touch + std::min(0.5 * line_width, reach - touch);
    const double move       = std::tan(40. * M_PI / 180.) * 0.6;
    const size_t num_layers = 8, roof_layer = num_layers - 1;
    const double top        = move * double(roof_layer - 1);
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), original(roof_layer);
    roofs[roof_layer] = { rectangle(top, -0.4, 0.75 + 2. * step + hold - 0.1, 0.8) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.6 * double(i);
        layer.print_z  = layer.bottom_z + 0.6;
        layer.height   = 0.6;
        original[i]    = { disc(move * double(i), 0.75) };
        layer.polygons = original[i];
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(0.75), scaled<coord_t>(move), scaled<coord_t>(reach), { 0. });
    // The tip flares over the two layers the steps take, no lower.
    CHECK_FALSE(diff(storage[roof_layer - 1].polygons, original[roof_layer - 1]).empty());
    CHECK(diff(storage[roof_layer - 3].polygons, original[roof_layer - 3]).empty());
}

TEST_CASE("Organic bodies widen under a roof line ending in the air more than half a line past them", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, layers 0.2 mm, a branch angle of 40 degrees and a reach of 0.71 mm, as between lines 1 mm
    // apart in the base. A tip 1.5 mm across stands straight under a strip of roof 0.2 mm wide whose one line, along X,
    // runs off it. The line touches what lies within half a line less half a quarter of a line of it, and goes on past
    // that by free into the air: more than half a line hangs, as its end would start or end a bead in the air, and the
    // tip widens under it; less does not.
    const double line_width = 0.42, reach = 0.71, radius = 0.75, layer_height = 0.2;
    const double touch = 0.375 * line_width, move = std::tan(40. * PI / 180.) * layer_height;
    const double free  = GENERATE(0.17, 0.26);
    CAPTURE(free);
    const Polygon disc = make_circle_num_segments(scale_(radius), 64);
    const size_t  num_layers = 6, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { Polygon({ Point::new_scale(-0.5, -0.1), Point::new_scale(radius + touch + free, -0.1),
                                    Point::new_scale(radius + touch + free, 0.1), Point::new_scale(-0.5, 0.1) }) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { disc };
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(radius), scaled<coord_t>(move), scaled<coord_t>(reach), { 0. });
    CHECK(diff(storage.back().polygons, Polygons{ disc }).empty() == (free < 0.5 * line_width));
}

TEST_CASE("Organic bodies widen under a long roof where one line of it ends in the air and only then", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.4 mm wide, layers 0.2 mm, a branch angle of 40 degrees and a reach of 0.35 mm. A wall 2 mm thick and 40
    // mm long under a roof as large, whose lines run along X, 0.1 mm apart as they are looked at. In the middle of a
    // part of the roof, which is looked at in parts of a centimetre, or on the border between two of them, at 10, 20 or
    // 30 mm, a tab 0.1 mm wide takes one line 0.6 mm past the wall. A line touches what lies within 0.15 mm of it, and
    // hangs where it goes on by more than half a line past that.
    const double line_width = 0.4, reach = 0.35, layer_height = 0.2, length = 40., thick = 2.;
    const double move    = std::tan(40. * PI / 180.) * layer_height;
    const bool   has_tab = GENERATE(false, true);
    const double at      = has_tab ? GENERATE(5., 10., 20., 30.) : 5.;
    CAPTURE(has_tab, at);
    const Polygons wall{ Polygon({ Point(0, 0), Point::new_scale(thick, 0.), Point::new_scale(thick, length),
                                   Point::new_scale(0., length) }) };
    const Polygon  with_tab({ Point(0, 0), Point::new_scale(thick, 0.), Point::new_scale(thick, at - 0.05),
                              Point::new_scale(thick + 0.6, at - 0.05), Point::new_scale(thick + 0.6, at + 0.05),
                              Point::new_scale(thick, at + 0.05), Point::new_scale(thick, length),
                              Point::new_scale(0., length) });
    const size_t   num_layers = 6, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = has_tab ? Polygons{ with_tab } : wall;
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = wall;
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(line_width), scaled<coord_t>(move), scaled<coord_t>(reach), { 0. });
    const Polygons &top = storage.back().polygons;
    CHECK(contains(top, Point::new_scale(thick + 0.05, at)) == has_tab);
    CHECK(diff(top, wall).empty() != has_tab);
}

TEST_CASE("Organic bodies widen under a roof line along a gap whose far side lies away from the roof", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, layers 0.12 mm, a branch angle of 40 degrees and a reach of 0.63 mm: a gap narrower than
    // 0.945 mm holds no line running along it. Two bodies 0.85 mm apart, and a roof over the edge of the first and
    // 0.15 mm of the gap, 0.7 mm short of the second: its line runs along the gap, though it lies near the first body.
    // What holds a roof is looked at 3.675 mm around it. Another roof, all over a body of its own, sees from there the
    // edge of the first body all along the first roof, but not the second body, and so no gap: what it takes for held
    // near that edge counts for itself only.
    const double line_width = 0.42, reach = 0.63, layer_height = 0.12;
    const double move = std::tan(40. * PI / 180.) * layer_height;
    const auto rectangle = [](double min_x, double min_y, double max_x, double max_y) {
        return Polygon({ Point::new_scale(min_x, min_y), Point::new_scale(max_x, min_y), Point::new_scale(max_x, max_y),
                         Point::new_scale(min_x, max_y) });
    };
    const bool with_another = GENERATE(false, true);
    CAPTURE(with_another);
    Polygons     trunks{ rectangle(-1., -2.1, 7., -0.1), rectangle(-1., 0.75, 7., 2.75) };
    const size_t num_layers = 9, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(0., -0.2, 6., 0.05) };
    if (with_another) {
        const Polygon another = rectangle(3.5, -5., 23.5, -3.175);
        trunks.push_back(another);
        roofs[roof_layer].push_back(another);
    }
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = trunks;
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(line_width), scaled<coord_t>(move), scaled<coord_t>(reach), { 0. });
    for (const double x : { 1., 3., 5. }) {
        CAPTURE(x);
        CHECK(contains(storage.back().polygons, Point::new_scale(x, 0.)));
    }
}

TEST_CASE("Hollow Organic bodies end at a sparse roof of their layer where nothing stands on what reaches past it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    const auto square = [](double half) {
        return Polygon({ Point::new_scale(-half, -half), Point::new_scale(half, -half), Point::new_scale(half, half),
                         Point::new_scale(-half, half) });
    };
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    // Two layers over the bed with a roof 5 mm wide on the lower one, lines 0.5 mm wide, and a body reaching past it.
    const double line_width = .5;
    const bool   own_filament = GENERATE(false, true);
    CAPTURE(own_filament);
    std::vector<SupportGeneratorLayer> storage(3);
    std::vector<Polygons> roofs(3), in_contacts(3);
    SupportGeneratorLayersPtr bodies;
    for (size_t i = 0; i < storage.size(); ++ i) {
        storage[i].bottom_z = .2 * double(i);
        storage[i].print_z  = storage[i].bottom_z + .2;
        storage[i].height   = .2;
        storage[i].polygons = { square(2.8) };
        bodies.push_back(&storage[i]);
    }
    roofs[1] = { square(2.5) };
    const auto end_bodies = [&]() {
        organic_end_bodies_at_sparse_roofs(bodies, roofs, in_contacts, scaled<coord_t>(line_width), own_filament);
        return storage[1].polygons;
    };
    const Polygons ended{ square(2.5) };

    SECTION("Under a roof a little wider the body ends at its roof") {
        roofs[2] = { square(2.75) };
        storage[1].solid_polygons = storage[1].polygons;
        const Polygons body = end_bodies();
        CHECK(mm2(diff(body, ended)) < .05);
        CHECK(mm2(diff(ended, body)) < .05);
        CHECK(mm2(diff(storage[1].solid_polygons, body)) < .01);
    }
    SECTION("Under nothing the body ends at its roof") {
        bodies.back() = nullptr;
        CHECK(mm2(diff(end_bodies(), ended)) < .05);
    }
    SECTION("Where the body prints in the place of a contact, under the model, it stays, and the body under it") {
        // An arm of the contact on the upper layer, past the roof and narrower than a line, and a sliver of it on the
        // other side, which holds nothing.
        const auto strip = [](double left, double right, double half) {
            return Polygon({ Point::new_scale(left, -half), Point::new_scale(right, -half),
                             Point::new_scale(right, half), Point::new_scale(left, half) });
        };
        const Polygons arm{ strip(2.5, 2.8, .1) };
        roofs[2]       = { square(2.5) };
        in_contacts[2] = { arm.front(), strip(-2.8, -2.5, .02) };
        const Polygons below = end_bodies();
        for (const Polygons &body : { storage[2].polygons, below }) {
            CHECK(mm2(diff(arm, body)) < .001);
            // Within a line of the arm, two on the layer below, on one side of the roof.
            CHECK(mm2(diff(body, ended)) < .7);
            CHECK(mm2(intersection(body, Polygons{ strip(-2.8, -2.51, 1.) })) < .01);
        }
    }
    SECTION("Under a body going on past the roof the body stays") {
        CHECK(mm2(diff(Polygons{ square(2.8) }, end_bodies())) < .01);
    }
    SECTION("Under a roof reaching out on one side the body stays there") {
        roofs[2] = { Polygon({ Point::new_scale(-2.5, -1.), Point::new_scale(3., -1.), Point::new_scale(3., 1.),
                               Point::new_scale(-2.5, 1.) }) };
        storage[2].polygons = roofs[2];
        const Polygons body = end_bodies();
        const Polygon  right({ Point::new_scale(2.5, -1.), Point::new_scale(3., -1.), Point::new_scale(3., 1.),
                               Point::new_scale(2.5, 1.) });
        CHECK(mm2(intersection(body, Polygons{ right })) > .55);
        // Within a line of what the roof reaches out by.
        CHECK(mm2(diff(body, Polygons{ square(2.5), right })) < .4);
    }
    SECTION("Under a body on the roof alone the body stays only where the roof holds none of it") {
        storage[2].polygons = { square(2.5) };
        const double beside = mm2(diff(end_bodies(), ended));
        CHECK((own_filament ? beside > 6.2 : beside < .05));
    }
    SECTION("A body apart from the roof stays") {
        Polygon apart = square(.2);
        apart.translate(Point::new_scale(5., 0.));
        storage[1].polygons = { square(2.8), apart };
        bodies.back() = nullptr;
        CHECK(mm2(diff(end_bodies(), Polygons{ square(2.5), apart })) < .05);
        CHECK(mm2(diff(Polygons{ apart }, end_bodies())) < .01);
    }
    SECTION("Between two roofs the body stays only where a roof runs across above") {
        const auto strip = [](double left, double right, double half) {
            return Polygon({ Point::new_scale(left, -half), Point::new_scale(right, -half),
                             Point::new_scale(right, half), Point::new_scale(left, half) });
        };
        roofs[1] = { strip(-2.5, -.6, 2.5), strip(.6, 2.5, 2.5) };
        storage[1].polygons = { square(2.5) };
        roofs[2] = roofs[1];
        const bool across = GENERATE(false, true);
        CAPTURE(across);
        if (across)
            roofs[2].push_back(strip(-.6, .6, .5));
        storage[2].polygons = roofs[2];
        const Polygons between = intersection(end_bodies(), Polygons{ strip(-.6, .6, 2.5) });
        CHECK(mm2(between) < (across ? 3. : .05));
        CHECK(mm2(diff(Polygons{ strip(-.6, .6, across ? .5 : 0.) }, between)) < .01);
    }
    SECTION("The first layer on the bed stays") {
        roofs = { { square(2.5) }, { square(2.5) }, {} };
        storage[1].polygons = roofs[1];
        end_bodies();
        CHECK(mm2(diff(Polygons{ square(2.8) }, storage[0].polygons)) < .01);
    }
}

TEST_CASE("The interface on the bed takes over what it leaves of a base interface narrower than a line", "[TreeSupport][Interface][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    const auto box = [](double left, double right) {
        return Polygon({ Point::new_scale(left, 0.), Point::new_scale(right, 0.), Point::new_scale(right, 4.),
                         Point::new_scale(left, 4.) });
    };
    const auto mm2 = [](const Polygons &polygons) { return unscaled<double>(unscaled<double>(area(polygons))); };
    const auto same = [&mm2](const Polygons &a, const Polygons &b) { return mm2(diff(a, b)) + mm2(diff(b, a)) < .02; };
    // Lines 0.5 mm wide. A base interface from 0 to 4 mm lies under an interface and a contact.
    const coord_t line_width = scaled<coord_t>(.5);
    SupportGeneratorLayer base, interface, contact;
    base.polygons = { box(0., 4.) };

    SECTION("A rest wider than a line stays a base interface") {
        interface.polygons = { box(1., 5.) };
        organic_cut_base_interface_on_bed(base, &interface, nullptr, line_width);
        CHECK(same(base.polygons, { box(0., 1.) }));
        CHECK(same(interface.polygons, { box(1., 5.) }));
    }
    SECTION("A narrower rest beside the interface prints with it") {
        interface.polygons = { box(.3, 5.) };
        organic_cut_base_interface_on_bed(base, &interface, nullptr, line_width);
        CHECK(base.polygons.empty());
        CHECK(same(interface.polygons, { box(0., 5.) }));
    }
    SECTION("A narrower rest beside the contact alone stays") {
        interface.polygons = { box(-2., 2.) };
        contact.polygons   = { box(2., 3.7) };
        organic_cut_base_interface_on_bed(base, &interface, &contact, line_width);
        CHECK(same(base.polygons, { box(3.7, 4.) }));
        CHECK(same(interface.polygons, { box(-2., 2.) }));
    }
    SECTION("Without an interface the contact alone cuts") {
        contact.polygons = { box(.3, 4.) };
        organic_cut_base_interface_on_bed(base, nullptr, &contact, line_width);
        CHECK(same(base.polygons, { box(0., .3) }));
    }
}

TEST_CASE("Organic bodies widen under a loop of a roof bending away over nothing by more than a line between what holds it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide, layers 0.2 mm, a branch angle of 40 degrees and a reach of 1 mm: a stretch of a loop held at
    // both ends hangs past a bridge of 1.685 mm. A body 2 mm square stands straight under a roof printed in loops, as
    // large, with a tab 0.5 mm wide standing out of it: the outer loop runs out along the tab and back 0.08 mm apart,
    // by out past what it touches, held at both ends. Shorter than a bridge, it hangs where it bends away from the line
    // between its ends by more than a line, and the body widens under it; less does not.
    const double line_width = 0.42, reach = 1., layer_height = 0.2;
    const double touch = 0.375 * line_width, move = std::tan(40. * PI / 180.) * layer_height;
    const double out   = GENERATE(0.33, 0.46);
    CAPTURE(out);
    const Polygon body = rectangle(-1., -1., 2., 2.);
    const size_t  num_layers = 6, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = union_(Polygons{ body, rectangle(-0.25, 0., 0.5, 1. + touch + out + 0.5 * line_width) });
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { body };
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(0.4), scaled<coord_t>(move), scaled<coord_t>(reach));
    CHECK(diff(storage.back().polygons, Polygons{ body }).empty() == (out < line_width));
}

TEST_CASE("Organic bodies widening under a roof neither widen around nor stand on a sliver no bead prints", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees, a move of 0.168 mm a layer. A tip 1.5 mm
    // across, on a trunk 0.8 mm across up to two layers below the roof, stands under a strip of roof whose line runs
    // off it 0.6 mm into the air, and it widens under it by three steps, each layer within half a line of what is
    // printed below it. On the layer under the top one only lies a piece of a body that touches nothing printed below
    // it. A sliver 0.02 mm wide, as a cut leaves along another, prints nothing, see organic_body_middles(): the layer
    // widens near it only as far as what is printed below reaches, and the layer above does not stand on it, whether
    // it lies 0.25 mm off the tip across the strip (0) or along the strip from within that reach out to 0.55 mm off
    // the tip (1). A strip 0.3 mm wide, at least half a line, prints a bead along its middle in a hollow base: standing
    // on nothing, it widens as it is (2); standing on a sliver of the layer below only, which prints nothing, it does
    // not (3). A filled base, whose fill keeps half a line in from its outline, prints nothing of the strip either.
    const double line_width = 0.42, reach = 0.71, radius = 0.75, layer_height = 0.2;
    const double touch = 0.375 * line_width, move = std::tan(40. * PI / 180.) * layer_height;
    const int    kind   = GENERATE(0, 1, 2, 3);
    const bool   hollow = GENERATE(true, false);
    CAPTURE(kind, hollow);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const bool    prints = kind >= 2 && hollow;
    const Polygon piece  = kind == 0 ? rectangle(1., -0.2, 1.02, 0.2) : kind == 1 ? rectangle(0.76, -0.01, 1.3, 0.01) :
                                                                                    rectangle(1., -0.2, 1.3, 0.2);
    const Polygon disc   = make_circle_num_segments(scale_(radius), 64);
    const Polygon trunk  = make_circle_num_segments(scale_(0.4), 64);
    const size_t  num_layers = 6, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(-0.5, -0.1, radius + touch + 0.6, 0.1) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { i + 2 < roof_layer ? trunk : disc };
        bodies[i]      = &layer;
    }
    const size_t  with_piece = roof_layer - 2;
    const Polygon under      = rectangle(1., -0.2, 1.02, 0.2);
    storage[with_piece].polygons.push_back(piece);
    if (kind == 3)
        storage[with_piece - 1].polygons.push_back(under);
    const Polygons before = storage[with_piece].polygons;
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(radius), scaled<coord_t>(move), scaled<coord_t>(reach), { 0. }, {}, {}, {}, 0, 0, 0, 0, 0,
        hollow);
    REQUIRE_FALSE(diff(storage.back().polygons, Polygons{ disc }).empty());
    // What a layer gains lies within half a line, more than the move, of what is printed below it.
    const float    beyond  = scaled<float>(0.5 * line_width + 0.01);
    const Polygons gained  = diff(storage[with_piece].polygons, before);
    const Polygons printed = diff(storage[with_piece].polygons, prints ? Polygons() : Polygons{ piece });
    const Polygons printed_below = diff(storage[with_piece - 1].polygons, Polygons{ under });
    CHECK(diff(gained, offset(printed_below, beyond)).empty() == (kind != 2 || ! hollow));
    CHECK(diff(diff(storage.back().polygons, Polygons{ disc }), offset(printed, beyond)).empty());
}

TEST_CASE("Organic bodies widening under a roof do not stand on a sliver the model leaves of the flare below", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees, a move of 0.168 mm a layer. A tip 1.5 mm
    // across stands straight under a strip of roof whose line runs off it 0.6 mm into the air, and it widens under it
    // by three steps, two of them, to 1.086 mm from its middle, on the layer under the top one. Two ribs of the model
    // on that layer, the first from 0.8 mm on, leave a channel 0.04 mm wide from 1.05 mm on, with a sliver of a body in
    // it. The flare fills the channel around the sliver, but no bead prints there: the top layer reaches half a line
    // past the first rib, to 1.01 mm, and not half a line past the channel.
    const double line_width = 0.42, reach = 0.71, radius = 0.75, layer_height = 0.2;
    const double touch = 0.375 * line_width, move = std::tan(40. * PI / 180.) * layer_height;
    const auto   rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const size_t  num_layers = 6, roof_layer = num_layers - 1, ribbed = roof_layer - 2;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(-0.5, -0.1, radius + touch + 0.6, 0.1) };
    model[ribbed]     = { rectangle(0.8, -3., 1.05, 3.), rectangle(1.09, -3., 3., 3.) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { make_circle_num_segments(scale_(radius), 64) };
        bodies[i]      = &layer;
    }
    storage[ribbed].polygons.push_back(rectangle(1.06, -0.2, 1.08, 0.2));
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(radius), scaled<coord_t>(move), scaled<coord_t>(reach), { 0. });
    REQUIRE(contains(storage[ribbed].polygons, Point::new_scale(1.055, 0.)));
    CHECK(contains(storage.back().polygons, Point::new_scale(1., 0.)));
    CHECK_FALSE(contains(storage.back().polygons, Point::new_scale(1.1, 0.)));
}

TEST_CASE("Organic bodies widen for what of a roof runs past the model or the raft only", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees, a move of 0.168 mm a layer. A tip 1.5 mm
    // across stands straight under a strip of roof whose line runs off it 0.6 mm into the air, and widens under it by
    // three steps, to 1.254 mm from its middle (0). With the model or the raft under the strip from 0.85 mm on, the
    // strip hangs nowhere, and the tip stays as it is (1), but it widens under what of the strip runs off it on the
    // other side as well (2), and where the strip runs past the model, which ends at 1 mm (3).
    const double line_width = 0.42, reach = 0.71, radius = 0.75, layer_height = 0.2;
    const double touch = 0.375 * line_width, move = std::tan(40. * PI / 180.) * layer_height;
    const double out   = radius + touch + 0.6;
    const int    kind  = GENERATE(0, 1, 2, 3);
    CAPTURE(kind);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const Polygons disc{ make_circle_num_segments(scale_(radius), 64) };
    const size_t   num_layers = 6, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(kind == 2 ? - out : -0.5, -0.1, out, 0.1) };
    std::function<Polygons(size_t, const BoundingBox &)> model_under;
    if (kind > 0)
        model_under = [&](const size_t layer_idx, const BoundingBox &) {
            return layer_idx + 1 == roof_layer ? Polygons{ rectangle(0.85, -0.1, kind == 3 ? 1. : out, 0.1) } :
                                                 Polygons();
        };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = disc;
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, model_under, true, scaled<coord_t>(line_width),
        scaled<coord_t>(radius), scaled<coord_t>(move), scaled<coord_t>(reach), { 0. });
    const Polygons &top = storage.back().polygons;
    CHECK(diff(top, disc).empty() == (kind == 1));
    CHECK(contains(top, Point::new_scale(1.15, 0.)) == (kind != 1));
    CHECK(contains(top, Point::new_scale(-1.1, 0.)) == (kind == 2));
}

TEST_CASE("Organic bodies widening under a roof stand on a foot the first layer grows to print", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees. A tip 1.5 mm across, four layers high, stands
    // on the first layer on a foot 0.18 mm wide only, narrower than half a line, under a strip of roof whose line runs
    // off it 0.6 mm into the air, and widens under it down to the layer on the foot. The first layer grows on the bed
    // by its expansion and prints in lines of its own: grown to a line of it the foot prints, and that layer widens
    // within half a line of it; not grown, or grown less than that line, the foot prints nothing and that layer does
    // not widen. A foot in a channel of the model 0.3 mm wide cannot grow past it (1); two feet 0.24 mm wide 0.1 mm
    // apart grow into one flange (2).
    const double line_width = 0.42, reach = 0.71, radius = 0.75, layer_height = 0.2;
    const double touch = 0.375 * line_width, move = std::tan(40. * PI / 180.) * layer_height;
    // The feet, the expansion, the first layer line width, and whether the feet grow to a line of it.
    const auto [kind, expansion, first_width, prints] = GENERATE(table<int, double, double, bool>({
        { 0, 0., 0.42, false }, { 0, 0.2, 0.42, true }, { 0, 0.08, 0.5, false }, { 0, 0.08, 0.3, true },
        { 1, 0.2, 0.42, false }, { 2, 0.08, 0.5, true } }));
    CAPTURE(kind, expansion, first_width);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const Polygon disc = make_circle_num_segments(scale_(radius), 64);
    const size_t  num_layers = 5, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(-0.5, -0.1, radius + touch + 0.6, 0.1) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        if (i > 0)
            layer.polygons = { disc };
        else if (kind == 2)
            layer.polygons = { rectangle(0.4, -0.4, 0.64, 0.4), rectangle(0.74, -0.4, 0.98, 0.4) };
        else
            layer.polygons = { rectangle(0.5, -0.4, 0.68, 0.4) };
        bodies[i]      = &layer;
    }
    if (kind == 1)
        model[0] = { rectangle(0.2, -0.6, 0.44, 0.6), rectangle(0.74, -0.6, 1., 0.6) };
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(radius), scaled<coord_t>(move), scaled<coord_t>(reach), { 0. }, {}, {}, {},
        scaled<coord_t>(expansion), scaled<coord_t>(first_width));
    REQUIRE_FALSE(diff(storage.back().polygons, Polygons{ disc }).empty());
    CHECK(diff(storage[1].polygons, Polygons{ disc }).empty() == ! prints);
}

TEST_CASE("Organic bodies widening under a roof widen down to the first layer", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees, a step of 0.17 mm a layer. A tip 1.5 mm
    // across and three layers high stands on the bed under a strip of roof whose line runs 1.1 mm past what holds it:
    // it widens by a step less a layer going down, the first layer too. That layer grows on the bed by its expansion
    // or not.
    const double expansion = GENERATE(0., 0.2);
    CAPTURE(expansion);
    const double line_width = 0.42, reach = 0.71, radius = 0.75, layer_height = 0.2;
    const double touch = 0.375 * line_width, move = std::tan(40. * PI / 180.) * layer_height;
    const Polygon disc = make_circle_num_segments(scale_(radius), 64);
    const size_t  num_layers = 4, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    const double roof_end = radius + touch + 1.1;
    roofs[roof_layer] = { Polygon({ Point::new_scale(-0.5, -0.1), Point::new_scale(roof_end, -0.1),
        Point::new_scale(roof_end, 0.1), Point::new_scale(-0.5, 0.1) }) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { disc };
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width),
        scaled<coord_t>(radius), scaled<coord_t>(move), scaled<coord_t>(reach), { 0. }, {}, {}, {},
        scaled<coord_t>(expansion), scaled<coord_t>(line_width));
    std::vector<double> widened;
    for (const SupportGeneratorLayer &layer : storage)
        widened.push_back(unscaled<double>(get_extents(layer.polygons).max.x()) - radius);
    CAPTURE(widened, move);
    CHECK(widened[0] > 0.9 * move);
    for (size_t i = 1; i < widened.size(); ++ i)
        CHECK_THAT(widened[i] - widened[i - 1], Catch::Matchers::WithinAbs(move, 0.02));
}

TEST_CASE("Organic bodies leaning under a roof go on past a step that holds no more of it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.82 mm wide, layers 0.4 mm and a move of 0.5 mm a layer, more than half a line: a step is half a line, and
    // a wall overhangs the one below it by the move. A tip 1.5 mm across stands straight, then leans by the move over
    // its two top layers toward a strip of roof beyond it, which a step brings within reach. The side it leans to gains
    // nothing on those layers: a step more, down to the first of them, holds no more of the roof, and one more, down to
    // where the tip stands straight, carries a step up. The strip prints lines along it.
    const double line_width = 0.82, reach = 1.64, step = 0.41, move = 0.5034;
    const size_t num_layers = 9, roof_layer = num_layers - 1, straight = roof_layer - 3;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    const double top = 2. * move;
    roofs[roof_layer] = { rectangle(top, -0.4, 0.75 + step + reach - 0.1, 0.8) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.4 * double(i);
        layer.print_z  = layer.bottom_z + 0.4;
        layer.height   = 0.4;
        layer.polygons = { disc(move * double(i > straight ? i - straight : 0), 0.75) };
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width), scaled<coord_t>(0.75),
        scaled<coord_t>(move), scaled<coord_t>(reach), { 0. });
    CHECK(diff(roofs[roof_layer], offset(storage.back().polygons, scaled<float>(reach + 0.005))).empty());
}

TEST_CASE("Organic bodies widening under a roof go on past a step that leaves a piece of the flare apart over a rib of the model", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees, a step of 0.17 mm. A tip 1.5 mm across, two
    // layers tall, stands under a roof printing lines across it, which run 0.75 mm past it over a gap 0.5 mm wide in
    // the roof of the layer below, which holds the rest. A rib of the model 0.1 mm wide and 2.48 mm long stands 0.05 mm
    // off the lower layer of the tip, across the lines. The flare holds the ends of the lines from the fourth step on,
    // as it is; but the rib cuts its part beyond off the lower layer, which the upper one stands on. The fifth step
    // leaves that part apart as well, holding no more of the roof, and the sixth reaches round the ends of the rib.
    const double line_width = 0.42, reach = 0.63;
    const double move       = std::tan(40. * M_PI / 180.) * 0.2;
    const size_t roof_layer = 3, below = roof_layer - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(roof_layer + 1), model(roof_layer + 1);
    roofs[roof_layer] = { rect(-0.6, -1.6, 1.5, 1.6) };
    roofs[below]      = { rect(-0.6, 0.25, 1.5, 1.6), rect(-0.6, -1.6, 1.5, -0.25) };
    model[below - 1]  = { rect(0.8, -1.24, 0.9, 1.24) };
    SupportGeneratorLayersPtr bodies(roof_layer + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.2 * double(i);
        layer.print_z  = layer.bottom_z + 0.2;
        layer.height   = 0.2;
        if (i + 1 >= below) {
            layer.polygons = { make_circle_num_segments(scale_(0.75), 64) };
            bodies[i]      = &layer;
        }
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width), scaled<coord_t>(0.75),
        scaled<coord_t>(move), scaled<coord_t>(reach), { 0. });
    // Both layers of the tip reach past the rib, the lower one round it.
    CHECK(contains(storage[below].polygons, Point::new_scale(1.3, 0.)));
    CHECK(contains(storage[below - 1].polygons, Point::new_scale(1.1, 0.)));
    CHECK(! contains(storage[below - 1].polygons, Point::new_scale(0.85, 0.)));
}

TEST_CASE("Organic bodies over a support blocker widen under a roof as standing on nothing", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees, a move of 0.17 mm a layer. A tip 1.5 mm
    // across three layers tall under a strip of roof reaching 3 mm to either side stands over a support blocker 0.6 mm
    // across, which the collision of the layer below holds but which is no material to stand on; a trunk far away
    // stands on every layer. The support may rest on the model, of which there is none under the tip.
    const double  line_width = 0.42, reach = 0.63;
    const double  move       = std::tan(40. * M_PI / 180.) * 0.2;
    const size_t  num_layers = 11, roof_layer = num_layers - 1, first_tip = roof_layer - 3;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer]    = { rectangle(-3., -0.75, 6., 1.5) };
    model[first_tip - 1] = { rectangle(-0.3, -0.3, 0.6, 0.6) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.2 * double(i);
        layer.print_z  = layer.bottom_z + 0.2;
        layer.height   = 0.2;
        layer.polygons = { disc(20., 2.) };
        if (i >= first_tip)
            layer.polygons.push_back(disc(0., 0.75));
        bodies[i] = &layer;
    }
    const std::function<Polygons(size_t, const BoundingBox &)> model_under = [](size_t, const BoundingBox &) {
        return Polygons();
    };
    organic_widen_bodies_under_roofs(bodies, roofs, model, model_under, true, scaled<coord_t>(line_width),
        scaled<coord_t>(0.75), scaled<coord_t>(move), scaled<coord_t>(reach));
    // The tip flares from its lowest layer on, five steps there and seven at the top, all around.
    for (const double side : { -1., 1. }) {
        CAPTURE(side);
        CHECK(contains(storage[first_tip].polygons, Point::new_scale(side * (0.75 + 4.5 * move), 0.)));
        CHECK(contains(storage.back().polygons, Point::new_scale(side * (0.75 + 6.5 * move), 0.)));
    }
}

TEST_CASE("Organic bodies widen under a roof over the model below only where the support may rest on it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees, a move of 0.17 mm a layer. A tip 1.5 mm
    // across three layers tall under a strip of roof reaching 3 mm to either side, farther than the flare of seven
    // steps of the move, 1.18 mm, and reach. It stands with its left half on a branch 0.8 mm across, and its right half
    // over the top of the model, which keeps the flare of the branch on its left.
    const bool    on_model   = GENERATE(false, true);
    CAPTURE(on_model);
    const double  line_width = 0.42, reach = 0.63;
    const double  move       = std::tan(40. * M_PI / 180.) * 0.2;
    const size_t  num_layers = 11, roof_layer = num_layers - 1, first_tip = roof_layer - 3;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer]    = { rectangle(-3., -0.75, 6., 1.5) };
    model[first_tip - 1] = { rectangle(0.3, -5., 5., 10.) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.2 * double(i);
        layer.print_z  = layer.bottom_z + 0.2;
        layer.height   = 0.2;
        layer.polygons = { i < first_tip ? disc(-0.5, 0.4) : disc(0., 0.75) };
        bodies[i]      = &layer;
    }
    // The model under the tip is the model of the collision there, the support stands on it where it may rest on it.
    std::function<Polygons(size_t, const BoundingBox &)> model_under;
    if (on_model)
        model_under = [&model](size_t layer, const BoundingBox &) { return model[layer]; };
    organic_widen_bodies_under_roofs(bodies, roofs, model, model_under, true, scaled<coord_t>(line_width),
        scaled<coord_t>(0.75), scaled<coord_t>(move), scaled<coord_t>(reach));
    // The tip flares from its lowest layer on, five steps there and seven at the top, over the branch, and over the
    // model where the support may rest on it.
    CHECK(contains(storage[first_tip].polygons, Point::new_scale(-0.75 - 4.5 * move, 0.)));
    CHECK(contains(storage[first_tip].polygons, Point::new_scale(0.75 + 4.5 * move, 0.)) == on_model);
    CHECK(contains(storage.back().polygons, Point::new_scale(-0.75 - 6.5 * move, 0.)));
    CHECK(contains(storage.back().polygons, Point::new_scale(0.75 + 6.5 * move, 0.)) == on_model);
}

TEST_CASE("Organic bodies widen under a roof over the model the same when it is asked for near them only", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.42 mm wide, layers 0.2 mm and a branch angle of 40 degrees, a move of 0.17 mm a layer. A tip three layers
    // tall, a wedge 1.5 mm across narrowing to a corner of 40 degrees, under a strip of roof reaching far past it,
    // stands on the top of the model, with a branch 0.8 mm across beside its wide end. Its flare widens with mitered
    // corners, which at that angle reach almost three times as far from the corner as its steps.
    const double  line_width = 0.42, reach = 0.63;
    const double  move       = std::tan(40. * PI / 180.) * 0.2;
    const size_t  num_layers = 11, roof_layer = num_layers - 1, first_tip = roof_layer - 3;
    const double  length     = 0.75 / std::tan(20. * PI / 180.);
    const Polygon wedge({Point::new_scale(0., -0.75), Point::new_scale(length, 0.), Point::new_scale(0., 0.75)});
    Polygon       branch = make_circle_num_segments(scale_(0.4), 64);
    branch.translate(Point::new_scale(-0.5, 0.));
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer]    = { rectangle(-3., -2., 12., 4.) };
    model[first_tip - 1] = { rectangle(0.3, -5., 10., 10.) };
    // The bodies widened over all the model, and over the model within the box it is asked for near them.
    std::vector<Polygons> widened[2];
    for (const bool near_only : {false, true}) {
        std::vector<SupportGeneratorLayer> storage(roof_layer);
        SupportGeneratorLayersPtr          bodies(num_layers, nullptr);
        for (size_t i = 0; i < storage.size(); ++ i) {
            SupportGeneratorLayer &layer = storage[i];
            layer.bottom_z = 0.2 * double(i);
            layer.print_z  = layer.bottom_z + 0.2;
            layer.height   = 0.2;
            layer.polygons = { i < first_tip ? branch : wedge };
            bodies[i]      = &layer;
        }
        const std::function<Polygons(size_t, const BoundingBox &)> model_under =
            [&model, near_only](size_t layer, const BoundingBox &box) {
                return near_only ? intersection(model[layer], Polygons{ box.polygon() }) : model[layer];
            };
        organic_widen_bodies_under_roofs(bodies, roofs, model, model_under, true, scaled<coord_t>(line_width),
            scaled<coord_t>(0.75), scaled<coord_t>(move), scaled<coord_t>(reach));
        for (const SupportGeneratorLayer &layer : storage)
            widened[near_only ? 1 : 0].push_back(layer.polygons);
    }
    // The tip flares from its lowest layer on, five steps there, its corner reaching out more than twice as far as the
    // steps and half a line, and the same with the model asked for near it only.
    CHECK(contains(widened[0][first_tip], Point::new_scale(length + 10. * move + 0.5 * line_width, 0.)));
    for (size_t i = 0; i < roof_layer; ++ i) {
        CAPTURE(i);
        CHECK(diff(widened[0][i], offset(widened[1][i], scaled<float>(0.001))).empty());
        CHECK(diff(widened[1][i], offset(widened[0][i], scaled<float>(0.001))).empty());
    }
}

TEST_CASE("Organic islands clipped to a box widen within it as they do whole", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // A concave island reaching into a box 9 mm by 4 mm, whose clip to the box keeps far corners that join outside it
    // the other way round, widened by an XY distance of 0.35 mm.
    const ExPolygon island(Polygon({Point(5404922, 10355228), Point(5022691, 11330444), Point(1559138, 6809131),
        Point(-4696227, 9742406), Point(-6622603, 10931625), Point(-3695113, -12415881)}));
    REQUIRE(island.contour.is_counter_clockwise());
    const BoundingBox box(Point(-2640000, 10370000), Point(6359999, 14370000));
    const coord_t     delta = scaled<coord_t>(0.35);
    const Polygons    part  = ClipperUtils::clip_clipper_polygons_with_subject_bbox(island, box);
    REQUIRE_FALSE(part.empty());
    // Within the box shrunk by the distance, the part widened is the island widened, though widened as it is clipped
    // it covers less.
    const Polygons inner = { box.inflated(- delta).polygon() };
    const Polygons whole =
        intersection(offset(to_polygons(island), float(delta), jtRound, scaled<double>(0.005)), inner);
    const std::optional<Polygons> widened =
        organic_widen_part(island, get_extents(island.contour), part, box, float(delta));
    REQUIRE(widened);
    const Polygons near = intersection(*widened, inner);
    REQUIRE_FALSE(whole.empty());
    REQUIRE_FALSE(
        diff(whole, offset(intersection(offset(part, float(delta), jtRound, scaled<double>(0.005)), inner),
            scaled<float>(0.001))).empty());
    CHECK(diff(whole, offset(near, scaled<float>(0.001))).empty());
    CHECK(diff(near, offset(whole, scaled<float>(0.001))).empty());
}

TEST_CASE("Organic island tips a box cuts short widen within it as they do whole", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Islands over a box 30 mm square, widened by an XY distance of 10 mm, whose widening drops a point closer than
    // 0.05 mm to the last one it keeps, with a sharp tip into the box less than 0.1 mm across its side. Cut to the box
    // as Clipper2 starts the cut, the widening drops all of the tips of the first two, leaves three points of the third
    // winding the other way round, the fourth twisted and winding the other way round, the next three twisted, though
    // winding as they do, the seventh next to a point of it within the box, and the last two, needles 20.6 mm long and
    // 0.01 and 0.2 mm across where they leave the island, all of them: the premise below checks that the tip cut
    // widened covers less. Cut by a box a little larger, the widening drops only one of the two points of the second
    // within the box, as it does of the island, and keeps the tips of the fourth, the sixth and the seventh as they
    // are; cut by a box as much larger as the widening, it keeps the wider needle as it is, where it is 0.1 mm across.
    // The first, the third and the fifth, all within that box, and the thinner needle are widened whole.
    const std::pair<ExPolygon, bool> tip = GENERATE(
        std::pair(ExPolygon(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
            Point::new_scale(-0.02, 1.), Point::new_scale(0., -0.03), Point::new_scale(0.02, 1.),
            Point::new_scale(10., 1.)})), false),
        std::pair(ExPolygon(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
            Point::new_scale(-0.26, 1.), Point::new_scale(-0.015, -0.065), Point::new_scale(0., -0.02),
            Point::new_scale(2.55, 1.), Point::new_scale(10., 1.)})), true),
        std::pair(ExPolygon(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
            Point::new_scale(-0.02, 1.), Point::new_scale(0., -0.6), Point::new_scale(-0.002, -0.3),
            Point::new_scale(0.02, 1.), Point::new_scale(10., 1.)})), false),
        std::pair(ExPolygon(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
            Point::new_scale(-0.0427, 1.), Point::new_scale(-0.0177, -0.4431), Point::new_scale(-0.0075, -0.5305),
            Point::new_scale(-0.0176, -0.302), Point::new_scale(0.0332, 1.), Point::new_scale(10., 1.)})), true),
        std::pair(ExPolygon(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
            Point::new_scale(-0.02494, 1.), Point::new_scale(-0.00617, -0.32771), Point::new_scale(-0.00593, -0.27694),
            Point::new_scale(0.00841, -0.10896), Point::new_scale(0.04236, 1.), Point::new_scale(10., 1.)})), false),
        std::pair(ExPolygon(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
            Point::new_scale(-0.05999, 1.), Point::new_scale(-0.00054, -0.44774), Point::new_scale(-0.0013, -0.32835),
            Point::new_scale(0.01582, -0.25691), Point::new_scale(0.05683, 1.), Point::new_scale(10., 1.)})), true),
        std::pair(ExPolygon(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
            Point::new_scale(0., 1.), Point::new_scale(-0.05, -0.04), Point::new_scale(-0.02, -0.15),
            Point::new_scale(-0.042, -0.06), Point::new_scale(1., 1.), Point::new_scale(10., 1.)})), true),
        std::pair(ExPolygon(Polygon({Point::new_scale(10., 25.), Point::new_scale(-10., 25.),
            Point::new_scale(-10., 20.), Point::new_scale(-0.005, 20.), Point::new_scale(0., -0.6),
            Point::new_scale(0.005, 20.), Point::new_scale(10., 20.)})), false),
        std::pair(ExPolygon(Polygon({Point::new_scale(10., 25.), Point::new_scale(-10., 25.),
            Point::new_scale(-10., 20.), Point::new_scale(-0.1, 20.), Point::new_scale(0., -0.6),
            Point::new_scale(0.1, 20.), Point::new_scale(10., 20.)})), true));
    const ExPolygon &island = tip.first;
    REQUIRE(island.contour.is_counter_clockwise());
    const BoundingBox box(Point::new_scale(-15., -30.), Point::new_scale(15., 0.));
    const coord_t     delta = scaled<coord_t>(10.);
    const Polygons    part  = ClipperUtils::clip_clipper_polygons_with_subject_bbox(island, box);
    REQUIRE_FALSE(part.empty());
    // Within the box shrunk by the distance, the part widened, or the island widened whole where it is to be, is the
    // island widened, but for the points the widening drops, though the tip cut to the box widened covers less.
    const Polygons                inner   = { box.inflated(- delta).polygon() };
    const Polygons                whole   = offset(island, float(delta), jtRound, scaled<double>(0.005));
    const Polygons                cut     =
        offset(intersection(part, Polygons{ box.polygon() }), float(delta), jtRound, scaled<double>(0.005));
    const std::optional<Polygons> widened =
        organic_widen_part(island, get_extents(island.contour), part, box, float(delta));
    const Polygons               &near    = widened ? *widened : whole;
    REQUIRE_FALSE(diff(intersection(whole, inner), offset(cut, scaled<float>(0.005))).empty());
    CHECK(widened.has_value() == tip.second);
    CHECK(diff(intersection(whole, inner), offset(near, scaled<float>(0.1))).empty());
    CHECK(diff(intersection(near, inner), offset(whole, scaled<float>(0.1))).empty());
}

TEST_CASE("Organic island slivers widening whole drops keep the cut a box as much larger as the widening keeps", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // A sliver of an island 30 mm long over a box 40 mm wide, widened by an XY distance of 1 mm, whose widening drops a
    // point closer than 0.005 mm to the last one it keeps: its tip reaches 0.05 mm into the box, and its far side is
    // 0.004 mm long, so the sliver widened whole is dropped all of it. Cut by the box, or by a box a little larger, the
    // widening drops a point where the cut crosses it; cut by a box as much larger as the widening, the cut crosses it
    // 0.03 mm apart and is widened as it is, its points reported.
    const ExPolygon island(
        Polygon({Point::new_scale(0., -0.05), Point::new_scale(30., 2.), Point::new_scale(30., 2.004)}));
    REQUIRE(island.contour.is_counter_clockwise());
    const BoundingBox box(Point::new_scale(-5., -5.), Point::new_scale(35., 0.));
    const coord_t     delta = scaled<coord_t>(1.);
    REQUIRE(offset(island, float(delta), jtRound, scaled<double>(0.005)).empty());
    const Polygons    part = ClipperUtils::clip_clipper_polygons_with_subject_bbox(island, box);
    const BoundingBox far  = box.inflated(delta);
    const Polygons    cut  = intersection(ClipperUtils::clip_clipper_polygons_with_subject_bbox(island, far),
        Polygons{ far.polygon() });
    size_t                        points  = 0;
    const std::optional<Polygons> widened =
        organic_widen_part(island, get_extents(island.contour), part, box, float(delta), &points);
    REQUIRE(widened);
    CHECK(points == count_points(cut));
    CHECK_FALSE(intersection(*widened, Polygons{ box.inflated(- delta).polygon() }).empty());
}

TEST_CASE("Organic island tips a box a little larger cuts report no points of a cut reaching farther out", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // An island over a box 30 mm square, widened by an XY distance of 10 mm, whose widening drops a point closer than
    // 0.05 mm to the last one it keeps, with a sharp tip into the box: cut by the box, the widening drops both of its
    // points within it; cut by a box a little larger, it drops only one of them, as it does of the island, and no
    // points of a cut by the box as much larger as the widening are reported.
    const ExPolygon island(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
        Point::new_scale(-0.26, 1.), Point::new_scale(-0.015, -0.065), Point::new_scale(0., -0.02),
        Point::new_scale(2.55, 1.), Point::new_scale(10., 1.)}));
    REQUIRE(island.contour.is_counter_clockwise());
    const BoundingBox box(Point::new_scale(-15., -30.), Point::new_scale(15., 0.));
    const coord_t     delta = scaled<coord_t>(10.);
    const Polygons    part  = ClipperUtils::clip_clipper_polygons_with_subject_bbox(island, box);
    REQUIRE_FALSE(organic_widens_cut_as_it_is(intersection(part, Polygons{ box.polygon() }), float(delta)));
    // The box a little larger, by four times the least edge the widening keeps along x and eight times along y.
    const auto        step = coord_t(std::ceil(4. * double(delta) * ClipperOffsetShortestEdgeFactor));
    const BoundingBox larger(box.min - Point(step, 2 * step), box.max + Point(step, 2 * step));
    const Polygons    cut  = intersection(ClipperUtils::clip_clipper_polygons_with_subject_bbox(island, larger),
        Polygons{ larger.polygon() });
    REQUIRE(organic_widens_cut_as_it_is(cut, float(delta)));
    size_t                        points  = 0;
    const std::optional<Polygons> widened =
        organic_widen_part(island, get_extents(island.contour), part, box, float(delta), &points);
    REQUIRE(widened);
    CHECK(points == 0);
    const Polygons inner = { box.inflated(- delta).polygon() };
    const Polygons whole = offset(island, float(delta), jtRound, scaled<double>(0.005));
    CHECK(diff(intersection(whole, inner), offset(*widened, scaled<float>(0.1))).empty());
    CHECK(diff(intersection(*widened, inner), offset(whole, scaled<float>(0.1))).empty());
}

TEST_CASE("Organic islands a side of a box crosses next to a point are cut a little farther out", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // An island over a box 30 mm square, widened by an XY distance of 10 mm, whose widening drops a point closer than
    // 0.05 mm to the last one it keeps, with a blunt point 0.03 mm into the box: cut by the box, the widening drops all
    // of it.
    const ExPolygon island(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
        Point::new_scale(-1., 1.), Point::new_scale(0., -0.03), Point::new_scale(0.5, 1.), Point::new_scale(10., 1.)}));
    REQUIRE(island.contour.is_counter_clockwise());
    const BoundingBox box(Point::new_scale(-15., -30.), Point::new_scale(15., 0.));
    const coord_t     delta = scaled<coord_t>(10.);
    const Polygons    part  = ClipperUtils::clip_clipper_polygons_with_subject_bbox(island, box);
    const Polygons    inner = { box.inflated(- delta).polygon() };
    const Polygons    whole = intersection(offset(island, float(delta), jtRound, scaled<double>(0.005)), inner);
    REQUIRE_FALSE(whole.empty());
    REQUIRE(intersection(offset(intersection(part, Polygons{ box.polygon() }), float(delta), jtRound,
        scaled<double>(0.005)), inner).empty());
    // Not widened whole, the island cut a little farther out widened is the island widened within the box shrunk by
    // the distance.
    const std::optional<Polygons> widened =
        organic_widen_part(island, get_extents(island.contour), part, box, float(delta));
    REQUIRE(widened);
    const Polygons near = intersection(*widened, inner);
    CHECK(diff(whole, offset(near, scaled<float>(0.001))).empty());
    CHECK(diff(near, offset(whole, scaled<float>(0.001))).empty());
}

TEST_CASE("Organic islands with points closer than the widening keeps within a box widen the part of them in it", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Islands over a box 30 mm square, widened by an XY distance of 10 mm, whose widening drops a point closer than
    // 0.05 mm to the last one it keeps, reaching 5 mm into the box with two points 0.01 mm apart there, as merging the
    // slices of regions leaves at a sharp corner, one of them on its contour and one on a hole in the box: the widening
    // drops one of them, as it does of the island.
    const ExPolygon island = GENERATE(
        ExPolygon(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
            Point::new_scale(-3., 1.), Point::new_scale(-2., -5.), Point::new_scale(2., -5.),
            Point::new_scale(2.01, -4.995), Point::new_scale(3., 1.), Point::new_scale(10., 1.)})),
        ExPolygon(Polygon({Point::new_scale(10., 5.), Point::new_scale(-10., 5.), Point::new_scale(-10., 1.),
                      Point::new_scale(-3., 1.), Point::new_scale(-2., -9.), Point::new_scale(2., -9.),
                      Point::new_scale(3., 1.), Point::new_scale(10., 1.)}),
            Polygon({Point::new_scale(-1., -7.), Point::new_scale(-1., -5.), Point::new_scale(1., -5.),
                Point::new_scale(1.01, -5.005)})));
    REQUIRE(island.contour.is_counter_clockwise());
    REQUIRE(std::all_of(island.holes.begin(), island.holes.end(), [](const Polygon &hole) {
        return hole.is_clockwise();
    }));
    const BoundingBox box(Point::new_scale(-15., -30.), Point::new_scale(15., 0.));
    const coord_t     delta = scaled<coord_t>(10.);
    const Polygons    part  = ClipperUtils::clip_clipper_polygons_with_subject_bbox(island, box);
    const Polygons    cut   = intersection(part, Polygons{ box.polygon() });
    REQUIRE(count_points(offset_input(cut, float(delta))) < count_points(cut));
    // Not widened whole, the part widened is the island widened within the box shrunk by the distance, but for the
    // points the widening drops; cut by the box itself, no points of a cut by a larger box are reported.
    size_t                        points  = 1;
    const std::optional<Polygons> widened =
        organic_widen_part(island, get_extents(island.contour), part, box, float(delta), &points);
    REQUIRE(widened);
    CHECK(points == 0);
    const Polygons inner = { box.inflated(- delta).polygon() };
    const Polygons whole = offset(island, float(delta), jtRound, scaled<double>(0.005));
    REQUIRE_FALSE(intersection(whole, inner).empty());
    CHECK(diff(intersection(whole, inner), offset(*widened, scaled<float>(0.1))).empty());
    CHECK(diff(intersection(*widened, inner), offset(whole, scaled<float>(0.1))).empty());
}

TEST_CASE("Organic cuts the widening twists where it joins past the points it drops are not widened as they are", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // A widening by 10000 units of the coordinates drops a point closer than 50 of them to the last one it keeps,
    // going around a contour from its first point. Past those it drops, it joins an edge that crosses or touches
    // another edge with an end between them and the edge it joins: one with its end there, one next to a point it
    // drops, one where the contour touches itself, and one with its start there. The last does not cross itself, and
    // the edge it joins crosses one ending between them; all 55 points it keeps lie as far along x as that edge, most
    // along a side with small teeth, and only three as far along y.
    const float   delta   = 10000.f;
    const Polygon twisted = GENERATE(
        Polygon({Point(100, 130), Point(40, 40), Point(100, 100), Point(50, 0), Point(120, 90)}),
        Polygon({Point(23, 75), Point(119, 42), Point(34, 83), Point(105, 54), Point(23, 98)}),
        Polygon({Point(100, 210), Point(50, 260), Point(160, 190), Point(180, 190), Point(50, 260), Point(0, 30)}),
        Polygon({Point(75, 71), Point(145, 68), Point(95, 65), Point(188, 66), Point(50, 112)}),
        [] {
            Polygon teeth({Point(0, 1000), Point(0, 951), Point(1000, 1010), Point(1000, 3000), Point(510, 3000),
                Point(500, 995), Point(490, 3000)});
            for (int k = 1; k < 50; ++ k)
                teeth.points.emplace_back(490 - 10 * k, k % 2 == 1 ? 3100 : 3000);
            return teeth;
        }());
    REQUIRE(twisted.area() > 0.);
    REQUIRE(count_points(offset_input(Polygons{ twisted }, delta)) < twisted.size());
    CHECK_FALSE(organic_widens_cut_as_it_is(Polygons{ twisted }, delta));
    // A square with a point next to a corner, which the widening drops, it keeps as it is otherwise.
    const Polygon square({Point(0, 0), Point(1000, 0), Point(1000, 1000), Point(0, 1000), Point(0, 980)});
    REQUIRE(count_points(offset_input(Polygons{ square }, delta)) < square.size());
    CHECK(organic_widens_cut_as_it_is(Polygons{ square }, delta));
}

TEST_CASE("Organic bodies under a roof widen as far in at most 128 steps at a tenth of a degree and not at all at a hundredth", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Four round bodies 1.4 mm across, 6 mm apart, on 130 layers of 0.2 mm under a roof over all of them, bodies of
    // lines 0.42 mm wide that lean by a branch angle of 40 degrees, of 0.1 degrees, 0.35 um a layer, or of 0.01
    // degrees, 35 nm a layer.
    constexpr size_t num_layers = 130;
    const double     lean       = 0.2 * std::tan(0.1 * PI / 180.);
    Polygons         rounds;
    for (const double x : { 0., 6. })
        for (const double y : { 0., 6. }) {
            Polygon round;
            for (int k = 0; k < 64; ++ k)
                round.points.push_back(
                    Point::new_scale(x + 0.7 * std::cos(PI * k / 32.), y + 0.7 * std::sin(PI * k / 32.)));
            rounds.push_back(std::move(round));
        }
    // The layers are prepared at once, each checking for cancelling.
    const auto widened = [&rounds](const double angle, std::atomic<size_t> &checks) {
        std::vector<SupportGeneratorLayer> storage(num_layers);
        SupportGeneratorLayersPtr          bodies(num_layers + 1, nullptr);
        for (size_t i = 0; i < num_layers; ++ i) {
            storage[i].bottom_z = 0.2 * double(i);
            storage[i].print_z  = 0.2 * double(i + 1);
            storage[i].polygons = rounds;
            bodies[i]           = &storage[i];
        }
        std::vector<Polygons> roofs(num_layers + 1), model(num_layers + 1);
        roofs.back() = { Polygon({Point::new_scale(-3., -3.), Point::new_scale(9., -3.), Point::new_scale(9., 9.),
            Point::new_scale(-3., 9.)}) };
        organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(0.42), scaled<coord_t>(0.4),
            scaled<coord_t>(0.2 * std::tan(angle * PI / 180.)), scaled<coord_t>(0.42), { 0. },
            [&checks] { ++ checks; });
        std::vector<Polygons> out;
        for (SupportGeneratorLayer &layer : storage)
            out.emplace_back(std::move(layer.polygons));
        return out;
    };
    std::atomic<size_t>         checks_wide = 0, checks_steep = 0;
    const std::vector<Polygons> wide        = widened(40., checks_wide);
    const std::vector<Polygons> steep       = widened(0.1, checks_steep);
    // The top bodies widen as far either way, but for the last step of the wide ones, of 0.17 mm, the steep ones in at
    // most 128 steps, the roof, each step and each layer a flare is tried on, as it is prepared and going up, checked
    // for cancelling; going down, the steep ones are narrower by how far they lean, in stairs of 8 um: at most 3 um nine
    // layers down, and all the way down by 45 um less a stair at most.
    CHECK(diff(steep.back(), offset(wide.back(), scaled<float>(0.01))).empty());
    CHECK(diff(wide.back(), offset(steep.back(), scaled<float>(0.2 * std::tan(40. * PI / 180.) + 0.01))).empty());
    CHECK(diff(steep.back(), offset(steep[num_layers - 10], scaled<float>(0.005))).empty());
    CHECK(diff(steep.back(), offset(steep.front(), scaled<float>(double(num_layers - 1) * lean + 0.005))).empty());
    const double stair = 2.5 * 0.42 / 128.;
    CHECK_FALSE(diff(steep.back(), offset(steep.front(), scaled<float>(double(num_layers - 1) * lean - stair - 0.002)))
                    .empty());
    CHECK(checks_steep == 1 + 128 + 2 * num_layers);
    // Leaning less a layer than a step the widening tells apart, they do not widen at all, as at nought: every layer
    // keeps its bodies as they are, and nothing is checked for cancelling.
    std::atomic<size_t>         checks_still = 0;
    const std::vector<Polygons> still        = widened(0.01, checks_still);
    REQUIRE(still.size() == num_layers);
    CHECK(std::count_if(still.begin(), still.end(), [&rounds](const Polygons &layer) { return layer != rounds; }) == 0);
    CHECK(checks_still == 0);
}

TEST_CASE("Organic bodies under a roof close the gap between them that the roof hangs over", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.22 mm wide, tips 0.8 mm across, layers 0.02 mm and a branch angle of 40 degrees.
    const coord_t line_width = scaled<coord_t>(0.22), tip_radius = scaled<coord_t>(0.4);
    const double  move       = std::tan(40. * M_PI / 180.) * 0.02;
    const double  reach      = 0.235;
    // Two trunks 3 mm by 1.5 mm under a roof over both whose lines run along the gap between them: the line in the middle
    // of it passes over neither. Bodies widening under a roof keep a line and a half apart; 0.27 mm apart, they are
    // closer than that already, and 0.5 mm apart, they would stop with a channel that wide between them.
    const double   gap    = GENERATE(0.27, 0.5);
    CAPTURE(gap);
    const Polygons trunks{ rectangle(0., 0., 3., 1.5), rectangle(0., 1.5 + gap, 3., 1.5) };
    const size_t   num_layers = 20, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(0., 0., 3., 3. + gap) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 1. + 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = trunks;
        bodies[i]      = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, line_width, tip_radius, scaled<coord_t>(move),
        scaled<coord_t>(reach), { 0. });
    // The bodies close the gap under the roof with their bands: a line touching a body with its edge only, running along
    // a gap, would hang off it.
    const Polygons gap_area{ rectangle(0., 1.5, 3., gap) };
    CHECK(diff(gap_area, offset(storage.back().polygons, scaled<float>(0.005))).empty());
    const Point band = Point::new_scale(1.5, 1.52);
    CHECK(contains(storage.back().solid_polygons, band));
}

TEST_CASE("Organic bodies standing on the model widen going up over it and not over a support blocker", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Layers 0.02 mm and lines 0.22 mm, a step of half a line, 0.11 mm, a layer, and the support resting on the model.
    // A body 2 mm deep gets 1 mm more room on layer 4, over a block 1.5 mm deep that the collision holds on the layers
    // below. Over the model it stands on the block at once; a support blocker the collision holds the same way carries
    // nothing, and the body reaches into the room a step a layer, as over nothing.
    const bool   real       = GENERATE(false, true);
    const size_t num_layers = 14, jump = 4;
    const double height = 0.02, line_width = 0.22, step = 0.11, move = 0.05;
    const auto   rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    const Polygons block{ rect(0., 2., 2., 3.5) };
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        layer.polygons = { rect(0., 0., 2., i < jump ? 2. : 3.) };
        bodies[i]      = &layer;
        if (i < jump)
            model[i] = block;
    }
    organic_limit_body_growth(bodies, roofs, model, true, scaled<coord_t>(line_width), scaled<coord_t>(move), true, {},
        {}, [&](const size_t i, const BoundingBox &) { return real && i < jump ? block : Polygons(); });
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(real, i);
        const double edge = i < jump ? 2. : real ? 3. : std::min(3., 2. + step * double(i + 1 - jump));
        CHECK(contains(storage[i].polygons, Point::new_scale(1., edge - 0.01)));
        CHECK_FALSE(contains(storage[i].polygons, Point::new_scale(1., edge + 0.01)));
    }
}

TEST_CASE("Organic bodies widen going up by half a line a layer at most", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1), Point::new_scale(x0, y1) });
    };
    // A body 2 mm deep that a model narrowing going up leaves 1 mm more room on layer 4, a branch leaning by 0.05 mm a
    // layer, another body beside the model top it may stand on, one with a sliver narrower than a line below the room,
    // an island in the air from layer 6, which a crumb check is for, and a body left room by 1 mm on two sides at its
    // corner. A branch angle moving a branch by less than half a line a layer limits the body over the model top where
    // it may not stand on it, and so does what the branches lean where that is more, here on the lower layers, but none
    // over half a line.
    const bool   model_roots = GENERATE(false, true);
    const double move        = GENERATE(0.11, 0.05);
    const double branch_lean = GENERATE(0., 0.03, 0.08, 0.2);
    CAPTURE(model_roots, move, branch_lean);
    const size_t num_layers = 12, jump = 4, straight_from = 8;
    const double step = 0.11, line_width = 0.22;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers + 1), model(num_layers + 1);
    SupportGeneratorLayersPtr bodies(num_layers + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        const double lean = 0.05 * double(i);
        layer.polygons = union_(Polygons{ rect(0., 0., 4., i < jump ? 2. : 3.), rect(6. + lean, 0., 8. + lean, 2.),
            rect(10., 0., 14., i < jump ? 2. : 3.), rect(16., 0., 18., i < jump ? 2. : 2.6) });
        if (i < jump)
            layer.polygons = union_(layer.polygons, Polygons{ rect(17.9, 2., 18., 2.5) });
        if (i >= 6)
            layer.polygons.push_back(rect(20., 0., 21., 1.));
        layer.polygons.push_back(i < jump ? rect(24., 0., 26., 2.) : rect(24., 0., 27., 3.));
        bodies[i] = &layer;
    }
    model[jump - 1] = { rect(10., 2., 14., 3.) };
    organic_limit_body_growth(bodies, roofs, model, model_roots, scaled<coord_t>(line_width), scaled<coord_t>(move),
        true, {}, {}, {}, {}, {},
        [branch_lean](const size_t i) { return scaled<coord_t>(i < straight_from ? branch_lean : 0.); });
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        // The body moves into the room by the step a layer, its walls each half on the wall below.
        const double edge = i < jump ? 2. : std::min(3., 2. + step * double(i + 1 - jump));
        CHECK(contains(body, Point::new_scale(2., edge - 0.01)));
        CHECK_FALSE(contains(body, Point::new_scale(2., edge + 0.01)));
        // The branch leans within the step.
        CHECK(contains(body, Point::new_scale(7.99 + 0.05 * double(i), 1.)));
        // Over the model top a body stands on it where it may, and widens as the branches lean where it may not.
        if (i >= jump) {
            double over_model = 3.;
            if (! model_roots) {
                over_model = 2.;
                for (size_t k = jump; k <= i; ++ k)
                    over_model += std::min(step, std::max(move, k < straight_from ? branch_lean : 0.));
            }
            CHECK(contains(body, Point::new_scale(12., over_model - 0.01)));
            CHECK_FALSE(contains(body, Point::new_scale(12., over_model + 0.01)));
        }
        // A sliver narrower than a line prints no wall to stand on, and this one, narrower than half a line, no bead.
        if (i == jump)
            CHECK_FALSE(contains(body, Point::new_scale(17.95, 2.2)));
        CHECK(contains(body, Point::new_scale(20.5, 0.5)) == (i >= 6));
        // The corner moves by the step, not further along its diagonal.
        if (i == jump) {
            CHECK(contains(body, Point::new_scale(26.05, 2.05)));
            CHECK_FALSE(contains(body, Point::new_scale(26.1, 2.1)));
        }
    }
}

TEST_CASE("Organic bodies widen from the body below and not from what its opening adds outside it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // A body whose outline doubles back for 3 um at a corner, as the outline of a body cut by the model may. Its
    // opening by half a line, what of it prints a wall to stand on, comes out of it by a wedge a tenth of a millimetre
    // high over the edge before the corner. Over the room the model leaves, the body above widens by the branch angle
    // from the body below, beside that edge as beside its left edge, and not from the wedge.
    const Polygon held({ Point(2991169, -4076444), Point(2856194, -3990155), Point(2855580, -3993398),
        Point(2507000, -3526000), Point(2507000, -4326000), Point(3146235, -4326000) });
    const double  line_width = 0.22, move = 0.0336;
    std::vector<SupportGeneratorLayer> storage(2);
    std::vector<Polygons>              roofs(storage.size() + 1), model(storage.size() + 1);
    SupportGeneratorLayersPtr          bodies(storage.size() + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        storage[i].bottom_z = 0.04 * double(i);
        storage[i].print_z  = storage[i].bottom_z + 0.04;
        storage[i].height   = 0.04;
        bodies[i]           = &storage[i];
    }
    const Polygon room({ Point::new_scale(2.4, -4.4), Point::new_scale(3.3, -4.4), Point::new_scale(3.3, -3.4),
        Point::new_scale(2.4, -3.4) });
    storage[0].polygons = { held };
    storage[1].polygons = { room };
    model[0]            = { room };
    organic_limit_body_growth(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(move));
    CHECK(diff(storage[1].polygons, offset(Polygons{ held }, scaled<float>(move + 0.002))).empty());
    CHECK(contains(storage[1].polygons, Point::new_scale(2.48, -4.)));
    CHECK(contains(storage[1].polygons, Point::new_scale(2.9345, -4.0165)));
}

TEST_CASE("Organic bodies close a crack narrower than a line beside what the limit of their growth cuts off", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // On layer 1 a branch joins each of two bodies 4 mm square at an angle, leaving a crack between them widening by
    // 0.03 mm a millimetre, and leans out of the body below: out of reach of the first, by half a line of 0.4 mm,
    // below y = 1.3, within reach of the second. The cut comes near the crack in the first at its mouth only, and no
    // cut comes near the crack in the second: both stay on both layers, as does a notch 0.1 mm wide in the first, far
    // from its cut. Beside a fourth body the model of the layer below leaves it a reach of the move of 0.1 mm, and a
    // tooth joins it at an angle under a crack widening by 0.08 mm a millimetre, which goes 0.3 mm into the body below.
    // The cut of the tooth leaves the inner end of the crack, with a sliver of the tooth in it printing no bead, most
    // of it within half a line of the cut and over the body below: that is closed, but where the model of the layer
    // lies in it. So it is on layer 2, over the crack closed below, but where a roof of the layer lies in it, though
    // its end lies mostly out over the side of the body below in a strip the body goes on in within reach. A third
    // body splits into two parts 0.2 mm apart, each with a branch of its own cut beside the gap between them, and the
    // left one with two more, cut on either side of a notch 0.5 mm wide, wider than a line: the gap and the notch stay,
    // and so does the corner between the other two, cut out of the side of the body below. A fifth body goes on out
    // over the model of the layer below on layer 1 in a strip cut by its edge, with a crack like the fourth one's in
    // it, closed, and a notch 0.5 mm wide, which stays, though most of it lies within half a line of the cut and over
    // the body below. On layer 2 it splits along the crack closed below into two parts printing a bead, 0.08 mm apart:
    // the gap between them stays.
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // The branch leaning out by 0.4 mm a millimetre from (x, 3.8) down to y0, and the crack along its left side.
    auto branch = [](double x, double y0) {
        return Polygon({ Point::new_scale(x, 3.8), Point::new_scale(x + 0.4 * (3.8 - y0), y0),
            Point::new_scale(x + 0.2 + 0.4 * (3.8 - y0), y0), Point::new_scale(x + 0.2, 3.8) });
    };
    auto crack = [](double x) {
        return Polygon({ Point::new_scale(x, 3.8), Point::new_scale(x + 1.295, 0.3), Point::new_scale(x + 1.4, 0.3) });
    };
    // The tooth from x = 21.7 out to 22.7, and the crack over a tooth from (x, 2) out to x + 1.
    const Polygon tooth({ Point::new_scale(21.7, 1.8), Point::new_scale(22.7, 1.76), Point::new_scale(22.7, 1.96),
        Point::new_scale(21.7, 2.) });
    auto notch = [](double x) {
        return Polygon({ Point::new_scale(x, 2.), Point::new_scale(x + 1., 1.96), Point::new_scale(x + 1., 2.04) });
    };
    const double line_width = 0.4, move = 0.1;
    std::vector<SupportGeneratorLayer> storage(3);
    std::vector<Polygons>              roofs(storage.size() + 1), model(storage.size() + 1);
    SupportGeneratorLayersPtr          bodies(storage.size() + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        storage[i].bottom_z = 0.04 * double(i);
        storage[i].print_z  = storage[i].bottom_z + 0.04;
        storage[i].height   = 0.04;
        bodies[i]           = &storage[i];
    }
    const Polygons split = diff(Polygons{ rect(0., 0., 4., 4.), rect(6., 0., 10., 4.), rect(12., 0., 13.9, 4.),
        rect(14.1, 0., 16., 4.) }, Polygons{ crack(3.), crack(9.), rect(12.5, 3.5, 13., 4.1),
        Polygon({ Point::new_scale(0.75, 4.1), Point::new_scale(0.8, 3.3), Point::new_scale(0.85, 4.1) }) });
    storage[0].polygons = { rect(0., 0., 4., 4.), rect(6., 0., 10., 4.), rect(12., 0., 16., 4.),
        rect(18., 0., 22., 4.), rect(24., 0., 28., 4.) };
    storage[1].polygons = union_(split, Polygons{ branch(3., 0.3), branch(9., 1.45), rect(12.2, 3.9, 12.5, 4.8),
        rect(13., 3.9, 13.3, 4.8), rect(13.5, 3.9, 13.8, 4.8), rect(14.2, 3.9, 14.5, 4.8), tooth });
    storage[1].polygons = union_(storage[1].polygons, diff(Polygons{ rect(18., 0., 22.08, 4.) },
        Polygons{ notch(21.7) }));
    append(storage[1].polygons, diff(Polygons{ rect(24., 0., 28.6, 4.) }, Polygons{ notch(27.7),
        rect(27.85, 3., 28.7, 3.5) }));
    storage[1].polygons.emplace_back(Polygon({ Point::new_scale(21.945, 1.996), Point::new_scale(21.955, 1.996),
        Point::new_scale(21.95, 2.004) }));
    storage[2].polygons = split;
    append(storage[2].polygons, diff(Polygons{ rect(18., 0., 22.08, 4.), rect(22., 1.5, 22.16, 2.5) },
        Polygons{ notch(21.7) }));
    append(storage[2].polygons, Polygons{ rect(24., 0., 28.08, 1.98), rect(24., 2.06, 28.08, 4.) });
    model[0] = { rect(22., 1., 23., 3.), rect(28., -1., 29., 5.) };
    model[1] = { rect(21.74, 1.97, 21.78, 2.03) };
    roofs[2] = { rect(22., 1.97, 22.04, 2.03) };
    organic_limit_body_growth(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(move));
    for (size_t i = 1; i < storage.size(); ++ i) {
        const Polygons &body = storage[i].polygons;
        CHECK(contains(body, Point::new_scale(21.85, 2.)));
        CHECK_FALSE(contains(body, Point::new_scale(3.77, 1.8)));
        CHECK_FALSE(contains(body, Point::new_scale(3.308, 3.)));
        CHECK_FALSE(contains(body, Point::new_scale(9.77, 1.8)));
        CHECK_FALSE(contains(body, Point::new_scale(9.308, 3.)));
        CHECK_FALSE(contains(body, Point::new_scale(0.8, 3.8)));
        CHECK_FALSE(contains(body, Point::new_scale(12.75, 3.8)));
        CHECK_FALSE(contains(body, Point::new_scale(14., 2.)));
    }
    CHECK(contains(storage[1].polygons, Point::new_scale(22.03, 2.)));
    CHECK_FALSE(contains(storage[1].polygons, Point::new_scale(21.76, 2.)));
    CHECK_FALSE(contains(storage[1].polygons, Point::new_scale(13.4, 4.1)));
    CHECK(contains(storage[2].polygons, Point::new_scale(22.12, 2.)));
    CHECK_FALSE(contains(storage[2].polygons, Point::new_scale(22.02, 2.)));
    CHECK(contains(storage[1].polygons, Point::new_scale(27.85, 2.)));
    CHECK_FALSE(contains(storage[1].polygons, Point::new_scale(27.95, 3.25)));
    CHECK_FALSE(contains(storage[2].polygons, Point::new_scale(26., 2.02)));
    // The cut stays cut, and nothing comes out of the bodies as they were but the cracks.
    CHECK_FALSE(contains(storage[1].polygons, Point::new_scale(4.26, 1.)));
    CHECK_FALSE(contains(storage[1].polygons, Point::new_scale(22.3, 1.9)));
    CHECK(diff(storage[1].polygons, offset(Polygons{ rect(0., 0., 4.2, 4.), rect(6., 0., 10.2, 4.),
        rect(12., 0., 16., 4.2), rect(18., 0., 22.1, 4.), rect(24., 0., 28.1, 4.) }, scaled<float>(0.001))).empty());
}

TEST_CASE("Organic support keeps off the gap its first layer keeps round the model a step a layer going up", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // A model 3 mm square on the bed, its first layer kept 0.4 mm off it, with bodies round it 0.1 mm off it on every
    // layer, a roof on the first layer beside its left side and one on the third layer beside its right side. The
    // support goes up 0.1 mm a layer from the first layer, over the gap, and a body over the roof on the bed stands
    // on it.
    const size_t num_layers = 8;
    const double gap = 0.4, rate = 0.1, line_width = 0.2;
    std::vector<SupportGeneratorLayer> storage(num_layers + 2);
    std::vector<Polygons>              roofs(num_layers);
    std::vector<SupportGeneratorLayersPtr> roof_layers(num_layers);
    SupportGeneratorLayersPtr          bodies(num_layers, nullptr);
    for (size_t i = 0; i < num_layers; ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = i == 0 ? 0. : 0.1 + 0.04 * double(i - 1);
        layer.print_z  = 0.1 + 0.04 * double(i);
        layer.height   = layer.print_z - layer.bottom_z;
        layer.polygons = diff(Polygons{ rect(-2., -2., 5., 5.) }, Polygons{ rect(-.1, -.1, 3.1, 3.1) });
        bodies[i]      = &layer;
    }
    SupportGeneratorLayer &bed_roof = storage[num_layers], &roof = storage[num_layers + 1];
    bed_roof.polygons = { rect(-.6, 0., -.1, 3.) };
    roof.polygons     = { rect(3.1, 0., 3.6, 3.) };
    roof_layers[0].push_back(&bed_roof);
    roof_layers[2].push_back(&roof);
    roofs[0] = bed_roof.polygons;
    roofs[2] = roof.polygons;
    const Polygons ring = organic_keep_off_first_layer_gap(bodies, roof_layers, roofs, {}, { rect(0., 0., 3., 3.) },
        scaled<coord_t>(gap), scaled<coord_t>(line_width), scaled<coord_t>(rate), scaled<coord_t>(line_width),
        scaled<coord_t>(.04), 0, true);
    CHECK(contains(ring, Point::new_scale(3.2, 1.5)));
    CHECK_FALSE(contains(ring, Point::new_scale(1.5, 1.5)));
    CHECK_FALSE(contains(ring, Point::new_scale(3.5, 1.5)));
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        // Below the model, the first layer 0.4 mm off it, each layer above 0.1 mm nearer, down to the least distance.
        const double edge = std::max(0.1, gap - rate * double(i));
        CHECK(contains(body, Point::new_scale(1.5, - edge - 0.01)));
        CHECK_FALSE(contains(body, Point::new_scale(1.5, - edge + 0.01)));
        // Beside the roof on the bed, the layers above stand on it.
        if (i > 0)
            CHECK(contains(body, Point::new_scale(-.11, 1.5)));
    }
    // The roof of the third layer keeps within a step of the body of the second.
    for (const Polygons *polygons : { &roof.polygons, &roofs[2] }) {
        CHECK(contains(*polygons, Point::new_scale(3.21, 1.5)));
        CHECK_FALSE(contains(*polygons, Point::new_scale(3.19, 1.5)));
    }
    CHECK(contains(bed_roof.polygons, Point::new_scale(-.11, 1.5)));
}

TEST_CASE("Organic support keeps a foot that lies within the gap of its first layer whole and the branch over it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // A model 3 mm square on the bed, its first layer kept 1 mm off it. On every layer the foot of a branch lies
    // within that gap, whole 0.1 mm from its edge or but for a sliver 0.15 mm wide, narrower than a line, which
    // generate_raft_base() would cut off: the foot is left whole and prints in the gap, and the branch over it stands
    // on it. A body beside the model leaving the gap is cut by it on the first layer and comes back to the model a step
    // a layer going up.
    const double foot = GENERATE(-.9, -1.15);
    CAPTURE(foot);
    const size_t num_layers = 16;
    const double gap = 1., rate = 0.1, line_width = 0.2;
    std::vector<SupportGeneratorLayer>     storage(num_layers);
    std::vector<Polygons>                  roofs(num_layers);
    std::vector<SupportGeneratorLayersPtr> roof_layers(num_layers);
    SupportGeneratorLayersPtr              bodies(num_layers, nullptr);
    for (size_t i = 0; i < num_layers; ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = i == 0 ? 0. : 0.1 + 0.04 * double(i - 1);
        layer.print_z  = 0.1 + 0.04 * double(i);
        layer.height   = layer.print_z - layer.bottom_z;
        layer.polygons = { rect(1.2, foot, 1.8, -.3), rect(3.1, 0., 6., 3.) };
        bodies[i]      = &layer;
    }
    const Polygons ring = organic_keep_off_first_layer_gap(bodies, roof_layers, roofs, {}, { rect(0., 0., 3., 3.) },
        scaled<coord_t>(gap), scaled<coord_t>(line_width), scaled<coord_t>(rate), scaled<coord_t>(line_width),
        scaled<coord_t>(.04), 0, true);
    CHECK(contains(storage.front().feet_in_gap, Point::new_scale(1.5, -.6)));
    CHECK_FALSE(contains(storage.front().feet_in_gap, Point::new_scale(3.5, 1.5)));
    CHECK_FALSE(contains(ring, Point::new_scale(1.5, -.6)));
    CHECK(contains(ring, Point::new_scale(3.5, 1.5)));
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        CHECK(contains(body, Point::new_scale(1.5, -.6)));
        const double edge = std::max(3.1, 3. + gap - rate * double(i));
        CHECK(contains(body, Point::new_scale(edge + 0.01, 1.5)));
        CHECK_FALSE(contains(body, Point::new_scale(edge - 0.01, 1.5)));
    }
}

TEST_CASE("Organic support keeps a foot in the gap of its first layer whole where one of its branches is kept there", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // The first layer keeps 3 mm off a model 1 mm beside two branches, whose foot, or a foot each 0.1 mm apart, lies
    // all in that gap and stays whole. The first branch is narrower than a line on the second layer, which holds
    // nothing, so the layers over it are out of reach and kept, down to the foot. The foot under the other branch stays
    // whole beside what is kept there, and so does the branch on it.
    const bool one_foot = GENERATE(true, false);
    CAPTURE(one_foot);
    const size_t num_layers = 5;
    std::vector<SupportGeneratorLayer>     storage(num_layers);
    std::vector<Polygons>                  roofs(num_layers);
    std::vector<SupportGeneratorLayersPtr> roof_layers(num_layers);
    SupportGeneratorLayersPtr              bodies(num_layers, nullptr);
    for (size_t i = 0; i < num_layers; ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = i == 0 ? 0. : 0.1 + 0.04 * double(i - 1);
        layer.print_z  = 0.1 + 0.04 * double(i);
        layer.height   = layer.print_z - layer.bottom_z;
        layer.polygons = i == 0 && one_foot ? Polygons{ rect(1., 0., 2., 10.) } :
            Polygons{ i == 1 ? rect(1.4, 0., 1.55, 1.) : rect(1., 0., 2., 1.), rect(1., 1.1, 2., 10.) };
        bodies[i]      = &layer;
    }
    organic_keep_off_first_layer_gap(bodies, roof_layers, roofs, {}, { rect(-4., -4., 0., 14.) }, scaled<coord_t>(3.),
        scaled<coord_t>(.2), scaled<coord_t>(.2), scaled<coord_t>(.2), scaled<coord_t>(.04), 0, false);
    CHECK(contains(storage.front().feet_in_gap, Point::new_scale(1.5, 9.)));
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(i);
        CHECK(contains(storage[i].polygons, Point::new_scale(1.5, 9.)));
        if (i > 1)
            CHECK(contains(storage[i].polygons, Point::new_scale(1.5, .5)));
    }
}

TEST_CASE("Organic support beside the gap of its first layer keeps off it under a roof reaching over the gap", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // A round trunk 0.5 to 1.9 mm from the model, whose first layer keeps 1 mm off it, and on the last layer that keeps
    // off the gap a roof farther along the gap than the trunk reaches there, which is kept. It lies a reach from the
    // trunk of the layer below, whose corners that reach passes by hairs: they keep no more of the trunk in the gap.
    const size_t num_layers = 5;
    std::vector<SupportGeneratorLayer>     storage(num_layers);
    std::vector<Polygons>                  roofs(num_layers);
    std::vector<SupportGeneratorLayersPtr> roof_layers(num_layers);
    SupportGeneratorLayersPtr              bodies(num_layers, nullptr);
    for (size_t i = 0; i < num_layers; ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = i == 0 ? 0. : 0.1 + 0.04 * double(i - 1);
        layer.print_z  = 0.1 + 0.04 * double(i);
        layer.height   = layer.print_z - layer.bottom_z;
        for (int k = 0; k < 24; ++ k) {
            const double angle = 2. * M_PI * k / 24.;
            if (k == 0)
                layer.polygons.emplace_back();
            layer.polygons.back().points.push_back(Point::new_scale(1.2 + .7 * cos(angle), .7 * sin(angle)));
        }
        bodies[i] = &layer;
    }
    SupportGeneratorLayer roof;
    roof.polygons = roofs.back() = { rect(.3, -3., 1.9, 3.) };
    roof_layers.back().push_back(&roof);
    const Polygons ring = organic_keep_off_first_layer_gap(bodies, roof_layers, roofs, {}, { rect(-4., -4., 0., 4.) },
        scaled<coord_t>(1.), scaled<coord_t>(.2), scaled<coord_t>(.2), scaled<coord_t>(.2), scaled<coord_t>(.04), 0,
        false);
    CHECK(storage.front().feet_in_gap.empty());
    CHECK_FALSE(contains(storage.front().polygons, Point::new_scale(.8, 0.)));
    CHECK(contains(ring, Point::new_scale(.8, 0.)));
    CHECK(contains(storage.front().polygons, Point::new_scale(1.2, 0.)));
    CHECK(contains(roof.polygons, Point::new_scale(.6, 2.)));
}

TEST_CASE("Organic support keeps a branch in the gap of its first layer that no support outside the gap reaches", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // A model 3 mm square on the bed, its first layer kept 1 mm off it, which the reach of the support crosses in ten
    // layers. A branch stands 0.3 to 0.6 mm from the model, all in the gap, over a foot that goes on out of the gap, or
    // from layer first on, on the model below it. It ends in a roof on layer last, or goes on past the layers that keep
    // off the gap, or merges from layer merged on with a branch outside the gap. Cut by the gap, it would leave the
    // roof over nothing, or start in the air once the reach has crossed the gap: it stays on every layer, and its foot
    // stays in the gap.
    struct Branch { size_t first, last, merged; };
    const size_t num_layers = 16;
    const Branch branch     = GENERATE(Branch{ 0, 15, 16 }, Branch{ 0, 5, 16 }, Branch{ 3, 15, 16 },
        Branch{ 0, 15, 8 });
    CAPTURE(branch.first, branch.last, branch.merged);
    const double gap = 1., rate = 0.1, line_width = 0.2;
    std::vector<SupportGeneratorLayer>     storage(num_layers + 1);
    std::vector<Polygons>                  roofs(num_layers);
    std::vector<SupportGeneratorLayersPtr> roof_layers(num_layers);
    SupportGeneratorLayersPtr              bodies(num_layers, nullptr);
    for (size_t i = 0; i < num_layers; ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = i == 0 ? 0. : 0.1 + 0.04 * double(i - 1);
        layer.print_z  = 0.1 + 0.04 * double(i);
        layer.height   = layer.print_z - layer.bottom_z;
        layer.polygons = { rect(1.2, -3., 1.8, i >= branch.merged ? -.3 : i == 0 && branch.first == 0 ? -.3 : -1.5) };
        if (i > 0 && i >= branch.first && i < branch.merged && (i < branch.last || branch.last + 1 == num_layers))
            layer.polygons.push_back(rect(1.2, -.6, 1.8, -.3));
        bodies[i] = &layer;
    }
    if (branch.last + 1 < num_layers) {
        SupportGeneratorLayer &roof = storage.back();
        roof.polygons = roofs[branch.last] = { rect(1.2, -.6, 1.8, -.3) };
        roof_layers[branch.last].push_back(&roof);
    }
    const Polygons ring = organic_keep_off_first_layer_gap(bodies, roof_layers, roofs, {}, { rect(0., 0., 3., 3.) },
        scaled<coord_t>(gap), scaled<coord_t>(line_width), scaled<coord_t>(rate), scaled<coord_t>(line_width),
        scaled<coord_t>(.04), 0, true);
    const Point inside = Point::new_scale(1.5, -.45);
    for (size_t i = branch.first; i <= branch.last; ++ i) {
        CAPTURE(i);
        CHECK(contains(i == branch.last && branch.last + 1 < num_layers ? storage.back().polygons : storage[i].polygons,
            inside));
        if (i >= branch.merged)
            CHECK(contains(storage[i].polygons, Point::new_scale(1.5, -1.)));
    }
    if (branch.last + 1 < num_layers)
        CHECK(contains(roofs[branch.last], inside));
    // The foot under the branch is told from the gap, which cuts the rest of it.
    CHECK(contains(storage.front().feet_in_gap, inside) == (branch.first == 0));
    CHECK(contains(ring, inside) == (branch.first != 0));
    CHECK_FALSE(contains(storage.front().polygons, Point::new_scale(1.5, -.9)));
    CHECK(contains(ring, Point::new_scale(1.5, -.9)));
}

TEST_CASE("Organic support keeps a body in a passage of the model narrower than the gaps of its first layer", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Two walls of the model on the bed 1.6 mm apart, the first layer kept 1 mm off them, so the gaps fill the passage
    // between them. A body goes 2.5 mm into it from outside. Cut by the gap, its layers would come back into the
    // passage by the reach of the support, 1.3 mm in all, and start in the air past that on the first layer that no
    // longer keeps off the gap: what stands there stays on every layer, down to its foot.
    const size_t num_layers = 16;
    std::vector<SupportGeneratorLayer>     storage(num_layers);
    std::vector<Polygons>                  roofs(num_layers);
    std::vector<SupportGeneratorLayersPtr> roof_layers(num_layers);
    SupportGeneratorLayersPtr              bodies(num_layers, nullptr);
    for (size_t i = 0; i < num_layers; ++ i) {
        storage[i].bottom_z = i == 0 ? 0. : 0.1 + 0.04 * double(i - 1);
        storage[i].print_z  = 0.1 + 0.04 * double(i);
        storage[i].height   = storage[i].print_z - storage[i].bottom_z;
        storage[i].polygons = { rect(-3., -1., 2.5, -.6) };
        bodies[i] = &storage[i];
    }
    const Polygons ring = organic_keep_off_first_layer_gap(bodies, roof_layers, roofs, {},
        { rect(0., 0., 3., 3.), rect(0., -4.6, 3., -1.6) }, scaled<coord_t>(1.), scaled<coord_t>(.2),
        scaled<coord_t>(.1), scaled<coord_t>(.2), scaled<coord_t>(.04), 0, true);
    const Point inside = Point::new_scale(2., -.8);
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(i);
        CHECK(contains(storage[i].polygons, inside));
    }
    CHECK(contains(storage.front().feet_in_gap, inside));
    CHECK_FALSE(contains(ring, inside));
    // Out of the passage the first layer keeps the gap.
    CHECK_FALSE(contains(storage.front().feet_in_gap, Point::new_scale(-2., -.8)));
}

TEST_CASE("Organic bodies over a model top they may not stand on stand on nothing", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Layers 0.02 mm high, a model 4 to 7 by 0 to 3 mm on the first three, and over its top from layer 3 on, islands
    // touching nothing below them, as the bottoms of branches the model cut short leave them: one up to layer 6, one up
    // to a roof over layer 5, one up to the model over layer 4 with no interface between, one leaving the room over the
    // model, one up to the top layer, one a trunk on the bed merges over on layer 5, under a roof there, and one
    // widening by more than the step on layer 4 up to a roof over layer 5. A part over the edge of the model on a
    // sliver narrower than a line and an island in the air, both up to layer 6, and two trunks on the bed. Over a model
    // 12 to 15 mm, two islands 0.08 mm apart on layer 3 that one island joins on layer 4, under a roof on layer 5.
    const bool   model_roots = GENERATE(false, true);
    const double move        = GENERATE(0.11, 0.05);
    // With no trunks, nothing of a layer stands.
    const bool   trunk       = GENERATE(true, false);
    CAPTURE(model_roots, move, trunk);
    const size_t num_layers = 8, top = 3;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers + 1), model(num_layers + 1);
    SupportGeneratorLayersPtr bodies(num_layers + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        Polygons &p = layer.polygons;
        if (trunk) {
            p.push_back(rect(0., 0., 2., 2.));
            p.push_back(i < 5 ? rect(2.5, 2.2, 3.9, 3.) : rect(2.5, 2.2, 4.6, 3.));
        }
        if (i < top)
            p.push_back(rect(8., 0.5, 8.1, 1.5));
        else {
            p.push_back(rect(4.1, 0.05, 4.4, 0.35));
            if (i <= 6) {
                p.push_back(rect(6.5, 0.5, 8.1, 1.5));
                p.push_back(rect(10., 0., 11., 1.));
                p.push_back(rect(4.5, 0.5, 6., 1.5));
            }
            if (i <= 5) {
                p.push_back(rect(4.2, 1.7, 5., 1.95));
                p.push_back(i == top ? rect(5.2, 2.2, 5.8, 2.8) : rect(5.2, 2.2, 6.5, 2.8));
            }
            if (i <= 4) {
                p.push_back(rect(5.3, 1.7, 5.9, 1.95));
                p.push_back(rect(4.1, 2.3, 4.6, 2.9));
            }
            if (i <= 6)
                p.push_back(i == top ? rect(6.6, 0.05, 7.2, 0.35) : rect(7.1, 0.05, 7.8, 0.35));
            if (i == top) {
                p.push_back(rect(12.2, 0.5, 12.8, 1.));
                p.push_back(rect(12.88, 0.5, 13.5, 1.));
            } else if (i == top + 1)
                p.push_back(rect(12.2, 0.5, 13.5, 1.));
        }
        bodies[i] = &layer;
    }
    for (size_t i = 0; i < top; ++ i)
        model[i] = { rect(4., 0., 7., 3.), rect(12., 0., 15., 3.) };
    roofs[6] = { rect(4.2, 1.7, 5., 1.95), rect(5.2, 2.2, 6.5, 2.8) };
    model[5] = { rect(5.3, 1.7, 5.9, 1.95) };
    roofs[5] = { rect(4.1, 2.3, 4.3, 2.9), rect(13., 0.6, 13.4, 0.9) };
    organic_limit_body_growth(bodies, roofs, model, model_roots, scaled<coord_t>(0.22), scaled<coord_t>(move));
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        CHECK(contains(body, Point::new_scale(1., 1.)) == trunk);
        // Where the support may rest on the model, an island stands on it; where it may not, the paths would leave it
        // out, and all that stands on it, also past the room over the model.
        CHECK(contains(body, Point::new_scale(5.5, 1.)) == (model_roots && i >= top && i <= 6));
        if (! model_roots)
            CHECK_FALSE(contains(body, Point::new_scale(7.5, 0.2)));
        CHECK(contains(body, Point::new_scale(6.9, 0.2)) == (model_roots && i == top));
        // One that holds a roof or the model over it is kept: the paths keep it too, the warning telling of its bottom.
        CHECK(contains(body, Point::new_scale(4.6, 1.8)) == (i >= top && i <= 5));
        CHECK(contains(body, Point::new_scale(5.6, 1.8)) == (i >= top && i <= 4));
        // A part over a kept one widens within the step, by the branch angle over the model top.
        if (i == top + 1) {
            CHECK(contains(body, Point::new_scale(5.83, 2.5)));
            CHECK_FALSE(contains(body, Point::new_scale(6.2, 2.5)));
        }
        // So is one going on up past the layers checked, where what is over it is not known.
        CHECK(contains(body, Point::new_scale(4.25, 0.2)) == (i >= top));
        // The trunk merging over a kept island reaches from it as from what it stands on.
        CHECK(contains(body, Point::new_scale(4.3, 2.6)) == (i >= top && (i <= 4 || trunk)));
        if (i == 5)
            CHECK(contains(body, Point::new_scale(4.4, 2.6)) == trunk);
        // A part touching the layer below stands on something, if not on a wall, and is left to the checks.
        CHECK(contains(body, Point::new_scale(6.8, 1.)) == (i >= top && i <= 6));
        // An island in the air over no model top is left to the crumb check.
        CHECK(contains(body, Point::new_scale(10.5, 0.5)) == (i >= top && i <= 6));
        // Two islands one joins going up lie in one column with it, held by the roof over it.
        CHECK(contains(body, Point::new_scale(12.5, 0.75)) == (i >= top && i <= top + 1));
        CHECK(contains(body, Point::new_scale(13.2, 0.75)) == (i >= top && i <= top + 1));
    }
}

TEST_CASE("Organic bodies over a model top keep a part a roof beside it may widen to", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Lines 0.22 mm wide, a model 3 mm square on the first three layers 0.02 mm high, a trunk on the bed beside it, and
    // over the model top on layers 3 and 4 islands standing on nothing: a roof over layer 4 lies 0.03 mm beside one,
    // which a body widening under the roof reaches, half a line and a step, 0.35 mm beside another, which it does not
    // reach, and a millimetre beside a third. A fourth island beside a roof lies under the trunk widening over it on
    // layer 5, which it joins, so it is no top of a body to widen. A fifth lies in the gap round a model wall going up
    // on layers 3 to 5, which holds nothing, and a sixth, on layer 3 only, partly in the gap round another wall, under
    // a ledge of it on layer 4, which it holds. A seventh, on layer 3 only, lies wholly in the gap round a wall that
    // comes out over it as a ledge on layer 4, which holds it where the model with the least gap, which the branches
    // keep, tells the ledge from the wall, and is not told from the wall without it. With the least gap, the wall
    // comes out by 0.35 mm, a ledge, or leans out by 0.05 mm, less than a step, as the walls of the bodies do, which
    // holds nothing. An eighth widens from a narrow tail to an end 0.03 mm beside a roof, and the trunk widening on
    // layer 5 lies over its tail only, not joining it at that end.
    const double move = GENERATE(0.11, 0.05);
    // No model with the least gap, the wall under a ledge, or leaning.
    const int least_gap = GENERATE(0, 1, 2);
    CAPTURE(move, least_gap);
    const size_t num_layers = 7, top = 3;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers + 1), model(num_layers + 1);
    SupportGeneratorLayersPtr bodies(num_layers + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = { rect(10., 0., 12., 2.) };
        if (i >= top && i <= top + 1) {
            layer.polygons.push_back(rect(1., 1., 1.6, 1.6));
            layer.polygons.push_back(rect(1., 2.2, 1.4, 2.6));
            layer.polygons.push_back(rect(1., 0.1, 1.6, 0.6));
            layer.polygons.push_back(rect(2.55, 1., 2.95, 1.6));
            layer.polygons.push_back(rect(2.5, 0.1, 2.9, 0.5));
        }
        if (i == top)
            layer.polygons.push_back(rect(0.2, 2., 0.8, 2.6));
        if (i == top)
            layer.polygons.push_back(rect(1.6, 2.75, 2., 2.95));
        if (i >= top && i <= top + 1)
            layer.polygons.push_back(union_(Polygons{ rect(0.2, 1.2, 0.8, 1.8), rect(0.45, 0.2, 0.55, 1.2) }).front());
        if (i == top + 2)
            layer.polygons = { union_(Polygons{ rect(0.4, 0.15, 1., 0.7), rect(1., 0., 12., 0.7) }).front(),
                rect(10., 0., 12., 2.) };
        bodies[i] = &layer;
    }
    for (size_t i = 0; i < top; ++ i)
        model[i] = { rect(0., 0., 3., 3.) };
    model[top]     = { rect(2.4, 0., 3., 0.6), rect(0., 2., 0.4, 2.6), rect(1.5, 2.7, 2.1, 3.) };
    model[top + 1] = { rect(2.4, 0., 3., 0.6), rect(0., 2., 0.8, 2.6), rect(1.5, 2.4, 2.1, 3.) };
    model[top + 2] = { rect(2.4, 0., 3., 0.6) };
    roofs[top + 2] = { rect(1.63, 1., 2.2, 1.6), rect(2.4, 2.2, 2.9, 2.6), rect(1.63, 0.75, 2.2, 0.9),
        rect(0.83, 1.3, 0.95, 1.7) };
    // The least gap round the wall beside the seventh island, and its ledge over it or the wall leaning out.
    std::vector<Polygons> model_near;
    if (least_gap > 0) {
        model_near = model;
        model_near[top].back()     = rect(1.55, 2.95, 2.05, 3.);
        model_near[top + 1].back() = rect(1.55, least_gap == 1 ? 2.6 : 2.9, 2.05, 3.);
    }
    organic_limit_body_growth(bodies, roofs, model, false, scaled<coord_t>(0.22), scaled<coord_t>(move), true, model_near);
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        CHECK(contains(body, Point::new_scale(1.3, 1.3)) == (i >= top && i <= top + 1));
        CHECK_FALSE(contains(body, Point::new_scale(1.2, 2.4)));
        CHECK_FALSE(contains(body, Point::new_scale(2.75, 1.3)));
        // Nor is the fourth, and the trunk over it does not reach from it.
        CHECK_FALSE(contains(body, Point::new_scale(1.3, 0.35)));
        // Nor the fifth, but the sixth is.
        CHECK_FALSE(contains(body, Point::new_scale(2.7, 0.3)));
        CHECK(contains(body, Point::new_scale(0.6, 2.3)) == (i == top));
        // The seventh is kept under the ledge where the least gap tells it from the wall.
        CHECK(contains(body, Point::new_scale(1.8, 2.8)) == (least_gap == 1 && i == top));
        // The eighth is kept.
        CHECK(contains(body, Point::new_scale(0.5, 1.5)) == (i >= top && i <= top + 1));
    }
}

TEST_CASE("Organic bodies over a model top limit a part on an island and a sliver", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Lines 0.22 mm wide, a model 3.8 by 3 mm on the first three layers 0.02 mm high, a trunk on the bed beside it, a
    // strip on the bed narrower than a line, an island over the model top on layers 3 and 4, under a roof over layer 4
    // which holds it or with no roof, and on layer 5 a part over the island and the strip. Where the island is kept,
    // the part stands on it, the strip printing no wall, and keeps within the step of it, as on any body it stands on,
    // and of the strip where it prints a bead, half a line wide at least, in a hollow body; where it is dropped, the
    // part keeps within the step of the strip only. On layer 6 an island over the middle of the part, under a roof over
    // layer 6: dropped or not, the part leaves it standing on nothing, and it is kept for the roof.
    const double move   = GENERATE(0.11, 0.05);
    const double strip  = GENERATE(0.1, 0.16);
    const bool   held   = GENERATE(true, false);
    const bool   hollow = GENERATE(true, false);
    // With no trunk, nothing of the layer of the part stands.
    const bool   trunk  = GENERATE(true, false);
    CAPTURE(move, strip, held, hollow, trunk);
    const size_t num_layers = 8, top = 3;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers + 1), model(num_layers + 1);
    SupportGeneratorLayersPtr bodies(num_layers + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = { rect(4., 0., 4. + strip, 3.) };
        if (i >= top && i <= top + 1)
            layer.polygons.push_back(rect(2.2, 0.1, 2.8, 0.6));
        if (i == top + 2)
            layer.polygons = { rect(2.2, 0.1, 4. + strip, 0.6), rect(4., 0.6, 4. + strip, 3.) };
        if (trunk)
            layer.polygons.push_back(rect(10., 0., 12., 2.));
        if (i == top + 3)
            layer.polygons.push_back(rect(3.3, 0.2, 3.6, 0.5));
        bodies[i] = &layer;
    }
    for (size_t i = 0; i < top; ++ i)
        model[i] = { rect(0., 0., 3.8, 3.) };
    if (held)
        roofs[top + 2] = { rect(2.2, 0.1, 2.8, 0.6) };
    roofs[top + 4] = { rect(3.3, 0.2, 3.6, 0.5) };
    organic_limit_body_growth(bodies, roofs, model, false, scaled<coord_t>(0.22), scaled<coord_t>(move), hollow);
    const Polygons &body = storage[top + 2].polygons;
    CHECK(contains(body, Point::new_scale(2.5, 0.35)) == held);
    CHECK_FALSE(contains(body, Point::new_scale(3.45, 0.35)));
    CHECK(contains(body, Point::new_scale(4.05, 2.6)) == (strip > 0.11 && hollow));
    CHECK(contains(storage[top + 1].polygons, Point::new_scale(2.5, 0.35)) == held);
    CHECK(contains(storage[top + 3].polygons, Point::new_scale(3.45, 0.35)));
}

TEST_CASE("Organic hollow bodies narrow going up by the step a layer at most", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1), Point::new_scale(x0, y1) });
    };
    // From layer 4 on: a body 2 mm deep narrows to 1 mm, a trunk 4 mm wide splits into two branches 1 mm apart, a body
    // narrows to 1 mm where the model comes within 1.2 mm, a body ends, a body narrows under a roof of its own layer; and
    // a branch leans by 0.05 mm a layer. Lines are 0.22 mm wide: the body ending 2 mm across goes on as a dome of its
    // walls, narrowing by the step a layer until no inside is left between them, and one ending 0.3 mm across, with no
    // inside, stays ended. A body ending 2 mm across under a band of the model from layer 8 on, as a slope over it that
    // asks for no support, keeps its dome clear of the band from the start: it would touch the model with no interface.
    // A body ending 2 mm across on the top layer of bodies gets no dome, the model over it not known, and one ending
    // beside a body going on 0.05 mm off gets none either: kept a line off that body, which would take it in going up,
    // its walls would start over its inside; one ending beside a body 0.1 mm off, which cuts its dome by 0.01 mm, a
    // cut lost in the bead, keeps it. A ring
    // 0.25 mm wide round a hole 2.5 mm across, with no inside, ending, closes as a dome over the hole, narrowing by the
    // step a layer; one round the model stays ended, a dome round the model starting its walls over nothing. A body
    // ending 2 mm across under the model coming in over its edge from layer 10 on, where it has closed by then, keeps
    // its dome whole; one under a shelf of the model over all of it from layer 10 on gets no dome, which would ring the
    // shelf with walls over its inside. A body ending 2 mm across on layer 12 keeps its dome under the model over
    // the top layer of bodies: the dome ends with them, short of it.
    const size_t num_layers = 16, jump = 4;
    const double step = 0.11;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers + 1), model(num_layers + 1);
    SupportGeneratorLayersPtr bodies(num_layers + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        const double lean = 0.05 * double(i);
        layer.polygons = i < jump ?
            union_(Polygons{ rect(0., 0., 4., 2.), rect(10., 0., 14., 2.), rect(20., 0., 24., 2.), rect(30., 0., 32., 2.),
                rect(40., 0., 44., 2.) }) :
            union_(Polygons{ rect(0., 0., 4., 1.), rect(10., 0., 11.5, 2.), rect(12.5, 0., 14., 2.), rect(20., 0., 24., 1.),
                rect(40., 0., 44., 1.) });
        layer.polygons = union_(layer.polygons, Polygons{ rect(50. + lean, 0., 52. + lean, 2.) });
        if (i < jump) {
            layer.polygons = union_(layer.polygons, Polygons{ rect(60., 0., 60.3, 2.), rect(70., 0., 72., 2.),
                rect(90., 0., 92., 2.), rect(120., 0., 122., 2.), rect(130., 0., 132., 2.), rect(140., 0., 142., 2.) });
            for (const double x : { 100., 110. })
                layer.polygons = union_(layer.polygons, diff(Polygons{ rect(x, 0., x + 3., 3.) },
                    Polygons{ rect(x + 0.25, 0.25, x + 2.75, 2.75) }));
        }
        if (i + 1 < num_layers)
            layer.polygons = union_(layer.polygons, Polygons{ rect(80., 0., 82., 2.) });
        layer.polygons = union_(layer.polygons, Polygons{ rect(92.05, 0., 93., 2.), rect(142.1, 0., 143., 2.) });
        if (i < 12)
            layer.polygons = union_(layer.polygons, Polygons{ rect(150., 0., 152., 2.) });
        if (i >= jump)
            model[i] = { rect(20., 1.2, 24., 3.) };
        if (i >= jump + 4)
            model[i].push_back(rect(70.5, 0., 71.5, 2.));
        if (i >= jump)
            model[i].push_back(rect(111.3, 1.3, 111.7, 1.7));
        if (i >= jump + 6) {
            model[i].push_back(rect(119.5, 0., 120.4, 2.));
            model[i].push_back(rect(129.5, -0.5, 132.5, 2.5));
        }
        bodies[i] = &layer;
    }
    roofs[jump] = { rect(40., 1., 44., 2.) };
    model[num_layers] = { rect(150.5, 0.5, 151.5, 1.5) };
    organic_limit_body_shrink(bodies, roofs, model, scaled<coord_t>(step), scaled<coord_t>(0.22));
    CHECK_FALSE(contains(storage[num_layers - 1].polygons, Point::new_scale(81., 1.)));
    CHECK(contains(storage[12].polygons, Point::new_scale(151., 1.)));
    for (size_t i = jump; i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        const double    in   = step * double(i + 1 - jump);
        // The body narrows by the step a layer, its walls each half on the wall below.
        const double edge = std::max(1., 2. - in);
        CHECK(contains(body, Point::new_scale(2., edge - 0.01)));
        CHECK_FALSE(contains(body, Point::new_scale(2., edge + 0.01)));
        // The gap between the branches opens from its ends by the step a layer.
        CHECK_FALSE(contains(body, Point::new_scale(12., in - 0.01)));
        CHECK_FALSE(contains(body, Point::new_scale(12., 2. - in + 0.01)));
        CHECK(contains(body, Point::new_scale(12., 1.)) == (in < 1.));
        // Not into the model, from which it narrows a step a layer.
        const double cut = std::max(1., 1.2 - step * double(i - jump));
        CHECK(contains(body, Point::new_scale(22., cut - 0.01)));
        CHECK_FALSE(contains(body, Point::new_scale(22., cut + 0.01)));
        // A body ending goes on narrowing by the step a layer while an inside, 0.75 of a line in from its outline, is
        // left over the layer below; one with none stays ended. A roof of the layer stands for the body.
        const double dome = 2. - 2. * in;
        CHECK(contains(body, Point::new_scale(31., 1.)) == (dome > 1.5 * 0.22));
        if (dome > 0.)
            CHECK_FALSE(contains(body, Point::new_scale(30. + in - 0.01, 1.)));
        CHECK_FALSE(contains(body, Point::new_scale(60.15, 1.)));
        CHECK_FALSE(contains(body, Point::new_scale(71., 1.)));
        if (i == jump)
            CHECK(contains(body, Point::new_scale(70.3, 1.)));
        // The ring's dome on the top layer of bodies is none, see the body on it.
        const bool ring_dome = 3. - 2. * in > 1.5 * 0.22 && i + 1 < num_layers;
        CHECK(contains(body, Point::new_scale(101.5, 1.5)) == ring_dome);
        if (3. - 2. * in > 0.)
            CHECK_FALSE(contains(body, Point::new_scale(100. + in - 0.01, 1.5)));
        CHECK_FALSE(contains(body, Point::new_scale(110.6, 1.5)));
        if (i == jump)
            CHECK(contains(body, Point::new_scale(120.25, 1.)));
        CHECK_FALSE(contains(body, Point::new_scale(130.3, 1.)));
        CHECK_FALSE(contains(body, Point::new_scale(90.5, 1.)));
        if (i == jump)
            CHECK(contains(body, Point::new_scale(140.5, 1.)));
        CHECK_FALSE(contains(body, Point::new_scale(42., 1.5)));
        // The branch leans within the step.
        CHECK_FALSE(contains(body, Point::new_scale(49.99 + 0.05 * double(i), 1.)));
    }
}

TEST_CASE("Organic hollow bodies narrow by a layer height a layer at fine layers and by half a line at others", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    const auto step = [](const double layer_height, const double line_width, const double angle) {
        return unscaled<double>(organic_wall_step(scaled<coord_t>(layer_height), scaled<coord_t>(line_width),
            scaled<coord_t>(layer_height * std::tan(angle * PI / 180.))));
    };
    // Below a sixth of a line, 45 degrees, or the branch angle where it is steeper.
    CHECK_THAT(step(0.02, 0.22, 40.), Catch::Matchers::WithinAbs(0.02, 1e-6));
    CHECK_THAT(step(0.03, 0.22, 40.), Catch::Matchers::WithinAbs(0.03, 1e-6));
    CHECK_THAT(step(0.02, 0.22, 60.), Catch::Matchers::WithinAbs(0.02 * std::tan(PI / 3.), 1e-6));
    // Half a line at higher layers, at 0.2 mm layers and 0.42 mm lines among them, or the branch angle where it is
    // steeper than half a line a layer.
    CHECK_THAT(step(0.04, 0.22, 40.), Catch::Matchers::WithinAbs(0.11, 1e-6));
    CHECK_THAT(step(0.08, 0.42, 40.), Catch::Matchers::WithinAbs(0.21, 1e-6));
    CHECK_THAT(step(0.2, 0.42, 40.), Catch::Matchers::WithinAbs(0.21, 1e-6));
    CHECK_THAT(step(0.2, 0.42, 60.), Catch::Matchers::WithinAbs(0.2 * std::tan(PI / 3.), 1e-6));
    // Layers a sixth of a line high are not fine.
    CHECK_THAT(step(0.04, 0.24, 40.), Catch::Matchers::WithinAbs(0.12, 1e-6));
    // Fine layers are those lower than a sixth of a line.
    CHECK(organic_fine_layers(scaled<coord_t>(0.02), scaled<coord_t>(0.22)));
    CHECK(organic_fine_layers(scaled<coord_t>(0.03), scaled<coord_t>(0.22)));
    CHECK_FALSE(organic_fine_layers(scaled<coord_t>(0.04), scaled<coord_t>(0.22)));
    CHECK_FALSE(organic_fine_layers(scaled<coord_t>(0.2), scaled<coord_t>(0.42)));
    CHECK_FALSE(organic_fine_layers(scaled<coord_t>(0.04), scaled<coord_t>(0.24)));
}

TEST_CASE("Organic bodies reach a top wider than the layer below from a layer height a layer below it at fine layers", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Layers 0.02 mm, lines 0.22 mm and a branch angle of 40 degrees, a step of a layer height a layer, 45 degrees. A
    // body 2 mm deep, 1 mm deeper from layer 60, which the limit grows into by half a line a layer, 80 degrees; another
    // beside the model up to layer 40, where the support may not rest on it, deeper over the model from there, which
    // the limit grows into by the move a layer, and beside it from layer 60; a ring closed over its hole and 1 mm
    // deeper from layer 60; and an island in the air from layer 70.
    const size_t num_layers = 80, jump = 60;
    const double height = 0.02, line_width = 0.22, step = 0.02;
    const double move = std::tan(40. * M_PI / 180.) * height;
    const Polygons hole{ rect(20.5, 0.5, 22.5, 2.5) };
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        const double depth = i < jump ? 2. : 3.;
        layer.polygons = union_(Polygons{ rect(0., 0., 4., depth), rect(10., 0., 14., i < 40 ? 2. : 3.),
            rect(14., 0., 17., depth) });
        append(layer.polygons, i < jump ? diff(Polygons{ rect(20., 0., 23., 3.) }, hole) :
            Polygons{ rect(20., 0., 23., 4.) });
        if (i >= 70)
            layer.polygons.push_back(rect(6., 0., 7., 1.));
        if (i < 40)
            model[i] = { rect(10., 2., 14., 3.) };
        bodies[i] = &layer;
    }
    organic_limit_body_growth(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(move));
    std::vector<Polygons> before;
    for (const SupportGeneratorLayer &layer : storage)
        before.push_back(layer.polygons);
    organic_reach_tops(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(step));
    // Where the walls stand on the walls below: but over the model, which the wedges keep out of.
    const Polygons shadow{ rect(10., 2., 14., 3.) };
    const Polygons standing = diff(Polygons{ rect(-1., -1., 5., 4.), rect(9., -1., 18., 4.) }, shadow);
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons &after = storage[i].polygons;
        const Polygons  added = diff(after, before[i]);
        // Nothing is taken away, and the walls lean out by the step a layer at most. A corner stands a diagonal of the
        // step out from the corner below, a sliver beyond the step at most.
        CHECK(diff(before[i], after).empty());
        if (i > 0)
            CHECK(opening(diff(intersection(after, standing),
                offset(storage[i - 1].polygons, scaled<float>(step + 0.005))), scaled<float>(0.005)).empty());
        // The tops the limit left within the step of the layer below stay as they are, and low down the bodies too.
        if (i >= jump + 8 || i < 15)
            CHECK(added.empty());
        // Nothing comes down over the model of a layer below, into the hole a top closes over, or under an island in
        // the air.
        CHECK(intersection(added, shadow).empty());
        if (i < jump)
            CHECK(intersection(added, hole).empty());
        if (i < 70)
            CHECK_FALSE(contains(after, Point::new_scale(6.5, 0.5)));
    }
    // The bodies widened from layer 20 or so, a step a layer.
    CHECK(contains(storage[40].polygons, Point::new_scale(2., 2.3)));
    CHECK(contains(storage[50].polygons, Point::new_scale(15.5, 2.5)));
}

TEST_CASE("Organic bodies reach a top from below a line and a half off another body and only where something holds it at fine layers", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Layers 0.02 mm, lines 0.22 mm and a branch angle of 40 degrees. The body of the test above, 1 mm deeper from
    // layer 60, and beside it, up to layer 50, a column a millimetre across 0.6 mm from it, where the wedge going down
    // from the deeper top would come: it keeps a line and a half off the column, and over where it was cut, from layer
    // 50, it grows back from what holds it by the step a layer.
    const size_t num_layers = 80, jump = 60, column_top = 50;
    const double height = 0.02, line_width = 0.22, step = 0.02;
    const double move = std::tan(40. * M_PI / 180.) * height;
    const Polygons column{ rect(1.5, 2.6, 2.5, 3.6) };
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        layer.polygons = { rect(0., 0., 4., i < jump ? 2. : 3.) };
        if (i < column_top)
            append(layer.polygons, column);
        bodies[i] = &layer;
    }
    organic_limit_body_growth(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(move));
    std::vector<Polygons> before;
    for (const SupportGeneratorLayer &layer : storage)
        before.push_back(layer.polygons);
    organic_reach_tops(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(step));
    for (size_t i = 1; i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons added = diff(storage[i].polygons, before[i]);
        CHECK(diff(before[i], storage[i].polygons).empty());
        // What is added stands within the step of what lies below it, a diagonal of the step at a corner.
        CHECK(diff(added, offset(storage[i - 1].polygons, scaled<float>(step + 0.005))).empty());
        if (i < column_top) {
            CHECK(union_ex(storage[i].polygons).size() == 2);
            CHECK(intersection(added, offset(column, scaled<float>(1.5 * line_width - 0.005))).empty());
        }
    }
    // The wedge reached down past the column, and over where it was cut, 0.33 mm off the column up to layer 50, grew
    // back the 0.23 mm to y 2.5 by the step a layer, by layer 62 or so.
    CHECK(contains(storage[40].polygons, Point::new_scale(0.8, 2.3)));
    CHECK(contains(storage[65].polygons, Point::new_scale(2., 2.5)));
}

TEST_CASE("Organic bodies reach a top over the model of the layers below only beside it where the support may not rest on the model at fine layers", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Layers 0.02 mm and lines 0.22 mm, a step of a layer height a layer. A body 2 mm deep beside the model, 0.4 mm
    // off it, up to layer 40, and from layer 70 a top 1 mm deeper over the model's room, as no limit would leave it:
    // the wedge under it keeps out of the model of the layers below, where a body would stand on the model, so it
    // comes down from the room beside the model only and does not creep over the model from where the model ends. The
    // model of one layer alone, low, a few layers under the top or at either end of the layers kept as one, every 16
    // layers here, see organic_reach_tops(), leaves the same room going up.
    const auto model_layers = GENERATE(std::make_pair(size_t(0), size_t(40)), std::make_pair(size_t(5), size_t(6)),
        std::make_pair(size_t(48), size_t(49)), std::make_pair(size_t(63), size_t(64)),
        std::make_pair(size_t(64), size_t(65)), std::make_pair(size_t(65), size_t(66)),
        std::make_pair(size_t(68), size_t(69)));
    CAPTURE(model_layers.first, model_layers.second);
    const size_t num_layers = 80, jump = 70;
    const double height = 0.02, line_width = 0.22, step = 0.02;
    const Polygons shadow{ rect(0., 2.4, 4., 3.) };
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        layer.polygons = { rect(0., 0., 4., i < jump ? 2. : 3.) };
        if (i >= model_layers.first && i < model_layers.second)
            model[i] = shadow;
        bodies[i] = &layer;
    }
    std::vector<Polygons> before;
    for (const SupportGeneratorLayer &layer : storage)
        before.push_back(layer.polygons);
    organic_reach_tops(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(step));
    for (size_t i = 0; i < num_layers; ++ i) {
        CAPTURE(i);
        CHECK(intersection(diff(storage[i].polygons, before[i]), shadow).empty());
    }
    // Beside the model the wedge came down, a step a layer narrower.
    CHECK(contains(storage[69].polygons, Point::new_scale(2., 2.35)));
    CHECK(contains(storage[60].polygons, Point::new_scale(2., 2.15)));
}

TEST_CASE("Organic bodies standing on the model reach a top only from what lies under their lowest layer at fine layers", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Layers 0.02 mm and lines 0.22 mm, a step of a layer height a layer, and the support resting on the model. A body
    // 2 mm deep from layer 20, standing on the model as wide as it, and from layer 30 a top 1 mm deeper: the wedge
    // under the top reaches the lowest layer of the body 0.8 mm beyond the model, where nothing holds it. Standing on
    // the bed from the first layer instead, the wedge reaches it 0.4 mm beyond the body, and the bed holds all of it.
    const size_t first = GENERATE(size_t(20), size_t(0));
    CAPTURE(first);
    const size_t num_layers = 40, jump = 30;
    const double height = 0.02, line_width = 0.22, step = 0.02;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        if (i < first)
            model[i] = { rect(0., 0., 2., 2.) };
        else {
            layer.polygons = { rect(0., 0., 2., i < jump ? 2. : 3.) };
            bodies[i]      = &layer;
        }
    }
    std::vector<Polygons> before;
    for (const SupportGeneratorLayer &layer : storage)
        before.push_back(layer.polygons);
    organic_reach_tops(bodies, roofs, model, true, scaled<coord_t>(line_width), scaled<coord_t>(step));
    // What each layer gains stands within the step of what lies under it, the model under the lowest one.
    for (size_t i = std::max<size_t>(first, 1); i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons &under = i == first ? model[i - 1] : storage[i - 1].polygons;
        CHECK(diff(diff(storage[i].polygons, before[i]), offset(under, scaled<float>(step + 0.005))).empty());
    }
    // Above it the wedge, where it was cut back, grew back from the body by the step a layer.
    CHECK(contains(storage[29].polygons, Point::new_scale(1., 2.1)));
    // On the bed it stays whole.
    if (first == 0)
        CHECK(contains(storage[0].polygons, Point::new_scale(1., 2.3)));
}

TEST_CASE("Organic bodies standing on the model reach a top from the model under them and not from a support blocker at fine layers", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Layers 0.02 mm and lines 0.22 mm, a step of a layer height a layer, and the support resting on the model. A body
    // 2 mm deep from layer 10, and from layer 30 a top 1 mm deeper, beside a support blocker 1.5 mm deep up to layer
    // 24, which the collision holds as it holds the model. The wedge under the top stands on the blocker only where it
    // is model the support may rest on: else it stops over it within the step of the body, as over nothing.
    const bool    real       = GENERATE(false, true);
    const size_t  num_layers = 40, first = 10, blocked = 25, jump = 30;
    const double  height = 0.02, line_width = 0.22, step = 0.02;
    const Polygon blocker = rect(0., 2., 2., 3.5);
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        if (i < blocked)
            model[i] = { blocker };
        if (i >= first) {
            layer.polygons = { rect(0., 0., 2., i < jump ? 2. : 3.) };
            bodies[i]      = &layer;
        }
    }
    const std::function<Polygons(size_t, const BoundingBox &)> model_under = [&](const size_t i, const BoundingBox &) {
        return real && i < blocked ? Polygons{ blocker } : Polygons();
    };
    std::vector<Polygons> before;
    for (const SupportGeneratorLayer &layer : storage)
        before.push_back(layer.polygons);
    organic_reach_tops(bodies, roofs, model, true, scaled<coord_t>(line_width), scaled<coord_t>(step), {}, model_under);
    CAPTURE(real);
    // What each layer gains stands within the step of what lies under it: the body below and the model under that.
    for (size_t i = first + 1; i < num_layers; ++ i) {
        CAPTURE(i);
        Polygons under = storage[i - 1].polygons;
        append(under, model_under(i - 1, BoundingBox()));
        CHECK(diff(diff(storage[i].polygons, before[i]), offset(under, scaled<float>(step + 0.005))).empty());
    }
    CHECK(contains(storage[blocked].polygons, Point::new_scale(1., 2.5)) == real);
}

TEST_CASE("Organic bodies reach a top standing on a strip narrower than a line from a layer height a layer below it at fine layers", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Layers 0.02 mm, lines 0.22 mm and a branch angle of 40 degrees. A strip 1 mm long, a line wide or a little wider,
    // up to layer 40, and over it a body 1 mm wider all around standing on it alone: the limit leaves a body on a strip
    // that prints no wall as it is, and grows one on a wider strip by half a line a layer.
    const double width = GENERATE(0.22, 0.26, 0.3, 0.5);
    CAPTURE(width);
    const size_t num_layers = 70, jump = 40;
    const double height = 0.02, line_width = 0.22, step = 0.02;
    const double move = std::tan(40. * M_PI / 180.) * height;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        layer.polygons = { i < jump ? rect(0., 0., 1., width) : rect(-0.5, -0.5, 1.5, width + 0.5) };
        bodies[i]      = &layer;
    }
    organic_limit_body_growth(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(move));
    std::vector<Polygons> before;
    for (const SupportGeneratorLayer &layer : storage)
        before.push_back(layer.polygons);
    organic_reach_tops(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(step));
    for (size_t i = 1; i < num_layers; ++ i) {
        CAPTURE(i);
        CHECK(diff(before[i], storage[i].polygons).empty());
        // A corner stands a diagonal of the step out from the corner below, a sliver beyond the step at most.
        CHECK(opening(diff(storage[i].polygons, offset(storage[i - 1].polygons, scaled<float>(step + 0.005))),
            scaled<float>(0.005)).empty());
    }
    CHECK(diff(storage.back().polygons, before.back()).empty());
}

TEST_CASE("Organic flares of bodies leaning under a roof gain nothing beyond a layer height of the layer below and stay printed solid at fine layers", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 64);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Layers 0.02 mm, lines 0.22 mm, tips 0.4 mm across and a branch angle of 40 degrees, a step of a layer height a
    // layer. Three tips 6 mm apart, leaning going up by the move a layer, under a strip of roof whose middle between
    // them lies farther than reach from them, with lines along the strip or none known: the flares widen to the
    // widest, and the side the tips lean to by the move and the step a layer, 59 degrees. A wedge under a flare so
    // narrow ends before it reaches the body below: of it only what stands within the step of the layer below is kept.
    const bool lines = GENERATE(false, true);
    CAPTURE(lines);
    const double  height = 0.02, line_width = 0.22, step = 0.02, reach = 0.235;
    const double  move   = std::tan(40. * M_PI / 180.) * height;
    const size_t  num_layers = 45, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(- 0.5 + move * double(roof_layer), -0.2, 13., 0.4) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = height * double(i);
        layer.print_z  = layer.bottom_z + height;
        layer.height   = height;
        for (const double x : { 0., 6., 12. })
            layer.polygons.push_back(disc(x + move * double(i), 0.2));
        bodies[i] = &layer;
    }
    organic_widen_bodies_under_roofs(bodies, roofs, model, {}, true, scaled<coord_t>(line_width), scaled<coord_t>(0.2),
        scaled<coord_t>(move), scaled<coord_t>(reach), lines ? std::vector<double>{ 0. } : std::vector<double>{});
    std::vector<Polygons> before, solid;
    for (const SupportGeneratorLayer &layer : storage) {
        before.push_back(layer.polygons);
        solid.push_back(layer.solid_polygons);
    }
    REQUIRE(diff(before.back(), offset(before.front(), scaled<float>(move * double(roof_layer) + 0.3))).size() > 0);
    organic_reach_tops(bodies, roofs, model, false, scaled<coord_t>(line_width), scaled<coord_t>(step));
    for (size_t i = 0; i < storage.size(); ++ i) {
        CAPTURE(i);
        // Nothing is taken away but what a union drops of points nearly in line, and what is added stands within the
        // step of what lies below it, a diagonal of the step at a corner.
        CHECK(opening(diff(before[i], storage[i].polygons), scaled<float>(0.001)).empty());
        if (i > 0)
            CHECK(opening(diff(diff(storage[i].polygons, before[i]),
                offset(storage[i - 1].polygons, scaled<float>(step + 0.005))), scaled<float>(0.001)).empty());
        // The flares stay printed solid as they were.
        CHECK(diff(storage[i].solid_polygons, solid[i]).empty());
        CHECK(diff(solid[i], storage[i].solid_polygons).empty());
    }
    CHECK(diff(storage.back().polygons, before.back()).empty());
}

TEST_CASE("Organic bodies merged going up narrow down into their trunks by the branch angle", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double y, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 128);
        circle.translate(Point::new_scale(x, y));
        return circle;
    };
    // Two trunks 2 mm across, 1 mm apart, merging going up into a body 5.2 mm across, and going down near the bed into
    // one 3.2 mm across, beside the model 0.6 mm across standing on the bed; and one trunk 5.2 mm across splitting going
    // up into two branches. A branch angle moving a wall by 0.1 mm a layer.
    const Polygons trunks{ disc(0., 0., 1.), disc(3., 0., 1.) };
    const Polygons merged{ disc(1.5, 0., 2.6) };
    const Polygons foot{ disc(1.5, 0., 1.6) };
    const Polygons standing{ disc(1.5, 2., 0.3) };
    const Polygons trunk{ disc(20., 0., 2.6) };
    const Polygons branches{ disc(18.5, 0., 1.), disc(21.5, 0., 1.) };
    const size_t   num_layers = 20, merge_layer = 10;
    const double   move = 0.1;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> model(num_layers + 1);
    SupportGeneratorLayersPtr bodies(num_layers + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = union_(i < 5 ? foot : i < merge_layer ? trunks : merged, i < merge_layer ? trunk : branches);
        if (i < 5)
            model[i] = standing;
        bodies[i] = &layer;
    }
    organic_keep_merged_bodies_whole(bodies, model, scaled<coord_t>(move), scaled<coord_t>(0.4), 0);
    for (size_t i = 0; i < merge_layer; ++ i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        // Under the body the trunks merge into, the body goes on whole, whatever the trunks do below it, narrowing by
        // the branch angle into them: it holds the gap between the trunks while it reaches over it, away from the model
        // standing there, as the model stands under it on a layer below.
        const double radius = 2.6 - move * double(merge_layer - i);
        CHECK(contains(body, Point::new_scale(1.5, 0.05 - radius)));
        CHECK_FALSE(contains(body, Point::new_scale(1.5, - 0.05 - radius)));
        if (radius > 1.)
            CHECK(contains(body, Point::new_scale(1.5, 0.)));
        CHECK(opening(intersection(body, standing), scaled<float>(0.001)).empty());
        CHECK(diff(intersection(body, offset(merged, scaled<float>(1.))), merged).empty());
        // A trunk splitting going up stays as it is.
        CHECK(diff(intersection(body, offset(trunk, scaled<float>(1.))), trunk).empty());
        CHECK(diff(trunk, body).empty());
    }
    for (size_t i = merge_layer; i < num_layers; ++ i)
        CHECK(diff(storage[i].polygons, union_(merged, branches)).empty());
}

TEST_CASE("Organic bodies kept whole going down take along what joins their trunks below", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double left, double right, double half) {
        return Polygon({ Point::new_scale(left, - half), Point::new_scale(right, - half),
            Point::new_scale(right, half), Point::new_scale(left, half) });
    };
    // Two trunks 2 mm by 6 mm, 1 mm apart, merging going up into one body on layer 10. A branch 4 mm long joins the
    // second trunk on layers 7 to 9 only, one body with both trunks there, as the gap between them is kept filled, so
    // the body goes on down with it. A branch angle moving a wall by 0.1 mm a layer.
    const size_t num_layers = 14, merge_layer = 10, branch_layer = 7;
    const double move = 0.1;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    SupportGeneratorLayersPtr          bodies(num_layers + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = i >= merge_layer ? Polygons{ rectangle(0., 5., 3.) } :
            Polygons{ rectangle(0., 2., 3.), rectangle(3., i < branch_layer ? 5. : 9., 3.) };
        bodies[i] = &layer;
    }
    organic_keep_merged_bodies_whole(bodies, std::vector<Polygons>(num_layers + 1), scaled<coord_t>(move),
        scaled<coord_t>(0.4), 0);
    for (size_t i = 0; i < branch_layer; ++ i) {
        CAPTURE(i);
        const double end = 9. - move * double(branch_layer - i);
        CHECK(contains(storage[i].polygons, Point::new_scale(2.5, 0.)));
        CHECK(contains(storage[i].polygons, Point::new_scale(end - 0.05, 0.)));
        CHECK_FALSE(contains(storage[i].polygons, Point::new_scale(end + 0.05, 0.)));
    }
}

TEST_CASE("Organic bodies merged going up stand on their trunks where these lean apart going down", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double y, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 128);
        circle.translate(Point::new_scale(x, y));
        return circle;
    };
    // Two trunks 2 mm across merging going up on layer 35 into a body 5.2 mm across, leaning apart going down by more
    // than the branch angle moves a wall, 0.1 mm a layer, or by less. Kept whole going down, the body narrows by the
    // branch angle away from trunks leaning apart faster, and would end in the air between them a layer above the
    // bed: what of it touches the trunks no more is not kept, and every part of a layer stands on the layer below.
    // Merging on layer 20 instead over trunks leaning apart by 0.3 mm a layer, the body reaches the bed still
    // narrowing, and is kept down to it. Over trunks leaning apart by 0.15 mm a layer down to layer 20 and back by
    // 0.3 mm a layer below it, the body comes apart from them and meets them again, and is kept down to there. Over
    // upright trunks drawing together below layer 6, the body is cut to a step out of what the walls of the layer below
    // go round, and what the cut leaves touching nothing goes as well. On a raft, whose layers hold no bodies, the
    // lowest layer of bodies stands on it as on the bed. Merging on layer 26 over trunks leaning apart by 0.05 mm a
    // layer, the body ends on layer 1 between them, where the first layer grown by 2 mm on the bed holds it. Over
    // square trunks with a corner towards it, stepping 0.6 mm further apart on the bed, the first layer grows round
    // their corners and holds the end no more, though grown with mitred corners it would reach under it.
    const auto [lean, merge_layer, back, raft, expansion, square] =
        GENERATE(table<double, size_t, size_t, bool, double, bool>({
            { 0.05, 35, 0, false, 0., false }, { 0.15, 35, 0, false, 0., false },
            { 0.3, 20, 0, false, 0., false }, { 0.3, 20, 0, true, 0., false },
            { 0.15, 35, 20, false, 0., false }, { 0., 30, 6, false, 0., false },
            { 0.05, 26, 0, false, 2., false }, { 0.05, 26, 0, false, 2., true } }));
    CAPTURE(lean, merge_layer, back, raft, expansion, square);
    const size_t lowest = raft ? 3 : 0;
    const size_t num_layers = 45;
    const double move = 0.1;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> model(num_layers + 1);
    SupportGeneratorLayersPtr bodies(num_layers + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        double off = 1.5 + lean * double(merge_layer > i ? merge_layer - std::max(i, back) : 0);
        if (i < back)
            off -= 0.3 * double(back - i);
        if (square && i == 0)
            off += 0.6;
        auto trunk = [&disc, square = square](double x) {
            if (! square)
                return disc(x, 0., 1.);
            Polygon corner{ Point::new_scale(x - 1., 0.), Point::new_scale(x, - 1.), Point::new_scale(x + 1., 0.),
                            Point::new_scale(x, 1.) };
            return corner;
        };
        layer.polygons = i < merge_layer ? union_(Polygons{ trunk(- off), trunk(off) }) : Polygons{ disc(0., 0., 2.6) };
        bodies[i] = i < lowest ? nullptr : &layer;
    }
    organic_keep_merged_bodies_whole(bodies, model, scaled<coord_t>(move), scaled<coord_t>(0.4),
        scaled<coord_t>(expansion));
    for (size_t i = lowest + 1; i < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons below = i == 1 && expansion > 0. ?
            offset(storage[0].polygons, scaled<float>(expansion), jtRound) : storage[i - 1].polygons;
        for (const ExPolygon &part : union_ex(storage[i].polygons))
            CHECK_FALSE(intersection(to_polygons(part), below).empty());
    }
    if (expansion > 0.)
        CHECK(contains(storage[1].polygons, Point::new_scale(0., 0.)) != square);
    // Right under the body, it is still kept whole, and down to the bed where it reaches it. Only where it stands on
    // nothing but trunks leaning apart faster than it grows out of them going up does the gap between them stay open.
    const bool held_by_leaning_trunks = lean > move && merge_layer == 35 && back == 0;
    CHECK(contains(storage[merge_layer - 1].polygons, Point::new_scale(0., 0.)) != held_by_leaning_trunks);
    if (merge_layer == 20)
        CHECK(contains(storage[lowest].polygons, Point::new_scale(0., 0.)));
    if (back == 20)
        for (size_t i = back - 2; i < merge_layer; ++ i) {
            CAPTURE(i);
            CHECK(contains(storage[i].polygons, Point::new_scale(0., 0.)));
        }
}

TEST_CASE("Organic bodies merged going up add no strip narrower than two lines to the trunks they stand out of",
    "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double y, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 128);
        circle.translate(Point::new_scale(x, y));
        return circle;
    };
    // A body merged going up on layer 6, a triangle 40 degrees across at its apex up, kept whole going down over two
    // trunks 2 mm across: one in the middle of it, and one under its apex, whose top goes down as fast as the apex as
    // the body narrows by the branch angle, 0.06 mm a layer, which moves the apex by less than half a line. Right
    // under the merge the apex stands out of the trunk by tip; lower down, so does the trunk of the layer above,
    // narrowing as the body does, round. Out by 0.25 mm, the apex is narrower than a line of 0.4 mm, and out by 0.6 mm
    // narrower than two, which the walls do not go round: it is not kept. Out by 1.5 mm, it is. Within a line of the
    // trunks, where the body has no sharp corner, what it adds holds a disc two lines across, but for slivers up to
    // two hundredths of a millimetre thick where the apex is cut. The body fills the gap between the trunks either
    // way, and its corners at the base, wide enough, stay sharp.
    const double tip = GENERATE(0.25, 0.6, 1.5);
    CAPTURE(tip);
    const size_t num_layers = 10, merge_layer = 6;
    const double move = 0.06, line_width = 0.4, half_angle = 20. * PI / 180., apex = 6., base = -4.;
    const auto   apex_at = [&](const size_t i) { return apex - move * double(merge_layer - i) / std::sin(half_angle); };
    const double half_base = (apex - base) * std::tan(half_angle);
    const Polygon merged{ Point::new_scale(0., apex), Point::new_scale(- half_base, base),
                          Point::new_scale(half_base, base) };
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> model(num_layers + 1), trunks(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers + 1, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        if (i < merge_layer)
            trunks[i] = union_(Polygons{ disc(0., apex_at(i) - tip - 1., 1.), disc(0., - 2.5, 1.) });
        layer.polygons = i < merge_layer ? trunks[i] : Polygons{ merged };
        bodies[i]      = &layer;
    }
    organic_keep_merged_bodies_whole(bodies, model, scaled<coord_t>(move), scaled<coord_t>(line_width), 0);
    for (size_t i = 0; i < merge_layer; ++ i) {
        CAPTURE(i);
        const Polygons &body = storage[i].polygons;
        const Polygons opened = opening(body, scaled<float>(line_width), jtRound, scaled<double>(0.005));
        CHECK(opening(intersection(diff(diff(body, opened), trunks[i]), offset(trunks[i], scaled<float>(line_width))),
            scaled<float>(0.01)).empty());
        CHECK(contains(body, Point::new_scale(0., 0.)));
        const double base_at = base + move * double(merge_layer - i);
        CHECK(contains(body, Point::new_scale((apex_at(i) - base_at - 0.02) * std::tan(half_angle) - 0.02,
            base_at + 0.02)));
        if (tip > 1.)
            CHECK(contains(body, Point::new_scale(0., apex_at(i) - 0.5 * tip)));
        else if (i + 1 == merge_layer)
            CHECK_FALSE(contains(body, Point::new_scale(0., apex_at(i) - 0.5 * tip)));
    }
}

TEST_CASE("Organic bodies merged going up grow out of what the walls of their trunks go round by the branch angle",
    "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // A body merged going up on layer 16, a triangle 40 degrees across at its apex up, kept whole going down over two
    // upright trunks, the apex 4 mm out of one of them. Narrowing by the branch angle, 0.1 mm a layer, the apex comes
    // down by 0.3 mm a layer, until it stands out of the trunk too little for the walls to go round it. Going up, they
    // go round it by those 0.1 mm further on each layer, as a branch leans, rather than out to the apex at once, over
    // nothing, or by the half a line a bead is held for, which leans so far that it curls up. So they do out of a trunk
    // narrower than two lines all over, which they go round as a bead.
    const double radius = GENERATE(1., 0.3);
    CAPTURE(radius);
    const size_t num_layers = 18, merge_layer = 16;
    const double move = 0.1, line_width = 0.4, half_angle = 20. * PI / 180., apex = radius + 4., base = -5.;
    const double half_base = (apex - base) * std::tan(half_angle);
    const auto   disc      = [](double y, double r) {
        Polygon circle = make_circle_num_segments(scale_(r), 128);
        circle.translate(Point::new_scale(0., y));
        return circle;
    };
    const Polygons trunks = union_(Polygons{ disc(0., radius), disc(-3.5, 1.) });
    const Polygons merged{ Polygon{ Point::new_scale(0., apex), Point::new_scale(- half_base, base),
                                    Point::new_scale(half_base, base) } };
    std::vector<SupportGeneratorLayer> storage(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = i < merge_layer ? trunks : merged;
        bodies[i]      = &layer;
    }
    organic_keep_merged_bodies_whole(bodies, std::vector<Polygons>(num_layers), scaled<coord_t>(move),
        scaled<coord_t>(line_width), 0);
    for (size_t i = 1; i < merge_layer; ++ i) {
        CAPTURE(i);
        // The trunks as they are, and a step out of what of each part of the layer below the walls go round.
        Polygons held = offset(trunks, scaled<float>(0.01));
        for (const ExPolygon &part : union_ex(storage[i - 1].polygons)) {
            const Polygons shape = to_polygons(part);
            Polygons       wide  = opening(shape, scaled<float>(line_width));
            if (wide.empty())
                wide = opening(shape, scaled<float>(0.5 * line_width));
            append(held, offset(intersection(wide, shape), scaled<float>(move + 0.01)));
        }
        CHECK(opening(diff(storage[i].polygons, union_(held)), scaled<float>(0.005)).empty());
    }
    // Right under the merge it stands out by over two lines, and at the bed not at all.
    CHECK(contains(storage[merge_layer - 1].polygons, Point::new_scale(0., radius + 2. * line_width)));
    CHECK_FALSE(contains(storage[0].polygons, Point::new_scale(0., radius + 0.05)));
}

TEST_CASE("Organic bodies merged going up keep the sharp corners the walls of the layer below go round",
    "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // A body merged going up on layer 6, a triangle 60 degrees across at its apex up, kept whole going down to the bed
    // over two upright trunks. Narrowing by the branch angle, half a line a layer, the apex comes down by twice that a
    // layer, and stands out of the trunk far enough on the bed for the walls to go round it. So they do on every layer
    // up to the merge: growing by the branch angle from the layer below, the corner comes out to its point.
    const size_t num_layers = 8, merge_layer = 6;
    const double move = 0.2, line_width = 0.4, half_angle = 30. * PI / 180., apex = 6., base = -8.;
    const double half_base = (apex - base) * std::tan(half_angle);
    const auto   disc      = [](double y, double r) {
        Polygon circle = make_circle_num_segments(scale_(r), 128);
        circle.translate(Point::new_scale(0., y));
        return circle;
    };
    const Polygons trunks = union_(Polygons{ disc(0., 1.), disc(-3.5, 1.) });
    const Polygons merged{ Polygon{ Point::new_scale(0., apex), Point::new_scale(- half_base, base),
                                    Point::new_scale(half_base, base) } };
    std::vector<SupportGeneratorLayer> storage(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = 0.02 * double(i);
        layer.print_z  = layer.bottom_z + 0.02;
        layer.height   = 0.02;
        layer.polygons = i < merge_layer ? trunks : merged;
        bodies[i]      = &layer;
    }
    organic_keep_merged_bodies_whole(bodies, std::vector<Polygons>(num_layers), scaled<coord_t>(move),
        scaled<coord_t>(line_width), 0);
    for (size_t i = 0; i < merge_layer; ++ i) {
        CAPTURE(i);
        const double apex_at = apex - move * double(merge_layer - i) / std::sin(half_angle);
        CHECK(contains(storage[i].polygons, Point::new_scale(0., apex_at - 0.03)));
        CHECK_FALSE(contains(storage[i].polygons, Point::new_scale(0., apex_at + 0.03)));
    }
}

TEST_CASE("Organic hollow bodies limited in growing and shrinking side by side come out as limited one after another", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Two trunks merging on layer 10 into a body kept whole down over them; two more leaning apart going down faster
    // than the body over them narrows, so that what is kept of it ends in the air between them and is dropped; a body
    // widening on layer 5 and narrowing on layer 13, both by more than a step, and one narrow on layer 2 alone. Over
    // the top of a model 3 layers high the support may not rest on, with islands there: one up to layer 6, which is
    // dropped, and one up to a roof over layer 7, which is kept, so that the layers from it up are limited in growth
    // once more, as they were before anything narrowed them.
    const bool    islands    = GENERATE(false, true);
    // What the branch angle moves a wall by, less than half a line or more.
    const double  move_mm    = GENERATE(0.05, 0.15);
    CAPTURE(islands, move_mm);
    const size_t  num_layers = 18;
    const coord_t width      = scaled<coord_t>(0.22);
    const coord_t move       = scaled<coord_t>(move_mm);
    const coord_t step       = scaled<coord_t>(0.08);
    std::vector<Polygons> roofs(num_layers + 1), model(num_layers + 1);
    for (size_t i = 0; i < 3; ++ i)
        model[i] = { rect(20., 0., 24., 3.) };
    roofs[8] = { rect(22.5, 0.5, 23.5, 1.5) };
    const auto limited = [&](const std::function<void(SupportGeneratorLayersPtr &)> &limit) {
        std::vector<SupportGeneratorLayer> storage(num_layers);
        SupportGeneratorLayersPtr          bodies(num_layers + 1, nullptr);
        for (size_t i = 0; i < num_layers; ++ i) {
            SupportGeneratorLayer &layer = storage[i];
            layer.bottom_z = 0.02 * double(i);
            layer.print_z  = layer.bottom_z + 0.02;
            layer.height   = 0.02;
            layer.polygons = i < 10 ? Polygons{ rect(0., 0., 2., 2.), rect(3., 0., 5., 2.) } :
                Polygons{ rect(0., 0., 5., 2.) };
            const double apart = i < 10 ? 0.3 * double(10 - i) : 0.;
            append(layer.polygons, i < 10 ? Polygons{ rect(- apart, 5., 2. - apart, 7.),
                rect(3. + apart, 5., 5. + apart, 7.) } : Polygons{ rect(0., 5., 5., 7.) });
            layer.polygons.push_back(i < 5 || i >= 13 ? rect(10., 0., 12., 2.) : rect(10., 0., 14., 2.));
            layer.polygons.push_back(i == 2 ? rect(30., 0., 31., 2.) : rect(30., 0., 32., 2.));
            if (islands && i >= 3 && i <= 6)
                layer.polygons.push_back(rect(20.5, 0.5, 21.5, 1.5));
            if (islands && i >= 3 && i <= 7)
                layer.polygons.push_back(rect(22.5, 0.5, 23.5, 1.5));
            bodies[i] = &layer;
        }
        limit(bodies);
        std::vector<Polygons> out;
        for (SupportGeneratorLayer &layer : storage)
            out.push_back(std::move(layer.polygons));
        return out;
    };
    // One after another, without the one of them named by skipped.
    const auto in_turn = [&](const size_t skipped) {
        return limited([&](SupportGeneratorLayersPtr &bodies) {
            if (skipped != 1)
                organic_keep_merged_bodies_whole(bodies, model, std::min(move, width / 2), width, 0);
            if (skipped != 2)
                organic_limit_body_growth(bodies, roofs, model, false, width, move);
            if (skipped != 3)
                organic_limit_body_shrink(bodies, roofs, model, step, width);
        });
    };
    const std::vector<Polygons> side_by_side = limited([&](SupportGeneratorLayersPtr &bodies) {
        organic_limit_hollow_bodies(bodies, roofs, model, false, width, move, step, 0);
    });
    CHECK(side_by_side == in_turn(0));
    // Each of them tells here.
    for (const size_t skipped : { 1, 2, 3 }) {
        CAPTURE(skipped);
        CHECK(side_by_side != in_turn(skipped));
    }
    CHECK_FALSE(contains(side_by_side[5], Point::new_scale(21., 1.)));
    CHECK(contains(side_by_side[5], Point::new_scale(23., 1.)) == islands);
}

// Whether passes ends without an error in a loop in parallel that is stopped, which stops the loops in it from the
// start: what it does outside of them still goes on.
static bool ends_in_stopped_loop(const std::function<void()> &passes)
{
    bool                    failed = false;
    tbb::task_group_context context;
    tbb::parallel_for(0, 1, [&](int) {
        context.cancel_group_execution();
        try {
            passes();
        } catch (...) {
            failed = true;
        }
    }, context);
    return ! failed;
}

TEST_CASE("Organic bodies kept whole while the holes below are filled come out as kept whole after that", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rect = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) });
    };
    // Two trunks merging on layer 24, 0.6 mm apart, but 0.3 mm below layer 18, narrower than two lines: the trunks
    // above do not cover that, but the body kept whole between them does. One has a hole, which is filled, as the body
    // above covers it. The model on the bed beside them keeps 0.5 mm off the first layer, a gap the layers above cross
    // in ten, slower than a body may grow: it cuts the trunks there, and what is kept whole between them on all the
    // layers. Of the other two trunks, merging as well, one wider at its foot, the feet lie all in that gap: they stay,
    // and the gap goes round them. Or the first layer has no body at first, and gets one once its gap is cut, and with
    // it more of the model, between the trunks.
    enum class First { Cut, Kept, Late };
    const First  first      = GENERATE(First::Cut, First::Kept, First::Late);
    // By as many threads as there are, or one, which goes from layer to layer in its own order.
    const int    threads    = GENERATE(int(tbb::task_arena::automatic), 1);
    CAPTURE(int(first), threads);
    const size_t   num_layers = 30, merged = 24, narrow = 18;
    const double   height     = 0.04;
    const coord_t  width = scaled<coord_t>(0.2), move = scaled<coord_t>(0.02), rate = scaled<coord_t>(0.05);
    const coord_t  gap   = scaled<coord_t>(0.5);
    const Polygons first_model{ rect(0., 2.2, 5., 3.5), rect(10., 2.2, 15., 3.5) };
    // Whether the filling alone fills the hole, as the limits after it would do too.
    bool           filled = false;
    const auto limited = [&](const bool following, const std::function<void()> &throw_on_cancel) {
        std::vector<SupportGeneratorLayer>     storage(num_layers);
        std::vector<SupportGeneratorLayersPtr> roof_layers(num_layers + 1);
        std::vector<Polygons>                  roofs(num_layers + 1), model(num_layers + 1);
        SupportGeneratorLayersPtr              bodies(num_layers + 1, nullptr);
        for (size_t i = 0; i < num_layers; ++ i) {
            SupportGeneratorLayer &layer = storage[i];
            layer.bottom_z = height * double(i);
            layer.print_z  = layer.bottom_z + height;
            layer.height   = height;
            Polygon hole   = rect(0.5, 0.5, 1.2, 1.2);
            hole.reverse();
            layer.polygons = i >= merged ? Polygons{ rect(0., 0., 5., 2.) } :
                Polygons{ rect(0., 0., 2., 2.), hole, rect(i < narrow ? 2.3 : 2.6, 0., 5., 2.) };
            if (first == First::Kept)
                append(layer.polygons, i < merged ? Polygons{ rect(10., 1.72, i < narrow ? 12. : 11., 2.18),
                    rect(13., 1.72, 15., 2.18) } : Polygons{ rect(10., 1.72, 15., 2.18) });
            if (i < 4)
                model[i] = first_model;
            bodies[i] = &layer;
        }
        if (first == First::Late) {
            bodies.front() = nullptr;
            model.front().clear();
        }
        std::optional<OrganicWholeBodies> whole;
        if (following) {
            whole.emplace(bodies, organic_whole_move(move, width), width, throw_on_cancel);
            organic_fill_covered_holes(bodies, model, width, true, {},
                [&] { whole->start(model, first_model, gap, rate); }, [&](const size_t i) { whole->go_down_to(i); });
        } else {
            organic_fill_covered_holes(bodies, model, width, true);
            filled = contains(storage[narrow].polygons, Point::new_scale(0.85, 0.85));
        }
        append(model.front(), organic_keep_off_first_layer_gap(bodies, roof_layers, roofs, {}, first_model, gap, width,
            rate, width, scaled<coord_t>(height), 0, true));
        if (first == First::Late) {
            bodies.front() = &storage.front();
            append(model.front(), Polygons{ rect(2., 0., 2.6, 0.3) });
        }
        organic_limit_hollow_bodies(bodies, roofs, model, true, width, move, width / 2, 0, {}, {}, {},
            whole ? &*whole : nullptr);
        // The layers and the feet kept in the gap.
        std::vector<Polygons> out;
        for (SupportGeneratorLayer &layer : storage)
            out.push_back(std::move(layer.polygons));
        out.push_back(std::move(storage.front().feet_in_gap));
        return out;
    };
    std::vector<Polygons> after, beside;
    std::atomic<size_t>   asked = 0;
    bool                  ends  = false;
    tbb::task_arena(threads).execute([&] {
        after  = limited(false, {});
        beside = limited(true, [&asked] { ++ asked; });
        ends   = ends_in_stopped_loop([&] { limited(true, {}); });
    });
    CHECK(beside == after);
    CHECK(ends);
    // It goes over the model of all the layers and down over them, and starts again only where the first layer comes
    // out otherwise than told at the start.
    CAPTURE(asked.load());
    CHECK((asked == 2 * num_layers + 1) == (first == First::Cut));
    CHECK(after.back().empty() == (first != First::Kept));
    // The hole is filled, and the body kept whole between the trunks but for the gap of the first layer, with nothing
    // else between them.
    CHECK(filled);
    CHECK_FALSE(contains(after[narrow - 1], Point::new_scale(2.15, 0.05)));
    const Polygons &body = after[narrow];
    CHECK(contains(body, Point::new_scale(2.3, 1.)));
    CHECK_FALSE(contains(body, Point::new_scale(2.3, 1.75)));
    CHECK(contains(body, Point::new_scale(2.3, 0.2)) == (first != First::Late));
}

TEST_CASE("Organic passes over the bodies stop at the next layer when the slicing is cancelled",
    "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Each pass goes over a stack of bodies layer by layer, once or more, and asks at every layer whether to stop: at
    // thin layers a pass takes seconds, and the GUI waits for the slicing to stop.
    const size_t  num_layers = 5;
    const coord_t width      = scaled<coord_t>(0.22);
    const coord_t move       = scaled<coord_t>(0.01);
    using Cancel = std::function<void()>;
    using Pass   = std::function<void(SupportGeneratorLayersPtr &, const std::vector<Polygons> &, const Cancel &)>;
    struct PassOver
    {
        std::string name;
        // How often it asks at least.
        size_t      asks;
        Pass        run;
        // The layers are gone over at once, so several may ask before the first of them stops.
        bool        at_once = false;
    };
    const std::vector<PassOver> passes{
        // It goes over all the layers at once, then over each of them going down.
        { "fill covered holes", 2 * num_layers,
            [&](SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &none, const Cancel &cancel) {
                organic_fill_covered_holes(bodies, none, width, true, cancel); }, true },
        // The second of them going over the model of the layers first, then down behind the filling.
        { "fill covered holes and keep merged bodies whole", 4 * num_layers,
            [&](SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &none, const Cancel &cancel) {
                OrganicWholeBodies whole(bodies, move, width, cancel);
                organic_fill_covered_holes(bodies, none, width, true, cancel, [&] { whole.start(none); },
                    [&whole](const size_t i) { whole.go_down_to(i); });
                whole.finish(none); }, true },
        { "keep merged bodies whole", 3 * num_layers,
            [&](SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &none, const Cancel &cancel) {
                organic_keep_merged_bodies_whole(bodies, none, move, width, 0, cancel); } },
        { "limit body growth", num_layers,
            [&](SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &none, const Cancel &cancel) {
                organic_limit_body_growth(bodies, none, none, false, width, move, true, {}, cancel); } },
        { "limit body shrink", num_layers,
            [&](SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &none, const Cancel &cancel) {
                organic_limit_body_shrink(bodies, none, none, width / 2, width, cancel); } },
        { "limit hollow bodies", 3 * num_layers,
            [&](SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &none, const Cancel &cancel) {
                organic_limit_hollow_bodies(bodies, none, none, false, width, move, width / 2, 0, {}, cancel); } },
        // It goes over all the layers at once, then down from a top wider than the layer below it, and up again over
        // the layers it adds to, all but that.
        { "reach tops", 3 * num_layers - 1,
            [&](SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &none, const Cancel &cancel) {
                bodies[num_layers - 1]->polygons = { make_circle_num_segments(scale_(2.1), 64) };
                organic_reach_tops(bodies, none, none, false, width, move, cancel); }, true },
    };
    const auto run = [&](const PassOver &pass, const Cancel &cancel) {
        std::vector<SupportGeneratorLayer> storage(num_layers);
        SupportGeneratorLayersPtr          bodies(num_layers + 1, nullptr);
        for (size_t i = 0; i < num_layers; ++ i) {
            storage[i].bottom_z = 0.02 * double(i);
            storage[i].print_z  = 0.02 * double(i + 1);
            storage[i].height   = 0.02;
            storage[i].polygons = { make_circle_num_segments(scale_(2.), 64) };
            bodies[i]           = &storage[i];
        }
        pass.run(bodies, std::vector<Polygons>(bodies.size()), cancel);
    };
    for (const PassOver &pass : passes) {
        CAPTURE(pass.name);
        std::atomic<size_t> asked = 0;
        run(pass, [&asked] { ++ asked; });
        const size_t asks = asked;
        CHECK(asks >= pass.asks);
        // It stops at whichever request it is told to, also from a layer limited side by side with others.
        for (size_t at = 1; at <= asks; ++ at) {
            CAPTURE(at);
            asked = 0;
            const Cancel cancel = [&asked, at] { if (++ asked == at) throw CanceledException(); };
            CHECK_THROWS_AS(run(pass, cancel), CanceledException);
            if (! pass.at_once)
                CHECK(asked == at);
        }
    }
}

TEST_CASE("Organic trees inside hollow bodies stop when the slicing is cancelled", "[TreeSupport][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    TreeSupportSettings settings;
    settings.support_line_width         = scaled<coord_t>(0.22);
    settings.layer_height               = scaled<coord_t>(0.02);
    settings.min_radius                 = scaled<coord_t>(0.4);
    settings.maximum_move_distance      = scaled<coord_t>(0.01);
    settings.maximum_move_distance_slow = scaled<coord_t>(0.01);
    SupportGeneratorLayer layer;
    layer.print_z  = 0.02;
    layer.height   = 0.02;
    layer.polygons = { make_circle_num_segments(scale_(5.), 64) };
    SupportGeneratorLayersPtr bodies{ &layer };
    const std::vector<Polygons> roofs(1), model(1);
    const auto grow = [&] {
        organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(0.235), settings.support_line_width,
            {}, [] { throw CanceledException(); });
    };
    CHECK_THROWS_AS(grow(), CanceledException);
}

// Many bodies of a wide support side by side: the passes over the bodies look at each of them side by side with the
// others, and by what lies near it only. Lines 0.4 mm wide, layers 0.2 mm, tips 0.8 mm across, a branch angle of 40
// degrees. The bodies stand at the places of a grid, 14 mm apart.
namespace many_bodies {

using namespace Slic3r;

constexpr double line_width = 0.4, layer_height = 0.2;
constexpr size_t count = 20, num_layers = 24, roof_layer = num_layers - 1;

static coord_t branch_move() { return scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height); }

static Slic3r::TreeSupport3D::TreeSupportSettings tree_settings()
{
    Slic3r::TreeSupport3D::TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = branch_move();
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    return settings;
}

static Vec2d place(const size_t k) { return Vec2d(14. * double(k % 5), 14. * double(k / 5)); }

static Polygon rectangle(const size_t k, const double x, const double y, const double size_x, const double size_y)
{
    const Vec2d low = place(k) + Vec2d(x, y), high = low + Vec2d(size_x, size_y);
    return Polygon({ Point::new_scale(low.x(), low.y()), Point::new_scale(high.x(), low.y()),
        Point::new_scale(high.x(), high.y()), Point::new_scale(low.x(), high.y()) });
}

static Polygon disc(const size_t k, const double x, const double y, const double radius)
{
    Polygon circle = make_circle_num_segments(scale_(radius), 48);
    circle.translate(Point::new_scale(place(k).x() + x, place(k).y() + y));
    return circle;
}

struct Layers {
    std::vector<Polygons> bodies, solid, roofs, model;
    Layers() : bodies(num_layers), solid(num_layers), roofs(num_layers), model(num_layers) {}
};

using Add    = std::function<void(Layers &, size_t)>;
using Passes = std::function<void(SupportGeneratorLayersPtr &, const Layers &)>;

// The layers of the places given, as the passes leave them.
static std::vector<SupportGeneratorLayer> run(const Add &add, const Passes &passes, const size_t first,
    const size_t last)
{
    Layers from;
    for (size_t k = first; k < last; ++ k)
        add(from, k);
    std::vector<SupportGeneratorLayer> layers(roof_layer);
    SupportGeneratorLayersPtr          bodies(num_layers, nullptr);
    for (size_t i = 0; i < roof_layer; ++ i) {
        layers[i].bottom_z       = layer_height * double(i);
        layers[i].print_z        = layers[i].bottom_z + layer_height;
        layers[i].height         = layer_height;
        layers[i].polygons       = from.bodies[i];
        layers[i].solid_polygons = from.solid[i];
        bodies[i]                = &layers[i];
    }
    passes(bodies, from);
    return layers;
}

// Whether the passes leave of all the bodies together what they leave of those of each place alone, widened if told.
// tips tells the layer the trees of a place start on, if any: they lie there as they do alone, and each tree stands on
// the layer below, on another or on a wall. Which of the trees going down merge first may differ: many stand as far
// apart.
static void check(const Add &add, const Passes &passes, const std::function<std::optional<size_t>(size_t)> &tips,
    const bool widened)
{
    // organic_limit_hollow_bodies() goes over the layers outside of the loops in parallel, so it still does when these
    // are stopped.
    CHECK(ends_in_stopped_loop([&] { run(add, passes, 0, count); }));
    const std::vector<SupportGeneratorLayer> together = run(add, passes, 0, count);
    // The trees and the walls of each layer under trees.
    std::vector<Polygons>                    holding(roof_layer);
    for (size_t i = 0; i + 1 < roof_layer; ++ i)
        if (! together[i + 1].inner_trees.empty()) {
            holding[i] = diff(together[i].polygons, offset(together[i].polygons, - scaled<float>(line_width)));
            append(holding[i], together[i].inner_trees);
        }
    for (size_t k = 0; k < count; ++ k) {
        const std::vector<SupportGeneratorLayer> alone = run(add, passes, k, k + 1);
        const std::optional<size_t>              top   = tips(k);
        Layers                                   before;
        add(before, k);
        const Vec2d    at = place(k);
        const Polygons cell{ Polygon({ Point::new_scale(at.x() - 2., at.y() - 2.),
            Point::new_scale(at.x() + 11., at.y() - 2.), Point::new_scale(at.x() + 11., at.y() + 11.),
            Point::new_scale(at.x() - 2., at.y() + 11.) }) };
        const auto differs = [&cell](const Polygons &wide, const Polygons &single) {
            const Polygons here = intersection(wide, cell);
            return unscaled(unscaled(area(diff(here, single)) + area(diff(single, here))));
        };
        bool wider = false;
        for (size_t i = 0; i < roof_layer; ++ i) {
            const SupportGeneratorLayer &wide = together[i], &single = alone[i];
            CAPTURE(k, i);
            CHECK(differs(wide.solid_polygons, single.solid_polygons) < 0.001);
            CHECK(differs(wide.solid_slivers.value_or(Polygons()), single.solid_slivers.value_or(Polygons())) < 0.001);
            const Polygons trees = intersection(wide.inner_trees, cell);
            if (! top.has_value() || i > *top)
                CHECK(trees.empty());
            else if (i == *top) {
                CHECK_FALSE(trees.empty());
                CHECK(differs(wide.inner_trees, single.inner_trees) < 0.001);
            }
            // The first layer holds the feet of the trees too.
            if (i > 0) {
                CHECK(differs(wide.polygons, single.polygons) < 0.001);
                const ExPolygons standing = union_ex(trees);
                CHECK(std::none_of(standing.begin(), standing.end(), [&below = holding[i - 1]](const ExPolygon &tree) {
                    return intersection(to_polygons(tree), below).empty(); }));
            }
            wider |= ! diff(single.polygons, offset(before.bodies[i], scaled<float>(0.1))).empty();
        }
        CAPTURE(k);
        if (widened)
            CHECK(wider);
    }
}

} // namespace many_bodies

TEST_CASE("Organic hollow bodies are limited and get their trees side by side as each of them alone", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    using namespace many_bodies;
    const TreeSupportSettings settings = tree_settings();
    const std::vector<double> angles{ PI / 4. };
    // Not limited, a body stepping in leaves its walls over nothing.
    const bool limited = GENERATE(true, false);
    CAPTURE(limited);
    // The bodies of a place are a little larger than those of the places before it.
    const auto add = [](Layers &to, const size_t k) {
        const double size = 5. + 0.25 * double(k);
        for (size_t i = 0; i < roof_layer; ++ i) {
            const double above = double(i) - 12.;
            switch (k % 4) {
            case 0: // Under a roof over its inside, with the model through it.
                to.bodies[i].push_back(rectangle(k, 0., 0., size, size));
                to.model[i].push_back(rectangle(k, 2., 2., 0.6, 0.6));
                to.bodies[i] = diff(to.bodies[i], Polygons{ rectangle(k, 1.8, 1.8, 1., 1.) });
                break;
            case 1: // Two branches merging, which end below the roofs.
                if (i < 19)
                    append(to.bodies[i], union_(Polygons{ disc(k, size / 2. + std::min(0., 0.12 * above), 3., 1.2),
                        disc(k, size / 2. + std::max(0., - 0.12 * above), 3., 1.2) }));
                break;
            case 2: // Stepping in halfway up, so that the walls above stand over the inside, a part of it solid.
                to.bodies[i].push_back(i < 12 ? rectangle(k, 0., 0., size, size) :
                    rectangle(k, 1.5, 1.5, size - 3., size - 3.));
                to.solid[i].push_back(rectangle(k, 1.8, 1.8, 0.9, size - 3.6));
                to.solid[i].push_back(rectangle(k, size - 2.4, 1.8, 0.1, 1.));
                break;
            case 3: // Two bodies under one roof.
                to.bodies[i].push_back(rectangle(k, 0., 0., size / 2. - 0.3, size));
                to.bodies[i].push_back(rectangle(k, size / 2., 0., size / 2., size));
                break;
            }
        }
        if (k % 4 == 0 || k % 4 == 3)
            to.roofs[roof_layer].push_back(rectangle(k, 0.5, 0.5, size - 1., size - 1.));
    };
    const auto passes = [&](SupportGeneratorLayersPtr &bodies, const Layers &from) {
        const coord_t width = settings.support_line_width;
        if (limited)
            organic_limit_hollow_bodies(bodies, from.roofs, from.model, false, width, branch_move(), width / 2, 0);
        organic_grow_trees_inside_hollow_bodies(bodies, from.roofs, from.model, settings, scaled<coord_t>(0.8), width,
            angles);
    };
    check(add, passes, [limited](const size_t k) -> std::optional<size_t> {
        if (k % 4 == 0 || k % 4 == 3)
            return roof_layer - 1;
        return k % 4 == 2 && ! limited ? std::optional<size_t>(11) : std::nullopt;
    }, false);
}

TEST_CASE("Organic bodies under many roofs of a layer widen side by side as those under each roof alone", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    using namespace many_bodies;
    // The bodies of all the roofs of a layer widen by the same steps, so the places are alike: tips under a strip of
    // roof with the model between two of them, and tips beside a wide body under one roof.
    const auto add = [](Layers &to, const size_t k) {
        for (size_t i = 0; i < roof_layer; ++ i) {
            for (const double x : { 0.5, 2.2, 3.9 })
                to.bodies[i].push_back(disc(k, x, 1., 0.4));
            to.model[i].push_back(rectangle(k, 1.3, 0.2, 0.1, 1.6));
            to.bodies[i].push_back(rectangle(k, 0., 4., 3., 5.));
            for (const double y : { 4.5, 6.2, 7.9 })
                to.bodies[i].push_back(disc(k, 4.7, y, 0.4));
        }
        to.roofs[roof_layer].push_back(rectangle(k, 0.1, 0.6, 4.2, 0.8));
        to.roofs[roof_layer].push_back(rectangle(k, 0.5, 4.2, 4.6, 4.5));
    };
    const std::vector<double> angles = GENERATE(std::vector<double>{ PI / 4. }, std::vector<double>{});
    CAPTURE(angles.size());
    check(add, [&angles](SupportGeneratorLayersPtr &bodies, const Layers &from) {
        organic_widen_bodies_under_roofs(bodies, from.roofs, from.model, {}, true, scaled<coord_t>(line_width),
            scaled<coord_t>(0.4), branch_move(), scaled<coord_t>(0.8), angles);
    }, [](size_t) { return std::nullopt; }, true);
}

TEST_CASE("Organic trees grow round a solid part under a wider one in each of the hollow bodies side by side", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    using namespace many_bodies;
    // The middle of the upper solid part of each body lies on the lower one, and nothing holds the rest of it.
    const TreeSupportSettings settings = tree_settings();
    const auto                layers   = run([](Layers &to, const size_t k) {
        for (const double x : { 0., 9.6 }) {
            for (Polygons &bodies : to.bodies)
                bodies.push_back(rectangle(k, x, 0., 6., 6.));
            to.solid[roof_layer - 1].push_back(rectangle(k, x + 1., 1., 4., 4.));
            to.solid[roof_layer - 2].push_back(rectangle(k, x + 2.4, 2.4, 1.2, 1.2));
        }
    }, [&settings](SupportGeneratorLayersPtr &bodies, const Layers &from) {
        organic_grow_trees_inside_hollow_bodies(bodies, from.roofs, from.model, settings, scaled<coord_t>(0.8),
            settings.support_line_width);
    }, 0, 1);
    for (const double x : { 0., 9.6 }) {
        CAPTURE(x);
        CHECK_FALSE(intersection(layers[roof_layer - 2].inner_trees, Polygons{ rectangle(0, x, 0., 6., 6.) }).empty());
    }
}

TEST_CASE("Organic inner trees tell the slivers of the solid parts beside the end of a body too", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    using namespace many_bodies;
    // Solid strips 0.15 mm wide, too narrow for a line, in the middle of a body and two lines inside its end.
    const double              size = 8., width = 0.15;
    const std::vector<double> strips{ 4., size - 2. * line_width - width };
    const TreeSupportSettings settings = tree_settings();
    const auto                layers   = run([&](Layers &to, const size_t k) {
        for (Polygons &bodies : to.bodies)
            bodies.push_back(rectangle(k, 0., 0., size, size));
        for (const double x : strips)
            to.solid[roof_layer - 1].push_back(rectangle(k, x, 2., width, 4.));
    }, [&settings](SupportGeneratorLayersPtr &bodies, const Layers &from) {
        organic_grow_trees_inside_hollow_bodies(bodies, from.roofs, from.model, settings, scaled<coord_t>(0.8),
            settings.support_line_width);
    }, 0, 1);
    REQUIRE(layers.back().solid_slivers.has_value());
    for (const double x : strips) {
        CAPTURE(x);
        CHECK(contains(*layers.back().solid_slivers, Point::new_scale(x + 0.5 * width, 4.)));
    }
}

TEST_CASE("Organic trees start nowhere that a tree moved off the model already stands inside a hollow body", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    using namespace many_bodies;
    // The solid part of the top layer hangs with two points of the lattice of tips under it, 1.04 mm apart, one of them
    // over a slab of the model below. Moved off it, its tip starts 0.1 mm from the other point, which needs none then.
    const TreeSupportSettings settings = tree_settings();
    const auto                layers   = run([](Layers &to, const size_t k) {
        for (Polygons &bodies : to.bodies)
            bodies.push_back(rectangle(k, 0., 0., 8., 8.));
        to.solid[roof_layer - 1].push_back(rectangle(k, 3.1, 3.35, 1.07, 0.5));
        for (size_t i = 0; i < roof_layer - 2; ++ i)
            to.model[i].push_back(rectangle(k, 1.5, 2., 2.3, 3.2));
    }, [&settings](SupportGeneratorLayersPtr &bodies, const Layers &from) {
        organic_grow_trees_inside_hollow_bodies(bodies, from.roofs, from.model, settings, scaled<coord_t>(0.8),
            settings.support_line_width);
    }, 0, 1);
    const Polygons &trees = layers[roof_layer - 2].inner_trees;
    REQUIRE_FALSE(trees.empty());
    CAPTURE(unscaled(get_extents(trees).min).transpose(), unscaled(get_extents(trees).max).transpose());
    // One tip is 0.8 mm across.
    CHECK(unscaled(get_extents(trees).size().x()) < 0.85);
}

TEST_CASE("Organic trees end on a solid part they reach a little past", "[TreeSupport][Solid][Regression]")
{
    using namespace Slic3r::TreeSupport3D;
    using namespace many_bodies;
    // A tree under a solid part of the top layer goes straight down. On one layer the body ends beside it, and the
    // wall there cuts it. The solid part of the layer below ends 0.08 mm short of its end, less than half a line: the
    // tree stands on that part and ends. The body of that layer goes on beside the part, with room for a tree that
    // would hold nothing.
    TreeSupportSettings settings = tree_settings();
    settings.min_radius = scaled<coord_t>(0.6);
    constexpr size_t narrow = roof_layer - 3;
    const auto       layers = run([](Layers &to, const size_t k) {
        for (size_t i = 0; i < roof_layer; ++ i) {
            // The wall takes the last 0.3 mm of the body.
            to.bodies[i].push_back(rectangle(k, -4., -4., i == narrow ? 4.34 : 8., 8.));
            if (i < narrow)
                to.solid[i].push_back(rectangle(k, -3., -3., 2.96, 6.));
        }
        to.solid[roof_layer - 1].push_back(rectangle(k, -0.3, -0.3, 0.6, 0.6));
    }, [&settings](SupportGeneratorLayersPtr &bodies, const Layers &from) {
        organic_grow_trees_inside_hollow_bodies(bodies, from.roofs, from.model, settings, scaled<coord_t>(0.8),
            settings.support_line_width);
    }, 0, 1);
    const Polygons around{ rectangle(0, -1., -1., 2., 2.) };
    REQUIRE_FALSE(intersection(layers[narrow].inner_trees, around).empty());
    CHECK(intersection(layers[narrow - 1].inner_trees, around).empty());
}

TEST_CASE("Organic trees lean into the walls of a hollow body beside a roof of the layer as they do without it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({ Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
            Point::new_scale(x, y + depth) });
    };
    // Lines 0.4 mm wide, layers 0.2 mm, tips 0.8 mm across, a branch angle of 40 degrees. The trees under a roof over
    // one end of a hollow body 14 mm long lean to its walls, 2.5 mm away at most, and go into them on the layers below.
    // On some of those layers a small roof lies over the other end of the body: the walls beside it print, so the trees
    // end in them all the same.
    const double line_width = 0.4, layer_height = 0.2;
    const size_t num_layers = 24, roof_layer = num_layers - 1;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const Polygons end{ rectangle(-1., -1., 7., 7.) };
    const auto     trees = [&](const bool beside) {
        std::vector<SupportGeneratorLayer> storage(roof_layer);
        std::vector<Polygons>              roofs(num_layers), model(num_layers);
        SupportGeneratorLayersPtr          bodies(num_layers, nullptr);
        roofs[roof_layer] = { rectangle(0.5, 0.5, 4., 4.) };
        for (size_t i = 0; i < storage.size(); ++ i) {
            SupportGeneratorLayer &layer = storage[i];
            layer.bottom_z = layer_height * double(i);
            layer.print_z  = layer.bottom_z + layer_height;
            layer.height   = layer_height;
            layer.polygons = { rectangle(0., 0., 14., 5.) };
            bodies[i]      = &layer;
            if (beside && i > 4 && i < 20)
                roofs[i] = { rectangle(12., 2., 1., 1.) };
        }
        organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(0.8),
            settings.support_line_width, { PI / 4. });
        std::vector<Polygons> at_end;
        for (const SupportGeneratorLayer &layer : storage)
            at_end.push_back(intersection(layer.inner_trees, end));
        return at_end;
    };
    const std::vector<Polygons> without = trees(false), with = trees(true);
    CHECK_FALSE(without.back().empty());
    // 0.001 mm2.
    const double tolerance = scaled<double>(scaled<double>(0.001));
    for (size_t i = 0; i < roof_layer; ++ i) {
        CAPTURE(i, area(without[i]), area(with[i]));
        CHECK(area(diff(without[i], with[i])) + area(diff(with[i], without[i])) < tolerance);
    }
}

TEST_CASE("Organic trees that touch before the bed inside a hollow body become one, each with the nearest", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({ Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
            Point::new_scale(x, y + depth) });
    };
    // Lines 0.4 mm wide, layers 0.2 mm, tips 0.8 mm across, a preferred angle of 25 degrees. Contacts 0.8 mm wide lie
    // over the inside of a wide hollow body, 6 mm above the bed: four pairs, 2.2 mm apart, and one contact alone among
    // them. A tree stands under each. Those of a pair, 1.4 mm from each other, move together by 0.09 mm a layer each.
    const double line_width = 0.4, layer_height = 0.2, half = 0.4, apart = 2.2, y = 8.;
    const size_t num_layers = 30, roof_layer = num_layers - 1;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const std::vector<double> pairs{ 8., 17., 35., 44. };
    const double              alone = 26.;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons>              roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr          bodies(num_layers, nullptr);
    const auto contact = [&](const double x) { return rectangle(x - half, y - half, 2. * half, 2. * half); };
    for (const double x : pairs) {
        append(roofs[roof_layer], Polygons{ contact(x), contact(x + apart) });
        if (x == 17.)
            roofs[roof_layer].push_back(contact(alone));
    }
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { rectangle(0., 0., 54., 16.) };
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(0.8),
        settings.support_line_width, { PI / 4. });
    const auto trees_at = [&storage, &rectangle](const size_t layer, const double x) {
        return union_ex(intersection(storage[layer].inner_trees, Polygons{ rectangle(x - 2., 5., 6.2, 6.) })).size();
    };
    CHECK(trees_at(roof_layer - 1, alone) == 1);
    CHECK(trees_at(1, alone) == 1);
    for (const double x : pairs) {
        CAPTURE(x);
        CHECK(trees_at(roof_layer - 1, x) == 2);
        CHECK(trees_at(1, x) == 1);
    }
}

TEST_CASE("Organic trees inside hollow bodies hold the loops a roof prints beside a base interface and along a part narrower than a line", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.4 mm wide, layers 0.2 mm, tips 0.8 mm across, a branch angle of 40 degrees, a preferred one of 25 and a
    // diameter angle of 5. A roof printed in loops lies 2.8 mm above the bed over the inside of two hollow bodies 10 mm
    // long. Over the first, 12 mm wide and parted in two 0.1 mm apart, two contacts 4 mm wide lie 0.6 mm apart, with a
    // base interface between them, over the walls along the parting, which hold its lines. The outermost loop of the
    // first contact runs half a line in from its edge along the base interface, off those walls (0). Over the second, 4
    // mm wide, a contact 0.38 mm wide runs 0.1 mm off its wall, within a reach of 0.8 mm of it all over: narrower than
    // a line, it gets no loop of the roof, see organic_roof_loops(), but the fill, taking its outermost loop in by half
    // its spacing, about 0.36 mm, prints a loop closed on itself along its middle (1). The trees hold either loop as a
    // loop: no stretch of it farther than a bead touches from the walls and the trees below it is longer than a roof
    // bridges between them.
    const int    kind  = GENERATE(0, 1);
    CAPTURE(kind);
    const double line_width = 0.4, layer_height = 0.2, reach = kind == 0 ? 0.5 : 0.8;
    const double pitch = 0.25 * line_width, touch = 0.5 * (line_width - pitch), bridge = 2. * (reach - touch);
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const Polygons body = kind == 0 ? Polygons{ rectangle(0., 0., 5.6, 10.), rectangle(5.7, 0., 6.3, 10.) } :
                                      Polygons{ rectangle(0., 0., 4., 10.) };
    const size_t   num_layers = 15, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), base_roofs(num_layers);
    if (kind == 0) {
        roofs[roof_layer]      = { rectangle(1., 1., 8.6, 8.) };
        base_roofs[roof_layer] = { rectangle(5., 1., 0.6, 8.) };
    } else
        roofs[roof_layer] = { rectangle(0.5, 1., 0.38, 8.) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = body;
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width, {}, {}, base_roofs, kind == 0 ? std::vector<double>{ 0. } : std::vector<double>{});
    const SupportGeneratorLayer &top     = storage.back();
    const Polygons               walls   = diff(top.polygons, offset(top.polygons, - scaled<float>(line_width)));
    const Polygons               touched = offset(union_(walls, top.inner_trees), scaled<float>(touch + 0.005));
    // The longest run of the loop, sampled every 0.01 mm, farther from the material below than a bead touches.
    const double x = kind == 0 ? 5. - 0.5 * line_width : 0.5 + 0.19;
    double       run = 0., longest = 0.;
    for (double y = 1. + 0.5 * line_width; y <= 9. - 0.5 * line_width; y += 0.01) {
        run     = contains(touched, Point::new_scale(x, y)) ? 0. : run + 0.01;
        longest = std::max(longest, run);
    }
    CAPTURE(longest, bridge);
    CHECK(longest <= bridge + 0.02);
}

TEST_CASE("Organic trees inside hollow bodies hold no loop along a roof narrower than the spacing of its interface lines", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Support lines 0.4 mm wide, layers 0.2 mm, tips 0.8 mm across, a branch angle of 40 degrees, a preferred one of 25
    // and a diameter angle of 5. A contact printed in loops, 0.38 mm wide, runs 0.1 mm off the wall of a hollow body
    // 4 mm wide, within a reach of 0.8 mm of it all over. With interface lines as wide as the support lines the fill
    // spaces its loops 0.357 mm apart and prints one along the middle of the contact, which trees grow to hold; with
    // interface lines 0.44 mm wide, 0.397 mm apart, it prints nothing there, and no tree grows.
    const double roof = GENERATE(0., 0.44);
    CAPTURE(roof);
    const double line_width = 0.4, layer_height = 0.2, reach = 0.8;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const Polygons body{ rectangle(0., 0., 4., 10.) };
    const Polygons contact{ rectangle(0.5, 1., 0.38, 8.) };
    const size_t   num_layers = 15, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = contact;
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = body;
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width, {}, {}, {}, {}, {}, 0, scaled<coord_t>(roof));
    CHECK(intersection(storage.back().inner_trees, offset(contact, scaled<float>(reach))).empty() == (roof > 0.));
}

TEST_CASE("Organic trees inside hollow bodies hold a contact printed in loops that the fill prints nothing of only under a roof on it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Support lines 0.4 mm wide, layers 0.2 mm, tips 0.8 mm across, a branch angle of 40 degrees, a preferred one of 25
    // and a diameter angle of 5. A contact printed in concentric loops runs along the middle of a hollow body 4 mm
    // wide, farther than a reach of 0.8 mm from its walls, and the fill spaces its loops 0.357 mm apart. 0.38 mm wide,
    // the contact holds a loop along its middle, which trees grow to hold (1); 0.3 mm wide, it prints nothing, and no
    // tree grows (0), but where a roof 0.8 mm wide lies on it a layer up: the contact holds that roof, as the trees
    // keep out of the roofs of their layer, and the trees hold the contact as they always did (2).
    const int kind = GENERATE(0, 1, 2);
    CAPTURE(kind);
    const double line_width = 0.4, layer_height = 0.2, reach = 0.8;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const Polygons body{ rectangle(0., 0., 4., 10.) };
    const Polygons contact{ kind == 1 ? rectangle(1.81, 1., 0.38, 8.) : rectangle(1.85, 1., 0.3, 8.) };
    const size_t   num_layers = 15, roof_layer = num_layers - 1;
    const size_t   contact_layer = kind == 2 ? roof_layer - 1 : roof_layer;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[contact_layer] = contact;
    if (kind == 2)
        roofs[roof_layer] = { rectangle(1.6, 1., 0.8, 8.) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = body;
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    const Polygons &trees = storage[contact_layer - 1].inner_trees;
    CHECK(intersection(trees, offset(contact, scaled<float>(reach))).empty() == (kind == 0));
}

TEST_CASE("Organic trees inside hollow bodies hold a roof over a part of the roof below that prints nothing", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    const auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Support lines 0.4 mm wide, layers 0.2 mm, tips 0.8 mm across. A roof 0.8 mm wide runs along the middle of a
    // hollow body 4 mm wide, farther than a reach of 0.8 mm from its walls, over a strip of the roof of the layer below
    // 0.2 mm wide. Printed in lines or loops, the strip prints nothing: it gives way to the body, and trees grow there
    // right under the roof. A strip 0.45 mm wide prints and stays, as do a bottom interface, but for one printed as a
    // base interface, and a contact of another filament than the base. Of a square 0.42 mm wide loops print a dot, and
    // lines nothing, as its outline is shorter than a line.
    enum class Strip { Interface, Contact, OwnContact, Bottom, BottomBase, Wide, Square };
    const bool  lines = GENERATE(true, false);
    const Strip strip = GENERATE(Strip::Interface, Strip::Contact, Strip::OwnContact, Strip::Bottom, Strip::BottomBase,
        Strip::Wide, Strip::Square);
    CAPTURE(lines, int(strip));
    const double line_width = 0.4, layer_height = 0.2, reach = 0.8;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const size_t   num_layers = 15, strip_layer = 12, roof_layer = 13;
    const Polygons roof{ rectangle(1.6, 1., 0.8, 8.) };
    const double   strip_width = strip == Strip::Wide ? 0.45 : 0.2;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    SupportGeneratorLayersPtr          bodies(num_layers, nullptr);
    for (size_t i = 0; i < num_layers; ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { rectangle(0., 0., 4., 10.) };
        bodies[i]      = &layer;
    }
    SupportGeneratorLayer upper, lower;
    upper.layer_type = SupporLayerType::TopContact;
    upper.polygons   = roof;
    lower.layer_type = strip == Strip::Bottom ? SupporLayerType::BottomInterface :
        strip == Strip::BottomBase ? SupporLayerType::Base :
        strip == Strip::Contact || strip == Strip::OwnContact ? SupporLayerType::TopContact :
            SupporLayerType::TopInterface;
    lower.polygons   = { strip == Strip::Square ? rectangle(1.79, 4.79, 0.42, 0.42) :
        rectangle(2. - 0.5 * strip_width, 1., strip_width, 8.) };
    if (strip == Strip::Bottom || strip == Strip::BottomBase)
        lower.bottom_interface_polygons = lower.polygons;
    std::vector<SupportGeneratorLayersPtr> roof_layers(num_layers);
    std::vector<Polygons>                  roofs(num_layers), model(num_layers);
    roof_layers[roof_layer]  = { &upper };
    roof_layers[strip_layer] = { &lower };
    roofs[roof_layer]        = upper.polygons;
    roofs[strip_layer]       = lower.polygons;
    const Polygons                         lower_roof = lower.polygons;
    const std::vector<Polygons>            in_contacts = organic_leave_out_silent_roofs(bodies, roof_layers, roofs,
        settings.support_line_width, settings.support_line_width, settings.layer_height, 0, lines,
        strip == Strip::OwnContact);
    const bool gone = strip == Strip::Interface || strip == Strip::Contact || strip == Strip::BottomBase ||
        (strip == Strip::Square && lines);
    CHECK(lower.polygons.empty() == gone);
    CHECK(roofs[strip_layer].empty() == gone);
    // The body prints right under the model only where it does so in the place of a contact.
    CHECK(in_contacts[roof_layer].empty());
    CHECK_THAT(area(in_contacts[strip_layer]),
        Catch::Matchers::WithinAbs(strip == Strip::Contact ? area(lower_roof) : 0., 1e-6 * area(lower_roof)));
    CHECK_THAT(area(upper.polygons), Catch::Matchers::WithinRel(area(roof), 1e-6));
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width, lines ? std::vector<double>{ 0. } : std::vector<double>{});
    if (gone)
        CHECK(diff(roof, offset(storage[strip_layer].inner_trees, scaled<float>(reach + 0.01))).empty());
}

TEST_CASE("Organic roofs over the inside of a hollow body stand on trees grown inside it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    auto disc = [](double x, double radius) {
        Polygon circle = make_circle_num_segments(scale_(radius), 128);
        circle.translate(Point::new_scale(x, 0.));
        return circle;
    };
    auto rectangle = [](double x, double y, double width, double depth) {
        return Polygon({Point::new_scale(x, y), Point::new_scale(x + width, y), Point::new_scale(x + width, y + depth),
                        Point::new_scale(x, y + depth)});
    };
    // Lines 0.22 mm wide, 0.25 mm apart in the base or 2.5 as by default, layers 0.02 mm, tips 0.8 mm across, a branch
    // angle of 40 degrees, a preferred one of 25 and a diameter angle of 5.
    const double spacing    = GENERATE(0.25, 2.5);
    const double line_width = 0.22, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    CAPTURE(spacing);
    const double move       = std::tan(40. * M_PI / 180.) * layer_height;
    const double grow       = std::tan(5. * M_PI / 180.) * layer_height;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(move);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(grow);
    settings.support_rests_on_model           = false;
    // The known material is the perimeter and the reserved tree feet, not the whole sparse first-layer flange.
    // A second wall of a wide body, chosen by the toolpaths, cuts the trees when they are printed.
    auto walls = [&](const SupportGeneratorLayer &layer) {
        const Polygons outline = union_(layer.polygons);
        return diff(outline, offset(outline, - scaled<float>(line_width)));
    };
    // A trunk 6 mm across under a roof reaching 1 mm in from its wall and under a roof beside its wall; a trunk 12 mm across
    // under a roof 3 mm across in its middle, farther from its wall than a tree leaning by the branch angle gets above
    // the bed; a trunk 6 mm across with a hole the model passes through under a roof next to the hole; a trunk narrowing
    // from 7 mm across under the roof to 2 mm on the bed under a roof 1.8 mm across in its middle; two branches 3 mm
    // across, 0.6 mm apart, merging going down into a trunk 7 mm across, whose walls stand over its inside; a trunk 6 mm
    // across with a hole 3 mm across in its middle under a roof over the hole; a trunk 6 mm across under a roof in its
    // middle, whose path region is wide enough for a second wall up to halfway. The roof lies 2.4 mm above the bed.
    const Polygons small{ disc(0., 3.) };
    const Polygons near_wall{ rectangle(1.5, -0.6, 1.4, 1.2) };
    const Polygons beside{ rectangle(-2.7, -0.3, 0.1, 0.6) };
    const Polygons wide{ disc(20., 6.) };
    const Polygons middle{ disc(20., 1.5) };
    const Polygons pierced = diff(Polygons{ disc(40., 3.) }, Polygons{ disc(40.8, 0.8) });
    const Polygons passing{ disc(40.8, 0.5) };
    const Polygons beside_hole{ disc(39.2, 0.8) };
    const Polygons narrowing_middle{ disc(60., 0.9) };
    const Polygons branches{ disc(78.2, 1.5), disc(81.8, 1.5) };
    const Polygons ring = diff(Polygons{ disc(100., 3.) }, Polygons{ disc(100., 1.5) });
    const Polygons over_hole{ disc(100., 1.2) };
    const size_t   second_layer = 60;
    const Polygons single{ disc(120., 3.) }, doubled{ disc(120., 3.015) };
    const Polygons over_doubled{ disc(120., 1.2) };
    const Polygons merged{ disc(80., 3.5) };
    const size_t   num_layers = 121, roof_layer = num_layers - 1, merge_layer = 100;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = union_(Polygons{ near_wall.front(), beside.front(), middle.front(), beside_hole.front(),
                                         narrowing_middle.front(), over_hole.front(), over_doubled.front() });
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = union_(union_(small, wide), pierced);
        layer.polygons.push_back(disc(60., 1. + 2.5 * double(i) / double(roof_layer - 1)));
        append(layer.polygons, i < merge_layer ? merged : branches);
        append(layer.polygons, ring);
        append(layer.polygons, i < second_layer ? doubled : single);
        model[i]       = passing;
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach), settings.support_line_width);
    auto material = [&](size_t i) { return union_(walls(storage[i]), storage[i].inner_trees); };
    // Every point of the roof over the bodies lies within reach of the walls and the trees below it.
    const SupportGeneratorLayer &top = storage.back();
    CHECK_FALSE(top.inner_trees.empty());
    CHECK(diff(intersection(roofs[roof_layer], top.polygons), offset(material(roof_layer - 1), scaled<float>(reach + 0.005))).empty());
    // The trees inside a body wide enough for a second wall grow up to its first wall all the same, fusing with it by a
    // quarter of a line: the paths decide on the second wall by the outline they print, which may differ from the body,
    // and a tree kept a line farther in would end short of the only wall printed.
    const Polygons first_fuse = diff(offset(doubled, - scaled<float>(0.75 * line_width + 0.005)),
                                     offset(doubled, - scaled<float>(1.25 * line_width)));
    bool reached_first = false;
    for (size_t i = 0; i < second_layer; ++ i)
        reached_first = reached_first || ! intersection(storage[i].inner_trees, first_fuse).empty();
    CHECK(reached_first);
    // Every point of the roof over the hole in a body lies within reach of the walls and the trees below it: a hole is
    // as open as the inside of a body.
    CHECK(offset(diff(over_hole, offset(material(roof_layer - 1), scaled<float>(reach + 0.005))), - scaled<float>(0.005)).empty());
    // Nothing grows where the roof lies within reach of a wall.
    CHECK(intersection(top.inner_trees, offset(beside, scaled<float>(0.3))).empty());
    // Every bead of the walls of the branches over the inside of the trunk they merge into stands on the walls and the
    // trees below it, touching them at least: a bead does not bridge like a roof.
    CHECK_FALSE(storage[merge_layer - 1].inner_trees.empty());
    CHECK(diff(intersection(walls(storage[merge_layer]), storage[merge_layer - 1].polygons),
               offset(material(merge_layer - 1), scaled<float>(line_width + 0.005))).empty());
    for (size_t i = 0; i < storage.size(); ++ i) {
        CAPTURE(i);
        const Polygons &trees = storage[i].inner_trees;
        // Above the bed the trees fuse with the walls by a quarter of a line. On the first layer their feet replace
        // the flange in their area, including its perimeter where necessary, but for slivers the unions leave, a few
        // microns wide at most, which the fill of the first layer clips off. Neither can enter the model.
        if (i > 0)
            CHECK(intersection(trees, offset(walls(storage[i]), - scaled<float>(0.25 * line_width + 0.005))).empty());
        else
            CHECK(offset(diff(trees, storage[i].polygons), - scaled<float>(0.005)).empty());
        CHECK(offset(intersection(trees, model[i]), - scaled<float>(0.005)).empty());
        // No part of a tree hangs in the air: each stands on the trees or the walls below it.
        if (i > 0)
            for (const ExPolygon &part : union_ex(trees))
                CHECK_FALSE(intersection(to_polygons(part), union_(storage[i - 1].inner_trees, walls(storage[i - 1]))).empty());
        // Every part of a tree prints a loop half a line inside it, at least a line long once its seam is clipped by 0.15 of
        // a line: a shorter one is a dot, which the paths leave out, so that the part would hold nothing up.
        for (const ExPolygon &part : union_ex(trees)) {
            const Polygons loops = offset(part, - scaled<float>(0.5 * line_width));
            CHECK(std::any_of(loops.begin(), loops.end(), [&](const Polygon &loop) { return loop.length() >= scaled<double>(1.15 * line_width); }));
        }
        // A tree leans by the branch angle at most, and widens by the diameter angle, and where it ends, it stands on the
        // walls below it, each bead of it on them: a tree going into a wall ends in a bead beside it, fused with it. Slivers
        // of a hundredth left over by the offsets do not count.
        if (i > 0)
            CHECK(offset(diff(trees, union_(offset(storage[i - 1].inner_trees, scaled<float>(move + grow + 0.005)),
                                            offset(walls(storage[i - 1]), scaled<float>(line_width + 0.005)))),
                         - scaled<float>(0.005)).empty());
    }
    // With the base lines farther apart than a line, all of the roof over the small trunk lies within reach of its wall, and
    // nothing grows in the wide one but a few trees, the base pattern spacing apart.
    if (spacing > 1.)
        return;
    // The trees under the roof near the wall of the small trunk grow out of the wall: the farthest point of the roof lies
    // 1.5 mm from it, and a tree there leans, widening, until what is left of it inside the wall is too thin to print.
    const double lean = 1.5 + 0.4 - 1.75 * line_width;
    for (size_t i = 0; i + size_t(std::ceil(lean / (move - grow))) + 1 < roof_layer; ++ i)
        CHECK(intersection(storage[i].inner_trees, small).empty());
    // The trees in the middle of the wide trunk go down to the bed, merging into fewer as they go.
    const auto parts_in = [&](size_t i) { return union_ex(intersection(storage[i].inner_trees, wide)).size(); };
    size_t most = 0;
    for (size_t i = 1; i < storage.size(); ++ i)
        most = std::max(most, parts_in(i));
    CHECK(parts_in(1) > 0);
    CHECK(parts_in(1) < most);
}

namespace roof_tips_test {

using namespace Slic3r;

// Tips 0.8 mm across under 0.22 mm lines, which stay apart by their diameter and a line.
constexpr double tip_radius = 0.4, roof_line = 0.22, min_distance = 2. * tip_radius + roof_line;

// The interface under an 11 mm cube, with a notch cut out of a corner by the avoidance of a foot.
Polygons cube_interface(const Vec2d &shift = Vec2d::Zero())
{
    Polygon outline({Point::new_scale(-5.5, -3.65), Point::new_scale(-3.65, -3.65), Point::new_scale(-3.65, -5.5),
                     Point::new_scale(5.5, -5.5), Point::new_scale(5.5, 5.5), Point::new_scale(-5.5, 5.5)});
    outline.translate(Point::new_scale(shift.x(), shift.y()));
    return {outline};
}

Points tips_of(const Polygons &area, double connect_length)
{
    Points tips;
    for (const Polyline &line : Slic3r::TreeSupport3D::organic_roof_tips(area, scaled<coord_t>(roof_line), scaled<coord_t>(tip_radius),
                                                                          scaled<coord_t>(connect_length)))
        append(tips, line.points);
    return tips;
}

double nearest(const Points &tips, const Vec2d &p)
{
    double best = std::numeric_limits<double>::max();
    for (const Point &tip : tips)
        best = std::min(best, (unscaled(tip) - p).norm());
    return best;
}

// The largest distance from a point of the area inset by half a line, where the tips stand, to the nearest tip, sampled
// 0.05 mm apart.
double worst_cover(const Points &tips, const Polygons &area)
{
    const Polygons    inner = offset(area, -scaled<float>(roof_line / 2.), jtMiter, 3.);
    const BoundingBox box   = get_extents(inner);
    double            worst = 0.;
    for (double x = unscaled(box.min.x()); x <= unscaled(box.max.x()); x += 0.05)
        for (double y = unscaled(box.min.y()); y <= unscaled(box.max.y()); y += 0.05)
            if (contains(inner, Point::new_scale(x, y)))
                worst = std::max(worst, nearest(tips, Vec2d(x, y)));
    return worst;
}

} // namespace roof_tips_test

TEST_CASE("Organic trees under a roof over a hollow body hold every line of its lowest layer", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // The lines of the roof run along Y, or at 45 degrees to the axes, as the support angle sets them: those of the
    // roof, or of a base interface under a roof printed in loops.
    const double angle = GENERATE(0.5 * M_PI, 0.25 * M_PI);
    const bool   based = GENERATE(false, true);
    CAPTURE(angle, based);
    // A trunk 10 mm across under a roof 7 mm square in its middle, 1.2 mm above the bed.
    const Polygon trunk = make_circle_num_segments(scale_(5.), 256);
    const Polygon roof({ Point::new_scale(-3.5, -3.5), Point::new_scale(3.5, -3.5), Point::new_scale(3.5, 3.5),
                         Point::new_scale(-3.5, 3.5) });
    const size_t num_layers = 61, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { roof };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    if (based)
        organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
            settings.support_line_width, {}, {}, roofs, { angle });
    else
        organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
            settings.support_line_width, { angle });
    // A line of the lowest roof layer, wherever the fill lays it, half its spacing in from the outline of the roof at
    // least, touches the trees and the wall it passes over by half a line at least every line between two lines of the
    // base, and its ends rest on them: a stretch ending in the air hangs once it is longer than half a line.
    const Polygons outline  = union_(storage.back().polygons);
    Polygons       touched  = offset(union_(diff(outline, offset(outline, - scaled<float>(line_width))), storage.back().inner_trees),
        scaled<float>(0.5 * line_width));
    Polygon        rotated  = roof;
    rotated.rotate(- angle);
    for (Polygon &polygon : touched)
        polygon.rotate(- angle);
    const double      fill_spacing = line_width - (1. - 0.25 * PI) * layer_height;
    const Polygons    laid    = offset(Polygons{ rotated }, - scaled<float>(0.5 * fill_spacing));
    const BoundingBox box     = get_extents(rotated);
    const Polygons    bearing = offset(touched, scaled<float>(0.001));
    double            bridge = 0., end = 0.;
    for (coord_t y = box.min.y() + scaled<coord_t>(0.013); y < box.max.y(); y += scaled<coord_t>(0.07)) {
        const Polylines line = intersection_pl(Polylines{ Polyline({ Point(box.min.x() - 1, y), Point(box.max.x() + 1, y) }) },
            laid);
        for (const Polyline &free : diff_pl(line, touched)) {
            const bool held = contains(bearing, free.first_point()) && contains(bearing, free.last_point());
            double    &longest = held ? bridge : end;
            longest = std::max(longest, unscaled<double>(free.length()));
        }
    }
    // The code holds them to these, with lines touching within 0.375 of a line; measured here outside half a line.
    const double touch = 0.375 * line_width, band = 0.5 * line_width - touch;
    CHECK(bridge <= 2. * (reach - touch - band) + 0.01);
    CHECK(end <= std::min(0.5 * line_width, reach - touch) - band + 0.01);
}

TEST_CASE("Organic trees under a roof over a hollow body grow no tip for a part of it another tip holds", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.4 mm wide, layers 0.2 mm, tips 0.8 mm across, a reach of 0.8 mm, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.4, reach = 0.8, layer_height = 0.2;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const auto rectangle = [](double min_x, double min_y, double max_x, double max_y) {
        return Polygon({ Point::new_scale(min_x, min_y), Point::new_scale(max_x, min_y), Point::new_scale(max_x, max_y),
                         Point::new_scale(min_x, max_y) });
    };
    // A body 10 mm wide under a roof 0.6 mm wide in its middle and a strip 0.1 mm wide beside it, too narrow for a
    // line: the tip grown for the lines of the first ends beside the strip and holds it too, lying within reach of it.
    const size_t num_layers = 11, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { rectangle(4.7, 4.7, 5.3, 5.3), rectangle(5.5, 4.7, 5.6, 5.1) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { rectangle(0., 0., 10., 10.) };
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width, { 0. });
    const Polygons &tips = storage.back().inner_trees;
    REQUIRE(tips.size() == 1);
    CHECK(unscaled<double>(get_extents(tips).max.x()) < 5.45);
}

TEST_CASE("Organic trees grow under a roof line ending in the air more than half a line past what holds it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, 1 mm apart in the base, layers 0.2 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.42, spacing = 1., reach = 0.5 * (spacing + line_width), layer_height = 0.2;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 10 mm across, whose wall the trees take 0.75 of a line deep, under a strip of roof over its wall, whose
    // one line, along X along its middle, runs off the wall over the inside. The fill keeps its lines half its spacing
    // in from the outline of the strip, and the trees look for lines a quarter of a line apart: the strip is 0.5 mm
    // wide, or a little wider than that spacing, where the fill lays the line along its middle, and lies anywhere
    // across the lines they look for. The line touches what lies within half a line less half a quarter of a line of
    // it, and goes on past that by free into the air: more than half a line hangs, as its end would start or end a
    // bead in the air, and a tree grows under it; less does not.
    // With interface lines 0.7 mm wide the fill keeps its lines 0.33 mm in, half their spacing, and lays none in a
    // strip that narrow: nothing hangs.
    const double radius = 5., touch = 0.375 * line_width, held = radius - 0.75 * line_width - touch;
    const double fill_spacing = line_width - (1. - 0.25 * PI) * layer_height;
    const double free   = GENERATE(0.17, 0.26);
    const double across = GENERATE_COPY(0.5, fill_spacing + 0.01);
    const double shift  = GENERATE(0., 0.25, 0.5, 0.75) * 0.25 * line_width;
    const double roof_width = GENERATE(0., 0.7);
    CAPTURE(free, across, shift, roof_width);
    const Polygon trunk = make_circle_num_segments(scale_(radius), 256);
    const double  low = shift - 0.5 * across, high = shift + 0.5 * across;
    const Polygon roof({ Point::new_scale(held - free, low), Point::new_scale(radius - 0.1, low),
                         Point::new_scale(radius - 0.1, high), Point::new_scale(held - free, high) });
    const size_t num_layers = 11, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { roof };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width, { 0. }, {}, {}, {}, {}, 0, scaled<coord_t>(roof_width));
    CHECK(storage.back().inner_trees.empty() == (free < 0.5 * line_width || roof_width > 0.));
}

TEST_CASE("Organic trees grow under the edge of a roof past the roof below it only where a line of it hangs", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.5 mm across, a branch angle of 40 degrees,
    // a preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.25);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 10 mm across, inside it a roof 4 mm wide on its top layer, and over it a roof reaching on past its edge
    // by band, in lines along it, of the roof or of a base interface under a roof printed in loops, as the roofs under
    // a shallow face of the model widen a little a layer, given whole or split along the middle of the band, as the
    // contacts and interfaces of a layer may meet. The fill keeps the lines half its spacing in from the edge of all of
    // it, a little less than half a line, and the trees take a line to lie up to half the quarter of a line apart they
    // look for lines at nearer: a band no wider than that and the half a line less half a quarter of one a line touches
    // leaves no line hanging and grows no tree, wherever the lines they look for lie; one wider by that quarter of a
    // line does. At two phases of the edge against those lines, half the quarter of a line apart.
    const double band  = GENERATE(0.15, 0.23);
    const auto   phase = GENERATE(table<double, double>({ { 0., 0. }, { 0.25 * PI, 0.5 } }));
    const double angle = std::get<0>(phase), shift = std::get<1>(phase);
    const bool   based = GENERATE(false, true);
    const bool   split = GENERATE(false, true);
    CAPTURE(band, angle, shift, based, split);
    const double edge  = 0.5 + shift * 0.25 * line_width;
    const auto   strip = [angle](const double bottom, const double top) {
        Polygon strip({ Point::new_scale(-2., bottom), Point::new_scale(2., bottom), Point::new_scale(2., top),
                        Point::new_scale(-2., top) });
        strip.rotate(angle);
        return strip;
    };
    const Polygon trunk = make_circle_num_segments(scale_(5.), 256);
    const size_t num_layers = 12, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer - 1] = { strip(-1., edge) };
    roofs[roof_layer]     = split ? Polygons{ strip(-1., edge + 0.5 * band), strip(edge + 0.5 * band, edge + band) } :
                                    Polygons{ strip(-1., edge + band) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    if (based)
        organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
            settings.support_line_width, {}, {}, roofs, { angle });
    else
        organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
            settings.support_line_width, { angle });
    CHECK(storage.back().inner_trees.empty() == (band < 0.2));
}

TEST_CASE("Organic trees end on what their beads touch, not beside it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 6 mm across and the last part of a tree on its top layer within a line and the move of a layer of the bead of
    // its wall all over, as the end of a tree going into the wall is. 0.135 mm from it, it does not touch it, as where the
    // model bars its way to the wall; 0.01 mm from it, as where the wall below lies a little farther out, the beads of the
    // two fuse all the same, the paths printing a tree a quarter of a line into the wall beside it.
    const double gap = GENERATE(0.135, 0.01);
    CAPTURE(gap);
    const double top    = 3. - 0.75 * line_width - gap;
    const Polygon trunk = make_circle_num_segments(scale_(3.), 256);
    const Polygon end({ Point::new_scale(-0.15, top - 0.1), Point::new_scale(0.15, top - 0.1), Point::new_scale(0.15, top), Point::new_scale(-0.15, top) });
    const size_t num_layers = 31;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    storage.back().inner_trees = { end };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach), settings.support_line_width);
    // A tree grows under an end beside the wall but not touching it, a bead of which would hang, and not under one that
    // touches it.
    CHECK(intersection(Polygons{ end }, storage[num_layers - 2].inner_trees).empty() == (gap < 0.25 * line_width));
}

TEST_CASE("Organic trees under a solid part of a hollow body hold every bead of it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a preferred one of 25 and a
    // diameter angle of 5. A body 6 mm square, hollow, whose top layer is printed solid over the inside of the layer
    // below: all of it, as a body widened under a roof is, or a core 2 mm square in it, with its walls. A bead touches
    // what is below where its axis lies within half a line of it, wherever the spiral runs, so the trees of the layer
    // below hold every point of the solid part that near, far from its walls. The reach a roof line bridges plays no part,
    // up to the two lines of a gap of the base of three.
    const double line_width = 0.22, layer_height = 0.02;
    const bool   core  = GENERATE(false, true);
    const double reach = GENERATE(0.22, 0.235, 0.44);
    CAPTURE(core, reach);
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const Polygon square({ Point::new_scale(-3., -3.), Point::new_scale(3., -3.), Point::new_scale(3., 3.), Point::new_scale(-3., 3.) });
    const Polygon middle({ Point::new_scale(-1., -1.), Point::new_scale(1., -1.), Point::new_scale(1., 1.), Point::new_scale(-1., 1.) });
    const size_t num_layers = 20;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { square };
        bodies[i]      = &layer;
    }
    const Polygons solid{ core ? middle : square };
    storage.back().solid_polygons = solid;
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach), settings.support_line_width);
    // The layer below prints its walls, a band three quarters of a line wide along its outline, and the trees inside it.
    const SupportGeneratorLayer &below = storage[num_layers - 2];
    REQUIRE_FALSE(below.inner_trees.empty());
    const float    half = 0.5f * float(settings.support_line_width);
    const Polygons held = union_(diff(Polygons{ square }, offset(Polygons{ square }, - 1.5f * half)), below.inner_trees);
    // But for specks where three tips just meet, their discs being polygons a few micrometres inside their circles, as the
    // trees leave them too.
    CHECK(area(opening(diff(solid, offset(held, half + float(SCALED_EPSILON))), scaled<float>(0.005))) <
        scaled<double>(0.01) * scaled<double>(0.01));
}

TEST_CASE("Organic inner trees widen over the top of the model by half a line a layer at most", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a preferred one of 25 and a
    // diameter angle of 5. A body 6 mm square, hollow, under a roof over all of it, with a spike of the model 1.8 mm
    // across ending inside it 20 layers under the roof. The trees growing down from the roof stop at the spike, but
    // over the room its top leaves they print nothing farther in from its edge than half a line for each layer above
    // it, which the layer below would not hold. The spike is 0.9 mm across with the least XY distance, which they keep
    // from it in the body. Where the support may rest on the model, they stand on it instead, one layer high too. On a
    // support blocker as large as the spike, which the model with any XY distance holds whole, they do not stand, nor
    // over the bottom gap on a top in a blocker, which ends that far below the room the trees keep off.
    const auto [rests, blocker, gap, spike_top] = GENERATE(table<bool, bool, size_t, size_t>({ { false, false, 0, 20 },
        { true, false, 0, 20 }, { true, false, 0, 1 }, { true, true, 0, 20 }, { true, true, 3, 20 } }));
    const bool stands = rests && ! blocker;
    CAPTURE(rests, blocker, gap, spike_top);
    const double line_width = 0.22, layer_height = 0.02, reach = 0.235;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = rests;
    settings.z_distance_bottom_layers         = gap;
    const Polygon square({ Point::new_scale(-3., -3.), Point::new_scale(3., -3.), Point::new_scale(3., 3.), Point::new_scale(-3., 3.) });
    const size_t  num_layers = spike_top + 21, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), model_rest(num_layers), blockers;
    roofs[roof_layer] = { square };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { square };
        if (i < spike_top) {
            model[i]      = { make_circle(scaled<double>(0.9), scaled<double>(0.005)) };
            model_rest[i] = { make_circle(scaled<double>(blocker ? 0.9 : 0.45), scaled<double>(0.005)) };
            if (blocker && i + gap < spike_top)
                blockers.push_back(model[i]);
        }
        bodies[i] = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach), settings.support_line_width,
        {}, {}, {}, {}, model_rest, 0, 0, blockers);
    REQUIRE_FALSE(storage[spike_top].inner_trees.empty());
    const Polygons &top = model_rest[spike_top - 1];
    if (! blocker)
        CHECK_FALSE(intersection(storage[spike_top - 1].inner_trees, diff(model[spike_top - 1], top)).empty());
    if (stands) {
        // Farther in than half a line, where no tree would lie if the spike did not hold it.
        CHECK_FALSE(intersection(storage[spike_top].inner_trees, offset(top, - scaled<float>(0.125))).empty());
        return;
    }
    const double move = 0.5 * line_width;
    for (size_t i = spike_top; i < spike_top + 10; ++ i) {
        CAPTURE(i);
        const Polygons room = offset(top, - scaled<float>(double(i + 1 - spike_top) * move + 0.005));
        CHECK(intersection(storage[i].inner_trees, room).empty());
    }
}

TEST_CASE("Organic inner trees start beside a thin blade of the model just under them", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a preferred one of 25 and a
    // diameter angle of 5. A body 6 mm square, hollow, under a roof 0.8 mm across in its middle, which trees hold
    // up, and a blade of the model 0.3 mm thick ending 8 layers under it, too close for the tree to move off it going
    // down. A tip over the blade starts beside it and goes on down beside it whole: cut through by it, it would go
    // on as two half tubes under one. The trees still hold the roof up.
    const double off = GENERATE(0., 0.1, 0.2);
    CAPTURE(off);
    const double line_width = 0.22, layer_height = 0.02, reach = 0.235;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const Polygon square({ Point::new_scale(-3., -3.), Point::new_scale(3., -3.), Point::new_scale(3., 3.),
                           Point::new_scale(-3., 3.) });
    const size_t  num_layers = 49, roof_layer = num_layers - 1, spike_top = 40;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    roofs[roof_layer] = { make_circle(scaled<double>(0.4), scaled<double>(0.005)) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { square };
        if (i < spike_top) {
            model[i] = { Polygon({ Point::new_scale(off - 0.15, -1.5), Point::new_scale(off + 0.15, -1.5),
                                   Point::new_scale(off + 0.15, 1.5), Point::new_scale(off - 0.15, 1.5) }) };
        }
        bodies[i] = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach), settings.support_line_width);
    REQUIRE_FALSE(storage[spike_top - 1].inner_trees.empty());
    CHECK_FALSE(intersection(storage[roof_layer - 1].inner_trees, roofs[roof_layer]).empty());
    // Going down, the trees merge, but none is parted: no layer has more of them than the layer above.
    for (size_t i = 0; i + 1 < roof_layer; ++ i) {
        CAPTURE(i);
        CHECK(union_ex(storage[i].inner_trees).size() <= union_ex(storage[i + 1].inner_trees).size());
    }
}


TEST_CASE("Organic inner trees keep the gap their body keeps from the model inside it and the whole gap in its holes", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a preferred one of 25 and a
    // diameter angle of 5. A body 4 mm square, hollow, under a roof over it, reaches 1.4 mm into the XY distance
    // of a model on its left, but not into the least XY distance. The trees grow there too, and hold the roof as they
    // do elsewhere. In a hole of the body on the right, 1.6 mm across, round a spike of the model, they keep the whole
    // distance. The gap of the first layer round it is wider and reaches into the body: they keep out of it there too,
    // and going up come nearer by half a line a layer, as nothing prints under them there, whether the support may rest
    // on the model or not.
    const double line_width = 0.22, layer_height = 0.02, reach = 0.235;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = GENERATE(false, true);
    CAPTURE(settings.support_rests_on_model);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
                         Point::new_scale(x0, y1) });
    };
    const auto spike = [](double radius) {
        Polygon circle = make_circle(scaled<double>(radius), scaled<double>(0.005));
        circle.translate(Point::new_scale(0.6, 0.));
        return circle;
    };
    const double first_gap = 1.2, whole = 0.5, least = 0.3;
    const size_t num_layers = 21, roof_layer = num_layers - 1;
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers), model_near(num_layers);
    roofs[roof_layer] = { rectangle(-1.9, -1.9, 1.9, 1.9) };
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = diff(Polygons{ rectangle(-2., -2., 2., 2.) }, Polygons{ spike(0.8) });
        bodies[i]      = &layer;
        model[i]       = { spike(i == 0 ? first_gap : whole), rectangle(-3., -3., -0.6, 3.) };
        model_near[i]  = { spike(least), rectangle(-3., -3., -2., 3.) };
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width, {}, {}, {}, {}, model_near, 0, 0, {},
        diff(Polygons{ spike(first_gap) }, Polygons{ spike(least) }));
    // Every point of the roof there lies within reach of the walls or the trees.
    const SupportGeneratorLayer &top = storage[roof_layer - 1];
    Polygons held = diff(top.polygons, offset(top.polygons, - float(settings.support_line_width)));
    append(held, top.inner_trees);
    CHECK(diff(Polygons{ rectangle(-1.9, -1.9, -0.6, 1.9) }, offset(union_(held), scaled<float>(reach + 0.01)))
              .empty());
    for (size_t i = 0; i < roof_layer; ++ i) {
        CAPTURE(i);
        const double kept_off = std::max(whole, first_gap - 0.5 * line_width * double(i));
        CHECK(intersection(storage[i].inner_trees, Polygons{ spike(kept_off - 0.01) }).empty());
    }
}

TEST_CASE("Organic trees hold up a strip of a body narrower than a line over the inside of the body below", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a preferred one of 25 and a
    // diameter angle of 5. A body 6 mm square, hollow, and on its top layer a body 4 mm square over its inside, with a
    // hole leaving a strip 0.13 mm wide along one side: narrower than a line, the paths print it as a bead along its
    // middle, which the trees of the layer below hold up as they do the walls.
    const double line_width = 0.22, layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const Polygon wide({ Point::new_scale(-3., -3.), Point::new_scale(3., -3.), Point::new_scale(3., 3.),
                         Point::new_scale(-3., 3.) });
    const Polygon top({ Point::new_scale(-2., -2.), Point::new_scale(2., -2.), Point::new_scale(2., 2.),
                        Point::new_scale(-2., 2.) });
    const Polygon hole({ Point::new_scale(-1.5, -1.5), Point::new_scale(1.5, -1.5), Point::new_scale(1.5, 1.87),
                         Point::new_scale(-1.5, 1.87) });
    const size_t num_layers = 20;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = i + 1 < num_layers ? Polygons{ wide } : diff(Polygons{ top }, Polygons{ hole });
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, settings.support_line_width,
        settings.support_line_width);
    const SupportGeneratorLayer &below = storage[num_layers - 2];
    REQUIRE_FALSE(below.inner_trees.empty());
    // The middle of the strip lies within a line of the trees, as the walls do.
    const Polygons held = offset(below.inner_trees, float(settings.support_line_width + SCALED_EPSILON));
    for (const double x : { -1.2, -0.6, 0., 0.6, 1.2 }) {
        CAPTURE(x);
        CHECK(contains(held, Point::new_scale(x, 1.935)));
    }
}

TEST_CASE("Organic trees take the beads along the middle of a body as wide as they print", "[TreeSupport][Organic][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, layers 0.02 mm, tips 0.8 mm across. A body with a hole 4 mm square, into which a stub 0.42 mm
    // wide runs, narrowing to 0.12 mm over its last 1 mm, printed as a bead along its middle, and on from its end a
    // needle 0.09 mm wide, which prints nothing. The bead ends 0.02 mm into the needle; taken as wide all along as at
    // its widest, it would end 0.13 mm into it. A wall hangs where it runs more than a line past what the layer below
    // prints.
    const double line_width = 0.22, layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const auto rectangle = [](double left, double right, double half) {
        return Polygon({ Point::new_scale(left, -half), Point::new_scale(right, -half), Point::new_scale(right, half),
                         Point::new_scale(left, half) });
    };
    const Polygons ring = diff(Polygons{ rectangle(-4., 4., 4.) }, Polygons{ rectangle(-2., 2., 2.) });
    const auto     body = [&](double end, bool with_needle) {
        Polygons parts = ring;
        parts.push_back(Polygon({ Point::new_scale(-3., -0.21), Point::new_scale(end - 1., -0.21),
            Point::new_scale(end, -0.06), Point::new_scale(end, 0.06), Point::new_scale(end - 1., 0.21),
            Point::new_scale(-3., 0.21) }));
        if (with_needle)
            parts.push_back(rectangle(-3., end + 1., 0.045));
        return union_(parts);
    };
    // The needle on the top layer, the stub ending 0.14 mm past the one below: it holds itself. Or the needle on the
    // layers below, the stub ending 0.3 mm past theirs: the needle does not hold it, a tree does.
    const bool needle_on_top = GENERATE(true, false);
    CAPTURE(needle_on_top);
    const Polygons top   = body(needle_on_top ? -0.66 : -0.5, needle_on_top);
    const Polygons under = body(-0.8, ! needle_on_top);
    const size_t num_layers = 20;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = i + 1 < num_layers ? under : top;
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, settings.support_line_width,
        settings.support_line_width);
    CHECK(storage[num_layers - 2].inner_trees.empty() == needle_on_top);
}

TEST_CASE("Organic trees grow under what lies beside a tab of a body too short to print", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a preferred one of 25 and a
    // diameter angle of 5. A body 6 mm square, hollow, with a hole 3 mm square, and a tab reaching into the hole from
    // its edge: 0.12 mm wide and 0.15 mm long, more than half a line wide, or 0.24 mm wide and 0.25 mm long, more
    // than a line wide, both too short for a bead along their middle, which would be a dot. On the top layer a body
    // 0.28 mm square over the hole, in line with the tab and reaching 0.07 mm over its end: within a line of the tab,
    // but not of the wall along the edge, it stands on a tree.
    const bool wide_tab = GENERATE(false, true);
    CAPTURE(wide_tab);
    const double tab_half = wide_tab ? 0.12 : 0.06, tab_end = wide_tab ? 1.25 : 1.35, top_low = tab_end - 0.21;
    const double line_width = 0.22, layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    const Polygon wide({ Point::new_scale(-3., -3.), Point::new_scale(3., -3.), Point::new_scale(3., 3.),
                         Point::new_scale(-3., 3.) });
    const Polygon hole({ Point::new_scale(-1.5, -1.5), Point::new_scale(1.5, -1.5), Point::new_scale(1.5, 1.5),
                         Point::new_scale(-1.5, 1.5) });
    const Polygon tab({ Point::new_scale(-tab_half, tab_end), Point::new_scale(tab_half, tab_end),
                        Point::new_scale(tab_half, 1.55), Point::new_scale(-tab_half, 1.55) });
    const Polygon top({ Point::new_scale(-0.14, top_low), Point::new_scale(0.14, top_low),
                        Point::new_scale(0.14, top_low + 0.28), Point::new_scale(-0.14, top_low + 0.28) });
    const size_t num_layers = 20;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = i + 1 < num_layers ? union_(diff(Polygons{ wide }, Polygons{ hole }), Polygons{ tab }) :
                                              Polygons{ top };
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, settings.support_line_width,
        settings.support_line_width);
    CHECK_FALSE(intersection(storage[num_layers - 2].inner_trees, Polygons{ top }).empty());
}

TEST_CASE("Organic trees keep out of a hole of a body that opens to the outside below", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A body 6 mm square, 2 mm tall, with a slot 2 mm wide in it: in its upper half a hole of the body, in its lower half
    // open to the outside, as where two branches merge going up around a gap between them. A roof on the top layer over
    // the hole and the body on both sides of it: the trees under it lean toward the nearest walls, those of the hole among
    // them.
    const Polygon square({ Point::new_scale(-3., -3.), Point::new_scale(3., -3.), Point::new_scale(3., 3.), Point::new_scale(-3., 3.) });
    const Polygon hole({ Point::new_scale(-1., -1.), Point::new_scale(1., -1.), Point::new_scale(1., 2.), Point::new_scale(-1., 2.) });
    const Polygon slot({ Point::new_scale(-1., -1.), Point::new_scale(1., -1.), Point::new_scale(1., 3.5), Point::new_scale(-1., 3.5) });
    const Polygon roof({ Point::new_scale(-2.4, -0.4), Point::new_scale(2.4, -0.4), Point::new_scale(2.4, 1.4), Point::new_scale(-2.4, 1.4) });
    const size_t num_layers = 100, opening = 50;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = diff(Polygons{ square }, Polygons{ i < opening ? slot : hole });
        bodies[i]      = &layer;
    }
    roofs.back() = { roof };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach), settings.support_line_width);
    REQUIRE_FALSE(storage[num_layers - 2].inner_trees.empty());
    // What the trees print on the lowest layer of the hole lies within a line and the move of a layer of what the layer
    // below prints, as the end of a tree beside a wall does: none goes down the hole to hang over the slot.
    const Polygons below = union_(storage[opening - 1].polygons, storage[opening - 1].inner_trees);
    CHECK(area(diff(storage[opening].inner_trees, offset(below, float(settings.support_line_width + settings.maximum_move_distance)))) <
        scaled<double>(0.01) * scaled<double>(0.01));
}

TEST_CASE("Organic trees whose way to the wall the model bars go on down as one", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 6 mm across, 2 mm tall, a roof on its top layer over its inside, and the model, which the trees keep out of,
    // between the roof and the nearest wall all the way down: the trees under the roof leaning toward the wall run into it.
    const Polygon trunk = make_circle_num_segments(scale_(3.), 256);
    const Polygon roof({ Point::new_scale(-0.4, 1.2), Point::new_scale(0.4, 1.2), Point::new_scale(0.4, 1.8), Point::new_scale(-0.4, 1.8) });
    const Polygon wall_side({ Point::new_scale(-1., 2.2), Point::new_scale(1., 2.2), Point::new_scale(1., 2.6), Point::new_scale(-1., 2.6) });
    const size_t num_layers = 100;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers, Polygons{ wall_side });
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    roofs.back() = { roof };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach), settings.support_line_width);
    // The trees under the roof start on the layer under it, and none further down: a tree the model stops goes on, rather
    // than a tree growing under its end, to run into the model in turn, and so on down.
    size_t trees = 0;
    size_t tips  = 0;
    for (size_t i = 0; i + 2 < num_layers; ++ i)
        for (const ExPolygon &part : union_ex(storage[i].inner_trees)) {
            ++ trees;
            if (intersection(to_polygons(part), storage[i + 1].inner_trees).empty())
                ++ tips;
        }
    REQUIRE(trees > 0);
    CHECK(tips == 0);
}

TEST_CASE("Organic trees going into a wall end in it and start no tree under them", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.5 mm across, a branch angle of 40
    // degrees, a preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    const double tip_radius = 0.25;
    const double move       = std::tan(40. * M_PI / 180.) * layer_height;
    const double grow       = std::tan(5. * M_PI / 180.) * layer_height;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(tip_radius);
    settings.maximum_move_distance            = scaled<coord_t>(move);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(grow);
    settings.support_rests_on_model           = false;
    // A body 73 mm long and 6 mm deep, 2 mm tall, and on its top layer 24 roof discs 0.3 mm across, 3 mm apart along
    // its long wall, the first one's middle half a millimetre or a millimetre from its outline and each of the others
    // farther by a 24th of the move of a layer than the one before: the trees under them lean into that wall, each
    // reaching it at another point of the move of a layer, the last thing they print beside it as deep as that leaves.
    const size_t count = 24, num_layers = 101, roof_layer = num_layers - 1;
    const double nearest = GENERATE(0.5, 1.);
    CAPTURE(nearest);
    const Polygon outline({ Point::new_scale(0., -3.), Point::new_scale(3. * double(count) + 1., -3.),
                            Point::new_scale(3. * double(count) + 1., 3.), Point::new_scale(0., 3.) });
    std::vector<SupportGeneratorLayer> storage(roof_layer);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    for (size_t k = 0; k < count; ++ k) {
        Polygon disc = make_circle_num_segments(scale_(0.15), 64);
        disc.translate(Point::new_scale(2. + 3. * double(k), -3. + nearest + move * double(k) / double(count)));
        roofs[roof_layer].push_back(std::move(disc));
    }
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { outline };
        bodies[i]      = &layer;
    }
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    REQUIRE_FALSE(storage.back().inner_trees.empty());
    // A tree leans toward the wall by the branch angle less what it widens by, from a tip at most the radius of a roof
    // disc farther from the outline than its middle, until what is left of it inside the wall is too thin to print,
    // and ends there: no tree is left below, as none starts under the last thing a tree printed beside the wall, to
    // go into the wall in turn.
    const double lean   = nearest + move + 0.15 + tip_radius - 1.75 * line_width;
    const size_t lowest = roof_layer - size_t(std::ceil(lean / (move - grow))) - 2;
    for (size_t i = 0; i < lowest; ++ i) {
        CAPTURE(i);
        CHECK(storage[i].inner_trees.empty());
    }
}

TEST_CASE("Organic trees that the model widens under go on down whole beside it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 6 mm across, 2 mm tall, a roof on its top layer over its inside, and the model, which the trees keep out of,
    // between the roof and the nearest wall, its edge coming 0.025 mm nearer the roof a layer going down, more than the
    // branch angle moves a tree: the trees under the roof run into it, and it widens under them.
    const Polygon trunk = make_circle_num_segments(scale_(3.), 256);
    const Polygon roof({ Point::new_scale(-0.4, 1.2), Point::new_scale(0.4, 1.2), Point::new_scale(0.4, 1.8), Point::new_scale(-0.4, 1.8) });
    const size_t num_layers = 100;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
        const double edge = 2.1 - 0.025 * double(num_layers - 1 - i);
        model[i] = { Polygon({ Point::new_scale(-1., edge), Point::new_scale(1., edge), Point::new_scale(1., 2.9), Point::new_scale(-1., 2.9) }) };
    }
    roofs.back() = { roof };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach), settings.support_line_width);
    // The trees under the roof go on down whole, away from the model as it widens under them, rather than shrinking until
    // they end, each with a tree growing under its end, which the model cuts in turn, and so on down.
    double thinnest = std::numeric_limits<double>::max();
    for (size_t i = 1; i + 2 < num_layers; ++ i)
        for (const ExPolygon &part : union_ex(storage[i].inner_trees))
            thinnest = std::min(thinnest, part.area());
    REQUIRE(thinnest < std::numeric_limits<double>::max());
    CHECK(thinnest > 0.8 * M_PI * sqr(scaled<double>(0.4)));
}

TEST_CASE("Organic leaning trees whose way to the wall a roof bars go on down beside it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    const double move = std::tan(40. * M_PI / 180.) * layer_height;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(move);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 6 mm across, 2 mm tall, a roof on its top layer over its inside, and the roofs of something else on every
    // layer under it, which the trees keep out of, between the roof and the nearest wall: the trees under the roof
    // leaning toward the wall run into them.
    const Polygon trunk = make_circle_num_segments(scale_(3.), 256);
    const Polygon roof({ Point::new_scale(-0.4, 1.2), Point::new_scale(0.4, 1.2), Point::new_scale(0.4, 1.8),
                         Point::new_scale(-0.4, 1.8) });
    const Polygon barrier({ Point::new_scale(-1., 2.), Point::new_scale(1., 2.), Point::new_scale(1., 2.6),
                            Point::new_scale(-1., 2.6) });
    const size_t num_layers = 100;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers, Polygons{ barrier }), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    roofs.back() = { roof };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    // Each part of the trees but on the first layer stands on the trees below it: the roofs in their way, the same on
    // every layer, lie beside them, and print their lines inside their outline. And each goes on from the part over it,
    // wider than it by half a line and the move of a layer at most: a tree the roofs stop goes on down beside them,
    // rather than ending beside them, with a tree growing under its end that runs into them in turn, and so on down.
    const float slack = float(scaled<double>(0.5 * line_width + move));
    size_t      parts = 0;
    for (size_t i = 1; i + 1 < num_layers; ++ i) {
        CAPTURE(i);
        const Polygons below = offset(storage[i - 1].inner_trees, float(SCALED_EPSILON));
        for (const ExPolygon &part : union_ex(storage[i].inner_trees)) {
            ++ parts;
            CHECK_FALSE(intersection(to_polygons(part), below).empty());
        }
        if (i + 2 < num_layers)
            CHECK(diff(storage[i].inner_trees, offset(storage[i + 1].inner_trees, slack)).empty());
    }
    REQUIRE(parts > 0);
}

TEST_CASE("Organic leaning trees that a roof stops keep off the model widening under them", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40
    // degrees, a preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    const double move = std::tan(40. * M_PI / 180.) * layer_height;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(move);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A body 16 mm long and 6 mm deep, 3.2 mm tall, a roof on its top layer over its inside, its middle 1.5 mm from
    // its long wall, the roofs of something else on every layer under it between the roof and that wall, all along
    // it, which stop the trees under the roof leaning toward the wall, and the model beside them, which the trees keep
    // out of, its edge coming 0.02 mm nearer them a layer going down: the trees go on down where they stood beside
    // the roofs, and the model widens under them there.
    const Polygon outline({ Point::new_scale(-4., -3.), Point::new_scale(12., -3.), Point::new_scale(12., 3.),
                            Point::new_scale(-4., 3.) });
    const Polygon roof({ Point::new_scale(-0.4, 1.2), Point::new_scale(0.4, 1.2), Point::new_scale(0.4, 1.8),
                         Point::new_scale(-0.4, 1.8) });
    const Polygon barrier({ Point::new_scale(-3.5, 2.), Point::new_scale(11.5, 2.), Point::new_scale(11.5, 2.6),
                            Point::new_scale(-3.5, 2.6) });
    const size_t num_layers = 160;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers, Polygons{ barrier }), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { outline };
        bodies[i]      = &layer;
        const double edge = -0.45 + 0.02 * double(num_layers - 1 - i);
        model[i] = { Polygon({ Point::new_scale(-3.5, 0.6), Point::new_scale(edge, 0.6), Point::new_scale(edge, 2.6),
                               Point::new_scale(-3.5, 2.6) }) };
    }
    roofs.back() = { roof };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    // The trees move away from the model as it widens under them, where they stand beside the roofs as well, and go
    // on down whole: none ends beside the model, cut short by it, with a tree growing under its end, which the model
    // would cut in turn, and so on down, a stack of short tubes along it. Each part but on the first layer stands on
    // the trees below it, and goes on from the part over it, wider than it by half a line and the move of a layer at
    // most. And the trees stand beside the roofs from halfway down at the latest, stopped by them.
    const float    slack      = float(scaled<double>(0.5 * line_width + move));
    const Polygons near_roofs = offset(Polygons{ barrier }, float(scaled<double>(0.01)));
    size_t         parts      = 0;
    for (size_t i = 1; i + 1 < num_layers; ++ i) {
        CAPTURE(i);
        if (i < num_layers / 2)
            CHECK_FALSE(intersection(storage[i].inner_trees, near_roofs).empty());
        const Polygons below = offset(storage[i - 1].inner_trees, float(SCALED_EPSILON));
        for (const ExPolygon &part : union_ex(storage[i].inner_trees)) {
            ++ parts;
            CHECK_FALSE(intersection(to_polygons(part), below).empty());
        }
        if (i + 2 < num_layers)
            CHECK(diff(storage[i].inner_trees, offset(storage[i + 1].inner_trees, slack)).empty());
    }
    REQUIRE(parts > 0);
}

TEST_CASE("Organic trees end on a roof below only where it reaches under the middle of their last bead", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 6 mm across, a roof 1 mm by 0.6 mm in its middle on every layer but the top one, and the last part of a
    // tree on the top layer beside the roof, a little more than a line deep, which prints one loop, half a line in from
    // its outline: reaching over the roof by two thirds, a third or an eighth of a line, by a micrometre, as rounding
    // leaves a tree that the roof on its layer cut where the roof below shares its outline, touching it, or 0.03 mm
    // from it.
    const double gap = GENERATE(-0.15, -0.08, -0.03, -0.001, 0., 0.03);
    CAPTURE(gap);
    const Polygon trunk = make_circle_num_segments(scale_(3.), 256);
    const Polygon roof({ Point::new_scale(-0.5, -0.6), Point::new_scale(0.5, -0.6), Point::new_scale(0.5, 0.),
                         Point::new_scale(-0.5, 0.) });
    const Polygon end({ Point::new_scale(-0.17, gap), Point::new_scale(0.17, gap), Point::new_scale(0.17, gap + 0.26),
                        Point::new_scale(-0.17, gap + 0.26) });
    const size_t num_layers = 31;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers, Polygons{ roof }), model(num_layers);
    roofs.back().clear();
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    storage.back().inner_trees = { end };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    // The roof prints its lines inside its outline, and under the edge of the loop only it leaves the loop over
    // nothing: a tree grows under such an end, beside the roof, and not under one whose loop the roof holds.
    CHECK(intersection(Polygons{ end }, storage[num_layers - 2].inner_trees).empty() == (- gap > 0.5 * line_width));
}

TEST_CASE("Organic trees grow under each loop of a merged tree that nothing holds", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.1 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.1;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 6 mm across, a roof in its middle on every layer but the top one, and on the top layer two trees grown
    // together by a neck much narrower than a line, which print a loop each: one over the roof, the other beside it,
    // all of it within a line and the move of a layer of the roof. Or both over it, or the other is a dot, left out.
    const auto [edge, dot] = GENERATE(table<double, bool>({ { 0.3, false }, { 0.6, false }, { 0.3, true } }));
    CAPTURE(edge, dot);
    const auto rectangle = [](const double x, const double y0, const double y1) {
        return Polygon({ Point::new_scale(-x, y0), Point::new_scale(x, y0), Point::new_scale(x, y1),
                         Point::new_scale(-x, y1) });
    };
    const Polygon trunk = make_circle_num_segments(scale_(3.), 256);
    const Polygon other = dot ? rectangle(0.13, 0.31, 0.56) : rectangle(0.2, 0.31, 0.58);
    const size_t num_layers = 21;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers, Polygons{ rectangle(0.5, -0.6, edge) }), model(num_layers);
    roofs.back().clear();
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    storage.back().inner_trees = union_(Polygons{ rectangle(0.2, 0., 0.3), rectangle(0.02, 0.29, 0.32), other });
    REQUIRE(union_ex(storage.back().inner_trees).size() == 1);
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    // The loop beside the roof is printed over nothing, whatever holds the one it is grown together with.
    CHECK(intersection(Polygons{ other }, storage[num_layers - 2].inner_trees).empty() == (dot || edge > 0.5));
}

TEST_CASE("Organic trees grow under the middle of each loop of a merged tree over nothing", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.1 mm, tips two lines across, a branch angle of 40
    // degrees, a preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.1;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(line_width);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 6 mm across, and on its top layer two trees grown together by a neck much narrower than a line, which
    // print a loop each. A tip under the first loop, in the middle of the trunk, lies within a line and the move of a
    // layer of all of the second, and reaches under the edge of it.
    const auto rectangle = [](const double x, const double y0, const double y1) {
        return Polygon({ Point::new_scale(-x, y0), Point::new_scale(x, y0), Point::new_scale(x, y1),
                         Point::new_scale(-x, y1) });
    };
    const Polygon trunk = make_circle_num_segments(scale_(3.), 256);
    const size_t num_layers = 21;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    storage.back().inner_trees = union_(Polygons{ rectangle(0.2, -0.2, 0.1), rectangle(0.02, 0.09, 0.16),
                                                  rectangle(0.2, 0.15, 0.41) });
    REQUIRE(union_ex(storage.back().inner_trees).size() == 1);
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    const Polygons &below = storage[num_layers - 2].inner_trees;
    for (const double middle : { -0.05, 0.28 }) {
        CAPTURE(middle);
        CHECK(std::any_of(below.begin(), below.end(), [middle](const Polygon &polygon) {
            return polygon.contains(Point::new_scale(0., middle)); }));
    }
}

TEST_CASE("Organic trees that only come near a wall go on down where the wall below holds only their edge", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.1 mm, tips two lines across, a branch angle of 40
    // degrees, a preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.1;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(line_width);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // The end of a tree on the top layer of a body 6 mm across, and the inside of the wall of the body 0 to 0.3 lines
    // beside it there, and under the outer 0.1 lines of it from the next layer on down. The paths print the end a
    // quarter of a line toward the wall: it is fused with the wall of its layer, and so held, only where it goes into
    // it by more than a hair.
    const double gap = GENERATE(0., 0.07, 0.13, 0.2, 0.3);
    CAPTURE(gap);
    const auto rectangle = [](const double x, const double y0, const double y1) {
        return Polygon({ Point::new_scale(-x, y0), Point::new_scale(x, y0), Point::new_scale(x, y1),
                         Point::new_scale(-x, y1) });
    };
    const double  edge = 1.26;
    const Polygon end  = rectangle(0.17, edge - 0.26, edge);
    const size_t num_layers = 21;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { rectangle(3., -3., edge + ((i + 1 < num_layers ? -0.1 : gap) + 0.75) * line_width) };
        bodies[i]      = &layer;
    }
    storage.back().inner_trees = { end };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    CHECK(intersection(Polygons{ end }, storage[num_layers - 2].inner_trees).empty() == (gap < 0.1));
}

TEST_CASE("Organic trees go on down past a corner of a roof too sharp for its bead", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.1 mm, tips 0.8 mm across or two lines, a branch angle of
    // 40 degrees, a preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.1;
    const double tip_radius = GENERATE(0.4, 0.22);
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(tip_radius);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 6 mm across, with the end of a tree in its middle on the top layer, and below it a corner of 50 degrees
    // of a roof, or of the narrow part of a base interface. Their beads run half a line inside their outline and leave
    // the tip of the corner bare, 0.15 mm of it: it holds the tree only where it reaches that much farther than under
    // the middle of its bead. Reaching past the middle of a tip of two lines, a corner would leave nothing of it to
    // print.
    const double tip  = GENERATE(-0.03, 0.01, 0.05, 0.15, 0.25);
    const bool   base = GENERATE(false, true);
    CAPTURE(tip_radius, tip, base);
    const double   lowest = -0.06, bare = 0.5 * line_width * (1. / std::sin(25. * M_PI / 180.) - 1.);
    const double   across = 1.5 * std::tan(25. * M_PI / 180.);
    const Polygon  corner({ Point::new_scale(-across, tip - 1.5), Point::new_scale(across, tip - 1.5),
                            Point::new_scale(0., tip) });
    const Polygon  trunk = make_circle_num_segments(scale_(3.), 256);
    const size_t   num_layers = 21;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        if (i + 1 < num_layers)
            (base ? layer.narrow_interface : roofs[i]) = { corner };
        bodies[i]      = &layer;
    }
    const Polygons end{ Polygon({ Point::new_scale(-0.13, -0.17), Point::new_scale(0.13, -0.17),
                                  Point::new_scale(0.13, 0.17), Point::new_scale(-0.13, 0.17) }) };
    storage.back().inner_trees = end;
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    CHECK(intersection(end, storage[num_layers - 2].inner_trees).empty() == (tip - bare > lowest));
}

TEST_CASE("Organic tips that a roof would cut to nothing start beside it", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips two lines across, a branch angle of 40
    // degrees, a preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(line_width);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A trunk 6 mm across, a roof on every layer but the top one, and the last part of a tree on the top layer, its
    // middle 0.01 to 0.15 mm beside the roof, so that the roof below holds the edge of its loop at most. Of a tip right
    // under the middle of it the roof leaves too little for a loop at the least of these.
    const double beside = GENERATE(0.01, 0.02, 0.04, 0.1, 0.15);
    CAPTURE(beside);
    const double  middle = 0.3 + beside;
    const Polygon trunk  = make_circle_num_segments(scale_(3.), 256);
    const Polygon roof({ Point::new_scale(-0.5, -0.6), Point::new_scale(0.5, -0.6), Point::new_scale(0.5, 0.3),
                         Point::new_scale(-0.5, 0.3) });
    const Polygon end({ Point::new_scale(-0.17, middle - 0.118), Point::new_scale(0.17, middle - 0.118),
                        Point::new_scale(0.17, middle + 0.118), Point::new_scale(-0.17, middle + 0.118) });
    const size_t num_layers = 31;
    std::vector<SupportGeneratorLayer> storage(num_layers);
    std::vector<Polygons> roofs(num_layers, Polygons{ roof }), model(num_layers);
    roofs.back().clear();
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { trunk };
        bodies[i]      = &layer;
    }
    storage.back().inner_trees = { end };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    // The tree under it holds the middle of it, and keeps out of the roof.
    const Polygons &below = storage[num_layers - 2].inner_trees;
    CHECK(std::any_of(below.begin(), below.end(), [middle](const Polygon &polygon) {
        return polygon.contains(Point::new_scale(0., middle)); }));
    CHECK(intersection(below, offset(Polygons{ roof }, - float(SCALED_EPSILON))).empty());
}

TEST_CASE("Organic trees beside a roof go on down where the wall below holds only the edge of their last bead", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.22 mm wide, 0.25 mm apart in the base, layers 0.02 mm, tips 0.8 mm across, a branch angle of 40
    // degrees, a preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.22, spacing = 0.25, reach = 0.5 * (spacing + line_width), layer_height = 0.02;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * M_PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * M_PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * M_PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A body 6 mm across with a small roof on its top layer, and the roofs of something else between that one and the
    // nearest wall, which stop the tree under it leaning there. From some layer on down the body ends there instead:
    // the inside of its wall lies a little behind the outline those roofs had, so that no more is left of the tree
    // beside it after its next move, and under the last part it printed there by a quarter of a line. The heights of
    // that layer lie closer than the tree takes to grow by the move of a layer, so that it stands there as deep in the
    // roofs as it may.
    const size_t num_layers = 101, last = GENERATE(24, 27, 30, 33);
    const double back = GENERATE(0., 0.01);
    // Above, the body ends far behind the roofs, or in them: its wall lies under them there, where they print and it
    // does not, so that the tree beside them is fused with no wall.
    const double above = GENERATE(3., 2.176);
    // A notch in the roofs leaves a stub of that wall bare beside the tree, too short to print.
    const bool   notch = GENERATE(false, true);
    CAPTURE(last, back, above, notch);
    const auto rectangle = [](const double y0, const double y1, const double x) {
        return Polygon({ Point::new_scale(-x, y0), Point::new_scale(x, y0), Point::new_scale(x, y1),
                         Point::new_scale(-x, y1) });
    };
    Polygon disc = make_circle_num_segments(scale_(0.15), 64);
    disc.translate(Point::new_scale(0., 1.5));
    std::vector<SupportGeneratorLayer> storage(num_layers - 1);
    std::vector<Polygons> roofs(num_layers), model(num_layers);
    SupportGeneratorLayersPtr bodies(num_layers, nullptr);
    for (size_t i = 0; i < storage.size(); ++ i) {
        SupportGeneratorLayer &layer = storage[i];
        layer.bottom_z = layer_height * double(i);
        layer.print_z  = layer.bottom_z + layer_height;
        layer.height   = layer_height;
        layer.polygons = { rectangle(-3., i < last ? 2. - back + 0.75 * line_width : above, 3.) };
        bodies[i]      = &layer;
        if (i >= last)
            roofs[i] = { rectangle(2., 2.6, 1.) };
        if (i >= last && notch)
            roofs[i] = diff(roofs[i], Polygons{ Polygon({ Point::new_scale(-0.06, 1.99), Point::new_scale(0.06, 1.99),
                                                          Point::new_scale(0., 2.1) }) });
    }
    roofs.back() = { disc };
    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
        settings.support_line_width);
    // Beside the roofs nothing holds the loop of that last part: a tree goes on under the middle of it. That one is
    // fused with the wall beside it, leans into it by the branch angle less what it widens by, and ends in it once the
    // loop left of it is too short to print, from a tip right beside the wall at most: no stack of tubes goes on down.
    const double lean   = 0.4 + line_width - 1.2 * line_width;
    const size_t lowest = last - size_t(std::ceil(lean / ((std::tan(40. * M_PI / 180.) - std::tan(5. * M_PI / 180.)) *
        layer_height)));
    const Polygons middle = offset(storage[last].inner_trees, - float(settings.support_line_width / 2));
    REQUIRE_FALSE(middle.empty());
    CHECK_FALSE(intersection(middle, storage[last - 1].inner_trees).empty());
    for (size_t i = 0; i < lowest; ++ i) {
        CAPTURE(i);
        CHECK(storage[i].inner_trees.empty());
    }
}

TEST_CASE("Organic trees going into a wall a roof cuts open grow the same whatever else the body holds", "[TreeSupport][Material][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // Lines 0.42 mm wide, 1 mm apart in the base, layers 0.2 mm, tips 0.8 mm across, a branch angle of 40 degrees, a
    // preferred one of 25 and a diameter angle of 5.
    const double line_width = 0.42, spacing = 1., reach = 0.5 * (spacing + line_width), layer_height = 0.2;
    TreeSupportSettings settings;
    settings.support_line_width               = scaled<coord_t>(line_width);
    settings.layer_height                     = scaled<coord_t>(layer_height);
    settings.min_radius                       = scaled<coord_t>(0.4);
    settings.maximum_move_distance            = scaled<coord_t>(std::tan(40. * PI / 180.) * layer_height);
    settings.maximum_move_distance_slow       = scaled<coord_t>(std::tan(25. * PI / 180.) * layer_height);
    settings.branch_radius_increase_per_layer = scaled<double>(std::tan(5. * PI / 180.) * layer_height);
    settings.support_rests_on_model           = false;
    // A round body 40 mm across. A roof on its upper layers lies over a stretch of its wall, 40 to 25 degrees below X,
    // and leaves the wall there open, and a tree under a small roof on the top layer leans into the wall beside it.
    // What the trees meet is looked at near them only; with more small roofs on the other sides of the body, all over
    // it.
    const double angle = GENERATE(-14., -10.) * PI / 180.;
    const double off   = GENERATE(1., 2.);
    const double turn  = GENERATE(0., 90.) * PI / 180.;
    CAPTURE(angle, off, turn);
    const double  radius = 20.;
    const Polygon body   = make_circle_num_segments(scale_(radius), 256);
    const auto    dot    = [radius, off, turn](const double at) {
        Polygon disc = make_circle_num_segments(scale_(0.3), 32);
        disc.translate(Point::new_scale((radius - off) * std::cos(at + turn), (radius - off) * std::sin(at + turn)));
        return disc;
    };
    Polygon    patch;
    const auto add = [&patch, turn](const double r, const double degrees) {
        const double at = degrees * PI / 180. + turn;
        patch.points.push_back(Point::new_scale(r * std::cos(at), r * std::sin(at)));
    };
    for (const double at : { -40., -35., -30., -25. })
        add(radius + 1., at);
    for (const double at : { -25., -30., -35., -40. })
        add(radius - 1.5, at);
    const size_t num_layers = 31, roof_layer = num_layers - 1, first_patch = 8;
    const auto trees = [&](const bool more) {
        std::vector<SupportGeneratorLayer> storage(roof_layer);
        std::vector<Polygons> roofs(num_layers), model(num_layers);
        roofs[roof_layer] = { dot(angle) };
        if (more)
            for (const double at : { 0.5 * PI, PI, 1.3 * PI })
                roofs[roof_layer].push_back(dot(at));
        SupportGeneratorLayersPtr bodies(num_layers, nullptr);
        for (size_t i = 0; i < storage.size(); ++ i) {
            SupportGeneratorLayer &layer = storage[i];
            layer.bottom_z = layer_height * double(i);
            layer.print_z  = layer.bottom_z + layer_height;
            layer.height   = layer_height;
            layer.polygons = { body };
            bodies[i]      = &layer;
            if (i >= first_patch)
                roofs[i] = { patch };
        }
        organic_grow_trees_inside_hollow_bodies(bodies, roofs, model, settings, scaled<coord_t>(reach),
            settings.support_line_width);
        // Those near the first of the small roofs and the wall there.
        const BoundingBox     near = get_extents(dot(angle)).inflated(scaled<coord_t>(off + 1.));
        std::vector<Polygons> found;
        for (const SupportGeneratorLayer &layer : storage)
            found.push_back(intersection(layer.inner_trees, Polygons{ near.polygon() }));
        return found;
    };
    const std::vector<Polygons> alone = trees(false), among = trees(true);
    REQUIRE_FALSE(alone.back().empty());
    for (size_t i = 0; i < alone.size(); ++ i) {
        CAPTURE(i);
        CHECK(diff(alone[i], offset(among[i], scaled<float>(0.01))).empty());
        CHECK(diff(among[i], offset(alone[i], scaled<float>(0.01))).empty());
    }
}

TEST_CASE("Organic tips under an area interface cover it up to its corners", "[TreeSupport][Interface][Regression]")
{
    using namespace roof_tips_test;
    // Branch Density 20 % spaces the tips 0.22 mm * 100 / 20 + (0.8 mm - 0.22 mm) = 1.68 mm apart.
    const double   spacing = 1.68;
    const Points   tips    = tips_of(cube_interface(), spacing);
    REQUIRE_FALSE(tips.empty());
    // Up to the step between the points tested, every point lies within 0.7 spacing of a tip.
    CHECK(worst_cover(tips, cube_interface()) <= 0.7 * spacing + spacing / 8.);
    // Every convex corner of the interface, one of the notch too, has a tip at its corner inset by half a line.
    for (const Vec2d &corner : {Vec2d(-5.5, -3.65), Vec2d(-3.65, -5.5), Vec2d(5.5, -5.5), Vec2d(5.5, 5.5), Vec2d(-5.5, 5.5)}) {
        CAPTURE(corner.x(), corner.y());
        CHECK(nearest(tips, corner) <= roof_line / 2. * std::sqrt(2.) + 0.001);
    }
}

TEST_CASE("Organic tips under an area interface stay apart at any Branch Density", "[TreeSupport][Interface][Regression]")
{
    using namespace roof_tips_test;
    // Branch Density 20, 30 and 100 %. From about 25 % on, 0.7 of the spacing is less than the least distance between
    // tips, from 50 % on the spacing itself.
    const double connect_length = GENERATE(1.68, 0.22 * 100. / 30. + 0.58, 0.8);
    CAPTURE(connect_length);
    const Points tips = tips_of(cube_interface(), connect_length);
    REQUIRE(tips.size() > 1);
    double closest = std::numeric_limits<double>::max();
    for (size_t i = 0; i < tips.size(); ++ i)
        for (size_t j = i + 1; j < tips.size(); ++ j)
            closest = std::min(closest, (unscaled(tips[i]) - unscaled(tips[j])).norm());
    CHECK(closest >= min_distance - 0.001);
    // They still cover the area, as closely as they may stand.
    const double spacing = std::max(connect_length, min_distance);
    CHECK(worst_cover(tips, cube_interface()) <= std::max(0.7 * spacing, min_distance) + spacing / 8.);
}

TEST_CASE("Organic tips under an area interface lie on a lattice fixed in the object's coordinates", "[TreeSupport][Interface][Regression]")
{
    using namespace roof_tips_test;
    // Tips of flat overhangs stacked above each other line up: an interface moved aside keeps its lattice tips.
    for (const Vec2d &shift : {Vec2d(0., 0.), Vec2d(0.37, 0.21)}) {
        CAPTURE(shift.x(), shift.y());
        const Points tips = tips_of(cube_interface(shift), 1.68);
        CHECK(std::find(tips.begin(), tips.end(), Point(0, 0)) != tips.end());
    }
}

TEST_CASE("Organic tips under an area interface stand at its corners reaching into a hole", "[TreeSupport][Interface][Regression]")
{
    using namespace roof_tips_test;
    // A 10 mm square interface around a 6 mm hole, into which a 2 mm tooth reaches 1.5 mm. The ends of the tooth are
    // convex corners of the interface, though the hole turns the other way there.
    const Polygon outer({Point::new_scale(-5., -5.), Point::new_scale(5., -5.), Point::new_scale(5., 5.), Point::new_scale(-5., 5.)});
    const Polygon hole({Point::new_scale(-3., -3.), Point::new_scale(3., -3.), Point::new_scale(3., 3.), Point::new_scale(-3., 3.)});
    const Polygon tooth({Point::new_scale(-1., 1.5), Point::new_scale(1., 1.5), Point::new_scale(1., 3.), Point::new_scale(-1., 3.)});
    const Polygons area = diff(Polygons{outer}, diff(Polygons{hole}, Polygons{tooth}));
    const Points   tips = tips_of(area, 1.68);
    for (const Vec2d &corner : {Vec2d(-1., 1.5), Vec2d(1., 1.5)}) {
        CAPTURE(corner.x(), corner.y());
        CHECK(nearest(tips, corner) <= roof_line / 2. * std::sqrt(2.) + 0.001);
    }
}

TEST_CASE("Organic tips under an area interface narrower than their least distance stand on its middle line", "[TreeSupport][Interface][Regression]")
{
    using namespace roof_tips_test;
    // A strip 1.1 mm wide and 5 mm long, turned by 30 degrees. Inset by half a line it is 0.88 mm wide, less than the
    // least distance between tips, so only one row of them fits across it.
    const Vec2d   along(std::cos(PI / 6.), std::sin(PI / 6.));
    const Vec2d   across(-along.y(), along.x());
    const auto    at = [&](double u, double v) { const Vec2d p = u * along + v * across; return Point::new_scale(p.x(), p.y()); };
    const Polygon strip({at(-2.5, -0.55), at(2.5, -0.55), at(2.5, 0.55), at(-2.5, 0.55)});
    const Points  tips = tips_of({strip}, 1.68);
    REQUIRE(tips.size() >= 2);
    for (const Point &tip : tips) {
        CAPTURE(unscaled(tip).x(), unscaled(tip).y());
        CHECK(std::abs(unscaled(tip).dot(across)) <= 0.001);
    }
    // The row reaches both ends of the strip inset by half a line, and its tips stay apart.
    for (const double end : {-2.5 + roof_line / 2., 2.5 - roof_line / 2.}) {
        CAPTURE(end);
        CHECK(nearest(tips, end * along) <= 0.001);
    }
    for (size_t i = 0; i < tips.size(); ++ i)
        for (size_t j = i + 1; j < tips.size(); ++ j)
            CHECK((unscaled(tips[i]) - unscaled(tips[j])).norm() >= min_distance - 0.001);
}

TEST_CASE("Organic tips along an overhang line stand no farther apart than the connect length", "[TreeSupport][Tips][Regression]")
{
    using namespace Slic3r;
    // A line 11.5 mm long, as along the edge of a box standing on its edge, or the outline of the sliver a layer of its
    // side overhangs by, 0.01 mm wide and jogging at its ends, sampled 1.313 mm apart, the connect length of tips 0.8 mm
    // across under 0.22 mm lines at a Branch Density of 30 %.
    const double length = 11.5, distance = 1.313;
    const bool   sliver = GENERATE(false, true);
    CAPTURE(sliver);
    const Polyline line = sliver ?
        Polyline(Points{ Point::new_scale(0., 0.01), Point::new_scale(0.06, 0.), Point::new_scale(length - 0.05, 0.),
                         Point::new_scale(length, 0.01), Point::new_scale(0., 0.01) }) :
        Polyline(Points{ Point::new_scale(0., 0.), Point::new_scale(length, 0.) });
    std::vector<double> at;
    for (const Polyline &tips : TreeSupport3D::ensure_maximum_distance_polyline({ line }, scaled<double>(distance), 1))
        for (const Point &tip : tips.points)
            at.push_back(unscaled(tip).x());
    std::sort(at.begin(), at.end());
    REQUIRE(at.size() >= 2);
    // Both ends get a tip, and no gap between two tips is longer than the distance, the last one included.
    CHECK_THAT(at.front(), Catch::Matchers::WithinAbs(0., 0.001));
    CHECK_THAT(at.back(), Catch::Matchers::WithinAbs(length, 0.001));
    for (size_t i = 1; i < at.size(); ++ i) {
        CAPTURE(at[i - 1], at[i]);
        CHECK(at[i] - at[i - 1] <= distance + 0.001);
    }
}

TEST_CASE("Organic tip sampling retains every line at the minimum step", "[TreeSupport][Tips][Regression]")
{
    using namespace Slic3r;
    const double distance = GENERATE(.055, .1, .12);
    const double length = GENERATE(.109, .15, .2, .3, 1., 10.05, 20.03);
    const size_t minimum = GENERATE(size_t(1), size_t(2));
    CAPTURE(distance, length, minimum);
    const Polylines lines{
        Polyline({Point::new_scale(0., 0.), Point::new_scale(length, 0.)}),
        Polyline({Point::new_scale(0., 2.), Point::new_scale(1., 3.)})};
    const auto sampled = TreeSupport3D::ensure_maximum_distance_polyline(lines, scaled<double>(distance), minimum);
    REQUIRE(sampled.size() == lines.size());
    for (size_t i = 0; i < sampled.size(); ++ i) {
        CAPTURE(i);
        REQUIRE(sampled[i].size() >= minimum);
        for (const Point &tip : sampled[i].points)
            CHECK((tip - tip.projection_onto(lines[i])).cast<double>().norm() <= SCALED_EPSILON);
    }
}

TEST_CASE("Organic roof pruning preserves printable tails outside continuing branches", "[TreeSupport][Interface][Regression]")
{
    using namespace Slic3r;
    const double overlap = GENERATE(-.1, 0., .001, .05, .2, 2., 5., 6.);
    const double width = GENERATE(.2, .5, 1.);
    CAPTURE(overlap, width);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0),
            Point::new_scale(x1, y1), Point::new_scale(x0, y1)})};
    };
    SupportGeneratorLayer lower, upper, roof;
    lower.print_z = roof.print_z = 1.;
    lower.bottom_z = roof.bottom_z = .9;
    upper.print_z = 1.1;
    upper.bottom_z = 1.;
    lower.height = upper.height = roof.height = .1;
    lower.polygons = upper.polygons = rectangle(-1., -1., overlap, 1.);
    roof.layer_type = SupporLayerType::TopContact;
    roof.polygons = rectangle(0., -width / 2., 5., width / 2.);
    const Polygons original = roof.polygons;
    SupportGeneratorLayersPtr tops{&roof}, interfaces, base_interfaces;
    TreeSupport3D::organic_remove_roofs_inside_branches(tops, interfaces, base_interfaces,
        {&lower, &upper}, scale_(.82), false, false);
    if (overlap < 5.) {
        REQUIRE(tops.size() == 1);
        CHECK(diff(original, roof.polygons).empty());
        CHECK(diff(roof.polygons, original).empty());
    } else {
        CHECK(tops.empty());
        CHECK(roof.polygons.empty());
    }
}

TEST_CASE("Organic roofs end where a continuing branch covers them unless they carry it", "[TreeSupport][Interface][Regression]")
{
    using namespace Slic3r;
    // The branch would stand on the lines of a sparse roof and hang between them, and hardly holds to a dense one of
    // another filament. A dense one of its own carries it, whole.
    const auto [sparse, own_filament] = GENERATE(table<bool, bool>({{true, false}, {false, true}, {false, false}}));
    CAPTURE(sparse, own_filament);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0),
            Point::new_scale(x1, y1), Point::new_scale(x0, y1)})};
    };
    const double line = .4;
    // The roof, the branch on its layer and on the layer above, and what of the roof is to go.
    struct Case { const char *name; Polygons roof, branch, above, removed; };
    const Case fixture = GENERATE_COPY(
        // Half of the roof lies beside the branch.
        Case{"half", rectangle(0., 0., 6., 3.), rectangle(-1., -1., 3., 4.), rectangle(-1., -1., 3., 4.),
             rectangle(0., 0., 3., 3.)},
        // The branch ends short on the layer above, where only the roof carries its wall: a line under it stays.
        Case{"wall", rectangle(0., 0., 6., 3.), rectangle(-1., -1., 5., 4.), rectangle(-1., -1., 3., 4.),
             rectangle(0., 0., 3. - line, 3.)},
        // Not so under a wall shorter than a millimetre.
        Case{"short wall", rectangle(0., 0., 6., .9), rectangle(-1., -1., 5., 4.), rectangle(-1., -1., 3., 4.),
             rectangle(0., 0., 3., .9)},
        // The roof ends under the wall. The strip that stays is narrower than a line, and not widened: the base prints
        // its wall along it, close enough to carry the wall above.
        Case{"wall over the edge of the roof", rectangle(0., 0., 2.9, 6.), rectangle(-1., -1., 5., 4.),
             rectangle(-1., -1., 3., 4.), rectangle(0., 0., 3. - line, 4.)},
        // The rest is a strip narrower than a line along the branch: it keeps a line of the roof to print with.
        Case{"strip", rectangle(0., 0., 6., 3.), rectangle(-1., -1., 7., 2.8), rectangle(-1., -1., 7., 2.8),
             rectangle(0., 0., 6., 2.8 - line)},
        // The strip lies in the body of its layer, beside a branch that leans away, and prints as body: the roof goes.
        Case{"leaning branch", rectangle(0., 0., 6., 3.), rectangle(-1., -1., 7., 3.), rectangle(-1., -1., 7., 2.9),
             rectangle(0., 0., 6., 3.)},
        // So it does where the roof reaches out of the branch elsewhere.
        Case{"leaning branch in half of the roof", rectangle(0., 0., 6., 3.), rectangle(-1., -1., 3.1, 3.),
             rectangle(-1., -1., 3., 2.9), rectangle(0., 0., 3., 3.)},
        // The strip is nearly a line wide, and the wall above it shorter than a millimetre.
        Case{"wide strip under a short wall", rectangle(0., 0., 3.3, .9), rectangle(-1., -1., 5., 4.),
             rectangle(-1., -1., 3., 4.), rectangle(0., 0., 3.3, .9)},
        // Beyond the body a strip still keeps its line of the roof.
        Case{"strip beside a leaning branch", rectangle(0., 0., 6., 3.1), rectangle(-1., -1., 7., 2.9),
             rectangle(-1., -1., 7., 2.8), rectangle(0., 0., 6., 2.9 - line)},
        // Of a wall that stands on a wall of the branch below for half of it, a line stays under the other half.
        Case{"wall partly on a wall", rectangle(0., 0., 6., 3.),
             union_(rectangle(-1., -1., 3., 1.4), rectangle(-1., 1.2, 5., 4.)), rectangle(-1., -1., 3., 4.),
             diff(rectangle(0., 0., 3., 3.), rectangle(3. - line, 1.2 + line, 3., 3.))},
        // The covered part itself is narrower than a line, or would be beside the line the strip keeps.
        Case{"covered strip", rectangle(0., 0., 6., 3.), rectangle(-1., -1., .3, 4.), rectangle(-1., -1., .3, 4.), {}},
        Case{"narrow roof along a strip", rectangle(0., 0., 6., .8), rectangle(-1., -1., 7., .6),
             rectangle(-1., -1., 7., .6), {}},
        Case{"narrow roof", rectangle(0., 0., 6., .3), rectangle(-1., -1., 3., 1.), rectangle(-1., -1., 3., 1.), {}});
    CAPTURE(fixture.name);
    SupportGeneratorLayer lower, upper, roof;
    lower.print_z = roof.print_z = 1.;
    lower.bottom_z = roof.bottom_z = .9;
    upper.print_z = 1.1;
    upper.bottom_z = 1.;
    lower.height = upper.height = roof.height = .1;
    lower.polygons = fixture.branch;
    upper.polygons = fixture.above;
    // A contact of another filament keeps more beside a leaning branch, see the next test.
    roof.layer_type = own_filament ? SupporLayerType::TopInterface : SupporLayerType::TopContact;
    roof.polygons = fixture.roof;
    SupportGeneratorLayersPtr tops, interfaces, base_interfaces;
    (own_filament ? interfaces : tops).push_back(&roof);
    TreeSupport3D::organic_remove_roofs_inside_branches(tops, interfaces, base_interfaces,
        {&lower, &upper}, scale_(line), sparse, own_filament);
    const Polygons expected = (sparse || own_filament) && ! fixture.removed.empty() ?
        diff(fixture.roof, fixture.removed) : fixture.roof;
    REQUIRE(tops.size() + interfaces.size() == size_t(expected.empty() ? 0 : 1));
    const float tolerance = scaled<float>(.002);
    CHECK(diff(expected, offset(roof.polygons, tolerance)).empty());
    CHECK(diff(roof.polygons, offset(expected, tolerance)).empty());
}

TEST_CASE("Organic contacts of another filament stay beside a leaning branch", "[TreeSupport][Interface][Material][Regression]")
{
    using namespace Slic3r;
    // The strip of the roof beside the branch above may lie under the model, which a base of another filament would
    // stick to. An interface under a contact does not touch the model, and goes with what the branch covers.
    const bool own_filament = GENERATE(true, false);
    const bool contact      = GENERATE(true, false);
    CAPTURE(own_filament, contact);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0),
            Point::new_scale(x1, y1), Point::new_scale(x0, y1)})};
    };
    const double line = .4;
    SupportGeneratorLayer lower, upper, roof;
    lower.print_z = roof.print_z = 1.;
    lower.bottom_z = roof.bottom_z = .9;
    upper.print_z = 1.1;
    upper.bottom_z = 1.;
    lower.height = upper.height = roof.height = .1;
    lower.polygons  = rectangle(-1., -1., 7., 3.);
    upper.polygons  = rectangle(-1., -1., 7., 2.9);
    roof.layer_type = contact ? SupporLayerType::TopContact : SupporLayerType::TopInterface;
    roof.polygons   = rectangle(0., 0., 6., 3.);
    // An interface on the layer below: it stays under what stays of the roof, which would lie on the base there.
    SupportGeneratorLayer foot, under;
    foot.print_z     = under.print_z  = .9;
    foot.bottom_z    = under.bottom_z = .8;
    foot.height      = under.height   = .1;
    foot.polygons    = lower.polygons;
    under.layer_type = SupporLayerType::TopInterface;
    under.polygons   = roof.polygons;
    SupportGeneratorLayersPtr tops, interfaces{&under}, base_interfaces;
    (contact ? tops : interfaces).push_back(&roof);
    TreeSupport3D::organic_remove_roofs_inside_branches(tops, interfaces, base_interfaces,
        {&foot, &lower, &upper}, scale_(line), true, own_filament);
    // What stays keeps a line of the roof beside the strip.
    const Polygons expected = own_filament && contact ? rectangle(0., 2.9 - line, 6., 3.) : Polygons{};
    REQUIRE(tops.size() + interfaces.size() == size_t(expected.empty() ? 0 : 2));
    const float tolerance = scaled<float>(.002);
    for (const SupportGeneratorLayer *layer : {&roof, &under}) {
        CHECK(diff(expected, offset(layer->polygons, tolerance)).empty());
        // But for the hairs clipping leaves along the edges.
        CHECK(opening(diff(layer->polygons, offset(expected, tolerance)), tolerance).empty());
    }
}

TEST_CASE("Organic roofs inside branches go by the bodies as they were before a pass beside changes them", "[TreeSupport][Interface][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // A branch 4 mm wide going up through forty layers, and on all but the top one a sparse roof half in it, half
    // beside it. The half in the branch goes. The pass running beside has the bodies to itself from the start.
    const size_t num_layers = 40;
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygons{ Polygon({ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1) }) };
    };
    const auto roofs_left = [&](const std::function<void(std::vector<SupportGeneratorLayer> &)> &beside) {
        std::vector<SupportGeneratorLayer> storage(num_layers), roofs(num_layers - 1);
        SupportGeneratorLayersPtr          bodies, tops, interfaces, base_interfaces;
        for (std::vector<SupportGeneratorLayer> *layers : { &storage, &roofs })
            for (size_t i = 0; i < layers->size(); ++ i) {
                SupportGeneratorLayer &layer = (*layers)[i];
                const bool             roof  = layers == &roofs;
                layer.layer_type = roof ? SupporLayerType::TopInterface : SupporLayerType::Base;
                layer.bottom_z   = .1 * double(i);
                layer.print_z    = .1 * double(i + 1);
                layer.height     = .1;
                layer.polygons   = roof ? rectangle(0., 0., 6., 3.) : rectangle(-1., -1., 3., 4.);
                (roof ? interfaces : bodies).push_back(&layer);
            }
        std::function<void()> pass;
        if (beside)
            pass = [&] { beside(storage); };
        organic_remove_roofs_inside_branches(tops, interfaces, base_interfaces, bodies, scaled<coord_t>(.4), true,
            false, pass);
        std::vector<Polygons> left;
        for (const SupportGeneratorLayer &roof : roofs)
            left.push_back(roof.polygons);
        return left;
    };
    const std::vector<Polygons> alone = roofs_left({});
    for (const Polygons &roof : alone)
        CHECK_THAT(unscaled(unscaled(area(roof))), Catch::Matchers::WithinAbs(9., .05));
    size_t called = 0;
    CHECK(roofs_left([&called](std::vector<SupportGeneratorLayer> &bodies) {
        ++ called;
        for (SupportGeneratorLayer &body : bodies)
            body.polygons = {};
    }) == alone);
    CHECK(called == 1);
    CHECK_THROWS_AS(roofs_left([](std::vector<SupportGeneratorLayer> &) { throw CanceledException(); }),
        CanceledException);
}

TEST_CASE("Organic bodies take the place of a base interface over the model that prints nothing", "[TreeSupport][Interface][Regression]")
{
    using namespace Slic3r;
    using namespace Slic3r::TreeSupport3D;
    // A bottom interface 0.2 mm wide, half a line, on the middle one of three layers of a body. One of another filament
    // than the base stays, as the base would stick to the model there. Printed as a base interface, by the filament of
    // the base, it gives way to the body, though its layer comes marked as one that holds roofs.
    const bool base_interface = GENERATE(true, false);
    CAPTURE(base_interface);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0),
            Point::new_scale(x1, y1), Point::new_scale(x0, y1)})};
    };
    const coord_t line = scaled<coord_t>(.4);
    std::vector<SupportGeneratorLayer> branch(3);
    for (size_t i = 0; i < branch.size(); ++ i) {
        branch[i].bottom_z = 1. + .2 * double(i);
        branch[i].print_z  = 1.2 + .2 * double(i);
        branch[i].height   = .2;
        branch[i].polygons = rectangle(0., 0., 4., 10.);
    }
    SupportGeneratorLayer strip;
    strip.layer_type = SupporLayerType::TopInterface;
    strip.bottom_z   = 1.2;
    strip.print_z    = 1.4;
    strip.height     = .2;
    strip.polygons   = strip.bottom_interface_polygons = rectangle(1.9, 1., 2.1, 9.);
    SupportGeneratorLayersPtr bodies{&branch[0], &branch[1], &branch[2]}, tops, interfaces, base_interfaces;
    (base_interface ? base_interfaces : interfaces).push_back(&strip);
    organic_remove_roofs_inside_branches(tops, interfaces, base_interfaces, bodies, line, true, true);
    CHECK_FALSE(strip.polygons.empty());
    std::vector<SupportGeneratorLayersPtr> roof_layers{ {}, {&strip}, {} };
    std::vector<Polygons>                  roofs{ {}, strip.polygons, {} };
    organic_leave_out_silent_roofs(bodies, roof_layers, roofs, line, line, scaled<coord_t>(.2), 0, true, true);
    CHECK(strip.polygons.empty() == base_interface);
    CHECK(roofs[1].empty() == base_interface);
}

TEST_CASE("Organic branches keep the bottom interfaces they stand on and no roof on or beside them", "[TreeSupport][Interface][Regression]")
{
    using namespace Slic3r;
    // A top contact over an interface layer inside a branch. The interface layer holds the bottom interface the branch
    // stands on, which stays, and a roof apart from it or right beside it. The roof goes, and so does the contact, also
    // over the bottom interface: all of it, or, where it reaches past the branch, what the branch covers of a sparse
    // one or of one of another filament. A dense one of the filament of the base is not cut: a part of it that reaches
    // past the branch or holds a bottom interface stays whole.
    const auto [sparse, own_filament] = GENERATE(table<bool, bool>({{true, false}, {false, true}, {false, false}}));
    const bool   beside = GENERATE(true, false);
    const double end    = GENERATE(8., 12.);
    const bool   cut    = sparse || own_filament;
    CAPTURE(sparse, own_filament, beside, end);
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0),
            Point::new_scale(x1, y1), Point::new_scale(x0, y1)})};
    };
    const double   line   = .4, branch_end = 9.;
    const Polygons bottom = rectangle(0., 0., 3., 3.);
    const Polygons top    = rectangle(beside ? 3. : 5., 0., end, 3.);
    // The branch on three layers, the roofs on the lower two of them.
    std::vector<SupportGeneratorLayer> branch(3);
    for (size_t i = 0; i < branch.size(); ++ i) {
        branch[i].bottom_z = 1. + .1 * double(i);
        branch[i].print_z  = 1.1 + .1 * double(i);
        branch[i].height   = .1;
        branch[i].polygons = rectangle(-1., -1., branch_end, 4.);
    }
    SupportGeneratorLayer interface, contact;
    interface.layer_type = SupporLayerType::TopInterface;
    contact.layer_type   = SupporLayerType::TopContact;
    interface.bottom_z   = 1.;
    contact.bottom_z     = 1.1;
    for (SupportGeneratorLayer *layer : {&interface, &contact}) {
        layer->print_z = layer->bottom_z + .1;
        layer->height  = .1;
    }
    interface.polygons = contact.polygons = union_(bottom, top);
    interface.bottom_interface_polygons = bottom;
    SupportGeneratorLayersPtr tops{&contact}, interfaces{&interface}, base_interfaces;
    TreeSupport3D::organic_remove_roofs_inside_branches(tops, interfaces, base_interfaces,
        {&branch[0], &branch[1], &branch[2]}, scale_(line), sparse, own_filament);
    const bool     reaches_past = end > branch_end;
    const Polygons past         = reaches_past ? rectangle(branch_end, 0., end, 3.) : Polygons{};
    const Polygons left         = cut ? past : reaches_past ? (beside ? union_(bottom, top) : top) : Polygons{};
    const Polygons expected     = union_(bottom, cut ? past : beside || reaches_past ? top : Polygons{});
    const float    tolerance    = scaled<float>(.002);
    REQUIRE(interfaces.size() == 1);
    CHECK(diff(expected, offset(interface.polygons, tolerance)).empty());
    CHECK(diff(interface.polygons, offset(expected, tolerance)).empty());
    REQUIRE(tops.size() == size_t(left.empty() ? 0 : 1));
    CHECK(diff(left, offset(contact.polygons, tolerance)).empty());
    CHECK(diff(contact.polygons, offset(left, tolerance)).empty());
}

TEST_CASE("Organic bottom interfaces stay whole under a leaning branch", "[TreeSupport][Interface]")
{
    using namespace Slic3r;
    // The branch above ends 0.1 mm short of the side of the sparse interface layer. Such a strip of a roof goes with
    // what the branch covers. The bottom interface keeps it, as it stands on the model.
    const auto rectangle = [](double x0, double y0, double x1, double y1) {
        return Polygons{Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0),
            Point::new_scale(x1, y1), Point::new_scale(x0, y1)})};
    };
    const Polygons bottom = rectangle(0., 0., 3., 3.);
    SupportGeneratorLayer lower, upper, interface;
    lower.bottom_z = interface.bottom_z = .9;
    lower.print_z  = interface.print_z  = upper.bottom_z = 1.;
    upper.print_z  = 1.1;
    lower.height = upper.height = interface.height = .1;
    lower.polygons = rectangle(-1., -1., 7., 3.);
    upper.polygons = rectangle(-1., -1., 7., 2.9);
    interface.layer_type                = SupporLayerType::TopInterface;
    interface.polygons                  = rectangle(0., 0., 6., 3.);
    interface.bottom_interface_polygons = bottom;
    SupportGeneratorLayersPtr tops, interfaces{&interface}, base_interfaces;
    TreeSupport3D::organic_remove_roofs_inside_branches(tops, interfaces, base_interfaces, {&lower, &upper},
        scale_(.4), true, false);
    REQUIRE(interfaces.size() == 1);
    const float tolerance = scaled<float>(.002);
    CHECK(diff(bottom, offset(interface.polygons, tolerance)).empty());
    CHECK(diff(interface.polygons, offset(bottom, tolerance)).empty());
}

TEST_CASE("Organic contacts are held along the axes of what is too narrow for a core of theirs", "[TreeSupport][Interface]")
{
    using namespace Slic3r;
    const coord_t width     = scaled<coord_t>(.4);
    const auto    rectangle = [](double x0, double y0, double x1, double y1) {
        return ExPolygon(Points{Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1)});
    };
    const float tolerance = scaled<float>(.01);
    // A strip narrower than two lines has no core: its axis is held from end to end.
    const Polylines strip = organic_contact_axes(rectangle(0., 0., 6., .6), width);
    CHECK(diff_pl(strip, rectangle(0., .3 - .01, 6., .3 + .01)).empty());
    CHECK(diff_pl(Polylines{Polyline{Point::new_scale(.4, .3), Point::new_scale(5.6, .3)}},
        offset(strip, tolerance)).empty());
    // A square holds its core a line in from its edge, and the axis of an arm of it is held up to that core.
    const ExPolygons whole = union_ex(ExPolygons{rectangle(0., 0., 3., 3.), rectangle(2.9, 1.25, 5., 1.75)});
    REQUIRE(whole.size() == 1);
    const Polylines armed = organic_contact_axes(whole.front(), width);
    CHECK(intersection_pl(armed, offset(rectangle(.4, .4, 2.6, 2.6), - tolerance)).empty());
    CHECK(diff_pl(Polylines{Polyline{Point::new_scale(2.65, 1.5), Point::new_scale(4.7, 1.5)}},
        offset(armed, tolerance)).empty());
}

TEST_CASE("Organic dense interfaces are completed along the arms their beads leave bare", "[TreeSupport][Interface]")
{
    using namespace Slic3r;
    const coord_t width     = scaled<coord_t>(.4);
    const auto    rectangle = [](double x0, double y0, double x1, double y1) {
        return ExPolygon(Points{Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1),
            Point::new_scale(x0, y1)});
    };
    const auto with_arm = [&rectangle](double arm_width) {
        const ExPolygons whole = union_ex(ExPolygons{rectangle(0., 0., 3., 3.),
            rectangle(2.9, 1.5 - .5 * arm_width, 5., 1.5 + .5 * arm_width)});
        REQUIRE(whole.size() == 1);
        return whole.front();
    };
    // The beads of the pattern cover the square and the start of an arm of it wide enough for one bead only.
    const Polygons beads = to_polygons(ExPolygons{rectangle(0., 0., 3.2, 3.)});
    // The path runs along the arm from the beads to half a line short of its end, so that its bead stays within.
    const Polylines paths = organic_interface_gap_paths(with_arm(.5), beads, width);
    CHECK(intersection_pl(paths, offset(beads, - scaled<float>(.01))).empty());
    CHECK(diff_pl(Polylines{Polyline{Point::new_scale(3.25, 1.5), Point::new_scale(4.7, 1.5)}},
        offset(paths, scaled<float>(.01))).empty());
    CHECK(diff_pl(paths, offset(with_arm(.5), - 0.5f * float(width) + scaled<float>(.01))).empty());
    // The beads that cover the arm too leave nothing to complete, and an arm narrower than a line holds no bead.
    CHECK(organic_interface_gap_paths(with_arm(.5), to_polygons(ExPolygons{rectangle(0., 0., 5., 3.)}), width).empty());
    CHECK(organic_interface_gap_paths(with_arm(.3), beads, width).empty());
}
