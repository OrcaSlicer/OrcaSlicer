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

CalibRetraction::CalibRetraction()
    : BuiltinCalibration("orca.calibration.retraction", {CalibMode::Calib_Retraction_tower}, false)
{}
wxDialog* CalibRetraction::create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const
{
    return new Retraction_Test_Dlg(parent, wxID_ANY, plater, entry);
}

CalibrationPrepareOutcome CalibRetraction::prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const
{
    if (!supports_mode(params.mode))
        return CalibrationPrepareOutcome::Failed;
    const auto calib_retraction_name = _L("Retraction");
    if (plater.new_project(prompts, /*silent=*/false, calib_retraction_name) == wxID_CANCEL)
        return CalibrationPrepareOutcome::Cancelled;
    wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
    if (!plater._calib_select_filament(params.filament_id))
        return CalibrationPrepareOutcome::Failed;
    if (params.mode != CalibMode::Calib_Retraction_tower)
        return CalibrationPrepareOutcome::Failed;

    if (!plater.add_model(false, Slic3r::resources_dir() + "/calib/retraction/retraction_tower.drc", prompts))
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
        plater.cut_horizontal(0, 0, height, ModelObjectCutAttribute::KeepLower);
    }

    plater._calib_assign_filament(params.filament_id);
    apply_belt_mode(plater);
    plater._calib_set_active_print_params(params);
    return CalibrationPrepareOutcome::Prepared;
}

}} // namespace Slic3r::GUI
