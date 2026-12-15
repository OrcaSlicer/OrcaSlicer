#include "CalibrationBuiltinsHelpers.hpp"

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Operations/Outcome.hpp"
#include "Plater.hpp"
#include "Tab.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/FilamentNozzleValues.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <math.h>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

Ops::Refusal calibration_wrong_mode_refusal()
{
    return {Ops::RefusalKind::Precondition, "wrong_mode",
            L("The requested calibration does not prepare this test mode.")};
}

Ops::Refusal calibration_cancelled_refusal()
{
    return {Ops::RefusalKind::Failed, "cancelled", L("Calibration preparation was cancelled.")};
}

Ops::Refusal calibration_filament_refusal()
{
    return {Ops::RefusalKind::Failed, "filament_not_selected",
            L("The calibration filament could not be selected.")};
}

Ops::Refusal calibration_model_not_loaded_refusal()
{
    return {Ops::RefusalKind::Failed, "model_not_loaded",
            L("The calibration test model could not be loaded.")};
}

Ops::Refusal calibration_belt_temperature_tower_refusal(const Calib_Params& params)
{
    return {Ops::RefusalKind::Precondition, "no_belt_model",
            L("No belt temperature tower is available for the range %1% to %2%℃. "
              "Use a range the tower models cover, for example 230 to 190."),
            {std::to_string((int) lround(params.start)), std::to_string((int) lround(params.end))}};
}

Ops::Refusal calibration_belt_pa_method_refusal()
{
    return {Ops::RefusalKind::Precondition, "belt_method",
            L("PA Line and PA Pattern tests are not enabled yet on belt printers.\n"
              "Please use the PA Tower method instead.")};
}

// Orca: a calibration print sets pressure advance explicitly to 0 on each extruder variant that
// has it disabled, so the value stored in the printer does not skew the result. Variants with
// pressure advance enabled keep their own value.
void zero_pressure_advance_where_disabled(DynamicPrintConfig *filament_config)
{
    auto enable_pa   = filament_config->option<ConfigOptionBools>("enable_pressure_advance");
    auto pa          = filament_config->option<ConfigOptionFloats>("pressure_advance");
    auto adaptive_pa = filament_config->option<ConfigOptionBools>("adaptive_pressure_advance");
    if (!enable_pa || !pa || !adaptive_pa || pa->empty() || adaptive_pa->empty())
        return;
    // All variant keys share the variant count; widen a short one rather than index past it. Pressure advance and
    // adaptive pressure advance hold a value per variant and nozzle diameter.
    const size_t nozzles = nozzle_variant_count(*filament_config);
    if (pa->size() < enable_pa->size() * nozzles)
        pa->resize(enable_pa->size() * nozzles);
    if (adaptive_pa->size() < enable_pa->size() * nozzles)
        adaptive_pa->resize(enable_pa->size() * nozzles);
    for (size_t variant = 0; variant < enable_pa->size(); ++variant) {
        if (enable_pa->get_at(variant))
            continue;
        enable_pa->values[variant]   = true;
        std::fill(pa->values.begin() + variant * nozzles, pa->values.begin() + (variant + 1) * nozzles, 0.0);
        std::fill(adaptive_pa->values.begin() + variant * nozzles, adaptive_pa->values.begin() + (variant + 1) * nozzles, false);
    }
}

// ORCA-Belt: belt-printer handling for the desktop calibration tests.
//
// Belt slicing applies a global pre-slice rotation R(angle, axis) to every
// mesh (see BeltTransform.hpp) so the slicing planes match the tilted gantry.
// Calibration models are designed for upright slicing: their per-height test
// bands and XY-plane quality features assume slicer Z is the model's own Z
// axis. Counter-rotating each calibration object by the inverse rotation in
// world space cancels the global rotation, so in slicing space the object
// stands upright exactly as on a flat-bed printer and every test keeps its
// designed meaning. Physically the object then leans over the belt with its
// bottom face overhanging, so per-object supports fill the wedge between the
// bottom face and the belt. The wedge prints entirely below the object's base
// plane and leaves the test geometry untouched. Manual tree support is used
// so the deliberate bridge/overhang features of the test models stay
// unsupported; the wedge under the floating bottom face is built by the
// belt-floor extension in TreeSupport::generate(), which stacks the floating
// first-layer footprint down to the belt surface.
bool belt_calib_rotation_params(double& angle_rad, Vec3d& axis)
{
    const auto& printer_config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    const auto* belt_opt = printer_config.option<ConfigOptionBool>("belt_printer");
    if (belt_opt == nullptr || !belt_opt->value)
        return false;
    const auto* axis_opt  = printer_config.option<ConfigOptionEnum<BeltRotationAxis>>("belt_slice_rotation");
    const auto* angle_opt = printer_config.option<ConfigOptionFloat>("belt_slice_rotation_angle");
    if (axis_opt == nullptr || angle_opt == nullptr)
        return false;
    switch (axis_opt->value) {
    case BeltRotationAxis::X: axis = Vec3d::UnitX(); break;
    case BeltRotationAxis::Y: axis = Vec3d::UnitY(); break;
    // Z rotation is an in-plane spin and None means no tilt; objects already
    // slice upright in those cases and need no special handling.
    default: return false;
    }
    angle_rad = -Geometry::deg2rad(angle_opt->value);
    return std::abs(angle_rad) > EPSILON;
}

// ORCA-Belt: flip the ringing tower 180° about Z before the belt
// counter-rotation — its sloped face then leans over the belt and the
// support wedge gets much smaller.
void belt_calib_flip_ringing_tower(Model &model)
{
    double angle_rad = 0.;
    Vec3d  axis      = Vec3d::UnitX();
    if (belt_calib_rotation_params(angle_rad, axis) && !model.objects.empty())
        model.objects.front()->rotate(M_PI, Vec3d::UnitZ());
}

void apply_belt_mode(Plater& plater)
{
    double angle_rad = 0.;
    Vec3d  axis      = Vec3d::UnitX();
    if (!belt_calib_rotation_params(angle_rad, axis))
        return;

    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    // Spiral vase stays enabled where the tests request it: the support wedge
    // lies strictly below the object, support layers never spiralize
    // (spiral_vase_enable requires an object layer), and the spiral/support
    // exclusivity check only applies to globally enabled supports — the wedge
    // uses per-object supports.
    // A skirt would be drawn in the first slicing plane, which lies mostly
    // above the belt surface.
    print_config->set_key_value("skirt_loops", new ConfigOptionInt(0));

    const Matrix3d cancel_rotation = Eigen::AngleAxisd(angle_rad, axis).toRotationMatrix();
    std::vector<size_t> obj_idxs;
    for (size_t i = 0; i < plater.model().objects.size(); ++i) {
        ModelObject* obj = plater.model().objects[i];
        if (obj->instances.size() != 1)
            continue;
        obj_idxs.emplace_back(i);

        // Manual tree support: only the floating bottom face gets a support
        // wedge (via the belt-floor extension in TreeSupport::generate()),
        // leaving the test features untouched. The style is pinned to hybrid
        // because the default style resolves to organic, which bypasses the
        // non-organic generator that hosts the belt-floor extension.
        obj->config.set_key_value("enable_support", new ConfigOptionBool(true));
        obj->config.set_key_value("support_type", new ConfigOptionEnum<SupportType>(stTree));
        obj->config.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(smsTreeHybrid));
        obj->config.set_key_value("support_on_build_plate_only", new ConfigOptionBool(false));
        // With the default base pattern, tree support base areas print as
        // hollow outlines (no infill) — the wedge needs a real pattern.
        obj->config.set_key_value("support_base_pattern", new ConfigOptionEnum<SupportMaterialPattern>(smpRectilinear));

        // Counter-rotate exactly the way the rotate gizmo would: rotation on
        // the instance, then a plain drop to the bed. This leaves the object
        // in the same state shape as any manually rotated object, which the
        // belt pipeline is known to handle.
        ModelInstance* inst = obj->instances.front();
        inst->rotate(cancel_rotation);
        obj->invalidate_bounding_box();
        obj->ensure_on_bed();
    }

    // Each object's support wedge extends upstream of it by roughly its own
    // depth (at 45°), so the tight flat-bed layouts of the multi-part tests
    // leave wedges intersecting the neighbouring parts. Keep the grid rows of
    // the test layouts together and open up the space between rows just
    // enough for the wedge shadow.
    if (obj_idxs.size() > 1) {
        std::vector<ModelObject*> sorted_objs;
        sorted_objs.reserve(obj_idxs.size());
        for (size_t i : obj_idxs)
            sorted_objs.emplace_back(plater.model().objects[i]);
        std::sort(sorted_objs.begin(), sorted_objs.end(), [](const ModelObject* a, const ModelObject* b) {
            return a->instances.front()->get_offset(Y) < b->instances.front()->get_offset(Y);
        });
        std::vector<std::vector<ModelObject*>> rows;
        double row_y = std::numeric_limits<double>::quiet_NaN();
        for (ModelObject* o : sorted_objs) {
            const double oy = o->instances.front()->get_offset(Y);
            if (rows.empty() || oy - row_y > 1.)
                rows.emplace_back();
            rows.back().emplace_back(o);
            row_y = oy;
        }
        const double wedge_factor = std::abs(std::tan(angle_rad));
        double       cursor       = std::numeric_limits<double>::quiet_NaN();
        for (std::vector<ModelObject*>& row : rows) {
            double rmin = std::numeric_limits<double>::max();
            double rmax = std::numeric_limits<double>::lowest();
            for (ModelObject* o : row) {
                const BoundingBoxf3 bb = o->instance_bounding_box(0);
                rmin = std::min(rmin, bb.min.y());
                rmax = std::max(rmax, bb.max.y());
            }
            if (std::isnan(cursor))
                cursor = rmin; // the first row anchors the layout
            const double shift = cursor - rmin;
            for (ModelObject* o : row) {
                ModelInstance* inst = o->instances.front();
                inst->set_offset(Y, inst->get_offset(Y) + shift);
                o->invalidate_bounding_box();
            }
            cursor += (rmax - rmin) * (1. + wedge_factor) + 5.;
        }
    }

    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->reload_config();
    plater.changed_objects(obj_idxs);
}

}} // namespace Slic3r::GUI
