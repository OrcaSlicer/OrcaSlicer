#pragma once

#include "Point.hpp"
#include "TriangleMesh.hpp"

#include <utility>
#include <vector>

namespace Slic3r {

// A straight hole in a mesh: a part of its surface whose facets all stand square to one axis and face into the hole.
// A round hole is a cylinder; other holes are prisms of any cross-section (a slot, a D, an oval).
struct StraightHole
{
    Vec3d              centre = Vec3d::Zero();  // on the axis
    Vec3d              axis   = Vec3d::UnitZ(); // unit length
    // The convex outline of the cross-section around centre, counter-clockwise, in the frame (side, up) of
    // teardrop_frame(). A round hole: its circle.
    std::vector<Vec2d> outline;
    double             radius   = 0.;    // a round hole: the radius of its circle; 0 for other shapes
    double             t0 = 0., t1 = 0.; // extent of the wall along the axis, measured from centre
    bool               flat_top = false; // a wall facing straight down (never for a round hole)

    bool   round() const { return radius > 0.; }
    // The span across the axis, sideways: what a roof bridges; the diameter of a round hole.
    double width() const;
    // The top of the outline at s sideways, or a value below its bottom outside it.
    double top_at(double s) const;
};

// The straight holes of a mesh, transformed by trafo. inward: the walls face into the hole (a hole in a part); otherwise
// out of it (a negative volume, which cuts the hole into the part). Holes other than round ones are looked for only up
// to max_width across their axis.
std::vector<StraightHole> find_straight_holes(const indexed_triangle_set &its, const Transform3d &trafo, bool inward, double max_width);

// Upwards and sideways in the plane square to an axis: +Z projected into it, and up x axis.
std::pair<Vec3d, Vec3d> teardrop_frame(const Vec3d &axis);

// The outline of a hole grown by margin, closed upwards to a tip: the roof sides stand at sin_phi from up, the tip is
// raised by `raise` beyond where they meet. Without a tip for sin_phi >= 1.
std::vector<Vec2d> teardrop_outline(const StraightHole &hole, double sin_phi, double raise, double margin);

// A convex outline (frame of the hole) as a closed mesh along the axis from t0 to t1, between s0 and s1 sideways.
indexed_triangle_set extrude_outline(const StraightHole &hole, std::vector<Vec2d> outline, double t0, double t1,
                                     double s0 = -1e9, double s1 = 1e9);

} // namespace Slic3r
