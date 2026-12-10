#pragma once

#include "slic3r/GUI/CalibrationInterface.hpp"

#include <functional>
#include <libslic3r/calib.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class wxDialog;
class wxWindow;
template<class T> class wxWeakRef;

namespace Slic3r { namespace GUI {

class Plater;

// Calibration wizard identity, shared by MainFrame::run_calibration and the Speed Dial command runners.
enum class CalibKind : int {
    Temperature,
    MaxVolumetric,
    PressureAdvance,
    FlowRatio,
    Retraction,
    Cornering,
    InputShapingFreq,
    InputShapingDamp,
    VFA,
    // Printer-connected wizards hosted as pages by CalibrationPanel; not menu entries.
    PressureAdvancePage,
    FlowRatePage
};

// The provider identity of Orca's built-in desktop calibration descriptors. Orca's built-ins all use
// this value; a future provider would use its own identity, but no plugin registration exists yet.
inline constexpr const char* kBuiltinCalibrationProvider = "orca";

// Printer-connected wizards live as persistent pages of CalibrationPanel, not as dialogs. The target
// names the page a hosted registry entry builds; page order comes from the registry order.
enum class CalibrationHostedPage { PressureAdvance, FlowRate };

// One built-in calibration descriptor. A desktop entry's id and provider must match its Calibration
// object; the object owns defaults, check, preparation and activation. The registry holds only
// calibrations, not external links such as the calibration guide.
struct CalibrationEntry
{
    using DialogFactory = wxDialog* (*)(wxWindow* parent, Plater* plater);

    std::string id;
    std::string provider;                 // stable owner identity; kBuiltinCalibrationProvider for built-ins
    const char* menu_label{nullptr};      // L("..."), translated when the menu is built; dialog entries only
    const char* tooltip{nullptr};         // L("...")
    const char* menubar_tooltip{nullptr}; // optional L("...") override for the native menu bar
    const char* submenu{nullptr};         // optional L("...") group label
    std::optional<CalibKind> kind;
    bool requires_plater{false};
    CalibrationSessionLifetime lifetime{CalibrationSessionLifetime::Fresh};
    // Descriptor metadata retained for existing consumers. The Calibration object's open_ui is the
    // activation route, so this factory is not required when calibration is set.
    DialogFactory create_dialog{nullptr};
    std::optional<CalibrationHostedPage> hosted_page;
    // The object that carries this entry's defaults, check, preparation and UI. Null for a hosted
    // printer page, which is not a desktop calibration request.
    std::shared_ptr<const Calibration> calibration;
};

// One activation of a built-in calibration. The session is short-lived and only identifies the target;
// the host keeps the existing dialog or panel page, its lifetime, polling and result handling.
enum class CalibrationSessionTarget { Dialog, HostedPage };

struct CalibrationSession
{
    const CalibrationEntry* entry{nullptr};
    CalibrationSessionTarget target{CalibrationSessionTarget::Dialog};

    bool valid() const { return entry != nullptr; }
};

// The UI owner supplies only the activation it supports. Exactly one callback is used for a session:
// activate_dialog for modal desktop wizards, activate_page for CalibrationPanel's persistent pages.
struct CalibrationSessionHost
{
    std::function<bool(const CalibrationSession&)> activate_dialog;
    std::function<bool(const CalibrationSession&)> activate_page;
};

// The built-in calibrations: menu wizards in menu order, then the hosted printer-wizard pages in panel
// order. Registration refuses an entry whose id (or wizard kind) is already present, so a duplicate
// never replaces or shadows an existing calibration.
class CalibrationRegistry
{
public:
    // Returns false and leaves the registry unchanged when a required field is missing, when the
    // entry's id/provider disagree with its Calibration object, or when the id or wizard kind is
    // already registered. A desktop entry needs a Calibration, not a dialog factory.
    bool add(CalibrationEntry entry);

    const CalibrationEntry* find(const std::string& id) const;
    const CalibrationEntry* find(CalibKind kind) const;
    // The entry whose Calibration supports `mode`, or null when no entry does.
    const CalibrationEntry* find(CalibMode mode) const;
    const std::vector<CalibrationEntry>& entries() const { return m_entries; }
    // The hosted printer-wizard pages, in the order CalibrationPanel must add them.
    std::vector<const CalibrationEntry*> hosted_pages() const;

private:
    std::vector<CalibrationEntry> m_entries;
};

// The built-in desktop calibrations, built once on first use.
const CalibrationRegistry& calibration_registry();

// The registered calibration with this exact stable id, or null. Only desktop entries carry one.
const Calibration* find_calibration(std::string_view id);
// The registered calibration that prepares `mode`, or null.
const Calibration* find_calibration(CalibMode mode);

// The registered calibration's dialog defaults and parameter check, with the library's mode rules as
// the fallback when no entry claims the mode. These are the routes the GUI dialogs and MCP use.
Calib_Params calibration_default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden = false);
CalibParamsError check_calibration_params(const Calib_Params& params, const DynamicPrintConfig& printer);

// Resolves one built-in calibration invocation. Returns nothing when no registry entry has `kind`.
std::optional<CalibrationSession> find_calibration_session(CalibKind kind);

// Activates a resolved session through the host callback for its target. The host owns UI placement,
// lifetime, device polling and result handling. Returns false for an unknown session, a missing host
// callback, or a host that refused the activation.
bool activate_calibration_session(CalibKind kind, const CalibrationSessionHost& host);

// Runs the dialog wizard `kind` names. A Cached entry reuses the dialog in `cached_dialog` when the
// owner supplies a slot; a Fresh entry, or a call without a slot, creates and destroys a dialog. The
// cache is a weak reference owned by the caller, never by the registry, so it cannot dangle after the
// owner (MainFrame) is destroyed. Returns false when the registry has no such dialog wizard, or when the
// wizard needs a Plater and `plater` is null.
bool run_calibration_wizard(CalibKind kind, wxWindow* parent, Plater* plater, wxWeakRef<wxDialog>* cached_dialog = nullptr);

}} // namespace Slic3r::GUI
