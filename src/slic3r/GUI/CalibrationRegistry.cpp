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
    const bool has_device  = entry.device_calibration != nullptr;
    if (int(has_project) + int(has_printer) + int(has_device) != 1)
        return false;

    if (has_printer) {
        if (!entry.menu_label.empty() || entry.panel_label.empty())
            return false;
        if (entry.printer_calibration->id() != std::string_view(entry.id) ||
            entry.printer_calibration->provider() != std::string_view(entry.provider))
            return false;
    } else if (has_device) {
        if (!entry.menu_label.empty() || !entry.panel_label.empty() || !entry.tooltip.empty() ||
            !entry.menubar_tooltip.empty() || !entry.submenu.empty() || !entry.menu_group.empty())
            return false;
        if (entry.device_calibration->id() != std::string_view(entry.id) ||
            entry.device_calibration->provider() != std::string_view(entry.provider))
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

std::vector<CalibrationEntryHandle> CalibrationRegistry::device_dialogs() const
{
    std::vector<CalibrationEntryHandle> dialogs;
    dialogs.reserve(m_entries.size());
    for (const CalibrationEntryHandle& entry : m_entries)
        if (entry->device_calibration != nullptr)
            dialogs.push_back(entry);
    return dialogs;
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
    session.entry = entry;
    if (entry->printer_calibration != nullptr)
        session.target = CalibrationSessionTarget::HostedPage;
    else if (entry->device_calibration != nullptr)
        session.target = CalibrationSessionTarget::DeviceDialog;
    else
        session.target = CalibrationSessionTarget::Dialog;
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
    else if (session->target == CalibrationSessionTarget::DeviceDialog)
        activate = host.activate_device;
    else
        activate = host.activate_dialog;
    return activate ? activate(*session) : false;
}

bool run_calibration_wizard(CalibrationEntryHandle entry, wxWindow* parent, Plater* plater,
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
    return calibration->open_ui(parent, plater, entry, cached_dialog);
}

}} // namespace Slic3r::GUI
