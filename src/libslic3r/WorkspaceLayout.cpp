#include "WorkspaceLayout.hpp"
#include "BoundingBox.hpp"
#include "PlatePrintSetup.hpp"
#include "Point.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {
bool finite_bounds(const BoundingBoxf& bounds)
{
    return bounds.defined && bounds.min.allFinite() && bounds.max.allFinite();
}

bool has_members(const std::vector<WorkspacePlateBounds>& plates, const std::string& id)
{
    return std::any_of(plates.begin(), plates.end(), [&](const WorkspacePlateBounds& plate) { return plate.stage_id == id; });
}

// A bed between `min` and `max` keeps the physical gap from every bed that stays in place.
bool clear_of(const Vec2d& min, const Vec2d& max, const std::vector<WorkspacePlateBounds>& plates,
              const std::vector<bool>& moving)
{
    for (size_t i = 0; i < plates.size(); ++i) {
        if (moving[i]) continue;
        const auto& other = plates[i].bounds;
        if (!finite_bounds(other)) return false;
        if (min.x() < other.max.x() + workspace_plate_gap && max.x() > other.min.x() - workspace_plate_gap &&
            min.y() < other.max.y() + workspace_plate_gap && max.y() > other.min.y() - workspace_plate_gap) return false;
    }
    return true;
}
}

BoundingBoxf workspace_stage_minimum_bounds(const WorkspaceStage& stage,
                                            const std::vector<WorkspacePlateBounds>& plates)
{
    BoundingBoxf beds;
    for (const auto& plate : plates)
        if (plate.stage_id == stage.id) beds.merge(plate.bounds);
    const Vec2d minimum = Vec2d::Constant(workspace_stage_min_size);
    if (!beds.defined) return BoundingBoxf(stage.position, stage.position + minimum);
    BoundingBoxf bounds(beds.min - Vec2d::Constant(workspace_stage_margin),
                        beds.max + Vec2d(workspace_controls_clearance, workspace_title_clearance));
    const Vec2d extra = (minimum - bounds.size()).cwiseMax(0.0) * 0.5;
    bounds = BoundingBoxf(bounds.min - extra, bounds.max + extra);
    // A narrow bed's title panel is wider than the bed, and its side controls follow the panel.
    for (const auto& plate : plates)
        if (plate.stage_id == stage.id && plate.bounds.defined)
            bounds.max.x() = std::max(bounds.max.x(), plate.bounds.min.x() + workspace_controls_clearance +
                std::clamp(plate.bounds.size().x(), workspace_title_min_width, workspace_title_max_width));
    return bounds;
}

BoundingBoxf workspace_stage_bounds(const WorkspaceStage& stage,
                                    const std::vector<WorkspacePlateBounds>& plates)
{
    if (!has_members(plates, stage.id))
        return stage.frame.defined ? BoundingBoxf(stage.position + stage.frame.min, stage.position + stage.frame.max) :
                                    BoundingBoxf(stage.position, stage.position + Vec2d(400, 300));
    auto bounds = workspace_stage_minimum_bounds(stage, plates);
    if (stage.frame.defined) bounds.merge(BoundingBoxf(stage.position + stage.frame.min, stage.position + stage.frame.max));
    return bounds;
}

BoundingBoxf workspace_stage_display_area(const BoundingBoxf& frame)
{
    return frame.defined ? BoundingBoxf(frame.min, frame.max + Vec2d(0.0, workspace_stage_title_height)) : BoundingBoxf{};
}

bool can_change_workspace_stage_area(const BoundingBoxf& current, const BoundingBoxf& proposed,
                                     const std::vector<BoundingBoxf>& others)
{
    const auto valid = [](const BoundingBoxf& bounds) {
        return bounds.defined && bounds.min.allFinite() && bounds.max.allFinite() &&
            bounds.size().allFinite() && bounds.size().minCoeff() > 0.;
    };
    if (!valid(current) || !valid(proposed)) return false;
    const auto penetration = [](const BoundingBoxf& area, const BoundingBoxf& neighbor) {
        // Minimum translation needed to separate the rectangles. Unlike their
        // intersection area, this decreases when leaving a containing stage.
        return std::max(0., std::min({area.max.x() - neighbor.min.x(), neighbor.max.x() - area.min.x(),
                                     area.max.y() - neighbor.min.y(), neighbor.max.y() - area.min.y()}));
    };
    for (const auto& other : others) {
        if (!valid(other)) return false;
        const BoundingBoxf clearance(other.min - Vec2d::Constant(workspace_stage_gap),
                                     other.max + Vec2d::Constant(workspace_stage_gap));
        if (!valid(clearance)) return false;
        const double before = penetration(current, clearance);
        const double after = penetration(proposed, clearance);
        if (after > 0. && (before <= 0. || after >= before)) return false;
    }
    return true;
}

WorkspaceLayout::WorkspaceLayout(std::vector<WorkspacePlateBounds> plates, std::vector<WorkspaceStage> stages,
                                 std::map<std::string, BoundingBoxf> pinned)
    : m_plates(std::move(plates)), m_stages(std::move(stages)), m_pinned(std::move(pinned))
{}

const WorkspaceStage* WorkspaceLayout::stage(const std::string& id) const
{
    const auto found = std::find_if(m_stages.begin(), m_stages.end(), [&](const WorkspaceStage& stage) { return stage.id == id; });
    return found == m_stages.end() ? nullptr : &*found;
}

BoundingBoxf WorkspaceLayout::frame(const WorkspaceStage& stage) const
{
    const auto pinned = m_pinned.find(stage.id);
    return pinned != m_pinned.end() ? pinned->second : workspace_stage_bounds(stage, m_plates);
}

BoundingBoxf WorkspaceLayout::stage_bounds(const std::string& id) const
{
    const auto* stage = this->stage(id);
    return stage ? frame(*stage) : BoundingBoxf();
}

BoundingBoxf WorkspaceLayout::stage_minimum_bounds(const std::string& id) const
{
    const auto* stage = this->stage(id);
    return stage ? workspace_stage_minimum_bounds(*stage, m_plates) : BoundingBoxf();
}

bool WorkspaceLayout::clear_of_stationary(const std::vector<bool>& moving, const Vec2d& delta) const
{
    for (size_t i = 0; i < m_plates.size(); ++i) {
        if (!moving[i]) continue;
        const auto& plate = m_plates[i];
        const Vec2d origin = plate.origin + delta;
        if (plate.locked || !origin.allFinite() || origin.cwiseAbs().maxCoeff() > workspace_coordinate_limit ||
            !finite_bounds(plate.bounds) || !clear_of(plate.bounds.min + delta, plate.bounds.max + delta, m_plates, moving))
            return false;
    }
    return true;
}

bool WorkspaceLayout::area_available(const std::string& id, const BoundingBoxf& current, const BoundingBoxf& proposed) const
{
    std::vector<BoundingBoxf> others;
    others.reserve(m_stages.size());
    for (const auto& stage : m_stages)
        if (stage.id != id) others.push_back(workspace_stage_display_area(frame(stage)));
    return can_change_workspace_stage_area(workspace_stage_display_area(current), workspace_stage_display_area(proposed), others);
}

std::optional<WorkspaceOrigins> WorkspaceLayout::move_plates(const std::vector<int>& indices, const Vec2d& delta) const
{
    if (indices.empty() || !delta.allFinite() || delta.squaredNorm() < 1e-12) return std::nullopt;
    std::vector<bool> moving(m_plates.size(), false);
    WorkspaceOrigins origins;
    for (int index : indices) {
        if (index < 0 || index >= int(m_plates.size()) || moving[index]) return std::nullopt;
        moving[index] = true;
        origins.emplace_back(index, m_plates[index].origin + delta);
    }
    if (!clear_of_stationary(moving, delta)) return std::nullopt;
    return origins;
}

std::optional<WorkspaceOrigins> WorkspaceLayout::move_stage(const std::string& id, const Vec2d& position,
                                                            bool keep_separation) const
{
    const auto* stage = this->stage(id);
    if (!stage) return std::nullopt;
    WorkspaceStage moved = *stage;
    moved.position = position;
    const Vec2d delta = position - stage->position;
    if (!valid_workspace_stage(moved) || !delta.allFinite() || delta.squaredNorm() < 1e-12) return std::nullopt;
    std::vector<bool> moving(m_plates.size(), false);
    WorkspaceOrigins origins;
    for (size_t i = 0; i < m_plates.size(); ++i)
        if (m_plates[i].stage_id == id) {
            moving[i] = true;
            origins.emplace_back(int(i), m_plates[i].origin + delta);
        }
    if (!clear_of_stationary(moving, delta)) return std::nullopt;
    const BoundingBoxf current = frame(*stage);
    if (keep_separation && !area_available(id, current, BoundingBoxf(current.min + delta, current.max + delta)))
        return std::nullopt;
    return origins;
}

BoundingBoxf WorkspaceLayout::resize_from_corner(const std::string& id, const BoundingBoxf& start, int corner,
                                                 const Vec2d& delta) const
{
    const auto* stage = this->stage(id);
    if (!stage || !start.defined) return {};
    const bool members = has_members(m_plates, id);
    const auto minimum = workspace_stage_minimum_bounds(*stage, m_plates);
    auto bounds = start;
    for (int axis = 0; axis < 2; ++axis) {
        if (corner & (1 << axis)) {
            bounds.max[axis] = std::max(bounds.max[axis] + delta[axis], bounds.min[axis] + workspace_stage_min_size);
            if (members) bounds.max[axis] = std::max(bounds.max[axis], minimum.max[axis]);
        } else {
            bounds.min[axis] = std::min(bounds.min[axis] + delta[axis], bounds.max[axis] - workspace_stage_min_size);
            if (members) bounds.min[axis] = std::min(bounds.min[axis], minimum.min[axis]);
        }
    }
    return bounds;
}

bool WorkspaceLayout::can_resize_stage(const std::string& id, const BoundingBoxf& bounds) const
{
    const auto* stage = this->stage(id);
    if (!stage || !bounds.defined) return false;
    WorkspaceStage resized = *stage;
    resized.frame = BoundingBoxf(bounds.min - stage->position, bounds.max - stage->position);
    // An unchanged area is no resize.
    if (!resized.frame.defined || !valid_workspace_stage(resized) ||
        (stage->frame.defined && stage->frame.min.isApprox(resized.frame.min, 1e-9) &&
         stage->frame.max.isApprox(resized.frame.max, 1e-9)))
        return false;
    return (!has_members(m_plates, id) || bounds.contains(workspace_stage_minimum_bounds(*stage, m_plates))) &&
        area_available(id, frame(*stage), bounds);
}

bool WorkspaceLayout::can_assign(const std::vector<int>& indices, const std::string& id) const
{
    if (indices.empty()) return false;
    auto plates = m_plates;
    for (int index : indices) {
        if (index < 0 || index >= int(plates.size())) return false;
        plates[index].stage_id = id;
    }
    if (id.empty()) return true;
    const auto* stage = this->stage(id);
    if (!stage) return false;
    const auto current = frame(*stage);
    const auto proposed = workspace_stage_bounds(*stage, plates);
    if (current.defined && proposed.defined && current.min.isApprox(proposed.min, 1e-9) && current.max.isApprox(proposed.max, 1e-9))
        return true;
    return area_available(id, current, proposed);
}

bool WorkspaceLayout::can_add_stage(const WorkspaceStage& stage, int member) const
{
    if (member < -1 || member >= int(m_plates.size()) || m_stages.size() >= workspace_stage_capacity ||
        !valid_workspace_stage(stage) || this->stage(stage.id)) return false;
    auto plates = m_plates;
    if (member >= 0) plates[member].stage_id = stage.id;
    const auto area = workspace_stage_bounds(stage, plates);
    return area_available(stage.id, area, area);
}

std::optional<Vec2d> WorkspaceLayout::new_plate_slot(const Vec2d& anchor, const BoundingBoxf& bed) const
{
    if (!finite_bounds(bed)) return std::nullopt;
    const std::vector<bool> moving(m_plates.size(), false);
    const Vec2d size = bed.size();
    for (int row = 0; row < 16; ++row)
        for (int column = 0; column < 4; ++column) {
            const Vec2d position = anchor + Vec2d(column * (size.x() + workspace_controls_clearance),
                                                  -row * (size.y() + workspace_title_clearance));
            if (position.allFinite() && position.cwiseAbs().maxCoeff() <= workspace_coordinate_limit &&
                clear_of(bed.min + position, bed.max + position, m_plates, moving))
                return position;
        }
    return std::nullopt;
}

WorkspaceOrigins WorkspaceLayout::arrangement(const std::vector<int>& removed) const
{
    // Locked beds and stage members keep their place. The movable beds form rows
    // below those fixed bounds, so the final layout cannot intersect them.
    std::vector<WorkspacePlateBounds> remaining;
    std::vector<int> movable;
    double left = 0.0;
    double top = 0.0;
    bool has_fixed = false;
    const auto fix = [&](const BoundingBoxf& box) {
        left = has_fixed ? std::min(left, box.min.x()) : box.min.x();
        top = std::max(top, box.max.y());
        has_fixed = true;
    };
    for (int i = 0; i < int(m_plates.size()); ++i) {
        if (std::find(removed.begin(), removed.end(), i) != removed.end()) continue;
        remaining.push_back(m_plates[i]);
        if (!m_plates[i].locked && m_plates[i].stage_id.empty()) movable.push_back(i);
        else fix(m_plates[i].bounds);
    }
    for (const auto& stage : m_stages) {
        const auto bounds = workspace_stage_bounds(stage, remaining);
        if (bounds.defined) fix(bounds);
    }
    if (movable.empty()) return {};

    // Rows leave room for the controls beside each bed and the title above it.
    constexpr double x_gap = workspace_controls_clearance;
    constexpr double y_gap = workspace_title_clearance + workspace_plate_gap;
    const int columns = std::max(1, int(std::ceil(std::sqrt(double(movable.size())))));
    double row_y = has_fixed ? top + y_gap : 0.0;
    double row_height = 0.0;
    double x = has_fixed ? left : 0.0;
    WorkspaceOrigins destinations;
    destinations.reserve(movable.size());
    for (size_t n = 0; n < movable.size(); ++n) {
        if (n != 0 && n % columns == 0) {
            x = has_fixed ? left : 0.0;
            row_y += row_height + y_gap;
            row_height = 0.0;
        }
        const auto& plate = m_plates[movable[n]];
        const auto& box = plate.bounds;
        if (!box.min.allFinite() || !box.max.allFinite()) return {};
        const Vec2d destination = Vec2d(x, row_y) - (box.min - plate.origin);
        if (!destination.allFinite() || destination.cwiseAbs().maxCoeff() > workspace_coordinate_limit) return {};
        destinations.emplace_back(movable[n], destination);
        x += box.max.x() - box.min.x() + x_gap;
        row_height = std::max(row_height, box.max.y() - box.min.y());
    }
    return destinations;
}

} // namespace Slic3r
