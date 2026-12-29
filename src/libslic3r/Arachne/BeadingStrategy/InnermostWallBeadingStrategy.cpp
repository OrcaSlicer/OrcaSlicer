#include "InnermostWallBeadingStrategy.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/libslic3r.h"
#include "libslic3r/Arachne/BeadingStrategy/BeadingStrategy.hpp"

namespace Slic3r::Arachne
{

InnermostWallBeadingStrategy::InnermostWallBeadingStrategy(const coord_t      max_bead_count,
                                                           const coord_t      inner_width,
                                                           const coord_t      innermost_width,
                                                           const double       split_middle_threshold,
                                                           const double       add_middle_threshold,
                                                           BeadingStrategyPtr parent)
    : BeadingStrategy(*parent)
    , max_bead_count(max_bead_count)
    , width_reduction(inner_width - innermost_width)
    , parent(std::move(parent))
{
    // Used by the base class for the transitions to the innermost beads.
    wall_split_middle_threshold = split_middle_threshold;
    wall_add_middle_threshold   = add_middle_threshold;
    name = "InnermostWallBeadingStrategy";
}

coord_t InnermostWallBeadingStrategy::innermost_beads(const coord_t bead_count) const
{
    return std::clamp<coord_t>(bead_count - (max_bead_count - 2), 0, 2);
}

BeadingStrategy::Beading InnermostWallBeadingStrategy::compute(const coord_t thickness, const coord_t bead_count) const
{
    const coord_t innermost_count = bead_count > max_bead_count ? 0 : innermost_beads(bead_count);
    if (innermost_count == 0)
        return parent->compute(thickness, bead_count);

    // Let the parent distribute what the thickness is off the optimum by over beads of its own width, then resize the innermost ones.
    Beading       ret   = parent->compute(thickness + innermost_count * width_reduction, bead_count);
    const coord_t first = max_bead_count / 2 - 1;
    if (coord_t(ret.bead_widths.size()) != bead_count ||
        std::any_of(ret.bead_widths.begin() + first, ret.bead_widths.begin() + first + innermost_count,
                    [this](const coord_t width) { return width <= width_reduction; }))
        return parent->compute(thickness, bead_count);

    for (coord_t idx = first; idx < bead_count; ++idx) {
        // The location moves by the reduction of the beads before this one, and by half its own.
        const coord_t reduced_before = std::min(idx - first, innermost_count);
        ret.toolpath_locations[idx] -= reduced_before * width_reduction;
        if (reduced_before < innermost_count) {
            ret.toolpath_locations[idx] -= width_reduction / 2;
            ret.bead_widths[idx] -= width_reduction;
        }
    }
    ret.total_thickness = thickness;
    return ret;
}

coord_t InnermostWallBeadingStrategy::getOptimalThickness(const coord_t bead_count) const
{
    return parent->getOptimalThickness(bead_count) - innermost_beads(bead_count) * width_reduction;
}

coord_t InnermostWallBeadingStrategy::getTransitionThickness(const coord_t lower_bead_count) const
{
    return lower_bead_count < max_bead_count - 2 ? parent->getTransitionThickness(lower_bead_count) :
                                                   BeadingStrategy::getTransitionThickness(lower_bead_count);
}

coord_t InnermostWallBeadingStrategy::getOptimalBeadCount(const coord_t thickness) const
{
    for (coord_t lower_bead_count = max_bead_count; lower_bead_count >= max_bead_count - 2; --lower_bead_count)
        if (thickness >= getTransitionThickness(lower_bead_count))
            return lower_bead_count + 1;
    return std::min(parent->getOptimalBeadCount(thickness), max_bead_count - 2);
}

coord_t InnermostWallBeadingStrategy::getTransitioningLength(const coord_t lower_bead_count) const
{
    return parent->getTransitioningLength(lower_bead_count);
}

float InnermostWallBeadingStrategy::getTransitionAnchorPos(const coord_t lower_bead_count) const
{
    return lower_bead_count < max_bead_count - 2 ? parent->getTransitionAnchorPos(lower_bead_count) :
                                                   BeadingStrategy::getTransitionAnchorPos(lower_bead_count);
}

std::vector<coord_t> InnermostWallBeadingStrategy::getNonlinearThicknesses(const coord_t lower_bead_count) const
{
    return parent->getNonlinearThicknesses(lower_bead_count);
}

std::string InnermostWallBeadingStrategy::toString() const
{
    return std::string("InnermostWallBeadingStrategy+") + parent->toString();
}

} // namespace Slic3r::Arachne
