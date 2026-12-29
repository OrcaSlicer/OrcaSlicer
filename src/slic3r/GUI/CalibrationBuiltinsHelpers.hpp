#pragma once

#include "Operations/Outcome.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/calib.hpp"

#include <cstddef>
#include <string>

#include <boost/log/trivial.hpp>

namespace Slic3r {

class Model;

namespace GUI {

class Plater;

// Writes `value` into every slot of a multi-value config option; logs when the option is absent.
template <typename T, typename OptionType>
void set_config_values(DynamicPrintConfig* config, const std::string& key, T value)
{
    auto config_opt = config->option<OptionType>(key);
    if (config_opt) {
        for (size_t i = 0; i < config_opt->values.size(); ++i) {
            config_opt->values[i] = value;
        }
    } else {
        BOOST_LOG_TRIVIAL(info) << "set_config_values: the key" << key << "is empty.";
    }
}

// Orca: a calibration print sets pressure advance explicitly to 0 on each extruder variant that has
// it disabled, so the value stored in the printer does not skew the result. Variants with pressure
// advance enabled keep their own value.
void zero_pressure_advance_where_disabled(DynamicPrintConfig* filament_config);

// ORCA-Belt: returns whether the active printer is a tilted belt printer and, if so, the
// counter-rotation its calibration objects need to slice upright.
bool belt_calib_rotation_params(double& angle_rad, Vec3d& axis);

// ORCA-Belt: flips the ringing tower 180 degrees about Z before the belt counter-rotation.
void belt_calib_flip_ringing_tower(Model& model);

// ORCA-Belt: counter-rotates the calibration objects, adds their support wedges and spaces them for
// the active belt printer.
void apply_belt_mode(Plater& plater);

// Refusals shared by the built-in desktop calibrations' prepare() implementations and their
// preflight callers.
Ops::Refusal calibration_wrong_mode_refusal();
Ops::Refusal calibration_cancelled_refusal();
Ops::Refusal calibration_filament_refusal();
Ops::Refusal calibration_model_not_loaded_refusal();
Ops::Refusal calibration_belt_temperature_tower_refusal(const Calib_Params& params);
Ops::Refusal calibration_belt_pa_method_refusal();

}} // namespace Slic3r::GUI
