#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <utility>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtraBridgeLayer.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/libslic3r.h"

using namespace Slic3r;

namespace {

// The loop body split_second_bridge_layer replaced, as it was: every stInternal surface clipped
// with every bridge and every top surface of the layer.
Surfaces reference_split(Surfaces &&top_surfs, const Polygons &polygons_bridge, float offset_distance)
{
    Surfaces new_surfaces;
    ExPolygons same_layer_top_expanded;
    {
        ExPolygons same_layer_top;
        for (const Surface &s : top_surfs)
            if (s.surface_type == stTop)
                same_layer_top.push_back(s.expolygon);
        if (! same_layer_top.empty())
            same_layer_top_expanded = offset_ex(same_layer_top, offset_distance);
    }
    for (Surface &s_up : top_surfs) {
        if (s_up.surface_type != stInternal) {
            new_surfaces.push_back(std::move(s_up));
            continue;
        }
        Polygons p_up = to_polygons(s_up);
        ExPolygons overlap = intersection_ex(p_up, polygons_bridge, ApplySafetyOffset::Yes);
        overlap = offset_ex(shrink_ex(overlap, offset_distance), offset_distance);
        if (! same_layer_top_expanded.empty() && ! overlap.empty())
            overlap = diff_ex(overlap, same_layer_top_expanded, ApplySafetyOffset::Yes);
        ExPolygons remainder = diff_ex(p_up, overlap, ApplySafetyOffset::Yes);
        for (auto &ex : union_safety_offset_ex(remainder))
            new_surfaces.emplace_back(stInternal, ex);
        for (auto &ex : union_safety_offset_ex(overlap))
            new_surfaces.emplace_back(stInternalAfterExternalBridge, ex);
    }
    return new_surfaces;
}

Polygon hexagon(double cx, double cy, double radius)
{
    Polygon out;
    for (int k = 0; k < 6; ++k) {
        const double a = PI / 3. * k;
        out.points.emplace_back(scaled(cx + radius * std::cos(a)), scaled(cy + radius * std::sin(a)));
    }
    return out;
}

struct Layer
{
    Surfaces above;
    Polygons bridges_below;
};

// A honeycomb of n x n islands, as a flag's base cut at one height. Above: hexagons of internal infill,
// every seventh one top surface. Below: bridges under most of them, shifted so each covers part of its
// island, every fifth one with a hole and every third island also touched by its neighbour's bridge.
Layer honeycomb(int n)
{
    Layer layer;
    const double radius = 3., pitch = 7.;
    for (int row = 0; row < n; ++row)
        for (int col = 0; col < n; ++col) {
            const int    idx = row * n + col;
            const double cx  = col * pitch + (row % 2) * pitch / 2.;
            const double cy  = row * pitch * 0.87;
            layer.above.emplace_back(idx % 7 == 3 ? stTop : stInternal, ExPolygon(hexagon(cx, cy, radius)));
            if (idx % 4 == 1)
                continue;
            layer.bridges_below.emplace_back(hexagon(cx + 1.5, cy, radius));
            if (idx % 5 == 2) {
                Polygon hole = hexagon(cx + 1.5, cy, 0.8);
                hole.reverse();
                layer.bridges_below.emplace_back(std::move(hole));
            }
            if (idx % 3 == 0)
                layer.bridges_below.emplace_back(hexagon(cx + pitch / 2., cy, radius));
        }
    return layer;
}

ExPolygons of_type(const Surfaces &surfaces, SurfaceType type)
{
    ExPolygons out;
    for (const Surface &s : surfaces)
        if (s.surface_type == type)
            out.push_back(s.expolygon);
    return out;
}

size_t count_of_type(const Surfaces &surfaces, SurfaceType type) { return of_type(surfaces, type).size(); }

const float offset_distance = float(scaled(0.9));

} // namespace

TEST_CASE("The second bridge layer splits a layer of many islands as the full clip did", "[ExtraBridgeLayer]")
{
    Layer layer = honeycomb(16);
    Surfaces expected = reference_split(Surfaces(layer.above), layer.bridges_below, offset_distance);
    Surfaces got      = split_second_bridge_layer(Surfaces(layer.above), layer.bridges_below, offset_distance);

    REQUIRE(count_of_type(expected, stInternalAfterExternalBridge) > 50);
    for (SurfaceType type : {stInternal, stInternalAfterExternalBridge, stTop}) {
        CAPTURE(int(type));
        const ExPolygons a = of_type(expected, type);
        const ExPolygons b = of_type(got, type);
        CHECK(b.size() == a.size());
        CHECK(diff_ex(a, b).empty());
        CHECK(diff_ex(b, a).empty());
    }
    CHECK(got.size() == expected.size());
}

TEST_CASE("The second bridge layer splits islands inside one large top surface as the full clip did", "[ExtraBridgeLayer]")
{
    // One top surface around every island: a single ExPolygon whose holes hold the islands, so its
    // box overlaps all of them and only its single rings tell the near holes from the far ones.
    Layer      layer = honeycomb(12);
    const auto islands = of_type(layer.above, stInternal);
    ExPolygon  top(Polygon({ { scaled(-10.), scaled(-10.) }, { scaled(100.), scaled(-10.) }, { scaled(100.), scaled(90.) }, { scaled(-10.), scaled(90.) } }));
    for (const ExPolygon &island : islands) {
        const Point c    = island.contour.bounding_box().center();
        Polygon     hole = hexagon(unscaled(c.x()), unscaled(c.y()), 3.4);
        hole.reverse();
        top.holes.emplace_back(std::move(hole));
    }
    Surfaces above;
    above.emplace_back(stTop, top);
    for (const ExPolygon &island : islands)
        above.emplace_back(stInternal, island);

    Surfaces expected = reference_split(Surfaces(above), layer.bridges_below, offset_distance);
    Surfaces got      = split_second_bridge_layer(Surfaces(above), layer.bridges_below, offset_distance);
    REQUIRE(count_of_type(expected, stInternalAfterExternalBridge) > 10);
    for (SurfaceType type : {stInternal, stInternalAfterExternalBridge, stTop}) {
        CAPTURE(int(type));
        const ExPolygons a = of_type(expected, type);
        const ExPolygons b = of_type(got, type);
        CHECK(b.size() == a.size());
        CHECK(diff_ex(a, b).empty());
        CHECK(diff_ex(b, a).empty());
    }
}

TEST_CASE("The second bridge layer makes no bridge where none lies under an island", "[ExtraBridgeLayer]")
{
    Layer layer = honeycomb(4);
    const Polygons far_bridges { hexagon(1000., 1000., 3.) };
    Surfaces expected = reference_split(Surfaces(layer.above), far_bridges, offset_distance);
    Surfaces got      = split_second_bridge_layer(Surfaces(layer.above), far_bridges, offset_distance);
    CHECK(count_of_type(got, stInternalAfterExternalBridge) == 0);
    CHECK(count_of_type(got, stInternal) == count_of_type(layer.above, stInternal));
    CHECK(diff_ex(of_type(got, stInternal), of_type(expected, stInternal)).empty());
    CHECK(diff_ex(of_type(expected, stInternal), of_type(got, stInternal)).empty());
}

TEST_CASE("The second bridge layer of many islands takes time in proportion to them", "[ExtraBridgeLayer]")
{
    // Each island clipped with the whole layer's bridges took time in the square of the islands:
    // a flag of 4,500 hexagons sat for over an hour in "Generating infill regions".
    // The best of several runs, so a pause of the machine during one run does not fail the ratios.
    auto seconds = [](auto &&run) {
        double best = 1e9;
        for (int i = 0; i < 3; ++i) {
            const auto start = std::chrono::steady_clock::now();
            run();
            best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        }
        return best;
    };
    Layer fewer = honeycomb(20), more = honeycomb(40);
    const double reference = seconds([&] { reference_split(Surfaces(fewer.above), fewer.bridges_below, offset_distance); });
    const double t_small   = seconds([&] { split_second_bridge_layer(Surfaces(fewer.above), fewer.bridges_below, offset_distance); });
    const double t_large   = seconds([&] { split_second_bridge_layer(Surfaces(more.above), more.bridges_below, offset_distance); });
    CAPTURE(reference, t_small, t_large);
    // Four times the islands: about four times the time, never the sixteen the square would take.
    CHECK(t_large < 8. * t_small + 0.05);
    CHECK(t_small * 4. < reference);
}
