#pragma once

#include "libslic3r/calib.hpp"

#include "slic3r/GUI/Operations/Outcome.hpp"

#include <string>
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

// One calibration the host can discover, ask for defaults, validate, prepare and activate.
// A Calibration supplies its stable identity, parameter rules, preparation method and UI.
// The registry holds Orca's built-ins and accepts further registrations at runtime. Python calibration
// plugins implement this interface too; the plugin bridge registers an identity-resolving adapter for
// each enabled capability, so the registry never owns the capability itself.
class Calibration
{
public:
    virtual ~Calibration() = default;

    // Stable namespaced identity, independent of the display label and the UI language.
    virtual std::string id() const = 0;
    // Stable owner identity; kBuiltinCalibrationProvider for Orca's built-ins.
    virtual std::string provider() const = 0;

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
    // and may change presets and print state. Callers validate their parameters before this call.
    virtual CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const = 0;

    // Opens the calibration's UI. `cached_dialog` is the host-owned slot for a Cached lifetime and
    // may be null; the implementation must not outlive that slot. Returns false when there is no UI
    // or the host context is missing.
    virtual bool open_ui(wxWindow* parent, Plater* plater, CalibrationSessionLifetime lifetime,
                         wxWeakRef<wxDialog>* cached_dialog) const = 0;
};

}} // namespace Slic3r::GUI
