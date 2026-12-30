#pragma once

#include <cstddef>
#include <vector>

#include "Arachne/utils/ExtrusionLine.hpp"
#include "ExPolygon.hpp"
#include "Polyline.hpp"
#include "PrintConfig.hpp"
#include "libslic3r.h"

namespace Slic3r {

// The Argentum wall generator: each wall is an offset of the area the previous one left, and the offset varies along the wall
// so that the walls fill that area. See docs/HLSD/argentum-walls.md.
// All widths are spacings, the share of the area a line fills, as for Arachne.
struct ArgentumWallsParams
{
    struct Width { coord_t nominal, min, max; };

    Width   outer;
    Width   inner;
    size_t  wall_count = 0;
    // Walls generated separately inside these ones, which leave them their share of a thin part.
    size_t  later_walls = 0;
    // Keeps the inner walls this far from the outer one, see precise_outer_wall.
    coord_t outer_wall_clearance = 0;
    // The thinnest part to print, and the shallowest step beside a wall.
    coord_t min_feature = 0;
    coord_t min_step = 0;
    // An area between the walls narrower than this is closed by wider walls, if they may get that wide.
    coord_t narrow_infill = 0;
    // A strip inside nominal walls narrower than this gets gap fill. The outer walls widen to avoid it.
    coord_t max_gap = 0;
    // An area between the walls smaller than this gets solid infill.
    double  min_infill_area = 0.;
    // Wider walls close it instead, if they may get that wide.
    bool    close_pockets = true;
    // How far infill reaches into the walls, which counts for that area.
    coord_t infill_overlap = 0;
    // How many walls fill a thin part.
    ArgentumWallCount wall_count_preference = ArgentumWallCount::Fewest;
};

struct ArgentumWalls
{
    // The walls of each depth, from the outer wall.
    std::vector<Arachne::VariableWidthLines> walls;
    // What is left inside the innermost walls.
    ExPolygons                               inner_area;
    // Where no wall fits within the width limits, except for inner_area.
    ExPolygons                               gaps;
};

ArgentumWalls generate_argentum_walls(const ExPolygons &outline, const ArgentumWallsParams &params);

// The parts of an area inside the walls that are large enough for infill.
ExPolygons argentum_infill_rooms(const ExPolygons &inner_area, const ArgentumWallsParams &params);

// The parts of it that are too small for infill, where more inner walls fit better.
ExPolygons argentum_small_rooms(const ExPolygons &inner_area, const ArgentumWallsParams &params);

// How the walls turn around the inner corners of the outline.
struct ArgentumCorners
{
    // How the printer moves along a wall, in mm and seconds, which decides how long a corner takes.
    struct Motion
    {
        double speed              = 0.;
        double acceleration       = 0.;
        double jerk               = 0.;
        // Counts instead of the jerk if there is one.
        double junction_deviation = 0.;
        // Whether a rounded corner becomes one arc that is printed without slowing down inside.
        bool   smooth_arcs        = false;
    };

    ArgentumCornerType type        = ArgentumCornerType::Sharp;
    // Whether the outer walls get it too.
    bool               outer_walls = false;
    // Of the G-code, in mm.
    double             resolution  = 0.;
    Motion             outer;
    Motion             inner;
};

// Rounds or cuts the corners of the walls around the inner corners of the outline. What they no longer fill goes to the
// inner area, gets a small loop, or goes to the gaps, depending on its size and shape.
void shape_inner_corners(std::vector<Arachne::VariableWidthLines> &walls, ExPolygons &inner_area, ExPolygons &gaps, const ExPolygons &outline,
                         const ArgentumCorners &corners, const ArgentumWallsParams &params);

// Joins each closed inner wall shorter than a length to a longer one beside it, which then turns aside and runs around it on its way.
void join_short_walls(std::vector<Arachne::VariableWidthLines> &walls, double min_length);

// Lines of gap fill for a gap, straight through its joints and up to its ends. A gap hardly longer than wide gets none.
ThickPolylines argentum_gap_lines(const ExPolygon &gap, const ArgentumWallsParams::Width &limits);

} // namespace Slic3r
