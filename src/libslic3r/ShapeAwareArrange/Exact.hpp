#ifndef slic3r_ShapeAwareArrange_Exact_hpp_
#define slic3r_ShapeAwareArrange_Exact_hpp_

// Exact continuous geometry of the shape-aware arranger: directional slides by vertex-edge ray
// distances, and the Clipper checks every returned pose passes.

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/libslic3r.h"

#include <cstddef>
#include <limits>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware { namespace detail {

constexpr coord_t NO_CONTACT = std::numeric_limits<coord_t>::max() / 4;

// Overlap allowed by the checks, absorbing integer rounding: 1 micron.
coord_t certify_tolerance();
// Kept back from an exact contact when sliding, so a slid pose certifies: 2 scaled units.
constexpr coord_t SLIDE_BACKOFF = 2;

// A set of rings (contours and holes) with their bounding box.
struct Rings
{
    Polygons    rings;
    BoundingBox bb;
};
Rings to_rings(const ExPolygons &shape);
Rings to_rings(const Polygon &hull);
Rings translated(const Rings &r, const Point &t);

// How far `moving` can travel along `axis` (0 = X, 1 = Y) in direction `sign` (+1 / -1) before it
// touches `fixed`: the smallest vertex-edge ray distance both ways, NO_CONTACT when they never meet.
// Exact for any polygons, concave or with holes, that do not overlap at the start.
coord_t slide_distance(const Rings &moving, const Rings &fixed, int axis, int sign);

// How far a convex `hull` can travel and stay inside a circle.
coord_t slide_distance_in_circle(const Polygon &hull, const Point &center, double radius, int axis, int sign);

// `shape` eroded by certify_tolerance(): what overlaps() takes as its second operand.
ExPolygons certify_shrunk(const ExPolygons &shape);

// Whether the interiors of a and b overlap by more than certify_tolerance(), `b_shrunk` being b as
// certify_shrunk() gives it and `bbb` the bounding box of b.
bool overlaps(const ExPolygons &a, const BoundingBox &abb, const ExPolygons &b_shrunk, const BoundingBox &bbb);
bool overlaps(const Polygon &hull, const ExPolygons &b_shrunk, const BoundingBox &bbb);

// The smallest distance between the outlines of a and b (0 when they cross). Stops early and returns
// a value below `need` as soon as two outlines are found closer than `need`.
double outline_distance(const ExPolygons &a, const ExPolygons &b, double need = 0.);

// Convex hull of a shape and the angle turning the hull into its smallest-area bounding box.
Polygon hull_of(const ExPolygons &shape);
double  min_area_bbox_angle(const Polygon &hull);
// Angles making each of the longest `count` hull edges parallel to the X axis.
std::vector<double> hull_edge_angles(const Polygon &hull, size_t count);

// Grows a shape by delta with round joins, every vertex on the true offset.
ExPolygons dilate(const ExPolygons &shape, coord_t delta);
// How far the arcs of dilate() may cut inside the true offset.
coord_t dilate_arc();
// How much closer than the sum of their inflations two dilated shapes in contact may be: the arcs of
// both and the certification tolerance.
coord_t spacing_tolerance();

}}}} // namespace Slic3r::arrangement::shape_aware::detail

#endif // slic3r_ShapeAwareArrange_Exact_hpp_
