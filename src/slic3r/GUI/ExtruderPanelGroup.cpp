#include "ExtruderPanelGroup.hpp"

#include "GUI_App.hpp"
#include "wxExtensions.hpp"
#include <slic3r/GUI/Widgets/Button.hpp>
#include <slic3r/GUI/Widgets/Label.hpp>
#include <slic3r/GUI/Widgets/StaticBox.hpp>
#include <wx/colour.h>
#include <wx/control.h>
#include <slic3r/GUI/ExtruderPanel.hpp>
#include <functional>
#include <vector>
#include <slic3r/GUI/ExtruderHelpers.hpp>
#include <libslic3r/Config.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <wx/dcclient.h>
#include "I18N.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/NozzleAmsRow.hpp"
#include "Widgets/StateColor.hpp"
#include "libslic3r/PresetBundle.hpp"
#include <memory>
#include <utility>
#include <wx/dcbuffer.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/graphics.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/string.h>

namespace Slic3r::GUI {
namespace {
class SettingsEntry : public Button {
public:
    explicit SettingsEntry(wxWindow *parent) : Button(parent, _L("Settings")),
        m_gear(this, "settings", 16), m_arrow(this, "right_arrow", 16)
    {
        SetStyle(ButtonStyle::Regular, ButtonType::Compact);
        SetFont(Label::Body_13);
        SetBorderWidth(0);
        SetBackgroundColor(*wxWHITE);
        SetMinSize(wxSize(GetTextExtent(GetLabel()).x + FromDIP(36), FromDIP(20)));
        Bind(wxEVT_PAINT, [this](wxPaintEvent &) {
            wxPaintDC dc(this);
            StaticBox::render(dc);
            dc.SetFont(GetFont());
            dc.SetTextForeground(StateColor::darkModeColorFor(wxColour("#262E30")));
            const auto size = GetSize();
            dc.DrawBitmap(m_gear.bmp(), 0, (size.y - m_gear.GetBmpHeight()) / 2, true);
            dc.DrawText(GetLabel(), FromDIP(18), (size.y - dc.GetTextExtent(GetLabel()).y) / 2);
            dc.DrawBitmap(m_arrow.bmp(), size.x - m_arrow.GetBmpWidth(), (size.y - m_arrow.GetBmpHeight()) / 2, true);
        });
    }
    void Rescale()
    {
        Button::Rescale();
        m_gear.msw_rescale();
        m_arrow.msw_rescale();
        SetMinSize(wxSize(GetTextExtent(GetLabel()).x + FromDIP(36), FromDIP(20)));
    }
private:
    ScalableBitmap m_gear, m_arrow;
};
class ModePill : public ComboBox {
public:
    explicit ModePill(wxWindow *parent)
        : ComboBox(parent, wxID_ANY, wxEmptyString, wxDefaultPosition, parent->FromDIP(wxSize(120, MODE_PILL_H)),
                   0, nullptr, wxCB_READONLY), m_chevron(this, "drop_down_green", MODE_PILL_ICON_D)
    {
        GetDropDown().SetUseContentWidth(true);
        Bind(wxEVT_PAINT, [this](wxPaintEvent &) { wxPaintDC dc(this); render_pill(dc); });
    }
    void Rescale() override
    {
        ComboBox::Rescale();
        m_chevron.msw_rescale();
    }
protected:
    void render_pill(wxDC &dc) {
        StaticBox::render(dc);
        dc.SetFont(GetFont());
        dc.SetTextForeground(wxColour("#009688"));
        const wxString text = wxWindow::GetLabel();
        dc.DrawText(text, FromDIP(MODE_PILL_PAD_X), (GetSize().y - dc.GetTextExtent(text).y) / 2);
        dc.DrawBitmap(m_chevron.bmp(), GetSize().x - FromDIP(MODE_PILL_PAD_X) - m_chevron.GetBmpWidth(),
                      (GetSize().y - m_chevron.GetBmpHeight()) / 2, true);
    }
private:
    ScalableBitmap m_chevron;
};
}
NozzleRackPanelGroup::NozzleRackPanelGroup(wxWindow *parent) : wxPanel(parent)
{
    SetBackgroundColour(*wxWHITE);
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    Bind(wxEVT_PAINT, &NozzleRackPanelGroup::on_paint, this);
    Bind(wxEVT_SIZE, [this](wxSizeEvent &event) { Layout(); Refresh(); event.Skip(); });
    auto *column = new wxBoxSizer(wxVERTICAL);
    m_mode_pill = new ModePill(this);
    m_mode_pill->SetFont(Label::Body_12);
    m_mode_pill->SetCornerRadius(FromDIP(12));
    m_mode_pill->SetBackgroundColor(*wxWHITE);
    m_mode_pill->SetBorderColor(wxColour("#009688"));
    column->Add(m_mode_pill, 0, wxLEFT, FromDIP(16));
    auto *header = new wxBoxSizer(wxHORIZONTAL);
    auto *title = new Label(this, _L("Nozzle"));
    title->SetFont(Label::Body_12);
    header->Add(title, 0, wxALIGN_CENTER_VERTICAL);
    header->AddStretchSpacer();
    m_settings = new SettingsEntry(this);
    header->Add(m_settings, 0, wxALIGN_CENTER_VERTICAL);
    column->Add(header, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(6));
    m_body = new HorizontalScrollView(this);
    m_panel = new NozzleRackPanel(m_body->Content());
    m_body->ContentSizer()->Add(m_panel, 0, wxEXPAND);
    column->Add(m_body, 0, wxEXPAND | wxALL, FromDIP(6));
    m_ams = new NozzleAmsRow(this, 0, _L("AMS"), NozzleAmsRow::Style::Inline, nullptr);
    m_ams->set_editable(false);
    column->Add(m_ams, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(6));
    SetSizer(column);
    wxGetApp().UpdateDarkUIWin(this);
}
void NozzleRackPanelGroup::SetOnClick(std::function<void()> callback)
{
    m_settings->Bind(wxEVT_BUTTON, [this, callback = std::move(callback)](wxCommandEvent &) {
        CallAfter(callback);
    });
}
void NozzleRackPanelGroup::AttachDiameterPanel(DiameterButtonPanel *panel)
{
    m_diameter_panel = panel;
    panel->Reparent(m_body->Content());
    panel->SetShowTitle(false);
    m_body->ContentSizer()->Prepend(panel, 0, wxBOTTOM, FromDIP(4));
}
void NozzleRackPanelGroup::ShowDiameterPanel(bool show)
{
    if (m_diameter_panel) m_diameter_panel->Show(show);
    Layout();
}
void NozzleRackPanelGroup::UpdateNozzles(const std::vector<std::vector<NozzleConfig>> &extruders, const wxString &diameter)
{
    m_panel->UpdateNozzles(extruders, diameter);
    // Studio (ams_feedable): the AMS feeds the nozzle in rack slot 1 only, so it is usable while that slot
    // holds a nozzle that prints now: any diameter in the multi-diameter mode, else the selected one.
    bool feedable = true;
    if (extruders.size() == 1) {
        const auto &slots = extruders.front();
        const auto *ams   = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionInts>("ams_nozzle_idx");
        const int   idx   = ams && !ams->values.empty() ? ams->values.front() : 0;
        if (idx < 0 || idx >= int(slots.size()) || slots[idx].is_empty())
            feedable = false;
        else
            feedable = multi_nozzle_diameter_mode_enabled(wxGetApp().preset_bundle->project_config) || slots[idx].diameter == diameter;
    }
    m_ams->set_feedable(feedable);
    m_ams->refresh();
    Layout();
}
void NozzleRackPanelGroup::RefreshAms()
{
    m_ams->refresh();
    Layout();
}
bool NozzleRackPanelGroup::Layout()
{
    if (m_body) {
        m_body->Layout();
        m_body->SetMinSize(wxSize(-1, m_body->GetSizer()->GetMinSize().y));
    }
    if (GetSizer()) SetMinSize(wxSize(-1, GetSizer()->GetMinSize().y));
    return wxPanel::Layout();
}
void NozzleRackPanelGroup::Rescale()
{
    if (m_diameter_panel) m_diameter_panel->Rescale();
    m_panel->Rescale();
    m_ams->Rescale();
    static_cast<SettingsEntry *>(m_settings)->Rescale();
    m_mode_pill->Rescale();
    Layout();
    Refresh();
}
void NozzleRackPanelGroup::on_paint(wxPaintEvent &)
{
    wxAutoBufferedPaintDC dc(this);
    dc.SetBackground(wxBrush(GetBackgroundColour()));
    dc.Clear();
    std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (!gc) return;
    const int top = m_mode_pill->GetSize().y / 2;
    gc->SetPen(wxPen(StateColor::darkModeColorFor(wxColour("#CECECE"))));
    gc->SetBrush(wxBrush(GetBackgroundColour()));
    gc->DrawRoundedRectangle(0, top, GetSize().x - 1, GetSize().y - top - 1, FromDIP(8));
}
} // namespace Slic3r::GUI

