#include "WorkspaceGesture.hpp"
#include "PartPlate.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/WorkspaceLayout.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::GUI {

namespace {
// Plates are captured by identity: their indices may change before a rollback.
int plate_index(PartPlateList& plates, ObjectID id)
{
    for (int i = 0; i < plates.get_plate_count(); ++i)
        if (plates.get_plate(i)->id() == id) return i;
    return -1;
}
}

void WorkspaceGesture::start(PartPlateList& plates, WorkspaceGesturePort& port, Kind kind, const Vec3d& anchor,
                             bool update_pending, std::string snapshot_name)
{
    end();
    m_plates = &plates;
    m_port = &port;
    m_kind = kind;
    m_anchor = anchor;
    m_update_pending = update_pending;
    m_snapshot_name = std::move(snapshot_name);
    if (const auto* settings = port.settings()) m_settings = *settings;
}

void WorkspaceGesture::capture()
{
    for (int i = 0; i < m_plates->get_plate_count(); ++i) {
        auto* plate = m_plates->get_plate(i);
        const bool affected = m_kind == Kind::Plates ? std::find(m_indices.begin(), m_indices.end(), i) != m_indices.end()
                                                     : plate->stage_id() == m_stage;
        // Only moved plates can have their slice state restored, so only they need their
        // settings for comparison. Stationary plates keep just their placement.
        m_states.push_back({plate->id(), plate->get_origin(), affected, plate->has_workspace_position(),
            plate->workspace_position(), plate->is_slice_result_valid(), plate->is_apply_result_invalid(),
            plate->get_slicing_percent(), affected ? plate->print_setup().config : DynamicPrintConfig(),
            affected ? *plate->config() : DynamicPrintConfig()});
    }
}

void WorkspaceGesture::begin_plates(PartPlateList& plates, WorkspaceGesturePort& port, int index, std::vector<int> indices,
                                    const Vec3d& anchor, bool update_pending, std::string snapshot_name)
{
    start(plates, port, Kind::Plates, anchor, update_pending, std::move(snapshot_name));
    m_index = index;
    m_indices = std::move(indices);
    m_origin = plates.get_plate(index)->get_origin().head<2>();
    capture();
    // The frames the plates leave stay in place instead of following the moving beds.
    for (int i : m_indices)
        if (const auto& id = plates.get_plate(i)->stage_id(); !id.empty() && m_pinned.count(id) == 0)
            m_pinned.emplace(id, plates.stage_bounds(id));
    plates.m_pinned_stage_frames = &m_pinned;
}

bool WorkspaceGesture::begin_stage(PartPlateList& plates, WorkspaceGesturePort& port, const std::string& id, int corner,
                                   const Vec3d& anchor, bool update_pending, std::string snapshot_name)
{
    const auto stage = plates.find_stage(id);
    if (stage == plates.m_stages.end()) return false;
    start(plates, port, corner >= 0 ? Kind::Resize : Kind::Stage, anchor, update_pending, std::move(snapshot_name));
    m_stage = id;
    m_corner = corner;
    m_origin = stage->position;
    m_start_bounds = plates.stage_bounds(id);
    m_start_frame = stage->frame;
    m_blocked = plates.workspace_busy() || !anchor.allFinite();
    // A locked member holds the stage in place; it can still be resized.
    if (m_kind == Kind::Stage)
        for (int i = 0; i < plates.get_plate_count(); ++i)
            m_blocked |= plates.get_plate(i)->stage_id() == id && plates.is_locked(i);
    capture();
    return true;
}

void WorkspaceGesture::hold()
{
    end();
    m_kind = Kind::Held;
}

void WorkspaceGesture::take_snapshot()
{
    if (!std::exchange(m_motion, true)) m_snapshot = m_port->take_snapshot(m_snapshot_name);
}

bool WorkspaceGesture::update(const Vec3d& point)
{
    if (m_kind == Kind::Plates) {
        const Vec2d destination = m_origin + (point - m_anchor).head<2>();
        if (m_index < 0 || m_index >= m_plates->get_plate_count() || !point.allFinite() || !m_anchor.allFinite() ||
            !destination.allFinite() || destination.cwiseAbs().maxCoeff() > workspace_coordinate_limit)
            return false;
        const Vec2d delta = destination - m_plates->get_plate(m_index)->get_origin().head<2>();
        if (!m_plates->can_move_plates(m_indices, delta)) return false;
        take_snapshot();
        return m_plates->move_plates(m_indices, delta);
    }
    if ((m_kind != Kind::Stage && m_kind != Kind::Resize) || m_blocked) return false;
    const Vec2d delta = (point - m_anchor).head<2>();
    if (!point.allFinite() || !delta.allFinite()) return false;
    if (m_kind == Kind::Resize) {
        const auto bounds = m_plates->workspace_layout().resize_from_corner(m_stage, m_start_bounds, m_corner, delta);
        const auto current = m_plates->stage_bounds(m_stage);
        if ((bounds.min == current.min && bounds.max == current.max) || !m_plates->can_resize_stage(m_stage, bounds))
            return false;
        take_snapshot();
        return m_plates->resize_stage(m_stage, bounds);
    }
    const Vec2d destination = m_origin + delta;
    if (!m_plates->can_move_stage(m_stage, destination)) return false;
    take_snapshot();
    return m_plates->move_stage(m_stage, destination);
}

void WorkspaceGesture::drop(const std::string& stage_id)
{
    if (m_kind != Kind::Plates || !m_plates->can_set_plates_stage(m_indices, stage_id)) return;
    // A stage the plates leave keeps its preceding area, even when it becomes empty.
    for (const auto& [id, bounds] : m_pinned) {
        if (id == stage_id || !bounds.defined) continue;
        const auto source = m_plates->find_stage(id);
        if (source != m_plates->m_stages.end())
            m_plates->restore_stage_frame(id, BoundingBoxf(bounds.min - source->position, bounds.max - source->position));
    }
    m_plates->set_plates_stage(m_indices, stage_id);
}

bool WorkspaceGesture::roll_back()
{
    // A slice started during the gesture uses the moved coordinates; keep them and the undo step.
    if (m_plates->workspace_busy()) return false;
    if (m_kind == Kind::Plates) {
        if (m_states.empty()) return true;
        // Every moved plate shares one displacement back to its captured origin.
        std::vector<int> indices;
        Vec2d delta = Vec2d::Zero();
        for (const auto& state : m_states) {
            if (!state.affected) continue;
            const int index = plate_index(*m_plates, state.id);
            if (index < 0) return false;
            const Vec2d displacement = (state.origin - m_plates->get_plate(index)->get_origin()).head<2>();
            if (!indices.empty() && !delta.isApprox(displacement, 1e-8)) return false;
            delta = displacement;
            indices.push_back(index);
        }
        return !indices.empty() && (delta.squaredNorm() < 1e-12 || m_plates->move_plates(indices, delta));
    }
    const auto stage = m_plates->find_stage(m_stage);
    if (stage == m_plates->m_stages.end()) return false;
    if (m_kind == Kind::Resize) return m_plates->restore_stage_frame(m_stage, m_start_frame);
    return (stage->position - m_origin).squaredNorm() < 1e-12 || m_plates->restore_stage_position(m_stage, m_origin);
}

void WorkspaceGesture::cancel()
{
    if (!m_motion || !roll_back()) return;
    const auto* settings = m_port->settings();
    const bool same_settings = (settings != nullptr) == m_settings.has_value() && (!settings || *settings == *m_settings);
    bool restored = true;
    for (const auto& state : m_states) {
        const int index = plate_index(*m_plates, state.id);
        auto* plate = index >= 0 ? m_plates->get_plate(index) : nullptr;
        if (!plate || (plate->get_origin() - state.origin).squaredNorm() >= 1e-12) {
            restored = false;
            continue;
        }
        plate->restore_workspace_position(state.has_workspace_position, state.workspace_position);
        if (state.affected && same_settings && plate->print_setup().config == state.setup_config &&
            *plate->config() == state.plate_config) {
            plate->update_slice_result_valid_state(state.slice_valid);
            plate->update_apply_result_invalid(state.apply_invalid);
            plate->update_slicing_percent(state.slice_percent);
        }
    }
    // With the layout restored, the cancelled gesture leaves no undo step.
    if (restored && m_snapshot) m_port->discard_snapshot(*m_snapshot);
}

void WorkspaceGesture::end()
{
    if (m_kind == Kind::Plates) {
        if (m_plates->m_pinned_stage_frames == &m_pinned) m_plates->m_pinned_stage_frames = nullptr;
        m_plates->calc_bounding_boxes();
    }
    m_plates = nullptr;
    m_port = nullptr;
    m_kind = Kind::None;
    m_index = -1;
    m_indices.clear();
    m_stage.clear();
    m_corner = -1;
    m_blocked = false;
    m_update_pending = false;
    m_motion = false;
    m_snapshot.reset();
    m_settings.reset();
    m_states.clear();
    m_pinned.clear();
}

} // namespace Slic3r::GUI
