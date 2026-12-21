#include "CalibrationBuiltins.hpp"

#include "CalibUtils.hpp"
#include "Calibration.hpp"
#include "CalibrationRegistry.hpp"
#include "CalibrationWizard.hpp"
#include "GLCanvas3D.hpp"
#include "GUI_App.hpp"
#include "GUI_Geometry.hpp"
#include "GUI_ObjectList.hpp"
#include "ExtrusionCalibration.hpp"
#include "Gizmos/GLGizmosManager.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "NotificationManager.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "Selection.hpp"
#include "Tab.hpp"
#include "calib_dlg.hpp"
#include "format.hpp"

#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/CommonDefs.hpp"
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/iterator/counting_iterator.hpp>
#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cassert>
#include <clocale>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <libslic3r/Config.hpp>
#include <limits>
#include <math.h>
#include <memory>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <wx/defs.h>
#include <wx/app.h>
#include <wx/dialog.h>
#include <wx/string.h>
#include <wx/weakref.h>

namespace Slic3r { namespace GUI {

struct CalibrationPlaterAccess
{
    static bool select_filament(Plater& plater, int filament_id) { return plater._calib_select_filament(filament_id); }
    static void assign_filament(Plater& plater, int filament_id) { plater._calib_assign_filament(filament_id); }
    static void cut_horizontal(Plater& plater, size_t obj_idx, size_t instance_idx, double z, ModelObjectCutAttributes attributes)
    { plater.cut_horizontal(obj_idx, instance_idx, z, attributes); }
    static void set_active_print_params(Plater& plater, const Calib_Params& params)
    { plater._calib_set_active_print_params(params); }
    static void set_flowrate_calib(Plater& plater, bool enabled) { plater._calib_set_flowrate_state(enabled); }
};

namespace {

template <typename T, typename OptionType>
void set_config_values(DynamicPrintConfig *config, const std::string &key, T value)
{
    auto config_opt = config->option<OptionType>(key);
    if (config_opt) {
        for (size_t i = 0; i < config_opt->values.size(); ++i) {
            config_opt->values[i] = value;
        }
    }
    else {
        BOOST_LOG_TRIVIAL(info) << "set_config_values: the key" << key << "is empty.";
    }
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
    // All variant keys share the variant count; widen a short one rather than index past it.
    if (pa->size() < enable_pa->size())
        pa->resize(enable_pa->size());
    if (adaptive_pa->size() < enable_pa->size())
        adaptive_pa->resize(enable_pa->size());
    for (size_t variant = 0; variant < enable_pa->size(); ++variant) {
        if (enable_pa->get_at(variant))
            continue;
        enable_pa->values[variant]   = true;
        pa->values[variant]          = 0.0;
        adaptive_pa->values[variant] = false;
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
static bool belt_calib_rotation_params(double& angle_rad, Vec3d& axis)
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
static void belt_calib_flip_ringing_tower(Model &model)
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

void prepare_pa_pattern(Plater& plater, const Calib_Params& params)
{
    std::vector<double> speeds{params.speeds};
    std::vector<double> accels{params.accelerations};
    std::vector<size_t> object_idxs{};
    /* Set common parameters */
    auto printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    DynamicPrintConfig& print_config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    double nozzle_diameter = printer_config->option<ConfigOptionFloats>("nozzle_diameter")->get_at(params.extruder_id);
    set_config_values<bool, ConfigOptionBoolsNullable>(filament_config, "filament_retract_when_changing_layer", false);
    set_config_values<bool, ConfigOptionBoolsNullable>(filament_config, "filament_wipe", false);
    set_config_values<bool, ConfigOptionBools>(printer_config, "wipe", false);
    set_config_values<bool, ConfigOptionBools>(printer_config, "retract_when_changing_layer", false);
    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool(false));

    //Orca: find acceleration to use in the test
    auto accel = print_config.get_abs_value_at("outer_wall_acceleration", params.extruder_id); // get the outer wall acceleration
    if (accel == 0) // if outer wall accel isnt defined, fall back to inner wall accel
        accel = print_config.get_abs_value_at("inner_wall_acceleration", params.extruder_id);
    if (accel == 0) // if inner wall accel is not defined fall back to default accel
        accel = print_config.get_abs_value_at("default_acceleration", params.extruder_id);
    // Orca: Set all accelerations except first layer, as the first layer accel doesnt affect the PA test since accel
    // is set to the travel accel before printing the pattern.
    if (accels.empty()) {
        accels.assign({accel});
        const auto msg{_L("INFO:") + "\n" +
                       format_wxstr(_L("No accelerations provided for calibration. Use default acceleration value %1%mm/s²"), long(accel))};
        plater.get_notification_manager()->push_notification(msg.utf8_string());
    } else {
        // set max acceleration in case of batch mode to get correct test pattern size
        accel = *std::max_element(accels.begin(), accels.end());
    }
    set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "outer_wall_acceleration", accel);
    print_config.set_key_value( "print_sequence", new ConfigOptionEnum(PrintSequence::ByLayer));

    //Orca: find jerk value to use in the test
    if(!has_junction_deviation(*printer_config) && print_config.get_abs_value_at("default_jerk", params.extruder_id) > 0){ // we have set a jerk value
        auto jerk = print_config.get_abs_value_at("outer_wall_jerk", params.extruder_id); // get outer wall jerk
        if (jerk == 0) // if outer wall jerk is not defined, get inner wall jerk
            jerk = print_config.get_abs_value_at("inner_wall_jerk", params.extruder_id);
        if (jerk == 0) // if inner wall jerk is not defined, get the default jerk
            jerk = print_config.get_abs_value_at("default_jerk", params.extruder_id);

        //Orca: Set jerk values. Again first layer jerk should not matter as it is reset to the travel jerk before the
        // first PA pattern is printed.
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "default_jerk", jerk);
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "outer_wall_jerk", jerk);
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "inner_wall_jerk", jerk);
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "top_surface_jerk", jerk);
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "infill_jerk", jerk);
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "travel_jerk", jerk);
    }

    if (has_junction_deviation(*printer_config)){
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "default_junction_deviation", 0);
    }

    for (const auto& opt : SuggestedConfigCalibPAPattern().floats_pairs) {
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, opt.first, opt.second[0]);
    }

    for (const auto& opt : SuggestedConfigCalibPAPattern().nozzle_ratio_pairs) {
        print_config.set_key_value(
            opt.first,
            new ConfigOptionFloatOrPercent(nozzle_diameter * opt.second / 100, false)
        );
    }

    for (const auto& opt : SuggestedConfigCalibPAPattern().int_pairs) {
        print_config.set_key_value(
            opt.first,
            new ConfigOptionInt(opt.second)
        );
    }

    print_config.set_key_value(SuggestedConfigCalibPAPattern().brim_pair.first,
        new ConfigOptionEnum<BrimType>(SuggestedConfigCalibPAPattern().brim_pair.second));

    print_config.set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));

    // Orca: Set the outer wall speed to the optimal speed for the test, cap it with max volumetric speed
    if (speeds.empty()) {
        // TODO: per-variant cap
        double speed = Slic3r::CalibPressureAdvance::find_optimal_PA_speed(
            wxGetApp().preset_bundle->full_config(),
            print_config.get_abs_value("line_width", nozzle_diameter),
            print_config.get_abs_value("layer_height"), params.extruder_id, params.filament_id);
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "outer_wall_speed", speed);

        speeds.assign({speed});
        const auto msg{_L("INFO:") + "\n" +
                       format_wxstr(_L("No speeds provided for calibration. Use default optimal speed %1%mm/s"), long(speed))};
        plater.get_notification_manager()->push_notification(msg.utf8_string());
    } else if (speeds.size() == 1) {
        // If we have single value provided, set speed using global configuration.
        // per-object config is not set in this case
        set_config_values<double, ConfigOptionFloatsNullable>(&print_config, "outer_wall_speed", speeds.front());
    }

    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINTER)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_PRINTER)->reload_config();

    const DynamicPrintConfig full_config = wxGetApp().preset_bundle->full_config();
    PresetBundle* preset_bundle = wxGetApp().preset_bundle;
    const bool is_bbl_machine = preset_bundle->is_bbl_vendor();
    auto cur_plate = plater.get_partplate_list().get_plate(0);

    // add "handle" cube
    plater.sidebar().obj_list()->load_generic_subobject("Cube", ModelVolumeType::INVALID, Ops::Prompts::Skip);
    auto *cube = plater.model().objects[0];

    CalibPressureAdvancePattern pa_pattern(
        params,
        full_config,
        is_bbl_machine,
        *cube,
        cur_plate->get_origin()
    );

    /* Having PA pattern configured, we could make a set of polygons resembling N test patterns.
     * We'll arrange this set of polygons, so we would know position of each test pattern and
     * could position test cubes later on
     *
     * We'll take advantage of already existing cube: scale it up to test pattern size to use
     * as a reference for objects arrangement. Polygon is slightly oversized to add spaces between patterns.
     * That arrangement will be used to place 'handle cubes' for each test. */
    auto cube_bb = cube->raw_bounding_box();
    cube->scale((pa_pattern.print_size_x() + 4) / cube_bb.size().x(),
                (pa_pattern.print_size_y() + 4) / cube_bb.size().y(),
                pa_pattern.max_layer_z() / cube_bb.size().z());

    arrangement::ArrangePolygons arranged_items;
    {
        arrangement::ArrangeParams ap;
        Points bedpts = arrangement::get_shrink_bedpts(&full_config, ap);

        for(size_t i = 0; i < speeds.size() * accels.size(); i++) {
            arrangement::ArrangePolygon p;
            cube->instances[0]->get_arrange_polygon(&p);
            p.bed_idx = 0;
            arranged_items.emplace_back(p);
        }

        arrangement::arrange(arranged_items, bedpts, ap);
    }

    /* scale cube back to the size of test pattern 'handle' */
    cube_bb = cube->raw_bounding_box();
    cube->scale(pa_pattern.handle_xy_size() / cube_bb.size().x(),
                pa_pattern.handle_xy_size() / cube_bb.size().y(),
                pa_pattern.max_layer_z() / cube_bb.size().z());

    /* Set speed and acceleration on per-object basis and arrange anchor object on the plates.
     * Test gcode will be genecated during plate slicing */
    for(size_t test_idx = 0; test_idx < arranged_items.size(); test_idx++) {
        const auto &ai = arranged_items[test_idx];
        size_t plate_idx = arranged_items[test_idx].bed_idx;
        auto tspd = speeds[test_idx % speeds.size()];
        auto tacc = accels[test_idx / speeds.size()];

        /* make an own copy of anchor cube for each test */
        auto obj = test_idx == 0 ? cube : plater.model().add_object(*cube);
        auto obj_idx = std::distance(plater.model().objects.begin(), std::find(plater.model().objects.begin(), plater.model().objects.end(), obj));
        obj->name.assign(std::string("pa_pattern_") + std::to_string(int(tspd)) + std::string("_") + std::to_string(int(tacc)));

        auto &obj_config = obj->config;
        if (speeds.size() > 1)
            obj_config.set_key_value("outer_wall_speed", new ConfigOptionFloatsNullable(1, tspd));
        if (accels.size() > 1)
            obj_config.set_key_value("outer_wall_acceleration", new ConfigOptionFloatsNullable(1, tacc));

        auto cur_plate = plater.get_partplate_list().get_plate(plate_idx);
        if (!cur_plate) {
            plate_idx = plater.get_partplate_list().create_plate();
            cur_plate = plater.get_partplate_list().get_plate(plate_idx);
        }

        object_idxs.emplace_back(obj_idx);
        plater.get_partplate_list().add_to_plate(obj_idx, 0, plate_idx);
        const Vec3d obj_offset{unscale<double>(ai.translation(X)),
                               unscale<double>(ai.translation(Y)),
                               0};
        obj->instances[0]->set_offset(cur_plate->get_origin() + obj_offset + pa_pattern.handle_pos_offset());
        obj->ensure_on_bed();

        if (obj_idx == 0)
            plater.sidebar().obj_list()->update_name_for_items();
        else
            plater.sidebar().obj_list()->add_object_to_list(obj_idx);
    }

    plater.model().calib_pa_pattern = std::make_unique<CalibPressureAdvancePattern>(pa_pattern);
    plater.changed_objects(object_idxs);
}

void select_pa_added_objects(Plater& plater);

void prepare_pa_tower(Plater& plater, const Calib_Params& params)
{
    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/pressure_advance/tower_with_seam.drc"))
        return;

    auto& print_config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;

    const double nozzle_diameter = printer_config->option<ConfigOptionFloats>("nozzle_diameter")->get_at(params.extruder_id);

    print_config.set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    filament_config->set_key_value("slow_down_layer_time", new ConfigOptionFloats{ 1.0f });


    auto& obj_cfg = plater.model().objects[0]->config;

    obj_cfg.set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
    auto full_config = wxGetApp().preset_bundle->full_config();
    update_speed_parameter("outer_wall_speed");
    update_speed_parameter("inner_wall_speed");
    obj_cfg.set_key_value("seam_position", new ConfigOptionEnum<SeamPosition>(spRear));
    obj_cfg.set_key_value("wall_loops", new ConfigOptionInt(2));
    obj_cfg.set_key_value("top_shell_layers", new ConfigOptionInt(0));
    obj_cfg.set_key_value("bottom_shell_layers", new ConfigOptionInt(0));
    obj_cfg.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
    obj_cfg.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btEar));
    obj_cfg.set_key_value("brim_object_gap", new ConfigOptionFloat(.0f));
    obj_cfg.set_key_value("brim_ears_max_angle", new ConfigOptionFloat(135.f));
    obj_cfg.set_key_value("brim_width", new ConfigOptionFloat(6.f));
    obj_cfg.set_key_value("seam_slope_type", new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));
    print_config.set_key_value("max_volumetric_extrusion_rate_slope", new ConfigOptionFloat(0));

    plater.changed_objects({ 0 });
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINTER)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_PRINTER)->reload_config();

    auto new_height = std::ceil((params.end - params.start) / params.step) + 1;
    auto obj_bb = plater.model().objects[0]->bounding_box_exact();
    if (new_height < obj_bb.size().z()) {
        CalibrationPlaterAccess::cut_horizontal(plater, 0, 0, new_height, ModelObjectCutAttribute::KeepLower);
    }

    apply_belt_mode(plater);
    select_pa_added_objects(plater);
}

void select_pa_added_objects(Plater& plater)
{
    // update printable state for new volumes on canvas3D
    wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_objects({0});

    Selection& selection = plater.get_view3D_canvas3D()->get_selection();
    selection.clear();
    selection.add_object(0, false);

    // BBS: update object list selection
    plater.sidebar().obj_list()->update_selections();
    selection.notify_instance_update(-1, -1);
    if (plater.get_view3D_canvas3D()->get_gizmos_manager().is_enabled()) {
        // this is required because the selected object changed and the flatten on face an sla support gizmos need to be updated accordingly
        plater.get_view3D_canvas3D()->update_gizmos_on_off_state();
    }
}

void adjust_settings_for_flowrate_calib(ModelObjectPtrs& objects, bool linear, int pass, InfillPattern pattern, int extruder_id)
{
    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto printer_config  = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;

    /// -- scale --
    // model is created for a 0.4 nozzle, scale z with nozzle size.
    const ConfigOptionFloats* nozzle_diameter_config = printer_config->option<ConfigOptionFloats>("nozzle_diameter");
    std::vector<int> extruder_types         = printer_config->option<ConfigOptionEnumsGeneric>("extruder_type")->values;
    std::vector<int> nozzle_volume_types    = wxGetApp().preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values;

    assert(nozzle_diameter_config->values.size() > 0);
    float nozzle_diameter = nozzle_diameter_config->get_at(extruder_id);
    float xyScale = nozzle_diameter / 0.6;
    //scale z to have 10 layers
    // 2 bottom, 5 top, 3 sparse infill
    double first_layer_height = print_config->option<ConfigOptionFloat>("initial_layer_print_height")->value;
    double layer_height = nozzle_diameter / 2.0; // prefer 0.2 layer height for 0.4 nozzle
    first_layer_height = std::max(first_layer_height, layer_height);

    const auto canvas    = wxGetApp().plater()->canvas3D();
    auto&      selection = canvas->get_selection();
    selection.setup_cache();
    TransformationType transformation_type;
    transformation_type.set_relative();
    float zscale = (first_layer_height + 9 * layer_height) / 2;
    // only enlarge
    if (xyScale > 1.2) {
        selection.scale({xyScale, xyScale, zscale}, transformation_type);
    } else {
        selection.scale({1, 1, zscale}, transformation_type);
    }
    canvas->do_scale("");

    auto cur_flowrate = filament_config->option<ConfigOptionFloats>("filament_flow_ratio")->get_at(0); // TODO: per-filament param
    // Cap the speeds for the extrusion the test prints, not the profile's line width and layer height
    const float infill_line_width = nozzle_diameter * 1.2f;
    std::vector<double> internal_solid_speeds = generate_max_speed_parameter_value("internal_solid_infill_speed", infill_line_width, layer_height, linear, pass);
    std::vector<double> top_surface_speeds = generate_max_speed_parameter_value("top_surface_speed", infill_line_width, layer_height, linear, pass);

    // adjust parameters
    for (auto _obj : objects) {
        _obj->ensure_on_bed();
        _obj->config.set_key_value("wall_loops", new ConfigOptionInt(1));
        _obj->config.set_key_value("only_one_wall_top", new ConfigOptionBool(true));
        _obj->config.set_key_value("thick_internal_bridges", new ConfigOptionBool(false));
        _obj->config.set_key_value("enable_extra_bridge_layer", new ConfigOptionEnum<EnableExtraBridgeLayer>(eblDisabled));
        _obj->config.set_key_value("internal_bridge_density", new ConfigOptionPercent(100));
        _obj->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(35));
        _obj->config.set_key_value("min_width_top_surface", new ConfigOptionFloatOrPercent(100,true));
        _obj->config.set_key_value("bottom_shell_layers", new ConfigOptionInt(2));
        _obj->config.set_key_value("top_shell_layers", new ConfigOptionInt(5));
        _obj->config.set_key_value("top_shell_thickness", new ConfigOptionFloat(0));
        _obj->config.set_key_value("bottom_shell_thickness", new ConfigOptionFloat(0));
        _obj->config.set_key_value("detect_thin_wall", new ConfigOptionBool(true));
        _obj->config.set_key_value("filter_out_gap_fill", new ConfigOptionFloat(0));
        _obj->config.set_key_value("sparse_infill_pattern", new ConfigOptionEnum<InfillPattern>(ipRectilinear));
        _obj->config.set_key_value("top_surface_line_width", new ConfigOptionFloatOrPercent(infill_line_width, false));
        _obj->config.set_key_value("internal_solid_infill_line_width", new ConfigOptionFloatOrPercent(infill_line_width, false));
        // ORCA: use the pattern parameter
        _obj->config.set_key_value("top_surface_pattern", new ConfigOptionEnum<InfillPattern>(pattern));
        const auto *top_solid_flow = dynamic_cast<const ConfigOptionFloatsNullable *>(_obj->config.option("top_solid_infill_flow_ratio"));
        _obj->config.set_key_value("top_solid_infill_flow_ratio",
                                   new ConfigOptionFloatsNullable(top_solid_flow ? top_solid_flow->size() : 1, 1.0f));
        _obj->config.set_key_value("infill_direction", new ConfigOptionFloat(45));
        _obj->config.set_key_value("solid_infill_direction", new ConfigOptionFloat(135));
        _obj->config.set_key_value("center_of_surface_pattern", new ConfigOptionEnum<CenterOfSurfacePattern>(CenterOfSurfacePattern::Each_Surface));
        _obj->config.set_key_value("separated_infills", new ConfigOptionBool(false));
        _obj->config.set_key_value("align_infill_direction_to_model", new ConfigOptionBool(true));
        _obj->config.set_key_value("ironing_type", new ConfigOptionEnum<IroningType>(IroningType::NoIroning));
        _obj->config.set_key_value("internal_solid_infill_speed", new ConfigOptionFloatsNullable(internal_solid_speeds));
        _obj->config.set_key_value("top_surface_speed", new ConfigOptionFloatsNullable(top_surface_speeds));
        _obj->config.set_key_value("seam_slope_type", new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));
        _obj->config.set_key_value("gap_fill_target", new ConfigOptionEnum<GapFillTarget>(GapFillTarget::gftNowhere));
        print_config->set_key_value("max_volumetric_extrusion_rate_slope", new ConfigOptionFloat(0));
        // ORCA: the speeds above are linear, and no calibration mode switches volumetric speeds off here.
        print_config->set_key_value("enable_volumetric_speeds", new ConfigOptionBool(false));
        // ORCA: request the calibration's special toolpath order (chords first, center spiral
        // last and inside-out) so opposing directions collide into the tactile lip the test
        // reads. The special order only applies while the fill order is Default, so reset the
        // profile's fill order on the calibration objects; changing the setting on the object
        // afterwards deliberately overrides the special order.
        _obj->config.set_key_value("calib_flowrate_topinfill_special_order", new ConfigOptionBool(true));
        _obj->config.set_key_value("top_surface_fill_order", new ConfigOptionEnum<SurfaceFillOrder>(SurfaceFillOrder::Default));
        _obj->config.set_key_value("top_surface_global_fill", new ConfigOptionBool(false));

        // extract flowrate from name, filename format: flowrate_xxx
        std::string obj_name = _obj->name;
        assert(obj_name.length() > 9);
        obj_name = obj_name.substr(9);
        if (obj_name[0] == 'm')
            obj_name[0] = '-';
        // Orca: force set locale to C to avoid parsing error
        const std::string _loc = std::setlocale(LC_NUMERIC, nullptr);
        std::setlocale(LC_NUMERIC,"C");
        auto              modifier  = 1.0f;
        try {
            modifier = stof(obj_name);
        } catch (...) {
        }
        // restore locale
        std::setlocale(LC_NUMERIC, _loc.c_str());

        if(linear)
            _obj->config.set_key_value("print_flow_ratio", new ConfigOptionFloat((cur_flowrate + modifier)/cur_flowrate));
        else
            _obj->config.set_key_value("print_flow_ratio", new ConfigOptionFloat(1.0f + modifier/100.f));

    }

    print_config->set_key_value("layer_height", new ConfigOptionFloat(layer_height));
    print_config->set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
    print_config->set_key_value("initial_layer_print_height", new ConfigOptionFloat(first_layer_height));
    print_config->set_key_value("reduce_crossing_wall", new ConfigOptionBool(true));
    print_config->set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));

    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINTER)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_PRINTER)->reload_config();
}

// ORCA-Belt: sectioned temperature test. Each temperature gets its own block
// cut out of the temperature tower model, printed in native belt orientation
// (no counter-rotation, no support wedge) and spaced along the belt so the
// blocks' layer ranges are disjoint — they print strictly one after another,
// starting with the start temperature closest to the gantry. The temperature
// is encoded in the object name ("temp_230") and applied per object by the
// Calib_Temp_Tower handler at G-code time, replacing the per-layer-band ramp
// that only makes sense for a monolithic upright tower.
void prepare_temp_belt_sectioned(Plater& plater, const Calib_Params& params, double belt_angle_rad)
{
    constexpr double base_temp_tower_nozzle_diameter = 0.4;
    constexpr double base_temp_tower_block_height = 10.0;
    constexpr int base_temp_tower_temp_step = 5;

    auto printer_config  = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto print_config    = &wxGetApp().preset_bundle->prints.get_edited_preset().config;

    const long start_temp = lround(params.start);
    const long end_temp   = lround(params.end);
    const int  n_blocks   = std::max(1, int((start_temp - end_temp) / base_temp_tower_temp_step) + 1);

    const ConfigOptionFloats* nozzle_diameter_config = printer_config->option<ConfigOptionFloats>("nozzle_diameter");
    size_t nozzle_id = static_cast<size_t>(std::max(params.extruder_id, 0));
    double nozzle_diameter = base_temp_tower_nozzle_diameter;
    if (nozzle_diameter_config && !nozzle_diameter_config->values.empty()) {
        nozzle_id = std::min(nozzle_id, nozzle_diameter_config->values.size() - 1);
        nozzle_diameter = nozzle_diameter_config->values[nozzle_id];
    }
    if (nozzle_diameter <= 0.0)
        nozzle_diameter = base_temp_tower_nozzle_diameter;
    const double nozzle_scale = nozzle_diameter / base_temp_tower_nozzle_diameter;

    std::vector<size_t> obj_idxs;
    for (int i = 0; i < n_blocks; ++i) {
        const long temp = start_temp - long(i) * base_temp_tower_temp_step;
        const size_t count_before = plater.model().objects.size();
        plater.add_model(false, Slic3r::resources_dir() + "/calib/temperature_tower/temperature_tower.drc");
        if (plater.model().objects.size() <= count_before)
            break; // model failed to load — don't index into an empty list
        // The cut replaces the object at the END of the list, so re-acquire
        // the index after every operation.
        size_t obj_idx = plater.model().objects.size() - 1;

        // Isolate this temperature's block (full-tower coordinates, the same
        // 500-down-to-temp indexing the monolithic flow cuts with).
        const double block_bottom = double(lround(double(500 - temp) / base_temp_tower_temp_step)) * base_temp_tower_block_height;
        auto obj_bb = plater.model().objects[obj_idx]->bounding_box_exact();
        if (block_bottom + base_temp_tower_block_height < obj_bb.size().z()) {
            CalibrationPlaterAccess::cut_horizontal(plater, obj_idx, 0, block_bottom + base_temp_tower_block_height - EPSILON, ModelObjectCutAttribute::KeepLower);
            obj_idx = plater.model().objects.size() - 1;
        }
        if (block_bottom > 0) {
            CalibrationPlaterAccess::cut_horizontal(plater, obj_idx, 0, block_bottom + EPSILON, ModelObjectCutAttribute::KeepUpper);
            obj_idx = plater.model().objects.size() - 1;
        }

        ModelObject* obj = plater.model().objects[obj_idx];
        if (std::abs(nozzle_scale - 1.0) > EPSILON)
            obj->scale(nozzle_scale, nozzle_scale, nozzle_scale);
        obj->name = std::string("temp_") + std::to_string(temp);
        obj->config.set_key_value("layer_height", new ConfigOptionFloat(nozzle_diameter / 2));
        obj->config.set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
        obj->config.set_key_value("seam_slope_type", new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));
        obj->config.set_key_value("overhang_reverse", new ConfigOptionBool(false));
        obj->config.set_key_value("precise_z_height", new ConfigOptionBool(false));
        obj->ensure_on_bed();
        obj_idxs.emplace_back(obj_idx);
    }

    // Space the blocks along the belt with strictly increasing layer ranges:
    // each block must start past the previous block's highest slicing plane,
    // which trails its far edge by height / tan(angle). Anchor the row near
    // the gantry so the whole test stays in the plate area.
    const double cot_a  = 1. / std::max(0.1, std::tan(belt_angle_rad));
    double       cursor = 20.;
    for (size_t idx : obj_idxs) {
        ModelObject*        obj  = plater.model().objects[idx];
        ModelInstance*      inst = obj->instances.front();
        const BoundingBoxf3 bb   = obj->instance_bounding_box(0);
        inst->set_offset(Y, inst->get_offset(Y) + (cursor - bb.min.y()));
        obj->invalidate_bounding_box();
        cursor += bb.size().y() + bb.size().z() * cot_a + 5.;
    }

    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    filament_config->set_key_value("nozzle_temperature_initial_layer", new ConfigOptionInts(1, (int)start_temp));
    filament_config->set_key_value("nozzle_temperature", new ConfigOptionInts(1, (int)start_temp));
    print_config->set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    print_config->set_key_value("initial_layer_print_height", new ConfigOptionFloat(nozzle_diameter / 2));
    print_config->set_key_value("skirt_loops", new ConfigOptionInt(0));

    plater.changed_objects(obj_idxs);
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();

    CalibrationPlaterAccess::set_active_print_params(plater, params);
}

} // namespace

BuiltinCalibration::BuiltinCalibration(std::string id, std::initializer_list<CalibMode> modes, bool requires_plater)
    : m_id(std::move(id)), m_modes(modes), m_requires_plater(requires_plater)
{}

std::string_view BuiltinCalibration::provider() const { return kBuiltinCalibrationProvider; }

bool BuiltinCalibration::supports_mode(CalibMode mode) const
{
    return std::find(m_modes.begin(), m_modes.end(), mode) != m_modes.end();
}

Calib_Params BuiltinCalibration::default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden) const
{
    return calib_default_params(mode, printer, bowden);
}

CalibParamsError BuiltinCalibration::check(const Calib_Params& params, const DynamicPrintConfig& printer) const
{
    return check_calib_params(params, printer);
}

bool BuiltinCalibration::open_ui(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry,
                                 wxWeakRef<wxDialog>* cached_dialog) const
{
    if (entry == nullptr || (m_requires_plater && plater == nullptr))
        return false;

    const bool cache_dialog = entry->lifetime == CalibrationSessionLifetime::Cached && cached_dialog != nullptr;
    wxDialog*  dialog       = cache_dialog ? cached_dialog->get() : nullptr;
    if (dialog && (dialog->IsBeingDeleted() || wxGetApp().IsScheduledForDestruction(dialog))) {
        *cached_dialog = nullptr;
        dialog = nullptr;
    }
    if (dialog && dialog->IsModal())
        return false;
    if (dialog == nullptr) {
        dialog = create_dialog(parent, plater, entry);
        if (dialog == nullptr)
            return false;
        if (cache_dialog)
            *cached_dialog = dialog;
    }

    wxWeakRef<wxDialog> alive(dialog);
    dialog->ShowModal();
    if (!cache_dialog)
        if (wxDialog* remaining = alive.get(); remaining && !remaining->IsBeingDeleted() &&
                                               !wxGetApp().IsScheduledForDestruction(remaining))
            remaining->Destroy();
    return true;
}

CalibTempTower::CalibTempTower()
    : BuiltinCalibration("orca.calibration.temperature", {CalibMode::Calib_Temp_Tower}, false)
{}
wxDialog* CalibTempTower::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new Temp_Calibration_Dlg(parent, wxID_ANY, plater, entry);
}

CalibMaxVolSpeed::CalibMaxVolSpeed()
    : BuiltinCalibration("orca.calibration.max_volumetric", {CalibMode::Calib_Vol_speed_Tower}, false)
{}
wxDialog* CalibMaxVolSpeed::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new MaxVolumetricSpeed_Test_Dlg(parent, wxID_ANY, plater, entry);
}

CalibPressureAdvance::CalibPressureAdvance()
    : BuiltinCalibration("orca.calibration.pressure_advance",
                         {CalibMode::Calib_PA_Tower, CalibMode::Calib_PA_Line, CalibMode::Calib_PA_Pattern}, false)
{}
wxDialog* CalibPressureAdvance::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new PA_Calibration_Dlg(parent, wxID_ANY, plater, entry);
}

CalibFlowRate::CalibFlowRate()
    : BuiltinCalibration("orca.calibration.flow_ratio", {CalibMode::Calib_Flow_Rate}, true)
{}
wxDialog* CalibFlowRate::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new FlowRateCalibrationDialog(parent, wxID_ANY, plater, entry);
}

CalibRetraction::CalibRetraction()
    : BuiltinCalibration("orca.calibration.retraction", {CalibMode::Calib_Retraction_tower}, false)
{}
wxDialog* CalibRetraction::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new Retraction_Test_Dlg(parent, wxID_ANY, plater, entry);
}

CalibCornering::CalibCornering()
    : BuiltinCalibration("orca.calibration.cornering", {CalibMode::Calib_Cornering}, false)
{}
wxDialog* CalibCornering::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new Cornering_Test_Dlg(parent, wxID_ANY, plater, entry);
}

CalibInputShapingFreq::CalibInputShapingFreq()
    : BuiltinCalibration("orca.calibration.input_shaping.frequency", {CalibMode::Calib_Input_shaping_freq}, false)
{}
wxDialog* CalibInputShapingFreq::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new Input_Shaping_Freq_Test_Dlg(parent, wxID_ANY, plater, entry);
}

CalibInputShapingDamp::CalibInputShapingDamp()
    : BuiltinCalibration("orca.calibration.input_shaping.damping", {CalibMode::Calib_Input_shaping_damp}, false)
{}
wxDialog* CalibInputShapingDamp::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new Input_Shaping_Damp_Test_Dlg(parent, wxID_ANY, plater, entry);
}

CalibVFA::CalibVFA()
    : BuiltinCalibration("orca.calibration.vfa", {CalibMode::Calib_VFA_Tower}, false)
{}
wxDialog* CalibVFA::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new VFA_Test_Dlg(parent, wxID_ANY, plater, entry);
}

std::string_view PressureAdvancePrinterCalibration::id() const
{
    return "orca.calibration.printer.pressure_advance";
}

std::string_view PressureAdvancePrinterCalibration::provider() const
{
    return kBuiltinCalibrationProvider;
}

CalibrationWizard* PressureAdvancePrinterCalibration::create_page(wxWindow* parent) const
{
    return new PressureAdvanceWizard(parent);
}

std::string_view FlowRatePrinterCalibration::id() const
{
    return "orca.calibration.printer.flow_rate";
}

std::string_view FlowRatePrinterCalibration::provider() const
{
    return kBuiltinCalibrationProvider;
}

CalibrationWizard* FlowRatePrinterCalibration::create_page(wxWindow* parent) const
{
    return new FlowRateWizard(parent);
}

std::string_view HardwareDeviceCalibration::id() const
{
    return "orca.calibration.device.hardware";
}

std::string_view HardwareDeviceCalibration::provider() const
{
    return kBuiltinCalibrationProvider;
}

wxDialog* HardwareDeviceCalibration::create_dialog(wxWindow* parent) const
{
    (void) parent;
    return new CalibrationDialog();
}

void HardwareDeviceCalibration::update_dialog(wxDialog& dialog, MachineObject* machine) const
{
    auto* calibration = dynamic_cast<CalibrationDialog*>(&dialog);
    if (calibration == nullptr)
        return;
    calibration->update_machine_obj(machine);
    calibration->update_cali(machine);
}

bool HardwareDeviceCalibration::show_dialog(wxDialog& dialog, MachineObject* machine, const AmsCalibrationContext* ams) const
{
    (void) machine;
    (void) ams;
    auto* calibration = dynamic_cast<CalibrationDialog*>(&dialog);
    if (calibration == nullptr)
        return false;
    calibration->ShowModal();
    return true;
}

std::string_view ExtrusionDeviceCalibration::id() const
{
    return "orca.calibration.device.extrusion";
}

std::string_view ExtrusionDeviceCalibration::provider() const
{
    return kBuiltinCalibrationProvider;
}

wxDialog* ExtrusionDeviceCalibration::create_dialog(wxWindow* parent) const
{
    return new ExtrusionCalibration(parent, wxID_ANY);
}

void ExtrusionDeviceCalibration::update_dialog(wxDialog& dialog, MachineObject* machine) const
{
    auto* calibration = dynamic_cast<ExtrusionCalibration*>(&dialog);
    if (calibration == nullptr)
        return;
    calibration->update_machine_obj(machine);
    calibration->update();
}

bool ExtrusionDeviceCalibration::show_dialog(wxDialog& dialog, MachineObject* machine, const AmsCalibrationContext* ams) const
{
    auto* calibration = dynamic_cast<ExtrusionCalibration*>(&dialog);
    if (calibration == nullptr || machine == nullptr || ams == nullptr)
        return false;
    calibration->obj      = machine;
    calibration->ams_id   = ams->ams_id;
    calibration->tray_id  = ams->tray_id;
    if (ams->ams_filament_id.has_value())
        calibration->ams_filament_id = *ams->ams_filament_id;
    try {
        calibration->SetPosition(ams->screen_position);
        calibration->Popup();
    } catch (...) {
        return false;
    }
    return true;
}

CalibrationRegistry make_builtin_calibration_registry()
{
    CalibrationRegistry registry;

    const auto add = [&registry](CalibrationEntry entry) {
        // Built-ins are hand-maintained: a duplicate id is a programming error, and the registry's
        // refusal keeps the first registration visible instead of replacing it.
        const bool added = registry.add(std::move(entry));
        assert(added && "duplicate calibration registry entry");
        (void) added;
    };

    const auto add_wizard = [&add](std::shared_ptr<BuiltinCalibration> calibration, const char* menu_label, const char* tooltip,
                                   const char* menubar_tooltip, const char* submenu, CalibrationSessionLifetime lifetime) {
        // The entry owns its metadata; the built-in labels are static, but the registry does not rely
        // on that.
        const auto own = [](const char* text) { return text != nullptr ? std::string(text) : std::string(); };

        CalibrationEntry entry;
        entry.id              = std::string(calibration->id());
        entry.provider        = kBuiltinCalibrationProvider;
        entry.menu_label      = own(menu_label);
        entry.tooltip         = own(tooltip);
        entry.menubar_tooltip = own(menubar_tooltip);
        entry.submenu         = own(submenu);
        entry.lifetime        = lifetime;
        entry.calibration     = std::move(calibration);
        add(std::move(entry));
    };

    // Menu order, shared by the top bar and the native menu bar. The two UIs are populated from this
    // list, so a reorder here reorders both.
    add_wizard(std::make_shared<CalibTempTower>(), L("Temperature"), L("Temperature Calibration"), L("Temperature"), nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibMaxVolSpeed>(), L("Max flowrate"), L("Max flowrate"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibPressureAdvance>(), L("Pressure advance"), L("Pressure advance"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibFlowRate>(), L("Flow ratio"), L("Flow Rate Calibration"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibRetraction>(), L("Retraction"), L("Retraction"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibCornering>(), L("Cornering"), L("Cornering calibration"), nullptr, nullptr,
               CalibrationSessionLifetime::Fresh);
    add_wizard(std::make_shared<CalibInputShapingFreq>(), L("Input Shaping Frequency"), L("Input Shaping Frequency"), nullptr,
               L("Input Shaping"), CalibrationSessionLifetime::Fresh);
    add_wizard(std::make_shared<CalibInputShapingDamp>(), L("Input Shaping Damping/zeta factor"),
               L("Input Shaping Damping/zeta factor"), nullptr, L("Input Shaping"), CalibrationSessionLifetime::Fresh);
    add_wizard(std::make_shared<CalibVFA>(), L("VFA"), L("VFA"), nullptr, nullptr, CalibrationSessionLifetime::Cached);

    // Printer-connected wizard pages hosted by CalibrationPanel, in the panel's original page order.
    // They are not menu items; panel construction is their launch path.
    const auto add_printer = [&add](std::shared_ptr<const PrinterCalibration> printer_calibration, const char* panel_label) {
        CalibrationEntry entry;
        entry.id                  = std::string(printer_calibration->id());
        entry.provider            = kBuiltinCalibrationProvider;
        entry.panel_label         = panel_label != nullptr ? panel_label : "";
        entry.printer_calibration = std::move(printer_calibration);
        add(std::move(entry));
    };
    add_printer(std::make_shared<PressureAdvancePrinterCalibration>(), L("Flow Dynamics"));
    add_printer(std::make_shared<FlowRatePrinterCalibration>(), L("Flow ratio"));

    // Printer-connected modal dialogs cached by StatusPanel, after the hosted pages.
    const auto add_device = [&add](std::shared_ptr<DeviceCalibration> device_calibration) {
        CalibrationEntry entry;
        entry.id                 = std::string(device_calibration->id());
        entry.provider           = kBuiltinCalibrationProvider;
        entry.lifetime           = CalibrationSessionLifetime::Cached;
        entry.device_calibration = std::move(device_calibration);
        add(std::move(entry));
    };
    add_device(std::make_shared<HardwareDeviceCalibration>());
    add_device(std::make_shared<ExtrusionDeviceCalibration>());

    return registry;
}

CalibrationPrepareOutcome CalibPressureAdvance::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    // ORCA-Belt: PA Line / PA Pattern have the belt plumbing in place
    // (belt kinematics in world-coordinates mode draws them on the belt surface)
    // but are not validated yet — keep them gated to the PA Tower for now.
    {
        double angle_rad = 0.;
        Vec3d  axis      = Vec3d::UnitX();
        if (belt_calib_rotation_params(angle_rad, axis) && params.mode != CalibMode::Calib_PA_Tower) {
            if (prompts == Ops::Prompts::Ask) {
                MessageDialog msg_dlg(nullptr, _L("PA Line and PA Pattern tests are not enabled yet on belt printers.\nPlease use the PA Tower method instead."),
                                      wxEmptyString, wxICON_WARNING | wxOK);
                msg_dlg.ShowModal();
            } else {
                BOOST_LOG_TRIVIAL(warning) << "PA Line and PA Pattern are not enabled on belt printers; refusing the test";
            }
            return CalibrationPrepareOutcome::Failed;
        }
    }
    const auto calib_pa_name = _L("Pressure Advance Test");
    if (plater.new_project(prompts, /*silent=*/false, calib_pa_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!CalibrationPlaterAccess::select_filament(plater, params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    print_config->set_key_value("overhang_reverse", new ConfigOptionBool(false));
    print_config->set_key_value("precise_z_height", new ConfigOptionBool(false));
    print_config->set_key_value("wipe_inward", new ConfigOptionBool(false));
    print_config->set_key_value("retract_after_outer_wall", new ConfigOptionBool(false));
    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    switch (params.mode) {
        case CalibMode::Calib_PA_Line:
            plater.add_model(false, Slic3r::resources_dir() + "/calib/pressure_advance/pressure_advance_test.drc");
            break;
        case CalibMode::Calib_PA_Pattern:
            prepare_pa_pattern(plater, params);
            break;
        case CalibMode::Calib_PA_Tower:
            prepare_pa_tower(plater, params);
            break;
        default: break;
    }
    CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
    CalibrationPlaterAccess::set_active_print_params(plater, params);
    return CalibrationPrepareOutcome::Prepared;
}


CalibrationPrepareOutcome CalibFlowRate::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const bool          is_linear   = params.is_linear;
    const int           pass        = params.pass;
    const InfillPattern pattern     = params.pattern;
    const int           filament_id = params.filament_id;
    const int           extruder_id = params.extruder_id;
    if (pass != 1 && pass != 2)
        return CalibrationPrepareOutcome::Failed;
    wxString calib_name;
    if (is_linear) {
        calib_name = pass == 2 ? _L("Orca YOLO Flow Calibration - Perfectionist version") : _L("Orca YOLO Flow Calibration");
    } else
        calib_name = wxString::Format(_L("Flowrate Test - Pass%d"), pass);

    if (plater.new_project(prompts, /*silent=*/false, calib_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;

    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!CalibrationPlaterAccess::select_filament(plater, filament_id))
        return CalibrationPrepareOutcome::Failed;

    if (is_linear) {
        if (pass == 1)
            plater.add_model(false,
                      (boost::filesystem::path(Slic3r::resources_dir()) / "calib" / "filament_flow" / "Orca-LinearFlow.3mf").string());
        else
            plater.add_model(false,
                      (boost::filesystem::path(Slic3r::resources_dir()) / "calib" / "filament_flow" / "Orca-LinearFlow_fine.3mf").string());
    } else {
        if (pass == 1)
            plater.add_model(false,
                      (boost::filesystem::path(Slic3r::resources_dir()) / "calib" / "filament_flow" / "flowrate-test-pass1.3mf").string());
        else
            plater.add_model(false,
                      (boost::filesystem::path(Slic3r::resources_dir()) / "calib" / "filament_flow" / "flowrate-test-pass2.3mf").string());
    }

    // ORCA: pass the pattern
    adjust_settings_for_flowrate_calib(plater.model().objects, is_linear, pass, pattern, extruder_id);
    wxGetApp().get_tab(Preset::TYPE_PRINTER)->reload_config();
    auto printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});

    CalibrationPlaterAccess::assign_filament(plater, filament_id);
    apply_belt_mode(plater);

    // Refresh object after scaling
    const std::vector<size_t> object_idx(boost::counting_iterator<size_t>(0), boost::counting_iterator<size_t>(plater.model().objects.size()));
    plater.changed_objects(object_idx);
    CalibrationPlaterAccess::set_flowrate_calib(plater, true);
    return CalibrationPrepareOutcome::Prepared;
}


CalibrationPrepareOutcome CalibTempTower::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    constexpr double base_temp_tower_nozzle_diameter = 0.4;
    constexpr double base_temp_tower_block_height = 10.0;
    constexpr int base_temp_tower_temp_step = 5;

    // A belt provini tower exists only for the ranges it was embossed for, and another
    // range's model would print numbers that do not match its temperatures.  Refuse
    // before the current project is replaced.
    if (params.mode == CalibMode::Calib_Temp_Tower && params.test_model >= 1) {
        const auto &printer_config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
        if (printer_config.has("belt_printer") && printer_config.opt_bool("belt_printer") &&
            ! boost::filesystem::exists(belt_temp_tower_asset(params))) {
            if (prompts == Ops::Prompts::Ask) {
                MessageDialog dlg(static_cast<wxWindow *>(wxGetApp().mainframe),
                                  format_wxstr(_L("No belt temperature tower is available for the range %1% to %2%℃. "
                                                  "Use a range the tower models cover, for example 230 to 190."),
                                               (int) lround(params.start), (int) lround(params.end)),
                                  _L("Temperature tower"), wxICON_ERROR | wxOK);
                dlg.ShowModal();
            } else {
                BOOST_LOG_TRIVIAL(warning) << "No belt temperature tower is available for the requested range; refusing the test";
            }
            return CalibrationPrepareOutcome::Failed;
        }
    }

    const auto calib_temp_name = _L("Nozzle temperature test");
    if (plater.new_project(prompts, /*silent=*/false, calib_temp_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!CalibrationPlaterAccess::select_filament(plater, params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_Temp_Tower)
        return CalibrationPrepareOutcome::Failed;

    // Belt printers build along the conveyor, not vertically — a tall tower cannot
    // be sliced. Instead lay a row of DISCRETE provini (one per temperature) along
    // the belt and change temperature in discrete steps via custom per-layer G-code
    // (M104), injected in the empty gap just before each provino so the nozzle is
    // settled by the time that provino prints. We deliberately do NOT call
    // set_calib_params here: its per-layer interpolation (interpolate_value_across_
    // layers) would overwrite these discrete M104 events.
    {
        auto belt_printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
        if (belt_printer_config->has("belt_printer") && belt_printer_config->opt_bool("belt_printer")) {
            // Belt temperature-tower model selector (Calib_Params::test_model):
            //   0 = "Standard"  -> Joe's counter-rotated sectioned tower.
            //   1 = "Overhang"  -> engraved inverted-L provini that stress overhang
            //                      print-quality at each discrete temperature (below).
            if (params.test_model < 1) {
                double belt_angle_rad = 0.; Vec3d belt_axis = Vec3d::UnitX();
                belt_calib_rotation_params(belt_angle_rad, belt_axis);
                prepare_temp_belt_sectioned(plater, params, std::abs(belt_angle_rad));
                CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
                return CalibrationPrepareOutcome::Prepared;
            }
            constexpr int    TEMP_STEP = 5;        // matches Temp_Calibration_Dlg
            // Shared geometry contract with the offline asset generator
            // (resources/calib/temperature_tower/gen_belt_temp_tower.py): provini are
            // replicated along the belt (designed Y) at this pitch. The slicing plane
            // is oblique (belt_slice_rotation_angle), so the per-zone advance in the
            // layer print_z space the custom-gcode matcher uses is PITCH*cos(theta).
            constexpr double PITCH_Y = 74.718;     // designed-Y pitch == gen PITCH
            const double angle = belt_printer_config->has("belt_slice_rotation_angle")
                ? belt_printer_config->opt_float("belt_slice_rotation_angle") : 45.0;
            const double zone_topz = PITCH_Y * std::cos(angle * M_PI / 180.0);
            // The custom-gcode matcher attaches each event to a real sliced layer. The
            // empty inter-provino gap has NO layers, so an event placed there is silently
            // dropped. Fire it 70 layers ABOVE provino i's start instead — inside the
            // provino body, past the gap and the overlap with provino i-1's tail, so the
            // temperature change attaches and applies cleanly. (layer print_z steps by the
            // process layer height.)
            auto belt_print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
            const double layer_h = belt_print_config->has("layer_height")
                ? belt_print_config->opt_float("layer_height") : 0.2;
            const double into_provino = 70.0 * layer_h;

            const int t_start = (int) lround(params.start);
            const int t_end   = (int) lround(params.end);
            std::vector<int> temps;
            const int tstep = (t_start >= t_end) ? -TEMP_STEP : TEMP_STEP;
            for (int t = t_start; (tstep < 0) ? (t >= t_end) : (t <= t_end); t += tstep)
                temps.push_back(t);
            if (temps.empty()) temps.push_back(t_start);

            const std::string asset = belt_temp_tower_asset(params);
            if (!boost::filesystem::exists(asset))   // refused above, before new_project()
                return CalibrationPrepareOutcome::Failed;
            if (!plater.add_model(false, asset) || plater.model().objects.empty())
                return CalibrationPrepareOutcome::Failed;

            // Place keel-first asset at the belt entry (designed Y = 0) so Z_gcode
            // starts at 0, centered laterally on the bed, resting on the conveyor.
            ModelObject* obj = plater.model().objects[0];
            obj->ensure_on_bed();
            BoundingBoxf3 obb = obj->bounding_box_exact();
            auto bed_shape = belt_printer_config->option<ConfigOptionPoints>("printable_area")->values;
            BoundingBoxf bed_ext = get_extents(bed_shape);
            obj->translate_instances(Vec3d(bed_ext.center().x() - obb.center().x(), -obb.min.y(), 0.0));

            auto belt_filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
            belt_filament_config->set_key_value("nozzle_temperature_initial_layer", new ConfigOptionInts(1, temps.front()));
            belt_filament_config->set_key_value("nozzle_temperature", new ConfigOptionInts(1, temps.front()));
            obj->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btNoBrim));
            obj->config.set_key_value("seam_slope_type", new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));
            obj->config.set_key_value("overhang_reverse", new ConfigOptionBool(false));
            belt_printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});

            const int plate_idx = plater.get_partplate_list().get_curr_plate_index();
            plater.model().curr_plate_index = plate_idx;
            CustomGCode::Info &cg_info = plater.model().plates_custom_gcodes[plate_idx];
            cg_info.mode = CustomGCode::Mode::SingleExtruder;
            cg_info.gcodes.clear();
            for (size_t i = 1; i < temps.size(); ++i) {
                const double pz = double(i) * zone_topz + into_provino;   // 70 layers into provino i
                cg_info.gcodes.push_back(CustomGCode::Item{
                    pz, CustomGCode::Custom, 1, "",
                    "M104 S" + std::to_string(temps[i]) + " ; belt temp zone " + std::to_string(temps[i]) });
            }

            CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
            plater.changed_objects({ 0 });
            wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
            wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();
            return CalibrationPrepareOutcome::Prepared;
        }
    }

    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/temperature_tower/temperature_tower.drc"))
        return CalibrationPrepareOutcome::Failed;
    auto printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto start_temp = lround(params.start);
    const ConfigOptionFloats* nozzle_diameter_config = printer_config->option<ConfigOptionFloats>("nozzle_diameter");
    size_t nozzle_id = static_cast<size_t>(std::max(params.extruder_id, 0));
    double nozzle_diameter = base_temp_tower_nozzle_diameter;
    if (nozzle_diameter_config && !nozzle_diameter_config->values.empty()) {
        nozzle_id = std::min(nozzle_id, nozzle_diameter_config->values.size() - 1);
        nozzle_diameter = nozzle_diameter_config->values[nozzle_id];
    }
    if (nozzle_diameter <= 0.0)
        nozzle_diameter = base_temp_tower_nozzle_diameter;

    const double nozzle_scale = nozzle_diameter / base_temp_tower_nozzle_diameter;
    const double block_height = base_temp_tower_block_height;

    // cut upper
    auto obj_bb = plater.model().objects[0]->bounding_box_exact();
    auto block_count = lround((500 - params.end) / base_temp_tower_temp_step + 1);
    if (block_count > 0) {
        // subtract EPSILON offset to avoid cutting at the exact location where the flat surface is
        auto new_height = block_count * block_height - EPSILON;
        if (new_height < obj_bb.size().z()) {
            CalibrationPlaterAccess::cut_horizontal(plater, 0, 0, new_height, ModelObjectCutAttribute::KeepLower);
        }
    }

    // cut bottom
    obj_bb = plater.model().objects[0]->bounding_box_exact();
    block_count = lround((500 - params.start) / base_temp_tower_temp_step);
    if (block_count > 0) {
        auto new_height = block_count * block_height + EPSILON;
        if (new_height < obj_bb.size().z()) {
            CalibrationPlaterAccess::cut_horizontal(plater, 0, 0, new_height, ModelObjectCutAttribute::KeepUpper);
        }
    }

    if (params.nozzle_based_resize && std::abs(nozzle_scale - 1.0) > EPSILON)
        plater.model().objects[0]->scale(nozzle_scale, nozzle_scale, nozzle_scale);

    plater.model().objects[0]->ensure_on_bed();

    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    set_config_values<int, ConfigOptionInts>(filament_config, "nozzle_temperature_initial_layer", (int) start_temp);
    set_config_values<int, ConfigOptionInts>(filament_config, "nozzle_temperature", (int) start_temp);
    // When resizing is disabled the 0.4 mm / 0.2 mm reference model is printed as-is (preset layer height kept).
    if (params.nozzle_based_resize)
        plater.model().objects[0]->config.set_key_value("layer_height", new ConfigOptionFloat(nozzle_diameter/2));
    plater.model().objects[0]->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btOuterOnly));
    plater.model().objects[0]->config.set_key_value("brim_width", new ConfigOptionFloat(5.0));
    plater.model().objects[0]->config.set_key_value("brim_object_gap", new ConfigOptionFloat(0.0));
    plater.model().objects[0]->config.set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
    plater.model().objects[0]->config.set_key_value("seam_slope_type", new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));
    plater.model().objects[0]->config.set_key_value("overhang_reverse", new ConfigOptionBool(false));
    plater.model().objects[0]->config.set_key_value("precise_z_height", new ConfigOptionBool(false));

    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    print_config->set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    if (params.nozzle_based_resize)
        print_config->set_key_value("initial_layer_print_height", new ConfigOptionFloat(nozzle_diameter/2));


    plater.changed_objects({ 0 });
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();

    CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
    CalibrationPlaterAccess::set_active_print_params(plater, params);
    return CalibrationPrepareOutcome::Prepared;
}


CalibrationPrepareOutcome CalibMaxVolSpeed::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const auto calib_vol_speed_name = _L("Max volumetric speed test");
    if (plater.new_project(prompts, /*silent=*/false, calib_vol_speed_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!CalibrationPlaterAccess::select_filament(plater, params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_Vol_speed_Tower)
        return CalibrationPrepareOutcome::Failed;
    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/volumetric_speed/SpeedTestStructure.drc"))
        return CalibrationPrepareOutcome::Failed;

    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto obj = plater.model().objects[0];
    auto& obj_cfg = obj->config;

    auto bed_shape = printer_config->option<ConfigOptionPoints>("printable_area")->values;
    BoundingBoxf bed_ext = get_extents(bed_shape);
    auto scale_obj = (bed_ext.size().x() - 10) / obj->bounding_box_exact().size().x();
    if (scale_obj < 1.0)
        obj->scale(scale_obj, 1, 1);

    const ConfigOptionFloats* nozzle_diameter_config = printer_config->option<ConfigOptionFloats>("nozzle_diameter");
    assert(nozzle_diameter_config->values.size() > 0);
    double nozzle_diameter = nozzle_diameter_config->get_at(params.extruder_id);
    double line_width = nozzle_diameter * 1.75;
    double layer_height = nozzle_diameter * 0.8;

    auto max_lh = printer_config->option<ConfigOptionFloats>("max_layer_height");
    for (size_t i = 0; i < max_lh->values.size(); ++i) {
        if (max_lh->values[i] < layer_height)
            max_lh->values[i] = layer_height;
    }

    const double filament_max_volumetric_speed = filament_config->option<ConfigOptionFloats>("filament_max_volumetric_speed")->get_at(0);
    set_config_values<double, ConfigOptionFloats>(filament_config, "filament_max_volumetric_speed", std::max(filament_max_volumetric_speed, 200.0));
    filament_config->set_key_value("slow_down_layer_time", new ConfigOptionFloats{0.0});
    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    obj_cfg.set_key_value("enable_overhang_speed", new ConfigOptionBoolsNullable(1, false));
    obj_cfg.set_key_value("wall_loops", new ConfigOptionInt(1));
    obj_cfg.set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
    obj_cfg.set_key_value("top_shell_layers", new ConfigOptionInt(0));
    obj_cfg.set_key_value("bottom_shell_layers", new ConfigOptionInt(0));
    obj_cfg.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
    obj_cfg.set_key_value("outer_wall_line_width", new ConfigOptionFloatOrPercent(line_width, false));
    obj_cfg.set_key_value("layer_height", new ConfigOptionFloat(layer_height));
    obj_cfg.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btOuterAndInner));
    obj_cfg.set_key_value("brim_width", new ConfigOptionFloat(5.0));
    obj_cfg.set_key_value("brim_object_gap", new ConfigOptionFloat(0.0));
    obj_cfg.set_key_value("precise_z_height", new ConfigOptionBool(false));
    print_config->set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    print_config->set_key_value("spiral_mode", new ConfigOptionBool(true));
    print_config->set_key_value("spiral_starting_flow_ratio", new ConfigOptionFloat(1));
    print_config->set_key_value("max_volumetric_extrusion_rate_slope", new ConfigOptionFloat(0));
    print_config->set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));

    plater.changed_objects({ 0 });
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINTER)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();
    wxGetApp().get_tab(Preset::TYPE_PRINTER)->reload_config();

    //  cut upper
    auto obj_bb = obj->bounding_box_exact();
    auto height = (params.end - params.start + 1) / params.step;
    if (height < obj_bb.size().z()) {
        CalibrationPlaterAccess::cut_horizontal(plater, 0, 0, height, ModelObjectCutAttribute::KeepLower);
    }

    CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
    apply_belt_mode(plater);

    auto new_params  = params;
    auto mm3_per_mm  = Flow(line_width, layer_height, nozzle_diameter).mm3_per_mm() * filament_config->option<ConfigOptionFloatsNullable>("filament_flow_ratio")->get_at(0);
    new_params.end   = params.end / mm3_per_mm;
    new_params.start = params.start / mm3_per_mm;
    new_params.step  = params.step / mm3_per_mm;

    CalibrationPlaterAccess::set_active_print_params(plater, new_params);
    return CalibrationPrepareOutcome::Prepared;
}


CalibrationPrepareOutcome CalibRetraction::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const auto calib_retraction_name = _L("Retraction");
    if (plater.new_project(prompts, /*silent=*/false, calib_retraction_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!CalibrationPlaterAccess::select_filament(plater, params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_Retraction_tower)
        return CalibrationPrepareOutcome::Failed;

    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/retraction/retraction_tower.drc"))
        return CalibrationPrepareOutcome::Failed;

    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto printer_config = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto obj = plater.model().objects[0];

    print_config->set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    print_config->set_key_value("wipe_inward", new ConfigOptionBool(false));
    print_config->set_key_value("retract_after_outer_wall", new ConfigOptionBool(false));

    float nozzle_diameter = printer_config->option<ConfigOptionFloats>("nozzle_diameter")->get_at(params.extruder_id);
    float layer_height;
    if (nozzle_diameter <= 0.1f) {
        layer_height = 0.05f;
    } else if (nozzle_diameter <= 0.2f) {
        layer_height = 0.1f;
    } else {
        layer_height = 0.2f;
    }

    auto max_lh = printer_config->option<ConfigOptionFloats>("max_layer_height");
    for (size_t i = 0; i < max_lh->values.size(); ++i) {
        if (max_lh->values[i] < layer_height) max_lh->values[i] = layer_height;
    }

    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    printer_config->set_key_value("use_firmware_retraction", new ConfigOptionBool(false));
    obj->config.set_key_value("wall_loops", new ConfigOptionInt(2));
    obj->config.set_key_value("top_shell_layers", new ConfigOptionInt(0));
    obj->config.set_key_value("bottom_shell_layers", new ConfigOptionInt(3));
    obj->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
    print_config->set_key_value("initial_layer_print_height", new ConfigOptionFloat(layer_height));
    obj->config.set_key_value("layer_height", new ConfigOptionFloat(layer_height));
    obj->config.set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
    obj->config.set_key_value("seam_position", new ConfigOptionEnum<SeamPosition>(spAligned));
    obj->config.set_key_value("wall_sequence", new ConfigOptionEnum<WallSequence>(WallSequence::InnerOuter));
    obj->config.set_key_value("overhang_reverse", new ConfigOptionBool(false));
    obj->config.set_key_value("precise_z_height", new ConfigOptionBool(false));
    obj->config.set_key_value("seam_slope_type", new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));


    plater.changed_objects({ 0 });

    //  cut upper
    auto obj_bb = obj->bounding_box_exact();
    auto height = 1.0 + 0.4 + ((params.end - params.start)) / params.step - EPSILON;
    if (height < obj_bb.size().z()) {
        CalibrationPlaterAccess::cut_horizontal(plater, 0, 0, height, ModelObjectCutAttribute::KeepLower);
    }

    CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
    apply_belt_mode(plater);
    CalibrationPlaterAccess::set_active_print_params(plater, params);
    return CalibrationPrepareOutcome::Prepared;
}


CalibrationPrepareOutcome CalibVFA::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const auto calib_vfa_name = _L("VFA test");
    if (plater.new_project(prompts, /*silent=*/false, calib_vfa_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!CalibrationPlaterAccess::select_filament(plater, params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_VFA_Tower)
        return CalibrationPrepareOutcome::Failed;

    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/vfa/vfa.drc"))
        return CalibrationPrepareOutcome::Failed;
    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto printer_config  = &wxGetApp().preset_bundle->printers.get_edited_preset().config;

    const ConfigOptionFloats* nozzle_diameter_config = printer_config->option<ConfigOptionFloats>("nozzle_diameter");
    size_t nozzle_id = static_cast<size_t>(std::max(params.extruder_id, 0));
    double nozzle_diameter = vfa_base_nozzle_diameter;
    if (nozzle_diameter_config && !nozzle_diameter_config->values.empty()) {
        nozzle_id = std::min(nozzle_id, nozzle_diameter_config->values.size() - 1);
        nozzle_diameter = nozzle_diameter_config->values[nozzle_id];
    }
    if (nozzle_diameter <= 0.0)
        nozzle_diameter = vfa_base_nozzle_diameter;

    // Resolved layer height: use the (possibly auto-adjusted) value from the dialog, else default to nozzle/2.
    double layer_height = params.vfa_layer_height > 0.0 ? params.vfa_layer_height : nozzle_diameter / 2.0;

    // cut upper (on the unscaled model, using the base block height); the scaling below keeps the physical
    // block height (vfa_layers_per_block * layer_height) in sync with the speed stepping in GCode::process_layer.
    // Subtract EPSILON (as the temperature tower does) so the cut lands just below the flat block surface instead
    // of exactly on it, which would otherwise add a degenerate extra layer.
    auto obj_bb = plater.model().objects[0]->bounding_box_exact();
    auto height = vfa_base_block_height * ((params.end - params.start) / params.step + 1) - EPSILON;
    if (height < obj_bb.size().z()) {
        CalibrationPlaterAccess::cut_horizontal(plater, 0, 0, height, ModelObjectCutAttribute::KeepLower);
    }

    // When resizing is enabled, XY scales with the nozzle (footprint / line width) and Z scales so each base
    // block becomes vfa_layers_per_block layers of the resolved layer height. When disabled the 0.4 mm / 0.2 mm
    // reference model is printed as-is (preset layer height kept).
    if (params.nozzle_based_resize) {
        const double xy_scale = nozzle_diameter / vfa_base_nozzle_diameter;
        const double z_scale  = (vfa_layers_per_block * layer_height) / vfa_base_block_height;
        if (std::abs(xy_scale - 1.0) > EPSILON || std::abs(z_scale - 1.0) > EPSILON)
            plater.model().objects[0]->scale(xy_scale, xy_scale, z_scale);
    }

    plater.model().objects[0]->ensure_on_bed();

    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    filament_config->set_key_value("slow_down_layer_time", new ConfigOptionFloats { 0.0 });
    set_config_values<bool, ConfigOptionBoolsNullable>(print_config, "enable_overhang_speed", false);
    print_config->set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    print_config->set_key_value("wall_loops", new ConfigOptionInt(1));
    print_config->set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
    print_config->set_key_value("top_shell_layers", new ConfigOptionInt(0));
    print_config->set_key_value("bottom_shell_layers", new ConfigOptionInt(1));
    print_config->set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
    print_config->set_key_value("detect_thin_wall", new ConfigOptionBool(false));
    print_config->set_key_value("spiral_mode", new ConfigOptionBool(true));
    print_config->set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    print_config->set_key_value("precise_z_height", new ConfigOptionBool(false));
    if (params.nozzle_based_resize) {
        print_config->set_key_value("initial_layer_print_height", new ConfigOptionFloat(layer_height));
        plater.model().objects[0]->config.set_key_value("layer_height", new ConfigOptionFloat(layer_height));
    }
    plater.model().objects[0]->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btOuterOnly));
    plater.model().objects[0]->config.set_key_value("brim_width", new ConfigOptionFloat(3.0));
    plater.model().objects[0]->config.set_key_value("brim_object_gap", new ConfigOptionFloat(0.0));

    plater.changed_objects({ 0 });
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_ui_from_settings();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_ui_from_settings();

    CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
    apply_belt_mode(plater);
    // Pass the resolved layer height on (only meaningful when resized). GCode's VFA stepping is layer-based, so
    // it does not require it, but keep it consistent with the geometry.
    Calib_Params calib_params = params;
    calib_params.vfa_layer_height = params.nozzle_based_resize ? layer_height : 0.0;
    CalibrationPlaterAccess::set_active_print_params(plater, calib_params);
    return CalibrationPrepareOutcome::Prepared;
}


CalibrationPrepareOutcome CalibInputShapingFreq::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const auto calib_input_shaping_name = _L("Input shaping Frequency test");
    if (plater.new_project(prompts, /*silent=*/false, calib_input_shaping_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!CalibrationPlaterAccess::select_filament(plater, params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_Input_shaping_freq)
        return CalibrationPrepareOutcome::Failed;

    if (!plater.add_model(false, Slic3r::resources_dir() + (params.test_model < 1 ? "/calib/input_shaping/ringing_tower.drc" : "/calib/input_shaping/fast_tower_test.drc")))
        return CalibrationPrepareOutcome::Failed;
    if (params.test_model < 1)
        belt_calib_flip_ringing_tower(plater.model());
    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto printer_config  = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    const auto gcode_flavor_option = printer_config->option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");

    if (has_junction_deviation(*printer_config)) {
        printer_config->set_key_value("machine_max_junction_deviation", new ConfigOptionFloats {(std::max(printer_config->option<ConfigOptionFloats>("machine_max_junction_deviation")->values.front(), 0.25))});
        set_config_values<double, ConfigOptionFloatsNullable>(print_config, "default_junction_deviation", 0);
    } else {
        const double jerk_value = (gcode_flavor_option && gcode_flavor_option->value == GCodeFlavor::gcfKlipper) ? 5.0 : 10.0;
        printer_config->set_key_value("machine_max_jerk_x", new ConfigOptionFloats{std::max(printer_config->option<ConfigOptionFloats>("machine_max_jerk_x")->values.front(), jerk_value)});
        printer_config->set_key_value("machine_max_jerk_y", new ConfigOptionFloats{std::max(printer_config->option<ConfigOptionFloats>("machine_max_jerk_y")->values.front(), jerk_value)});
        set_config_values<double, ConfigOptionFloatsNullable>(print_config, "default_jerk", 0);
    }

    zero_pressure_advance_where_disabled(filament_config);

    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    printer_config->set_key_value("input_shaping_emit", new ConfigOptionBool{false});
    filament_config->set_key_value("slow_down_layer_time", new ConfigOptionFloats { 0.0 });
    filament_config->set_key_value("slow_down_min_speed", new ConfigOptionFloats { 0.0 });
    filament_config->set_key_value("slow_down_for_layer_cooling", new ConfigOptionBools{false});
    print_config->set_key_value("layer_height", new ConfigOptionFloat(0.2));
    set_config_values<bool, ConfigOptionBools>(print_config, "enable_overhang_speed", false);
    // A 100% factor sends Klipper MINIMUM_CRUISE_RATIO=0 with every acceleration change, for the whole test.
    print_config->set_key_value("accel_to_decel_enable", new ConfigOptionBool(true));
    print_config->set_key_value("accel_to_decel_factor", new ConfigOptionPercent(100));
    print_config->set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    print_config->set_key_value("wall_loops", new ConfigOptionInt(1));
    print_config->set_key_value("top_shell_layers", new ConfigOptionInt(0));
    print_config->set_key_value("bottom_shell_layers", new ConfigOptionInt(1));
    print_config->set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
    print_config->set_key_value("detect_thin_wall", new ConfigOptionBool(false));
    print_config->set_key_value("spiral_mode", new ConfigOptionBool(true));
    print_config->set_key_value("spiral_mode_smooth", new ConfigOptionBool(false));
    print_config->set_key_value("bottom_surface_pattern", new ConfigOptionEnum<InfillPattern>(ipRectilinear));
    const double machine_max_speed = std::min(printer_config->option<ConfigOptionFloats>("machine_max_speed_x")->get_at(0), printer_config->option<ConfigOptionFloats>("machine_max_speed_y")->get_at(0));
    const double machine_max_acceleration = printer_config->option<ConfigOptionFloats>("machine_max_acceleration_extruding")->get_at(0);
    set_config_values<double, ConfigOptionFloatsNullable>(print_config, "outer_wall_speed", machine_max_speed);
    set_config_values<double, ConfigOptionFloatsNullable>(print_config, "default_acceleration", machine_max_acceleration);
    set_config_values<double, ConfigOptionFloatsNullable>(print_config, "outer_wall_acceleration", machine_max_acceleration);
    print_config->set_key_value("precise_z_height", new ConfigOptionBool(false));
    plater.model().objects[0]->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btOuterOnly));
    plater.model().objects[0]->config.set_key_value("brim_width", new ConfigOptionFloat(3.0));
    plater.model().objects[0]->config.set_key_value("brim_object_gap", new ConfigOptionFloat(0.0));

    plater.changed_objects({ 0 });
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_ui_from_settings();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_ui_from_settings();

    CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
    apply_belt_mode(plater);
    CalibrationPlaterAccess::set_active_print_params(plater, params);
    return CalibrationPrepareOutcome::Prepared;
}


CalibrationPrepareOutcome CalibInputShapingDamp::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const auto calib_input_shaping_name = _L("Input shaping Damping test");
    if (plater.new_project(prompts, /*silent=*/false, calib_input_shaping_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!CalibrationPlaterAccess::select_filament(plater, params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_Input_shaping_damp)
        return CalibrationPrepareOutcome::Failed;

    if (!plater.add_model(false, Slic3r::resources_dir() + (params.test_model < 1 ? "/calib/input_shaping/ringing_tower.drc" : "/calib/input_shaping/fast_tower_test.drc")))
        return CalibrationPrepareOutcome::Failed;
    if (params.test_model < 1)
        belt_calib_flip_ringing_tower(plater.model());
    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto printer_config  = &wxGetApp().preset_bundle->printers.get_edited_preset().config;
    const auto gcode_flavor_option = printer_config->option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");

    if (has_junction_deviation(*printer_config)) {
        printer_config->set_key_value("machine_max_junction_deviation", new ConfigOptionFloats {(std::max(printer_config->option<ConfigOptionFloats>("machine_max_junction_deviation")->values.front(), 0.25))});
        set_config_values<double, ConfigOptionFloatsNullable>(print_config, "default_junction_deviation", 0);
    } else {
        const double jerk_value = (gcode_flavor_option && gcode_flavor_option->value == GCodeFlavor::gcfKlipper) ? 5.0 : 10.0;
        printer_config->set_key_value("machine_max_jerk_x", new ConfigOptionFloats{std::max(printer_config->option<ConfigOptionFloats>("machine_max_jerk_x")->values.front(), jerk_value)});
        printer_config->set_key_value("machine_max_jerk_y", new ConfigOptionFloats{std::max(printer_config->option<ConfigOptionFloats>("machine_max_jerk_y")->values.front(), jerk_value)});
        set_config_values<double, ConfigOptionFloatsNullable>(print_config, "default_jerk", 0);
    }

    zero_pressure_advance_where_disabled(filament_config);

    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    printer_config->set_key_value("input_shaping_emit", new ConfigOptionBool{false});
    filament_config->set_key_value("slow_down_layer_time", new ConfigOptionFloats { 0.0 });
    filament_config->set_key_value("slow_down_min_speed", new ConfigOptionFloats { 0.0 });
    filament_config->set_key_value("slow_down_for_layer_cooling", new ConfigOptionBools{false});
    set_config_values<bool, ConfigOptionBools>(print_config, "enable_overhang_speed", false);
    // A 100% factor sends Klipper MINIMUM_CRUISE_RATIO=0 with every acceleration change, for the whole test.
    print_config->set_key_value("accel_to_decel_enable", new ConfigOptionBool(true));
    print_config->set_key_value("accel_to_decel_factor", new ConfigOptionPercent(100));
    print_config->set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    print_config->set_key_value("wall_loops", new ConfigOptionInt(1));
    print_config->set_key_value("top_shell_layers", new ConfigOptionInt(0));
    print_config->set_key_value("bottom_shell_layers", new ConfigOptionInt(1));
    print_config->set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
    print_config->set_key_value("detect_thin_wall", new ConfigOptionBool(false));
    print_config->set_key_value("spiral_mode", new ConfigOptionBool(true));
    print_config->set_key_value("spiral_mode_smooth", new ConfigOptionBool(false));
    print_config->set_key_value("bottom_surface_pattern", new ConfigOptionEnum<InfillPattern>(ipRectilinear));
    const double machine_max_speed = std::min(printer_config->option<ConfigOptionFloats>("machine_max_speed_x")->get_at(0), printer_config->option<ConfigOptionFloats>("machine_max_speed_y")->get_at(0));
    const double machine_max_acceleration = printer_config->option<ConfigOptionFloats>("machine_max_acceleration_extruding")->get_at(0);
    set_config_values<double, ConfigOptionFloatsNullable>(print_config, "outer_wall_speed", machine_max_speed);
    set_config_values<double, ConfigOptionFloatsNullable>(print_config, "default_acceleration", machine_max_acceleration);
    set_config_values<double, ConfigOptionFloatsNullable>(print_config, "outer_wall_acceleration", machine_max_acceleration);
    print_config->set_key_value("precise_z_height", new ConfigOptionBool(false));
    plater.model().objects[0]->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btOuterOnly));
    plater.model().objects[0]->config.set_key_value("brim_width", new ConfigOptionFloat(3.0));
    plater.model().objects[0]->config.set_key_value("brim_object_gap", new ConfigOptionFloat(0.0));

    plater.changed_objects({ 0 });
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_ui_from_settings();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_ui_from_settings();

    CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
    apply_belt_mode(plater);
    CalibrationPlaterAccess::set_active_print_params(plater, params);
    return CalibrationPrepareOutcome::Prepared;
}


CalibrationPrepareOutcome CalibCornering::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const auto Calib_Cornering = _L("Cornering test");
    if (plater.new_project(prompts, /*silent=*/false, Calib_Cornering) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!CalibrationPlaterAccess::select_filament(plater, params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_Cornering)
        return CalibrationPrepareOutcome::Failed;

    const std::string cornering_model_path = params.test_model == 0
        ? "/calib/input_shaping/ringing_tower.drc"
        : (params.test_model == 1 ? "/calib/input_shaping/fast_tower_test.drc" : "/calib/cornering/SCV-V2.drc");
    if (!plater.add_model(false, Slic3r::resources_dir() + cornering_model_path))
        return CalibrationPrepareOutcome::Failed;
    if (params.test_model == 0)
        belt_calib_flip_ringing_tower(plater.model());
    auto print_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto filament_config = &wxGetApp().preset_bundle->filaments.get_edited_preset().config;
    auto printer_config  = &wxGetApp().preset_bundle->printers.get_edited_preset().config;

    if (has_junction_deviation(*printer_config)) {
        printer_config->set_key_value("machine_max_junction_deviation", new ConfigOptionFloats{params.end});
        set_config_values<double, ConfigOptionFloatsNullable>(print_config, "default_junction_deviation", 0);
    } else {
        printer_config->set_key_value("machine_max_jerk_x", new ConfigOptionFloats{params.end});
        printer_config->set_key_value("machine_max_jerk_y", new ConfigOptionFloats{params.end});
        set_config_values<double, ConfigOptionFloatsNullable>(print_config, "default_jerk", 0);
    }

    zero_pressure_advance_where_disabled(filament_config);

    printer_config->set_key_value("resonance_avoidance", new ConfigOptionBool{false});
    printer_config->set_key_value("input_shaping_emit", new ConfigOptionBool{true});
    printer_config->set_key_value("input_shaping_type", new ConfigOptionEnum<InputShaperType>(InputShaperType::Disable));
    filament_config->set_key_value("slow_down_layer_time", new ConfigOptionFloats { 0.0 });
    filament_config->set_key_value("slow_down_min_speed", new ConfigOptionFloats { 0.0 });
    filament_config->set_key_value("slow_down_for_layer_cooling", new ConfigOptionBools{false});
    const double filament_max_volumetric_speed = filament_config->option<ConfigOptionFloats>("filament_max_volumetric_speed")->get_at(0);
    filament_config->set_key_value("filament_max_volumetric_speed", new ConfigOptionFloats{std::max(filament_max_volumetric_speed, 200.0)});
    set_config_values<bool, ConfigOptionBools>(print_config, "enable_overhang_speed", false);
    print_config->set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    print_config->set_key_value("wall_loops", new ConfigOptionInt(1));
    print_config->set_key_value("top_shell_layers", new ConfigOptionInt(0));
    print_config->set_key_value("bottom_shell_layers", new ConfigOptionInt(1));
    print_config->set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
    print_config->set_key_value("detect_thin_wall", new ConfigOptionBool(false));
    print_config->set_key_value("spiral_mode", new ConfigOptionBool(true));
    print_config->set_key_value("spiral_mode_smooth", new ConfigOptionBool(false));
    print_config->set_key_value("bottom_surface_pattern", new ConfigOptionEnum<InfillPattern>(ipRectilinear));
    const double machine_max_speed = std::min(printer_config->option<ConfigOptionFloats>("machine_max_speed_x")->get_at(0), printer_config->option<ConfigOptionFloats>("machine_max_speed_y")->get_at(0));
    const double machine_max_acceleration = printer_config->option<ConfigOptionFloats>("machine_max_acceleration_extruding")->get_at(0);
    set_config_values<double, ConfigOptionFloatsNullable>(print_config, "outer_wall_speed", machine_max_speed);
    set_config_values<double, ConfigOptionFloatsNullable>(print_config, "default_acceleration", machine_max_acceleration);
    set_config_values<double, ConfigOptionFloatsNullable>(print_config, "outer_wall_acceleration", machine_max_acceleration);
    print_config->set_key_value("precise_z_height", new ConfigOptionBool(false));
    plater.model().objects[0]->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btOuterOnly));
    plater.model().objects[0]->config.set_key_value("brim_width", new ConfigOptionFloat(3.0));
    plater.model().objects[0]->config.set_key_value("brim_object_gap", new ConfigOptionFloat(0.0));

    plater.changed_objects({ 0 });
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::TYPE_PRINT)->update_ui_from_settings();
    wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_ui_from_settings();

    CalibrationPlaterAccess::assign_filament(plater, params.filament_id);
    apply_belt_mode(plater);
    CalibrationPlaterAccess::set_active_print_params(plater, params);
    return CalibrationPrepareOutcome::Prepared;
}

}} // namespace Slic3r::GUI
