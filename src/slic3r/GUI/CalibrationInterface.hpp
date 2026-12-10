#pragma once

#include "libslic3r/calib.hpp"

#include "slic3r/GUI/Operations/Outcome.hpp"

#include <string_view>

class wxDialog;
class wxWindow;
template<class T> class wxWeakRef;

namespace Slic3r {

class DynamicPrintConfig;

namespace GUI {

class Plater;

// How a calibration's UI is kept across activations. A Cached dialog is reused from the host's
// slot until the host destroys it; a Fresh one is created and destroyed for each activation.
enum class CalibrationSessionLifetime {
    Fresh,
    Cached
};

// The result of a calibration's step in the host preparation pipeline. It mirrors
// Plater::CalibrationOutcome, which each built-in maps from its existing preparation method.
enum class CalibrationPrepareOutcome {
    Cancelled,
    Failed,
    Prepared
};

// One calibration the host can discover, ask for defaults, validate, prepare and activate. The
// host coordinator (prepare_calibration) owns the validation order, prompts and recipe recording;
// a Calibration supplies its stable identity, its parameter rules, the step that hands validated
// Calib_Params to the existing Plater method, and its UI. This is currently the seam for Orca's
// built-ins only: registry construction is a fixed built-in table, the request codec and resume
// validation accept only built-in ids, and no plugin registration or Python bridge exists.
class Calibration
{
public:
    virtual ~Calibration() = default;

    // Stable namespaced identity, independent of the display label and the UI language.
    virtual std::string_view id() const = 0;
    // Stable owner identity; kBuiltinCalibrationProvider for Orca's built-ins.
    virtual std::string_view provider() const = 0;

    // Whether this calibration prepares `mode`. Pressure advance owns its three modes; every other
    // built-in owns one.
    virtual bool supports_mode(CalibMode mode) const = 0;

    // The values its dialog opens with for `mode` and `printer`. `bowden` selects the pressure
    // advance defaults; the other modes ignore it.
    virtual Calib_Params default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden = false) const = 0;

    // The first rule its dialog would reject for `params` on `printer`.
    virtual CalibParamsError check(const Calib_Params& params, const DynamicPrintConfig& printer) const = 0;

    // Hands validated parameters to the existing Plater preparation method with the caller's
    // prompts unchanged. That method is the mutation step: it replaces the project with the test
    // and may change presets and print state. The host has already validated the request and
    // coordinates the prompts and recipe recording around this call.
    virtual CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const = 0;

    // Opens the calibration's UI. `cached_dialog` is the host-owned slot for a Cached lifetime and
    // may be null; the implementation must not outlive that slot. Returns false when there is no UI
    // or the host context is missing.
    virtual bool open_ui(wxWindow* parent, Plater* plater, CalibrationSessionLifetime lifetime,
                         wxWeakRef<wxDialog>* cached_dialog) const = 0;
};

}} // namespace Slic3r::GUI
