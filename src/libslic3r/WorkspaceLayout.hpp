#pragma once

#include "BoundingBox.hpp"
#include "PlatePrintSetup.hpp"
#include "Point.hpp"

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

// Display geometry in workspace millimetres. A plate's title panel follows its
// bed's width within these limits; a stage's title bar sits above its frame.
inline constexpr double workspace_title_min_width = 180.;
inline constexpr double workspace_title_max_width = 280.;
inline constexpr double workspace_stage_title_height = 44.;
// Physical beds keep this separation; display clearance does not enlarge it.
inline constexpr double workspace_plate_gap = 5.;

// A bed's physical footprint on the shared workspace plane.
struct WorkspacePlateBounds
{
    std::string stage_id;
    Vec2d origin;
    BoundingBoxf bounds;
    bool locked {false};
};

// Stage frames leave room around member beds for their title panels and side
// controls; an explicitly sized frame keeps its area while enclosing them.
BoundingBoxf workspace_stage_minimum_bounds(const WorkspaceStage& stage,
                                            const std::vector<WorkspacePlateBounds>& plates);
BoundingBoxf workspace_stage_bounds(const WorkspaceStage& stage,
                                    const std::vector<WorkspacePlateBounds>& plates);
// The frame plus its title bar: the area other stages keep clear of.
BoundingBoxf workspace_stage_display_area(const BoundingBoxf& frame);
// Keep 20 mm between display areas; existing overlaps may only change when each
// required separating translation decreases.
bool can_change_workspace_stage_area(const BoundingBoxf& current, const BoundingBoxf& proposed,
                                     const std::vector<BoundingBoxf>& others);

// New plate origins, by plate index.
using WorkspaceOrigins = std::vector<std::pair<int, Vec2d>>;

// The plate footprints and stages of one workspace. Each proposal checks a whole
// edit before anything changes; nothing means the edit is refused. Stage frames
// include the display clearances drawn around member beds, so the bounds checked
// here are the bounds the workspace shows and enforces.
class WorkspaceLayout
{
public:
    // A pinned frame stays where it is while its member beds are dragged away.
    WorkspaceLayout(std::vector<WorkspacePlateBounds> plates, std::vector<WorkspaceStage> stages,
                    std::map<std::string, BoundingBoxf> pinned = {});

    const WorkspaceStage* stage(const std::string& id) const;
    BoundingBoxf stage_bounds(const std::string& id) const;
    BoundingBoxf stage_minimum_bounds(const std::string& id) const;

    // The moved beds keep a gap from every stationary bed; they may pass
    // through one another's preceding positions.
    std::optional<WorkspaceOrigins> move_plates(const std::vector<int>& indices, const Vec2d& delta) const;
    // Moves a stage anchor with all its member beds. Only restoring a captured
    // position may skip the stage separation rule.
    std::optional<WorkspaceOrigins> move_stage(const std::string& id, const Vec2d& position,
                                               bool keep_separation = true) const;
    // The frame dragged by a corner grip from `start`, held to the stage's
    // minimum enclosure and size. Bit 0 of `corner` selects the right side, bit 1 the rear.
    BoundingBoxf resize_from_corner(const std::string& id, const BoundingBoxf& start, int corner,
                                    const Vec2d& delta) const;
    bool can_resize_stage(const std::string& id, const BoundingBoxf& bounds) const;
    // Empty `id` leaves the plates outside every stage.
    bool can_assign(const std::vector<int>& indices, const std::string& id) const;
    // `member` is a plate the new stage groups, or -1.
    bool can_add_stage(const WorkspaceStage& stage, int member = -1) const;
    // The first free origin in a stage's grid at `anchor` for a bed whose
    // extents relative to its origin are `bed`.
    std::optional<Vec2d> new_plate_slot(const Vec2d& anchor, const BoundingBoxf& bed) const;
    // Rows of unlocked beds outside stages, placed below the locked beds and
    // stages and ignoring the `removed` plates. Empty when nothing moves or no
    // safe layout exists.
    WorkspaceOrigins arrangement(const std::vector<int>& removed = {}) const;

private:
    BoundingBoxf frame(const WorkspaceStage& stage) const;
    bool clear_of_stationary(const std::vector<bool>& moving, const Vec2d& delta) const;
    bool area_available(const std::string& id, const BoundingBoxf& current, const BoundingBoxf& proposed) const;

    std::vector<WorkspacePlateBounds> m_plates;
    std::vector<WorkspaceStage> m_stages;
    std::map<std::string, BoundingBoxf> m_pinned;
};

} // namespace Slic3r
