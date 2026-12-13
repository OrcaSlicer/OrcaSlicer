#pragma once

#include "slic3r/GUI/CalibrationInterface.hpp"

#include <cstdint>
#include <functional>
#include <libslic3r/calib.hpp>
#include <list>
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

// The provider identity of Orca's built-in desktop calibration descriptors. Orca's built-ins all use
// this value; a provider registering at runtime uses its own identity. A Python calibration plugin's
// provider is its plugin key; the plugin bridge registers it here through an adapter that resolves
// the live capability instead of retaining it.
inline constexpr const char* kBuiltinCalibrationProvider = "orca";

// Printer-connected wizards live as persistent pages of CalibrationPanel, not as dialogs. The target
// names the page a hosted registry entry builds; page order comes from the registry order.
enum class CalibrationHostedPage { PressureAdvance, FlowRate };

// One calibration descriptor. A desktop entry's id and provider must match its Calibration object;
// the object owns defaults, check, preparation and activation. The registry holds only calibrations,
// not external links such as the calibration guide. Every string is owned by the entry, so an entry
// built at runtime can release the strings it was constructed from.
struct CalibrationEntry
{
    using DialogFactory = wxDialog* (*)(wxWindow* parent, Plater* plater);

    std::string id;
    std::string provider;           // stable owner identity; kBuiltinCalibrationProvider for built-ins
    std::string menu_label;         // translation key, or literal text when translate_metadata is false
    std::string tooltip;            // translation key, or literal text when translate_metadata is false
    std::string menubar_tooltip;    // optional translation-key override for the native menu bar
    std::string submenu;            // optional L("...") group label
    // Optional menu group. Adjacent desktop entries with different groups are separated in the menu,
    // so a runtime provider keeps its entries in their own block. Entries with an empty group share
    // one group, which the built-ins use.
    std::string menu_group;
    // True when the strings above are translation keys the menu looks up when it is built. A provider
    // that supplies already-localized text, such as a Python plugin label, sets this false; the menu
    // then shows the text verbatim as UTF-8 and escapes menu ampersands itself.
    bool        translate_metadata{true};
    bool        requires_plater{false};
    CalibrationSessionLifetime lifetime{CalibrationSessionLifetime::Fresh};
    // Descriptor metadata retained for existing consumers. The Calibration object's open_ui is the
    // activation route, so this factory is not required when calibration is set.
    DialogFactory create_dialog{nullptr};
    std::optional<CalibrationHostedPage> hosted_page;
    // The object that carries this entry's defaults, check, preparation and UI. Null for a hosted
    // printer page, which is not a desktop calibration request. The registry shares ownership of this
    // interface object only; a plugin capability and its lifetime stay with the plugin host.
    std::shared_ptr<const Calibration> calibration;
};

// A retained reference to one registry entry. A handle keeps the entry and its Calibration alive after
// the entry is removed, so a session or an in-flight dispatch can keep using what it resolved.
using CalibrationEntryHandle = std::shared_ptr<const CalibrationEntry>;

// One activation of a calibration. The session is short-lived and only identifies the target; the host
// keeps the existing dialog or panel page, its lifetime, polling and result handling. The entry handle
// keeps the target alive if the registry entry is removed while the session or its UI is still active.
enum class CalibrationSessionTarget { Dialog, HostedPage };

struct CalibrationSession
{
    CalibrationEntryHandle entry;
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

// A subscription to registry changes. The callback runs after an add or remove has completed, on the
// thread that changed the registry (the UI thread in the application). The subscription is move-only
// and unsubscribes when it is destroyed; it may be destroyed after its registry or from inside its own
// callback.
class CalibrationSubscription
{
public:
    CalibrationSubscription() noexcept = default;
    ~CalibrationSubscription();

    CalibrationSubscription(CalibrationSubscription&& other) noexcept;
    CalibrationSubscription& operator=(CalibrationSubscription&& other) noexcept;

    CalibrationSubscription(const CalibrationSubscription&) = delete;
    CalibrationSubscription& operator=(const CalibrationSubscription&) = delete;

private:
    friend class CalibrationRegistry;
    struct State;

    CalibrationSubscription(std::weak_ptr<State> state, std::uint64_t id) noexcept;

    void release() noexcept;

    std::weak_ptr<State> m_state;
    std::uint64_t        m_id{0};
};

// The registered calibrations: Orca's built-in menu wizards in menu order, then the hosted
// printer-wizard pages in panel order, followed by anything registered at runtime. Registration
// refuses an entry whose id is already present, so a duplicate never replaces or shadows an existing
// calibration. The registry holds entries by shared handle: find() and entries() return handles that
// stay valid when the entry is removed, and removing an entry only drops the registry's own handle.
//
// Mutate the registry only on the thread that owns the UI. There is no lock: change notifications run
// synchronously on the mutating thread, and the menu rebuild a notification schedules runs on the idle
// loop of that thread.
class CalibrationRegistry
{
public:
    CalibrationRegistry();
    ~CalibrationRegistry() = default;

    CalibrationRegistry(const CalibrationRegistry&) = delete;
    CalibrationRegistry& operator=(const CalibrationRegistry&) = delete;
    CalibrationRegistry(CalibrationRegistry&&) = default;
    CalibrationRegistry& operator=(CalibrationRegistry&&) = default;

    // Returns false and leaves the registry unchanged when a required field is missing, when the
    // entry's id/provider disagree with its Calibration object, or when the id is already registered.
    // A desktop entry needs a Calibration, not a dialog factory.
    bool add(CalibrationEntry entry);
    // Removes the entry with `id`. Returns false when no entry has it. A handle the caller already
    // holds keeps the entry alive.
    bool remove(std::string_view id);

    // Calls `on_change` after every successful add or remove. An empty callback returns an inactive
    // subscription. Destroy the subscription to stop receiving changes.
    [[nodiscard]] CalibrationSubscription subscribe(std::function<void()> on_change);

    // The entry with `id`, or null. The handle keeps the entry alive after a later removal.
    CalibrationEntryHandle find(std::string_view id) const;
    // The entry whose Calibration supports `mode`, or null when no entry does.
    CalibrationEntryHandle find(CalibMode mode) const;
    // A snapshot of the entries in registration order. The snapshot and its handles stay valid if the
    // registry changes while the caller iterates it.
    std::vector<CalibrationEntryHandle> entries() const;
    // The hosted printer-wizard pages, in the order CalibrationPanel must add them.
    std::vector<CalibrationEntryHandle> hosted_pages() const;

private:
    void notify_changed();

    std::list<CalibrationEntryHandle>               m_entries;
    std::shared_ptr<CalibrationSubscription::State> m_subscribers;
};

// The built-in desktop calibrations, built once on first use and extendable at runtime.
CalibrationRegistry& calibration_registry();

// The registered calibration with this exact stable id, or null. Only desktop entries carry one. The
// returned owner keeps the calibration alive for the duration of the call or dispatch.
std::shared_ptr<const Calibration> find_calibration(std::string_view id);
// The registered calibration that prepares `mode`, or null.
std::shared_ptr<const Calibration> find_calibration(CalibMode mode);

// The registered calibration's dialog defaults and parameter check, with the library's mode rules as
// the fallback when no entry claims the mode. These are the routes the GUI dialogs and MCP use.
Calib_Params calibration_default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden = false);
CalibParamsError check_calibration_params(const Calib_Params& params, const DynamicPrintConfig& printer);

// Resolves one calibration invocation by its stable id. Returns nothing when no registry entry has
// `id`. The session holds the entry handle, so it stays usable if the entry is removed afterwards.
std::optional<CalibrationSession> find_calibration_session(const std::string& id);

// Activates a resolved session through the host callback for its target. The host owns UI placement,
// lifetime, device polling and result handling. Returns false for an unknown session, a missing host
// callback, or a host that refused the activation.
bool activate_calibration_session(const std::string& id, const CalibrationSessionHost& host);

// Runs the dialog wizard `id` names. A Cached entry reuses the dialog in `cached_dialog` when the
// owner supplies a slot; a Fresh entry, or a call without a slot, creates and destroys a dialog. The
// cache is a weak reference owned by the caller, never by the registry, so it cannot dangle after the
// owner (MainFrame) is destroyed. Returns false when the registry has no such dialog wizard, or when the
// wizard needs a Plater and `plater` is null.
bool run_calibration_wizard(const std::string& id, wxWindow* parent, Plater* plater, wxWeakRef<wxDialog>* cached_dialog = nullptr);

}} // namespace Slic3r::GUI
