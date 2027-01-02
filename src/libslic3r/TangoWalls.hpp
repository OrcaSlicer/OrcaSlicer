#pragma once

#include <cstddef>
#include <vector>

#include "Arachne/utils/ExtrusionLine.hpp"
#include "ExPolygon.hpp"
#include "Polyline.hpp"
#include "PrintConfig.hpp"
#include "libslic3r.h"

namespace Slic3r {

// The Tango wall generator: each wall is an offset of the area the previous one left, and the offset varies along the wall
// so that the walls fill that area. See docs/HLSD/tango-walls.md.
// All widths are spacings, the share of the area a line fills, as for Arachne.
struct TangoWallsParams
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
    TangoWallCount wall_count_preference = TangoWallCount::Fewest;
    // How much the outer wall may change its width.
    TangoOuterWallWidth outer_wall_width = TangoOuterWallWidth::Steady;
};

struct TangoWalls
{
    // The walls of each depth, from the outer wall.
    std::vector<Arachne::VariableWidthLines> walls;
    // What is left inside the innermost walls.
    ExPolygons                               inner_area;
    // Where no wall fits within the width limits, except for inner_area.
    ExPolygons                               gaps;
};

TangoWalls generate_tango_walls(const ExPolygons &outline, const TangoWallsParams &params);

// The parts of an area inside the walls that are large enough for infill.
ExPolygons tango_infill_rooms(const ExPolygons &inner_area, const TangoWallsParams &params);

// The parts of it that are too small for infill, where more inner walls fit better.
ExPolygons tango_small_rooms(const ExPolygons &inner_area, const TangoWallsParams &params);

// How the walls turn around the inner corners of the outline.
struct TangoCorners
{
    TangoCornerType type        = TangoCornerType::Sharp;
    // Whether the outer walls get it too.
    bool               outer_walls = false;
    // Of the G-code, in mm.
    double             resolution  = 0.;
    // With TangoCornerType::Auto, how deep the infill behind the walls has to be.
    double             infill_depth = 0.;
};

// Rounds or cuts the corners of the walls around the inner corners of the outline. What they no longer fill goes to the
// inner area, gets a small loop, or goes to the gaps, depending on its size and shape.
void shape_inner_corners(std::vector<Arachne::VariableWidthLines> &walls, ExPolygons &inner_area, ExPolygons &gaps, const ExPolygons &outline,
                         const TangoCorners &corners, const TangoWallsParams &params);

// Puts a slant where a closed inner wall steps to the side as its width changes, or goes out and back within about its own width.
void straighten_steps(std::vector<Arachne::VariableWidthLines> &walls);

// Joins each closed inner wall shorter than a length to a longer one beside it, which then turns aside and runs around it on its way.
void join_short_walls(std::vector<Arachne::VariableWidthLines> &walls, double min_length);

// Joins the closed inner walls that would print over each other where a part has room for only one of them, so that one line runs through there.
void join_pinched_walls(std::vector<Arachne::VariableWidthLines> &walls);

// Lines of gap fill for a gap, straight through its joints and up to its ends. A gap hardly longer than wide gets none.
ThickPolylines tango_gap_lines(const ExPolygon &gap, const TangoWallsParams::Width &limits, bool even = false);

} // namespace Slic3r
