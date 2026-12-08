#include "CalibrationRegistry.hpp"

#include "calib_dlg.hpp"
#include "I18N.hpp"

#include <vector>
#include <optional>
#include <functional>
#include <wx/dialog.h>
#include <wx/defs.h>
#include <wx/weakref.h>

#include <cassert>
#include <utility>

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

CalibrationRegistry make_builtin_calibration_registry()
{
    CalibrationRegistry registry;

    const auto add = [&registry](CalibrationEntry entry) {
        // Built-ins are hand-maintained: a duplicate id (or CalibKind) is a programming error, and the
        // registry's refusal keeps the first registration visible instead of replacing it.
        const bool added = registry.add(std::move(entry));
        assert(added && "duplicate calibration registry entry");
        (void) added;
    };

    const auto add_wizard = [&add](const char* id, CalibKind kind, const char* menu_label, const char* tooltip, const char* menubar_tooltip,
                                   const char* submenu, bool requires_plater, CalibrationSessionLifetime lifetime,
                                   CalibrationEntry::DialogFactory create_dialog) {
        CalibrationEntry entry;
        entry.id              = id;
        entry.provider        = kBuiltinCalibrationProvider;
        entry.menu_label      = menu_label;
        entry.tooltip         = tooltip;
        entry.menubar_tooltip = menubar_tooltip;
        entry.submenu         = submenu;
        entry.kind            = kind;
        entry.requires_plater = requires_plater;
        entry.lifetime        = lifetime;
        entry.create_dialog   = create_dialog;
        add(std::move(entry));
    };

    // Menu order, shared by the top bar and the native menu bar. The two UIs are populated from this
    // list, so a reorder here reorders both.
    add_wizard("orca.calibration.temperature", CalibKind::Temperature, L("Temperature"), L("Temperature Calibration"), L("Temperature"),
               nullptr, false, CalibrationSessionLifetime::Cached, &make_temperature_dialog);
    add_wizard("orca.calibration.max_volumetric", CalibKind::MaxVolumetric, L("Max flowrate"), L("Max flowrate"), nullptr, nullptr, false,
               CalibrationSessionLifetime::Cached, &make_max_volumetric_dialog);
    add_wizard("orca.calibration.pressure_advance", CalibKind::PressureAdvance, L("Pressure advance"), L("Pressure advance"), nullptr,
               nullptr, false, CalibrationSessionLifetime::Cached, &make_pressure_advance_dialog);
    add_wizard("orca.calibration.flow_ratio", CalibKind::FlowRatio, L("Flow ratio"), L("Flow Rate Calibration"), nullptr, nullptr, true,
               CalibrationSessionLifetime::Cached, &make_flow_ratio_dialog);
    add_wizard("orca.calibration.retraction", CalibKind::Retraction, L("Retraction"), L("Retraction"), nullptr, nullptr, false,
               CalibrationSessionLifetime::Cached, &make_retraction_dialog);
    add_wizard("orca.calibration.cornering", CalibKind::Cornering, L("Cornering"), L("Cornering calibration"), nullptr, nullptr, false,
               CalibrationSessionLifetime::Fresh, &make_cornering_dialog);
    add_wizard("orca.calibration.input_shaping.frequency", CalibKind::InputShapingFreq, L("Input Shaping Frequency"),
               L("Input Shaping Frequency"), nullptr, L("Input Shaping"), false, CalibrationSessionLifetime::Fresh,
               &make_input_shaping_freq_dialog);
    add_wizard("orca.calibration.input_shaping.damping", CalibKind::InputShapingDamp, L("Input Shaping Damping/zeta factor"),
               L("Input Shaping Damping/zeta factor"), nullptr, L("Input Shaping"), false, CalibrationSessionLifetime::Fresh,
               &make_input_shaping_damp_dialog);
    add_wizard("orca.calibration.vfa", CalibKind::VFA, L("VFA"), L("VFA"), nullptr, nullptr, false, CalibrationSessionLifetime::Cached,
               &make_vfa_dialog);

    // Printer-connected wizard pages hosted by CalibrationPanel, in the panel's original page order.
    // They are not menu items; panel construction is their launch path.
    const auto add_hosted = [&add](const char* id, CalibKind kind, CalibrationHostedPage page) {
        CalibrationEntry entry;
        entry.id          = id;
        entry.provider    = kBuiltinCalibrationProvider;
        entry.kind        = kind;
        entry.hosted_page = page;
        add(std::move(entry));
    };
    add_hosted("orca.calibration.printer.pressure_advance", CalibKind::PressureAdvancePage, CalibrationHostedPage::PressureAdvance);
    add_hosted("orca.calibration.printer.flow_rate", CalibKind::FlowRatePage, CalibrationHostedPage::FlowRate);

    return registry;
}

} // namespace

bool CalibrationRegistry::add(CalibrationEntry entry)
{
    if (entry.id.empty() || entry.provider.empty() || !entry.kind.has_value())
        return false;

    const bool hosted = entry.hosted_page.has_value();
    if (hosted) {
        if (entry.create_dialog != nullptr || entry.menu_label != nullptr)
            return false;
    } else if (entry.create_dialog == nullptr || entry.menu_label == nullptr) {
        return false;
    }

    for (const CalibrationEntry& existing : m_entries)
        if (existing.id == entry.id || (entry.kind.has_value() && existing.kind.has_value() && *existing.kind == *entry.kind))
            return false;

    m_entries.push_back(std::move(entry));
    return true;
}

const CalibrationEntry* CalibrationRegistry::find(const std::string& id) const
{
    for (const CalibrationEntry& entry : m_entries)
        if (entry.id == id)
            return &entry;
    return nullptr;
}

const CalibrationEntry* CalibrationRegistry::find(CalibKind kind) const
{
    for (const CalibrationEntry& entry : m_entries)
        if (entry.kind.has_value() && *entry.kind == kind)
            return &entry;
    return nullptr;
}

std::vector<const CalibrationEntry*> CalibrationRegistry::hosted_pages() const
{
    std::vector<const CalibrationEntry*> pages;
    pages.reserve(m_entries.size());
    for (const CalibrationEntry& entry : m_entries)
        if (entry.hosted_page.has_value())
            pages.push_back(&entry);
    return pages;
}

const CalibrationRegistry& calibration_registry()
{
    static const CalibrationRegistry registry = make_builtin_calibration_registry();
    return registry;
}

std::optional<CalibrationSession> find_calibration_session(CalibKind kind)
{
    const CalibrationEntry* entry = calibration_registry().find(kind);
    if (entry == nullptr)
        return std::nullopt;

    CalibrationSession session;
    session.entry  = entry;
    session.target = entry->hosted_page.has_value() ? CalibrationSessionTarget::HostedPage : CalibrationSessionTarget::Dialog;
    return session;
}

bool activate_calibration_session(CalibKind kind, const CalibrationSessionHost& host)
{
    const std::optional<CalibrationSession> session = find_calibration_session(kind);
    if (!session.has_value())
        return false;

    std::function<bool(const CalibrationSession&)> activate;
    if (session->target == CalibrationSessionTarget::HostedPage)
        activate = host.activate_page;
    else
        activate = host.activate_dialog;
    return activate ? activate(*session) : false;
}

bool run_calibration_wizard(CalibKind kind, wxWindow* parent, Plater* plater, wxWeakRef<wxDialog>* cached_dialog)
{
    const CalibrationEntry* entry = calibration_registry().find(kind);
    if (entry == nullptr || entry->create_dialog == nullptr || (entry->requires_plater && plater == nullptr))
        return false;

    const bool cache_dialog = entry->lifetime == CalibrationSessionLifetime::Cached && cached_dialog != nullptr;
    wxDialog* dialog        = cache_dialog ? cached_dialog->get() : nullptr;
    if (dialog == nullptr) {
        dialog = entry->create_dialog(parent, plater);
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

}} // namespace Slic3r::GUI
