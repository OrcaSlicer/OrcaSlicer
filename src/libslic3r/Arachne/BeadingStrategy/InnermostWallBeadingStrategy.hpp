#ifndef INNERMOST_WALL_BEADING_STRATEGY_H
#define INNERMOST_WALL_BEADING_STRATEGY_H

#include <string>
#include <vector>

#include "BeadingStrategy.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r::Arachne
{

/*!
 * Orca: a meta-strategy that gives the innermost wall a bead width of its own.
 *
 * Only the beads of the last allowed inset count as innermost: the middle two of max_bead_count, or the middle one of
 * max_bead_count - 1. Areas too narrow for that inset are left to the parent strategy.
 */
class InnermostWallBeadingStrategy : public BeadingStrategy
{
public:
    InnermostWallBeadingStrategy(coord_t max_bead_count, coord_t inner_width, coord_t innermost_width,
                                 double split_middle_threshold, double add_middle_threshold, BeadingStrategyPtr parent);

    ~InnermostWallBeadingStrategy() override = default;

    Beading compute(coord_t thickness, coord_t bead_count) const override;
    coord_t getOptimalThickness(coord_t bead_count) const override;
    coord_t getTransitionThickness(coord_t lower_bead_count) const override;
    coord_t getOptimalBeadCount(coord_t thickness) const override;
    coord_t getTransitioningLength(coord_t lower_bead_count) const override;
    float getTransitionAnchorPos(coord_t lower_bead_count) const override;
    std::vector<coord_t> getNonlinearThicknesses(coord_t lower_bead_count) const override;
    std::string toString() const override;

private:
    // Number of innermost beads among bead_count ones.
    coord_t innermost_beads(coord_t bead_count) const;

    const coord_t            max_bead_count;
    // How much narrower the innermost beads are than the other inner ones, negative if they are wider.
    const coord_t            width_reduction;
    const BeadingStrategyPtr parent;
};

} // namespace Slic3r::Arachne
#endif // INNERMOST_WALL_BEADING_STRATEGY_H
