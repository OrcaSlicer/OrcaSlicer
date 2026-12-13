#pragma once

#include "../AABBTreeLines.hpp"
#include "../Line.hpp"
#include "../Point.hpp"
#include "../libslic3r.h"
#include "utils/ExtrusionLine.hpp"

#include <unordered_set>
#include <vector>

namespace Slic3r::Arachne {

// Snapshot of the unadjusted walls of one island, independent of their printing order.
class OverhangWallOverlap
{
public:
    struct Params {
        double  limit = 0.; // Fraction of the smaller nominal wall spacing.
        double  start = 0.25; // Both thresholds are unsupported fractions.
        double  full = 0.75;
        double  transition_length = 0.; // mm, positive when overlap is enabled
        coord_t outer_spacing = 0;
        coord_t inner_spacing = 0;
    };

    struct ClippedWall {
        VariableWidthLines ordinary;
        VariableWidthLines bridges;
        // Bridge endpoints mark cuts where they meet ordinary spans. They may
        // also include the loop seam when it lies inside a bridge.
        std::unordered_set<Point, PointHash> bridge_ends;
        bool taper_bridges = true;
    };

    // All islands in one perimeter pass share the same read-only support index.
    OverhangWallOverlap(const std::vector<VariableWidthLines> &walls, const AABBTreeLines::LinesDistancer<Line> &support,
                        const Params &params);

    // When bridge cuts split a wall, adjust its clipped pieces (>= 2 junctions
    // each) using the profile of the entire wall. With taper_bridges enabled,
    // keep bridge_ends fixed and leave clipped->bridges untouched. Return true
    // only when the output contains an actual width increase.
    bool apply(ExtrusionLine &wall, ClippedWall *clipped = nullptr) const;

private:
    Params m_params;
    const AABBTreeLines::LinesDistancer<Line> &m_support;
    std::vector<AABBTreeLines::LinesDistancer<ThickLine>> m_walls;
};

} // namespace Slic3r::Arachne
