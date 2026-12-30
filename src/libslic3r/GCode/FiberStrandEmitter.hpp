#pragma once

#include "libslic3r/Point.hpp"

#include <string>
#include <vector>

namespace Slic3r {

// How a composite head with a remote cutter lays one strand of continuous fiber.
//
// Two properties of the head shape everything here:
// - The fiber touches down behind the nozzle. To put fiber on a point, the nozzle has to be ahead of that
//   point by the contact radius, and at each corner it has to swing around the point before moving on.
// - The blade sits upstream of the nozzle. When it cuts, the head still holds a piece of fiber that nothing
//   can feed any more. The part pulls it out, so it has to be laid along the rest of the path.
//
// Lengths in mm, speeds in mm/s. The defaults are those of the FibreSeeker 3 with its 0.7 mm composite nozzle.
struct FiberStrandSettings
{
    // Distance of the nozzle ahead of the point where the fiber touches down, before and after the cut.
    double contact_radius           = 1.2;
    double contact_radius_after_cut = 1.8;
    // The cut comes this far, minus contact_radius_after_cut, before the end of the path.
    double cut_distance             = 58.;
    // Fiber fed in the air to bring the cut end from the blade to the nozzle tip.
    double restart_length           = 55.;
    // Shortest fiber path laid before the cut. This part anchors the strand while the tail is pulled out.
    double min_length_before_cut    = 20.;

    // The restart is fed this far above and beside the start point.
    double lift_height              = 1.;
    double approach_distance        = 1.;
    // Matrix fed after landing, and pulled back at the end.
    double matrix_prime             = 1.;
    double matrix_retract           = 1.;
    // Distance ironed without extruding past the end, including the contact radius.
    double finish_length            = 8.;

    // Matrix filament per mm of path, see fiber_matrix_ratio(), and its multiplier after the cut.
    double matrix_ratio             = 0.0475;
    double matrix_factor_after_cut  = 0.7;

    double start_speed              = 3.;
    double start_length             = 5.;
    double max_speed                = 30.;
    double max_speed_after_cut      = 15.;
    // At a corner or on a curve of radius R the speed is curve_speed * R / curve_radius, at least min_speed.
    double min_speed                = 3.;
    double curve_speed              = 3.;
    double curve_radius             = 10.;
    // Path length after a corner, and after the cut, before the speed goes up again.
    double slow_length              = 5.;

    // On straights, the first tension_length mm are fed with only tension_feed fiber per mm. 0 turns it off.
    double tension_length           = 0.;
    double tension_feed             = 0.5;

    // Experimental. Guide the nozzle around curves without stopping the feed to swing it at each joint. Joints up to
    // MAX_SMOOTH_TURN are taken this way, sharper ones still with a swing.
    bool   smooth_curves            = false;
    static constexpr double MAX_SMOOTH_TURN = 0.175;

    // Length of the path laid after the cut.
    double tail_length() const { return cut_distance - contact_radius_after_cut; }
    // Shortest strand that can be laid at all.
    double min_strand_length() const { return tail_length() + min_length_before_cut; }
};

// Matrix filament length per mm of path that fills the line cross section around the fiber.
double fiber_matrix_ratio(double line_width, double layer_height, double fiber_diameter, double filament_diameter, double flow_ratio);

struct FiberStrand
{
    // Where the fiber lies, from its first to its last point, in G-code coordinates.
    std::vector<Vec2d> centerline;
    // Nozzle height while laying.
    double             print_z = 0.;
    // The path ends where it starts, or beside it, so the nozzle can iron the end over the beginning.
    bool               closed = false;
};

struct FiberStrandGCode
{
    std::string gcode;
    // Where the nozzle ends, at print_z.
    Vec2d       end_position = Vec2d::Zero();
};

// Write the G-code of one strand, from the approach travel to the end of the strand. The fiber tool has to be
// selected and heated. Fiber feed is written as U and matrix feed as V, both relative.
// Throws InvalidArgument if the strand is shorter than min_strand_length() or not a usable path.
FiberStrandGCode emit_fiber_strand(const FiberStrand &strand, const FiberStrandSettings &settings);

} // namespace Slic3r
