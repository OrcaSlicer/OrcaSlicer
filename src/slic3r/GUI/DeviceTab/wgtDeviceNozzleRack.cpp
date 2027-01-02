//**********************************************************/
/* File: wgtDeviceNozzleRack.cpp
*  Description: The panel with rack info
*
*  \n class wgtDeviceNozzleRackArea;
*  \n class wgtDeviceNozzleRackNozzleItem;
*  \n class wgtDeviceNozzleRackToolHead;
*  \n class wgtDeviceNozzleRackPos;
************************************************************/

#include "wgtDeviceNozzleRack.h"
#include "wgtDeviceNozzleRackUpdate.h"

#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"

#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/wxExtensions.hpp"

#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"

#include <string>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <memory>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/Widgets/StaticBox.hpp"
#include "slic3r/GUI/Widgets/AnimaController.hpp"
#include <unordered_map>
#include <cassert>
#include "slic3r/GUI/Monitor.hpp"
#include <unordered_set>
#include <wx/colour.h>
#include <vector>
#include <wx/dcclient.h>
#include <wx/event.h>
#include <wx/font.h>
#include <wx/image.h>
#include <utility>
#include <wx/peninfobase.h>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/simplebook.h>
#include <wx/anybutton.h>
#include <wx/dcgraph.h>
#include <wx/dcmemory.h>
#include <algorithm>
#include <optional>
#include <cmath>
#include <sstream>
#include <wx/control.h>
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"

#define WX_DIP_SIZE_18 wxSize(FromDIP(18), FromDIP(18))
#define WX_DIP_SIZE_46 wxSize(FromDIP(46), FromDIP(46))
#define WX_DIP_SIZE(x, y) wxSize(FromDIP(x), FromDIP(y))

#define WGT_RACK_NOZZLE_SIZE WX_DIP_SIZE(88, 100)

#define L_RAW_A_STR _L("Row A")
#define L_RAW_B_STR _L("Row B")

static wxColour s_gray_clr("#B0B0B0");
static wxColour s_hgreen_clr("#009688"); // Orca: accent green
static wxColour s_red_clr("#D01B1B");

// Orca: StateColor lacks these grey constants, so mirror the values here.
static const wxColour WGT_GREY200 = wxColour(248, 248, 248);
static const wxColour WGT_GREY300 = wxColour(238, 238, 238);

static std::vector<int> a_nozzle_seq = { 0, 2, 4, 1, 3, 5 };
static std::vector<int> b_nozzle_seq = { 1, 3, 5, 0, 2, 4 };

wxDEFINE_EVENT(EVT_NOZZLE_RACK_NOZZLE_ITEM_SELECTED, wxCommandEvent);

namespace Slic3r::GUI
{

static wxBitmap SetNozzleBmpColor(const wxBitmap& bmp, const std::string& color_str) {
    if(color_str.empty()) return bmp;

    wxImage img = bmp.ConvertToImage();
    wxColour color("#" + color_str);

    for (int y = 0; y < img.GetHeight(); ++y) {
        for (int x = 0; x < img.GetWidth(); ++x) {
            unsigned char r = img.GetRed(x, y);
            unsigned char g = img.GetGreen(x, y);
            unsigned char b = img.GetBlue(x, y);

            /*replace yellow with color*/
            if ( r >= 180 && g >= 180 && b <= 150) {
                img.SetRGB(x, y, color.Red(), color.Green(), color.Blue());
            }
        }
    }

    return wxBitmap(img, -1, bmp.GetScaleFactor());
}

// Orca: StateColor has no gray button style, so define one file-local. This panel is its only
// consumer, so keeping it here avoids touching the shared StateColor widget.
static StateColor s_button_style_gray()
{
    return StateColor(std::pair<wxColour, int>(wxColour(206, 206, 206), StateColor::Pressed),
                      std::pair<wxColour, int>(*wxWHITE, StateColor::Focused),
                      std::pair<wxColour, int>(wxColour(238, 238, 238), StateColor::Hovered),
                      std::pair<wxColour, int>(*wxWHITE, StateColor::Normal));
}

wgtDeviceNozzleRack::wgtDeviceNozzleRack(wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size, long style)
    : wxPanel(parent, id, pos, size, style)
{
    CreateGui();
}

void wgtDeviceNozzleRack::CreateGui()
{
    m_toolhead_panel = new wgtDeviceNozzleRackToolHead(this);
    m_rack_area = new wgtDeviceNozzleRackArea(this);

    wxPanel* separator = new wxPanel(this);
    m_separator = separator;
    separator->SetMaxSize(wxSize(FromDIP(1), -1));
    separator->SetMinSize(wxSize(FromDIP(1), -1));
    separator->SetBackgroundColour(WGT_GREY300);

    wxSizer* main_sizer = new wxBoxSizer(wxHORIZONTAL);
    main_sizer->AddStretchSpacer();
    main_sizer->Add(m_toolhead_panel, 0, wxEXPAND);
    main_sizer->Add(separator, 0, wxEXPAND);
    main_sizer->Add(m_rack_area, 0, wxEXPAND);
    m_direct_panel = new wgtDeviceNozzleRackDirect(this);
    m_direct_panel->Show(false);
    main_sizer->Add(m_direct_panel, 0, wxEXPAND);
    main_sizer->AddStretchSpacer();

    SetSizer(main_sizer);
    SetMaxSize(WX_DIP_SIZE(586, -1));
    SetMinSize(WX_DIP_SIZE(586, -1));
    SetSize(WX_DIP_SIZE(586, -1));
    Layout();

    wxGetApp().UpdateDarkUIWin(this);
}

void wgtDeviceNozzleRack::UpdateRackInfo(std::shared_ptr<DevNozzleRack> rack)
{
    if (!rack->IsSupported()) { return; }

    m_nozzle_rack = rack;
    if (m_nozzle_rack.expired()) { return; }

    // a direct-connected rack (H3C) gets the 9-position Hotends view instead
    const bool direct_rack = rack->IsDirectConnectedRack();
    if (m_direct_panel && m_direct_panel->IsShown() != direct_rack)
    {
        m_toolhead_panel->Show(!direct_rack);
        if (m_separator) { m_separator->Show(!direct_rack); }
        m_rack_area->Show(!direct_rack);
        m_direct_panel->Show(direct_rack);
        Layout();
        if (GetParent()) { GetParent()->Layout(); }
    }
    if (direct_rack)
    {
        m_direct_panel->UpdateRackInfo(rack);
        return;
    }

    DevNozzleSystem* nozzle_system = m_nozzle_rack.lock()->GetNozzleSystem();
    if (nozzle_system)
    {
        m_toolhead_panel->UpdateToolHeadInfo(nozzle_system->GetExtNozzle(MAIN_EXTRUDER_ID));
        m_rack_area->UpdateRackInfo(m_nozzle_rack);
    }
}

void wgtDeviceNozzleRack::Rescale()
{
    m_toolhead_panel->Rescale();
    m_rack_area->Rescale();
    if (m_direct_panel) { m_direct_panel->Rescale(); }
    Layout();
}

// ---------------------------------------------------------------------------
// Hotends view for a direct-connected rack (H3C)
// ---------------------------------------------------------------------------
// Studio nozzle_flow_short_name
static wxString s_h3c_flow_short_name(NozzleFlowType flow_type)
{
    switch (flow_type) {
    case NozzleFlowType::S_FLOW: return "Std";
    case NozzleFlowType::H_FLOW: return "HF";
    case NozzleFlowType::U_FLOW: return "TPU HF";
    case NozzleFlowType::T_FLOW: return _L("TPU285");
    case NozzleFlowType::E_FLOW: return "E3D HF";
    default: return wxEmptyString;
    }
}

// Studio ResolveTempTrend: the rack's own temperature status first, then target vs current
static int s_h3c_temp_trend(const DevNozzle& nozzle)
{
    if (auto status = nozzle.GetRackNozzleTempStatus()) {
        if (*status == DevNozzle::NozzleTempStatus::Heating) return 1;
        if (*status == DevNozzle::NozzleTempStatus::Cooling) return 2;
        return 0;
    }
    const int target  = nozzle.GetTargetTemp();
    const int current = nozzle.GetCurrentTemp();
    if (target > current) return 1;
    if (current > target && target > 0) return 2;
    return 0;
}

static wxColour s_h3c_fila_colour(const std::string& hex, const wxColour& fallback)
{
    if (hex.size() < 6) return fallback;
    wxColour clr("#" + hex.substr(0, 6));
    return clr.IsOk() ? clr : fallback;
}

wgtDeviceNozzleRackDirect::wgtDeviceNozzleRackDirect(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL | wxFULL_REPAINT_ON_RESIZE)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetBackgroundColour(*wxWHITE);

    m_btn_read_all = new Button(this, _L("Read All"));
    m_btn_read_all->SetFont(Label::Body_12);
    m_btn_read_all->SetBackgroundColor(s_button_style_gray());
    m_btn_read_all->SetBackgroundColour(*wxWHITE);
    m_btn_read_all->Bind(wxEVT_BUTTON, &wgtDeviceNozzleRackDirect::OnBtnReadAll, this);

    // rack Lift / Center / Lower (Studio wgtHotendRackControl)
    auto make_rack_btn = [this](const wxString& label, int action) {
        Button* btn = new Button(this, label);
        btn->SetFont(Label::Body_12);
        btn->SetBackgroundColor(s_button_style_gray());
        btn->SetBackgroundColour(*wxWHITE);
        btn->EnableTooltipEvenDisabled();
        btn->Enable(false);
        btn->Bind(wxEVT_BUTTON, [this, action](wxCommandEvent&) { OnBtnRackMove(action); });
        return btn;
    };
    m_btn_rack_lift   = make_rack_btn(_L("Lift"), 1);
    m_btn_rack_center = make_rack_btn(_L("Center"), 0);
    m_btn_rack_lower  = make_rack_btn(_L("Lower"), 2);
    wxStaticText* rack_label = new wxStaticText(this, wxID_ANY, _L("Rack"));
    rack_label->SetFont(Label::Body_12);
    rack_label->SetForegroundColour(wxColour("#6B6B6B"));

    wxBoxSizer* top_sizer = new wxBoxSizer(wxHORIZONTAL);
    top_sizer->Add(rack_label, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(10));
    top_sizer->Add(m_btn_rack_lift, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(8));
    top_sizer->Add(m_btn_rack_center, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(6));
    top_sizer->Add(m_btn_rack_lower, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(6));
    top_sizer->AddStretchSpacer();
    top_sizer->Add(m_btn_read_all, 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, FromDIP(10));

    wxBoxSizer* main_sizer = new wxBoxSizer(wxVERTICAL);
    main_sizer->Add(top_sizer, 0, wxEXPAND | wxTOP, FromDIP(8));
    main_sizer->AddStretchSpacer();
    SetSizer(main_sizer);

    SetMinSize(WX_DIP_SIZE(586, 212));
    SetMaxSize(WX_DIP_SIZE(586, 212));
    SetSize(WX_DIP_SIZE(586, 212));

    Bind(wxEVT_PAINT, &wgtDeviceNozzleRackDirect::OnPaint, this);
    Bind(wxEVT_LEFT_UP, &wgtDeviceNozzleRackDirect::OnLeftUp, this);
}

void wgtDeviceNozzleRackDirect::UpdateRackInfo(std::shared_ptr<DevNozzleRack> rack)
{
    m_rack = rack;
    UpdateRackButtons(rack);

    std::vector<CardInfo> cards;
    DevNozzleSystem* nozzle_system = rack ? rack->GetNozzleSystem() : nullptr;
    if (nozzle_system) {
        const int count = std::max(0, rack->GetTotalRackNozzleCount());
        const std::optional<int> mounted_addr = nozzle_system->GetMountedNozzleAddrId(MAIN_EXTRUDER_ID);
        for (int addr = 0; addr < count; ++addr) {
            CardInfo card;
            card.mounted = mounted_addr.has_value() && *mounted_addr == addr;
            if (const auto nozzle = nozzle_system->GetNozzleByAddrId(addr)) {
                card.valid        = !nozzle->IsEmpty();
                card.tool         = nozzle->IsToolConnected();
                card.cur          = nozzle->GetCurrentTemp();
                card.tgt          = nozzle->GetTargetTemp();
                card.trend        = s_h3c_temp_trend(*nozzle);
                card.diameter     = nozzle->GetNozzleDiameter() > 0 ? nozzle->GetNozzleDiameterStr() : wxString();
                card.flow         = s_h3c_flow_short_name(nozzle->GetNozzleFlowType());
                card.color        = nozzle->GetFilamentColor();
                card.has_filament = nozzle->HasFilamentAtNozzleInlet();
            }
            cards.push_back(card);
        }
    }

    if (cards != m_cards) {
        m_cards = std::move(cards);
        Refresh();
    }
}

void wgtDeviceNozzleRackDirect::Rescale()
{
    m_btn_read_all->Rescale();
    for (Button* btn : {m_btn_rack_lift, m_btn_rack_center, m_btn_rack_lower}) { if (btn) btn->Rescale(); }
    SetMinSize(WX_DIP_SIZE(586, 212));
    SetMaxSize(WX_DIP_SIZE(586, 212));
    Layout();
    Refresh();
}

void wgtDeviceNozzleRackDirect::OnPaint(wxPaintEvent& WXUNUSED(evt))
{
    wxPaintDC pdc(this);
    const wxSize size = GetClientSize();
    if (size.x <= 0 || size.y <= 0) return;

    // Same pattern as AMSItem: draw anti-aliased into a bitmap, then blit it.
    wxBitmap   bmp(size.x, size.y);
#ifdef __WXMSW__
    bmp.SetScaleFactor(GetDPIScaleFactor()); // text in a memory DC is sized by its bitmap's scale factor
#endif
    wxMemoryDC memdc(bmp);
    memdc.SetBackground(wxBrush(GetBackgroundColour()));
    memdc.Clear();
    {
        wxGCDC dc(memdc);
        Render(dc);
    }
    pdc.Blit(0, 0, size.x, size.y, &memdc, 0, 0);
    memdc.SelectObject(wxNullBitmap);
}

void wgtDeviceNozzleRackDirect::Render(wxDC& dc)
{
    m_menu_rects.clear();

    const int card_h = FromDIP(150);
    const int top = FromDIP(44);

    // 62 DIP between cards and 56 DIP cards, narrower when more positions are reported than fit the width
    const int count  = (int) m_cards.size();
    const int gap    = FromDIP(6);
    const int margin = FromDIP(8);
    const int pitch  = count > 0 ? std::min(FromDIP(62), std::max(gap + 1, (GetClientSize().x - 2 * margin + gap) / count)) : FromDIP(62);
    const int card_w = pitch - gap;
    if (count == 0) {
        dc.SetFont(Label::Body_13);
        dc.SetTextForeground(wxColour("#999999"));
        const wxString msg = _L("Waiting for hotend information from the printer");
        const wxSize   ts  = dc.GetTextExtent(msg);
        dc.DrawText(msg, (GetClientSize().x - ts.x) / 2, top + (card_h - ts.y) / 2);
        return;
    }

    const int total = (count - 1) * pitch + card_w;
    const int x0    = std::max(margin, (GetClientSize().x - total) / 2);
    for (int idx = 0; idx < count; ++idx) {
        DrawCard(dc, wxRect(x0 + idx * pitch, top, card_w, card_h), idx + 1, m_cards[idx]);
    }
}

void wgtDeviceNozzleRackDirect::DrawCard(wxDC& dc, const wxRect& rc, int pos, const CardInfo& c)
{
    const bool     dark      = wxGetApp().dark_mode();
    const bool     has_tool  = c.valid && (c.tool || c.mounted);
    const wxColour card_bg   = dark ? wxColour("#2D2D31") : (c.mounted ? wxColour("#F2F2F2") : wxColour("#F7F7F7"));
    const wxColour text_clr  = dark ? wxColour("#EFEFF0") : wxColour("#262E30");
    const wxColour muted_clr("#999999");
    const wxColour pill_bg   = dark ? wxColour("#3E3E45") : wxColour("#E9E9E9");
    const wxColour heat_clr("#F59A23");
    const wxColour cool_clr("#2F7CF6");
    const wxColour hollow_clr("#C8C8C8");
    const wxColour empty_clr("#BDBDBD");

    auto draw_centered = [&dc, &rc](const wxString& text, int y) {
        const wxSize ts = dc.GetTextExtent(text);
        dc.DrawText(text, rc.x + (rc.width - ts.x) / 2, y);
        return ts.y;
    };

    // card
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(card_bg));
    dc.DrawRoundedRectangle(rc, FromDIP(4));

    // header: position number in a pill, then the menu dots
    dc.SetFont(Label::Body_10);
    const wxString num = wxString::Format("%d", pos);
    const wxSize   ns  = dc.GetTextExtent(num);
    const wxRect   pill(rc.x + FromDIP(5), rc.y + FromDIP(5), std::max(FromDIP(15), ns.x + FromDIP(6)), ns.y + FromDIP(2));
    dc.SetBrush(wxBrush(pill_bg));
    dc.DrawRoundedRectangle(pill, pill.height / 2.0);
    dc.SetTextForeground(text_clr);
    dc.DrawText(num, pill.x + (pill.width - ns.x) / 2, pill.y + (pill.height - ns.y) / 2);

    dc.SetBrush(wxBrush(muted_clr));
    const int dot_y = pill.y + pill.height / 2;
    for (int k = 0; k < 3; ++k) {
        dc.DrawCircle(rc.GetRight() - FromDIP(7) - k * FromDIP(4), dot_y, std::max(1, FromDIP(1)));
    }
    m_menu_rects.push_back(wxRect(rc.GetRight() - FromDIP(20), rc.y, FromDIP(20), pill.GetBottom() - rc.y + FromDIP(4)));

    // temperature: current (coloured by trend) over "/target C"
    int y = pill.GetBottom() + FromDIP(8);
    if (c.mounted) {
        dc.SetFont(Label::Body_12);
        dc.SetTextForeground(muted_clr);
        y += FromDIP(6);
        y += draw_centered(_L("Taken"), y);
        dc.SetFont(Label::Body_10);
        y += dc.GetTextExtent("0").y;
    } else if (has_tool && c.cur >= 0) {
        wxString cur = wxString::Format("%d", c.cur);
        wxColour cur_clr = text_clr;
        if (c.trend == 1) { cur += wxString::FromUTF8(" \xE2\x86\x91"); cur_clr = heat_clr; }
        if (c.trend == 2) { cur += wxString::FromUTF8(" \xE2\x86\x93"); cur_clr = cool_clr; }
        dc.SetFont(Label::Head_15);
        dc.SetTextForeground(cur_clr);
        y += draw_centered(cur, y);
        dc.SetFont(Label::Body_10);
        dc.SetTextForeground(muted_clr);
        y += draw_centered(wxString::Format("/%d", std::max(0, c.tgt)) + wxString::FromUTF8("\xE2\x84\x83"), y);
    } else {
        dc.SetFont(Label::Head_15);
        dc.SetTextForeground(muted_clr);
        y += draw_centered("--", y);
        dc.SetFont(Label::Body_10);
        y += dc.GetTextExtent("0").y;
    }

    // nozzle icon, 24 x 34 DIP: body with a filament window, then the tip
    const int ix = rc.x + (rc.width - FromDIP(24)) / 2;
    const int iy = y + FromDIP(6);
    auto P = [this, ix, iy](int px, int py) { return wxPoint(ix + FromDIP(px), iy + FromDIP(py)); };
    wxPoint tip[4] = { P(8, 20), P(16, 20), P(14, 28), P(10, 28) };
    if (c.mounted) {
        // the nozzle on the toolhead is drawn hollow, as Studio does
        dc.SetPen(wxPen(hollow_clr, std::max(1, FromDIP(1))));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRoundedRectangle(wxRect(P(5, 2), P(19, 20)), FromDIP(2));
        dc.DrawPolygon(4, tip);
    } else if (has_tool) {
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(wxColour("#3A3A3A")));
        dc.DrawRoundedRectangle(wxRect(P(5, 2), P(19, 20)), FromDIP(2));
        const wxColour window_clr = c.has_filament ? s_h3c_fila_colour(c.color, empty_clr) : empty_clr;
        dc.SetBrush(wxBrush(window_clr));
        dc.DrawRectangle(wxRect(P(10, 4), P(14, 18)));
        dc.SetBrush(wxBrush(wxColour("#8C8C8C")));
        dc.DrawPolygon(4, tip);
    } else {
        // empty holder: dashed outline
        dc.SetPen(wxPen(empty_clr, std::max(1, FromDIP(1)), wxPENSTYLE_SHORT_DASH));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRoundedRectangle(wxRect(P(5, 2), P(19, 20)), FromDIP(2));
        dc.DrawPolygon(4, tip);
    }
    dc.SetPen(*wxTRANSPARENT_PEN);

    // labels: "0.4 mm" over the flow type
    y = iy + FromDIP(34) + FromDIP(4);
    dc.SetFont(Label::Body_10);
    dc.SetTextForeground(c.mounted ? muted_clr : text_clr);
    if (has_tool) {
        y += draw_centered(c.diameter.empty() ? wxString("--") : c.diameter, y);
        if (!c.flow.empty()) draw_centered(c.flow, y);
    } else {
        dc.SetTextForeground(muted_clr);
        draw_centered(_L("Empty"), y);
    }
}

void wgtDeviceNozzleRackDirect::OnLeftUp(wxMouseEvent& evt)
{
    for (const wxRect& rc : m_menu_rects) {
        if (rc.Contains(evt.GetPosition())) {
            if (const auto rack = m_rack.lock()) {
                wgtDeviceNozzleRackUpgradeDlg dlg((wxWindow*) wxGetApp().mainframe, rack);
                dlg.ShowModal();
            }
            break;
        }
    }
    evt.Skip();
}

// Studio wgtHotendRackControl::update_state, without the position labels (Studio does not
// parse "pos" for a direct-connected rack either). Disabled while printing, reading or moving.
void wgtDeviceNozzleRackDirect::UpdateRackButtons(const std::shared_ptr<DevNozzleRack>& rack)
{
    if (!m_btn_rack_lift || !m_btn_rack_center || !m_btn_rack_lower) return;
    bool     enable = rack != nullptr;
    wxString tip;
    if (rack) {
        DevNozzleSystem* nozzle_system = rack->GetNozzleSystem();
        MachineObject*   owner         = nozzle_system ? nozzle_system->GetOwner() : nullptr;
        if (!owner || !owner->is_connected()) {
            enable = false;
        } else if (owner->is_in_printing()) {
            enable = false;
            tip    = _L("The printer is busy with another print job.");
        } else if (rack->GetReadingCount() > 0) {
            enable = false;
            tip    = _L("Reading");
        } else if (rack->GetStatus() != DevNozzleRack::RACK_STATUS_IDLE && rack->GetStatus() != DevNozzleRack::RACK_STATUS_UNKNOWN) {
            enable = false;
            tip    = _L("Running");
        }
    }
    for (Button* btn : {m_btn_rack_lift, m_btn_rack_center, m_btn_rack_lower}) {
        if (btn->IsEnabled() != enable) { btn->Enable(enable); }
        btn->SetToolTip(tip);
    }
}

void wgtDeviceNozzleRackDirect::OnBtnRackMove(int action)
{
    const auto rack = m_rack.lock();
    if (!rack || !rack->IsDirectConnectedRack()) return;
    if (action == 1) {
        rack->CtrlRackPosMove(DevNozzleRack::RACK_POS_A_TOP); // sends action 1 = Studio RACK_POS_UP (lift)
    } else if (action == 2) {
        rack->CtrlRackPosMove(DevNozzleRack::RACK_POS_B_TOP); // sends action 2 = Studio RACK_POS_DOWN (lower)
    } else {
        rack->CtrlRackPosGoHome();                            // sends action 0 = Studio RACK_POS_CENTRE
    }
}

void wgtDeviceNozzleRackDirect::OnBtnReadAll(wxCommandEvent& evt)
{
    if (const auto rack = m_rack.lock()) {
        rack->CtrlRackReadAll(true);
    }
    evt.Skip();
}

// ---------------------------------------------------------------------------
// Filament view for a direct-connected rack (H3C)
// ---------------------------------------------------------------------------
static const int RACK_FILA_W        = 566; // DIP; sits in the 586-wide AMS box with 10 px margins
static const int RACK_FILA_H        = 424;
static const int RACK_FILA_PITCH    = 58;  // centre-to-centre between neighbouring positions, narrower when more fit
static const int RACK_FILA_CARD_W   = 86;
static const int RACK_FILA_CARD_H   = 108;
static const int RACK_FILA_TOP_Y    = 48;  // even positions (2, 4, 6, 8)
static const int RACK_FILA_BOTTOM_Y = 186; // odd positions (1, 3, 5, 7, 9)
static const int RACK_FILA_NOZZLE_Y = 340;

wgtDeviceRackFilament::wgtDeviceRackFilament(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL | wxFULL_REPAINT_ON_RESIZE)
    , m_edit_icon(this, "ams_editable", 10)
    , m_readonly_icon(this, "ams_readonly", 10)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetBackgroundColour(*wxWHITE);
    SetMinSize(WX_DIP_SIZE(RACK_FILA_W, RACK_FILA_H));
    SetMaxSize(WX_DIP_SIZE(RACK_FILA_W, RACK_FILA_H));
    SetSize(WX_DIP_SIZE(RACK_FILA_W, RACK_FILA_H));
    Bind(wxEVT_PAINT, &wgtDeviceRackFilament::OnPaint, this);
    Bind(wxEVT_LEFT_DOWN, &wgtDeviceRackFilament::OnLeftDown, this);
    Bind(wxEVT_LEFT_DCLICK, &wgtDeviceRackFilament::OnLeftDown, this); // the second press of a double-click
}

void wgtDeviceRackFilament::UpdateByObj(MachineObject* obj)
{
    std::vector<PosInfo>   pos;
    std::vector<DryerInfo> dryers;
    int env_humidity = -1;
    int env_temp     = -1000;

    DevNozzleSystem* nozzle_system = obj ? obj->GetNozzleSystem() : nullptr;
    std::shared_ptr<DevNozzleRack> rack = nozzle_system ? nozzle_system->GetNozzleRack() : nullptr;
    std::shared_ptr<DevFilaSystem> fila = obj ? obj->GetFilaSystem() : nullptr;
    if (nozzle_system && rack && fila) {
        const int count = std::max(0, rack->GetTotalRackNozzleCount());
        const std::optional<int> mounted_addr = nozzle_system->GetMountedNozzleAddrId(MAIN_EXTRUDER_ID);
        for (int addr = 0; addr < count; ++addr) {
            PosInfo p;
            p.mounted = mounted_addr.has_value() && *mounted_addr == addr;
            if (const auto nozzle = nozzle_system->GetNozzleByAddrId(addr)) {
                p.nozzle = !nozzle->IsEmpty();
                p.feed   = nozzle->HasFilamentAtNozzleInlet();
                if (nozzle->GetNozzleDiameter() > 0) { p.diameter = wxString::Format("%.1f", nozzle->GetNozzleDiameter()); }
                p.flow = s_h3c_flow_short_name(nozzle->GetNozzleFlowType());

                // Studio sTraverseBindAmsSlot: the slot this hotend is fed from
                if (const auto slot = nozzle_system->GetBindAmsSlot(*nozzle)) {
                    p.bound = true;
                    const std::string ams_id = std::to_string(slot->first);
                    p.ams_id  = ams_id;
                    p.slot_id = std::to_string(slot->second);
                    const DevAmsTray* tray = nullptr;
                    if (obj->is_vt_slot_id(ams_id)) {
                        p.ext = true;
                        tray  = obj->get_vt_slot(ams_id);
                    } else {
                        tray = fila->GetAmsTray(ams_id, std::to_string(slot->second));
                        if (DevAms* ams = fila->GetAmsById(ams_id)) {
                            const auto* zone = ams->FindZoneBySlot(slot->second);
                            if (zone && zone->SupportDrying() && !zone->zone_slots.empty()) {
                                p.dryer = slot->first * 1000 + *zone->zone_slots.begin();
                                const bool known = std::any_of(dryers.begin(), dryers.end(), [&p](const DryerInfo& d) { return d.key == p.dryer; });
                                if (!known) {
                                    DryerInfo d;
                                    d.key      = p.dryer;
                                    d.humidity = zone->humidity_percent;
                                    d.drying   = zone->dry_status.has_value() && *zone->dry_status == DevAms::DryStatus::Drying;
                                    dryers.push_back(d);
                                }
                            }
                            if (env_humidity < 0 && env_temp == -1000) {
                                if (const auto* env = ams->FindEnvZone()) {
                                    env_humidity = env->humidity_percent;
                                    if (env->current_temperature != INVALID_AMS_TEMPERATURE) { env_temp = (int) std::lround(env->current_temperature); }
                                }
                            }
                        }
                    }
                    if (tray) {
                        const std::string type = tray->get_display_filament_type();
                        // virtual trays do not always set is_exists, so a reported type counts as loaded
                        p.tray = tray->is_exists || (p.ext && !type.empty() && !tray->color.empty());
                        if (p.tray) {
                            p.colour = tray->get_color();
                            p.name   = wxString::FromUTF8(type);
                            if (!p.ext && fila->IsDetectRemainEnabled() && tray->is_remain_known())
                                p.remain = tray->remain;
                        }
                        p.readonly = !obj->is_fdm_type() || (!p.ext && DevFilaSystem::IsBBL_Filament(tray->tag_uid));
                    }
                }
            }
            // Studio DevNozzle::GetRelatedAmsSlot - on a direct rack the position addr is the slot addr of
            // the AMS the printer reports as connected to the rack, bound or not, so a bypass-fed position still sits in its dryer zone.
            if (p.dryer < 0) {
                for (auto& ams_entry : fila->GetAmsList()) {
                    DevAms* ams = ams_entry.second;
                    if (!ams || !ams->IsRackConnected()) continue;
                    const auto* zone = ams->FindZoneBySlot(addr);
                    if (zone && zone->SupportDrying() && !zone->zone_slots.empty()) {
                        int ams_int = -1;
                        try { ams_int = std::stoi(ams->GetAmsId()); } catch (...) { ams_int = -1; }
                        if (ams_int >= 0) {
                            p.dryer = ams_int * 1000 + *zone->zone_slots.begin();
                            if (std::none_of(dryers.begin(), dryers.end(), [&p](const DryerInfo& d) { return d.key == p.dryer; })) {
                                DryerInfo d;
                                d.key      = p.dryer;
                                d.humidity = zone->humidity_percent;
                                d.drying   = zone->dry_status.has_value() && *zone->dry_status == DevAms::DryStatus::Drying;
                                dryers.push_back(d);
                            }
                        }
                    }
                    break;
                }
            }
            pos.push_back(p);
        }
    }

    std::ostringstream sig;
    sig << env_humidity << '|' << env_temp << '|' << wxGetApp().dark_mode() << '#';
    for (const PosInfo& p : pos) {
        sig << p.nozzle << p.mounted << p.bound << p.ext << p.tray << p.feed << p.readonly << ',' << p.dryer << ','
            << (p.colour.IsOk() ? p.colour.GetAsString(wxC2S_HTML_SYNTAX).ToStdString() : std::string("-")) << ','
            << p.name.ToStdString() << ',' << p.diameter.ToStdString() << ',' << p.flow.ToStdString() << ',' << p.remain << ';';
    }
    for (const DryerInfo& d : dryers) { sig << 'D' << d.key << ',' << d.humidity << ',' << d.drying << ';'; }

    // Never carry a selection across a change of the bound AMS or tray.
    if (m_selected >= 0 && (m_selected >= (int) pos.size() || !pos[m_selected].bound ||
                            pos[m_selected].ams_id != m_pos[m_selected].ams_id || pos[m_selected].slot_id != m_pos[m_selected].slot_id)) {
        m_selected = -1;
        m_signature.clear();
        if (m_on_selection) m_on_selection();
    }
    m_pos          = std::move(pos);
    m_dryers       = std::move(dryers);
    m_env_humidity = env_humidity;
    m_env_temp     = env_temp;
    if (sig.str() != m_signature) {
        m_signature = sig.str();
        Refresh();
    }
}

void wgtDeviceRackFilament::Rescale()
{
    SetMinSize(WX_DIP_SIZE(RACK_FILA_W, RACK_FILA_H));
    SetMaxSize(WX_DIP_SIZE(RACK_FILA_W, RACK_FILA_H));
    m_edit_icon.msw_rescale();
    m_readonly_icon.msw_rescale();
    m_signature.clear();
    Refresh();
}

// Spacing for count positions: RACK_FILA_PITCH and RACK_FILA_CARD_W, narrower when more positions are
// reported than fit the view's width. Neighbouring positions sit in alternate rows, so a card can be
// almost two pitches wide.
void wgtDeviceRackFilament::CardGeometry(int count, int& pitch, int& card_w, int& x0) const
{
    const int width = GetClientSize().x;
    pitch  = FromDIP(RACK_FILA_PITCH);
    card_w = FromDIP(RACK_FILA_CARD_W);
    if (count > 1) {
        pitch  = std::min(pitch, std::max(1, (width - card_w) / (count - 1)));
        card_w = std::min(card_w, std::max(FromDIP(20), 2 * pitch - FromDIP(4)));
        pitch  = std::min(FromDIP(RACK_FILA_PITCH), std::max(1, (width - card_w) / (count - 1)));
    }
    const int span = (std::max(count, 1) - 1) * pitch + card_w;
    x0 = std::max(card_w / 2, (width - span) / 2 + card_w / 2);
}

// picking a position for Load / Unload
int wgtDeviceRackFilament::HitTestCard(const wxPoint& pt) const
{
    const int count = (int) m_pos.size();
    if (count == 0) return -1;
    int pitch = 0, card_w = 0, x0 = 0;
    CardGeometry(count, pitch, card_w, x0);
    const int card_h = FromDIP(RACK_FILA_CARD_H);
    for (int idx = 0; idx < count; ++idx) {
        const int top = FromDIP((idx + 1) % 2 == 0 ? RACK_FILA_TOP_Y : RACK_FILA_BOTTOM_Y);
        const wxRect rc(x0 + idx * pitch - card_w / 2, top, card_w, card_h);
        if (rc.Contains(pt)) return idx;
    }
    return -1;
}

void wgtDeviceRackFilament::OnLeftDown(wxMouseEvent& evt)
{
    const int idx = HitTestCard(evt.GetPosition());
    if (idx < 0 && m_on_dryer) { // the dryer box or its chip, outside the cards
        for (const auto& r : m_dryer_rects) {
            if (r.first.Contains(evt.GetPosition())) {
                const std::string ams_id = r.second;
                CallAfter([this, ams_id]() { if (m_on_dryer) m_on_dryer(ams_id); });
                evt.Skip();
                return;
            }
        }
    }
    const int  sel  = (idx >= 0 && m_pos[idx].bound && !m_pos[idx].ams_id.empty()) ? idx : -1;
    const bool edit = sel >= 0 && m_pos[sel].has_settings() &&
                      (sel == m_selected || (sel < (int) m_edit_rects.size() && m_edit_rects[sel].Contains(evt.GetPosition())));
    if (sel != m_selected) {
        m_selected = sel;
        Refresh();
        if (m_on_selection) m_on_selection();
    }
    if (edit && m_on_edit) m_on_edit(m_pos[sel].ams_id, m_pos[sel].slot_id);
    evt.Skip();
}

bool wgtDeviceRackFilament::GetSelection(std::string& ams_id, std::string& slot_id) const
{
    ams_id.clear();
    slot_id.clear();
    if (m_selected < 0 || m_selected >= (int) m_pos.size()) return false;
    const PosInfo& p = m_pos[m_selected];
    if (!p.bound || p.ams_id.empty()) return false;
    ams_id  = p.ams_id;
    slot_id = p.slot_id;
    return true;
}

void wgtDeviceRackFilament::OnPaint(wxPaintEvent& WXUNUSED(evt))
{
    wxPaintDC pdc(this);
    const wxSize size = GetClientSize();
    if (size.x <= 0 || size.y <= 0) return;

    wxBitmap   bmp(size.x, size.y);
#ifdef __WXMSW__
    bmp.SetScaleFactor(GetDPIScaleFactor()); // text in a memory DC is sized by its bitmap's scale factor
#endif
    wxMemoryDC memdc(bmp);
    memdc.SetBackground(wxBrush(GetBackgroundColour()));
    memdc.Clear();
    {
        wxGCDC dc(memdc);
        Render(dc);
    }
    pdc.Blit(0, 0, size.x, size.y, &memdc, 0, 0);
    memdc.SelectObject(wxNullBitmap);
}

// A small drawn droplet followed by "NN%", and a second line under it.
void wgtDeviceRackFilament::DrawHumidityChip(wxDC& dc, int x, int y, int humidity, const wxString& second_line, const wxColour& second_clr, bool one_line)
{
    const bool     dark     = wxGetApp().dark_mode();
    const wxColour text_clr = dark ? wxColour("#EFEFF0") : wxColour("#262E30");

    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(wxColour("#4A90E2")));
    const int r = std::max(2, FromDIP(4));
    const int dcx = x + FromDIP(5);
    const int dcy = y + FromDIP(9);
    wxPoint drop[3] = { wxPoint(dcx, dcy - FromDIP(8)), wxPoint(dcx - r, dcy), wxPoint(dcx + r, dcy) };
    dc.DrawPolygon(3, drop);
    dc.DrawCircle(dcx, dcy, r);

    dc.SetFont(Label::Body_12);
    dc.SetTextForeground(text_clr);
    const wxString hum = humidity >= 0 ? wxString::Format("%d%%", humidity) : wxString("--%");
    dc.DrawText(hum, x + FromDIP(13), y + FromDIP(1));
    const int line_h = dc.GetTextExtent(hum).y;
    if (one_line && !second_line.empty()) { // "NN%  Drying" on one line
        dc.SetTextForeground(second_clr);
        dc.DrawText(second_line, x + FromDIP(13) + dc.GetTextExtent(hum).x + FromDIP(6), y + FromDIP(1));
        return;
    }
    if (!second_line.empty()) {
        dc.SetFont(Label::Body_12);
        dc.SetTextForeground(second_clr);
        dc.DrawText(second_line, x + FromDIP(2), y + FromDIP(3) + line_h);
    }
}

void wgtDeviceRackFilament::Render(wxDC& dc)
{
    const bool     dark      = wxGetApp().dark_mode();
    const wxColour text_clr  = dark ? wxColour("#EFEFF0") : wxColour("#262E30");
    const wxColour muted_clr("#999999");
    const wxColour card_bg   = dark ? wxColour("#2D2D31") : wxColour("#F7F7F7");
    const wxColour card_line = dark ? wxColour("#45454D") : wxColour("#E6E6E6");
    const wxColour pill_bg   = dark ? wxColour("#3E3E45") : wxColour("#E9E9E9");
    const wxColour dryer_bg  = dark ? wxColour("#38383E") : wxColour("#E4E4E4");
    const wxColour empty_clr("#C8C8C8");
    const wxColour feed_off("#D0D0D0");
    const wxColour teal("#009688");

    const int count = (int) m_pos.size();
    if (count == 0) {
        dc.SetFont(Label::Body_13);
        dc.SetTextForeground(muted_clr);
        const wxString msg = _L("Waiting for filament information from the printer");
        const wxSize   ts  = dc.GetTextExtent(msg);
        dc.DrawText(msg, (GetClientSize().x - ts.x) / 2, (GetClientSize().y - ts.y) / 2);
        return;
    }

    int pitch = 0, card_w = 0, x0 = 0;
    CardGeometry(count, pitch, card_w, x0);
    const int card_h = FromDIP(RACK_FILA_CARD_H);
    auto cx    = [&](int idx) { return x0 + idx * pitch; };                                    // idx 0-based
    auto top_y = [&](int idx) { return FromDIP((idx + 1) % 2 == 0 ? RACK_FILA_TOP_Y : RACK_FILA_BOTTOM_Y); };
    auto white_ish = [](const wxColour& c) { return c.Red() > 230 && c.Green() > 230 && c.Blue() > 230; };

    // dryer boxes behind their positions, with the dryer chip at the right edge
    m_dryer_rects.clear();
    for (const DryerInfo& d : m_dryers) {
        int min_idx = -1, max_idx = -1;
        for (int idx = 0; idx < count; ++idx) {
            if (m_pos[idx].dryer != d.key) continue;
            if (min_idx < 0) min_idx = idx;
            max_idx = idx;
        }
        if (min_idx < 0) continue;
        const int left  = cx(min_idx) - card_w / 2 - FromDIP(8);
        const int right = cx(max_idx) + card_w / 2 + FromDIP(8);
        const int top   = top_y(min_idx) - FromDIP(8);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(dryer_bg));
        dc.DrawRoundedRectangle(wxRect(left, top, right - left, card_h + FromDIP(16)), FromDIP(6));
        // one line above the box, where the next card cannot cover it
        DrawHumidityChip(dc, left + FromDIP(4), std::max(0, top - FromDIP(20)), d.humidity, d.drying ? _L("Drying") : wxString(), teal, true);
        m_dryer_rects.emplace_back(wxRect(left, std::max(0, top - FromDIP(22)), right - left, card_h + FromDIP(38)), std::to_string(d.key / 1000));
    }

    // ambient sensor chip on the left
    if (m_env_humidity >= 0 || m_env_temp != -1000) {
        const wxString temp = m_env_temp != -1000 ? wxString::Format("%d", m_env_temp) + wxString::FromUTF8("\xE2\x84\x83") : wxString();
        DrawHumidityChip(dc, FromDIP(8), FromDIP(74), m_env_humidity, temp, text_clr);
    }

    // feed lines first, so the cards and hotends sit on top of them
    const int nozzle_y = FromDIP(RACK_FILA_NOZZLE_Y);
    for (int idx = 0; idx < count; ++idx) {
        const PosInfo& p = m_pos[idx];
        const int y_from = top_y(idx) + card_h;
        if (p.feed && p.tray) {
            dc.SetPen(wxPen(white_ish(p.colour) ? wxColour("#CCCCCC") : p.colour, std::max(2, FromDIP(2))));
        } else {
            dc.SetPen(wxPen(feed_off, std::max(1, FromDIP(1)), wxPENSTYLE_SHORT_DASH));
        }
        dc.DrawLine(cx(idx), y_from, cx(idx), nozzle_y + FromDIP(2));
    }

    m_edit_rects.assign(count, wxRect());
    for (int idx = 0; idx < count; ++idx) {
        const PosInfo& p  = m_pos[idx];
        const wxRect   rc(cx(idx) - card_w / 2, top_y(idx), card_w, card_h);

        // card (the picked one gets a green outline)
        dc.SetPen(idx == m_selected ? wxPen(wxColour("#00AE42"), std::max(2, FromDIP(2))) : wxPen(card_line, 1));
        dc.SetBrush(wxBrush(card_bg));
        dc.DrawRoundedRectangle(rc, FromDIP(6));

        // number pill, Ext tag
        dc.SetFont(Label::Body_10);
        const wxString num = wxString::Format("%d", idx + 1);
        const wxSize   ns  = dc.GetTextExtent(num);
        const wxRect   pill(rc.x + FromDIP(6), rc.y + FromDIP(6), std::max(FromDIP(15), ns.x + FromDIP(6)), ns.y + FromDIP(2));
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(pill_bg));
        dc.DrawRoundedRectangle(pill, pill.height / 2.0);
        dc.SetTextForeground(text_clr);
        dc.DrawText(num, pill.x + (pill.width - ns.x) / 2, pill.y + (pill.height - ns.y) / 2);
        if (p.remain >= 0) {
            const wxString percent = wxString::Format("%d%%", p.remain);
            const wxSize size = dc.GetTextExtent(percent);
            const int x = rc.GetRight() - FromDIP(5) - size.x;
            if (x > pill.GetRight())
                dc.DrawText(percent, x, pill.y + (pill.height - size.y) / 2);
        } else if (p.ext) {
            wxFont ext_font = Label::Body_10;
            ext_font.SetStyle(wxFONTSTYLE_ITALIC);
            dc.SetFont(ext_font);
            dc.SetTextForeground(muted_clr);
            const wxString ext = _L("Ext");
            const wxSize   es  = dc.GetTextExtent(ext);
            dc.DrawText(ext, rc.GetRight() - FromDIP(6) - es.x, pill.y + (pill.height - es.y) / 2);
        }

        // spool: filament colour with a hub, or a dashed outline when the slot is empty
        const int sr  = std::min(FromDIP(22), std::max(FromDIP(6), card_w / 2 - FromDIP(6)));
        const int scx = cx(idx);
        const int scy = rc.y + FromDIP(28) + sr;
        if (p.tray) {
            dc.SetPen(wxPen(white_ish(p.colour) ? wxColour("#CCCCCC") : p.colour.ChangeLightness(80), 1));
            dc.SetBrush(wxBrush(p.colour));
            dc.DrawCircle(scx, scy, sr);
            dc.SetPen(wxPen(wxColour("#BDBDBD"), 1));
            dc.SetBrush(*wxWHITE_BRUSH);
            dc.DrawCircle(scx, scy, FromDIP(8));
        } else {
            dc.SetPen(wxPen(empty_clr, std::max(1, FromDIP(1)), wxPENSTYLE_SHORT_DASH));
            dc.SetBrush(*wxTRANSPARENT_BRUSH);
            dc.DrawCircle(scx, scy, sr);
            dc.DrawCircle(scx, scy, FromDIP(8));
        }

        // name strip
        const int strip_h = FromDIP(26);
        const int strip_y = rc.GetBottom() - strip_h;
        const int name_x  = rc.x + FromDIP(6);
        int       name_r  = rc.GetRight() - FromDIP(6);
        dc.SetPen(wxPen(card_line, 1));
        dc.DrawLine(rc.x + 1, strip_y, rc.GetRight(), strip_y);
        if (p.has_settings()) {
            const ScalableBitmap& icon = p.readonly ? m_readonly_icon : m_edit_icon;
            const wxSize          is   = icon.GetBmpSize();
            name_r -= is.x;
            dc.DrawBitmap(icon.bmp(), name_r, strip_y + (strip_h - is.y) / 2);
            name_r -= FromDIP(2);
            m_edit_rects[idx] = wxRect(rc.GetRight() - strip_h, strip_y, strip_h, strip_h);
        }
        dc.SetFont(Label::Body_12);
        wxString name = p.tray ? (p.name.empty() ? wxString("?") : p.name) : _L("Empty");
        name = wxControl::Ellipsize(name, dc, wxELLIPSIZE_END, std::max(1, name_r - name_x));
        dc.SetTextForeground(p.tray ? text_clr : muted_clr);
        dc.DrawText(name, name_x, strip_y + (strip_h - dc.GetTextExtent(name).y) / 2);
    }

    // hotends under the feed lines; the one on the toolhead is drawn hollow
    for (int idx = 0; idx < count; ++idx) {
        const PosInfo& p  = m_pos[idx];
        const int      ix = cx(idx) - FromDIP(12);
        const int      iy = nozzle_y;
        auto P = [this, ix, iy](int px, int py) { return wxPoint(ix + FromDIP(px), iy + FromDIP(py)); };
        wxPoint tip[4] = { P(8, 20), P(16, 20), P(14, 28), P(10, 28) };
        if (p.mounted) {
            dc.SetPen(wxPen(empty_clr, std::max(1, FromDIP(1))));
            dc.SetBrush(wxBrush(GetBackgroundColour()));
            dc.DrawRoundedRectangle(wxRect(P(5, 2), P(19, 20)), FromDIP(2));
            dc.DrawPolygon(4, tip);
        } else if (p.nozzle) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(wxColour("#3A3A3A")));
            dc.DrawRoundedRectangle(wxRect(P(5, 2), P(19, 20)), FromDIP(2));
            dc.SetBrush(wxBrush(p.feed && p.tray ? p.colour : empty_clr));
            dc.DrawRectangle(wxRect(P(10, 4), P(14, 18)));
            dc.SetBrush(wxBrush(wxColour("#8C8C8C")));
            dc.DrawPolygon(4, tip);
        } else {
            dc.SetPen(wxPen(empty_clr, std::max(1, FromDIP(1)), wxPENSTYLE_SHORT_DASH));
            dc.SetBrush(wxBrush(GetBackgroundColour()));
            dc.DrawRoundedRectangle(wxRect(P(5, 2), P(19, 20)), FromDIP(2));
            dc.DrawPolygon(4, tip);
        }

        // "0.4" over the flow type, grey for the hotend on the toolhead
        dc.SetFont(Label::Body_10);
        dc.SetTextForeground(p.mounted ? wxColour("#AAAAAA") : (p.nozzle ? text_clr : muted_clr));
        int y = iy + FromDIP(38);
        auto centred = [&](const wxString& t) {
            const wxSize ts = dc.GetTextExtent(t);
            dc.DrawText(t, cx(idx) - ts.x / 2, y);
            y += ts.y;
        };
        if (p.nozzle) {
            centred(p.diameter.empty() ? wxString("--") : p.diameter);
            if (!p.flow.empty()) centred(p.flow);
        } else {
            centred("--");
        }
    }
}

class wgtDeviceNozzleRackTitle : public StaticBox
{
public:
    wgtDeviceNozzleRackTitle(wxWindow* parent, const wxString& title) : StaticBox(parent)
    {
        SetBackgroundColour(WGT_GREY200);
        SetBorderColor(*wxWHITE);
        SetCornerRadius(0);

        m_title_label = new Label(this, title);
        m_title_label->SetFont(Label::Body_14);
        m_title_label->SetBackgroundColour(WGT_GREY200);

        wxSizer* title_sizer = new wxBoxSizer(wxHORIZONTAL);
        title_sizer->AddStretchSpacer();
        title_sizer->Add(m_title_label, 0, wxEXPAND | wxALIGN_CENTER | wxTOP | wxBOTTOM, FromDIP(5));
        title_sizer->AddStretchSpacer();
        SetSizer(title_sizer);
    };

public:
    void SetLabel(const wxString& new_label) { m_title_label->SetLabel(new_label); }

private:
    Label* m_title_label;
};


void wgtDeviceNozzleRackToolHead::CreateGui()
{
    wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);

    // Create Header
    wgtDeviceNozzleRackTitle* title_box = new wgtDeviceNozzleRackTitle(this, _L("Toolhead"));
    mainSizer->Add(title_box, 0, wxEXPAND | wxTOP);
    mainSizer->AddStretchSpacer();

    // Image
    m_extruder_nozzle_empty = new ScalableBitmap(this, "dev_rack_toolhead_empty", 98);
    m_extruder_nozzle_normal = new ScalableBitmap(this, "dev_rack_toolhead_normal", 98);
    m_toolhead_icon = new wxStaticBitmap(this, wxID_ANY, m_extruder_nozzle_empty->bmp(), wxDefaultPosition, WX_DIP_SIZE(98, 98));
    mainSizer->Add(m_toolhead_icon, 0, wxALIGN_CENTRE_HORIZONTAL | wxTOP, FromDIP(20));

    // Nozzle info
    m_nozzle_diamenter_label = new Label(this);
    m_nozzle_diamenter_label->SetFont(Label::Body_13);
    m_nozzle_diamenter_label->SetBackgroundColour(*wxWHITE);
    mainSizer->Add(m_nozzle_diamenter_label, 0, wxALIGN_CENTRE_HORIZONTAL | wxBOTTOM | wxTOP, FromDIP(5));

    m_nozzle_flowtype_label = new Label(this);
    m_nozzle_flowtype_label->SetFont(Label::Body_13);
    m_nozzle_flowtype_label->SetBackgroundColour(*wxWHITE);
    mainSizer->Add(m_nozzle_flowtype_label, 0, wxALIGN_CENTRE_HORIZONTAL);
    mainSizer->AddStretchSpacer();

    // Set sizer
    SetSizer(mainSizer);
    SetMaxSize(WX_DIP_SIZE(132, -1));
    SetMinSize(WX_DIP_SIZE(132, -1));
    SetSize(WX_DIP_SIZE(132, -1));
}

void wgtDeviceNozzleRackToolHead::UpdateToolHeadInfo(const DevNozzle& extruder_nozzle)
{
    /* Labels */
    if (extruder_nozzle.IsEmpty())
    {
        m_nozzle_diamenter_label->Show(false);
        m_nozzle_flowtype_label->SetLabel(_L("Empty"));
    }
    else if (extruder_nozzle.IsUnknown())
    {
        m_nozzle_diamenter_label->Show(false);
        m_nozzle_flowtype_label->SetLabel(_L("Unknown"));
    }
    else if (extruder_nozzle.IsAbnormal())
    {
        m_nozzle_diamenter_label->Show(false);
        m_nozzle_flowtype_label->SetLabel(_L("Error"));
    }
    else /*extruder_nozzle.IsNormal()*/
    {
        m_nozzle_diamenter_label->Show(true);
        m_nozzle_diamenter_label->SetLabel(extruder_nozzle.GetNozzleDiameterStr());
        m_nozzle_flowtype_label->SetLabel(extruder_nozzle.GetNozzleFlowTypeStr());
    }

    /* Icon*/
    bool extruder_exist = !extruder_nozzle.IsEmpty();
    if (m_extruder_nozzle_exist != extruder_exist)
    {
        m_extruder_nozzle_exist = extruder_exist;
        m_filament_color = extruder_nozzle.GetFilamentColor();
        m_toolhead_icon->SetBitmap(m_extruder_nozzle_exist ? SetNozzleBmpColor(m_extruder_nozzle_normal->bmp(), m_filament_color) : m_extruder_nozzle_empty->bmp());
        m_toolhead_icon->Refresh();
    }
}

void wgtDeviceNozzleRackToolHead::Rescale()
{
    m_extruder_nozzle_normal->msw_rescale();
    m_extruder_nozzle_empty->msw_rescale();
    m_toolhead_icon->SetBitmap(m_extruder_nozzle_exist ? SetNozzleBmpColor(m_extruder_nozzle_normal->bmp(), m_filament_color) : m_extruder_nozzle_empty->bmp());

    Layout();
    Refresh();
}

void wgtDeviceNozzleRackArea::CreateGui()
{
    wxSizer* main_sizer = new wxBoxSizer(wxVERTICAL);

    // Create Header
    m_title_nozzle_rack = new wgtDeviceNozzleRackTitle(this, _L("Induction Hotend Rack"));
    main_sizer->Add(m_title_nozzle_rack, 0, wxEXPAND | wxTOP);

    // Create Simple Book
    m_simple_book = new wxSimplebook(this, wxID_ANY);

    wxSizer* content_sizer = new wxBoxSizer(wxVERTICAL);

    m_panel_content = new wxPanel(m_simple_book, wxID_ANY);
    m_panel_content->SetBackgroundColour(*wxWHITE);
    m_panel_refresh = new wxPanel(m_simple_book, wxID_ANY);
    m_panel_refresh->SetBackgroundColour(*wxWHITE);

    // Create Hotends ans Rack Position Panel
    wxSizer* hotends_rack_sizer = new wxBoxSizer(wxHORIZONTAL);

    // Hotends
    m_hotends_sizer = new wxBoxSizer(wxVERTICAL);
    m_arow_nozzles_box = CreateNozzleBox( { 0, 2, 4});
    m_brow_nozzles_box = CreateNozzleBox( { 1, 3, 5});
    m_hotends_sizer->Add(m_arow_nozzles_box);
    m_hotends_sizer->Add(m_brow_nozzles_box);
    hotends_rack_sizer->Add(m_hotends_sizer, 0, wxLEFT, FromDIP(8));

    // Rack
    m_rack_pos_panel = new wgtDeviceNozzleRackPos(m_panel_content);
    hotends_rack_sizer->Add(m_rack_pos_panel, 0, wxEXPAND);
    content_sizer->Add(hotends_rack_sizer, 0);

    wxSizer* btn_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_btn_hotends_infos = new Button(m_panel_content, _L("Hotends Info"));
    m_btn_hotends_infos->SetFont(Label::Body_12);
    m_btn_hotends_infos->SetBackgroundColor(s_button_style_gray());
    m_btn_hotends_infos->SetBackgroundColour(*wxWHITE);
    m_btn_hotends_infos->Bind(wxEVT_BUTTON, &wgtDeviceNozzleRackArea::OnBtnHotendsInfos, this);

    m_btn_read_all = new Button(m_panel_content, _L("Read All"));
    m_btn_read_all->SetFont(Label::Body_12);
    m_btn_read_all->SetBackgroundColor(s_button_style_gray());
    m_btn_read_all->SetBackgroundColour(*wxWHITE);
    m_btn_read_all->Bind(wxEVT_BUTTON, &wgtDeviceNozzleRackArea::OnBtnReadAll, this);

    btn_sizer->Add(m_btn_hotends_infos, 0, wxLEFT);
    btn_sizer->Add(m_btn_read_all, 0, wxLEFT, FromDIP(5));
    content_sizer->Add(btn_sizer, 0, wxLEFT, FromDIP(10));

    /* refresh panel */
    wxSizer* refresh_sizer = CreateRefreshBook(m_panel_refresh);

    m_panel_content->SetSizer(content_sizer);
    m_panel_refresh->SetSizer(refresh_sizer);
    m_simple_book->AddPage(m_panel_content, "Content");
    m_simple_book->AddPage(m_panel_refresh, "Refresh");
    main_sizer->Add(m_simple_book, 1, wxEXPAND);

    m_simple_book->SetSelection(0);

    SetSizer(main_sizer);
    Layout();
    Fit();
}

wxSizer* wgtDeviceNozzleRackArea::CreateRefreshBook(wxPanel* parent)
{
    wxSizer* refresh_sizer = new wxBoxSizer(wxVERTICAL);

    std::vector<std::string> list{"ams_rfid_1", "ams_rfid_2", "ams_rfid_3", "ams_rfid_4"};
    m_refresh_icon = new AnimaIcon(parent, wxID_ANY, list, "refresh_printer", 100);
    m_refresh_icon->SetMinSize(wxSize(FromDIP(25), FromDIP(25)));

    wxSizer* progress_sizer = new wxBoxSizer(wxHORIZONTAL);

    Label* progress_prefix = new Label(parent, _L("Reading "));
    progress_prefix->SetBackgroundColour(*wxWHITE);
    m_progress_refresh = new Label(parent, "(1/6)");
    m_progress_refresh->SetFont(Label::Body_14);
    m_progress_refresh->SetBackgroundColour(*wxWHITE);
    m_progress_refresh->SetForegroundColour(*wxGREEN);
    Label* progress_suffix = new Label(parent, " ...");
    progress_suffix->SetBackgroundColour(*wxWHITE);

    progress_sizer->Add(progress_prefix, 0, wxLEFT);
    progress_sizer->Add(m_progress_refresh, 0, wxLEFT);
    progress_sizer->Add(progress_suffix, 0, wxLEFT);

    Label* refresh_tip = new Label(parent, _L("Please wait"));
    refresh_tip->SetBackgroundColour(*wxWHITE);

    refresh_sizer->Add(0, 0, 1, wxEXPAND, 0);
    refresh_sizer->Add(m_refresh_icon, 0, wxALIGN_CENTER_HORIZONTAL, 0);
    refresh_sizer->Add(progress_sizer, 0, wxALIGN_CENTER_HORIZONTAL, FromDIP(0));
    refresh_sizer->Add(refresh_tip, 0, wxALIGN_CENTER_HORIZONTAL, FromDIP(0));
    refresh_sizer->Add(0, 0, 1, wxEXPAND, 0);

    return refresh_sizer;
}

StaticBox* wgtDeviceNozzleRackArea::CreateNozzleBox(const std::vector<int> nozzle_idxes)
{
    StaticBox* nozzle_box = new StaticBox(m_panel_content);
    nozzle_box->SetBackgroundColor(*wxWHITE);
    nozzle_box->SetBorderColor(*wxWHITE);
    nozzle_box->SetCornerRadius(0);

    wxSizer* h_sizer = new wxBoxSizer(wxHORIZONTAL);
    for (auto start_idx : nozzle_idxes)
    {
        wgtDeviceNozzleRackNozzleItem* nozzle_item = new wgtDeviceNozzleRackNozzleItem(nozzle_box, start_idx);
        m_nozzle_items[start_idx] = nozzle_item;
        h_sizer->Add(nozzle_item, 0, wxALL, FromDIP(8));
    }

    nozzle_box->SetSizer(h_sizer);
    return nozzle_box;
}

static void s_update_title(const std::shared_ptr<DevNozzleRack> rack, wgtDeviceNozzleRackTitle* title_label)
{
    wxString title = _L("Induction Hotend Rack");
    if (rack && (rack->GetReadingCount() > 0))
    {
        // TRN %d/%d is the hotend being read and the number of hotends to read.
        title = wxString::Format(_L("Induction Hotend Rack: Reading %d/%d"), rack->GetReadingIdx(), rack->GetReadingCount());
    }

    title_label->SetLabel(title);
}

#if 0
static void s_update_readall_btn(const std::shared_ptr<DevNozzleRack> rack, Button* btn)
{
    wxString label = _L("Read All");
    if (rack && rack->HasUnreliableNozzles())
    {
        label += "*";
    }

    if (btn->GetLabel() != label)
    {
        btn->SetLabel(label);
    }

    btn->Enable(rack->CtrlCanReadAll());
};
#endif

void wgtDeviceNozzleRackArea::UpdateNozzleItems(const std::unordered_map<int, wgtDeviceNozzleRackNozzleItem*>& nozzle_items,
    std::shared_ptr<DevNozzleRack> nozzle_rack)
{
    for (auto iter : nozzle_items)
    {
        iter.second->UpdateInfo(nozzle_rack);
    }

    /*update nozzle possition and background*/
    if (nozzle_rack->GetReadingCount() != 0)
    {
        m_progress_refresh->SetLabel(wxString::Format("(%d/%d)", nozzle_rack->GetReadingIdx(), nozzle_rack->GetReadingCount()));
        if(!m_refresh_icon->IsPlaying()) {
            m_simple_book->SetSelection(1);
            m_refresh_icon->Play();
        }
        return;
    } else{
        m_refresh_icon->Stop();
        m_simple_book->SetSelection(0);
    }

    const DevNozzleRack::RackPos new_pos = nozzle_rack->GetPosition();
    const DevNozzleRack::RackStatus new_status = nozzle_rack->GetStatus();
    if (m_rack_pos != new_pos || m_rack_status != new_status)
    {
        m_rack_pos = new_pos;
        m_rack_status = new_status;
        if (m_rack_status == DevNozzleRack::RACK_STATUS_IDLE)
        {
            m_hotends_sizer->Clear();
            if (m_rack_pos == DevNozzleRack::RACK_POS_B_TOP)
            {
                m_hotends_sizer->Add(m_brow_nozzles_box);
                m_hotends_sizer->Add(m_arow_nozzles_box);
            }
            else if (m_rack_pos == DevNozzleRack::RACK_POS_A_TOP)
            {
                m_hotends_sizer->Add(m_arow_nozzles_box);
                m_hotends_sizer->Add(m_brow_nozzles_box);
            }
            else
            {
                m_hotends_sizer->Add(m_arow_nozzles_box);
                m_hotends_sizer->Add(m_brow_nozzles_box);
            }
        }
    }
}

void wgtDeviceNozzleRackArea::UpdateRackInfo(std::weak_ptr<DevNozzleRack> rack)
{
    m_nozzle_rack = rack;
    const auto& nozzle_rack = rack.lock();
    if (nozzle_rack)
    {
        // s_update_title(nozzle_rack, m_title_nozzle_rack);
        UpdateNozzleItems(m_nozzle_items, nozzle_rack);
        m_rack_pos_panel->UpdateRackPos(nozzle_rack);
        m_btn_read_all->Enable(nozzle_rack->CtrlCanReadAll());
    }

    if (m_rack_upgrade_dlg && m_rack_upgrade_dlg->IsShown())
    {
        m_rack_upgrade_dlg->UpdateRackInfo(nozzle_rack);
    }
};

void wgtDeviceNozzleRackArea::OnBtnHotendsInfos(wxCommandEvent& evt)
{
    const auto& nozzle_rack = m_nozzle_rack.lock();
    if (nozzle_rack)
    {
        m_rack_upgrade_dlg = new wgtDeviceNozzleRackUpgradeDlg((wxWindow*)wxGetApp().mainframe, nozzle_rack);
        m_rack_upgrade_dlg->ShowModal();

        delete m_rack_upgrade_dlg;
        m_rack_upgrade_dlg = nullptr;
    }

    evt.Skip();
}

void wgtDeviceNozzleRackArea::OnBtnReadAll(wxCommandEvent& evt)
{
    if (const auto nozzle_rack = m_nozzle_rack.lock())
    {
        nozzle_rack->CtrlRackReadAll(true);
    }

    evt.Skip();
}

void wgtDeviceNozzleRackArea::Rescale()
{
    for (auto item : m_nozzle_items)
    {
        item.second->Rescale();
    }

    m_rack_pos_panel->Rescale();
    m_btn_hotends_infos->Rescale();
    m_btn_read_all->Rescale();
}

static void s_set_bg_style(StaticBox* box,
    ScalableButton* btn,
    Label* label_row,
    Label* label_row_status,
    const wxColour& clr)
{
    box->SetBorderColor(clr);
    box->SetBackgroundColor(clr);
    btn->SetBackgroundColour(clr);
    label_row->SetBackgroundColour(clr);
    label_row_status->SetBackgroundColour(clr);
}

void wgtDeviceNozzleRackPos::CreateGui()
{
    // RowA
    m_rowup_panel = new StaticBox(this, wxID_ANY);
    m_rowup_panel->SetCornerRadius(0);

    wxBoxSizer* rowa_sizer = new wxBoxSizer(wxVERTICAL);
    rowa_sizer->AddStretchSpacer();
    m_btn_rowup = new ScalableButton(m_rowup_panel, wxID_ANY, "dev_rack_row_up", wxEmptyString, wxDefaultSize, wxDefaultPosition, wxBU_EXACTFIT | wxNO_BORDER, false, 25);
    m_btn_rowup->Bind(wxEVT_ENTER_WINDOW, [this](auto&) { SetCursor(wxCURSOR_HAND); });
    m_btn_rowup->Bind(wxEVT_LEAVE_WINDOW, [this](auto&) { SetCursor(wxCURSOR_ARROW); });
    m_btn_rowup->Bind(wxEVT_BUTTON, &wgtDeviceNozzleRackPos::OnMoveRackUp, this);
    rowa_sizer->Add(m_btn_rowup, 0, wxALIGN_CENTER | wxEXPAND | wxLEFT | wxRIGHT, FromDIP(10));

    m_label_rowup_status = new Label(m_rowup_panel);
    m_label_rowup_status->SetFont(Label::Body_12);
    m_label_rowup_status->Show(false);
    rowa_sizer->Add(m_label_rowup_status, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(10));

    m_label_rowup = new Label(m_rowup_panel);
    m_label_rowup->SetFont(Label::Body_14);
    rowa_sizer->Add(m_label_rowup, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(10));
    rowa_sizer->AddStretchSpacer();

    m_rowup_panel->SetSizer(rowa_sizer);

    // homing
    m_btn_homing = new ScalableButton(this, wxID_ANY, "dev_rack_home", wxEmptyString, wxDefaultSize, wxDefaultPosition, wxBU_EXACTFIT | wxNO_BORDER, false, 25);
    m_btn_homing->SetBackgroundColour(WGT_GREY200);
    m_btn_homing->Bind(wxEVT_ENTER_WINDOW, [this](auto&) { SetCursor(wxCURSOR_HAND); });
    m_btn_homing->Bind(wxEVT_LEAVE_WINDOW, [this](auto&) { SetCursor(wxCURSOR_ARROW); });
    m_btn_homing->Bind(wxEVT_BUTTON, &wgtDeviceNozzleRackPos::OnBtnHomingRack, this);

    // Row B
    m_rowbottom_panel = new StaticBox(this, wxID_ANY);
    m_rowbottom_panel->SetCornerRadius(0);

    wxBoxSizer* rowb_sizer = new wxBoxSizer(wxVERTICAL);
    rowb_sizer->AddStretchSpacer();

    m_btn_rowbottom_up = new ScalableButton(m_rowbottom_panel, wxID_ANY, "dev_rack_row_up", wxEmptyString, wxDefaultSize, wxDefaultPosition, wxBU_EXACTFIT | wxNO_BORDER, false, 25);
    m_btn_rowbottom_up->Bind(wxEVT_BUTTON, &wgtDeviceNozzleRackPos::OnMoveRackDown, this);
    m_btn_rowbottom_up->Bind(wxEVT_ENTER_WINDOW, [this](auto&) { SetCursor(wxCURSOR_HAND); });
    m_btn_rowbottom_up->Bind(wxEVT_LEAVE_WINDOW, [this](auto&) { SetCursor(wxCURSOR_ARROW); });
    rowb_sizer->Add(m_btn_rowbottom_up, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(10));

    m_label_rowbottom_status = new Label(m_rowbottom_panel);
    m_label_rowbottom_status->SetFont(Label::Body_12);
    m_label_rowbottom_status->Show(false);
    rowb_sizer->Add(m_label_rowbottom_status, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(10));

    m_label_rowbottom = new Label(m_rowbottom_panel);
    m_label_rowbottom->SetFont(Label::Body_14);
    rowb_sizer->Add(m_label_rowbottom, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(10));
    rowb_sizer->AddStretchSpacer();

    m_rowbottom_panel->SetSizer(rowb_sizer);

    // bg style
    SetBackgroundColour(*wxWHITE);
    s_set_bg_style(m_rowup_panel, m_btn_rowup, m_label_rowup, m_label_rowup_status, *wxWHITE);
    s_set_bg_style(m_rowbottom_panel, m_btn_rowbottom_up, m_label_rowbottom, m_label_rowbottom_status, *wxWHITE);

    // main sizer
    wxBoxSizer* main_sizer = new wxBoxSizer(wxVERTICAL);
    main_sizer->Add(m_rowup_panel, 1, wxALIGN_TOP | wxEXPAND | wxALIGN_CENTER);
    main_sizer->Add(m_btn_homing, 0, wxALIGN_CENTER | wxTOP | wxBOTTOM, FromDIP(10));
    main_sizer->Add(m_rowbottom_panel, 1, wxALIGN_BOTTOM | wxEXPAND | wxALIGN_CENTER);
    SetSizer(main_sizer);

    SetMinSize(WX_DIP_SIZE(85, -1));

    Layout();
    Fit();
}

void wgtDeviceNozzleRackPos::UpdateRackPos(const std::shared_ptr<DevNozzleRack>& rack)
{
    m_rack = rack;
    if (rack)
    {
        UpdateRackPos(rack->GetPosition(), rack->GetStatus(), rack->GetReadingCount() > 0);
    }
}

static void s_show_label(Label* label, const wxString& text)
{
    label->SetLabel(text);
    label->Show();
}

static void s_show_label(Label* label, const wxString& text, const wxColour& text_color)
{
    label->SetLabel(text);
    label->SetForegroundColour(StateColor::darkModeColorFor(text_color));
    label->Show();
}

void wgtDeviceNozzleRackPos::UpdateRackPos(DevNozzleRack::RackPos new_pos,
    DevNozzleRack::RackStatus new_status, bool is_reading)
{
    /* di*/
    if (is_reading)
    {
        s_show_label(m_label_rowup, L_RAW_A_STR, *wxBLACK);
        s_show_label(m_label_rowup_status, _L("Running..."));

        s_show_label(m_label_rowbottom, L_RAW_B_STR, *wxBLACK);
        s_show_label(m_label_rowbottom_status, _L("Running..."));

        m_btn_rowup->Show(false);
        m_btn_rowbottom_up->Show(false);

        m_rack_pos = DevNozzleRack::RACK_POS_UNKNOWN;
        m_rack_status = DevNozzleRack::RACK_STATUS_UNKNOWN;
        return;
    }

    if (new_pos != m_rack_pos || m_rack_status != new_status)
    {
        m_rack_pos = new_pos;
        m_rack_status = new_status;

        if (m_rack_status != DevNozzleRack::RACK_STATUS_IDLE)
        {
            s_show_label(m_label_rowup, L_RAW_A_STR, *wxBLACK);
            s_show_label(m_label_rowup_status, _L("Running..."));

            s_show_label(m_label_rowbottom, L_RAW_B_STR, *wxBLACK);
            s_show_label(m_label_rowbottom_status, _L("Running..."));

            m_btn_rowup->Show(false);
            m_btn_rowbottom_up->Show(false);
        }
        else
        {
            if (new_pos == DevNozzleRack::RACK_POS_A_TOP)
            {
                s_show_label(m_label_rowup, L_RAW_A_STR, s_hgreen_clr);
                s_show_label(m_label_rowup_status, _L("Raised"));

                m_rowbottom_panel->SetBorderColor(*wxWHITE);
                m_rowbottom_panel->SetBackgroundColor(*wxWHITE);
                s_show_label(m_label_rowbottom, L_RAW_B_STR, *wxBLACK);
                m_label_rowbottom_status->Show(false);

                m_btn_rowup->Show(false);
                m_btn_rowbottom_up->Show(true);
            }
            else if (new_pos == DevNozzleRack::RACK_POS_B_TOP)
            {
                s_show_label(m_label_rowup, L_RAW_B_STR, s_hgreen_clr);
                s_show_label(m_label_rowup_status, _L("Raised"));
                s_show_label(m_label_rowbottom, L_RAW_A_STR, *wxBLACK);
                m_label_rowbottom_status->Show(false);

                m_btn_rowup->Show(false);
                m_btn_rowbottom_up->Show(true);
            }
            else
            {
                s_show_label(m_label_rowup, L_RAW_A_STR, *wxBLACK);
                m_label_rowup_status->Show(false);

                s_show_label(m_label_rowbottom, L_RAW_B_STR, *wxBLACK);
                m_label_rowbottom_status->Show(false);

                m_btn_rowup->Show(true);
                m_btn_rowbottom_up->Show(true);
            }
        }

        Layout();
        Refresh();
    }
};

void wgtDeviceNozzleRackPos::OnMoveRackUp(wxCommandEvent& evt)
{
    auto rack = m_rack.lock();
    if (rack)
    {
        if (m_label_rowup->GetLabel() == L_RAW_A_STR)
        {
            rack->CtrlRackPosMove(DevNozzleRack::RACK_POS_A_TOP);
        }
        else if (m_label_rowup->GetLabel() == L_RAW_B_STR)
        {
            rack->CtrlRackPosMove(DevNozzleRack::RACK_POS_B_TOP);
        }
    }
    evt.Skip();
}

void wgtDeviceNozzleRackPos::OnMoveRackDown(wxCommandEvent& evt)
{
    auto rack = m_rack.lock();
    if (rack)
    {
        if (m_label_rowbottom->GetLabel() == L_RAW_A_STR)
        {
            rack->CtrlRackPosMove(DevNozzleRack::RACK_POS_A_TOP);
        }
        else if (m_label_rowbottom->GetLabel() == L_RAW_B_STR)
        {
            rack->CtrlRackPosMove(DevNozzleRack::RACK_POS_B_TOP);
        }
    }
    evt.Skip();
}

void wgtDeviceNozzleRackPos::OnBtnHomingRack(wxCommandEvent& evt)
{
    if (auto rack = m_rack.lock())
    {
        rack->CtrlRackPosGoHome();
    }
    evt.Skip();
}

void wgtDeviceNozzleRackPos::Rescale()
{
    m_btn_rowup->msw_rescale();
    m_btn_rowbottom_up->msw_rescale();
    m_btn_homing->msw_rescale();
}

wgtDeviceNozzleRackNozzleItem::wgtDeviceNozzleRackNozzleItem(wxWindow* parent, int nozzle_id)
    : StaticBox(parent, wxID_ANY), m_nozzle_id(nozzle_id)
{
    CreateGui();
}

void wgtDeviceNozzleRackNozzleItem::CreateGui()
{
    // Background
    SetCornerRadius(FromDIP(5));
    SetBackgroundColor(*wxWHITE);

    // Top H
    wxSizer *top_h_sizer = new wxBoxSizer(wxHORIZONTAL);

    m_nozzle_label_id = new Label(this);
    m_nozzle_label_id->SetFont(Label::Body_12);
    m_nozzle_label_id->SetBackgroundColour(*wxWHITE);
    m_nozzle_label_id->SetLabel(wxString::Format("%d", m_nozzle_id + 1));

    m_status             = NOZZLE_STATUS::NOZZLE_EMPTY;
    m_nozzle_empty_image = new ScalableBitmap(this, "dev_rack_nozzle_empty", 46);
    m_nozzle_icon = new wxStaticBitmap(this, wxID_ANY, m_nozzle_empty_image->bmp(), wxDefaultPosition, WX_DIP_SIZE_46);
    m_nozzle_icon->SetBackgroundColour(*wxWHITE);

    m_nozzle_selected_bitmap = new wxStaticBitmap(this, wxID_ANY, wxNullBitmap, wxDefaultPosition, WX_DIP_SIZE(20, 20));
    m_nozzle_selected_bitmap->SetBackgroundColour(*wxWHITE);

    top_h_sizer->Add(m_nozzle_label_id, 0, wxTOP | wxLEFT, FromDIP(6));
    top_h_sizer->AddStretchSpacer(1);
    top_h_sizer->Add(m_nozzle_icon, 0, wxTOP, FromDIP(10));
    top_h_sizer->AddStretchSpacer(1);
    top_h_sizer->Add(m_nozzle_selected_bitmap, 0, wxTOP | wxRIGHT, FromDIP(2));

    // Bottom V
    wxBoxSizer* bottom_v = new wxBoxSizer(wxVERTICAL);

    wxSizer* label_h_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_nozzle_label_1 = new Label(this);
    m_nozzle_label_1->SetFont(Label::Body_12);
    m_nozzle_label_1->SetBackgroundColour(*wxWHITE);
    m_nozzle_label_1->SetLabel(_L("Empty"));

    label_h_sizer->Add(m_nozzle_label_1, 0, wxALIGN_LEFT);

    auto status_icon = create_scaled_bitmap("dev_rack_nozzle_error_icon", this, 14);
    m_nozzle_status_icon = new wxStaticBitmap(this, wxID_ANY, status_icon, wxDefaultPosition, WX_DIP_SIZE(14, 14));
    m_nozzle_status_icon->Bind(wxEVT_LEFT_DOWN, &wgtDeviceNozzleRackNozzleItem::OnBtnNozzleStatus, this);
    m_nozzle_status_icon->Bind(wxEVT_ENTER_WINDOW, [this](auto&) { SetCursor(wxCURSOR_HAND); });
    m_nozzle_status_icon->Bind(wxEVT_LEAVE_WINDOW, [this](auto&) { SetCursor(wxCURSOR_ARROW); });
    m_nozzle_status_icon->SetBackgroundColour(*wxWHITE);
    m_nozzle_status_icon->Show(false);

    label_h_sizer->Add(m_nozzle_status_icon, 0, wxALIGN_CENTER | wxLEFT, FromDIP(2));
    bottom_v->Add(label_h_sizer, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, FromDIP(2));

    m_nozzle_label_2 = new Label(this);
    m_nozzle_label_2->SetFont(Label::Body_12);
    m_nozzle_label_2->SetBackgroundColour(*wxWHITE);
    bottom_v->Add(m_nozzle_label_2, 0, wxALIGN_CENTER_HORIZONTAL);

    // Main sizer
    wxSizer* main_sizer = new wxBoxSizer(wxVERTICAL);
    main_sizer->Add(top_h_sizer, 0, wxEXPAND);
    main_sizer->Add(bottom_v, 0, wxALIGN_CENTER_HORIZONTAL);
    SetSizer(main_sizer);

    SetMinSize(WGT_RACK_NOZZLE_SIZE);
    SetMaxSize(WGT_RACK_NOZZLE_SIZE);
    SetSize(WGT_RACK_NOZZLE_SIZE);
    Layout();
};

void wgtDeviceNozzleRackNozzleItem::SetSelected(bool selected)
{
    if (!m_enable_select){
        assert(false && "not support select");
        return;
    }

    if (m_is_selected != selected) {
        m_is_selected = selected;
        if (selected) {
            if (!m_nozzle_selected_image) {
                m_nozzle_selected_image = new ScalableBitmap(this, "dev_rack_nozzle_selected", 20);
            }

            m_nozzle_selected_bitmap->SetBitmap(m_nozzle_selected_image->bmp());
            SetBorderColor(StateColor::darkModeColorFor(s_hgreen_clr));
        } else {
            m_nozzle_selected_bitmap->SetBitmap(wxNullBitmap);
            SetBorderColor(StateColor::darkModeColorFor(s_gray_clr));
        }

        Refresh();
    }
}

void wgtDeviceNozzleRackNozzleItem::UpdateInfo(const std::shared_ptr<DevNozzleRack> rack, bool on_rack /*= true*/)
{
    m_rack = rack;

    if (rack) {
        const auto        &nozzle_info  = on_rack ? rack->GetNozzle(m_nozzle_id) : rack->GetNozzleSystem()->GetExtNozzle(m_nozzle_id);
        const wxString    &diameter_str = nozzle_info.GetNozzleDiameterStr();
        const wxString    &flowtype_str = nozzle_info.GetNozzleFlowTypeStr();
        const std::string &color        = nozzle_info.GetFilamentColor();

        /*check empty first*/
        if (nozzle_info.IsEmpty()) {
            SetNozzleStatus(NOZZLE_STATUS::NOZZLE_EMPTY, _L("Empty"), wxEmptyString, color);
        } else if (nozzle_info.IsNormal()) {
            SetNozzleStatus(NOZZLE_STATUS::NOZZLE_NORMAL, diameter_str, flowtype_str, color);
        } else if (nozzle_info.IsAbnormal()) {
            SetNozzleStatus(NOZZLE_STATUS::NOZZLE_ERROR, _L("Error"), wxEmptyString, color);
        } else if (nozzle_info.IsUnknown()) {
            SetNozzleStatus(NOZZLE_STATUS::NOZZLE_UNKNOWN, _L("Unknown"), wxEmptyString, color);
        }
    }
}

void wgtDeviceNozzleRackNozzleItem::SetNozzleStatus(NOZZLE_STATUS status, const wxString& str1, const wxString& str2, const std::string& color)
{
    if (m_status != status || m_filament_color != color)
    {
        m_status = status;
        m_filament_color = color;
        switch (status)
        {
        case Slic3r::GUI::wgtDeviceNozzleRackNozzleItem::NOZZLE_EMPTY:
        {
            if (!m_nozzle_empty_image) { m_nozzle_empty_image = new ScalableBitmap(this, "dev_rack_nozzle_empty", 46);}
            m_nozzle_icon->SetBitmap(m_nozzle_empty_image->bmp());
            break;
        }
        case Slic3r::GUI::wgtDeviceNozzleRackNozzleItem::NOZZLE_NORMAL:
        {
            if (!m_nozzle_normal_image) { m_nozzle_normal_image = new ScalableBitmap(this, "dev_rack_nozzle_normal", 46);}
            m_nozzle_icon->SetBitmap(SetNozzleBmpColor(m_nozzle_normal_image->bmp(), m_filament_color));
            break;
        }
        case Slic3r::GUI::wgtDeviceNozzleRackNozzleItem::NOZZLE_UNKNOWN:
        {
            if (!m_nozzle_unknown_image) { m_nozzle_unknown_image = new ScalableBitmap(this, "dev_rack_nozzle_unknown", 46);}
            m_nozzle_icon->SetBitmap(m_nozzle_unknown_image->bmp());
            break;
        }
        case Slic3r::GUI::wgtDeviceNozzleRackNozzleItem::NOZZLE_ERROR:
        {
            if (!m_nozzle_error_image) { m_nozzle_error_image = new ScalableBitmap(this, "dev_rack_nozzle_error", 46);}
            m_nozzle_icon->SetBitmap(m_nozzle_error_image->bmp());
            break;
        }
        default:
        {
            break;
        }
        }

        if (status == wgtDeviceNozzleRackNozzleItem::NOZZLE_ERROR)
        {
            m_nozzle_label_1->SetForegroundColour(StateColor::darkModeColorFor(s_red_clr));
            m_nozzle_status_icon->Show(true);
        }
        else
        {
            m_nozzle_label_1->SetForegroundColour(StateColor::darkModeColorFor(*wxBLACK));
            m_nozzle_status_icon->Show(false);
        }
    }

    bool update_layout = (m_nozzle_label_1->GetLabel() != str1 || m_nozzle_label_2->GetLabel() != str2);
    m_nozzle_label_1->SetLabel(str1);
    m_nozzle_label_2->SetLabel(str2);

    if (update_layout) {
        Layout();
    }
}

void wgtDeviceNozzleRackNozzleItem::OnBtnNozzleStatus(wxMouseEvent& evt)
{
    if (m_is_disabled) {
        return;
    }

    auto rack = m_rack.lock();
    if (rack && m_status == wgtDeviceNozzleRackNozzleItem::NOZZLE_ERROR)
    {
        MessageDialog dlg(nullptr, _L("The hotend is in an abnormal state and currently unavailable. "
            "Please go to 'Device -> Upgrade' to upgrade firmware."), _L("Abnormal Hotend"), wxICON_WARNING);
        dlg.AddButton(wxID_CANCEL, _L("Cancel"), false);
        dlg.AddButton(wxID_OK,_L("Jump to the upgrade page"), true);

        if (dlg.ShowModal() == wxID_OK) {
            if (MonitorPanel* monitor = MonitorPanel::if_built())
                monitor->jump_to_Upgrade();
        };
    }
}

void wgtDeviceNozzleRackNozzleItem::Rescale()
{
    if (m_nozzle_normal_image) { m_nozzle_normal_image->msw_rescale(); }
    if (m_nozzle_empty_image) { m_nozzle_empty_image->msw_rescale(); }
    if (m_nozzle_unknown_image) { m_nozzle_unknown_image->msw_rescale(); }
    if (m_nozzle_error_image) { m_nozzle_error_image->msw_rescale(); }

    auto status_icon = create_scaled_bitmap("dev_rack_nozzle_error_icon", this, 14);
    m_nozzle_status_icon->SetBitmap(status_icon);
    m_nozzle_status_icon->Refresh();

    if (m_nozzle_selected_image) {
        m_nozzle_selected_image->msw_rescale();
        if (m_is_selected) {
            m_nozzle_selected_bitmap->SetBitmap(m_nozzle_selected_image->bmp());
        }
    };

    switch (m_status)
    {
    case Slic3r::GUI::wgtDeviceNozzleRackNozzleItem::NOZZLE_EMPTY:
    {
        m_nozzle_icon->SetBitmap(m_nozzle_empty_image->bmp());
        break;
    }
    case Slic3r::GUI::wgtDeviceNozzleRackNozzleItem::NOZZLE_NORMAL:
    {
        m_nozzle_icon->SetBitmap(SetNozzleBmpColor(m_nozzle_normal_image->bmp(), m_filament_color));
        break;
    }
    case Slic3r::GUI::wgtDeviceNozzleRackNozzleItem::NOZZLE_UNKNOWN:
    {
        m_nozzle_icon->SetBitmap(m_nozzle_unknown_image->bmp());
        break;
    }
    case Slic3r::GUI::wgtDeviceNozzleRackNozzleItem::NOZZLE_ERROR:
    {
        m_nozzle_icon->SetBitmap(m_nozzle_error_image->bmp());
        break;
    }
    default:
    {
        break;
    }
    };
};

void wgtDeviceNozzleRackNozzleItem::EnableSelect()
{
    if (m_enable_select == true) {
        return;
    };

    m_enable_select = true;
    m_nozzle_icon->Bind(wxEVT_LEFT_DOWN, [this](auto& evt) { OnItemSelected(evt); });
    m_nozzle_label_id->Bind(wxEVT_LEFT_DOWN, [this](auto& evt) { OnItemSelected(evt); });
    m_nozzle_label_1->Bind(wxEVT_LEFT_DOWN, [this](auto& evt) { OnItemSelected(evt); });
    m_nozzle_label_2->Bind(wxEVT_LEFT_DOWN, [this](auto& evt) { OnItemSelected(evt); });
    Bind(wxEVT_LEFT_DOWN, [this](auto& evt) { OnItemSelected(evt); });
}

void wgtDeviceNozzleRackNozzleItem::OnItemSelected(wxMouseEvent& evt)
{
    if (m_enable_select && !m_is_disabled){
        SetSelected(true);
        wxCommandEvent command_evt(EVT_NOZZLE_RACK_NOZZLE_ITEM_SELECTED, GetId());
        command_evt.SetEventObject(this);
        ProcessEvent(command_evt);
    }

    evt.Skip();
}


void wgtDeviceNozzleRackNozzleItem::SetDisable(bool disabled)
{
    if (m_is_disabled == disabled) {
        return;
    }

    m_is_disabled = disabled;

    auto bg_clr = disabled ? StateColor::darkModeColorFor("#E5E7EB") : StateColor::darkModeColorFor(*wxWHITE);
    m_nozzle_icon->SetBackgroundColour(bg_clr);
    m_nozzle_label_id->SetBackgroundColour(bg_clr);
    m_nozzle_label_1->SetBackgroundColour(bg_clr);
    m_nozzle_status_icon->SetBackgroundColour(bg_clr);
    m_nozzle_label_2->SetBackgroundColour(bg_clr);
    m_nozzle_selected_bitmap->SetBackgroundColour(bg_clr);

    SetBackgroundColor(bg_clr);
    Refresh();
};

};
