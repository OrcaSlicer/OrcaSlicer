#include "CalibrationBuiltins.hpp"
#include "CalibrationBuiltinsHelpers.hpp"
#include "CalibrationInterface.hpp"
#include "Operations/Outcome.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "Plater.hpp"
#include "Tab.hpp"
#include "calib_dlg.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <math.h>
#include <string>
#include <vector>

#include <wx/defs.h>
#include <wx/string.h>
#include <wx/dialog.h>

#include "PartPlate.hpp"
#include "format.hpp"
#include "MsgDialog.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Point.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>

namespace Slic3r { namespace GUI {

namespace {

// ORCA-Belt: sectioned temperature test. Each temperature gets its own block
// cut out of the temperature tower model, printed in native belt orientation
// (no counter-rotation, no support wedge) and spaced along the belt so the
// blocks' layer ranges are disjoint — they print strictly one after another,
// starting with the start temperature closest to the gantry. The temperature
// is encoded in the object name ("temp_230") and applied per object by the
// Calib_Temp_Tower handler at G-code time, replacing the per-layer-band ramp
// that only makes sense for a monolithic upright tower.
void prepare_temp_belt_sectioned(Plater& plater, const Calib_Params& params, double belt_angle_rad, Ops::Prompts prompts)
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
        plater.add_model(false, Slic3r::resources_dir() + "/calib/temperature_tower/temperature_tower.drc", prompts);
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
            plater.cut_horizontal(obj_idx, 0, block_bottom + base_temp_tower_block_height - EPSILON, ModelObjectCutAttribute::KeepLower);
            obj_idx = plater.model().objects.size() - 1;
        }
        if (block_bottom > 0) {
            plater.cut_horizontal(obj_idx, 0, block_bottom + EPSILON, ModelObjectCutAttribute::KeepUpper);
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

    plater._calib_set_active_print_params(params);
}

} // namespace

CalibTempTower::CalibTempTower()
    : BuiltinCalibration("orca.calibration.temperature", {CalibMode::Calib_Temp_Tower}, false)
{}
wxDialog* CalibTempTower::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new Temp_Calibration_Dlg(parent, wxID_ANY, plater, entry);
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
    if (!plater._calib_select_filament(params.filament_id))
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
                prepare_temp_belt_sectioned(plater, params, std::abs(belt_angle_rad), prompts);
                plater._calib_assign_filament(params.filament_id);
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
            if (!plater.add_model(false, asset, prompts) || plater.model().objects.empty())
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

            plater._calib_assign_filament(params.filament_id);
            plater.changed_objects({ 0 });
            wxGetApp().get_tab(Preset::TYPE_FILAMENT)->update_dirty();
            wxGetApp().get_tab(Preset::TYPE_FILAMENT)->reload_config();
            return CalibrationPrepareOutcome::Prepared;
        }
    }

    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/temperature_tower/temperature_tower.drc", prompts))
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
            plater.cut_horizontal(0, 0, new_height, ModelObjectCutAttribute::KeepLower);
        }
    }

    // cut bottom
    obj_bb = plater.model().objects[0]->bounding_box_exact();
    block_count = lround((500 - params.start) / base_temp_tower_temp_step);
    if (block_count > 0) {
        auto new_height = block_count * block_height + EPSILON;
        if (new_height < obj_bb.size().z()) {
            plater.cut_horizontal(0, 0, new_height, ModelObjectCutAttribute::KeepUpper);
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

    plater._calib_assign_filament(params.filament_id);
    plater._calib_set_active_print_params(params);
    return CalibrationPrepareOutcome::Prepared;
}

}} // namespace Slic3r::GUI
