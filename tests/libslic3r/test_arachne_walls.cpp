// Test file for Arachne wall generation
// 
// Tests for duplicate/coinciding wall segment detection in Arachne output.
// 
// This test reproduces an issue where Arachne generates duplicate extrusion
// segments at certain min_bead_width settings. The test uses a polygon with
// an outer rectangle (0,0)-(20,20) and an inner cutout (0.5,0.5)-(19.5,19.5).
//
// With precise_outer_wall enabled and min_bead_width at 50% (0.20mm), Arachne
// generates two separate closed contours that share a coinciding edge at y=19.75.
// At 60% (0.24mm), Arachne handles this differently and avoids the duplicate.
//
// Parameters are based on "0.28mm Extra Draft @BBL X1C" profile with:
// - 0.4mm nozzle, 0.28mm layer height
// - outer_wall_line_width: 0.42mm, inner_wall_line_width: 0.45mm
// - wall_loops: 2, precise_outer_wall: enabled

#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/catch_message.hpp>
#include "libslic3r/AABBTreeLines.hpp"
#include "libslic3r/Arachne/WallToolPaths.hpp"
#include "libslic3r/Arachne/OverhangWallOverlap.hpp"
#include "libslic3r/Arachne/SkeletalTrapezoidation.hpp"
#include "libslic3r/Arachne/utils/ExtrusionLine.hpp"
#include "libslic3r/Arachne/BeadingStrategy/BeadingStrategyFactory.hpp"
#include "libslic3r/Arachne/BeadingStrategy/BeadingStrategy.hpp"
#include "libslic3r/Feature/FuzzySkin/FuzzySkin.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Geometry/Voronoi.hpp"
#include "libslic3r/Arachne/utils/PolygonsSegmentIndex.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <tuple>
#include "libslic3r/libslic3r.h"
#include <vector>
#include <utility>
#include <math.h>
#include "libslic3r/Arachne/utils/ExtrusionJunction.hpp"
#include "libslic3r/PerimeterGenerator.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Layer.hpp"

using namespace Slic3r;
using namespace Slic3r::Arachne;

namespace {

// Represents a segment with direction-independent comparison
struct Segment {
    Point from;
    Point to;
    size_t inset_idx;
    
    // Normalize segment so that the "smaller" point comes first
    // This allows direction-independent comparison
    Segment normalized() const {
        if (from < to || (from.x() == to.x() && from.y() < to.y())) {
            return *this;
        }
        return {to, from, inset_idx};
    }
    
    bool operator<(const Segment& other) const {
        auto a = normalized();
        auto b = other.normalized();
        if (a.inset_idx != b.inset_idx) return a.inset_idx < b.inset_idx;
        if (a.from != b.from) return a.from < b.from;
        return a.to < b.to;
    }
    
    bool operator==(const Segment& other) const {
        auto a = normalized();
        auto b = other.normalized();
        return a.inset_idx == b.inset_idx && a.from == b.from && a.to == b.to;
    }
};

// Check if two points are approximately equal within tolerance
bool points_approx_equal(const Point& a, const Point& b, coord_t tolerance) {
    return std::abs(a.x() - b.x()) <= tolerance && std::abs(a.y() - b.y()) <= tolerance;
}

// Check if two segments are approximately equal (direction-independent)
bool segments_approx_equal(const Segment& a, const Segment& b, coord_t tolerance) {
    if (a.inset_idx != b.inset_idx) return false;
    
    // Check both directions
    bool same_dir = points_approx_equal(a.from, b.from, tolerance) && 
                    points_approx_equal(a.to, b.to, tolerance);
    bool reverse_dir = points_approx_equal(a.from, b.to, tolerance) && 
                       points_approx_equal(a.to, b.from, tolerance);
    return same_dir || reverse_dir;
}

// Extract all segments from toolpaths (all inset indices)
std::vector<Segment> extract_all_segments(const std::vector<VariableWidthLines>& toolpaths) {
    std::vector<Segment> segments;
    
    for (const auto& inset : toolpaths) {
        for (const auto& line : inset) {
            if (line.junctions.size() < 2) continue;
            
            for (size_t i = 0; i + 1 < line.junctions.size(); ++i) {
                segments.push_back({
                    line.junctions[i].p,
                    line.junctions[i + 1].p,
                    line.inset_idx
                });
            }
        }
    }
    
    return segments;
}

// Find duplicate segments within tolerance
std::vector<std::pair<Segment, Segment>> find_duplicate_segments(
    const std::vector<Segment>& segments, 
    coord_t tolerance) 
{
    std::vector<std::pair<Segment, Segment>> duplicates;
    
    for (size_t i = 0; i < segments.size(); ++i) {
        for (size_t j = i + 1; j < segments.size(); ++j) {
            if (segments_approx_equal(segments[i], segments[j], tolerance)) {
                duplicates.emplace_back(segments[i], segments[j]);
            }
        }
    }
    
    return duplicates;
}

// Create params matching "0.28mm Extra Draft @BBL X1C" profile
WallToolPathsParams make_bbl_x1c_028_params(int min_bead_width_percent) {
    constexpr double nozzle_diameter = 0.4;
    
    WallToolPathsParams params;
    params.min_bead_width = float(min_bead_width_percent / 100.0 * nozzle_diameter);
    params.min_feature_size = float(0.25 * nozzle_diameter);
    params.wall_transition_filter_deviation = float(0.25 * nozzle_diameter);
    params.wall_transition_length = float(1.0 * nozzle_diameter);
    params.wall_transition_angle = 10.0f;
    params.wall_distribution_count = 1;
    params.min_length_factor = 0.5f;
    params.is_top_or_bottom_layer = false;
    return params;
}

// Run Arachne wall generation test with specified min_bead_width percentage
// Returns the number of duplicate segments found
size_t run_arachne_test(int min_bead_width_percent) {
    constexpr double layer_height = 0.28;
    constexpr double ext_perimeter_width_mm = 0.42;
    constexpr double perimeter_width_mm = 0.45;
    
    // Spacing calculation: width - height * (1 - PI/4)
    constexpr double spacing_factor = 1.0 - 0.25 * M_PI;
    double ext_perimeter_spacing_mm = ext_perimeter_width_mm - layer_height * spacing_factor;
    double perimeter_spacing_mm = perimeter_width_mm - layer_height * spacing_factor;
    
    coord_t ext_perimeter_width = scaled<coord_t>(ext_perimeter_width_mm);
    coord_t ext_perimeter_spacing = scaled<coord_t>(ext_perimeter_spacing_mm);
    coord_t perimeter_spacing = scaled<coord_t>(perimeter_spacing_mm);
    
    coord_t bead_width_0 = ext_perimeter_spacing;
    coord_t bead_width_x = perimeter_spacing;
    size_t  inset_count  = 2;
    
    // precise_outer_wall enabled
    float precise_offset = -float(ext_perimeter_width - ext_perimeter_spacing);
    coord_t wall_0_inset = -coord_t(ext_perimeter_width / 2 - ext_perimeter_spacing / 2);
    
    auto params = make_bbl_x1c_028_params(min_bead_width_percent);
    
    // Test polygon: outer rectangle with inner cutout creating 0.5mm frame
    Polygon outer_raw;
    outer_raw.points.emplace_back(Point::new_scale(0.0, 0.0));
    outer_raw.points.emplace_back(Point::new_scale(20.0, 0.0));
    outer_raw.points.emplace_back(Point::new_scale(20.0, 20.0));
    outer_raw.points.emplace_back(Point::new_scale(0.0, 20.0));
    
    Polygon inner_raw;
    inner_raw.points.emplace_back(Point::new_scale(0.5, 0.5));
    inner_raw.points.emplace_back(Point::new_scale(0.5, 19.5));
    inner_raw.points.emplace_back(Point::new_scale(19.5, 19.5));
    inner_raw.points.emplace_back(Point::new_scale(19.5, 0.5));
    
    ExPolygon input_expolygon;
    input_expolygon.contour = outer_raw;
    input_expolygon.holes.push_back(inner_raw);
    
    ExPolygons offset_result = offset_ex(input_expolygon, precise_offset);
    Polygons outline;
    for (const auto& expoly : offset_result) {
        outline.push_back(expoly.contour);
        for (const auto& hole : expoly.holes) {
            outline.push_back(hole);
        }
    }
    
    WallToolPaths wallToolPaths(outline, bead_width_0, bead_width_x, 
                                 inset_count, wall_0_inset, 
                                 layer_height, params);
    auto toolpaths = wallToolPaths.getToolPaths();
    
    auto all_segments = extract_all_segments(toolpaths);
    auto duplicates = find_duplicate_segments(all_segments, scaled<coord_t>(0.1));
    
    return duplicates.size();
}

} // anonymous namespace

TEST_CASE("Arachne wall generation - 50% min_bead_width", "[Arachne]") {
    size_t duplicates = run_arachne_test(50);
    REQUIRE(duplicates == 0);
}

TEST_CASE("Arachne wall generation - 60% min_bead_width", "[Arachne]") {
    size_t duplicates = run_arachne_test(60);
    REQUIRE(duplicates == 0);
}

// Regression test for #14376 ("Fuzzy skin artifacting" — a surface bulge at a fixed height).
//
// PR #14031 changed WideningBeadingStrategy::compute() to take the thin-wall single-bead
// branch whenever thickness < getTransitionThickness(1). That branch emits a single bead at
// the full wall thickness and ignores the requested bead_count. When the skeletal graph asks
// for 2 beads at a thickness inside the 1<->2 transition band (between the inner wall width and
// getTransitionThickness(1)), the request was collapsed into one over-wide bead — an
// over-extruded line that shows up as a bulge on curved surfaces at a deterministic height.
//
// Profile mirrors the reporter's project ("0.20mm Standard @BBL X1C", 0.4mm nozzle):
//   outer 0.42mm / inner 0.45mm, min_bead_width 85% (0.34mm), 2 walls (max_bead_count 4).
// For these numbers wall_split_middle_threshold = 2*0.34/0.42 - 1 = 0.619, so
// getTransitionThickness(1) = (1 + 0.619) * 0.42 = 0.68mm. A 0.5mm-thick wall therefore sits
// in the transition band: alpha produced 2 beads here, beta collapses it to 1 fat bead.
TEST_CASE("Arachne widening keeps two beads in transition band (#14376)", "[Arachne]") {

    // Widths in mm; the scaled coord_t values and the thresholds below are both derived from
    // these so a width change cannot silently desync the transition-band math.
    const double outer_mm = 0.42, inner_mm = 0.45, min_bead_mm = 0.34; // min_bead = 85% of 0.4mm nozzle

    const coord_t outer_width = scaled<coord_t>(outer_mm);
    const coord_t inner_width = scaled<coord_t>(inner_mm);
    const coord_t min_bead_width = scaled<coord_t>(min_bead_mm);
    const coord_t min_feature_size = scaled<coord_t>(0.10); // 25% of 0.4mm nozzle
    const coord_t transition_length = scaled<coord_t>(0.40);
    const coord_t max_bead_count = 4; // 2 * wall_loops

    // Same derivation as WallToolPaths.cpp.
    const double split_middle_threshold = std::clamp(2.0 * min_bead_mm / outer_mm - 1.0, 0.01, 0.99);
    const double add_middle_threshold = std::clamp(min_bead_mm / inner_mm, 0.01, 0.99);

    auto strategy = BeadingStrategyFactory::makeStrategy(
        outer_width, inner_width, transition_length,
        /*transitioning_angle*/ float(M_PI / 4.0), /*print_thin_walls*/ true,
        min_bead_width, min_feature_size,
        split_middle_threshold, add_middle_threshold,
        max_bead_count, /*outer_wall_offset*/ 0, /*inward_distributed_center_wall_count*/ 1);

    // A wall thickness inside the 1<->2 bead transition band (inner_width < t < transition).
    const coord_t thickness = scaled<coord_t>(0.50);
    REQUIRE(thickness > inner_width);
    REQUIRE(thickness < strategy->getTransitionThickness(1));

    // When the graph requests 2 beads, the strategy must produce 2 beads — not collapse them
    // into a single full-thickness (bulge) bead.
    const BeadingStrategy::Beading beading = strategy->compute(thickness, 2);
    REQUIRE(beading.bead_widths.size() == 2);

    // And neither bead may be over-wide: a single collapsed bead would be ~0.5mm (the full
    // thickness), well above the configured wall widths.
    for (const coord_t w : beading.bead_widths)
        CHECK(w <= inner_width);
}

namespace {
// Exposes the protected static interpolate() for a focused unit test.
struct InterpolateProbe : SkeletalTrapezoidation {
    using SkeletalTrapezoidation::interpolate;
};
} // anonymous namespace

// interpolate() indexes the merged beading with an index derived from `left`. The merged beading
// follows the thicker of left/right, so when the thicker side has fewer insets the index runs past
// its end.
TEST_CASE("Beading interpolation tolerates a thicker side with fewer insets", "[Arachne][Regression]") {
    using Beading = BeadingStrategy::Beading;

    // Thicker side (right) has fewer insets, so the merged beading holds only 2 toolpath locations.
    const coord_t w = scaled<coord_t>(0.42);
    Beading left;
    left.total_thickness = scaled<coord_t>(1.0);
    left.bead_widths = { w, w, w, w };
    left.toolpath_locations = { scaled<coord_t>(0.1), scaled<coord_t>(0.3), scaled<coord_t>(0.5), scaled<coord_t>(0.7) };
    left.left_over = 0;

    Beading right;
    right.total_thickness = scaled<coord_t>(2.0);
    right.bead_widths = { w, w };
    right.toolpath_locations = { scaled<coord_t>(0.1), scaled<coord_t>(0.3) };
    right.left_over = 0;

    // Just past left's location [2] (0.5), so the derived index is 2, past the end of the 2-inset merged beading.
    const coord_t switching_radius = scaled<coord_t>(0.6);

    Beading result;
    REQUIRE_NOTHROW(result = InterpolateProbe::interpolate(left, 0.5, right, switching_radius));

    // With the guard the adjustment is skipped, so the result is the plain interpolation.
    const Beading expected = InterpolateProbe::interpolate(left, 0.5, right);
    REQUIRE(result.toolpath_locations.size() == expected.toolpath_locations.size());
    REQUIRE(result.bead_widths.size() == expected.bead_widths.size());
    for (size_t i = 0; i < expected.toolpath_locations.size(); ++i) {
        CHECK(result.toolpath_locations[i] == expected.toolpath_locations[i]);
        CHECK(result.bead_widths[i] == expected.bead_widths[i]);
    }
}

namespace {

// Closed 20 mm square loop at a uniform width.
Arachne::ExtrusionJunctions square_loop(coord_t width)
{
    const coord_t s = scaled<coord_t>(20.);
    return {{Point(0, 0), width, 0}, {Point(s, 0), width, 0}, {Point(s, s), width, 0}, {Point(0, s), width, 0}, {Point(0, 0), width, 0}};
}

FuzzySkinConfig thick_fuzzy_config(FuzzySkinMode mode, NoiseType noise_type, double thickness_mm)
{
    FuzzySkinConfig cfg{};
    cfg.type              = FuzzySkinType::All;
    cfg.thickness         = scaled<coord_t>(thickness_mm);
    cfg.point_distance    = scaled<coord_t>(0.3);
    cfg.fuzzy_first_layer = true;
    cfg.noise_type        = noise_type;
    cfg.noise_scale       = 1.0;
    cfg.noise_octaves     = 4;
    cfg.noise_persistence = 0.5;
    cfg.mode              = mode;
    cfg.layer_id          = 5;
    return cfg;
}

} // namespace

// Extrusion and Combined mode add noise to each junction's width. A junction narrower than
// height * (1 - PI/4) makes Flow::rounded_rectangle_extrusion_spacing() throw and fails the slice.
// The fuzz thickness is 3x the line width so the clamp is hit on every run regardless of RNG seed.
// Ridged multifractal is covered because its output is not bounded to [-1, 1], so it scales past
// the configured thickness; the floor has to hold for any noise value, not just an in-range one.
TEST_CASE("Fuzzy skin extrusion width is floored at the minimum the flow accepts", "[Arachne][FuzzySkin]") {
    using namespace Slic3r::Feature::FuzzySkin;

    const double layer_height = GENERATE(0.08, 0.2, 0.28);
    const auto   mode         = GENERATE(FuzzySkinMode::Extrusion, FuzzySkinMode::Combined);
    const auto   noise_type   = GENERATE(NoiseType::Classic, NoiseType::Perlin, NoiseType::Billow, NoiseType::RidgedMulti, NoiseType::Voronoi);
    CAPTURE(layer_height, int(mode), int(noise_type));

    const double line_width_mm = 0.42;
    auto         loop          = square_loop(scaled<coord_t>(line_width_mm));
    fuzzy_extrusion_line(loop, /*slice_z*/ 1.0, layer_height, thick_fuzzy_config(mode, noise_type, 3 * line_width_mm));

    REQUIRE(loop.size() > 100);

    const auto   narrowest    = std::min_element(loop.begin(), loop.end(), [](const auto& a, const auto& b) { return a.w < b.w; });
    const double narrowest_mm = unscaled<double>(narrowest->w);
    const double floor_mm     = layer_height * (1. - 0.25 * PI);
    CAPTURE(narrowest_mm, floor_mm);

    CHECK(narrowest_mm < line_width_mm); // the clamp was exercised
    CHECK(narrowest_mm > floor_mm);
    CHECK_NOTHROW(Flow::rounded_rectangle_extrusion_spacing(float(narrowest_mm), float(layer_height)));
}

// Displacement mode only moves points; widths must pass through unchanged.
TEST_CASE("Fuzzy skin displacement mode leaves widths untouched", "[Arachne][FuzzySkin]") {
    using namespace Slic3r::Feature::FuzzySkin;

    const coord_t width = scaled<coord_t>(0.42);
    auto          loop  = square_loop(width);
    fuzzy_extrusion_line(loop, /*slice_z*/ 1.0, /*layer_height*/ 0.2, thick_fuzzy_config(FuzzySkinMode::Displacement, NoiseType::Classic, 1.26));

    REQUIRE(loop.size() > 100);
    CHECK(std::all_of(loop.begin(), loop.end(), [width](const auto& j) { return j.w == width; }));
}

namespace {

// Intersect a vertical probe with the lowest wall segment. This also measures
// displaced/sloping segments without relying on Arachne's junction placement.
std::pair<double, double> bottom_wall_at(const VariableWidthLines &walls, double x)
{
    double y = std::numeric_limits<double>::max(), width = 0.;
    const double scaled_x = scale_(x);
    for (const ExtrusionLine &wall : walls) {
        if (wall.is_odd)
            continue;
        for (size_t i = 1; i < wall.junctions.size(); ++i) {
            const auto &a = wall.junctions[i - 1];
            const auto &b = wall.junctions[i];
            if (a.p.x() == b.p.x())
                continue;
            const double t = (scaled_x - a.p.x()) / double(b.p.x() - a.p.x());
            if (t < 0. || t > 1.)
                continue;
            const double candidate = a.p.y() + t * double(b.p.y() - a.p.y());
            if (candidate < y) {
                y = candidate;
                width = a.w + t * double(b.w - a.w);
            }
        }
    }
    REQUIRE(y < std::numeric_limits<double>::max());
    return {unscaled<double>(y), unscaled<double>(width)};
}

OverhangWallOverlap::Params make_overlap_params(double limit, double outer, double inner)
{
    OverhangWallOverlap::Params params;
    params.limit = limit;
    params.start = 0.25;
    params.full = 0.75;
    params.transition_length = 2.; // Five nozzle diameters.
    params.outer_spacing = scaled<coord_t>(outer);
    params.inner_spacing = scaled<coord_t>(inner);
    return params;
}

struct OverlapWallFixture {
    static constexpr double spacing = 0.4;
    OverhangWallOverlap::Params overlap_params;
    std::vector<VariableWidthLines> original;

    explicit OverlapWallFixture(double strip_width = 20., double outer_spacing = spacing, double inner_spacing = spacing)
        : overlap_params(make_overlap_params(0.1, outer_spacing, inner_spacing))
    {
        const Polygons outline{BoundingBox(Point(0, 0), Point::new_scale(20., strip_width)).polygon()};
        auto params = make_bbl_x1c_028_params(85);
        params.wall_maximum_resolution = scaled<coord_t>(0.05);
        params.wall_maximum_deviation = scaled<coord_t>(0.000001);
        WallToolPaths paths(outline, overlap_params.outer_spacing, overlap_params.inner_spacing, 3, 0, 0.2, params);
        original = paths.getToolPaths();
    }

    std::vector<VariableWidthLines> adjusted(const Polygon &lower_layer, bool inner_first = false) const
    {
        auto walls = original;
        const AABBTreeLines::LinesDistancer<Line> support_tree(to_lines(lower_layer));
        OverhangWallOverlap overlap(walls, support_tree, overlap_params);
        for (size_t i = 0; i < walls.size(); ++i)
            for (auto &wall : walls[inner_first ? walls.size() - 1 - i : i])
                overlap.apply(wall);
        return walls;
    }

    // Prescribe support along the bottom wall. Fractions are exact on horizontal
    // portions; on slopes the slicer still measures the true signed distance.
    Polygon make_support(const std::vector<std::pair<double, double>> &fractions, size_t inset = 0) const
    {
        const auto [y, width] = bottom_wall_at(original.at(inset), 10.);
        Polygon polygon;
        for (const auto &[x, fraction] : fractions)
            polygon.points.push_back(Point::new_scale(x, y + (fraction - 0.5) * width));
        polygon.points.push_back(Point::new_scale(fractions.back().first, 25.));
        polygon.points.push_back(Point::new_scale(fractions.front().first, 25.));
        return polygon;
    }

    double displacement(const std::vector<VariableWidthLines> &walls, size_t inset, double x) const
    {
        return bottom_wall_at(original.at(inset), x).first - bottom_wall_at(walls.at(inset), x).first;
    }

    double added_width(const std::vector<VariableWidthLines> &walls, size_t inset, double x) const
    {
        return bottom_wall_at(walls.at(inset), x).second - bottom_wall_at(original.at(inset), x).second;
    }

    void check_widening(const std::vector<VariableWidthLines> &walls, size_t inset, double x, double extra) const
    {
        CAPTURE(inset, x);
        const auto [y, width] = bottom_wall_at(original.at(inset), x);
        const auto [new_y, new_width] = bottom_wall_at(walls.at(inset), x);
        CHECK_THAT(new_width - width, Catch::Matchers::WithinAbs(extra, 0.00002));
        CHECK_THAT(y - new_y, Catch::Matchers::WithinAbs(extra / 2., 0.00002));
        CHECK_THAT(new_y + new_width / 2., Catch::Matchers::WithinAbs(y + width / 2., 0.00002));
    }

    void check_unchanged(const std::vector<VariableWidthLines> &walls, bool odd_only = false) const
    {
        REQUIRE(walls.size() == original.size());
        size_t checked = 0;
        for (size_t inset = 0; inset < walls.size(); ++inset) {
            REQUIRE(walls[inset].size() == original[inset].size());
            for (size_t i = 0; i < walls[inset].size(); ++i) {
                if (odd_only && !original[inset][i].is_odd)
                    continue;
                CHECK(walls[inset][i].junctions == original[inset][i].junctions);
                ++checked;
            }
        }
        REQUIRE(checked > 0);
    }
};

} // namespace

TEST_CASE_METHOD(OverlapWallFixture, "Overhang overlap extends only around triggered wall regions", "[Arachne][OverhangOverlap][Regression]")
{
    const bool reaches_trigger = GENERATE(false, true);
    const double peak = reaches_trigger ? 1. : 0.2;
    const Polygon support = make_support({{-5., 0.1}, {6., 0.1}, {8., 0.25 * peak},
                                          {10., peak}, {12., 0.25 * peak}, {14., 0.1}, {25., 0.1}});
    const auto walls = adjusted(support);
    check_widening(walls, 0, 10., 0.);
    check_widening(walls, 1, 4., 0.);
    if (reaches_trigger) {
        // Below the 25% trigger, but within its two-millimeter entry transition.
        CHECK(displacement(walls, 1, 7.5) > 0.001);
        check_widening(walls, 1, 10., overlap_params.limit * spacing);
        // The next, fully supported wall must not inherit the displacement.
        check_widening(walls, 2, 10., 0.);
    } else {
        check_widening(walls, 1, 7.5, 0.);
        check_widening(walls, 1, 10., 0.);
    }
}

TEST_CASE_METHOD(OverlapWallFixture, "Overhang overlap stops extending at fully supported walls", "[Arachne][OverhangOverlap][Regression]")
{
    const Polygon support = make_support({{-5., -0.1}, {6.5, -0.1}, {7., 0.}, {8., 0.25},
                                          {10., 1.}, {12., 0.25}, {13., 0.}, {13.5, -0.1}, {25., -0.1}});
    const auto walls = adjusted(support);
    CHECK_THAT(displacement(walls, 1, 6.5), Catch::Matchers::WithinAbs(0., 0.00002));
    CHECK(displacement(walls, 1, 7.5) > 0.001);
    CHECK(displacement(walls, 1, 12.5) > 0.001);
    CHECK_THAT(displacement(walls, 1, 13.5), Catch::Matchers::WithinAbs(0., 0.00002));
}

TEST_CASE_METHOD(OverlapWallFixture, "Zero overlap thresholds leave fully supported parts of a loop unchanged", "[Arachne][OverhangOverlap][Regression]")
{
    overlap_params.start = overlap_params.full = 0.;
    const Polygon support = make_support({{-5., -0.2}, {8., -0.2}, {10., 0.5}, {12., -0.2}, {25., -0.2}});
    const auto walls = adjusted(support);
    CHECK_THAT(added_width(walls, 1, 10.), Catch::Matchers::WithinAbs(overlap_params.limit * spacing, 0.00002));
    for (double x : {6., 14.})
        check_widening(walls, 1, x, 0.);
}

TEST_CASE_METHOD(OverlapWallFixture, "A loop above the activation threshold reaches full overlap between samples", "[Arachne][OverhangOverlap][Regression]")
{
    const auto [y, width] = bottom_wall_at(original.at(0), 10.);
    // The lower layer lies inside the outer loop, so the whole loop is at
    // least 50% unsupported. The inclined edge crosses the full threshold.
    constexpr double slope = 0.2;
    const Polygon support = Polygon::new_scale({{10., y}, {12., y + 2. * slope}, {12., 12.}, {10., 12.}});
    const auto walls = adjusted(support);
    const double full_distance = (overlap_params.full - 0.5) * width;
    const double x_full = 10. + full_distance * std::hypot(1., slope) / slope;
    const double extra = overlap_params.limit * spacing;
    CHECK(added_width(walls, 1, x_full - 0.2) < extra - 0.001);
    CHECK_THAT(added_width(walls, 1, x_full), Catch::Matchers::WithinAbs(extra, 0.00002));
}

TEST_CASE_METHOD(OverlapWallFixture, "Neighboring overhang transitions retain overlap at their handoff", "[Arachne][OverhangOverlap][Regression]")
{
    const Polygon support = make_support({{-5., 0.1}, {4., 0.1}, {6., 1.}, {7., 0.25},
                                          {8.2, 0.05}, {10., 0.25}, {11., 1.}, {13., 0.1}, {25., 0.1}});
    const auto fused = adjusted(support);
    const double shift = displacement(fused, 1, 8.2);
    CHECK(shift > 0.001);
    CHECK(shift < 0.5 * overlap_params.limit * spacing);

    overlap_params.transition_length = 0.4;
    const auto separated = adjusted(support);
    CHECK_THAT(displacement(separated, 1, 8.2), Catch::Matchers::WithinAbs(0., 0.00002));
}

TEST_CASE_METHOD(OverlapWallFixture, "Overhang regions below full retain a proportional peak overlap", "[Arachne][OverhangOverlap][Regression]")
{
    const Polygon support = make_support({{-5., 0.1}, {6., 0.1}, {8., 0.25}, {9., 0.5},
                                          {11., 0.5}, {12., 0.25}, {14., 0.1}, {25., 0.1}});
    const auto walls = adjusted(support);
    const double peak_factor = (0.5 - overlap_params.start) / (overlap_params.full - overlap_params.start);
    check_widening(walls, 1, 10., overlap_params.limit * spacing * peak_factor);
    CHECK(displacement(walls, 1, 7.5) > 0.001);
}

TEST_CASE_METHOD(OverlapWallFixture, "Overhang transitions average unequal ramps at a minimum plateau", "[Arachne][OverhangOverlap][Regression]")
{
    const auto shift_at_handoff = [&](const std::vector<std::pair<double, double>> &profile) {
        return displacement(adjusted(make_support(profile)), 1, 8.5);
    };
    const double a = shift_at_handoff({{-5., 0.1}, {4., 0.1}, {6., 1.}, {7., 0.25}, {7.5, 0.1}, {25., 0.1}});
    const double b = shift_at_handoff({{-5., 0.1}, {9.5, 0.1}, {10., 0.25}, {11., 0.5}, {12., 0.5}, {14., 0.1}, {25., 0.1}});
    const double both = shift_at_handoff({{-5., 0.1}, {4., 0.1}, {6., 1.}, {7., 0.25}, {7.5, 0.1},
                                          {9.5, 0.1}, {10., 0.25}, {11., 0.5}, {12., 0.5}, {14., 0.1}, {25., 0.1}});
    REQUIRE(std::abs(a - b) > 0.001);
    // Signed distance around the bends shifts the trigger crossings slightly;
    // allow for that geometric shift, while distinguishing the mean from the max.
    CHECK_THAT(both, Catch::Matchers::WithinAbs(0.5 * (a + b), 0.0005));
}

TEST_CASE("Each inner wall widens independently toward its original outer neighbor", "[Arachne][OverhangOverlap][Regression]")
{
    const auto [outer, inner, fraction] = GENERATE(table<double, double, double>({
        {0.4, 0.4, 1.}, {0.38, 0.44, 0.5}, {0.44, 0.38, 0.5},
    }));
    OverlapWallFixture fixture(20., outer, inner);
    // The outermost wall is fully unsupported. With 25% and 75% thresholds,
    // 50% unsupported at the original first inner wall gives half the limit.
    const Polygon support = fixture.make_support({{-5., fraction}, {25., fraction}}, 1);
    const double limit = fixture.overlap_params.limit;
    for (bool inner_first : {false, true}) {
        CAPTURE(outer, inner, fraction, inner_first);
        const auto walls = fixture.adjusted(support, inner_first);
        fixture.check_widening(walls, 1, 10., limit * std::min(outer, inner));
        fixture.check_widening(walls, 2, 10., limit * inner * fraction);
    }
}

TEST_CASE_METHOD(OverlapWallFixture, "Disabling overhang overlap preserves every original junction", "[Arachne][OverhangOverlap][Regression]")
{
    overlap_params.limit = 0.;
    const Polygon support = make_support({{-5., 3.}, {25., 3.}});
    check_unchanged(adjusted(support));
}

namespace {

struct OpenWallPair {
    static constexpr double spacing = 0.4;
    std::vector<VariableWidthLines> walls;
    OverhangWallOverlap::Params params = make_overlap_params(0.2, spacing, spacing);

    OpenWallPair(double begin, double end) : walls(2)
    {
        for (size_t inset = 0; inset < walls.size(); ++inset) {
            auto &wall = walls[inset].emplace_back(inset, false);
            for (double x : {begin, end})
                wall.emplace_back(Point::new_scale(x, inset * spacing), scaled<coord_t>(spacing), coord_t(inset));
        }
    }

    ExtrusionLine &inner() { return walls[1].front(); }

    bool apply_inner(const Polygon &support, OverhangWallOverlap::ClippedWall *clipped = nullptr)
    {
        const AABBTreeLines::LinesDistancer<Line> support_tree(to_lines(support));
        return OverhangWallOverlap(walls, support_tree, params).apply(inner(), clipped);
    }

    // Close the inner contour through the middle of its bottom edge. Arachne
    // simplification can leave two different widths at the same XY position.
    void close_inner_at_midpoint()
    {
        ExtrusionLine &line = inner();
        line.is_closed = true;
        const double left = unscale<double>(line.front().p.x()), right = unscale<double>(line.back().p.x());
        line.clear();
        for (const Point &p : {Point::new_scale(0., spacing), Point::new_scale(right, spacing), Point::new_scale(right, 4.),
                               Point::new_scale(left, 4.), Point::new_scale(left, spacing), Point::new_scale(0., spacing)})
            line.emplace_back(p, scaled<coord_t>(spacing), 1);
        line.back().w += scaled<coord_t>(0.04);
    }
};

Polygon distant_support()
{
    return BoundingBox(Point::new_scale(-10., 10.), Point::new_scale(10., 20.)).polygon();
}

} // namespace

TEST_CASE("Widening a right angle preserves the inner edges of both legs", "[Arachne][OverhangOverlap][Regression]")
{
    OpenWallPair pair(-4., 0.);
    const auto &params = pair.params;
    auto &inner = pair.inner();
    pair.walls[0].front().emplace_back(Point::new_scale(0., 4.), params.outer_spacing, 0);
    inner.back().p.x() = -params.inner_spacing;
    inner.emplace_back(Point(-params.inner_spacing, scaled<coord_t>(4.)), params.inner_spacing, 1);
    const bool reverse = GENERATE(false, true);
    CAPTURE(reverse);
    if (reverse)
        inner.reverse();
    REQUIRE(pair.apply_inner(distant_support()));

    // Each leg needs the full normal offset, including at their common vertex.
    const coord_t extra = coord_t(std::lround(params.limit * params.inner_spacing));
    const coord_t inset = params.inner_spacing - extra / 2;
    const ExtrusionJunction corner(Point(-inset, inset), params.inner_spacing + extra, 1);
    CHECK(std::find(inner.begin(), inner.end(), corner) != inner.end());
}

TEST_CASE("Equal overlap thresholds preserve both endpoints exactly at activation", "[Arachne][OverhangOverlap][Regression]")
{
    OpenWallPair pair(0., 10.);
    pair.params.start = pair.params.full = 0.5;
    // Both ends of the outer wall lie on the support boundary. Only its
    // interior exceeds 50% unsupported, in either traversal direction.
    const Polygon support = Polygon::new_scale({{0., 0.}, {5., 0.2}, {10., 0.}, {10., 5.}, {0., 5.}});
    const ExtrusionLine &inner = pair.inner();
    const ExtrusionLine original = inner;
    REQUIRE(pair.apply_inner(support));
    CHECK(inner.front() == original.front());
    CHECK(inner.back() == original.back());
    CHECK_THAT(bottom_wall_at(pair.walls.at(1), 5.).second,
               Catch::Matchers::WithinAbs(pair.spacing * (1. + pair.params.limit), 0.000002));
}

TEST_CASE("A closed wall keeps the original width difference across its seam", "[Arachne][OverhangOverlap][Regression]")
{
    OpenWallPair pair(-5., 5.);
    pair.close_inner_at_midpoint();
    const bool supported = GENERATE(false, true);
    const double edge = supported ? 1. : -1.;
    const Polygon support = BoundingBox(Point::new_scale(-10., -1.), Point::new_scale(edge, 6.)).polygon();
    const ExtrusionLine &inner = pair.inner();
    const ExtrusionLine original = inner;
    REQUIRE(pair.apply_inner(support));
    const coord_t extra = supported ? 0 : scaled<coord_t>(pair.params.limit * pair.spacing);
    CHECK(inner.front().p == inner.back().p);
    CHECK(inner.front().w == original.front().w + extra);
    CHECK(inner.back().w == original.back().w + extra);
}

TEST_CASE("A bridge taper crosses a loop seam with different ordinary flows", "[Arachne][OverhangOverlap][Regression]")
{
    OpenWallPair pair(-5., 5.);
    pair.close_inner_at_midpoint();
    const Flow flow(0.44f, 0.2f, 0.4f);
    OverhangWallOverlap::ClippedWall clipped;
    const bool reverse_left = GENERATE(false, true);
    const bool reverse_right = GENERATE(false, true);
    auto add_piece = [&](const ExtrusionJunction &seam, double cut, bool reverse) {
        auto &line = clipped.ordinary.emplace_back(1, false);
        line.emplace_back(seam);
        line.emplace_back(Point::new_scale(cut, pair.spacing), seam.w, 1);
        clipped.bridge_ends.insert(line.back().p);
        if (reverse)
            line.reverse();
        return Flow::rounded_rectangle_extrusion_width_from_spacing(unscale<float>(seam.w), flow.height());
    };
    const double left = add_piece(pair.inner().back(), -1., reverse_left);
    const double right = add_piece(pair.inner().front(), 3., reverse_right);
    REQUIRE(pair.apply_inner(distant_support(), &clipped));
    REQUIRE(clipped.ordinary.size() == 1);
    ExtrusionPaths paths;
    extrusion_paths_append(paths, clipped.ordinary.front(), erPerimeter, flow);
    bool crossed_seam = false;
    for (size_t i = 1; i < paths.size(); ++i) {
        const Point seam = paths[i].first_point();
        REQUIRE(paths[i - 1].last_point() == seam);
        if (seam.x() == 0) {
            crossed_seam = true;
            const double delta = pair.params.limit * pair.spacing * (1. / pair.params.transition_length);
            CHECK_THAT(unscale<double>(seam.y()), Catch::Matchers::WithinAbs(pair.spacing - delta / 2., 0.000002));
            CHECK_THAT(paths[i - 1].width - left, Catch::Matchers::WithinAbs(delta, 0.000002));
            REQUIRE(paths[i].polyline.points.size() >= 2);
            const double next_shift = pair.spacing - unscale<double>(paths[i].polyline.points[1].y());
            CHECK_THAT(paths[i].width - right, Catch::Matchers::WithinAbs(2. * next_shift, 0.000002));
        }
    }
    CHECK(crossed_seam);
}

TEST_CASE("Overlap tapers at bridge cuts but preserves natural wall endpoints", "[Arachne][OverhangOverlap][Regression]")
{
    constexpr double spacing = OpenWallPair::spacing;
    const auto [length, cut_start, cut_end] = GENERATE(table<double, bool, bool>({
        {5.1, true, false}, {5.1, false, true}, {5.1, true, true}, // Ramp ends between samples.
        {5.0, true, false}, // An original support sample nearly coincides with the cut.
        {0.5, true, false}, {0.5, false, true}, {0.5, true, true},
        {0.1, true, true}, // No interior sample before the two ramps meet.
    }));
    CAPTURE(length, cut_start, cut_end);
    // Only the ends extended beyond [0, length] are real bridge cuts.
    OpenWallPair pair(cut_start ? -1.99995 : 0., cut_end ? length + 2. : length);
    OverhangWallOverlap::ClippedWall clipped;
    auto &piece = clipped.ordinary.emplace_back(pair.inner());
    piece.front().p.x() = 0;
    piece.back().p.x() = scaled<coord_t>(length);
    constexpr double width_change = 0.04;
    piece.back().w += scaled<coord_t>(width_change);
    if (cut_start)
        clipped.bridge_ends.insert(piece.front().p);
    if (cut_end)
        clipped.bridge_ends.insert(piece.back().p);
    REQUIRE(pair.apply_inner(distant_support(), &clipped));

    const double limit = pair.params.limit * spacing;
    const double transition = pair.params.transition_length;
    double peak = 0.;
    for (const auto &junction : piece) {
        const double x = unscale<double>(junction.p.x());
        const double distance = std::min(cut_start ? x : length, cut_end ? length - x : length);
        const double extra = limit * std::min(1., distance / transition);
        const double width = spacing + width_change * x / length;
        CHECK_THAT(unscale<double>(junction.w) - width, Catch::Matchers::WithinAbs(extra, 0.000002));
        const double shift = spacing - unscale<double>(junction.p.y());
        CHECK_THAT(shift, Catch::Matchers::WithinAbs(extra / 2., 0.000002));
        peak = std::max(peak, shift);
    }
    const double available = cut_start && cut_end ? length / 2. : length;
    CHECK_THAT(peak, Catch::Matchers::WithinAbs(0.5 * limit * std::min(1., available / transition), 0.000002));
}

TEST_CASE("Ordinary pieces retain transitions triggered elsewhere on the whole wall", "[Arachne][OverhangOverlap][Regression]")
{
    constexpr double spacing = OpenWallPair::spacing;
    const bool reverse_source = GENERATE(false, true);
    const bool reverse_piece = GENERATE(false, true);
    OpenWallPair pair(0., 10.);
    OverhangWallOverlap::ClippedWall clipped;
    auto &piece = clipped.ordinary.emplace_back(pair.inner());
    piece.back().p.x() = scaled<coord_t>(4.);
    const ExtrusionJunction cut = piece.back();
    clipped.bridge_ends.insert(cut.p);
    if (reverse_source)
        pair.inner().reverse();
    if (reverse_piece)
        piece.reverse();

    // Every point of the ordinary piece [0, 4] has unsupported fraction 0.1,
    // below activation. Only the whole wall includes the trigger past x = 4.
    const double supported_edge = (0.1 - 0.5) * spacing;
    const double unsupported_edge = (1. - 0.5) * spacing;
    const Polygon support = Polygon::new_scale({{-2., supported_edge}, {4., supported_edge}, {6., unsupported_edge},
                                                {12., unsupported_edge}, {12., 5.}, {-2., 5.}});
    const AABBTreeLines::LinesDistancer<Line> support_tree(to_lines(support));
    OverhangWallOverlap overlap(pair.walls, support_tree, pair.params);
    CHECK_FALSE(overlap.apply(piece));
    REQUIRE(overlap.apply(pair.inner(), &clipped));
    CHECK((reverse_piece ? piece.front() : piece.back()) == cut);
    // Probe the same physical positions in either direction. Only the end
    // near the bridge receives the original wall's transition, tapered at x=4.
    CAPTURE(reverse_source, reverse_piece);
    const auto [far_y, far_width] = bottom_wall_at(clipped.ordinary, 0.5);
    CHECK_THAT(far_y, Catch::Matchers::WithinAbs(spacing, 0.000002));
    CHECK_THAT(far_width, Catch::Matchers::WithinAbs(spacing, 0.000002));
    REQUIRE(overlap.apply(pair.inner()));
    constexpr double x = 3.4;
    const double original_extra = bottom_wall_at(pair.walls[1], x).second - spacing;
    const double extra = original_extra * (4. - x) / pair.params.transition_length;
    REQUIRE(extra > 0.001);
    const auto [near_y, near_width] = bottom_wall_at(clipped.ordinary, x);
    CHECK_THAT(near_width - spacing, Catch::Matchers::WithinAbs(extra, 0.000002));
    CHECK_THAT(spacing - near_y, Catch::Matchers::WithinAbs(extra / 2., 0.000002));
}

TEST_CASE("Overhang overlap leaves the odd center line of a narrow rib unchanged", "[Arachne][OverhangOverlap][Regression]")
{
    constexpr double layer_height = 0.2;
    constexpr double strip_width = 2.;
    OverlapWallFixture fixture(strip_width);
    fixture.overlap_params.limit = 0.2;

    // A layer-to-layer shift corresponding to a rib tilted 60 degrees from vertical.
    const double support_shift = layer_height * std::tan(Geometry::deg2rad(60.));
    const Polygon support = BoundingBox(Point::new_scale(-5., support_shift), Point::new_scale(25., 25.)).polygon();
    const auto adjusted = fixture.adjusted(support);
    REQUIRE(fixture.added_width(adjusted, 1, 10.) > 0.01);
    fixture.check_unchanged(adjusted, /*odd_only=*/true);
}

TEST_CASE("Overhang overlap ignores degenerate ordinary pieces in ClippedWall", "[Arachne][OverhangOverlap][Regression]")
{
    OpenWallPair pair(0., 10.);
    OverhangWallOverlap::ClippedWall clipped;
    clipped.ordinary.emplace_back(1, false);
    auto &single = clipped.ordinary.emplace_back(1, false);
    single.junctions.push_back(pair.inner().front());
    auto &valid = clipped.ordinary.emplace_back(pair.inner());
    valid.back().p.x() = scaled<coord_t>(4.);
    clipped.bridge_ends.insert(valid.back().p);

    REQUIRE(pair.apply_inner(distant_support(), &clipped));
    REQUIRE(clipped.ordinary.size() == 3);
    CHECK(clipped.ordinary[0].empty());
    CHECK(clipped.ordinary[1].size() == 1);
    REQUIRE(clipped.ordinary[2].size() >= 2);
    CHECK(clipped.ordinary[2].front().w > pair.params.inner_spacing);
    CHECK(clipped.ordinary[2].back().w == pair.params.inner_spacing);
}

TEST_CASE("Overhang overlap treats an empty lower layer as fully unsupported", "[Arachne][OverhangOverlap][Regression]")
{
    OpenWallPair pair(0., 10.);
    const AABBTreeLines::LinesDistancer<Line> empty_support(Lines{});
    REQUIRE(OverhangWallOverlap(pair.walls, empty_support, pair.params).apply(pair.inner()));
    const auto [y, width] = bottom_wall_at(pair.walls[1], 5.);
    const double extra = pair.params.limit * OpenWallPair::spacing;
    CHECK_THAT(width - OpenWallPair::spacing, Catch::Matchers::WithinAbs(extra, 0.000002));
    CHECK_THAT(OpenWallPair::spacing - y, Catch::Matchers::WithinAbs(extra / 2., 0.000002));
}

TEST_CASE("Untapered ClippedWall widens both ordinary and bridge pieces across the cut", "[Arachne][OverhangOverlap][Regression]")
{
    OpenWallPair pair(0., 10.);
    OverhangWallOverlap::ClippedWall clipped;
    clipped.taper_bridges = false;
    auto &ordinary = clipped.ordinary.emplace_back(pair.inner());
    ordinary.back().p.x() = scaled<coord_t>(4.);
    auto &bridge = clipped.bridges.emplace_back(pair.inner());
    bridge.front().p.x() = scaled<coord_t>(4.);
    clipped.bridge_ends.insert(ordinary.back().p);

    REQUIRE(pair.apply_inner(distant_support(), &clipped));

    const double extra = pair.params.limit * OpenWallPair::spacing;
    const auto [oy, owidth] = bottom_wall_at(clipped.ordinary, 4.);
    const auto [by, bwidth] = bottom_wall_at(clipped.bridges, 4.);
    CHECK_THAT(owidth - OpenWallPair::spacing, Catch::Matchers::WithinAbs(extra, 0.000002));
    CHECK_THAT(bwidth - OpenWallPair::spacing, Catch::Matchers::WithinAbs(extra, 0.000002));
    CHECK_THAT(oy, Catch::Matchers::WithinAbs(by, 0.000002));
    CHECK(clipped.ordinary.front().back().p == clipped.bridges.front().front().p);
}

TEST_CASE("Only thin bridges join and widen at a loop seam inside a corner", "[Arachne][OverhangOverlap][Regression]")
{
    OpenWallPair pair(-4., 0.);
    const coord_t spacing = pair.params.inner_spacing;
    const coord_t side = scaled<coord_t>(4.);
    const coord_t cut = side / 2;
    pair.walls[0].front().emplace_back(Point(0, side), pair.params.outer_spacing, 0);
    auto &inner = pair.inner();
    inner.is_closed = true;
    inner.junctions = {{Point(-spacing, spacing), spacing, 1}, {Point(-spacing, side), spacing, 1},
                       {Point(-side, side), spacing, 1}, {Point(-side, spacing), spacing, 1}, {Point(-spacing, spacing), spacing, 1}};

    OverhangWallOverlap::ClippedWall clipped;
    clipped.taper_bridges = GENERATE(false, true);
    const ExtrusionJunction a(Point(-spacing, cut), spacing, 1), b(Point(-cut, spacing), spacing, 1);
    clipped.ordinary.emplace_back(1, false).junctions = {a, inner[1], inner[2], inner[3], b};
    clipped.bridges.emplace_back(1, false).junctions = {inner.front(), a};
    clipped.bridges.emplace_back(1, false).junctions = {b, inner.back()};
    clipped.bridge_ends = {a.p, b.p};
    // Thin bridges include the seam reported by open clipping. For thick
    // bridges, even marking only the real cuts must leave both pieces intact.
    if (!clipped.taper_bridges)
        clipped.bridge_ends.insert(inner.front().p);
    const auto original = clipped.bridges;
    REQUIRE(pair.apply_inner(distant_support(), &clipped));
    if (clipped.taper_bridges) {
        REQUIRE(clipped.bridges.size() == original.size());
        for (size_t i = 0; i < original.size(); ++i)
            CHECK(clipped.bridges[i].junctions == original[i].junctions);
    } else {
        REQUIRE(clipped.bridges.size() == 1);
        const auto &bridge = clipped.bridges.front();
        const coord_t extra = coord_t(std::lround(pair.params.limit * spacing));
        const coord_t inset = spacing - extra / 2;
        const ExtrusionJunction corner(Point(-inset, inset), spacing + extra, 1);
        CHECK(std::find(bridge.begin(), bridge.end(), corner) != bridge.end());
    }
}

// A long strip whose edge is almost straight, with shallow notches: the narrow internal solid infill
// outline of an OpenSCAD part, as FillConcentricInternal hands it to Arachne. Simplifying the edge meets
// nearly parallel lines whose intersection lies metres away; such a point must never replace a vertex.
TEST_CASE("Arachne toolpaths stay inside a nearly straight notched strip", "[Arachne][Regression]") {
    static const std::vector<std::pair<coord_t, coord_t>> coords = {
        {7087503, -23391709}, {7087132, -20561941}, {7086747, -20553248}, {7073628, -20405423},
        {7073626, -20392159}, {7086708, -20244320}, {7087091, -20235627}, {7086662, -16961945},
        {7086277, -16953252}, {7073158, -16805426}, {7073156, -16792162}, {7086238, -16644323},
        {7086621, -16635629}, {7086192, -13361943}, {7085807, -13353250}, {7072688, -13205426},
        {7072686, -13192162}, {7085768, -13044324}, {7086151, -13035631}, {7085722, -9761944},
        {7085337, -9753253}, {7072218, -9605425}, {7072216, -9592161}, {7085298, -9444322},
        {7085681, -9435629}, {7085253, -6161945}, {7084868, -6153252}, {7071749, -6005424},
        {7071747, -5992161}, {7084828, -5844323}, {7085211, -5835630}, {7084783, -2561944},
        {7084398, -2553251}, {7071279, -2405423}, {7071277, -2392160}, {7084358, -2244322},
        {7084741, -2235629}, {7084313, 1038057}, {7083928, 1046751}, {7070809, 1194575},
        {7070807, 1207839}, {7083888, 1355677}, {7084271, 1364370}, {7083843, 4638057},
        {7083458, 4646751}, {7070339, 4794575}, {7070337, 4807839}, {7083418, 4955677},
        {7083801, 4964370}, {7083372, 8238057}, {7082987, 8246750}, {7069868, 8394573},
        {7069866, 8407837}, {7082948, 8555676}, {7083331, 8564369}, {7082902, 11838056},
        {7082517, 11846749}, {7069398, 11994573}, {7069396, 12007837}, {7082478, 12155676},
        {7082861, 12164370}, {7082432, 15438057}, {7082047, 15446750}, {7068928, 15594573},
        {7068926, 15607837}, {7082008, 15755676}, {7082391, 15764369}, {7081962, 19038059},
        {7081577, 19046752}, {7068458, 19194574}, {7068456, 19207839}, {7081538, 19355678},
        {7081921, 19364372}, {7081495, 22594134}, {6593891, 22594071}, {6594318, 19358230},
        {6581172, 19201141}, {6594355, 19044073}, {6594788, 15758227}, {6581642, 15601139},
        {6594825, 15444071}, {6595258, 12158228}, {6582111, 12001139}, {6595295, 11844070},
        {6595728, 8558227}, {6582582, 8401139}, {6595765, 8244072}, {6596197, 4958229},
        {6583052, 4801135}, {6596236, 4644072}, {6596667, 1358228}, {6583522, 1201135},
        {6596706, 1044072}, {6597137, -2241771}, {6583992, -2398865}, {6597176, -2555929},
        {6597607, -5841771}, {6584462, -5998865}, {6597646, -6155929}, {6598078, -9441771},
        {6584931, -9598860}, {6598115, -9755930}, {6598548, -13041773}, {6585402, -13198861},
        {6598585, -13355929}, {6599018, -16641771}, {6585871, -16798860}, {6599055, -16955931},
        {6599488, -20241769}, {6586342, -20398858}, {6599525, -20555927}, {6599898, -23391773},
    };
    Polygon strip;
    for (const auto &[x, y] : coords)
        strip.points.emplace_back(x, y);
    // WallToolPaths keeps a reference to its outline, so the outline must outlive it.
    const Polygons outline{strip};

    // FillConcentricInternal's settings for a 0.4 mm nozzle, 0.4 mm lines at 0.2 mm layers.
    constexpr double nozzle_mm = 0.4, layer_height = 0.2;
    WallToolPathsParams params;
    params.min_bead_width                   = static_cast<float>(0.85 * nozzle_mm);
    params.min_feature_size                 = static_cast<float>(0.25 * nozzle_mm);
    params.wall_transition_length           = 0.4f;
    params.wall_transition_angle            = 10.f;
    params.wall_transition_filter_deviation = static_cast<float>(0.25 * nozzle_mm);
    params.wall_distribution_count          = 1;

    const coord_t spacing     = scaled<coord_t>(Flow::rounded_rectangle_extrusion_spacing(0.4f, static_cast<float>(layer_height)));
    const Point   size        = strip.bounding_box().size();
    const size_t  inset_count = static_cast<size_t>(std::max(size.x(), size.y()) / spacing + 1);

    WallToolPaths wall_tool_paths(outline, spacing, spacing, inset_count, 0, layer_height, params);
    const std::vector<VariableWidthLines> &toolpaths = wall_tool_paths.getToolPaths();

    BoundingBox bounds = strip.bounding_box();
    bounds.offset(scaled<coord_t>(0.1));
    size_t junctions = 0;
    for (const VariableWidthLines &lines : toolpaths)
        for (const ExtrusionLine &line : lines)
            for (const ExtrusionJunction &junction : line) {
                ++junctions;
                CAPTURE(junction.p.x(), junction.p.y());
                REQUIRE(bounds.contains(junction.p));
            }
    CHECK(junctions > 0);
}

// A sliver whose apex lies metres away gives a Voronoi diagram that rotating the input cannot repair.
// The skeletal graph built from such a diagram has edges without twins, so it must not be used.
TEST_CASE("Arachne generates no toolpaths from an unrepairable Voronoi diagram", "[Arachne][Regression]") {
    const Polygon sliver = GENERATE(Polygon{{7085722, -9761944}, {7086662, -16961944}, {8169022, static_cast<coord_t>(-8295690726)}},
                                    Polygon{{8805310, -23391484}, {8008853, static_cast<coord_t>(6064690973)}, {8534015, -23391518}});
    CAPTURE(sliver.points);
    const Polygons outline{sliver};

    std::vector<PolygonsSegmentIndex> segments;
    for (size_t point_idx = 0; point_idx < sliver.size(); ++point_idx)
        segments.emplace_back(&outline, 0, point_idx);
    Geometry::VoronoiDiagram voronoi;
    voronoi.construct_voronoi(segments.cbegin(), segments.cend());
    REQUIRE_FALSE(voronoi.is_valid());

    // FillConcentricInternal's settings for a 0.4 mm nozzle, 0.4 mm lines at 0.2 mm layers.
    const coord_t spacing        = scaled<coord_t>(Flow::rounded_rectangle_extrusion_spacing(0.4f, 0.2f));
    const coord_t min_bead_width = scaled<coord_t>(0.85 * 0.4);
    const auto    strategy       = BeadingStrategyFactory::makeStrategy(spacing, spacing, scaled<coord_t>(0.4), static_cast<float>(Geometry::deg2rad(10.)),
                                                                        /*print_thin_walls*/ false, min_bead_width, scaled<coord_t>(0.25 * 0.4),
                                                                        /*split_middle_threshold*/ 0.5, /*add_middle_threshold*/ 0.5,
                                                                        /*max_bead_count*/ 260, /*outer_wall_offset*/ 0, /*inward_distributed_center_wall_count*/ 1);

    SkeletalTrapezoidation wall_maker(outline, *strategy, strategy->getTransitioningAngle(), scaled<coord_t>(0.8), scaled<coord_t>(100.),
                                      scaled<coord_t>(0.25 * 0.4), scaled<coord_t>(0.4));
    std::vector<VariableWidthLines> toolpaths;
    wall_maker.generateToolpaths(toolpaths);

    size_t junctions = 0;
    for (const VariableWidthLines &lines : toolpaths)
        for (const ExtrusionLine &line : lines)
            junctions += line.size();
    CHECK(junctions == 0);
}
