#pragma once

#include "ExPolygon.hpp"
#include "GCode/FiberStrandEmitter.hpp"
#include "Polyline.hpp"

#include <vector>

namespace Slic3r {

// Lengths in mm.
struct FiberPerimeterSettings
{
    int    loops             = 1;
    double line_width        = 0.8;
    // Corners are rounded to this radius where there is room, and to a smaller one where there is not.
    double corner_radius     = 5.;
    // How the head lays a strand, which limits its length and shape.
    FiberStrandSettings strand;
};

struct FiberPerimeters
{
    // Centerline of each strand. All of them are loops whose last point repeats the first one, which lies on the
    // longest straight line of the loop. Strands closer to the walls come first.
    Polylines  strands;
    // Area the strands cover.
    ExPolygons covered;
};

// Lay loops of fiber along the inside of `area`, which is what the walls leave free, and around its holes.
// Loops that are too short, bend too tightly, overlap others or do not rest on `supported` are left out.
// `supported` is null on the first layer.
FiberPerimeters plan_fiber_perimeters(const ExPolygons &area, const ExPolygons *supported, const FiberPerimeterSettings &settings);

// `area` without what the strands cover. Slivers too narrow for a line of plastic are dropped.
ExPolygons without_fiber(const ExPolygons &area, const ExPolygons &covered);

} // namespace Slic3r
