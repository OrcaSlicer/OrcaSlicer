#include "CalibrationRegistry.hpp"

#include "CalibrationBuiltins.hpp"
#include "I18N.hpp"
#include "Plater.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <libslic3r/calib.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <map>
#include <memory>
#include <optional>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <wx/dialog.h>
#include <wx/weakref.h>

#include <cassert>

namespace Slic3r { namespace GUI {
namespace {

CalibrationRegistry make_builtin_calibration_registry()
{
    CalibrationRegistry registry;

    const auto add = [&registry](CalibrationEntry entry) {
        // Built-ins are hand-maintained: a duplicate id is a programming error, and the registry's
        // refusal keeps the first registration visible instead of replacing it.
        const bool added = registry.add(std::move(entry));
        assert(added && "duplicate calibration registry entry");
        (void) added;
    };

    const auto add_wizard = [&add](std::shared_ptr<BuiltinCalibration> calibration, const char* menu_label, const char* tooltip,
                                   const char* menubar_tooltip, const char* submenu, CalibrationSessionLifetime lifetime) {
        // The entry owns its metadata; the built-in labels are static, but the registry does not rely
        // on that.
        const auto own = [](const char* text) { return text != nullptr ? std::string(text) : std::string(); };

        CalibrationEntry entry;
        entry.id              = std::string(calibration->id());
        entry.provider        = kBuiltinCalibrationProvider;
        entry.menu_label      = own(menu_label);
        entry.tooltip         = own(tooltip);
        entry.menubar_tooltip = own(menubar_tooltip);
        entry.submenu         = own(submenu);
        entry.lifetime        = lifetime;
        entry.calibration     = std::move(calibration);
        add(std::move(entry));
    };

    // Menu order, shared by the top bar and the native menu bar. The two UIs are populated from this
    // list, so a reorder here reorders both.
    add_wizard(std::make_shared<CalibTempTower>(), L("Temperature"), L("Temperature Calibration"), L("Temperature"), nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibMaxVolSpeed>(), L("Max flowrate"), L("Max flowrate"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibPressureAdvance>(), L("Pressure advance"), L("Pressure advance"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibFlowRate>(), L("Flow ratio"), L("Flow Rate Calibration"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibRetraction>(), L("Retraction"), L("Retraction"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibCornering>(), L("Cornering"), L("Cornering calibration"), nullptr, nullptr,
               CalibrationSessionLifetime::Fresh);
    add_wizard(std::make_shared<CalibInputShapingFreq>(), L("Input Shaping Frequency"), L("Input Shaping Frequency"), nullptr,
               L("Input Shaping"), CalibrationSessionLifetime::Fresh);
    add_wizard(std::make_shared<CalibInputShapingDamp>(), L("Input Shaping Damping/zeta factor"),
               L("Input Shaping Damping/zeta factor"), nullptr, L("Input Shaping"), CalibrationSessionLifetime::Fresh);
    add_wizard(std::make_shared<CalibVFA>(), L("VFA"), L("VFA"), nullptr, nullptr, CalibrationSessionLifetime::Cached);

    // Printer-connected wizard pages hosted by CalibrationPanel, in the panel's original page order.
    // They are not menu items; panel construction is their launch path.
    const auto add_printer = [&add](std::shared_ptr<const PrinterCalibration> printer_calibration, const char* panel_label) {
        CalibrationEntry entry;
        entry.id                  = std::string(printer_calibration->id());
        entry.provider            = kBuiltinCalibrationProvider;
        entry.panel_label         = panel_label != nullptr ? panel_label : "";
        entry.printer_calibration = std::move(printer_calibration);
        add(std::move(entry));
    };
    add_printer(std::make_shared<PressureAdvancePrinterCalibration>(), L("Flow Dynamics"));
    add_printer(std::make_shared<FlowRatePrinterCalibration>(), L("Flow ratio"));

    return registry;
}

} // namespace

struct CalibrationSubscription::State
{
    std::map<std::uint64_t, std::function<void()>> callbacks;
    std::uint64_t                                  next_id{1};
};

CalibrationSubscription::CalibrationSubscription(std::weak_ptr<State> state, std::uint64_t id) noexcept
    : m_state(std::move(state)), m_id(id)
{}

CalibrationSubscription::~CalibrationSubscription() { release(); }

CalibrationSubscription::CalibrationSubscription(CalibrationSubscription&& other) noexcept
    : m_state(std::move(other.m_state)), m_id(other.m_id)
{
    other.m_id = 0;
}

CalibrationSubscription& CalibrationSubscription::operator=(CalibrationSubscription&& other) noexcept
{
    if (this != &other) {
        release();
        m_state    = std::move(other.m_state);
        m_id       = other.m_id;
        other.m_id = 0;
    }
    return *this;
}

void CalibrationSubscription::release() noexcept
{
    if (m_id == 0)
        return;
    if (const std::shared_ptr<State> state = m_state.lock())
        state->callbacks.erase(m_id);
    m_id = 0;
}

CalibrationRegistry::CalibrationRegistry() : m_subscribers(std::make_shared<CalibrationSubscription::State>()) {}

bool CalibrationRegistry::add(CalibrationEntry entry)
{
    if (entry.id.empty() || entry.provider.empty())
        return false;

    const bool has_project = entry.calibration != nullptr;
    const bool has_printer = entry.printer_calibration != nullptr;
    if (has_project == has_printer)
        return false;

    if (has_printer) {
        if (!entry.menu_label.empty() || entry.panel_label.empty())
            return false;
        if (entry.printer_calibration->id() != std::string_view(entry.id) ||
            entry.printer_calibration->provider() != std::string_view(entry.provider))
            return false;
    } else {
        if (entry.menu_label.empty())
            return false;
        // A project entry's identity must be the object's identity. The menu and request codec use
        // the entry's id, while preparation and UI activation use the object, so a disagreement
        // would route one calibration's request to another one.
        if (entry.calibration->id() != std::string_view(entry.id) ||
            entry.calibration->provider() != std::string_view(entry.provider))
            return false;
    }

    for (const CalibrationEntryHandle& existing : m_entries)
        if (existing->id == entry.id)
            return false;

    m_entries.push_back(std::make_shared<const CalibrationEntry>(std::move(entry)));
    notify_changed();
    return true;
}

bool CalibrationRegistry::remove(std::string_view id)
{
    const auto it = std::find_if(m_entries.begin(), m_entries.end(),
                                 [id](const CalibrationEntryHandle& entry) { return std::string_view(entry->id) == id; });
    if (it == m_entries.end())
        return false;

    CalibrationEntryHandle removed = std::move(*it);
    m_entries.erase(it);
    notify_changed();
    return true;
}

CalibrationSubscription CalibrationRegistry::subscribe(std::function<void()> on_change)
{
    if (!on_change)
        return {};

    const std::uint64_t id = m_subscribers->next_id++;
    m_subscribers->callbacks.emplace(id, std::move(on_change));
    return CalibrationSubscription(m_subscribers, id);
}

void CalibrationRegistry::notify_changed()
{
    // Snapshot IDs, but look up each callback immediately before invoking it: an earlier callback
    // may have destroyed another subscription. Copy the selected callback so it may unsubscribe itself.
    const auto state = m_subscribers;
    std::vector<std::uint64_t> ids;
    ids.reserve(state->callbacks.size());
    for (const auto& listener : state->callbacks)
        ids.push_back(listener.first);
    for (const std::uint64_t id : ids) {
        const auto it = state->callbacks.find(id);
        if (it != state->callbacks.end()) {
            const auto callback = it->second;
            callback();
        }
    }
}

CalibrationEntryHandle CalibrationRegistry::find(std::string_view id) const
{
    for (const CalibrationEntryHandle& entry : m_entries)
        if (std::string_view(entry->id) == id)
            return entry;
    return nullptr;
}

CalibrationEntryHandle CalibrationRegistry::find(CalibMode mode) const
{
    // supports_mode() is virtual and may reenter the registry. Iterate a snapshot, and only return an
    // entry that is still registered after its predicate ran.
    for (const CalibrationEntryHandle& entry : entries())
        if (entry->calibration != nullptr && entry->calibration->supports_mode(mode) && find(entry->id) == entry)
            return entry;
    return nullptr;
}

std::vector<CalibrationEntryHandle> CalibrationRegistry::entries() const
{
    return std::vector<CalibrationEntryHandle>(m_entries.begin(), m_entries.end());
}

std::vector<CalibrationEntryHandle> CalibrationRegistry::hosted_pages() const
{
    std::vector<CalibrationEntryHandle> pages;
    pages.reserve(m_entries.size());
    for (const CalibrationEntryHandle& entry : m_entries)
        if (entry->printer_calibration != nullptr)
            pages.push_back(entry);
    return pages;
}

CalibrationRegistry& calibration_registry()
{
    static CalibrationRegistry registry = make_builtin_calibration_registry();
    return registry;
}

std::shared_ptr<const ProjectCalibration> find_calibration(std::string_view id)
{
    const CalibrationEntryHandle entry = calibration_registry().find(id);
    return entry != nullptr ? entry->calibration : nullptr;
}

std::shared_ptr<const ProjectCalibration> find_calibration(CalibMode mode)
{
    const CalibrationEntryHandle entry = calibration_registry().find(mode);
    return entry != nullptr ? entry->calibration : nullptr;
}

Calib_Params calibration_default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden)
{
    if (const std::shared_ptr<const ProjectCalibration> calibration = find_calibration(mode))
        return calibration->default_params(mode, printer, bowden);
    return calib_default_params(mode, printer, bowden);
}

CalibParamsError check_calibration_params(const Calib_Params& params, const DynamicPrintConfig& printer)
{
    if (const std::shared_ptr<const ProjectCalibration> calibration = find_calibration(params.mode))
        return calibration->check(params, printer);
    return check_calib_params(params, printer);
}

std::optional<CalibrationSession> find_calibration_session(const std::string& id)
{
    const CalibrationEntryHandle entry = calibration_registry().find(id);
    if (entry == nullptr)
        return std::nullopt;

    CalibrationSession session;
    session.entry  = entry;
    session.target = entry->printer_calibration != nullptr ? CalibrationSessionTarget::HostedPage
                                                           : CalibrationSessionTarget::Dialog;
    return session;
}

bool activate_calibration_session(const std::string& id, const CalibrationSessionHost& host)
{
    const std::optional<CalibrationSession> session = find_calibration_session(id);
    if (!session.has_value())
        return false;

    std::function<bool(const CalibrationSession&)> activate;
    if (session->target == CalibrationSessionTarget::HostedPage)
        activate = host.activate_page;
    else
        activate = host.activate_dialog;
    return activate ? activate(*session) : false;
}

bool run_calibration_wizard(const CalibrationEntryHandle& entry, wxWindow* parent, Plater* plater,
                            wxWeakRef<wxDialog>* cached_dialog)
{
    if (entry == nullptr)
        return false;

    // Hold the project calibration itself for the whole dispatch. A wizard can run a nested event
    // loop, and a plugin unload during that loop may remove the entry; the local owner keeps the
    // object whose open_ui is running alive.
    const std::shared_ptr<const ProjectCalibration> calibration = entry->calibration;
    if (calibration == nullptr)
        return false;
    return calibration->open_ui(parent, plater, entry->lifetime, cached_dialog);
}

}} // namespace Slic3r::GUI
