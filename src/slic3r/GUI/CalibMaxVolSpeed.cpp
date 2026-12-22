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
#include "libslic3r/Point.hpp"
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

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Flow.hpp"

#include <cassert>

namespace Slic3r { namespace GUI {

CalibMaxVolSpeed::CalibMaxVolSpeed()
    : BuiltinCalibration("orca.calibration.max_volumetric", {CalibMode::Calib_Vol_speed_Tower}, false)
{}
wxDialog* CalibMaxVolSpeed::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new MaxVolumetricSpeed_Test_Dlg(parent, wxID_ANY, plater, entry);
}

CalibrationPrepareOutcome CalibMaxVolSpeed::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const auto calib_vol_speed_name = _L("Max volumetric speed test");
    if (plater.new_project(prompts, /*silent=*/false, calib_vol_speed_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!plater._calib_select_filament(params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_Vol_speed_Tower)
        return CalibrationPrepareOutcome::Failed;
    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/volumetric_speed/SpeedTestStructure.drc", prompts))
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
        plater.cut_horizontal(0, 0, height, ModelObjectCutAttribute::KeepLower);
    }

    plater._calib_assign_filament(params.filament_id);
    apply_belt_mode(plater);

    auto new_params  = params;
    auto mm3_per_mm  = Flow(line_width, layer_height, nozzle_diameter).mm3_per_mm() * filament_config->option<ConfigOptionFloatsNullable>("filament_flow_ratio")->get_at(0);
    new_params.end   = params.end / mm3_per_mm;
    new_params.start = params.start / mm3_per_mm;
    new_params.step  = params.step / mm3_per_mm;

    plater._calib_set_active_print_params(new_params);
    return CalibrationPrepareOutcome::Prepared;
}

}} // namespace Slic3r::GUI
