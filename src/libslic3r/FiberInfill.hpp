#pragma once

#include "ExPolygon.hpp"
#include "FiberPerimeters.hpp"
#include "Polyline.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

// What the fiber infill of one layer looks like.
struct FiberInfillStep
{
    enum class Pattern {
        // Only plastic.
        None,
        // Straight strands side by side, each with its own cut. Where they would be too short, a grid.
        Lines,
        // One strand that goes back and forth, with wide turns at the ends of its rows.
        Grid,
        // Loops along the border, joined into one strand.
        Spiral
    };
    Pattern pattern  = Pattern::None;
    // Direction of lines and grids in degrees.
    double  angle    = 0.;
    // Wind a spiral the other way round.
    bool    reversed = false;

    bool operator==(const FiberInfillStep &other) const
    {
        return pattern == other.pattern && angle == other.angle && reversed == other.reversed;
    }
};

// Read a list like "spiral, grid 0, spiral reversed, grid 90, none". Nothing if it contains anything else.
std::optional<std::vector<FiberInfillStep>> parse_fiber_infill_sequence(const std::string &text);

class PrintRegionConfig;

// Whether the region asks for fiber perimeters or fiber infill.
bool has_continuous_fiber(const PrintRegionConfig &config);

// Fiber infill of the given layer. Layers count from the first one with fiber.
FiberInfillStep fiber_infill_step(const PrintRegionConfig &config, size_t layer);

// Lengths in mm.
struct FiberInfillSettings
{
    FiberInfillStep        step;
    // Distance between the centers of neighboring lines or loops. The rows of a grid are at least two turn radii apart.
    double                 spacing = 0.8;
    // How far the ends of lines, the turns of a grid and the outermost loop reach into the walls or fiber perimeters around.
    double                 overlap = 0.;
    // Line width, radius of the turns, place of the seam and the way the head lays a strand.
    FiberPerimeterSettings layout;
};

struct FiberInfill
{
    // Strands that end beside a part of themselves.
    Polylines  spirals;
    // Strands with two loose ends.
    Polylines  lines;
    // Area the strands cover.
    ExPolygons covered;
};

// Fill `area` with fiber where it rests on `supported`. What fiber cannot reach is left for plastic.
FiberInfill plan_fiber_infill(const ExPolygons &area, const ExPolygons &supported, const FiberInfillSettings &settings);

} // namespace Slic3r
