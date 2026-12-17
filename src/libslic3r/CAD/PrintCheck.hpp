#pragma once

#include <vector>

#include <TopoDS_Shape.hxx>

#include "libslic3r/Point.hpp"

namespace Slic3r {

class TriangleMesh;

// How a body would print with Z up, read off its mesh as the caller placed it.
namespace PrintCheck {

// The down-facing area gathered at one height: `z` above the lowest point, `min`/`max` its x-y box.
struct Level {
    double z{0}, area{0};
    Vec2d  min{Vec2d::Zero()}, max{Vec2d::Zero()};
};

struct Report {
    double             height{0};
    Vec2d              footprint{Vec2d::Zero()};
    double             bed_contact{0};   // flat faces at the lowest point
    double             overhang{0};      // faces leaning more than the angle from vertical
    double             overhang_pct{0};  // of the whole surface
    std::vector<Level> levels;           // largest first, at most six
    int                solids{0};        // of `shape`
};

// `overhang_angle` is in degrees from vertical, in (0, 90]; throws std::runtime_error otherwise.
Report check(const TopoDS_Shape& shape, const TriangleMesh& mesh, double overhang_angle);

} // namespace PrintCheck
} // namespace Slic3r
