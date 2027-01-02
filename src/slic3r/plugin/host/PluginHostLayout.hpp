#pragma once

#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Point.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

class Model;
class ModelObject;

// The plate layout edits behind orca.host.Plater.begin_layout_edit(). The staging, validation, planning and Model
// mutation here take no Plater, so they are testable on a plain Model; LayoutTransaction::commit() is the part that
// needs the app.
namespace layout {

// A transform staged for an instance: a whole matrix, or components laid over the instance's current transform.
struct TransformSpec
{
    std::optional<Transform3d> matrix;
    std::optional<Vec3d>       offset;
    std::optional<Vec3d>       rotation;
    std::optional<Vec3d>       scaling_factor;
    std::optional<Vec3d>       mirror;
    bool                       drop_to_bed = false;

    bool has_transform() const { return matrix || offset || rotation || scaling_factor || mirror; }
};

// Each of these raises std::invalid_argument (ValueError in Python) for a value an instance cannot take.
// A 4x4 row-major affine matrix: finite, bottom row (0, 0, 0, 1), invertible linear part.
Transform3d validated_matrix(const std::array<double, 16>& rows);
// Finite components.
Vec3d validated_vector(const Vec3d& value, const char* name);
// Finite factors, each above 1e-9.
Vec3d validated_scaling_factor(const Vec3d& value);
// Each component 1 or -1, returned exactly.
Vec3d validated_mirror(const Vec3d& value);
// A spec from the staging arguments: a matrix excludes the components; `required` refuses a spec with neither.
TransformSpec make_transform_spec(const std::optional<std::array<double, 16>>& matrix,
                                  const std::optional<Vec3d>&                  offset,
                                  const std::optional<Vec3d>&                  rotation,
                                  const std::optional<Vec3d>&                  scaling_factor,
                                  const std::optional<Vec3d>&                  mirror,
                                  bool                                         drop_to_bed,
                                  bool                                         required);
// `base` with the spec applied: the matrix as given (a skew kept), else the components given, the rest kept.
Geometry::Transformation apply_spec(const Geometry::Transformation& base, const TransformSpec& spec);

// Staged edits, addressed by ObjectID values so that they stay valid across the edits of others: a stale id is caught
// when the transaction commits.
struct MoveOp
{
    uint64_t      object_id   = 0;
    uint64_t      instance_id = 0;
    TransformSpec transform;
};

struct PrintableOp
{
    uint64_t object_id   = 0;
    uint64_t instance_id = 0;
    bool     printable   = true;
};

struct AddOp
{
    uint64_t            object_id          = 0;
    uint64_t            source_instance_id = 0; // 0: the object's first instance
    TransformSpec       transform;              // no transform: the source's
    std::optional<bool> printable;              // none: the source's
};

struct LayoutOps
{
    std::vector<MoveOp>      moves;
    std::vector<PrintableOp> printables;
    std::vector<AddOp>       adds;

    bool empty() const { return moves.empty() && printables.empty() && adds.empty(); }
};

// The plates' locks as the plan sees them. An empty function locks nothing.
struct PlateLocks
{
    // Whether the instance at (object index, instance index) is on a locked plate.
    std::function<bool(int, int)> instance_locked;
    // Whether a world bounding box reaches into a locked plate.
    std::function<bool(const BoundingBoxf3&)> box_locked;
};

// Every staged edit resolved to indices into the Model, with the transforms to set computed from the Model as it was
// before any edit of the batch: a source instance that is also moved is copied from where it was.
struct LayoutPlan
{
    struct Move
    {
        int                      object   = -1;
        int                      instance = -1;
        uint64_t                 object_id   = 0;
        uint64_t                 instance_id = 0;
        Geometry::Transformation transformation;
        bool                     drop_to_bed = false;
    };
    struct Printable
    {
        int      object   = -1;
        int      instance = -1;
        uint64_t object_id   = 0;
        uint64_t instance_id = 0;
        bool     printable   = true;
    };
    struct Add
    {
        int                      object = -1;
        int                      source = -1;
        uint64_t                 object_id = 0;
        Geometry::Transformation transformation;
        bool                     printable   = true;
        bool                     drop_to_bed = false;
    };
    std::vector<Move>      moves;
    std::vector<Printable> printables;
    std::vector<Add>       adds;
};

// The world bounding box of the object's printable parts under `transformation`, as the plates measure an instance.
BoundingBoxf3 transformed_bounding_box(const ModelObject& object, const Geometry::Transformation& transformation);

// Resolves and checks every edit against `model` without changing it: an unknown object or instance raises
// std::invalid_argument, a move of an instance on a locked plate or a placement reaching into one std::runtime_error.
LayoutPlan plan_layout(const Model& model, const LayoutOps& ops, const PlateLocks& locks);

struct AddedInstance
{
    uint64_t object_id      = 0;
    uint64_t instance_id    = 0;
    int      object_index   = -1;
    int      instance_index = -1;
};

struct LayoutApplied
{
    std::vector<std::pair<uint64_t, uint64_t>> moved;     // (object id, instance id)
    std::vector<AddedInstance>                 added;
    std::vector<std::pair<uint64_t, uint64_t>> printable; // (object id, instance id)
    std::vector<std::pair<int, int>>           placed;    // (object index, instance index) moved or added
    std::vector<int>                           objects;   // indices of the objects changed, ascending
};

// Applies a plan from plan_layout() on the same, unchanged model. It cannot fail.
LayoutApplied apply_layout(Model& model, const LayoutPlan& plan);

struct LayoutEditResult
{
    std::vector<std::pair<uint64_t, uint64_t>> moved_instances;
    std::vector<AddedInstance>                 added_instances;
    std::vector<std::pair<uint64_t, uint64_t>> updated_printable;
    uint64_t                                   project_revision = 0;
};

// One instance on a plate, by index into the Model and by ObjectID value.
struct PlateInstance
{
    int      object_index   = -1;
    int      instance_index = -1;
    uint64_t object_id      = 0;
    uint64_t instance_id    = 0;
};

// What Plater.plates() reports of one plate, in world millimetres.
struct PlateInfo
{
    int                        index   = 0;
    std::string                name;
    bool                       current = false;
    bool                       locked  = false;
    Vec3d                      origin  = Vec3d::Zero();
    Vec2d                      size    = Vec2d::Zero();
    BoundingBoxf3              bounding_box;
    Pointfs                    shape;
    std::string                print_sequence;
    std::optional<Vec2d>       wipe_tower;
    std::vector<PlateInstance> instances;
};

// The live project's revision (Plater::project_revision()), read on the UI thread.
uint64_t live_project_revision();
// Every plate of the live project; none in the G-code viewer. Read on the UI thread.
std::vector<PlateInfo> live_plates();

// What Plater.begin_layout_edit() returns. It holds no pointer into the app, so it can be staged on any thread.
struct LayoutTransaction
{
    std::string label = "Plugin Layout Edit";
    uint64_t    expected_revision = 0;
    LayoutOps   ops;
    bool        committed = false;

    void set_instance_transform(int64_t object_id, int64_t instance_id, TransformSpec transform);
    void set_instance_printable(int64_t object_id, int64_t instance_id, bool printable);
    void add_instance(int64_t object_id, int64_t source_instance_id, TransformSpec transform, std::optional<bool> printable);
    // Applies the staged edits to the live project as one undo step, on the UI thread. Raises before touching the
    // project when any check fails.
    LayoutEditResult commit();
    // Raises RuntimeError once committed.
    void require_open() const;
};

// A transaction on the live project, checked to have a Plater on the UI thread. An empty label is the default one;
// without an expected revision the project's current one is expected.
LayoutTransaction begin_layout_edit(const std::string& label, std::optional<uint64_t> expected_revision);

} // namespace layout
} // namespace Slic3r
