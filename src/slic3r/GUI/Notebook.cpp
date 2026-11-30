#include "Notebook.hpp"

//#ifdef _WIN32

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "SyntheticInput.hpp"
#include "wxExtensions.hpp"
#include "Widgets/Button.hpp"

//BBS set font size

#include <wx/bookctrl.h>
#include <cmath>
#include <cstddef>
#include <utility>
#include <string>
#include <algorithm>
#include <wx/button.h>
#include <wx/colour.h>
#include <wx/dcclient.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/menu.h>
#include <wx/sizer.h>
#include <wx/weakref.h>
#include <wx/window.h>

wxDEFINE_EVENT(wxCUSTOMEVT_NOTEBOOK_SEL_CHANGED, wxCommandEvent);

ButtonsListCtrl::ButtonsListCtrl(wxWindow *parent, wxBoxSizer* side_tools) :
    wxControl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxTAB_TRAVERSAL)
{
#ifdef __WINDOWS__
    SetDoubleBuffered(true);
#endif //__WINDOWS__

    wxColour default_btn_bg;
#ifdef __APPLE__
    default_btn_bg = wxColour("#3B4446"); // Gradient #414B4E
#else
    default_btn_bg = wxColour("#2D2D30"); // Gradient #414B4E
#endif

   
    SetBackgroundColour(default_btn_bg);

    int em = em_unit(this);// Slic3r::GUI::wxGetApp().em_unit();
    // BBS: no gap
    m_btn_margin = 0; // std::lround(0.3 * em);
    m_line_margin = std::lround(0.1 * em);

    m_sizer = new wxBoxSizer(wxHORIZONTAL);
    this->SetSizer(m_sizer);

    m_buttons_sizer = new wxFlexGridSizer(1, m_btn_margin, m_btn_margin);
    m_sizer->Add(m_buttons_sizer, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxBOTTOM, m_btn_margin);

    if (side_tools != NULL) {
        m_sizer->AddStretchSpacer(1);
        for (size_t idx = 0; idx < side_tools->GetItemCount(); idx++) {
            wxSizerItem* item = side_tools->GetItem(idx);
            wxWindow* item_win = item->GetWindow();
            if (item_win) {
                item_win->Reparent(this);
            }
        }
        m_sizer->Add(side_tools, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT | wxBOTTOM, m_btn_margin);
    }

    // BBS: disable custom paint
    //this->Bind(wxEVT_PAINT, &ButtonsListCtrl::OnPaint, this);
    Bind(wxEVT_SYS_COLOUR_CHANGED, [](auto& e){
    });
}

void ButtonsListCtrl::OnPaint(wxPaintEvent&)
{
    //Slic3r::GUI::wxGetApp().UpdateDarkUI(this);
    const wxSize sz = GetSize();
    wxPaintDC dc(this);

    if (m_selection < 0 || m_selection >= (int)m_pageButtons.size())
        return;

    wxColour selected_btn_bg("#1F8EEA");
    wxColour default_btn_bg("#3B4446"); // Gradient #414B4E
    const wxColour& btn_marker_color = Slic3r::GUI::wxGetApp().get_color_hovered_btn_label();

    // highlight selected notebook button

    for (int idx = 0; idx < int(m_pageButtons.size()); idx++) {
        Button* btn = m_pageButtons[idx];

        btn->SetBackgroundColor(idx == m_selection ? selected_btn_bg : default_btn_bg);

        wxPoint pos = btn->GetPosition();
        wxSize size = btn->GetSize();
        const wxColour& clr = idx == m_selection ? btn_marker_color : default_btn_bg;
        dc.SetPen(clr);
        dc.SetBrush(clr);
        dc.DrawRectangle(pos.x, pos.y + size.y, size.x, sz.y - size.y);
    }
    // Draw orange bottom line

    dc.SetPen(btn_marker_color);
    dc.SetBrush(btn_marker_color);
    dc.DrawRectangle(1, sz.y - m_line_margin, sz.x, m_line_margin);
}

void ButtonsListCtrl::UpdateMode()
{
    //m_mode_sizer->SetMode(Slic3r::GUI::wxGetApp().get_mode());
}

void ButtonsListCtrl::Rescale()
{
    //m_mode_sizer->msw_rescale();
    int em = em_unit(this);
    for (Button* btn : m_pageButtons) {
        //BBS
        btn->SetMinSize({(btn->GetLabel().empty() ? 40 : 132) * em / 10, 36 * em / 10});
        btn->Rescale();
    }
    if (m_device_dropdown) {
        m_device_dropdown->SetMinSize({FromDIP(28), 36 * em / 10});
        m_device_dropdown->SetPaddingSize({FromDIP(2), FromDIP(8)});
        m_device_dropdown->Rescale();
        UpdateDeviceAppearance();
    }

    // BBS: no gap
    //m_btn_margin = std::lround(0.3 * em);
    //m_line_margin = std::lround(0.1 * em);
    //m_buttons_sizer->SetVGap(m_btn_margin);
    //m_buttons_sizer->SetHGap(m_btn_margin);

    m_sizer->Layout();
}

void ButtonsListCtrl::SetSelection(int sel)
{
    if (sel >= 0 && sel < static_cast<int>(m_pageButtons.size()) && m_device_web) {
        Button* selected = m_pageButtons[sel];
        if (selected == m_device_web || selected == m_device_primary)
            m_device_web_selected = selected == m_device_web;
        if (selected == m_device_web)
            sel = static_cast<int>(std::find(m_pageButtons.begin(), m_pageButtons.end(), m_device_primary) - m_pageButtons.begin());
    }
    if (m_selection == sel && sel >= 0 && sel < static_cast<int>(m_pageButtons.size()))
        return;
    // BBS: change button color
    wxColour selected_btn_bg("#009688");    // Gradient #009688
    if (m_selection >= 0 && m_selection < static_cast<int>(m_pageButtons.size())) {
        StateColor bg_color = StateColor(
        std::pair{wxColour(107, 107, 107), (int) StateColor::Hovered},
        std::pair{wxColour(59, 68, 70), (int) StateColor::Normal});
        m_pageButtons[m_selection]->SetBackgroundColor(bg_color);
        StateColor text_color = StateColor(
        std::pair{wxColour(254,254, 254), (int) StateColor::Normal}
        );
        m_pageButtons[m_selection]->SetTextColor(text_color);
    }

    if (sel < 0 || sel >= static_cast<int>(m_pageButtons.size())) {
        m_selection = -1;
        UpdateDeviceAppearance();
        Refresh();
        return;
    }

    m_selection = sel;

    StateColor bg_color = StateColor(
        std::pair{wxColour(0, 150, 136), (int) StateColor::Hovered},
        std::pair{wxColour(0,150, 136), (int) StateColor::Normal});
    m_pageButtons[m_selection]->SetBackgroundColor(bg_color);

    StateColor text_color = StateColor(
        std::pair{wxColour(254, 254, 254), (int) StateColor::Normal}
        );
    m_pageButtons[m_selection]->SetTextColor(text_color);

    UpdateDeviceAppearance();
    
    Refresh();
}

bool ButtonsListCtrl::InsertPage(size_t n, const wxString &text, bool bSelect /* = false*/, const std::string &bmp_name /* = ""*/, const wxBitmap &bmp /* = wxNullBitmap */)
{
    Button * btn = new Button(this, text, bmp_name, wxNO_BORDER);
    btn->SetCornerRadius(0);

    if (bmp_name.empty() && bmp.IsOk())
        btn->SetIcon(bmp);

    // The label no longer carries a leading space, so widen the icon<->text gap to keep the
    // original spacing between a tab's icon and its caption.
    {
        wxClientDC dc(btn);
        dc.SetFont(btn->GetFont());
        int space_w = 0;
        dc.GetTextExtent(" ", &space_w, nullptr);
        btn->SetIconSpacing(5 + space_w);
    }

    int em = em_unit(this);
    //BBS set size for button
    btn->SetMinSize({(text.empty() ? 40 : 136) * em / 10, 36 * em / 10});

    StateColor bg_color = StateColor(
        std::pair{wxColour(107, 107, 107), (int) StateColor::Hovered},
        std::pair{wxColour(59, 68, 70), (int) StateColor::Normal});

    btn->SetBackgroundColor(bg_color);
    StateColor text_color = StateColor(
        std::pair{wxColour(254,254, 254), (int) StateColor::Normal});
    btn->SetTextColor(text_color);
    btn->Bind(wxEVT_BUTTON, [this, btn](wxCommandEvent& event) {
        if (auto it = std::find(m_pageButtons.begin(), m_pageButtons.end(), btn); it != m_pageButtons.end()) {
            auto sel = DeviceTabTarget(static_cast<int>(it - m_pageButtons.begin()));
            //do it later
            //SetSelection(sel);
            
            wxCommandEvent evt = wxCommandEvent(wxCUSTOMEVT_NOTEBOOK_SEL_CHANGED);
            evt.SetId(sel);
            wxPostEvent(this->GetParent(), evt);
        }
    });
    Slic3r::GUI::wxGetApp().UpdateDarkUI(btn);
    m_pageButtons.insert(m_pageButtons.begin() + n, btn);
    m_pageLabels.insert(m_pageLabels.begin() + n, text); // ORCA
    m_pageIcons.insert(m_pageIcons.begin() + n, bmp_name);
    m_buttons_sizer->Insert(n, new wxSizerItem(btn));
    m_buttons_sizer->SetCols(m_buttons_sizer->GetCols() + 1);
    m_sizer->Layout();
    return true;
}

void ButtonsListCtrl::RemovePage(size_t n)
{
    if (n >= m_pageButtons.size())
        return;

    if (m_selection == static_cast<int>(n))
        m_selection = -1;
    else if (m_selection > static_cast<int>(n))
        --m_selection;

    Button* btn = m_pageButtons[n];
    if (btn == m_device_primary || btn == m_device_web) {
        m_device_hover = DeviceHover::None;
        m_device_dropdown_focused = false;
        m_device_dropdown_mouse_focus = false;
        m_device_dropdown_menu_open = false;
        m_device_dropdown_key_activation = false;
    }
    if (btn == m_device_primary) {
        m_device_primary = nullptr;
        if (m_device_dropdown)
            m_device_dropdown->Destroy();
        m_device_dropdown = nullptr;
    }
    if (btn == m_device_web) {
        m_device_web = nullptr;
        if (m_device_dropdown) {
            m_device_dropdown->Hide();
            if (m_device_primary) {
                const bool selected = m_selection >= 0 && m_selection < static_cast<int>(m_pageButtons.size()) &&
                                      m_pageButtons[m_selection] == m_device_primary;
                const wxColour normal = selected ? wxColour(0, 150, 136) : wxColour(59, 68, 70);
                const wxColour hovered = selected ? normal : wxColour(107, 107, 107);
                m_device_primary->SetBackgroundColor(StateColor(
                    std::pair{hovered, (int) StateColor::Hovered},
                    std::pair{normal, (int) StateColor::Normal}));
            }
        }
    }
    m_pageButtons.erase(m_pageButtons.begin() + n);
    m_pageLabels.erase(m_pageLabels.begin() + n); // ORCA
    m_pageIcons.erase(m_pageIcons.begin() + n);
    m_buttons_sizer->Remove(n);
#if __WXOSX__
    RemoveChild(btn);
#else
    btn->Reparent(nullptr);
#endif
    btn->Destroy();
    m_sizer->Layout();
}

bool ButtonsListCtrl::SetPageImage(size_t n, const std::string& bmp_name) const
{
    if (n >= m_pageButtons.size())
        return false;
     
    // BBS
    //return m_pageButtons[n]->SetBitmap_(bmp_name);
    ScalableBitmap bitmap(NULL, bmp_name);
    //m_pageButtons[n]->SetBitmap_(bitmap);
    return true;
}

void ButtonsListCtrl::SetPageText(size_t n, const wxString& strText)
{
    Button* btn = m_pageButtons[n];
    btn->SetLabel(strText);
    if(!strText.empty())  // ORCA
        m_pageLabels[n] = strText;
}

// ORCA
void ButtonsListCtrl::SetCompact(size_t n, bool compact)
{
    int em = em_unit(this);
    Button* btn = m_pageButtons[n];
    btn->SetMinSize({(compact ? 40 : 136) * em / 10, 36 * em / 10});
    btn->SetLabel(compact ? "" : m_pageLabels[n]);
}

bool ButtonsListCtrl::IsPageTabVisible(size_t n) const
{
    return n < m_pageButtons.size() && m_pageButtons[n] != m_device_web;
}

int ButtonsListCtrl::DeviceTabTarget(int primary) const
{
    if (primary < 0 || primary >= static_cast<int>(m_pageButtons.size()) ||
        m_pageButtons[primary] != m_device_primary || !m_device_web || !m_device_web_selected)
        return primary;
    const auto it = std::find(m_pageButtons.begin(), m_pageButtons.end(), m_device_web);
    return it == m_pageButtons.end() ? primary : static_cast<int>(it - m_pageButtons.begin());
}

void ButtonsListCtrl::UpdateDeviceAppearance()
{
    if (!m_device_primary || !m_device_web || !m_device_dropdown)
        return;
    const bool selected = m_selection >= 0 && m_selection < static_cast<int>(m_pageButtons.size()) &&
                          m_pageButtons[m_selection] == m_device_primary;
    const wxColour color = selected ? wxColour(0, 150, 136) :
                           m_device_hover != DeviceHover::None ? wxColour(107, 107, 107) : wxColour(59, 68, 70);
    const StateColor background(std::pair{color, (int) StateColor::Hovered},
                                std::pair{color, (int) StateColor::Normal});
    m_device_primary->SetBackgroundColor(background);
    // Keep the split control's selection/hover surface continuous, but make the
    // arrow's own hit area visible under the pointer and keyboard focus.
    const bool arrow_active = m_device_hover == DeviceHover::Dropdown || m_device_dropdown_focused;
    const wxColour arrow_color = !arrow_active ? color : selected ?
        (Slic3r::GUI::wxGetApp().dark_mode() ? wxColour("#23998B") : wxColour("#00675B")) :
        wxColour("#4D5658");
    m_device_dropdown->SetBackgroundColor(StateColor(
        std::pair{arrow_color, (int) StateColor::Hovered},
        std::pair{arrow_color, (int) StateColor::Normal}));
}

void ButtonsListCtrl::SetDevicePages(int primary, int web)
{
    Button* primary_btn = primary >= 0 && primary < static_cast<int>(m_pageButtons.size()) ? m_pageButtons[primary] : nullptr;
    Button* web_btn = web >= 0 && web < static_cast<int>(m_pageButtons.size()) ? m_pageButtons[web] : nullptr;
    if (m_device_web && m_device_web != web_btn)
        m_device_web->Show();
    m_device_primary = primary_btn;
    m_device_web = web_btn;
    if (!primary_btn || !web_btn)
        return;

    web_btn->Hide();
    if (!m_device_dropdown) {
        // Keep the selector outside the Device button's drawing area. A nested sizer
        // occupies the same grid slot, so page indices still match the tab strip.
        auto* device_sizer = new wxBoxSizer(wxHORIZONTAL);
        m_buttons_sizer->Detach(primary_btn);
        m_buttons_sizer->Insert(primary, device_sizer, 0, wxEXPAND);
        device_sizer->Add(primary_btn, 0, wxEXPAND);
        m_device_dropdown = new Button(this, "", "sidebutton_dropdown", wxNO_BORDER, 12);
        m_device_dropdown->SetMinSize({FromDIP(28), 36 * em_unit(this) / 10});
        m_device_dropdown->SetPaddingSize({FromDIP(2), FromDIP(8)});
        device_sizer->Add(m_device_dropdown, 0, wxEXPAND);
        m_device_dropdown->SetName(_L("Choose device view"));
        m_device_dropdown->SetToolTip(_L("Choose device view"));
        m_device_dropdown->SetCornerRadius(0);
        for (Button* button : {primary_btn, m_device_dropdown}) {
            button->Bind(wxEVT_ENTER_WINDOW, [this, button](wxMouseEvent& event) {
                if (m_device_web) {
                    m_device_hover = button == m_device_dropdown ? DeviceHover::Dropdown : DeviceHover::Tab;
                    UpdateDeviceAppearance();
                }
                event.Skip();
            });
            button->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& event) {
                if (m_device_web) {
                    m_device_hover = DeviceHover::None;
                    UpdateDeviceAppearance();
                }
                event.Skip();
            });
            button->Bind(wxEVT_MOTION, [this, button](wxMouseEvent& event) {
                const DeviceHover hover = button == m_device_dropdown ? DeviceHover::Dropdown : DeviceHover::Tab;
                if (m_device_web && button->GetClientRect().Contains(event.GetPosition()) &&
                    m_device_hover != hover) {
                    m_device_hover = hover;
                    UpdateDeviceAppearance();
                }
                event.Skip();
            });
        }
        m_device_dropdown->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& event) {
            // A mouse click also gives Button focus. Reserve the persistent focus
            // highlight for keyboard navigation, not the click that opened a menu.
            if (!m_device_dropdown_key_activation) {
                m_device_dropdown_mouse_focus = true;
                m_device_dropdown_focused = false;
                UpdateDeviceAppearance();
            }
            event.Skip();
        });
        m_device_dropdown->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& event) {
            m_device_dropdown_key_activation = event.GetKeyCode() == WXK_SPACE || event.GetKeyCode() == WXK_RETURN;
            m_device_dropdown_mouse_focus = false;
            m_device_dropdown_focused = true;
            UpdateDeviceAppearance();
            event.Skip();
        });
        m_device_dropdown->Bind(wxEVT_KEY_UP, [this](wxKeyEvent& event) {
            m_device_dropdown_key_activation = false;
            event.Skip();
        });
        m_device_dropdown->Bind(wxEVT_SET_FOCUS, [this](wxFocusEvent& event) {
            m_device_dropdown_focused = !m_device_dropdown_mouse_focus;
            UpdateDeviceAppearance();
            event.Skip();
        });
        m_device_dropdown->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& event) {
            m_device_dropdown_focused = false;
            m_device_dropdown_key_activation = false;
            // The native menu can temporarily take focus and then return it to
            // the arrow. That is still the original mouse focus, not keyboard focus.
            if (!m_device_dropdown_menu_open)
                m_device_dropdown_mouse_focus = false;
            UpdateDeviceAppearance();
            event.Skip();
        });
        m_device_dropdown->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            wxMenu menu;
            wxMenuItem* native = menu.AppendRadioItem(wxID_ANY, _L("Native device panel"));
            wxMenuItem* web = menu.AppendRadioItem(wxID_ANY, _L("Web interface"));
            (m_device_web_selected ? web : native)->Check();
            menu.Bind(wxEVT_MENU, [this, native, web](wxCommandEvent& event) {
                Button* target = event.GetId() == web->GetId() ? m_device_web :
                                 event.GetId() == native->GetId() ? m_device_primary : nullptr;
                const auto it = std::find(m_pageButtons.begin(), m_pageButtons.end(), target);
                if (target && it != m_pageButtons.end())
                    static_cast<Notebook*>(GetParent())->SetSelection(static_cast<size_t>(it - m_pageButtons.begin()));
            });
            wxWeakRef<ButtonsListCtrl> owner(this);
            wxWeakRef<Button> opener(m_device_dropdown);
            m_device_dropdown_menu_open = true;
            Slic3r::GUI::popup_menu(*m_device_dropdown, menu, wxPoint(0, m_device_dropdown->GetSize().y));
            // Native menus can consume the leave event while dismissing. Clear
            // pointer state without querying global coordinates (Wayland).
            if (owner && opener && owner->m_device_dropdown == opener.get()) {
                owner->m_device_dropdown_menu_open = false;
                owner->m_device_hover = DeviceHover::None;
                if (owner->m_device_dropdown_mouse_focus)
                    owner->m_device_dropdown_focused = false;
                owner->UpdateDeviceAppearance();
            }
        });
    }
    UpdateDeviceAppearance();
    m_device_dropdown->Show();
    m_sizer->Layout();
}

wxString ButtonsListCtrl::GetPageText(size_t n) const
{
    Button* btn = m_pageButtons[n];
    return btn->GetLabel();
}

// ORCA
wxString ButtonsListCtrl::GetPageLabel(size_t n) const
{
    return n < m_pageLabels.size() ? m_pageLabels[n] : wxString();
}

// ORCA
void ButtonsListCtrl::SetOverflowButton(wxWindow* button)
{
    if (m_overflow_button == button)
        return;

    if (m_overflow_button != nullptr)
        m_sizer->Detach(m_overflow_button);

    m_overflow_button = button;

    if (m_overflow_button != nullptr)
        // Right after the tab buttons (index 0), ahead of any stretch spacer / side_tools.
        m_sizer->Insert(1, m_overflow_button, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxBOTTOM, m_btn_margin);

    m_sizer->Layout();
}

//#endif // _WIN32

void Notebook::Init()
{
    // We don't need any border as we don't have anything to separate the
    // page contents from.
    SetInternalBorder(0);

    // No effects by default.
    m_showEffect = m_hideEffect = wxSHOW_EFFECT_NONE;

    m_showTimeout = m_hideTimeout = 0;

    m_pageNames.clear();

    /* On Linux, Gstreamer wxMediaCtrl does not seem to get along well with
     * 32-bit X11 visuals (the overlay does not work).  Is this a wxWindows
     * bug?  Is this a Gstreamer bug?  No idea, but it is our problem ... 
     * and anyway, this transparency thing just isn't all that interesting,
     * so we just don't do it on Linux. 
     */
#ifndef __WXGTK__
    SetBackgroundStyle(wxBG_STYLE_TRANSPARENT);
#endif
}
