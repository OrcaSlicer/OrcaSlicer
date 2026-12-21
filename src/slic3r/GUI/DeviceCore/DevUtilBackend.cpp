#include "DevUtilBackend.h"

#include "slic3r/GUI/BackgroundSlicingProcess.hpp"

#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include <boost/lexical_cast.hpp>
#include "libslic3r/MultiNozzleUtils.hpp"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include <memory>
#include <unordered_map>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <vector>
#include <exception>
#include <cassert>
#include <boost/log/trivial.hpp>
#include <optional>
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "libslic3r/Preset.hpp"
#include "libslic3r/Config.hpp"
#include <wx/string.h>
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r
{


Slic3r::MultiNozzleUtils::NozzleInfo DevUtilBackend::GetNozzleInfo(const DevNozzle& dev_nozzle)
{
    MultiNozzleUtils::NozzleInfo info;
    info.diameter = dev_nozzle.GetNozzleDiameterStr().ToStdString();
    info.volume_type = DevNozzle::ToNozzleVolumeType(dev_nozzle.GetNozzleFlowType());
    info.extruder_id = dev_nozzle.GetLogicExtruderId();

    return info;
}

std::shared_ptr<Slic3r::MultiNozzleUtils::NozzleGroupResultBase> DevUtilBackend::GetNozzleGroupResult(Slic3r::GUI::Plater *plater)
{
    if (plater && plater->background_process().get_current_gcode_result()) {
        return plater->background_process().get_current_gcode_result()->nozzle_group_result;
    }

    return nullptr;
}

std::unordered_map<NozzleDef, int> DevUtilBackend::CollectNozzleInfo(MultiNozzleUtils::NozzleGroupResultBase *nozzle_group_res, int logic_ext_id)
{
    std::unordered_map<NozzleDef, int> need_nozzle_map;
    if (!nozzle_group_res) {
        return need_nozzle_map;
    }

    const std::vector<Slic3r::MultiNozzleUtils::NozzleInfo>& nozzle_vec = nozzle_group_res->get_used_nozzles_in_extruder(logic_ext_id);
    for (auto slicing_nozzle : nozzle_vec) {
        try {
            NozzleDef data;
            data.nozzle_diameter = boost::lexical_cast<float>(slicing_nozzle.diameter);
            data.nozzle_flow_type = DevNozzle::ToNozzleFlowType(slicing_nozzle.volume_type);
            need_nozzle_map[data]++;
        } catch (const std::exception& e) {
            assert(0);
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << "exception: " << e.what();
        }
    }

    return need_nozzle_map;
}

static std::unordered_map<std::string, DevAmsType> s_ams_type_map = {
    {"0", DevAmsType::N3F},
    {"1", DevAmsType::N3S},
    {"2", DevAmsType::ZMULTI_A},
};

std::optional<Slic3r::DevFilamentDryingPreset> DevUtilBackend::GetFilamentDryingPreset(const std::string& fila_id)
{
    if (fila_id.empty() || !GUI::wxGetApp().preset_bundle) {
        return std::nullopt;
    }

    for (const Preset& filament_preset : GUI::wxGetApp().preset_bundle->filaments) {
        if (filament_preset.filament_id != fila_id)
            continue;
        try {
            return ReadFilamentDryingPreset(fila_id, filament_preset.config);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << " exception: " << e.what();
        }
    }

    return std::nullopt;
}

Slic3r::DevFilamentDryingPreset DevUtilBackend::ReadFilamentDryingPreset(const std::string& fila_id, const DynamicPrintConfig& config)
{
    DevFilamentDryingPreset info;
    info.filament_id = fila_id;
    if (config.has("filament_dev_ams_drying_ams_limitations")) {
        std::vector<std::string> types = config.option<ConfigOptionStrings>("filament_dev_ams_drying_ams_limitations")->values;
        for (auto type : types) {
            if (s_ams_type_map.count(type) == 0) {
                // assert(0);
                continue;
            }
            info.ams_limitations.insert(s_ams_type_map[type]);
        }
    }

    if (config.has("filament_dev_ams_drying_temperature")) {
        info.filament_dev_ams_drying_temperature_on_idle[DevAmsType::N3F] = config.option<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->get_at(0);
        info.filament_dev_ams_drying_temperature_on_idle[DevAmsType::N3S] = config.option<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->get_at(1);
        info.filament_dev_ams_drying_temperature_on_print[DevAmsType::N3F] = config.option<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->get_at(2);
        info.filament_dev_ams_drying_temperature_on_print[DevAmsType::N3S] = config.option<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->get_at(3);
        { // Studio AMS_DRY_IDX_ZMULTI_A_IDLE/PRINT = 4/5; older profiles without them use the AMS HT values
            const auto* opt = config.option<ConfigOptionFloats>("filament_dev_ams_drying_temperature");
            info.filament_dev_ams_drying_temperature_on_idle[DevAmsType::ZMULTI_A]  = opt->get_at(opt->values.size() > 4 ? 4 : 1);
            info.filament_dev_ams_drying_temperature_on_print[DevAmsType::ZMULTI_A] = opt->get_at(opt->values.size() > 5 ? 5 : 3);
        }
    }

    if (config.has("filament_dev_ams_drying_time")) {
        info.filament_dev_ams_drying_time_on_idle[DevAmsType::N3F] = config.option<ConfigOptionFloats>("filament_dev_ams_drying_time")->get_at(0);
        info.filament_dev_ams_drying_time_on_idle[DevAmsType::N3S] = config.option<ConfigOptionFloats>("filament_dev_ams_drying_time")->get_at(1);
        info.filament_dev_ams_drying_time_on_print[DevAmsType::N3F] = config.option<ConfigOptionFloats>("filament_dev_ams_drying_time")->get_at(2);
        info.filament_dev_ams_drying_time_on_print[DevAmsType::N3S] = config.option<ConfigOptionFloats>("filament_dev_ams_drying_time")->get_at(3);
        {
            const auto* opt = config.option<ConfigOptionFloats>("filament_dev_ams_drying_time");
            info.filament_dev_ams_drying_time_on_idle[DevAmsType::ZMULTI_A]  = opt->get_at(opt->values.size() > 4 ? 4 : 1);
            info.filament_dev_ams_drying_time_on_print[DevAmsType::ZMULTI_A] = opt->get_at(opt->values.size() > 5 ? 5 : 3);
        }
    }

    if (config.has("filament_dev_drying_softening_temperature")) {
        info.filament_dev_drying_softening_temperature =  config.option<ConfigOptionFloats>("filament_dev_drying_softening_temperature")->get_at(0);
    }

    if (config.has("filament_dev_ams_drying_heat_distortion_temperature")){
        info.filament_dev_ams_drying_heat_distortion_temperature = config.option<ConfigOptionFloats>("filament_dev_ams_drying_heat_distortion_temperature")->get_at(0);
    }

    if (config.has("filament_dev_drying_cooling_temperature")) {
        info.filament_dev_drying_cooling_temperature = config.option<ConfigOptionFloats>("filament_dev_drying_cooling_temperature")->get_at(0);
    }

    // A preset without AMS drying values leaves these at 0 (Orca's filament library sets none), and no
    // filament softens at 0 °C. Its own softening temperature stands in for both: the most a unit holding the
    // filament may dry at, and what the unit cools below before drying ends.
    if (const auto* softening = config.opt<ConfigOptionInts>("temperature_vitrification"); softening && !softening->empty()) {
        if (info.filament_dev_drying_softening_temperature <= 0.f)
            info.filament_dev_drying_softening_temperature = float(softening->get_at(0));
        if (info.filament_dev_ams_drying_heat_distortion_temperature <= 0.f)
            info.filament_dev_ams_drying_heat_distortion_temperature = float(softening->get_at(0));
    }

    return info;
}

};// namespace Slic3r