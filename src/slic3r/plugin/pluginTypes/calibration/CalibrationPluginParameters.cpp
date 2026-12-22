#include "CalibrationPluginParameters.hpp"

#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/GUI/CalibrationRegistry.hpp"

#include <libslic3r/calib.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <cstddef>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {
namespace {

constexpr double max_parameter_value = 1.0e9;
constexpr int max_parameter_index    = 1'000'000;

bool read_number(const nlohmann::json& document, const char* key, double& value, std::string& error)
{
    const auto it = document.find(key);
    if (it == document.end())
        return true;
    if (!it->is_number())
        return error = GUI::format(_u8L("%1% must be a number"), key), false;
    const double parsed = it->get<double>();
    if (!std::isfinite(parsed) || std::abs(parsed) > max_parameter_value)
        return error = GUI::format(_u8L("%1% must be a finite number no larger than 1e9"), key), false;
    value = parsed;
    return true;
}

bool read_int(const nlohmann::json& document, const char* key, int& value, std::string& error)
{
    const auto it = document.find(key);
    if (it == document.end())
        return true;
    if (!it->is_number_integer())
        return error = GUI::format(_u8L("%1% must be an integer"), key), false;
    const long long parsed = it->get<long long>();
    if (parsed < 0 || parsed > max_parameter_index)
        return error = GUI::format(_u8L("%1% must be between 0 and %2%"), key, max_parameter_index), false;
    value = int(parsed);
    return true;
}

bool read_bool(const nlohmann::json& document, const char* key, bool& value, std::string& error)
{
    const auto it = document.find(key);
    if (it == document.end())
        return true;
    if (!it->is_boolean())
        return error = GUI::format(_u8L("%1% must be a boolean"), key), false;
    value = it->get<bool>();
    return true;
}

bool read_string(const nlohmann::json& document, const char* key, std::string& value, std::string& error)
{
    const auto it = document.find(key);
    if (it == document.end())
        return true;
    if (!it->is_string())
        return error = GUI::format(_u8L("%1% must be a string"), key), false;
    value = it->get<std::string>();
    return true;
}

bool read_number_array(const nlohmann::json& document, const char* key, std::vector<double>& values, std::string& error)
{
    const auto it = document.find(key);
    if (it == document.end())
        return true;
    if (!it->is_array())
        return error = GUI::format(_u8L("%1% must be an array of numbers"), key), false;
    std::vector<double> parsed;
    parsed.reserve(it->size());
    for (const nlohmann::json& item : *it) {
        if (!item.is_number())
            return error = GUI::format(_u8L("%1% must contain only numbers"), key), false;
        const double value = item.get<double>();
        if (!std::isfinite(value) || std::abs(value) > max_parameter_value)
            return error = GUI::format(_u8L("%1% must contain only finite numbers no larger than 1e9"), key), false;
        parsed.push_back(value);
    }
    values = std::move(parsed);
    return true;
}

} // namespace

std::string_view calib_mode_name(CalibMode mode)
{
    switch (mode) {
    case CalibMode::Calib_None: return "none";
    case CalibMode::Calib_PA_Line: return "pressure_advance.line";
    case CalibMode::Calib_PA_Pattern: return "pressure_advance.pattern";
    case CalibMode::Calib_PA_Tower: return "pressure_advance.tower";
    case CalibMode::Calib_Auto_PA_Line: return "auto_pressure_advance.line";
    case CalibMode::Calib_Flow_Rate: return "flow_ratio";
    case CalibMode::Calib_Temp_Tower: return "temperature";
    case CalibMode::Calib_Vol_speed_Tower: return "max_volumetric";
    case CalibMode::Calib_VFA_Tower: return "vfa";
    case CalibMode::Calib_Retraction_tower: return "retraction";
    case CalibMode::Calib_Input_shaping_freq: return "input_shaping.frequency";
    case CalibMode::Calib_Input_shaping_damp: return "input_shaping.damping";
    case CalibMode::Calib_Cornering: return "cornering";
    }
    return {};
}

bool calib_mode_from_name(std::string_view name, CalibMode& mode)
{
    for (CalibMode candidate : {CalibMode::Calib_None, CalibMode::Calib_PA_Line, CalibMode::Calib_PA_Pattern, CalibMode::Calib_PA_Tower,
                                CalibMode::Calib_Auto_PA_Line, CalibMode::Calib_Flow_Rate, CalibMode::Calib_Temp_Tower,
                                CalibMode::Calib_Vol_speed_Tower, CalibMode::Calib_VFA_Tower, CalibMode::Calib_Retraction_tower,
                                CalibMode::Calib_Input_shaping_freq, CalibMode::Calib_Input_shaping_damp, CalibMode::Calib_Cornering}) {
        if (calib_mode_name(candidate) == name) {
            mode = candidate;
            return true;
        }
    }
    return false;
}

std::string_view infill_pattern_name(InfillPattern pattern)
{
    // The spellings the print setting uses, so a plugin's values match a preset's.
    switch (pattern) {
    case ipRectilinear: return "rectilinear";
    case ipAlignedRectilinear: return "alignedrectilinear";
    case ipZigZag: return "zigzag";
    case ipLine: return "line";
    case ipGrid: return "grid";
    case ipTriangles: return "triangles";
    case ipCubic: return "cubic";
    case ipLightning: return "lightning";
    case ipHoneycomb: return "honeycomb";
    case ip3DHoneycomb: return "3dhoneycomb";
    case ipCrossHatch: return "crosshatch";
    case ipGyroid: return "gyroid";
    case ipConcentric: return "concentric";
    case ipArchimedeanChords: return "archimedeanchords";
    case ipOctagramSpiral: return "octagramspiral";
    case ipMonotonic: return "monotonic";
    case ipMonotonicLine: return "monotonicline";
    default: return {};
    }
}

bool infill_pattern_from_name(std::string_view name, InfillPattern& pattern)
{
    for (InfillPattern candidate :
         {ipRectilinear, ipAlignedRectilinear, ipZigZag, ipLine, ipGrid, ipTriangles, ipCubic, ipLightning, ipHoneycomb, ip3DHoneycomb,
          ipCrossHatch, ipGyroid, ipConcentric, ipArchimedeanChords, ipOctagramSpiral, ipMonotonic, ipMonotonicLine}) {
        if (infill_pattern_name(candidate) == name) {
            pattern = candidate;
            return true;
        }
    }
    return false;
}

namespace {

std::string calibration_params_error_text(CalibParamsError error)
{
    switch (error) {
    case CalibParamsError::None: return {};
    case CalibParamsError::Range: return _u8L("The calibration parameters are outside the selected test's range.");
    case CalibParamsError::Damping: return _u8L("The damping value is outside the selected test's range.");
    case CalibParamsError::AccelBelowSpeed: return _u8L("The acceleration values must be above the speed values.");
    case CalibParamsError::BeltMethod: return _u8L("The selected test method is not supported on a belt printer.");
    }
    return _u8L("The calibration parameters are invalid.");
}

bool finite_values(std::initializer_list<double> values)
{
    return std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); });
}

bool finite_array(const std::vector<double>& values)
{
    return std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); });
}

} // namespace

bool validate_builtin_calibration_params(Calib_Params params,
                                         CalibMode mode,
                                         const DynamicPrintConfig& printer,
                                         std::size_t filament_count,
                                         std::size_t extruder_count,
                                         std::string& error)
{
    error.clear();
    params.mode = mode;

    if (mode == CalibMode::Calib_None || mode == CalibMode::Calib_Auto_PA_Line) {
        error = _u8L("The selected calibration mode has no preparation operation.");
        return false;
    }
    if (!finite_values({params.start, params.end, params.step, params.freqStartX, params.freqEndX, params.freqStartY, params.freqEndY,
                        params.vfa_layer_height}) ||
        !finite_array(params.accelerations) || !finite_array(params.speeds)) {
        error = _u8L("The calibration parameters contain a non-finite number.");
        return false;
    }
    if (params.filament_id < 0) {
        error = _u8L("The filament slot must not be negative.");
        return false;
    }
    if (filament_count == 0 ? params.filament_id != 0 : std::size_t(params.filament_id) >= filament_count) {
        error = filament_count == 0 ? _u8L("No filament slot is available; use slot 0.") :
                                      _u8L("The filament slot is outside the physical filaments this printer offers.");
        return false;
    }
    const std::size_t nozzles = std::max<std::size_t>(extruder_count, 1);
    if (params.extruder_id < 0 || std::size_t(params.extruder_id) >= nozzles) {
        error = _u8L("The extruder is outside the nozzles this printer offers.");
        return false;
    }
    if (params.test_model < 0) {
        error = _u8L("The test model index must not be negative.");
        return false;
    }
    if (mode == CalibMode::Calib_Flow_Rate && params.pass != 1 && params.pass != 2) {
        error = _u8L("The flow ratio pass must be 1 or 2.");
        return false;
    }
    // Use the registered built-in's check when one owns the mode, so the host path and the
    // registry's own validation agree; fall back to the library rule when none is registered.
    if (const CalibParamsError result = GUI::check_calibration_params(params, printer); result != CalibParamsError::None) {
        error = calibration_params_error_text(result);
        return false;
    }
    return true;
}

nlohmann::json calibration_params_to_json(const Calib_Params& params)
{
    nlohmann::json document;
    document["filament_id"]         = params.filament_id;
    document["extruder_id"]         = params.extruder_id;
    document["start"]               = params.start;
    document["end"]                 = params.end;
    document["step"]                = params.step;
    document["print_numbers"]       = params.print_numbers;
    document["freq_start_x"]        = params.freqStartX;
    document["freq_end_x"]          = params.freqEndX;
    document["freq_start_y"]        = params.freqStartY;
    document["freq_end_y"]          = params.freqEndY;
    document["test_model"]          = params.test_model;
    document["shaper_type"]         = params.shaper_type;
    document["accelerations"]       = params.accelerations;
    document["speeds"]              = params.speeds;
    document["vfa_layer_height"]    = params.vfa_layer_height;
    document["nozzle_based_resize"] = params.nozzle_based_resize;
    document["is_linear"]           = params.is_linear;
    document["pass"]                = params.pass;
    document["pattern"]             = std::string(infill_pattern_name(params.pattern));
    document["mode"]                = std::string(calib_mode_name(params.mode));
    return document;
}

bool calibration_params_from_json(const nlohmann::json& document, Calib_Params& params, std::string& error)
{
    error.clear();
    if (!document.is_object())
        return error = _u8L("calibration parameters must be a JSON object"), false;

    static const char* const known[] = {"filament_id",         "extruder_id",  "start",         "end",          "step",
                                        "print_numbers",       "freq_start_x", "freq_end_x",    "freq_start_y", "freq_end_y",
                                        "test_model",          "shaper_type",  "accelerations", "speeds",       "vfa_layer_height",
                                        "nozzle_based_resize", "is_linear",    "pass",          "pattern",      "mode"};
    for (auto it = document.begin(); it != document.end(); ++it) {
        bool found = false;
        for (const char* key : known)
            found = found || it.key() == key;
        if (!found)
            return error = GUI::format(_u8L("unknown calibration parameter \"%1%\""), it.key()), false;
    }

    if (!read_int(document, "filament_id", params.filament_id, error) || !read_int(document, "extruder_id", params.extruder_id, error) ||
        !read_number(document, "start", params.start, error) || !read_number(document, "end", params.end, error) ||
        !read_number(document, "step", params.step, error) || !read_bool(document, "print_numbers", params.print_numbers, error) ||
        !read_number(document, "freq_start_x", params.freqStartX, error) || !read_number(document, "freq_end_x", params.freqEndX, error) ||
        !read_number(document, "freq_start_y", params.freqStartY, error) || !read_number(document, "freq_end_y", params.freqEndY, error) ||
        !read_int(document, "test_model", params.test_model, error) || !read_string(document, "shaper_type", params.shaper_type, error) ||
        !read_number_array(document, "accelerations", params.accelerations, error) ||
        !read_number_array(document, "speeds", params.speeds, error) ||
        !read_number(document, "vfa_layer_height", params.vfa_layer_height, error) ||
        !read_bool(document, "nozzle_based_resize", params.nozzle_based_resize, error) ||
        !read_bool(document, "is_linear", params.is_linear, error) || !read_int(document, "pass", params.pass, error))
        return false;

    // JSON spells the Python flow_pass field as `pass`; both forms accept only 1 or 2.
    if (params.pass != 1 && params.pass != 2)
        return error = _u8L("pass must be 1 or 2"), false;

    if (const auto it = document.find("mode"); it != document.end()) {
        if (!it->is_string())
            return error = _u8L("mode must be a string"), false;
        CalibMode mode = CalibMode::Calib_None;
        if (!calib_mode_from_name(it->get<std::string>(), mode))
            return error = GUI::format(_u8L("unknown calibration mode \"%1%\""), it->get<std::string>()), false;
        params.mode = mode;
    }
    if (const auto it = document.find("pattern"); it != document.end()) {
        if (!it->is_string())
            return error = _u8L("pattern must be a string"), false;
        InfillPattern pattern = ipArchimedeanChords;
        if (!infill_pattern_from_name(it->get<std::string>(), pattern))
            return error = GUI::format(_u8L("unknown infill pattern \"%1%\""), it->get<std::string>()), false;
        params.pattern = pattern;
    }
    return true;
}

} // namespace Slic3r
