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
    // Lay loops that lie side by side as one strand, which passes from each loop to the next one towards the wall.
    bool   join_loops        = false;
    // Where along the loop strands start and end. Successive numbers, such as those of the layers, are far apart.
    // Negative for a place that depends only on the shape.
    int    seam              = -1;
    // How the head lays a strand, which limits its length and shape.
    FiberStrandSettings strand;
};

struct FiberPerimeters
{
    // Centerline of each strand. The last point of a single loop repeats the first one. A strand of several loops starts on
    // the one furthest from the walls and ends on the one closest to them, a little before it would come past its start.
    // Strands closer to the walls come first.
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
