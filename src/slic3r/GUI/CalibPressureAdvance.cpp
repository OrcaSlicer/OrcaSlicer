#include "CalibrationBuiltins.hpp"
#include "CalibrationBuiltinsHelpers.hpp"
#include "CalibrationInterface.hpp"
#include "Operations/Outcome.hpp"
#include "CalibUtils.hpp"
#include "GLCanvas3D.hpp"
#include "GUI_App.hpp"
#include "GUI_ObjectList.hpp"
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

#include "libslic3r/Config.hpp"
#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/CommonDefs.hpp"
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"

#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <wx/defs.h>
#include <wx/string.h>
#include <wx/dialog.h>

namespace Slic3r { namespace GUI {

namespace {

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

void prepare_pa_tower(Plater& plater, const Calib_Params& params, Ops::Prompts prompts)
{
    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/pressure_advance/tower_with_seam.drc", prompts))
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
        plater.cut_horizontal(0, 0, new_height, ModelObjectCutAttribute::KeepLower);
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

} // namespace

CalibPressureAdvanceTest::CalibPressureAdvanceTest()
    : BuiltinCalibration("orca.calibration.pressure_advance",
                         {CalibMode::Calib_PA_Tower, CalibMode::Calib_PA_Line, CalibMode::Calib_PA_Pattern}, false)
{}
wxDialog* CalibPressureAdvanceTest::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new PA_Calibration_Dlg(parent, wxID_ANY, plater, entry);
}

CalibrationPrepareOutcome CalibPressureAdvanceTest::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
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
    if (!plater._calib_select_filament(params.filament_id))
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
            plater.add_model(false, Slic3r::resources_dir() + "/calib/pressure_advance/pressure_advance_test.drc", prompts);
            break;
        case CalibMode::Calib_PA_Pattern:
            prepare_pa_pattern(plater, params);
            break;
        case CalibMode::Calib_PA_Tower:
            prepare_pa_tower(plater, params, prompts);
            break;
        default: break;
    }
    plater._calib_assign_filament(params.filament_id);
    plater._calib_set_active_print_params(params);
    return CalibrationPrepareOutcome::Prepared;
}

}} // namespace Slic3r::GUI
