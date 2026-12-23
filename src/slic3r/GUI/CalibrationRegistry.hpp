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
#include <variant>
#include <vector>

class wxDialog;
class wxWindow;
template<class T> class wxWeakRef;

namespace Slic3r { namespace GUI {

class Plater;

// The provider identity of Orca's built-in desktop calibration descriptors. Orca's built-ins all use
// this value; a provider registering at runtime uses its own identity.
inline constexpr const char* kBuiltinCalibrationProvider = "orca";

// The workflow a calibration entry represents. Every entry carries exactly one of the three
// calibration kinds, so the registry can read its identity and dispatch its UI without separate
// identity fields.
using CalibrationWorkflow = std::variant<std::shared_ptr<const ProjectCalibration>,
                                         std::shared_ptr<const PrinterCalibration>,
                                         std::shared_ptr<const DeviceCalibration>>;

// One calibration descriptor. An entry carries exactly one workflow object and reads its id and
// provider from that object, so the two cannot disagree with the workflow. The registry holds only
// calibrations, not external links such as the calibration guide. Every string is owned by the entry,
// so an entry built at runtime can release the strings it was constructed from.
struct CalibrationEntry
{
    std::string menu_label;         // translation key, or literal text when translate_metadata is false
    std::string panel_label;        // hosted tab label: translation key, or literal text when translate_metadata is false
    std::string tooltip;            // translation key, or literal text when translate_metadata is false
    std::string menubar_tooltip;    // optional translation-key override for the native menu bar
    std::string submenu;            // optional L("...") group label
    // Optional menu group. Adjacent desktop entries with different groups are separated in the menu,
    // so a runtime provider keeps its entries in their own block. Entries with an empty group share
    // one group, which the built-ins use.
    std::string menu_group;
    // True when the strings above are translation keys the menu and hosted panel look up when built.
    // A provider that supplies already-localized text sets this false; the menu and panel then show
    // the text verbatim as UTF-8 (the menu escapes menu ampersands itself).
    bool        translate_metadata{true};
    CalibrationSessionLifetime lifetime{CalibrationSessionLifetime::Fresh};
    // The workflow object this entry exposes. A project calibration prepares the test and opens its
    // desktop UI; a printer calibration builds the persistent page for CalibrationPanel; a device
    // calibration builds, updates and activates the printer-connected modal dialog. The registry
    // shares ownership of this interface object only; the object and its lifetime stay with its owner.
    CalibrationWorkflow workflow;

    // Stable namespaced identity and owner identity of the held workflow object. Empty when no
    // workflow object is set.
    std::string_view id() const;
    std::string_view provider() const;
    // The held workflow object when it has that kind, otherwise null.
    std::shared_ptr<const ProjectCalibration> project_calibration() const;
    std::shared_ptr<const PrinterCalibration> printer_calibration() const;
    std::shared_ptr<const DeviceCalibration> device_calibration() const;
};

// One activation of a calibration. The session is short-lived and only identifies the entry; the host
// keeps the existing dialog or panel page, its lifetime, polling and result handling. The entry handle
// keeps the entry alive if the registry removes it while the session or its UI is still active.
struct CalibrationSession
{
    CalibrationEntryHandle entry;

    bool valid() const { return entry != nullptr; }
};

// The UI owner supplies only the activation it supports. Exactly one callback is used for a session:
// activate_dialog for modal desktop wizards, activate_page for CalibrationPanel's persistent pages,
// activate_device for the host's printer-connected device dialog.
struct CalibrationSessionHost
{
    std::function<bool(const CalibrationSession&)> activate_dialog;
    std::function<bool(const CalibrationSession&)> activate_page;
    std::function<bool(const CalibrationSession&)> activate_device;
};

// A subscription to registry changes. The callback runs after an add, replace or remove has completed,
// on the thread that changed the registry (the UI thread in the application). The subscription is move-only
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
// calibration; an explicit replace() installs a replacement for an existing id and returns the
// previous handle. The registry holds entries by shared handle: find() and entries() return handles
// that stay valid when the entry is removed or replaced, and removing or replacing an entry only
// drops the registry's own handle.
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

    // Returns false and leaves the registry unchanged when no workflow object is set, when its id or
    // provider is empty, when the metadata does not match the workflow kind, or when the id is
    // already registered.
    bool add(CalibrationEntry entry);
    // Atomically replaces the registered entry with `id` by `entry`, returning the replaced handle or
    // null when `id` is not registered or `entry` is invalid (the same checks as add(), and entry's id
    // must equal `id`). The returned handle stays valid; replace(id, *previous) installs a distinct
    // registration with the previous entry's content rather than restoring that handle. Subscribers
    // are notified once after the replacement is visible through find(), entries() and
    // device_dialogs(); there is no transient gap.
    CalibrationEntryHandle replace(std::string_view id, CalibrationEntry entry);
    // Removes the entry with `id`. Returns false when no entry has it. A handle the caller already
    // holds keeps the entry alive.
    bool remove(std::string_view id);

    // Calls `on_change` after every successful add, replace or remove. An empty callback returns an
    // inactive subscription. Destroy the subscription to stop receiving changes.
    [[nodiscard]] CalibrationSubscription subscribe(std::function<void()> on_change);

    // The entry with `id`, or null. The handle keeps the entry alive after a later removal or replacement.
    CalibrationEntryHandle find(std::string_view id) const;
    // A snapshot of the entries in registration order. The snapshot and its handles stay valid if the
    // registry changes while the caller iterates it.
    std::vector<CalibrationEntryHandle> entries() const;
    // The currently registered hosted printer-wizard pages, in registration order. CalibrationPanel
    // reconciles active pages by entry handle against this snapshot: new handles append a page, and
    // removed handles' pages are detached and retained by the panel until the panel is destroyed.
    std::vector<CalibrationEntryHandle> hosted_pages() const;
    // The currently registered device-dialog entries, in registration order. StatusPanel keys its
    // cached device dialogs by calibration id and resolves its existing hardware and extrusion entry
    // points through this snapshot.
    std::vector<CalibrationEntryHandle> device_dialogs() const;

private:
    void notify_changed();

    std::list<CalibrationEntryHandle>               m_entries;
    std::shared_ptr<CalibrationSubscription::State> m_subscribers;
};

// The built-in desktop calibrations, built once on first use and extendable at runtime.
CalibrationRegistry& calibration_registry();

// The registered project calibration with this exact stable id, or null. Only project entries carry
// one. The returned owner keeps the calibration alive for the duration of the call or dispatch.
std::shared_ptr<const ProjectCalibration> find_calibration(std::string_view id);

// Resolves one calibration invocation by its stable id. Returns nothing when no registry entry has
// `id`. The session holds the entry handle, so it stays usable if the entry is removed or replaced afterwards.
std::optional<CalibrationSession> find_calibration_session(const std::string& id);

// Activates a resolved session through the host callback for its target. The host owns UI placement,
// lifetime, device polling and result handling. Returns false for an unknown session, a missing host
// callback, or a host that refused the activation.
bool activate_calibration_session(const std::string& id, const CalibrationSessionHost& host);

// Runs the resolved dialog wizard. A Cached entry reuses the dialog in `cached_dialog` when the
// owner supplies a slot; a Fresh entry, or a call without a slot, creates and destroys a dialog. The
// cache is a weak reference owned by the caller, never by the registry, so it cannot dangle after the
// owner (MainFrame) is destroyed. Returns false when the entry has no calibration, or when its UI
// cannot be opened.
bool run_calibration_wizard(CalibrationEntryHandle entry, wxWindow* parent, Plater* plater,
                            wxWeakRef<wxDialog>* cached_dialog = nullptr);

}} // namespace Slic3r::GUI
