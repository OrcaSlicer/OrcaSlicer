#include "CalibrationRegistry.hpp"

#include "calib_dlg.hpp"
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
#include <wx/defs.h>
#include <wx/weakref.h>

#include <cassert>

namespace Slic3r { namespace GUI {
namespace {

wxDialog* make_temperature_dialog(wxWindow* parent, Plater* plater) { return new Temp_Calibration_Dlg(parent, wxID_ANY, plater); }

wxDialog* make_max_volumetric_dialog(wxWindow* parent, Plater* plater) { return new MaxVolumetricSpeed_Test_Dlg(parent, wxID_ANY, plater); }

wxDialog* make_pressure_advance_dialog(wxWindow* parent, Plater* plater) { return new PA_Calibration_Dlg(parent, wxID_ANY, plater); }

wxDialog* make_flow_ratio_dialog(wxWindow* parent, Plater* plater) { return new FlowRateCalibrationDialog(parent, wxID_ANY, plater); }

wxDialog* make_retraction_dialog(wxWindow* parent, Plater* plater) { return new Retraction_Test_Dlg(parent, wxID_ANY, plater); }

wxDialog* make_cornering_dialog(wxWindow* parent, Plater* plater) { return new Cornering_Test_Dlg(parent, wxID_ANY, plater); }

wxDialog* make_input_shaping_freq_dialog(wxWindow* parent, Plater* plater)
{ return new Input_Shaping_Freq_Test_Dlg(parent, wxID_ANY, plater); }

wxDialog* make_input_shaping_damp_dialog(wxWindow* parent, Plater* plater)
{ return new Input_Shaping_Damp_Test_Dlg(parent, wxID_ANY, plater); }

wxDialog* make_vfa_dialog(wxWindow* parent, Plater* plater) { return new VFA_Test_Dlg(parent, wxID_ANY, plater); }

using PrepareMethod = Plater::CalibrationOutcome (Plater::*)(const Calib_Params&, Ops::Prompts);

// The one implementation behind Orca's built-in desktop calibrations. It carries the entry's stable
// identity, the modes it owns, the existing Plater preparation method and the existing dialog factory;
// defaults and checks remain the library rules the dialogs already use. A future provider would
// implement Calibration directly, but the registry, codec and resume paths are still built-in-only.
class BuiltinCalibration final : public Calibration
{
public:
    BuiltinCalibration(std::string id, std::initializer_list<CalibMode> modes, PrepareMethod prepare,
                       CalibrationEntry::DialogFactory create_dialog, bool requires_plater)
        : m_id(std::move(id)), m_modes(modes), m_prepare(prepare), m_create_dialog(create_dialog), m_requires_plater(requires_plater)
    {}

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override { return kBuiltinCalibrationProvider; }

    bool supports_mode(CalibMode mode) const override
    { return std::find(m_modes.begin(), m_modes.end(), mode) != m_modes.end(); }

    Calib_Params default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden) const override
    { return calib_default_params(mode, printer, bowden); }

    CalibParamsError check(const Calib_Params& params, const DynamicPrintConfig& printer) const override
    { return check_calib_params(params, printer); }

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override
    {
        if (m_prepare == nullptr || !supports_mode(params.mode))
            return CalibrationPrepareOutcome::Failed;
        switch ((plater.*m_prepare)(params, prompts)) {
        case Plater::CalibrationOutcome::Cancelled: return CalibrationPrepareOutcome::Cancelled;
        case Plater::CalibrationOutcome::Failed: return CalibrationPrepareOutcome::Failed;
        case Plater::CalibrationOutcome::Prepared: return CalibrationPrepareOutcome::Prepared;
        }
        return CalibrationPrepareOutcome::Failed;
    }

    bool open_ui(wxWindow* parent, Plater* plater, CalibrationSessionLifetime lifetime,
                 wxWeakRef<wxDialog>* cached_dialog) const override
    {
        if (m_create_dialog == nullptr || (m_requires_plater && plater == nullptr))
            return false;

        const bool cache_dialog = lifetime == CalibrationSessionLifetime::Cached && cached_dialog != nullptr;
        wxDialog*  dialog       = cache_dialog ? cached_dialog->get() : nullptr;
        if (dialog == nullptr) {
            dialog = m_create_dialog(parent, plater);
            if (dialog == nullptr)
                return false;
            if (cache_dialog)
                *cached_dialog = dialog;
        }

        dialog->ShowModal();
        if (!cache_dialog)
            dialog->Destroy();
        return true;
    }

private:
    std::string                         m_id;
    std::vector<CalibMode>              m_modes;
    PrepareMethod                       m_prepare;
    CalibrationEntry::DialogFactory     m_create_dialog;
    bool                                m_requires_plater;
};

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

    const auto add_wizard = [&add](const char* id, std::initializer_list<CalibMode> modes, PrepareMethod prepare,
                                   const char* menu_label, const char* tooltip, const char* menubar_tooltip, const char* submenu,
                                   bool requires_plater, CalibrationSessionLifetime lifetime,
                                   CalibrationEntry::DialogFactory create_dialog) {
        // The entry owns its metadata; the built-in labels are static, but the registry does not rely
        // on that.
        const auto own = [](const char* text) { return text != nullptr ? std::string(text) : std::string(); };

        CalibrationEntry entry;
        entry.id              = id;
        entry.provider        = kBuiltinCalibrationProvider;
        entry.menu_label      = own(menu_label);
        entry.tooltip         = own(tooltip);
        entry.menubar_tooltip = own(menubar_tooltip);
        entry.submenu         = own(submenu);
        entry.requires_plater = requires_plater;
        entry.lifetime        = lifetime;
        entry.create_dialog   = create_dialog;
        entry.calibration     = std::make_shared<BuiltinCalibration>(id, modes, prepare, create_dialog, requires_plater);
        add(std::move(entry));
    };

    // Menu order, shared by the top bar and the native menu bar. The two UIs are populated from this
    // list, so a reorder here reorders both.
    add_wizard("orca.calibration.temperature", {CalibMode::Calib_Temp_Tower}, &Plater::calib_temp,
               L("Temperature"), L("Temperature Calibration"), L("Temperature"), nullptr, false, CalibrationSessionLifetime::Cached,
               &make_temperature_dialog);
    add_wizard("orca.calibration.max_volumetric", {CalibMode::Calib_Vol_speed_Tower},
               &Plater::calib_max_vol_speed, L("Max flowrate"), L("Max flowrate"), nullptr, nullptr, false,
               CalibrationSessionLifetime::Cached, &make_max_volumetric_dialog);
    add_wizard("orca.calibration.pressure_advance",
               {CalibMode::Calib_PA_Tower, CalibMode::Calib_PA_Line, CalibMode::Calib_PA_Pattern}, &Plater::calib_pa,
               L("Pressure advance"), L("Pressure advance"), nullptr, nullptr, false, CalibrationSessionLifetime::Cached,
               &make_pressure_advance_dialog);
    add_wizard("orca.calibration.flow_ratio", {CalibMode::Calib_Flow_Rate}, &Plater::calib_flowrate,
               L("Flow ratio"), L("Flow Rate Calibration"), nullptr, nullptr, true, CalibrationSessionLifetime::Cached,
               &make_flow_ratio_dialog);
    add_wizard("orca.calibration.retraction", {CalibMode::Calib_Retraction_tower}, &Plater::calib_retraction,
               L("Retraction"), L("Retraction"), nullptr, nullptr, false, CalibrationSessionLifetime::Cached, &make_retraction_dialog);
    add_wizard("orca.calibration.cornering", {CalibMode::Calib_Cornering}, &Plater::Calib_Cornering,
               L("Cornering"), L("Cornering calibration"), nullptr, nullptr, false, CalibrationSessionLifetime::Fresh,
               &make_cornering_dialog);
    add_wizard("orca.calibration.input_shaping.frequency", {CalibMode::Calib_Input_shaping_freq},
               &Plater::calib_input_shaping_freq, L("Input Shaping Frequency"), L("Input Shaping Frequency"), nullptr,
               L("Input Shaping"), false, CalibrationSessionLifetime::Fresh, &make_input_shaping_freq_dialog);
    add_wizard("orca.calibration.input_shaping.damping", {CalibMode::Calib_Input_shaping_damp},
               &Plater::calib_input_shaping_damp, L("Input Shaping Damping/zeta factor"), L("Input Shaping Damping/zeta factor"),
               nullptr, L("Input Shaping"), false, CalibrationSessionLifetime::Fresh, &make_input_shaping_damp_dialog);
    add_wizard("orca.calibration.vfa", {CalibMode::Calib_VFA_Tower}, &Plater::calib_VFA, L("VFA"), L("VFA"),
               nullptr, nullptr, false, CalibrationSessionLifetime::Cached, &make_vfa_dialog);

    // Printer-connected wizard pages hosted by CalibrationPanel, in the panel's original page order.
    // They are not menu items; panel construction is their launch path.
    const auto add_hosted = [&add](const char* id, CalibrationHostedPage page) {
        CalibrationEntry entry;
        entry.id          = id;
        entry.provider    = kBuiltinCalibrationProvider;
        entry.hosted_page = page;
        add(std::move(entry));
    };
    add_hosted("orca.calibration.printer.pressure_advance", CalibrationHostedPage::PressureAdvance);
    add_hosted("orca.calibration.printer.flow_rate", CalibrationHostedPage::FlowRate);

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

    const bool hosted = entry.hosted_page.has_value();
    if (hosted) {
        if (entry.create_dialog != nullptr || !entry.menu_label.empty())
            return false;
    } else if (entry.menu_label.empty() || entry.calibration == nullptr) {
        return false;
    }

    // A desktop entry's identity must be the object's identity. The menu and request codec use the
    // entry's id, while preparation and UI activation use the object, so a disagreement would route
    // one calibration's request to another one. A hosted printer page has no desktop request object.
    if (entry.calibration != nullptr &&
        (entry.calibration->id() != std::string_view(entry.id) ||
         entry.calibration->provider() != std::string_view(entry.provider)))
        return false;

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
    // Copy the callbacks before running them: a listener may add or remove entries, or unsubscribe
    // itself, while it is being notified.
    std::vector<std::function<void()>> callbacks;
    callbacks.reserve(m_subscribers->callbacks.size());
    for (const auto& listener : m_subscribers->callbacks)
        callbacks.push_back(listener.second);
    for (const auto& callback : callbacks)
        callback();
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
        if (entry->hosted_page.has_value())
            pages.push_back(entry);
    return pages;
}

CalibrationRegistry& calibration_registry()
{
    static CalibrationRegistry registry = make_builtin_calibration_registry();
    return registry;
}

std::shared_ptr<const Calibration> find_calibration(std::string_view id)
{
    const CalibrationEntryHandle entry = calibration_registry().find(id);
    return entry != nullptr ? entry->calibration : nullptr;
}

std::shared_ptr<const Calibration> find_calibration(CalibMode mode)
{
    const CalibrationEntryHandle entry = calibration_registry().find(mode);
    return entry != nullptr ? entry->calibration : nullptr;
}

Calib_Params calibration_default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden)
{
    if (const std::shared_ptr<const Calibration> calibration = find_calibration(mode))
        return calibration->default_params(mode, printer, bowden);
    return calib_default_params(mode, printer, bowden);
}

CalibParamsError check_calibration_params(const Calib_Params& params, const DynamicPrintConfig& printer)
{
    if (const std::shared_ptr<const Calibration> calibration = find_calibration(params.mode))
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
    session.target = entry->hosted_page.has_value() ? CalibrationSessionTarget::HostedPage : CalibrationSessionTarget::Dialog;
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

bool run_calibration_wizard(const std::string& id, wxWindow* parent, Plater* plater, wxWeakRef<wxDialog>* cached_dialog)
{
    const CalibrationEntryHandle entry = calibration_registry().find(id);
    if (entry == nullptr)
        return false;

    // Hold the Calibration itself for the whole dispatch. A wizard can run a nested event loop, and a
    // plugin unload during that loop may remove the entry; the local owner keeps the object whose
    // open_ui is running alive.
    const std::shared_ptr<const Calibration> calibration = entry->calibration;
    if (calibration == nullptr)
        return false;
    return calibration->open_ui(parent, plater, entry->lifetime, cached_dialog);
}

}} // namespace Slic3r::GUI
