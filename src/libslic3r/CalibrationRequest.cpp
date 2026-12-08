#include "CalibrationRequest.hpp"

#include "CalibrationRecipe.hpp"
#include "calib.hpp"
#include "PrintConfig.hpp"
#include "Config.hpp"

#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

using json = nlohmann::json;

enum class RequestKind {
    Temperature,
    MaxVolumetric,
    PressureAdvance,
    FlowRatio,
    Retraction,
    Cornering,
    InputShapingFrequency,
    InputShapingDamping,
    Vfa,
};

bool request_kind_from_id(std::string_view id, RequestKind& kind)
{
    if (id == kCalibrationIdTemperature) {
        kind = RequestKind::Temperature;
        return true;
    }
    if (id == kCalibrationIdMaxVolumetric) {
        kind = RequestKind::MaxVolumetric;
        return true;
    }
    if (id == kCalibrationIdPressureAdvance) {
        kind = RequestKind::PressureAdvance;
        return true;
    }
    if (id == kCalibrationIdFlowRatio) {
        kind = RequestKind::FlowRatio;
        return true;
    }
    if (id == kCalibrationIdRetraction) {
        kind = RequestKind::Retraction;
        return true;
    }
    if (id == kCalibrationIdCornering) {
        kind = RequestKind::Cornering;
        return true;
    }
    if (id == kCalibrationIdInputShapingFrequency) {
        kind = RequestKind::InputShapingFrequency;
        return true;
    }
    if (id == kCalibrationIdInputShapingDamping) {
        kind = RequestKind::InputShapingDamping;
        return true;
    }
    if (id == kCalibrationIdVfa) {
        kind = RequestKind::Vfa;
        return true;
    }
    return false;
}

bool expected_mode(RequestKind kind, CalibMode& mode)
{
    switch (kind) {
    case RequestKind::Temperature: mode = CalibMode::Calib_Temp_Tower; return true;
    case RequestKind::MaxVolumetric: mode = CalibMode::Calib_Vol_speed_Tower; return true;
    case RequestKind::FlowRatio: mode = CalibMode::Calib_Flow_Rate; return true;
    case RequestKind::Retraction: mode = CalibMode::Calib_Retraction_tower; return true;
    case RequestKind::Cornering: mode = CalibMode::Calib_Cornering; return true;
    case RequestKind::InputShapingFrequency: mode = CalibMode::Calib_Input_shaping_freq; return true;
    case RequestKind::InputShapingDamping: mode = CalibMode::Calib_Input_shaping_damp; return true;
    case RequestKind::Vfa: mode = CalibMode::Calib_VFA_Tower; return true;
    case RequestKind::PressureAdvance: return false;
    }
    return false;
}

// The workflow discriminator carried in every payload. It makes a parameter object self-identifying:
// a payload from an identical-looking schema (for example retraction and max volumetric both carry
// start/end/step) cannot be decoded as the wrong workflow. Pressure advance uses its three mode names
// instead, because its id covers all three.
const char* workflow_mode_token(RequestKind kind)
{
    switch (kind) {
    case RequestKind::Temperature: return "temperature";
    case RequestKind::MaxVolumetric: return "max_volumetric";
    case RequestKind::FlowRatio: return "flow_ratio";
    case RequestKind::Retraction: return "retraction";
    case RequestKind::Cornering: return "cornering";
    case RequestKind::InputShapingFrequency: return "input_shaping.frequency";
    case RequestKind::InputShapingDamping: return "input_shaping.damping";
    case RequestKind::Vfa: return "vfa";
    case RequestKind::PressureAdvance: return nullptr;
    }
    return nullptr;
}

const char* pressure_advance_mode_token(CalibMode mode)
{
    switch (mode) {
    case CalibMode::Calib_PA_Line: return "line";
    case CalibMode::Calib_PA_Pattern: return "pattern";
    case CalibMode::Calib_PA_Tower: return "tower";
    default: return nullptr;
    }
}

bool pressure_advance_mode_from_token(std::string_view token, CalibMode& mode)
{
    if (token == "line") {
        mode = CalibMode::Calib_PA_Line;
        return true;
    }
    if (token == "pattern") {
        mode = CalibMode::Calib_PA_Pattern;
        return true;
    }
    if (token == "tower") {
        mode = CalibMode::Calib_PA_Tower;
        return true;
    }
    return false;
}

// The two patterns the desktop flow ratio dialog offers, named by their stable config tokens.
const char* flow_pattern_token(InfillPattern pattern)
{
    switch (pattern) {
    case ipArchimedeanChords: return "archimedeanchords";
    case ipMonotonic: return "monotonic";
    default: return nullptr;
    }
}

bool flow_pattern_from_token(std::string_view token, InfillPattern& pattern)
{
    if (token == "archimedeanchords") {
        pattern = ipArchimedeanChords;
        return true;
    }
    if (token == "monotonic") {
        pattern = ipMonotonic;
        return true;
    }
    return false;
}

json make_number_list(const std::vector<double>& values)
{
    json list = json::array();
    for (const double value : values)
        list.push_back(value);
    return list;
}

bool reject_unknown_members(const json& object, std::initializer_list<const char*> allowed, std::string& error)
{
    for (auto it = object.begin(); it != object.end(); ++it) {
        bool known = false;
        for (const char* candidate : allowed) {
            if (it.key() == candidate) {
                known = true;
                break;
            }
        }
        if (!known) {
            error = "unknown parameters member \"" + it.key() + "\"";
            return false;
        }
    }
    return true;
}

bool read_integer(const json& object, const char* key, long long& out, std::string& error)
{
    const auto it = object.find(key);
    if (it == object.end()) {
        error = std::string(key) + ": missing";
        return false;
    }
    if (!it->is_number_integer()) {
        error = std::string(key) + ": expected an integer";
        return false;
    }
    if (it->is_number_unsigned()) {
        const unsigned long long value = it->get<unsigned long long>();
        if (value > static_cast<unsigned long long>(std::numeric_limits<long long>::max())) {
            error = std::string(key) + ": out of range";
            return false;
        }
        out = static_cast<long long>(value);
    } else {
        out = it->get<long long>();
    }
    return true;
}

bool read_number(const json& object, const char* key, double& out, std::string& error)
{
    const auto it = object.find(key);
    if (it == object.end()) {
        error = std::string(key) + ": missing";
        return false;
    }
    if (!it->is_number()) {
        error = std::string(key) + ": expected a number";
        return false;
    }
    const double value = it->get<double>();
    if (!std::isfinite(value) || std::abs(value) > calibration_request_max_abs_value) {
        error = std::string(key) + ": out of range";
        return false;
    }
    out = value;
    return true;
}

bool read_bool(const json& object, const char* key, bool& out, std::string& error)
{
    const auto it = object.find(key);
    if (it == object.end()) {
        error = std::string(key) + ": missing";
        return false;
    }
    if (!it->is_boolean()) {
        error = std::string(key) + ": expected a boolean";
        return false;
    }
    out = it->get<bool>();
    return true;
}

bool read_string(const json& object, const char* key, std::size_t max_length, bool allow_empty, std::string& out, std::string& error)
{
    const auto it = object.find(key);
    if (it == object.end()) {
        error = std::string(key) + ": missing";
        return false;
    }
    if (!it->is_string()) {
        error = std::string(key) + ": expected a string";
        return false;
    }
    out = it->get_ref<const std::string&>();
    if (!allow_empty && out.empty()) {
        error = std::string(key) + ": must not be empty";
        return false;
    }
    if (out.size() > max_length) {
        error = std::string(key) + ": exceeds " + std::to_string(max_length) + " bytes";
        return false;
    }
    return true;
}

bool read_number_list(const json& object, const char* key, std::vector<double>& out, std::string& error)
{
    const auto it = object.find(key);
    if (it == object.end()) {
        error = std::string(key) + ": missing";
        return false;
    }
    if (!it->is_array()) {
        error = std::string(key) + ": expected an array";
        return false;
    }
    if (it->size() > calibration_request_max_list_length) {
        error = std::string(key) + ": more than " + std::to_string(calibration_request_max_list_length) + " entries";
        return false;
    }
    out.clear();
    out.reserve(it->size());
    for (std::size_t i = 0; i < it->size(); ++i) {
        const json& entry = (*it)[i];
        if (!entry.is_number()) {
            error = std::string(key) + "[" + std::to_string(i) + "]: expected a number";
            return false;
        }
        const double value = entry.get<double>();
        if (!std::isfinite(value) || std::abs(value) > calibration_request_max_abs_value) {
            error = std::string(key) + "[" + std::to_string(i) + "]: out of range";
            return false;
        }
        out.push_back(value);
    }
    return true;
}

bool validate_ascending_ramp(const Calib_Params& params, const char* label, std::string& error)
{
    if (!std::isfinite(params.start) || !std::isfinite(params.end) || !std::isfinite(params.step)) {
        error = std::string(label) + ": start, end and step must be finite";
        return false;
    }
    if (params.step <= 0.0) {
        error = std::string(label) + ": step must be greater than zero";
        return false;
    }
    if (params.end <= params.start) {
        error = std::string(label) + ": end must be greater than start";
        return false;
    }
    return true;
}

bool validate_temperature_ramp(const Calib_Params& params, std::string& error)
{
    if (!std::isfinite(params.start) || !std::isfinite(params.end) || !std::isfinite(params.step)) {
        error = "temperature: start, end and step must be finite";
        return false;
    }
    if (params.step <= 0.0) {
        error = "temperature: step must be greater than zero";
        return false;
    }
    // The same printer-independent range the temperature dialog enforces, which also bounds the
    // number of 5 C blocks and the belt tower's per-block loop.
    if (params.start > kCalibTempMax || params.end < kCalibTempMin || params.end > params.start - kCalibTempBlock) {
        error = "temperature: supported range is 155-500 C with start at least 5 C above end";
        return false;
    }
    return true;
}

// get_num_patterns() and the pressure advance line both derive ceil((end-start)/step + 1) and then use
// it as an int loop bound. Check the double against the ceiling before narrowing, so no cast overflow or
// unbounded loop can occur. validate_ascending_ramp has already established step > 0 and end > start.
bool derive_pa_step_count(const Calib_Params& params, std::size_t& count, std::string& error)
{
    const double span = params.end - params.start;
    if (!std::isfinite(span) || span <= 0.0) {
        error = "pressure advance: range is not finite";
        return false;
    }
    const double steps = span / params.step;
    if (!std::isfinite(steps)) {
        error = "pressure advance: range and step produce a non-finite step count";
        return false;
    }
    const double derived = std::ceil(steps + 1.0);
    if (!std::isfinite(derived) || derived < 1.0) {
        error = "pressure advance: range and step produce no finite test count";
        return false;
    }
    if (derived > static_cast<double>(calibration_request_max_pa_steps)) {
        error = "pressure advance range produces more than " + std::to_string(calibration_request_max_pa_steps) +
                " steps; increase step or reduce end-start";
        return false;
    }
    count = static_cast<std::size_t>(derived);
    return true;
}

// Plater::_calib_pa_pattern fills an empty speeds or accelerations list with one default value, so an
// empty list contributes one test, not zero. Division avoids overflowing either product.
bool validate_pa_pattern_workload(std::size_t speed_count, std::size_t acceleration_count, std::size_t steps_per_test, std::string& error)
{
    const std::size_t speeds        = speed_count == 0 ? 1 : speed_count;
    const std::size_t accelerations = acceleration_count == 0 ? 1 : acceleration_count;
    if (speeds > calibration_request_max_pa_pattern_tests / accelerations) {
        error = "pressure advance pattern exceeds the " + std::to_string(calibration_request_max_pa_pattern_tests) +
                "-test limit: " + std::to_string(speeds) + " speeds x " + std::to_string(accelerations) +
                " accelerations (empty lists count as one)";
        return false;
    }

    // Safe: the division check above keeps speeds * accelerations <= the test ceiling.
    const std::size_t tests = speeds * accelerations;
    const std::size_t steps = steps_per_test == 0 ? 1 : steps_per_test;
    if (steps > calibration_request_max_pa_pattern_iterations / tests) {
        error = "pressure advance pattern workload exceeds " + std::to_string(calibration_request_max_pa_pattern_iterations) +
                " pattern instances: " + std::to_string(tests) + " tests x " + std::to_string(steps) + " steps";
        return false;
    }
    return true;
}

bool validate_request_ranges(RequestKind kind, const Calib_Params& params, std::string& error)
{
    switch (kind) {
    case RequestKind::Temperature: return validate_temperature_ramp(params, error);
    case RequestKind::MaxVolumetric: return validate_ascending_ramp(params, "max volumetric speed", error);
    case RequestKind::PressureAdvance: {
        if (!validate_ascending_ramp(params, "pressure advance", error))
            return false;
        if (params.mode == CalibMode::Calib_PA_Line || params.mode == CalibMode::Calib_PA_Pattern) {
            std::size_t steps = 0;
            if (!derive_pa_step_count(params, steps, error))
                return false;
            if (params.mode == CalibMode::Calib_PA_Pattern &&
                !validate_pa_pattern_workload(params.speeds.size(), params.accelerations.size(), steps, error))
                return false;
        }
        return true;
    }
    case RequestKind::Retraction: return validate_ascending_ramp(params, "retraction", error);
    case RequestKind::Vfa: return validate_ascending_ramp(params, "vfa", error);
    case RequestKind::FlowRatio:
    case RequestKind::Cornering:
    case RequestKind::InputShapingFrequency:
    case RequestKind::InputShapingDamping: return true;
    }
    return true;
}

bool validate_resume_max(double value, double max_value, const char* field, std::string& error)
{
    if (value < 0.0 || value > max_value) {
        error = std::string(field) + " is outside the untrusted-resume safety range 0.." + std::to_string(max_value);
        return false;
    }
    return true;
}

bool validate_resume_list(const std::vector<double>& values, double max_value, const char* field, std::string& error)
{
    for (std::size_t i = 0; i < values.size(); ++i) {
        const std::string item = std::string(field) + "[" + std::to_string(i) + "]";
        if (!validate_resume_max(values[i], max_value, item.c_str(), error))
            return false;
    }
    return true;
}

// Plater::calib_retraction cuts at 1.4 + (end-start)/step mm, and GCode emits
// start + floor(max(0, z-0.4)) * step. The largest z index is ceil((end-start)/step), so the largest
// emitted length is start + ceil((end-start)/step) * step. For a huge/non-finite ratio use the safe
// algebraic upper bound end+step instead of multiplying an enormous ceil by a tiny step. The cut is
// independent of layer height/nozzle, so this bound needs no printer context.
bool validate_retraction_emitted_length(const Calib_Params& params, std::string& error)
{
    const double span  = params.end - params.start;
    const double ratio = span / params.step;
    double worst       = 0.0;
    if (!std::isfinite(ratio) || ratio > 1.0e12)
        worst = params.end + params.step;
    else
        worst = params.start + std::ceil(ratio) * params.step;

    if (!std::isfinite(worst) || worst > calibration_resume_max_retraction) {
        error = "retraction can emit up to " + std::to_string(worst) + " mm; untrusted-resume safety limit is " +
                std::to_string(calibration_resume_max_retraction) + " mm";
        return false;
    }
    return true;
}

// GCode::interpolate_value_across_layers does this in float:
//     lround(abs(end - start) / step) + 1
// and then stores the result in an int. Check exactly that float-derived count without doing the
// narrowing; a double-only check can miss a near-zero step that overflows float division.
bool validate_vfa_bands(const Calib_Params& params, std::string& error)
{
    const float start = static_cast<float>(params.start);
    const float end   = static_cast<float>(params.end);
    const float step  = static_cast<float>(params.step);
    if (!std::isfinite(start) || !std::isfinite(end) || !std::isfinite(step)) {
        error = "vfa: start, end and step must be finite in G-code float precision";
        return false;
    }
    if (step <= 0.0f) {
        error = "vfa: step is zero in G-code float precision";
        return false;
    }

    const float ratio = std::abs(end - start) / step;
    if (!std::isfinite(ratio) || ratio < 0.0f) {
        error = "vfa: range and step produce a non-finite band count";
        return false;
    }
    const double bands = std::round(static_cast<double>(ratio)) + 1.0;
    if (!std::isfinite(bands) || bands > static_cast<double>(calibration_resume_max_vfa_bands)) {
        error = "vfa range produces more than " + std::to_string(calibration_resume_max_vfa_bands) + " speed bands";
        return false;
    }
    return true;
}

bool read_slot_indexes(const json& object, Calib_Params& params, std::string& error)
{
    long long filament_index = 0;
    long long extruder_index = 0;
    if (!read_integer(object, "filament_index", filament_index, error))
        return false;
    if (!read_integer(object, "extruder_index", extruder_index, error))
        return false;
    if (filament_index < 0 || filament_index > calibration_recipe_max_slot_index) {
        error = "filament_index: must be between 0 and " + std::to_string(calibration_recipe_max_slot_index);
        return false;
    }
    if (extruder_index < 0 || extruder_index > calibration_recipe_max_slot_index) {
        error = "extruder_index: must be between 0 and " + std::to_string(calibration_recipe_max_slot_index);
        return false;
    }
    params.filament_id = static_cast<int>(filament_index);
    params.extruder_id = static_cast<int>(extruder_index);
    return true;
}

// The union of shaper_type_values() over Klipper, RepRapFirmware, Marlin 2 and the default flavor:
// InputShaperType values in PrintConfigDef::enum_values, excluding "Disable" as shaper_type_values()
// does. Empty is not produced by the GUI/MCP workflows and is rejected.
bool is_supported_shaper_token(std::string_view type)
{
    static constexpr std::string_view kSupported[] = {"Default", "MZV", "ZV",       "ZVD", "ZVDD",     "ZVDDD",
                                                      "EI",      "EI2", "2HUMP_EI", "EI3", "3HUMP_EI", "DAA"};
    for (const std::string_view supported : kSupported)
        if (type == supported)
            return true;
    return false;
}

bool read_shaper_type(const json& object, std::string& out, std::string& error)
{
    if (!read_string(object, "shaper_type", calibration_request_max_text_length, false, out, error))
        return false;
    if (!is_supported_shaper_token(out)) {
        error = "shaper_type: unsupported input shaper token";
        return false;
    }
    return true;
}

bool read_workflow_mode(const json& object, RequestKind kind, std::string& error)
{
    std::string mode;
    if (!read_string(object, "mode", calibration_request_max_text_length, false, mode, error))
        return false;
    const char* expected = workflow_mode_token(kind);
    if (expected == nullptr || mode != expected) {
        error = "mode: does not match the calibration id";
        return false;
    }
    return true;
}

bool read_test_model(const json& object, int last_allowed, int& out, std::string& error)
{
    long long value = 0;
    if (!read_integer(object, "test_model", value, error))
        return false;
    if (value < 0 || value > last_allowed) {
        error = "test_model: must be between 0 and " + std::to_string(last_allowed);
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

bool decode_fields(RequestKind kind, const json& parameters, CalibrationRequest& request, std::string& error)
{
    switch (kind) {
    case RequestKind::Temperature: {
        if (!reject_unknown_members(parameters,
                                    {"mode", "filament_index", "extruder_index", "start", "end", "step", "test_model",
                                     "nozzle_based_resize"},
                                    error))
            return false;
        if (!read_workflow_mode(parameters, kind, error))
            return false;
        request.params.mode = CalibMode::Calib_Temp_Tower;
        return read_slot_indexes(parameters, request.params, error) && read_number(parameters, "start", request.params.start, error) &&
               read_number(parameters, "end", request.params.end, error) && read_number(parameters, "step", request.params.step, error) &&
               read_test_model(parameters, 1, request.params.test_model, error) &&
               read_bool(parameters, "nozzle_based_resize", request.params.nozzle_based_resize, error);
    }
    case RequestKind::MaxVolumetric: {
        if (!reject_unknown_members(parameters, {"mode", "filament_index", "extruder_index", "start", "end", "step"}, error))
            return false;
        if (!read_workflow_mode(parameters, kind, error))
            return false;
        request.params.mode = CalibMode::Calib_Vol_speed_Tower;
        return read_slot_indexes(parameters, request.params, error) && read_number(parameters, "start", request.params.start, error) &&
               read_number(parameters, "end", request.params.end, error) && read_number(parameters, "step", request.params.step, error);
    }
    case RequestKind::PressureAdvance: {
        if (!reject_unknown_members(parameters,
                                    {"mode", "filament_index", "extruder_index", "start", "end", "step", "print_numbers", "accelerations",
                                     "speeds"},
                                    error))
            return false;
        std::string mode;
        if (!read_string(parameters, "mode", calibration_request_max_text_length, false, mode, error))
            return false;
        if (!pressure_advance_mode_from_token(mode, request.params.mode)) {
            error = "mode: unknown pressure advance mode \"" + mode + "\"";
            return false;
        }
        if (!read_slot_indexes(parameters, request.params, error) || !read_number(parameters, "start", request.params.start, error) ||
            !read_number(parameters, "end", request.params.end, error) || !read_number(parameters, "step", request.params.step, error) ||
            !read_bool(parameters, "print_numbers", request.params.print_numbers, error) ||
            !read_number_list(parameters, "accelerations", request.params.accelerations, error) ||
            !read_number_list(parameters, "speeds", request.params.speeds, error))
            return false;
        return true;
    }
    case RequestKind::FlowRatio: {
        if (!reject_unknown_members(parameters, {"mode", "is_linear", "pass", "infill_pattern", "filament_id", "extruder_id"}, error))
            return false;
        if (!read_workflow_mode(parameters, kind, error))
            return false;
        CalibrationFlowRatioRequest flow;
        if (!read_bool(parameters, "is_linear", flow.is_linear, error))
            return false;
        long long pass = 0;
        if (!read_integer(parameters, "pass", pass, error))
            return false;
        if (pass != 1 && pass != 2) {
            error = "pass: expected 1 or 2";
            return false;
        }
        flow.pass = static_cast<int>(pass);
        std::string pattern;
        if (!read_string(parameters, "infill_pattern", calibration_request_max_text_length, false, pattern, error))
            return false;
        if (!flow_pattern_from_token(pattern, flow.pattern)) {
            error = "infill_pattern: unsupported pattern \"" + pattern + "\"";
            return false;
        }
        long long filament_id = 0;
        if (!read_integer(parameters, "filament_id", filament_id, error))
            return false;
        if (filament_id < 0 || filament_id > calibration_recipe_max_slot_index) {
            error = "filament_id: must be between 0 and " + std::to_string(calibration_recipe_max_slot_index);
            return false;
        }
        long long extruder_id = 0;
        if (!read_integer(parameters, "extruder_id", extruder_id, error))
            return false;
        if (extruder_id < 0 || extruder_id > calibration_recipe_max_slot_index) {
            error = "extruder_id: must be between 0 and " + std::to_string(calibration_recipe_max_slot_index);
            return false;
        }
        flow.filament_id    = static_cast<int>(filament_id);
        flow.extruder_id    = static_cast<int>(extruder_id);
        request.params.mode = CalibMode::Calib_Flow_Rate;
        request.flow_ratio  = std::move(flow);
        return true;
    }
    case RequestKind::Retraction: {
        if (!reject_unknown_members(parameters, {"mode", "filament_index", "extruder_index", "start", "end", "step"}, error))
            return false;
        if (!read_workflow_mode(parameters, kind, error))
            return false;
        request.params.mode = CalibMode::Calib_Retraction_tower;
        return read_slot_indexes(parameters, request.params, error) && read_number(parameters, "start", request.params.start, error) &&
               read_number(parameters, "end", request.params.end, error) && read_number(parameters, "step", request.params.step, error);
    }
    case RequestKind::Cornering: {
        if (!reject_unknown_members(parameters, {"mode", "filament_index", "extruder_index", "start", "end", "test_model"}, error))
            return false;
        if (!read_workflow_mode(parameters, kind, error))
            return false;
        request.params.mode = CalibMode::Calib_Cornering;
        return read_slot_indexes(parameters, request.params, error) && read_number(parameters, "start", request.params.start, error) &&
               read_number(parameters, "end", request.params.end, error) &&
               read_test_model(parameters, 2, request.params.test_model, error);
    }
    case RequestKind::InputShapingFrequency: {
        if (!reject_unknown_members(parameters,
                                    {"mode", "filament_index", "extruder_index", "freq_start_x", "freq_end_x", "freq_start_y", "freq_end_y",
                                     "damping", "shaper_type", "test_model"},
                                    error))
            return false;
        if (!read_workflow_mode(parameters, kind, error))
            return false;
        request.params.mode = CalibMode::Calib_Input_shaping_freq;
        return read_slot_indexes(parameters, request.params, error) &&
               read_number(parameters, "freq_start_x", request.params.freqStartX, error) &&
               read_number(parameters, "freq_end_x", request.params.freqEndX, error) &&
               read_number(parameters, "freq_start_y", request.params.freqStartY, error) &&
               read_number(parameters, "freq_end_y", request.params.freqEndY, error) &&
               read_number(parameters, "damping", request.params.start, error) &&
               read_shaper_type(parameters, request.params.shaper_type, error) &&
               read_test_model(parameters, 1, request.params.test_model, error);
    }
    case RequestKind::InputShapingDamping: {
        if (!reject_unknown_members(parameters,
                                    {"mode", "filament_index", "extruder_index", "freq_start_x", "freq_start_y", "damping_start",
                                     "damping_end", "shaper_type", "test_model"},
                                    error))
            return false;
        if (!read_workflow_mode(parameters, kind, error))
            return false;
        request.params.mode = CalibMode::Calib_Input_shaping_damp;
        return read_slot_indexes(parameters, request.params, error) &&
               read_number(parameters, "freq_start_x", request.params.freqStartX, error) &&
               read_number(parameters, "freq_start_y", request.params.freqStartY, error) &&
               read_number(parameters, "damping_start", request.params.start, error) &&
               read_number(parameters, "damping_end", request.params.end, error) &&
               read_shaper_type(parameters, request.params.shaper_type, error) &&
               read_test_model(parameters, 1, request.params.test_model, error);
    }
    case RequestKind::Vfa: {
        if (!reject_unknown_members(parameters,
                                    {"mode", "filament_index", "extruder_index", "start", "end", "step", "vfa_layer_height",
                                     "nozzle_based_resize", "requested_end", "auto_adjust"},
                                    error))
            return false;
        if (!read_workflow_mode(parameters, kind, error))
            return false;
        request.params.mode = CalibMode::Calib_VFA_Tower;
        if (!read_slot_indexes(parameters, request.params, error) || !read_number(parameters, "start", request.params.start, error) ||
            !read_number(parameters, "end", request.params.end, error) || !read_number(parameters, "step", request.params.step, error) ||
            !read_number(parameters, "vfa_layer_height", request.params.vfa_layer_height, error) ||
            !read_bool(parameters, "nozzle_based_resize", request.params.nozzle_based_resize, error))
            return false;
        if (request.params.vfa_layer_height < 0) {
            error = "vfa_layer_height: must not be negative";
            return false;
        }

        CalibrationVfaRequest vfa;
        bool has_vfa = false;
        if (parameters.contains("requested_end")) {
            double requested_end = 0.0;
            if (!read_number(parameters, "requested_end", requested_end, error))
                return false;
            if (requested_end < 0.0) {
                error = "requested_end: must not be negative";
                return false;
            }
            vfa.requested_end = requested_end;
            has_vfa           = true;
        }
        if (parameters.contains("auto_adjust")) {
            bool auto_adjust = false;
            if (!read_bool(parameters, "auto_adjust", auto_adjust, error))
                return false;
            vfa.auto_adjust = auto_adjust;
            has_vfa         = true;
        }
        if (vfa.auto_adjust.value_or(false) && !vfa.requested_end) {
            error = "requested_end: required when auto_adjust is true";
            return false;
        }
        if (has_vfa)
            request.vfa = std::move(vfa);
        return true;
    }
    }
    return false;
}

} // namespace

bool is_supported_calibration_shaper_type(std::string_view type) { return is_supported_shaper_token(type); }

bool is_calibration_shaper_type_supported_for_printer(std::string_view shaper_type, const DynamicPrintConfig& printer)
{
    if (shaper_type.empty() || !is_supported_calibration_shaper_type(shaper_type))
        return false;

    // These are the calibration dialog/MCP selector's lists: input_shaper_types_for_flavor() in
    // src/slic3r/GUI/Tab.cpp, filtered by shaper_type_values() in src/slic3r/GUI/calib_dlg.cpp.
    // Unlike the general PrintConfig flavor list, the selector's RepRapFirmware list excludes ZV.
    std::vector<InputShaperType> offered;
    const auto* flavor = printer.option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");
    if (flavor != nullptr) {
        switch (flavor->value) {
        case GCodeFlavor::gcfKlipper:
            offered = {InputShaperType::Default, InputShaperType::ZV,        InputShaperType::MZV,        InputShaperType::ZVD,
                       InputShaperType::EI,      InputShaperType::TwoHumpEI, InputShaperType::ThreeHumpEI};
            break;
        case GCodeFlavor::gcfRepRapFirmware:
            offered = {InputShaperType::Default, InputShaperType::MZV, InputShaperType::ZVD, InputShaperType::ZVDD,
                       InputShaperType::ZVDDD,   InputShaperType::EI2, InputShaperType::EI3, InputShaperType::DAA};
            break;
        case GCodeFlavor::gcfMarlinFirmware: offered = {InputShaperType::ZV}; break;
        default:
            // The selector falls back to the first input_shaping_type enum value for flavors without
            // their own list, including Marlin < 2.1.2.
            offered = {InputShaperType::Default};
            break;
        }
    } else {
        offered = {InputShaperType::Default};
    }

    const t_config_enum_names& names = ConfigOptionEnum<InputShaperType>::get_enum_names();
    for (const InputShaperType type : offered) {
        const std::size_t index = static_cast<std::size_t>(type);
        if (index < names.size() && shaper_type == names[index])
            return true;
    }
    return false;
}

const char* calibration_request_status_name(CalibrationRequestStatus status)
{
    switch (status) {
    case CalibrationRequestStatus::Ok: return "ok";
    case CalibrationRequestStatus::UnknownId: return "unknown id";
    case CalibrationRequestStatus::Invalid: return "invalid";
    }
    return "unknown";
}

CalibrationRequestDecodeResult decode_calibration_request(std::string_view calibration_id, const nlohmann::json& parameters)
{
    CalibrationRequestDecodeResult result;
    result.status = CalibrationRequestStatus::Invalid;

    RequestKind kind;
    if (!request_kind_from_id(calibration_id, kind)) {
        result.status = CalibrationRequestStatus::UnknownId;
        result.error  = "unknown calibration id \"" + std::string(calibration_id) + "\"";
        return result;
    }
    if (!parameters.is_object()) {
        result.error = "parameters: expected a JSON object";
        return result;
    }
    if (parameters.size() > calibration_request_max_fields) {
        result.error = "parameters: more than " + std::to_string(calibration_request_max_fields) + " members";
        return result;
    }

    CalibrationRequest request;
    request.calibration_id = std::string(calibration_id);
    if (!decode_fields(kind, parameters, request, result.error))
        return result;
    if (!validate_request_ranges(kind, request.params, result.error))
        return result;

    result.request = std::move(request);
    result.status  = CalibrationRequestStatus::Ok;
    return result;
}

CalibrationRequestEncodeResult encode_calibration_request(const CalibrationRequest& request)
{
    CalibrationRequestEncodeResult result;
    result.status = CalibrationRequestStatus::Invalid;

    RequestKind kind;
    if (!request_kind_from_id(request.calibration_id, kind)) {
        result.status = CalibrationRequestStatus::UnknownId;
        result.error  = "unknown calibration id \"" + request.calibration_id + "\"";
        return result;
    }

    const bool flow_ratio = kind == RequestKind::FlowRatio;
    if (flow_ratio != request.flow_ratio.has_value()) {
        result.error = flow_ratio ? "flow ratio requires its flow fields" : "flow fields are only valid for the flow ratio id";
        return result;
    }
    if (kind != RequestKind::Vfa && request.vfa.has_value()) {
        result.error = "VFA fields are only valid for the vfa id";
        return result;
    }
    if (flow_ratio) {
        CalibMode mode;
        expected_mode(kind, mode);
        if (request.params.mode != mode) {
            result.error = std::string(request.calibration_id) + ": expected mode Calib_Flow_Rate";
            return result;
        }
    } else {
        if (kind == RequestKind::PressureAdvance) {
            if (pressure_advance_mode_token(request.params.mode) == nullptr) {
                result.error = "mode: not a pressure advance mode";
                return result;
            }
        } else {
            CalibMode mode;
            expected_mode(kind, mode);
            if (request.params.mode != mode) {
                result.error = std::string(request.calibration_id) + ": mode does not match the calibration id";
                return result;
            }
        }
        if (request.params.accelerations.size() > calibration_request_max_list_length ||
            request.params.speeds.size() > calibration_request_max_list_length) {
            result.error = "lists: more than " + std::to_string(calibration_request_max_list_length) + " entries";
            return result;
        }
        if (request.params.shaper_type.size() > calibration_request_max_text_length) {
            result.error = "shaper_type: exceeds " + std::to_string(calibration_request_max_text_length) + " bytes";
            return result;
        }
        if ((kind == RequestKind::InputShapingFrequency || kind == RequestKind::InputShapingDamping) &&
            !is_supported_shaper_token(request.params.shaper_type)) {
            result.error = "shaper_type: unsupported input shaper token";
            return result;
        }
    }

    if (!validate_request_ranges(kind, request.params, result.error))
        return result;

    nlohmann::json parameters = nlohmann::json::object();
    if (kind != RequestKind::PressureAdvance)
        parameters["mode"] = workflow_mode_token(kind);
    switch (kind) {
    case RequestKind::Temperature:
        parameters["filament_index"]      = request.params.filament_id;
        parameters["extruder_index"]      = request.params.extruder_id;
        parameters["start"]               = request.params.start;
        parameters["end"]                 = request.params.end;
        parameters["step"]                = request.params.step;
        parameters["test_model"]          = request.params.test_model;
        parameters["nozzle_based_resize"] = request.params.nozzle_based_resize;
        break;
    case RequestKind::MaxVolumetric:
        parameters["filament_index"] = request.params.filament_id;
        parameters["extruder_index"] = request.params.extruder_id;
        parameters["start"]          = request.params.start;
        parameters["end"]            = request.params.end;
        parameters["step"]           = request.params.step;
        break;
    case RequestKind::PressureAdvance:
        parameters["mode"]           = pressure_advance_mode_token(request.params.mode);
        parameters["filament_index"] = request.params.filament_id;
        parameters["extruder_index"] = request.params.extruder_id;
        parameters["start"]          = request.params.start;
        parameters["end"]            = request.params.end;
        parameters["step"]           = request.params.step;
        parameters["print_numbers"]  = request.params.print_numbers;
        parameters["accelerations"]  = make_number_list(request.params.accelerations);
        parameters["speeds"]         = make_number_list(request.params.speeds);
        break;
    case RequestKind::FlowRatio: {
        const char* pattern = flow_pattern_token(request.flow_ratio->pattern);
        if (pattern == nullptr) {
            result.error = "infill_pattern: unsupported pattern";
            return result;
        }
        parameters["is_linear"]      = request.flow_ratio->is_linear;
        parameters["pass"]           = request.flow_ratio->pass;
        parameters["infill_pattern"] = pattern;
        parameters["filament_id"]    = request.flow_ratio->filament_id;
        parameters["extruder_id"]    = request.flow_ratio->extruder_id;
        break;
    }
    case RequestKind::Retraction:
        parameters["filament_index"] = request.params.filament_id;
        parameters["extruder_index"] = request.params.extruder_id;
        parameters["start"]          = request.params.start;
        parameters["end"]            = request.params.end;
        parameters["step"]           = request.params.step;
        break;
    case RequestKind::Cornering:
        parameters["filament_index"] = request.params.filament_id;
        parameters["extruder_index"] = request.params.extruder_id;
        parameters["start"]          = request.params.start;
        parameters["end"]            = request.params.end;
        parameters["test_model"]     = request.params.test_model;
        break;
    case RequestKind::InputShapingFrequency:
        parameters["filament_index"] = request.params.filament_id;
        parameters["extruder_index"] = request.params.extruder_id;
        parameters["freq_start_x"]   = request.params.freqStartX;
        parameters["freq_end_x"]     = request.params.freqEndX;
        parameters["freq_start_y"]   = request.params.freqStartY;
        parameters["freq_end_y"]     = request.params.freqEndY;
        parameters["damping"]        = request.params.start;
        parameters["shaper_type"]    = request.params.shaper_type;
        parameters["test_model"]     = request.params.test_model;
        break;
    case RequestKind::InputShapingDamping:
        parameters["filament_index"] = request.params.filament_id;
        parameters["extruder_index"] = request.params.extruder_id;
        parameters["freq_start_x"]   = request.params.freqStartX;
        parameters["freq_start_y"]   = request.params.freqStartY;
        parameters["damping_start"]  = request.params.start;
        parameters["damping_end"]    = request.params.end;
        parameters["shaper_type"]    = request.params.shaper_type;
        parameters["test_model"]     = request.params.test_model;
        break;
    case RequestKind::Vfa:
        parameters["filament_index"]      = request.params.filament_id;
        parameters["extruder_index"]      = request.params.extruder_id;
        parameters["start"]               = request.params.start;
        parameters["end"]                 = request.params.end;
        parameters["step"]                = request.params.step;
        parameters["vfa_layer_height"]    = request.params.vfa_layer_height;
        parameters["nozzle_based_resize"] = request.params.nozzle_based_resize;
        if (request.vfa) {
            const bool has_requested_end = request.vfa->requested_end.has_value();
            const bool has_auto_adjust   = request.vfa->auto_adjust.has_value();
            if (!has_requested_end && !has_auto_adjust) {
                result.error = "vfa: requested_end or auto_adjust must be recorded";
                return result;
            }
            if (request.vfa->auto_adjust.value_or(false) && !has_requested_end) {
                result.error = "requested_end: required when auto_adjust is true";
                return result;
            }
            if (has_requested_end && *request.vfa->requested_end < 0.0) {
                result.error = "requested_end: must not be negative";
                return result;
            }
            if (has_requested_end)
                parameters["requested_end"] = *request.vfa->requested_end;
            if (has_auto_adjust)
                parameters["auto_adjust"] = *request.vfa->auto_adjust;
        }
        break;
    }

    // Decode the object that was just built, so encode cannot produce a payload that decode rejects.
    CalibrationRequestDecodeResult checked = decode_calibration_request(request.calibration_id, parameters);
    if (!checked.ok()) {
        result.status = checked.status;
        result.error  = std::move(checked.error);
        return result;
    }

    result.parameters = std::move(parameters);
    result.status     = CalibrationRequestStatus::Ok;
    return result;
}

CalibrationResumeValidationResult validate_calibration_request_for_resume(const CalibrationRequest& request)
{
    CalibrationResumeValidationResult result;
    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    if (!encoded.ok()) {
        result.status = encoded.status;
        result.error  = encoded.error;
        return result;
    }

    RequestKind kind;
    if (!request_kind_from_id(request.calibration_id, kind)) {
        result.status = CalibrationRequestStatus::UnknownId;
        result.error  = "unknown calibration id \"" + request.calibration_id + "\"";
        return result;
    }

    const Calib_Params& params = request.params;
    switch (kind) {
    case RequestKind::PressureAdvance:
        if (!validate_resume_max(params.start, calibration_resume_max_pa_value, "pressure advance start", result.error) ||
            !validate_resume_max(params.end, calibration_resume_max_pa_value, "pressure advance end", result.error) ||
            !validate_resume_max(params.step, calibration_resume_max_pa_value, "pressure advance step", result.error) ||
            !validate_resume_list(params.accelerations, calibration_resume_max_pa_acceleration, "pressure advance accelerations",
                                  result.error) ||
            !validate_resume_list(params.speeds, calibration_resume_max_pa_speed, "pressure advance speeds", result.error))
            return result;
        break;
    case RequestKind::MaxVolumetric:
        if (!validate_resume_max(params.start, calibration_resume_max_volumetric_speed, "max volumetric start", result.error) ||
            !validate_resume_max(params.end, calibration_resume_max_volumetric_speed, "max volumetric end", result.error) ||
            !validate_resume_max(params.step, calibration_resume_max_volumetric_speed, "max volumetric step", result.error))
            return result;
        break;
    case RequestKind::Retraction:
        if (!validate_resume_max(params.start, calibration_resume_max_retraction, "retraction start", result.error) ||
            !validate_resume_max(params.end, calibration_resume_max_retraction, "retraction end", result.error) ||
            !validate_resume_max(params.step, calibration_resume_max_retraction, "retraction step", result.error))
            return result;
        if (!validate_retraction_emitted_length(params, result.error))
            return result;
        break;
    case RequestKind::Vfa:
        if (!validate_resume_max(params.start, calibration_resume_max_vfa_speed, "vfa start", result.error) ||
            !validate_resume_max(params.end, calibration_resume_max_vfa_speed, "vfa end", result.error) ||
            !validate_resume_max(params.step, calibration_resume_max_vfa_speed, "vfa step", result.error) ||
            !validate_resume_max(params.vfa_layer_height, calibration_resume_max_vfa_layer_height, "vfa layer height", result.error))
            return result;
        if (request.vfa && request.vfa->requested_end &&
            !validate_resume_max(*request.vfa->requested_end, calibration_resume_max_vfa_speed, "vfa requested end", result.error))
            return result;
        if (!validate_vfa_bands(params, result.error))
            return result;
        break;
    case RequestKind::InputShapingFrequency:
        if (!validate_resume_max(params.freqStartX, calibration_resume_max_input_frequency, "input shaping freq start X", result.error) ||
            !validate_resume_max(params.freqEndX, calibration_resume_max_input_frequency, "input shaping freq end X", result.error) ||
            !validate_resume_max(params.freqStartY, calibration_resume_max_input_frequency, "input shaping freq start Y", result.error) ||
            !validate_resume_max(params.freqEndY, calibration_resume_max_input_frequency, "input shaping freq end Y", result.error) ||
            !validate_resume_max(params.start, calibration_resume_max_damping, "input shaping damping", result.error))
            return result;
        break;
    case RequestKind::InputShapingDamping:
        if (!validate_resume_max(params.freqStartX, calibration_resume_max_input_frequency, "input shaping freq X", result.error) ||
            !validate_resume_max(params.freqStartY, calibration_resume_max_input_frequency, "input shaping freq Y", result.error) ||
            !validate_resume_max(params.start, calibration_resume_max_damping, "input shaping damping start", result.error) ||
            !validate_resume_max(params.end, calibration_resume_max_damping, "input shaping damping end", result.error))
            return result;
        break;
    case RequestKind::Cornering:
        if (!validate_resume_max(params.start, calibration_resume_max_cornering, "cornering start", result.error) ||
            !validate_resume_max(params.end, calibration_resume_max_cornering, "cornering end", result.error))
            return result;
        break;
    case RequestKind::Temperature:
    case RequestKind::FlowRatio: break;
    }

    result.status = CalibrationRequestStatus::Ok;
    return result;
}

CalibParamsError check_calibration_request(const CalibrationRequest& request, const DynamicPrintConfig& printer)
{ return check_calib_params(request.params, printer); }

} // namespace Slic3r
