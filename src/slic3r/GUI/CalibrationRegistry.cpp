#include "CalibrationRegistry.hpp"

#include "CalibrationBuiltins.hpp"
#include "I18N.hpp"
#include "Plater.hpp"

#include <algorithm>
#include <cstddef>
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
#include <variant>
#include <vector>
#include <wx/dialog.h>
#include <wx/weakref.h>

#include <cassert>

namespace Slic3r { namespace GUI {

std::string_view CalibrationEntry::id() const
{
    return std::visit([](const auto& calibration) -> std::string_view {
        return calibration != nullptr ? calibration->id() : std::string_view{};
    }, workflow);
}

std::string_view CalibrationEntry::provider() const
{
    return std::visit([](const auto& calibration) -> std::string_view {
        return calibration != nullptr ? calibration->provider() : std::string_view{};
    }, workflow);
}

std::shared_ptr<const ProjectCalibration> CalibrationEntry::project_calibration() const
{
    if (const auto* calibration = std::get_if<std::shared_ptr<const ProjectCalibration>>(&workflow))
        return *calibration;
    return nullptr;
}

std::shared_ptr<const PrinterCalibration> CalibrationEntry::printer_calibration() const
{
    if (const auto* calibration = std::get_if<std::shared_ptr<const PrinterCalibration>>(&workflow))
        return *calibration;
    return nullptr;
}

std::shared_ptr<const DeviceCalibration> CalibrationEntry::device_calibration() const
{
    if (const auto* calibration = std::get_if<std::shared_ptr<const DeviceCalibration>>(&workflow))
        return *calibration;
    return nullptr;
}

namespace {

bool valid_calibration_entry(const CalibrationEntry& entry)
{
    const bool has_calibration = std::visit([](const auto& calibration) { return calibration != nullptr; }, entry.workflow);
    if (!has_calibration || entry.id().empty() || entry.provider().empty())
        return false;

    const auto printer = entry.printer_calibration();
    const auto device  = entry.device_calibration();
    if (printer != nullptr)
        return entry.menu_label.empty() && !entry.panel_label.empty();
    if (device != nullptr)
        return entry.menu_label.empty() && entry.panel_label.empty() && entry.tooltip.empty() &&
               entry.menubar_tooltip.empty() && entry.submenu.empty() && entry.menu_group.empty();
    return !entry.menu_label.empty();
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
    if (!valid_calibration_entry(entry))
        return false;

    for (const RegistrationGroup& group : m_groups)
        if (group.id == entry.id())
            return false;

    RegistrationGroup group;
    group.id = std::string(entry.id());
    group.layers.push_back(std::make_shared<const CalibrationEntry>(std::move(entry)));
    m_groups.push_back(std::move(group));
    notify_changed();
    return true;
}

CalibrationEntryHandle CalibrationRegistry::replace(std::string_view id, CalibrationEntry entry)
{
    if (!valid_calibration_entry(entry) || entry.id() != id)
        return nullptr;

    const auto it = std::find_if(m_groups.begin(), m_groups.end(),
                                 [id](const RegistrationGroup& group) { return group.id == id; });
    if (it == m_groups.end())
        return nullptr;

    CalibrationEntryHandle installed = std::make_shared<const CalibrationEntry>(std::move(entry));
    it->layers.push_back(installed);
    notify_changed();
    return installed;
}

bool CalibrationRegistry::remove(std::string_view id)
{
    const auto it = std::find_if(m_groups.begin(), m_groups.end(),
                                 [id](const RegistrationGroup& group) { return group.id == id; });
    if (it == m_groups.end())
        return false;

    m_groups.erase(it);
    notify_changed();
    return true;
}

bool CalibrationRegistry::remove(const CalibrationEntryHandle& entry)
{
    if (entry == nullptr)
        return false;

    const std::string_view id = entry->id();
    const auto             group = std::find_if(m_groups.begin(), m_groups.end(),
                                                [id](const RegistrationGroup& candidate) { return candidate.id == id; });
    if (group == m_groups.end())
        return false;

    const auto layer = std::find_if(group->layers.begin(), group->layers.end(),
                                    [&entry](const CalibrationEntryHandle& candidate) {
                                        return candidate.get() == entry.get();
                                    });
    if (layer == group->layers.end())
        return false;

    group->layers.erase(layer);
    if (group->layers.empty())
        m_groups.erase(group);
    notify_changed();
    return true;
}

bool CalibrationRegistry::remove(std::nullptr_t)
{
    return false;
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
    for (const RegistrationGroup& group : m_groups)
        if (group.id == id)
            return group.layers.back();
    return nullptr;
}

std::vector<CalibrationEntryHandle> CalibrationRegistry::entries() const
{
    std::vector<CalibrationEntryHandle> entries;
    entries.reserve(m_groups.size());
    for (const RegistrationGroup& group : m_groups)
        entries.push_back(group.layers.back());
    return entries;
}

std::vector<CalibrationEntryHandle> CalibrationRegistry::hosted_pages() const
{
    std::vector<CalibrationEntryHandle> pages;
    pages.reserve(m_groups.size());
    for (const RegistrationGroup& group : m_groups)
        if (group.layers.back()->printer_calibration() != nullptr)
            pages.push_back(group.layers.back());
    return pages;
}

std::vector<CalibrationEntryHandle> CalibrationRegistry::device_dialogs() const
{
    std::vector<CalibrationEntryHandle> dialogs;
    dialogs.reserve(m_groups.size());
    for (const RegistrationGroup& group : m_groups)
        if (group.layers.back()->device_calibration() != nullptr)
            dialogs.push_back(group.layers.back());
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
    return entry != nullptr ? entry->project_calibration() : nullptr;
}

std::optional<CalibrationSession> find_calibration_session(const std::string& id)
{
    const CalibrationEntryHandle entry = calibration_registry().find(id);
    if (entry == nullptr)
        return std::nullopt;

    CalibrationSession session;
    session.entry = entry;
    return session;
}

bool activate_calibration_session(const std::string& id, const CalibrationSessionHost& host)
{
    const std::optional<CalibrationSession> session = find_calibration_session(id);
    if (!session.has_value() || session->entry == nullptr)
        return false;

    std::function<bool(const CalibrationSession&)> activate;
    if (session->entry->printer_calibration() != nullptr)
        activate = host.activate_page;
    else if (session->entry->device_calibration() != nullptr)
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
    const std::shared_ptr<const ProjectCalibration> calibration = entry->project_calibration();
    if (calibration == nullptr)
        return false;
    return calibration->open_ui(parent, plater, entry, cached_dialog);
}

}} // namespace Slic3r::GUI
