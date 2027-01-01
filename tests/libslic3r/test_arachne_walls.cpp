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
#include <catch2/catch_message.hpp>
#include "libslic3r/Arachne/WallToolPaths.hpp"
#include "libslic3r/Arachne/SkeletalTrapezoidation.hpp"
#include "libslic3r/Arachne/utils/ExtrusionLine.hpp"
#include "libslic3r/Arachne/BeadingStrategy/BeadingStrategyFactory.hpp"
#include "libslic3r/Arachne/BeadingStrategy/BeadingStrategy.hpp"
#include "libslic3r/Flow.hpp"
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
#include "libslic3r/libslic3r.h"
#include <string>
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

namespace {
// The perimeter settings of a 0.6 mm nozzle with 0.62 mm walls at 0.3 mm layers and one wall left, as on a
// tapering tip where only the outer wall still fits.
struct SingleWallSetup
{
    static constexpr double nozzle_mm = 0.6, width_mm = 0.62, layer_height = 0.3;
    const coord_t           width   = scaled<coord_t>(width_mm);
    const coord_t           spacing = scaled<coord_t>(Flow::rounded_rectangle_extrusion_spacing(float(width_mm), float(layer_height)));
    WallToolPathsParams     params;

    explicit SingleWallSetup(bool keep_last_printed_line)
    {
        params.min_bead_width                   = static_cast<float>(0.85 * nozzle_mm);
        params.min_feature_size                 = static_cast<float>(0.25 * nozzle_mm);
        params.wall_transition_length           = static_cast<float>(nozzle_mm);
        params.wall_transition_angle            = 10.f;
        params.wall_transition_filter_deviation = static_cast<float>(0.25 * nozzle_mm);
        params.wall_distribution_count          = 1;
        params.keep_last_printed_line           = keep_last_printed_line;
    }

    // Generates one wall for the outline and returns its printed lines; zero-width contour lines are not printed.
    std::vector<ExtrusionLine> printed_lines(const Polygon &shape) const
    {
        // WallToolPaths keeps a reference to its outline, so the outline must outlive it.
        const Polygons outline{shape};
        WallToolPaths  wall_tool_paths(outline, spacing, spacing, 1, -coord_t(width / 2 - spacing / 2), layer_height, params);
        std::vector<ExtrusionLine> lines;
        for (const VariableWidthLines &inset : wall_tool_paths.getToolPaths())
            for (const ExtrusionLine &line : inset)
                if (std::any_of(line.begin(), line.end(), [](const ExtrusionJunction &j) { return j.w > 0; }))
                    lines.push_back(line);
        return lines;
    }
};

Polygon rectangle(coord_t short_side, coord_t long_side)
{
    // Away from the origin, like a part on the bed.
    const Point o = Point::new_scale(100., 100.);
    return Polygon{o, o + Point(long_side, 0), o + Point(long_side, short_side), o + Point(0, short_side)};
}

Polygon rotated_regular_polygon(size_t sides, double diameter_mm, double phase)
{
    Polygon polygon;
    for (size_t i = 0; i < sides; ++i) {
        const double a = phase + 2. * M_PI * double(i) / double(sides);
        polygon.points.emplace_back(Point(scaled<double>(100. + diameter_mm / 2. * std::cos(a)), scaled<double>(100. + diameter_mm / 2. * std::sin(a))));
    }
    return polygon;
}
} // anonymous namespace

// Narrower than about 1.7 line widths an island prints as one centre bead. A near-square island's bead runs
// along its short central medial-axis edge, as long as the two sides differ, which is too short to print as a line.
TEST_CASE("Arachne keeps the only bead of a near-square island", "[Arachne][Regression]") {
    const double  side_mm = GENERATE(0.4, 0.6, 0.8, 0.9);
    const coord_t side    = scaled<coord_t>(side_mm);
    const coord_t excess  = GENERATE_COPY(coord_t(0), coord_t(6), coord_t(1000), side / 20, side / 5);
    const bool    top     = GENERATE(false, true);
    CAPTURE(side_mm, excess, top);

    SingleWallSetup setup(true);
    setup.params.is_top_or_bottom_layer = top;
    CHECK(setup.printed_lines(rectangle(side, side + excess)).size() == 1);
}

TEST_CASE("Arachne keeps the only bead of a small rotated polygon", "[Arachne][Regression]") {
    // Each of these lost its bead with a 0.1234 rad rotation, and printed one unrotated.
    const auto [sides, diameter_mm] = GENERATE(table<size_t, double>({{12, 0.45}, {12, 0.5}, {12, 0.75}, {64, 0.75}}));
    CAPTURE(sides, diameter_mm);

    const SingleWallSetup setup(true);
    CHECK(setup.printed_lines(rotated_regular_polygon(sides, diameter_mm, 0.1234)).size() == 1);
}

TEST_CASE("Arachne keeps the only bead as a line when it is long enough to print as one", "[Arachne][Regression]") {
    // A 0.9 x 1.8 mm island's bead is a straight line about 0.9 mm long. A large minimum wall length would remove
    // it; it must stay a line rather than shrink to a dot.
    SingleWallSetup setup(true);
    setup.params.min_length_factor = 5.f;
    const coord_t side             = scaled<coord_t>(0.9);

    const std::vector<ExtrusionLine> lines = setup.printed_lines(rectangle(side, 2 * side));
    REQUIRE(lines.size() == 1);
    // A dot would be 5/8 of the bead width, about 0.56 mm.
    CHECK(lines.front().getLength() > side * 3 / 4);
}

TEST_CASE("Arachne removes a near-square island's short bead unless asked to keep the last line", "[Arachne]") {
    // The option is off for fills and inner walls, where the outline is already surrounded by printed walls.
    const SingleWallSetup setup(false);
    const coord_t         side = scaled<coord_t>(0.9);
    CHECK(setup.printed_lines(rectangle(side, side + side / 20)).empty());
}

// The walls fill the webs between these holes, so the inner contours of neighbouring holes meet on the web's
// centerline. Joining them there with opposite directions leaves a path that never closes, and the fill then
// covers the holes and the walls around them.
TEST_CASE("Arachne keeps the inner contour out of holes separated by filled webs", "[Arachne][Regression]") {
    // The bug depends on the order the skeletal graph is walked in, so the outline is slightly irregular on purpose.
    const Polygons holes{
        Polygon::new_scale({{10.2, 10.65}, {10.15, 17.65}, {17.75, 17.75}, {17.7, 10.65}}),
        Polygon::new_scale({{1.85, 10.15}, {1.8, 17.7}, {9.4, 17.7}, {9.45, 10.15}}),
        Polygon::new_scale({{10.15, 1.85}, {10.1, 8.85}, {17.75, 8.85}, {17.7, 1.8}})};
    Polygons outline{Polygon::new_scale({{19.55, 0.}, {19.55, 19.5}, {0., 19.55}, {0., 0.}})};
    outline.insert(outline.end(), holes.begin(), holes.end());

    // Two walls, 0.42 mm outer and 0.45 mm inner, at 0.2 mm layers with a 0.4 mm nozzle.
    constexpr double nozzle_mm = 0.4, layer_height = 0.2;
    WallToolPathsParams params;
    params.min_bead_width                   = static_cast<float>(0.85 * nozzle_mm);
    params.min_feature_size                 = static_cast<float>(0.25 * nozzle_mm);
    params.wall_transition_length           = static_cast<float>(nozzle_mm);
    params.wall_transition_angle            = 10.f;
    params.wall_transition_filter_deviation = static_cast<float>(0.25 * nozzle_mm);
    params.wall_distribution_count          = 1;

    const coord_t outer_spacing = scaled<coord_t>(Flow::rounded_rectangle_extrusion_spacing(0.42f, static_cast<float>(layer_height)));
    const coord_t inner_spacing = scaled<coord_t>(Flow::rounded_rectangle_extrusion_spacing(0.45f, static_cast<float>(layer_height)));
    WallToolPaths wall_tool_paths(outline, outer_spacing, inner_spacing, 2, 0, layer_height, params);
    const Polygons &inner_contour = wall_tool_paths.getInnerContour();

    // The solid quarter of the plate still gets its fill.
    CHECK(contains(inner_contour, Point::new_scale(5., 5.)));
    for (const Polygon &hole : holes) {
        CAPTURE(hole.centroid());
        CHECK_FALSE(contains(inner_contour, hole.centroid()));
    }
}

namespace {
Polygons single_wall_inner_contour(const Polygons &outline, float angle)
{
    constexpr float layer_height = 0.08f;
    const coord_t   spacing      = scaled<coord_t>(Flow::rounded_rectangle_extrusion_spacing(0.42f, layer_height));

    WallToolPathsParams params;
    params.min_bead_width                   = 0.34f;
    params.min_feature_size                 = 0.1f;
    params.wall_transition_length           = 0.4f;
    params.wall_transition_filter_deviation = 0.1f;
    params.wall_transition_angle            = angle;
    params.is_top_or_bottom_layer           = true;

    WallToolPaths walls(outline, spacing, spacing, 1, 0, layer_height, params);
    return walls.getInnerContour();
}

} // anonymous namespace

// The walls fill the gap above the triangular hole, leaving room for infill below it.
TEST_CASE("Arachne closes the inner contour where a pair of walls fills the gap", "[Arachne][Regression]")
{
    const Polygons outline{
        Polygon{{10000000, 9000000}, {8800000, 8550000}, {8000000, 10000000}, {7900000, 8850000}, {5000000, 8500000}, {8000000, 0}},
        Polygon{{7000000, 7000000}, {7850000, 7700000}, {7900000, 7600000}}};

    const Polygons inner = single_wall_inner_contour(outline, 10.f);
    CHECK(contains(inner, Point::new_scale(7.5, 5.)));
    CHECK_FALSE(contains(inner, Point::new_scale(7.58, 7.43)));
}

// With the hole this close to the concave edge, the main body needs infill on both sides of the hole.
TEST_CASE("Arachne preserves infill around a hole near a concave boundary", "[Arachne][Regression]")
{
    const Polygon outer{
        {7445394, 8896517}, {7593404, 10000000}, {5000000, 10000000}, {5000000, 8514146}, {5108408, 8490490},
        {5157385, 8460046}, {5177213, 8404095}, {5158427, 8349326}, {5000000, 8150293}, {5000000, 4000000},
        {10000000, 4000000}, {10000000, 8850235}, {9909884, 8817097}, {9660783, 8817097}, {9544672, 8858294},
        {9481522, 8963419}, {9352619, 9620020}, {9331103, 9655520}, {9271066, 9664020}, {9240885, 9635980},
        {8994687, 9100159}, {8793607, 8532623}, {8207350, 9752238}, {8170190, 9775740}, {8144693, 9766190},
        {8131072, 9739788}, {8042564, 8931246}, {7972385, 8853384}, {7922543, 8835177}, {7540868, 8768932},
        {7467605, 8814691}};
    Polygon hole{
        {8074911, 5995194}, {7808769, 5996667}, {7398643, 6086636}, {6859772, 6317528}, {6154649, 6738030},
        {6099767, 6813318}, {6110526, 6907800}, {6321560, 7095082}, {6509037, 7230483}, {6902769, 7457081},
        {7322590, 7625254}, {7769226, 7735317}, {7838471, 7723778}, {7885370, 7669797}, {7887097, 7598566},
        {7796983, 7463580}, {7705120, 7262161}, {7683909, 7165210}, {7684029, 6975634}, {7733417, 6794022},
        {7823152, 6620243}, {7943617, 6454892}, {8240849, 6150324}, {8265756, 6101578}, {8251402, 6046652},
        {8205246, 6016107}};

    const auto [angle, shift] = GENERATE(table<float, double>({{10.f, 0.}, {20.f, 0.}, {10.f, -0.05}}));
    CAPTURE(angle, shift);
    hole.translate(Point::new_scale(0., shift));
    const Polygons inner = single_wall_inner_contour({outer, hole}, angle);
    CHECK(contains(inner, Point::new_scale(7.5, 5.)));
    CHECK(contains(inner, Point::new_scale(6.5, 8.3)));
    CHECK_FALSE(contains(inner, Point::new_scale(7., 6.8)));
}

namespace {

// Plates of one thickness, each from one point to another in mm, and turned round the origin.
Polygons plates(const std::vector<std::pair<Vec2d, Vec2d>> &lines, double thickness, double angle = 0.)
{
    Polygons out;
    for (const auto &[from, to] : lines) {
        const Vec2d along = (to - from).normalized(), across = 0.5 * thickness * Vec2d(-along.y(), along.x());
        Polygon    &plate = out.emplace_back();
        for (const Vec2d &p : {Vec2d(from - across), Vec2d(to - across), Vec2d(to + across), Vec2d(from + across)})
            plate.points.emplace_back(Point::new_scale(p.x(), p.y()));
    }
    out = union_(out);
    for (Polygon &polygon : out)
        polygon.rotate(Geometry::deg2rad(angle));
    return out;
}

struct Walls
{
    size_t             tiny = 0; // Lines shorter than any side of the plates
    std::vector<Point> points;
    Polygons           printed;
};

Walls walls_of(const Polygons &outline, size_t loops, bool sharp_corners)
{
    WallToolPathsParams params;
    params.min_bead_width                   = 0.34f;
    params.min_feature_size                 = 0.1f;
    params.wall_transition_length           = 0.4f;
    params.wall_transition_angle            = 10.f;
    params.wall_transition_filter_deviation = 0.1f;
    params.wall_distribution_count          = 1;
    params.sharp_corners                    = sharp_corners;
    WallToolPaths paths(outline, scaled<coord_t>(0.4), scaled<coord_t>(0.4), loops, 0, 0.2, params);

    Walls out;
    for (const VariableWidthLines &inset : paths.getToolPaths())
        for (const ExtrusionLine &line : inset) {
            out.tiny += line.getLength() < scaled<coord_t>(3.);
            for (size_t i = 0; i < line.junctions.size(); ++i) {
                const ExtrusionJunction &junction = line.junctions[i];
                out.points.emplace_back(junction.p);
                if (i > 0 && line.junctions[i - 1].p != junction.p)
                    append(out.printed, offset(Polyline{line.junctions[i - 1].p, junction.p}, float(std::min(line.junctions[i - 1].w, junction.w) / 2)));
            }
        }
    out.printed = union_(out.printed);
    return out;
}

} // namespace

TEST_CASE("Arachne walls turn sharply where plates meet (#4897)", "[Arachne]")
{
    const auto [name, lines] = GENERATE(table<std::string, std::vector<std::pair<Vec2d, Vec2d>>>({
        {"crossing", {{{-10., 0.}, {10., 0.}}, {{0., -10.}, {0., 10.}}}},
        {"tee", {{{-10., 0.}, {10., 0.}}, {{0., 0.}, {0., 10.}}}},
        {"ring", {{{-10., -9.2}, {10., -9.2}}, {{9.2, -10.}, {9.2, 10.}}, {{10., 9.2}, {-10., 9.2}}, {{-9.2, 10.}, {-9.2, -10.}}}},
    }));
    const double angle = GENERATE(0., 27.);
    CAPTURE(name, angle);

    // Four lines of 0.4 mm fill the plates.
    const Polygons outline = plates(lines, 1.6, angle);
    const Walls    sharp   = walls_of(outline, 3, true);
    CHECK(sharp.tiny == 0);
    CHECK(area(diff(outline, sharp.printed)) < 0.03 * area(outline));
    CHECK(area(diff(sharp.printed, offset(outline, scaled<float>(0.02)))) < scaled<double>(0.01) * scaled<double>(1.));

    if (name == "crossing")
        CHECK(walls_of(outline, 3, false).tiny > 0);
}

TEST_CASE("Arachne walls of a thin plate keep their width up to a thicker one", "[Arachne]")
{
    // Two lines fill the thin plate. Narrower ones would leave a slit between them.
    const Polygons outline = union_(plates({{{0., -4.}, {0., 4.}}}, 1.1), plates({{{-10., 0.}, {10., 0.}}}, 1.7));
    const Polygons arm     = plates({{{0., 1.5}, {0., 3.4}}}, 0.4);
    CHECK(area(diff(arm, walls_of(outline, 2, true).printed)) < 0.01 * area(arm));
}

TEST_CASE("Arachne walls stay round in a shallow notch", "[Arachne]")
{
    // The bump sticks out from the strip by less than two lines.
    const Polygons shallow = plates({{{-10., 0.}, {10., 0.}}, {{0., 0.}, {0., 1.6}}}, 1.6);
    CHECK(walls_of(shallow, 2, true).points == walls_of(shallow, 2, false).points);
    const Polygons deep = plates({{{-10., 0.}, {10., 0.}}, {{0., 0.}, {0., 3.}}}, 1.6);
    CHECK(walls_of(deep, 2, true).points != walls_of(deep, 2, false).points);
}

TEST_CASE("Arachne walls turn sharply where infill is between them", "[Arachne]")
{
    const double   thickness = GENERATE(3.2, 6.);
    const Polygons outline   = plates({{{-10., 0.}, {10., 0.}}, {{0., -10.}, {0., 10.}}}, thickness);
    CAPTURE(thickness);

    // The two lines of 0.4 mm along the sides turn this far inside the corner.
    for (const double inside : {0.2, 0.6}) {
        const double at       = thickness / 2. - inside;
        const auto   turns_at = [&](const Walls &walls) {
            return std::any_of(walls.points.begin(), walls.points.end(), [&](const Point &p) { return (unscaled(p) - Vec2d(at, at)).norm() < 0.03; });
        };
        CAPTURE(inside);
        CHECK(turns_at(walls_of(outline, 2, true)));
        CHECK_FALSE(turns_at(walls_of(outline, 2, false)));
    }
}
