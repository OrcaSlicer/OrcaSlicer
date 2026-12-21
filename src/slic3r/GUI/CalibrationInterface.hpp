#pragma once

#include "libslic3r/calib.hpp"

#include "slic3r/GUI/Operations/Outcome.hpp"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <wx/gdicmn.h>

class wxDialog;
class wxWindow;
template<class T> class wxWeakRef;

namespace Slic3r {

class DynamicPrintConfig;
class MachineObject;

namespace GUI {

class CalibrationWizard;
class Plater;

struct CalibrationEntry;
// A retained reference to one registry entry. A handle keeps the entry and its Calibration alive after
// the entry is removed, so a session or an in-flight dispatch can keep using what it resolved.
using CalibrationEntryHandle = std::shared_ptr<const CalibrationEntry>;

// Borrowed activation values for the AMS extrusion calibration. `ams_filament_id` unset preserves
// the dialog's cached filament value; an empty string clears it explicitly.
struct AmsCalibrationContext
{
    int                        ams_id{0};
    int                        tray_id{0};
    std::optional<std::string> ams_filament_id;
    wxPoint                    screen_position;
};

// How a calibration's UI is kept across activations. A Cached dialog is reused from the host's
// slot until the host destroys it; a Fresh one is created and destroyed for each activation.
enum class CalibrationSessionLifetime {
    Fresh,
    Cached
};

// The result of a calibration's step in the host preparation pipeline.
enum class CalibrationPrepareOutcome {
    Cancelled,
    Failed,
    Prepared
};

// Shared identity of a calibration the registry can discover. Project and printer-connected
// calibrations have separate workflow interfaces below.
class Calibration
{
public:
    virtual ~Calibration() = default;

    // Stable namespaced identity, independent of the display label and the UI language.
    virtual std::string_view id() const = 0;
    // Stable owner identity; kBuiltinCalibrationProvider for Orca's built-ins.
    virtual std::string_view provider() const = 0;
};

// A project calibration the host can discover, ask for defaults, validate, prepare and activate.
// The registry holds Orca's built-ins and accepts further registrations at runtime.
class ProjectCalibration : public Calibration
{
public:
    // Whether this calibration prepares `mode`. Pressure advance owns its three modes; every other
    // built-in owns one.
    virtual bool supports_mode(CalibMode mode) const = 0;

    // The values its dialog opens with for `mode` and `printer`. `bowden` selects the pressure
    // advance defaults; the other modes ignore it.
    virtual Calib_Params default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden = false) const = 0;

    // The first rule its dialog would reject for `params` on `printer`.
    virtual CalibParamsError check(const Calib_Params& params, const DynamicPrintConfig& printer) const = 0;

    // Hands validated parameters to the calibration's preparation with the caller's prompts
    // unchanged. Preparation is the mutation step: it replaces the project with the test and may
    // change presets and print state. Callers validate their parameters before this call.
    virtual CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const = 0;

    // Opens the calibration's UI for the registry entry that selected it. Its lifetime decides whether
    // the host reuses `cached_dialog`, the host-owned slot, which may be null; the implementation must
    // not outlive that slot. The handle keeps the entry alive while its UI runs. Returns false when
    // there is no UI or the host context is missing.
    virtual bool open_ui(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry,
                         wxWeakRef<wxDialog>* cached_dialog) const = 0;
};

// One printer-connected workflow facet. Unlike a project calibration, its UI is a persistent page
// hosted by CalibrationPanel, and the page keeps printer selection, polling and result handling.
class PrinterCalibration : public Calibration
{
public:
    // Builds a non-null wizard page parented to `parent`; wxWidgets owns the page through its parent.
    virtual CalibrationWizard* create_page(wxWindow* parent) const = 0;
};

// One printer-connected modal workflow. The host caches the dialog and updates it while the printer
// is shown; activation passes the current machine and, for extrusion, the selected AMS slot context.
class DeviceCalibration : public Calibration
{
public:
    // Builds the workflow's dialog parented to `parent`, or null when it has no UI.
    virtual wxDialog* create_dialog(wxWindow* parent) const = 0;

    // Refreshes `dialog` for `machine`.
    virtual void update_dialog(wxDialog& dialog, Slic3r::MachineObject* machine) const = 0;

    // Shows `dialog` for an activation on `machine`. Hardware ignores the AMS context; extrusion
    // requires a populated context. Returns false when the activation cannot be shown.
    virtual bool show_dialog(wxDialog& dialog, Slic3r::MachineObject* machine,
                             const AmsCalibrationContext* ams) const = 0;
};

}} // namespace Slic3r::GUI
