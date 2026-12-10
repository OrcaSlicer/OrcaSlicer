#include "NozzleAmsRow.hpp"

#include "Button.hpp"
#include "AMSItem.hpp"
#include <functional>
#include <utility>
#include <libslic3r/Config.hpp>
#include <vector>
#include "Label.hpp"
#include "StateColor.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/ExtruderHelpers.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Plater.hpp"
#include <algorithm>
#include <wx/colour.h>
#include <wx/event.h>
#include <wx/menu.h>
#include <wx/panel.h>
#include <wx/sizer.h>

namespace Slic3r::GUI {
NozzleAmsRow::NozzleAmsRow(wxWindow *parent, int extruder, const wxString &label, Style style, std::function<void()> changed)
    : wxPanel(parent), m_extruder(extruder), m_style(style), m_changed(std::move(changed))
{
    SetBackgroundColour(style == Style::Band ? StateColor::darkModeColorFor(wxColour("#F8F8F8")) : parent->GetBackgroundColour());
    m_snapshot = counts();
    m_row = new wxBoxSizer(wxHORIZONTAL);
    auto *text = new Label(this, label);
    text->SetFont(style == Style::Band ? Label::Body_14 : Label::Body_12);
    m_row->Add(text, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    m_units = new wxPanel(this);
    m_units->SetBackgroundColour(GetBackgroundColour());
    m_units->SetSizer(new wxBoxSizer(wxHORIZONTAL));
    m_row->Add(m_units, 1, wxALIGN_CENTER_VERTICAL);
    m_add = new Button(this, "", "add_filament", 0, 12);
    m_add->SetStyle(ButtonStyle::Regular, ButtonType::Icon);
    m_add->SetToolTip(_L("Add AMS"));
    m_add->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { CallAfter([this] { show_add_menu(); }); });
    m_row->Add(m_add, 0, wxALIGN_CENTER_VERTICAL);
    auto *outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(m_row, 0, wxEXPAND | wxALL, style == Style::Band ? FromDIP(6) : 0);
    SetSizer(outer);
    refresh();
}
std::pair<int, int> NozzleAmsRow::counts() const
{
    const auto &registry = wxGetApp().preset_bundle->extruder_ams_counts;
    if (m_extruder < 0 || m_extruder >= int(registry.size())) return {0, 0};
    const auto &entry = registry[m_extruder];
    auto get = [&](int slots) { const auto it = entry.find(slots); return it == entry.end() ? 0 : it->second; };
    return {get(4), get(1)};
}
void NozzleAmsRow::set_counts(int four, int one)
{
    auto &bundle = *wxGetApp().preset_bundle;
    if (m_extruder >= int(bundle.extruder_ams_counts.size())) bundle.extruder_ams_counts.resize(m_extruder + 1);
    bundle.extruder_ams_counts[m_extruder] = {{4, four}, {1, one}};
    bundle.export_selections(*wxGetApp().app_config);
    refresh();
    if (m_changed) m_changed();
}
bool NozzleAmsRow::set_editable(bool editable)
{
    m_editable = editable;
    return refresh();
}
bool NozzleAmsRow::set_feedable(bool feedable)
{
    if (m_feedable == feedable) return false;
    m_feedable = feedable;
    return refresh();
}
bool NozzleAmsRow::refresh()
{
    auto &bundle = *wxGetApp().preset_bundle;
    const auto *ams = bundle.printers.get_edited_preset().config.option<ConfigOptionInts>("ams_nozzle_idx");
    const bool available = !ams || ams->values.empty() || ams->values[0] >= 0;
    m_add->Show(m_editable);
    m_units->GetSizer()->Clear(true);
    const auto [four, one] = counts();
    // Use live tray previews only for a matching, connected printer.
    std::vector<AMSinfo> live4, live1;
    auto *manager = wxGetApp().getDeviceManager();
    auto *machine = manager ? manager->get_selected_machine() : nullptr;
    if (collect_machine_nozzle_baseline(false).synced && machine && machine->GetFilaSystem())
        for (const auto &[id, unit] : machine->GetFilaSystem()->GetAmsList()) {
            if (!unit) continue;
            AMSinfo info{};
            info.parse_ams_info(machine, unit, machine->GetFilaSystem()->IsDetectRemainEnabled(), machine->is_support_ams_humidity);
            (unit->GetAmsType() == DevAms::N3S ? live1 : live4).push_back(info);
        }
    auto add = [&](int count, bool single, const std::vector<AMSinfo> &live) {
        for (int i = 0; i < std::clamp(count, 0, 4); ++i) {
            AMSinfo info{};
            info.ams_type = single ? AMSModel::N3S_AMS : AMSModel::GENERIC_AMS;
            info.cans.resize(single ? 1 : 4);
            // A unit that cannot feed shows greyed trays instead of the printer's.
            if (!m_feedable)
                for (Caninfo &can : info.cans) can.material_colour = AMS_CONTROL_DISABLE_COLOUR;
            else if (i < int(live.size())) info = live[i];
            auto *preview = new AMSPreview(m_units, wxID_ANY, info, info.ams_type);
            preview->SetBackgroundColour(GetBackgroundColour());
            preview->Open();
            preview->Enable(m_feedable);
            if (m_editable) preview->Bind(wxEVT_CONTEXT_MENU, [this, single](wxContextMenuEvent &) {
                CallAfter([this, single] {
                    wxMenu menu;
                    menu.Append(1, _L("Remove AMS"));
                    menu.Bind(wxEVT_MENU, [this, single](wxCommandEvent &) {
                        const auto [four, one] = counts();
                        set_counts(std::max(0, four - !single), std::max(0, one - single));
                    });
                    PopupMenu(&menu);
                });
            });
            m_units->GetSizer()->Add(preview, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(2));
        }
    };
    add(four, false, live4);
    add(one, true, live1);
    Show(available && (m_style == Style::Band || four + one > 0 || m_editable));
    Layout();
    return true;
}
void NozzleAmsRow::show_add_menu()
{
    wxMenu menu;
    menu.Append(1, _L("AMS"));
    menu.Append(2, _L("AMS HT"));
    const auto [four, one] = counts();
    menu.Enable(1, four + one < 4);
    menu.Enable(2, four + one < 4);
    menu.Bind(wxEVT_MENU, [this](wxCommandEvent &event) {
        const auto [four, one] = counts();
        set_counts(four + (event.GetId() == 1), one + (event.GetId() == 2));
    });
    PopupMenu(&menu);
}
void NozzleAmsRow::restore() { set_counts(m_snapshot.first, m_snapshot.second); }
void NozzleAmsRow::Rescale() { m_add->Rescale(); refresh(); }
} // namespace Slic3r::GUI

