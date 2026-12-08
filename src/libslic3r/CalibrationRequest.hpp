#pragma once

#include "PrintConfig.hpp"
#include "calib.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace Slic3r {

// Stable ids of the built-in desktop calibrations. They mirror the ids in
// src/slic3r/GUI/CalibrationRegistry.cpp; libslic3r cannot include the GUI registry, so keep the two
// lists in step. The id alone selects the parameter schema; a mode name is additional data only where
// one id covers several modes (pressure advance).
inline constexpr const char* kCalibrationRequestProvider         = "orca";
inline constexpr const char* kCalibrationIdTemperature           = "orca.calibration.temperature";
inline constexpr const char* kCalibrationIdMaxVolumetric         = "orca.calibration.max_volumetric";
inline constexpr const char* kCalibrationIdPressureAdvance       = "orca.calibration.pressure_advance";
inline constexpr const char* kCalibrationIdFlowRatio             = "orca.calibration.flow_ratio";
inline constexpr const char* kCalibrationIdRetraction            = "orca.calibration.retraction";
inline constexpr const char* kCalibrationIdCornering             = "orca.calibration.cornering";
inline constexpr const char* kCalibrationIdInputShapingFrequency = "orca.calibration.input_shaping.frequency";
inline constexpr const char* kCalibrationIdInputShapingDamping   = "orca.calibration.input_shaping.damping";
inline constexpr const char* kCalibrationIdVfa                   = "orca.calibration.vfa";

// Bounds of the typed parameter payload. The recipe layer already bounds the whole document; these
// keep a payload decoded on its own small, and reject values that cannot describe a real request.
inline constexpr std::size_t calibration_request_max_fields      = 32;
inline constexpr std::size_t calibration_request_max_list_length = 1024;
inline constexpr std::size_t calibration_request_max_text_length = 256;
inline constexpr double calibration_request_max_abs_value        = 1.0e9;

// One PA-pattern test object is arranged per speed x acceleration pair. Orca's adaptive pressure
// advance guide tops out at 5 accelerations x 4 speeds = 20 tests for high-acceleration printers;
// 64 keeps that with headroom while refusing a 1024 x 1024 recipe that would arrange over a million
// objects. An empty list counts as one because Plater::_calib_pa_pattern fills it with a default.
inline constexpr std::size_t calibration_request_max_pa_pattern_tests = 64;

// get_num_patterns() derives one PA step per (end-start)/step and draws each on every layer.
// Direct-drive defaults produce 17 steps; the recommended 0.05 / 0.001 pattern produces 51, and the
// widest practical patterns stay under 256. Bound the derived count before converting it to int.
inline constexpr std::size_t calibration_request_max_pa_steps = 256;

// Total pattern instances across every speed/acceleration test. The documented 20-test worst case at
// 51 steps is 1020; 4096 leaves room for larger practical batches without permitting millions of
// draw operations.
inline constexpr std::size_t calibration_request_max_pa_pattern_iterations = 4096;

// Untrusted-resume safety ceilings. These are deliberately generous multiples of real FFF practice,
// not the manual GUI/MCP input policy; only validate_calibration_request_for_resume() uses them.
// Typical values and the reason for each ceiling:
//  - pressure advance <= 10 mm: manual defaults are 0.1/1.0, even Bowden tests stay near 1.
//  - PA acceleration <= 100,000 mm/s2: above typical machine maxima, far below destructive commands.
//  - PA speed <= 2,000 mm/s: practical outer-wall tests are below 500.
//  - max volumetric speed <= 1,000 mm3/s: practical filament limits are below 100.
//  - retraction start/end/step <= 100 mm and the tower's derived emitted length <= 100 mm:
//    typical limits are <=10, so this leaves 10x headroom.
//  - VFA speed <= 2,000 mm/s and layer height <= 10 mm: practical towers are 40-200 mm/s and <=1 mm.
//  - input shaping frequency <= 500 Hz and damping <= 1: the same range check_calib_params() uses.
//  - cornering <= 100 mm/s jerk: the largest classic-jerk end; junction-deviation printers are
//    tightened further by check_calibration_request() with the printer config.
inline constexpr double calibration_resume_max_pa_value         = 10.0;
inline constexpr double calibration_resume_max_pa_acceleration  = 100000.0;
inline constexpr double calibration_resume_max_pa_speed         = 2000.0;
inline constexpr double calibration_resume_max_volumetric_speed = 1000.0;
inline constexpr double calibration_resume_max_retraction       = 100.0;
inline constexpr double calibration_resume_max_vfa_speed        = 2000.0;
inline constexpr double calibration_resume_max_vfa_layer_height = 10.0;
// GCode::interpolate_value_across_layers computes lround(|end-start|/step)+1 in float and then
// narrows it to int. The default VFA tower has 17 bands; a 1 mm/s step across 40-200 mm/s has 161.
// 256 bands (1280 mm of 5 mm blocks, 6400 printed layers) is far beyond practical use and keeps the
// downstream float division and int conversion bounded.
inline constexpr std::size_t calibration_resume_max_vfa_bands  = 256;
inline constexpr double calibration_resume_max_input_frequency = 500.0;
inline constexpr double calibration_resume_max_damping         = 1.0;
inline constexpr double calibration_resume_max_cornering       = 100.0;

// True for the exact `shaper_type` tokens the desktop calibration dialogs and the MCP calibration
// tool accept through shaper_type_values() for any firmware flavor. Empty is not produced by those
// workflows and is rejected; "Disable" is filtered out by shaper_type_values(). This is a safety
// boundary: GCodeWriter inserts the token into firmware commands verbatim.
bool is_supported_calibration_shaper_type(std::string_view type);

// True when the selected printer's firmware offers `shaper_type` in the calibration dialog/MCP
// selector: the exact input_shaper_types_for_flavor() lists after shaper_type_values() filters
// "Disable", with "Default" as the fallback when a flavor has no list. This mirrors the selector,
// including RepRapFirmware excluding ZV; the token is never replaced with another one. Empty is
// rejected because the GUI/MCP workflows always set a selected shaper.
bool is_calibration_shaper_type_supported_for_printer(std::string_view shaper_type, const DynamicPrintConfig& printer);

// Flow ratio's inputs. Unlike the other built-in tests it identifies its 0-based filament and extruder
// directly, which is what Plater::calib_flowrate takes. For this id, `Calib_Params` carries only the
// mode; these fields are the filament and extruder identity.
struct CalibrationFlowRatioRequest
{
    bool is_linear        = false;
    int pass              = 1;
    InfillPattern pattern = ipArchimedeanChords;
    int filament_id       = 0;
    int extruder_id       = 0;
};

// VFA input kept alongside the resolved Calib_Params. `requested_end` is the end speed the user asked
// for before auto-adjust could lower Calib_Params::end; `auto_adjust` is the user's choice, including
// an explicit false. Both are optional so requests that never recorded them, including saved requests
// from before these fields existed, still encode and decode; a present vfa must record at least one of
// them. A recorded `auto_adjust == true` requires `requested_end`, otherwise the requested value would
// already have been lost.
struct CalibrationVfaRequest
{
    std::optional<double> requested_end;
    std::optional<bool> auto_adjust;
};

// One invocation of a built-in desktop calibration. `params` carries Calib_Params unchanged, including
// the mode that distinguishes the three pressure advance tests. `flow_ratio` is present for the flow
// ratio id and absent for every other id; `vfa` records VFA's requested end and auto-adjust choice when
// the workflow has them and is absent otherwise. Decode never fills in a missing workflow, defaults an
// absent VFA choice, or substitutes one mode for another.
struct CalibrationRequest
{
    std::string calibration_id;
    Calib_Params params;
    std::optional<CalibrationFlowRatioRequest> flow_ratio;
    std::optional<CalibrationVfaRequest> vfa;
};

enum class CalibrationRequestStatus {
    Ok,
    // The id is not one of the nine built-in desktop calibration ids.
    UnknownId,
    // The id is known but the parameters do not match its schema, types, enums or bounds.
    Invalid,
};

const char* calibration_request_status_name(CalibrationRequestStatus status);

struct CalibrationRequestEncodeResult
{
    CalibrationRequestStatus status = CalibrationRequestStatus::Invalid;
    std::string error;
    // Meaningful only when status is Ok. This is the calibration-specific `parameters` object of a
    // CalibrationRecipe; it does not include the recipe envelope.
    nlohmann::json parameters = nlohmann::json::object();

    bool ok() const { return status == CalibrationRequestStatus::Ok; }
};

struct CalibrationRequestDecodeResult
{
    CalibrationRequestStatus status = CalibrationRequestStatus::Invalid;
    std::string error;
    // Meaningful only when status is Ok. No partial request is exposed on failure.
    CalibrationRequest request;

    bool ok() const { return status == CalibrationRequestStatus::Ok; }
};

// Encode a request into the calibration-specific parameter object. The id, mode and the presence of
// flow_ratio are checked, then the produced object is decoded again so encode and decode enforce the
// same schema. VFA's requested_end and auto_adjust are written only when recorded, so a VFA request
// without them remains compatible with payloads saved before those fields existed. Every payload
// carries a stable `mode` discriminator: "line", "pattern" or "tower" for pressure advance, and
// "temperature", "max_volumetric", "flow_ratio", "retraction", "cornering", "input_shaping.frequency",
// "input_shaping.damping" or "vfa" for the other ids. Unsupported enums (an InfillPattern other than
// the two the desktop dialog offers, a non-pressure-advance mode under the pressure advance id, and so
// on) are rejected, never mapped to a nearby value.
CalibrationRequestEncodeResult encode_calibration_request(const CalibrationRequest& request);

// Decode a calibration-specific parameter object for one exact stable id. The object is strict: unknown
// members, missing members, wrong JSON types, non-finite numbers and out-of-bound values fail instead of
// falling back to defaults. The recipe envelope and its generic JSON limits are handled by
// CalibrationRecipe; this function only interprets `parameters`.
CalibrationRequestDecodeResult decode_calibration_request(std::string_view calibration_id, const nlohmann::json& parameters);

struct CalibrationResumeValidationResult
{
    CalibrationRequestStatus status = CalibrationRequestStatus::Invalid;
    std::string error;

    bool ok() const { return status == CalibrationRequestStatus::Ok; }
};

// Stricter, printer-independent safety validation for a request decoded from an untrusted saved
// recipe before resuming or preparing it. It rejects, never clamps, so the workflow owner can show the
// values and the error to the user. Regular encode/decode keep the manual GUI/MCP policy; this API is
// the additional boundary for recipes whose provenance is not trusted. Call it after decode and
// before any project/preset mutation. Printer-specific ranges still use check_calibration_request().
CalibrationResumeValidationResult validate_calibration_request_for_resume(const CalibrationRequest& request);

// Host step: the printer-dependent ranges the desktop dialogs check with check_calib_params(). The
// codec validates structure only; call this after a successful encode/decode once the printer context
// is known. This function does not execute the calibration.
CalibParamsError check_calibration_request(const CalibrationRequest& request, const DynamicPrintConfig& printer);

} // namespace Slic3r
