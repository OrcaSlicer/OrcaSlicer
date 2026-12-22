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


namespace Slic3r { namespace GUI {

CalibVFA::CalibVFA()
    : BuiltinCalibration("orca.calibration.vfa", {CalibMode::Calib_VFA_Tower}, false)
{}
wxDialog* CalibVFA::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new VFA_Test_Dlg(parent, wxID_ANY, plater, entry);
}

CalibrationPrepareOutcome CalibVFA::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const auto calib_vfa_name = _L("VFA test");
    if (plater.new_project(prompts, /*silent=*/false, calib_vfa_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!plater._calib_select_filament(params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_VFA_Tower)
        return CalibrationPrepareOutcome::Failed;

    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/vfa/vfa.drc", prompts))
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
        plater.cut_horizontal(0, 0, height, ModelObjectCutAttribute::KeepLower);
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

    plater._calib_assign_filament(params.filament_id);
    apply_belt_mode(plater);
    // Pass the resolved layer height on (only meaningful when resized). GCode's VFA stepping is layer-based, so
    // it does not require it, but keep it consistent with the geometry.
    Calib_Params calib_params = params;
    calib_params.vfa_layer_height = params.nozzle_based_resize ? layer_height : 0.0;
    plater._calib_set_active_print_params(calib_params);
    return CalibrationPrepareOutcome::Prepared;
}

}} // namespace Slic3r::GUI
