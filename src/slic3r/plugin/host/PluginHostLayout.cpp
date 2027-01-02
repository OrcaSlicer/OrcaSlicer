#include "PluginHostLayout.hpp"
#include "PluginHostBindings.hpp"
#include "PluginHostUi.hpp"

#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Config.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/LifecycleEvents.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <slic3r/GUI/BackgroundSlicingProcess.hpp>
#include <slic3r/GUI/GLCanvas3D.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/GUI_ObjectList.hpp>
#include <slic3r/GUI/Gizmos/GLGizmosManager.hpp>
#include <slic3r/GUI/Jobs/Worker.hpp>
#include <slic3r/GUI/Operations/ObjectOps.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <pybind11/cast.h>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>
#include <pybind11/stl.h>

#include <boost/algorithm/string/trim.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <wx/app.h>

namespace py = pybind11;

namespace Slic3r {
namespace layout {
namespace {

constexpr const char* default_label = "Plugin Layout Edit";

std::string id_text(uint64_t object_id, uint64_t instance_id)
{
    return "object " + std::to_string(object_id) + " instance " + std::to_string(instance_id);
}

uint64_t positive_id(int64_t id, const char* name)
{
    if (id <= 0)
        throw std::invalid_argument(std::string(name) + " must be a positive id, as ModelObject.id() and ModelInstance.id() return");
    return uint64_t(id);
}

// Indices of the live objects and instances by their ObjectID values.
struct IdIndex
{
    std::map<uint64_t, int>                      objects;
    std::map<std::pair<uint64_t, uint64_t>, int> instances;

    explicit IdIndex(const Model& model)
    {
        for (std::size_t o = 0; o < model.objects.size(); ++o) {
            const ModelObject& object = *model.objects[o];
            objects.emplace(object.id().id, int(o));
            for (std::size_t i = 0; i < object.instances.size(); ++i)
                instances.emplace(std::make_pair(object.id().id, object.instances[i]->id().id), int(i));
        }
    }

    int object(uint64_t object_id) const
    {
        const auto it = objects.find(object_id);
        if (it == objects.end())
            throw std::invalid_argument("There is no object " + std::to_string(object_id)
                                        + " in the project; it was deleted, or the id is not an object's. Nothing was applied");
        return it->second;
    }

    std::pair<int, int> instance(uint64_t object_id, uint64_t instance_id) const
    {
        const int  o  = object(object_id);
        const auto it = instances.find({object_id, instance_id});
        if (it == instances.end())
            throw std::invalid_argument("There is no " + id_text(object_id, instance_id)
                                        + " in the project; it was deleted, or the id is not one of that object's instances. "
                                          "Nothing was applied");
        return {o, it->second};
    }
};

} // namespace

Transform3d validated_matrix(const std::array<double, 16>& rows)
{
    for (double value : rows)
        if (!std::isfinite(value))
            throw std::invalid_argument("matrix holds a value that is not finite");
    const std::array<double, 4> bottom = {rows[12], rows[13], rows[14], rows[15]};
    const std::array<double, 4> affine = {0.0, 0.0, 0.0, 1.0};
    for (std::size_t i = 0; i < 4; ++i)
        if (std::abs(bottom[i] - affine[i]) > 1e-6)
            throw std::invalid_argument("matrix must be affine: its bottom row must be (0, 0, 0, 1)");
    Transform3d transform = Transform3d::Identity();
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            transform.matrix()(r, c) = rows[std::size_t(r * 4 + c)];
    if (std::abs(transform.linear().determinant()) <= 1e-12)
        throw std::invalid_argument("matrix is singular: its 3x3 linear part has no inverse");
    return transform;
}

Vec3d validated_vector(const Vec3d& value, const char* name)
{
    if (!value.allFinite())
        throw std::invalid_argument(std::string(name) + " holds a value that is not finite");
    return value;
}

Vec3d validated_scaling_factor(const Vec3d& value)
{
    validated_vector(value, "scaling_factor");
    if ((value.array() <= 1e-9).any())
        throw std::invalid_argument("scaling_factor must be positive on every axis; mirror with mirror=");
    return value;
}

Vec3d validated_mirror(const Vec3d& value)
{
    validated_vector(value, "mirror");
    Vec3d out;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(value[i] - 1.0) <= 1e-9)
            out[i] = 1.0;
        else if (std::abs(value[i] + 1.0) <= 1e-9)
            out[i] = -1.0;
        else
            throw std::invalid_argument("mirror must be 1 or -1 on every axis");
    }
    return out;
}

TransformSpec make_transform_spec(const std::optional<std::array<double, 16>>& matrix,
                                  const std::optional<Vec3d>&                  offset,
                                  const std::optional<Vec3d>&                  rotation,
                                  const std::optional<Vec3d>&                  scaling_factor,
                                  const std::optional<Vec3d>&                  mirror,
                                  bool                                         drop_to_bed,
                                  bool                                         required)
{
    TransformSpec spec;
    spec.drop_to_bed = drop_to_bed;
    if (matrix) {
        if (offset || rotation || scaling_factor || mirror)
            throw std::invalid_argument("Give either matrix or offset, rotation, scaling_factor and mirror, not both");
        spec.matrix = validated_matrix(*matrix);
        return spec;
    }
    if (offset)
        spec.offset = validated_vector(*offset, "offset");
    if (rotation)
        spec.rotation = validated_vector(*rotation, "rotation");
    if (scaling_factor)
        spec.scaling_factor = validated_scaling_factor(*scaling_factor);
    if (mirror)
        spec.mirror = validated_mirror(*mirror);
    if (required && !spec.has_transform())
        throw std::invalid_argument("Give matrix, or at least one of offset, rotation, scaling_factor and mirror");
    return spec;
}

Geometry::Transformation apply_spec(const Geometry::Transformation& base, const TransformSpec& spec)
{
    if (spec.matrix)
        return Geometry::Transformation(*spec.matrix);
    Geometry::Transformation out = base;
    if (spec.offset)
        out.set_offset(*spec.offset);
    if (spec.rotation)
        out.set_rotation(*spec.rotation);
    // Setting the scale drops the mirror, so the mirror is set again after it: the one given, else the instance's.
    const Vec3d mirror = spec.mirror ? *spec.mirror : out.get_mirror();
    if (spec.scaling_factor)
        out.set_scaling_factor(*spec.scaling_factor);
    if (spec.scaling_factor || spec.mirror)
        out.set_mirror(mirror);
    return out;
}

BoundingBoxf3 transformed_bounding_box(const ModelObject& object, const Geometry::Transformation& transformation)
{
    // As ModelObject::instance_convex_hull_bounding_box(), which the plates measure an instance with.
    BoundingBoxf3 box;
    for (const ModelVolume* volume : object.volumes)
        if (volume->is_model_part())
            box.merge(volume->get_convex_hull().transformed_bounding_box(transformation.get_matrix() * volume->get_matrix()));
    return box;
}

LayoutPlan plan_layout(const Model& model, const LayoutOps& ops, const PlateLocks& locks)
{
    const IdIndex index(model);
    const auto    instance_locked = [&](int object, int instance) {
        return locks.instance_locked && locks.instance_locked(object, instance);
    };
    const auto check_placement = [&](const ModelObject& object, const Geometry::Transformation& transformation,
                                     const std::string& what) {
        const BoundingBoxf3 box = transformed_bounding_box(object, transformation);
        if (box.defined && locks.box_locked && locks.box_locked(box))
            throw std::runtime_error(what + " would reach into a locked plate; unlock the plate first. Nothing was applied");
    };

    LayoutPlan plan;
    for (const MoveOp& op : ops.moves) {
        const auto [o, i]          = index.instance(op.object_id, op.instance_id);
        const ModelObject& object  = *model.objects[std::size_t(o)];
        const std::string  subject = "Moving " + id_text(op.object_id, op.instance_id);
        if (instance_locked(o, i))
            throw std::runtime_error(id_text(op.object_id, op.instance_id)
                                     + " is on a locked plate; unlock the plate first. Nothing was applied");
        LayoutPlan::Move move{o, i, op.object_id, op.instance_id,
                              apply_spec(object.instances[std::size_t(i)]->get_transformation(), op.transform),
                              op.transform.drop_to_bed};
        check_placement(object, move.transformation, subject);
        plan.moves.push_back(std::move(move));
    }
    for (const PrintableOp& op : ops.printables) {
        const auto [o, i] = index.instance(op.object_id, op.instance_id);
        plan.printables.push_back({o, i, op.object_id, op.instance_id, op.printable});
    }
    for (const AddOp& op : ops.adds) {
        const int          o      = index.object(op.object_id);
        const ModelObject& object = *model.objects[std::size_t(o)];
        int                source = 0;
        if (op.source_instance_id != 0)
            source = index.instance(op.object_id, op.source_instance_id).second;
        else if (object.instances.empty())
            throw std::invalid_argument("Object " + std::to_string(op.object_id) + " has no instance to copy. Nothing was applied");
        const ModelInstance& from = *object.instances[std::size_t(source)];
        LayoutPlan::Add      add{o, source, op.object_id, apply_spec(from.get_transformation(), op.transform),
                            op.printable.value_or(from.printable), op.transform.drop_to_bed};
        check_placement(object, add.transformation, "A copy of " + id_text(op.object_id, from.id().id));
        plan.adds.push_back(std::move(add));
    }
    return plan;
}

LayoutApplied apply_layout(Model& model, const LayoutPlan& plan)
{
    LayoutApplied applied;
    std::set<int> objects;
    const auto drop = [](ModelObject& object, std::size_t instance) {
        // As a placed instance (Ops::placed_instance()): only this instance comes to rest on the bed, by its lowest point.
        object.invalidate_bounding_box();
        const double min_z = object.get_instance_min_z(instance);
        if (min_z != 0.0)
            object.translate_instance(instance, Vec3d(0.0, 0.0, -min_z));
    };

    for (const LayoutPlan::Move& move : plan.moves) {
        ModelObject& object = *model.objects[std::size_t(move.object)];
        object.instances[std::size_t(move.instance)]->set_transformation(move.transformation);
        if (move.drop_to_bed)
            drop(object, std::size_t(move.instance));
        applied.moved.emplace_back(move.object_id, move.instance_id);
        applied.placed.emplace_back(move.object, move.instance);
        objects.insert(move.object);
    }
    for (const LayoutPlan::Printable& printable : plan.printables) {
        model.objects[std::size_t(printable.object)]->instances[std::size_t(printable.instance)]->printable = printable.printable;
        applied.printable.emplace_back(printable.object_id, printable.instance_id);
        objects.insert(printable.object);
    }
    // The first source and the first copy of each object that gains instances, for its copies' assembly poses.
    std::map<int, std::pair<std::size_t, std::size_t>> copied;
    for (const LayoutPlan::Add& add : plan.adds) {
        ModelObject&      object = *model.objects[std::size_t(add.object)];
        const std::size_t index  = object.instances.size();
        ModelInstance*    copy   = object.add_instance(*object.instances[std::size_t(add.source)]);
        copy->set_transformation(add.transformation);
        copy->printable = add.printable;
        if (add.drop_to_bed)
            drop(object, index);
        copied.emplace(add.object, std::make_pair(std::size_t(add.source), index));
        applied.added.push_back({add.object_id, copy->id().id, add.object, int(index)});
        applied.placed.emplace_back(add.object, int(index));
        objects.insert(add.object);
    }
    for (const auto& [object, first] : copied)
        model.set_assembly_pos_of_copies(model.objects[std::size_t(object)], first.first, first.second);

    for (int o : objects)
        model.objects[std::size_t(o)]->invalidate_bounding_box();
    for (const auto& [object, instance] : applied.placed)
        model.objects[std::size_t(object)]->instances[std::size_t(instance)]->invalidate_convex_hull_2d();
    applied.objects.assign(objects.begin(), objects.end());
    return applied;
}

void LayoutTransaction::set_instance_transform(int64_t object_id, int64_t instance_id, TransformSpec transform)
{
    require_open();
    const uint64_t object   = positive_id(object_id, "object_id");
    const uint64_t instance = positive_id(instance_id, "instance_id");
    if (!transform.has_transform())
        throw std::invalid_argument("Give matrix, or at least one of offset, rotation, scaling_factor and mirror");
    for (const MoveOp& op : ops.moves)
        if (op.object_id == object && op.instance_id == instance)
            throw std::invalid_argument("A transform of " + id_text(object, instance)
                                        + " is already staged in this transaction; conflicting writes are rejected");
    ops.moves.push_back({object, instance, std::move(transform)});
}

void LayoutTransaction::set_instance_printable(int64_t object_id, int64_t instance_id, bool printable)
{
    require_open();
    const uint64_t object   = positive_id(object_id, "object_id");
    const uint64_t instance = positive_id(instance_id, "instance_id");
    for (const PrintableOp& op : ops.printables)
        if (op.object_id == object && op.instance_id == instance)
            throw std::invalid_argument("The printable flag of " + id_text(object, instance)
                                        + " is already staged in this transaction; conflicting writes are rejected");
    ops.printables.push_back({object, instance, printable});
}

void LayoutTransaction::add_instance(int64_t object_id, int64_t source_instance_id, TransformSpec transform,
                                     std::optional<bool> printable)
{
    require_open();
    const uint64_t object = positive_id(object_id, "object_id");
    if (source_instance_id < 0)
        throw std::invalid_argument("source_instance_id must be an instance's id, or 0 for the object's first instance");
    ops.adds.push_back({object, uint64_t(source_instance_id), std::move(transform), printable});
}

namespace {

GUI::Plater& ui_plater()
{
    if (wxTheApp == nullptr)
        throw std::runtime_error("OrcaSlicer application is not initialized");
    GUI::GUI_App& app = GUI::wxGetApp();
    if (app.is_closing())
        throw std::runtime_error("OrcaSlicer is closing");
    GUI::Plater* plater = app.plater();
    if (plater == nullptr)
        throw std::runtime_error("Plater is not available");
    return *plater;
}

// The refusals of an edit while the project is busy or another edit is in progress.
void require_idle(GUI::Plater& plater)
{
    const auto busy = [](const std::string& why) {
        throw std::runtime_error("The plate layout cannot be edited " + why + "; nothing was applied");
    };
    if (plater.only_gcode_mode())
        busy("in the G-code viewer");
    if (plater.is_loading_project())
        busy("while a project loads");
    if (plater.inside_snapshot_capture())
        busy("inside another undoable edit");
    // Refuse only while a slice runs. is_slicing_any() also counts the update every edit schedules and an automatic
    // reslice that is scheduled but not started; both read the project when they start, so an edit before then is as
    // safe as one made with the mouse.
    if (plater.is_background_process_slicing() || plater.background_process().running())
        busy("while a plate slices; try again once the slice finishes");
    if (plater.m_arrange_running.load() || !plater.get_ui_job_worker().is_idle())
        busy("while a background job such as an arrangement runs");
    GUI::GLCanvas3D* canvas = plater.get_view3D_canvas3D();
    if (canvas == nullptr)
        busy("before the 3D view exists");
    if (canvas->get_gizmos_manager().get_current_type() != GUI::GLGizmosManager::Undefined)
        busy("while a gizmo is open; close it first");
}

PlateLocks plate_locks(GUI::PartPlateList& plates)
{
    PlateLocks locks;
    locks.instance_locked = GUI::Ops::on_locked_plate(plates);
    locks.box_locked      = [&plates](const BoundingBoxf3& box) {
        for (int i = 0; i < plates.get_plate_count(); ++i) {
            const GUI::PartPlate* plate = plates.get_plate(i);
            if (plate->is_locked() && plate->intersects(box))
                return true;
        }
        return false;
    };
    return locks;
}

// Brings the plates, the object list and the 3D scene up to date with an applied edit, once. `plates_before` holds the
// plate of each moved instance before the edit.
void refresh_after(GUI::Plater& plater, const LayoutPlan& plan, const LayoutApplied& applied, const std::vector<int>& plates_before)
{
    GUI::PartPlateList& plates = plater.get_partplate_list();
    // As new instances: a spiral-vase plate takes them with its settings instead of asking once per instance.
    for (const auto& [object, instance] : applied.placed)
        plates.notify_instance_update(object, instance, true);
    plates.invalidate_exclusion_volume_previews();
    plates.invalidate_all_imex_ghosts();
    plater.update_slicing_context_to_current_partplate();

    bool plate_changed = !applied.added.empty();
    for (std::size_t m = 0; m < plan.moves.size(); ++m)
        plate_changed = plate_changed || plates.find_instance(plan.moves[m].object, plan.moves[m].instance) != plates_before[m];

    GUI::GLCanvas3D* canvas = plater.get_view3D_canvas3D();
    GUI::ObjectList* list   = GUI::wxGetApp().obj_list();
    if (plate_changed) {
        // The scene first, so that the rebuilt object tree refers to volumes that exist.
        canvas->reload_scene(true);
        // Rebuilds the tree under the plates, then updates the scene and the printable states.
        list->reload_all_plates(false);
    } else {
        // Every instance stays on its plate: the tree keeps its items and the selection.
        list->update_plate_values_for_items();
        for (const LayoutPlan::Printable& printable : plan.printables)
            list->update_printable_state(printable.object, printable.instance);
        plater.update();
        canvas->update_instance_printable_state_for_objects(std::vector<std::size_t>(applied.objects.begin(), applied.objects.end()));
    }
    canvas->requires_check_outside_state();
    plater.mark_plate_toolbar_image_dirty();
    plater.set_plater_dirty(true);

    LifecycleEventContext ctx;
    ctx.code = LifecycleEvtCode::Ok;
    ctx.msg  = "layout";
    fire_lifecycle_event(LifecycleEvent::ObjectTransformed, ctx);
}

} // namespace

LayoutEditResult LayoutTransaction::commit()
{
    require_open();
    // The UI thread works on a copy: the GIL is released while it runs, so another Python thread could stage meanwhile.
    const LayoutOps   staged   = ops;
    const std::string name     = label;
    const uint64_t    expected = expected_revision;
    LayoutEditResult  result;
    PluginHostUi::run_on_ui_thread([&] {
        GUI::Plater& plater = ui_plater();
        if (staged.empty()) {
            result.project_revision = plater.project_revision();
            return;
        }
        require_idle(plater);
        if (plater.project_revision() != expected)
            throw std::runtime_error("The project changed since this layout transaction began (revision "
                                     + std::to_string(expected) + ", now "
                                     + std::to_string(plater.project_revision()) + "); nothing was applied");

        GUI::PartPlateList& plates = plater.get_partplate_list();
        const LayoutPlan    plan   = plan_layout(plater.model(), staged, plate_locks(plates));
        std::vector<int>    plates_before;
        plates_before.reserve(plan.moves.size());
        for (const LayoutPlan::Move& move : plan.moves)
            plates_before.push_back(plates.find_instance(move.object, move.instance));

        // One undo step: the snapshot holds the project before the edit and suppresses those the refresh would take.
        // Taking it advances project_revision().
        const GUI::Plater::TakeSnapshot snapshot(&plater, name);
        const LayoutApplied             applied = apply_layout(plater.model(), plan);
        refresh_after(plater, plan, applied, plates_before);

        result.moved_instances   = applied.moved;
        result.added_instances   = applied.added;
        result.updated_printable = applied.printable;
        result.project_revision  = plater.project_revision();
    });
    committed = true;
    return result;
}

uint64_t live_project_revision()
{
    uint64_t revision = 0;
    PluginHostUi::run_on_ui_thread([&] { revision = ui_plater().project_revision(); });
    return revision;
}

std::vector<PlateInfo> live_plates()
{
    std::vector<PlateInfo> out;
    PluginHostUi::run_on_ui_thread([&] {
        GUI::Plater&        plater = ui_plater();
        GUI::PartPlateList& plates = plater.get_partplate_list();
        if (plater.only_gcode_mode() || plates.get_plate_count() == 0)
            return;
        const DynamicPrintConfig* project = GUI::wxGetApp().preset_bundle != nullptr ?
                                                &GUI::wxGetApp().preset_bundle->project_config :
                                                nullptr;
        const auto* tower_x = project != nullptr ? project->option<ConfigOptionFloats>("wipe_tower_x") : nullptr;
        const auto* tower_y = project != nullptr ? project->option<ConfigOptionFloats>("wipe_tower_y") : nullptr;
        for (int i = 0; i < plates.get_plate_count(); ++i) {
            GUI::PartPlate& plate = *plates.get_plate(i);
            PlateInfo       info;
            info.index          = i;
            info.name           = plate.get_plate_name();
            info.current        = i == plates.get_curr_plate_index();
            info.locked         = plate.is_locked();
            info.origin         = plate.get_origin();
            info.size           = plate.get_size();
            info.bounding_box   = plate.get_bounding_box();
            info.shape          = plate.get_shape();
            info.print_sequence = ConfigOptionEnum<PrintSequence>(plate.get_real_print_seq()).serialize();
            if (tower_x != nullptr && tower_y != nullptr && !tower_x->empty() && !tower_y->empty())
                info.wipe_tower = Vec2d(tower_x->get_at(std::size_t(i)), tower_y->get_at(std::size_t(i)));
            out.push_back(std::move(info));
        }
        const Model& model = plater.model();
        for (std::size_t o = 0; o < model.objects.size(); ++o) {
            const ModelObject& object = *model.objects[o];
            for (std::size_t n = 0; n < object.instances.size(); ++n) {
                const int plate = plates.find_instance(int(o), int(n));
                if (plate >= 0 && std::size_t(plate) < out.size())
                    out[std::size_t(plate)].instances.push_back({int(o), int(n), object.id().id, object.instances[n]->id().id});
            }
        }
    });
    return out;
}

LayoutTransaction begin_layout_edit(const std::string& label, std::optional<uint64_t> expected_revision)
{
    LayoutTransaction transaction;
    transaction.label = boost::algorithm::trim_copy(label);
    if (transaction.label.empty())
        transaction.label = default_label;
    PluginHostUi::run_on_ui_thread([&] {
        GUI::Plater& plater = ui_plater();
        transaction.expected_revision = expected_revision ? *expected_revision : plater.project_revision();
    });
    return transaction;
}

void LayoutTransaction::require_open() const
{
    if (committed)
        throw std::runtime_error("This layout transaction has already been committed; start a new begin_layout_edit()");
}

} // namespace layout

namespace host_bindings {
namespace {

using layout::AddedInstance;
using layout::LayoutEditResult;
using layout::LayoutTransaction;
using layout::TransformSpec;

// A number as Python's float() of a number takes it: an int, a float or a numpy scalar, never a string.
double number_arg(py::handle item, const char* name)
{
    if (py::isinstance<py::str>(item) || py::isinstance<py::bytes>(item))
        throw py::type_error(std::string(name) + " must hold numbers");
    const double value = PyFloat_AsDouble(item.ptr());
    if (value == -1.0 && PyErr_Occurred() != nullptr) {
        PyErr_Clear();
        throw py::type_error(std::string(name) + " must hold numbers");
    }
    return value;
}

// A sequence of `count` items: a list, a tuple or a numpy array; numpy is not needed for the first two.
py::sequence sequence_arg(py::handle value, std::size_t count, const char* name, const char* shape)
{
    if (!py::isinstance<py::sequence>(value) || py::isinstance<py::str>(value) || py::isinstance<py::bytes>(value))
        throw py::type_error(std::string(name) + " must be " + shape);
    py::sequence sequence = py::reinterpret_borrow<py::sequence>(value);
    if (sequence.size() != count)
        throw py::value_error(std::string(name) + " must be " + shape);
    return sequence;
}

std::optional<Vec3d> vec3_arg(const py::object& value, const char* name)
{
    if (value.is_none())
        return std::nullopt;
    const py::sequence items = sequence_arg(value, 3, name, "a sequence of three numbers (x, y, z)");
    return Vec3d(number_arg(items[0], name), number_arg(items[1], name), number_arg(items[2], name));
}

std::optional<std::array<double, 16>> matrix_arg(const py::object& value)
{
    if (value.is_none())
        return std::nullopt;
    constexpr const char* shape = "a 4x4 matrix: four rows of four numbers, as a list, a tuple or a numpy array";
    const py::sequence    rows  = sequence_arg(value, 4, "matrix", shape);
    std::array<double, 16> out{};
    for (std::size_t r = 0; r < 4; ++r) {
        const py::sequence row = sequence_arg(rows[r], 4, "matrix", shape);
        for (std::size_t c = 0; c < 4; ++c)
            out[r * 4 + c] = number_arg(row[c], "matrix");
    }
    return out;
}

TransformSpec transform_args(const py::object& matrix,
                             const py::object& offset,
                             const py::object& rotation,
                             const py::object& scaling_factor,
                             const py::object& mirror,
                             bool              drop_to_bed,
                             bool              required)
{
    return layout::make_transform_spec(matrix_arg(matrix), vec3_arg(offset, "offset"), vec3_arg(rotation, "rotation"),
                               vec3_arg(scaling_factor, "scaling_factor"), vec3_arg(mirror, "mirror"), drop_to_bed,
                               required);
}

py::list id_pairs(const std::vector<std::pair<uint64_t, uint64_t>>& pairs)
{
    py::list out;
    for (const auto& [object, instance] : pairs)
        out.append(py::make_tuple(object, instance));
    return out;
}

} // namespace

void register_layout(py::module_& host)
{
    py::class_<LayoutEditResult>(host, "LayoutEditResult",
                                 "What LayoutTransaction.commit() applied, by ObjectID values, and the project's revision "
                                 "after it.")
        .def_property_readonly(
            "moved_instances", [](const LayoutEditResult& result) { return id_pairs(result.moved_instances); },
            "(object_id, instance_id) of each instance given a new transform, in staging order.")
        .def_property_readonly(
            "added_instances",
            [](const LayoutEditResult& result) {
                py::list out;
                for (const AddedInstance& added : result.added_instances) {
                    py::dict entry;
                    entry["object_id"]      = added.object_id;
                    entry["instance_id"]    = added.instance_id;
                    entry["object_index"]   = added.object_index;
                    entry["instance_index"] = added.instance_index;
                    out.append(std::move(entry));
                }
                return out;
            },
            "A dict for each instance added, in staging order: object_id, instance_id (the new instance's), "
            "object_index and instance_index (its place in the Model).")
        .def_property_readonly(
            "updated_printable", [](const LayoutEditResult& result) { return id_pairs(result.updated_printable); },
            "(object_id, instance_id) of each instance whose printable flag was set, in staging order.")
        .def_readonly("project_revision", &LayoutEditResult::project_revision,
                      "Plater.project_revision() after the commit; for an empty transaction, the revision it found.")
        .def("__repr__", [](const LayoutEditResult& result) {
            return "<LayoutEditResult moved=" + std::to_string(result.moved_instances.size()) + " added="
                   + std::to_string(result.added_instances.size()) + " printable="
                   + std::to_string(result.updated_printable.size()) + ">";
        });

    py::class_<LayoutTransaction>(
        host, "LayoutTransaction",
        "A staged edit of instances on the plates, returned by Plater.begin_layout_edit(). The staging methods only "
        "record the edit, on any thread, and check its values; commit() applies every edit as one undo step with one "
        "refresh, or none of them. Instances are named by ObjectID values (ModelObject.id(), ModelInstance.id()), "
        "which stay valid while other edits move indices around.")
        .def_readonly("label", &LayoutTransaction::label, "The name of the undo step commit() makes.")
        .def_readonly("expected_revision", &LayoutTransaction::expected_revision,
                      "The Plater.project_revision() commit() requires: any other change to the project since makes "
                      "it refuse.")
        .def_readonly("committed", &LayoutTransaction::committed, "True once commit() has succeeded.")
        .def(
            "set_instance_transform",
            [](LayoutTransaction& transaction, int64_t object_id, int64_t instance_id, const py::object& matrix,
               const py::object& offset, const py::object& rotation, const py::object& scaling_factor,
               const py::object& mirror, bool drop_to_bed) {
                transaction.require_open();
                transaction.set_instance_transform(
                    object_id, instance_id, transform_args(matrix, offset, rotation, scaling_factor, mirror, drop_to_bed, true));
            },
            py::arg("object_id"), py::arg("instance_id"), py::kw_only(), py::arg("matrix") = py::none(),
            py::arg("offset") = py::none(), py::arg("rotation") = py::none(), py::arg("scaling_factor") = py::none(),
            py::arg("mirror") = py::none(), py::arg("drop_to_bed") = false,
            "Stage a new transform for an instance. matrix is a whole object-to-world 4x4 affine matrix (a list of "
            "rows, a tuple or a numpy array; numpy is not required), kept as given, skew included. Otherwise offset "
            "(x, y, z) in world mm, rotation (rx, ry, rz) in radians, scaling_factor (sx, sy, sz) and mirror (each 1 or "
            "-1) replace those components and keep the rest. drop_to_bed rests the instance on the bed by its lowest "
            "point afterwards. Raises ValueError for a matrix mixed with components, for none of them, for a value "
            "that is not finite, a matrix that is not affine or not invertible, a scale that is not positive, a mirror "
            "other than 1 or -1, an id that is not positive, or a second transform of the same instance.")
        .def(
            "set_instance_printable",
            [](LayoutTransaction& transaction, int64_t object_id, int64_t instance_id, bool printable) {
                transaction.set_instance_printable(object_id, instance_id, printable);
            },
            py::arg("object_id"), py::arg("instance_id"), py::arg("printable"),
            "Stage the instance's printable flag, as the object list's Printable toggle sets it. Raises ValueError for "
            "an id that is not positive or a second flag for the same instance.")
        .def(
            "add_instance",
            [](LayoutTransaction& transaction, int64_t object_id, int64_t source_instance_id, const py::object& matrix,
               const py::object& offset, const py::object& rotation, const py::object& scaling_factor,
               const py::object& mirror, const std::optional<bool>& printable, bool drop_to_bed) {
                transaction.require_open();
                transaction.add_instance(object_id, source_instance_id,
                                         transform_args(matrix, offset, rotation, scaling_factor, mirror, drop_to_bed, false),
                                         printable);
            },
            py::arg("object_id"), py::kw_only(), py::arg("source_instance_id") = 0, py::arg("matrix") = py::none(),
            py::arg("offset") = py::none(), py::arg("rotation") = py::none(), py::arg("scaling_factor") = py::none(),
            py::arg("mirror") = py::none(), py::arg("printable") = py::none(), py::arg("drop_to_bed") = false,
            "Stage a new instance of the object, a copy of source_instance_id (0: the object's first instance) as it "
            "is before this transaction's edits, with the transform arguments of set_instance_transform() laid over "
            "the copy's and printable, when given, in place of the source's. LayoutEditResult.added_instances names "
            "it. Raises ValueError as set_instance_transform() does, and for an object_id that is not positive or a "
            "negative source_instance_id.")
        .def("commit", &LayoutTransaction::commit,
             "Apply every staged edit to the live project as one undo step, refresh the plates, the object list and the "
             "3D view once, and return a LayoutEditResult. Every check runs before anything changes: RuntimeError when "
             "the project changed since begin_layout_edit() (see expected_revision), while it is busy (a project "
             "loading, a slice, an arrangement or another background job, an open gizmo, the G-code viewer), when an "
             "edit would move an instance on a locked plate or place one into a locked plate, or for a second "
             "commit(); ValueError for an object or instance that no longer exists. An instance that moves onto a "
             "spiral-vase plate takes that plate's settings, as a new object does. Fires "
             "LifecycleEvent.ObjectTransformed with msg \"layout\". An empty transaction changes nothing and makes no "
             "undo step.");
}

} // namespace host_bindings
} // namespace Slic3r
