#pragma once

#include "libslic3r/calib.hpp"

#include <libslic3r/PrintConfig.hpp>
#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace Slic3r {

// The stable spelling of a CalibMode or InfillPattern used by the calibration plugin API. Empty for
// a value the API does not expose.
std::string_view calib_mode_name(CalibMode mode);
bool calib_mode_from_name(std::string_view name, CalibMode& mode);
std::string_view infill_pattern_name(InfillPattern pattern);
bool infill_pattern_from_name(std::string_view name, InfillPattern& pattern);

// The Calib_Params carried between plugin HTML, automation and the host, as JSON. All fields are
// present. `from_json` overlays the fields the document names onto `params`, rejects unknown members
// and non-finite numbers, and fills `error` on refusal.
nlohmann::json calibration_params_to_json(const Calib_Params& params);
bool calibration_params_from_json(const nlohmann::json& document, Calib_Params& params, std::string& error);

// Validate a plugin's built-in preparation request before the host replaces the project. The mode
// is the operation the plugin chose; `filament_count` and `extruder_count` are the current
// PresetBundle limits. Returns false and fills `error` for a mode without a host operation,
// non-finite values, an invalid flow pass, invalid slot indexes, or parameters the mode's
// check_calib_params() rejects.
bool validate_builtin_calibration_params(Calib_Params params,
                                         CalibMode mode,
                                         const DynamicPrintConfig& printer,
                                         std::size_t filament_count,
                                         std::size_t extruder_count,
                                         std::string& error);

} // namespace Slic3r
