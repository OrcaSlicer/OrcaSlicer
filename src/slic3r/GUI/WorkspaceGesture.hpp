#pragma once

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::GUI {

class PartPlateList;

// What a workspace gesture needs from the application around the plates.
class WorkspaceGesturePort
{
public:
    virtual ~WorkspaceGesturePort() = default;
    // The gesture's undo step: its time, or nothing when snapshots are suppressed.
    virtual std::optional<size_t> take_snapshot(const std::string& name) = 0;
    // Removes that step again once a cancelled gesture is fully restored.
    virtual void discard_snapshot(size_t time) = 0;
    // The settings a slice depends on besides its plate's own setup, if any.
    virtual const DynamicPrintConfig* settings() const = 0;
};

// One pointer gesture on the workspace: dragging plates, dragging a stage or
// resizing one. The first accepted motion takes the gesture's single undo step.
// A plate drag pins the frames of the stages its plates leave until it ends.
// Cancelling restores placement and the free-layout bookkeeping, restores slice
// validity where a moved plate and the settings are unchanged, and then discards
// the undo step. The caller converts the pointer to workspace-plane points and
// keeps picking and drawing.
class WorkspaceGesture
{
public:
    enum class Kind {
        None,
        // A press the workspace owns without moving anything, such as a locked grip.
        Held,
        Plates,
        Stage,
        Resize,
    };

    WorkspaceGesture() = default;
    WorkspaceGesture(const WorkspaceGesture&) = delete;
    WorkspaceGesture& operator=(const WorkspaceGesture&) = delete;

    // `index` is the plate under the grip and `indices` every plate moving with it.
    // `update_pending` records a background update scheduled before the gesture.
    void begin_plates(PartPlateList& plates, WorkspaceGesturePort& port, int index, std::vector<int> indices,
                      const Vec3d& anchor, bool update_pending, std::string snapshot_name);
    // `corner` is a resize grip (bit 0 right, bit 1 rear), or -1 to move the stage.
    // False when there is no such stage.
    bool begin_stage(PartPlateList& plates, WorkspaceGesturePort& port, const std::string& id, int corner,
                     const Vec3d& anchor, bool update_pending, std::string snapshot_name);
    void hold();
    // Follows the pointer on the workspace plane; true when the layout changed.
    bool update(const Vec3d& point);
    // Commits the destination of a plate drag: a stage, or empty for outside every stage.
    void drop(const std::string& stage_id);
    void cancel();
    // Releases pinned frames and forgets the gesture.
    void end();

    Kind kind() const { return m_kind; }
    // Beds may follow the pointer: plate drags and stage drags, including refused ones.
    bool moves_beds() const { return m_kind == Kind::Plates || m_kind == Kind::Stage; }
    // Locked members or slicing refused the stage gesture when it began.
    bool blocked() const { return m_blocked; }
    bool update_pending() const { return m_update_pending; }
    // The plate under the grip, or -1.
    int plate() const { return m_index; }
    const std::vector<int>& plates() const { return m_indices; }

private:
    struct PlateState
    {
        ObjectID id;
        Vec3d origin;
        bool affected;
        bool has_workspace_position;
        Vec2d workspace_position;
        bool slice_valid;
        bool apply_invalid;
        float slice_percent;
        // Captured for affected plates only; empty for stationary ones.
        DynamicPrintConfig setup_config;
        DynamicPrintConfig plate_config;
    };

    void start(PartPlateList& plates, WorkspaceGesturePort& port, Kind kind, const Vec3d& anchor,
               bool update_pending, std::string snapshot_name);
    void capture();
    void take_snapshot();
    // Restores the captured placement; false when it cannot be fully restored.
    bool roll_back();

    PartPlateList* m_plates {nullptr};
    WorkspaceGesturePort* m_port {nullptr};
    Kind m_kind {Kind::None};
    int m_index {-1};
    std::vector<int> m_indices;
    std::string m_stage;
    int m_corner {-1};
    // The dragged plate's or stage's origin and the pointer when the gesture began.
    Vec2d m_origin {Vec2d::Zero()};
    Vec3d m_anchor {Vec3d::Zero()};
    BoundingBoxf m_start_bounds;
    BoundingBoxf m_start_frame;
    bool m_blocked {false};
    bool m_update_pending {false};
    std::string m_snapshot_name;
    bool m_motion {false};
    std::optional<size_t> m_snapshot;
    std::optional<DynamicPrintConfig> m_settings;
    std::vector<PlateState> m_states;
    std::map<std::string, BoundingBoxf> m_pinned;
};

} // namespace Slic3r::GUI
