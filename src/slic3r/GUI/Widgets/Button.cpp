#include "Button.hpp"
#include "../Branding.hpp"
#include "Label.hpp"

#include "slic3r/GUI/Widgets/StaticBox.hpp"
#include <utility>
#include <wx/anybutton.h>
#include <wx/checklst.h>
#include <vector>
#include <wx/colour.h>
#include "slic3r/GUI/Widgets/StateHandler.hpp"
#include <wx/dcclient.h>
#include <wx/dc.h>
#include <algorithm>
#include <wx/dcgraph.h>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/tipwin.h>
#include <wx/window.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/wxExtensions.hpp"
#ifdef __APPLE__
#include "libslic3r/MacUtils.hpp"
#endif
#include <wx/setup.h>
#if wxUSE_ACCESSIBILITY
#include <wx/access.h>
#endif
#ifdef __WXOSX__
#include "slic3r/GUI/Accessibility/AccessibilityMac.h"
#endif

#if wxUSE_ACCESSIBILITY

namespace {

// Exposes the custom-drawn Button to screen readers. On Windows the base
// wxWindowAccessible reports every window as a generic client area, so NVDA and
// Narrator announce the label but not the button role. Overriding these
// callbacks reports the button as a push button with its name and state, and
// lets the screen reader activate it through DoDefaultAction.
class ButtonAccessible : public wxWindowAccessible
{
public:
    explicit ButtonAccessible(Button* btn)
        : wxWindowAccessible(btn)
        , m_btn(btn)
    {
    }

    wxAccStatus GetName(int childId, wxString* name) override
    {
        if (childId != wxACC_SELF)
            return wxACC_NOT_IMPLEMENTED;

        *name = m_btn->GetLabel();
        if (name->empty())
            *name = m_btn->GetToolTipText();
        return name->empty() ? wxACC_NOT_IMPLEMENTED : wxACC_OK;
    }

    wxAccStatus GetRole(int childId, wxAccRole* role) override
    {
        if (childId != wxACC_SELF)
            return wxACC_NOT_IMPLEMENTED;

        *role = wxROLE_SYSTEM_PUSHBUTTON;
        return wxACC_OK;
    }

    wxAccStatus GetValue(int childId, wxString* strValue) override
    {
        if (childId != wxACC_SELF)
            return wxACC_NOT_IMPLEMENTED;

        // A push button carries no value; expose an explicit empty one.
        strValue->clear();
        return wxACC_OK;
    }

    wxAccStatus GetState(int childId, long* state) override
    {
        if (childId != wxACC_SELF)
            return wxACC_NOT_IMPLEMENTED;

        long st = 0;
        if (!m_btn->IsEnabled())
            st |= wxACC_STATE_SYSTEM_UNAVAILABLE;
        if (!m_btn->IsShown())
            st |= wxACC_STATE_SYSTEM_INVISIBLE;
        if (m_btn->IsFocusable())
            st |= wxACC_STATE_SYSTEM_FOCUSABLE;
        if (m_btn->HasFocus())
            st |= wxACC_STATE_SYSTEM_FOCUSED;
        if (m_btn->GetValue())
            st |= wxACC_STATE_SYSTEM_PRESSED;

        *state = st;
        return wxACC_OK;
    }

    wxAccStatus DoDefaultAction(int childId) override
    {
        if (childId != wxACC_SELF)
            return wxACC_NOT_IMPLEMENTED;

        m_btn->Click();
        return wxACC_OK;
    }

private:
    Button* m_btn;
};

} // anonymous namespace

#endif // wxUSE_ACCESSIBILITY

BEGIN_EVENT_TABLE(Button, StaticBox)

EVT_LEFT_DOWN(Button::mouseDown)
EVT_LEFT_UP(Button::mouseReleased)
EVT_MOUSE_CAPTURE_LOST(Button::mouseCaptureLost)
EVT_KEY_DOWN(Button::keyDownUp)
EVT_KEY_UP(Button::keyDownUp)

// catch paint events
EVT_PAINT(Button::paintEvent)

END_EVENT_TABLE()

/*
 * Called by the system of by wxWidgets when the panel needs
 * to be redrawn. You can also trigger this call by
 * calling Refresh()/Update().
 */

Button::Button() : paddingSize(10, 8)
{
    background_color = StateColor(std::make_pair(0xF0F0F1, (int) StateColor::Disabled),
                                  std::make_pair(wxColour(Slic3r::GUI::Branding::coral_hover), (int) StateColor::Hovered | StateColor::Checked),
                                  std::make_pair(wxColour(Slic3r::GUI::Branding::coral), (int) StateColor::Checked),
                                  std::make_pair(*wxLIGHT_GREY, (int) StateColor::Hovered),
                                  std::make_pair(*wxWHITE, (int) StateColor::Normal));
    text_color = StateColor(std::make_pair(*wxLIGHT_GREY, (int) StateColor::Disabled), std::make_pair(wxColour(Slic3r::GUI::Branding::charcoal), (int) StateColor::Checked), std::make_pair(*wxBLACK, (int) StateColor::Normal));
}

Button::Button(wxWindow* parent, wxString text, wxString icon, long style, int iconSize, wxWindowID btn_id) : Button()
{ Create(parent, text, icon, style, iconSize, btn_id); }

bool Button::Create(wxWindow* parent, wxString text, wxString icon, long style, int iconSize, wxWindowID btn_id)
{
    StaticBox::Create(parent, btn_id, wxDefaultPosition, wxDefaultSize, style);
    state_handler.attach(std::vector<StateColor const*>{&text_color});
    state_handler.update_binds();
    // BBS set default font
    SetFont(Label::Body_14);
    wxWindow::SetLabel(text);
    if (!icon.IsEmpty()) {
        // BBS set button icon default size to 20
        this->active_icon = ScalableBitmap(this, icon.ToStdString(), iconSize > 0 ? iconSize : 20);
    }
    messureSize();
#ifdef __WXOSX__
    applyAccessibility();
    Bind(wxEVT_DESTROY, [this](wxWindowDestroyEvent&) { Slic3r::GUI::Accessibility::detach(this); });
#endif
    return true;
}

void Button::SetLabel(const wxString& label)
{
    if (label != wxWindow::GetLabel()) {
        wxWindow::SetLabel(label);
        messureSize();
        Refresh();
#ifdef __WXOSX__
        // Keep the accessible name in sync with the visible label.
        applyAccessibility();
#endif
    }
}

bool Button::SetFont(const wxFont& font)
{
    wxWindow::SetFont(font);
    messureSize();
    Refresh();
    return true;
}

void Button::SetIcon(const wxString& icon)
{
    auto tmpBitmap = ScalableBitmap(this, icon.ToStdString(), this->active_icon.px_cnt());
    if (!icon.IsEmpty()) {
        // BBS set button icon default size to 20
        if (!tmpBitmap.bmp().IsSameAs(this->active_icon.bmp())) {
            this->active_icon = tmpBitmap;
            Refresh();
        }
    } else {
        this->active_icon = ScalableBitmap();
        Refresh();
    }
}

void Button::SetIcon(const wxBitmap& icon)
{
    this->active_icon       = ScalableBitmap();
    this->active_icon.bmp() = icon;
    messureSize();
    Refresh();
}

void Button::SetMinSize(const wxSize& size)
{
    minSize = size;
    messureSize();
}

void Button::SetMaxSize(const wxSize& size)
{
    wxWindow::SetMaxSize(size);
    messureSize();
}

void Button::SetPaddingSize(const wxSize& size)
{
    paddingSize = size;
    messureSize();
}

void Button::SetIconSpacing(int spacing)
{
    m_icon_spacing = spacing;
    messureSize();
    Refresh();
}

void Button::SetTextColor(StateColor const& color)
{
    text_color = color;
    state_handler.update_binds();
    Refresh();
}

void Button::SetTextColorNormal(wxColor const& color)
{
    text_color.setColorForStates(color, 0);
    Refresh();
}

bool Button::Enable(bool enable)
{
    bool result = wxWindow::Enable(enable);
    if (result) {
        wxCommandEvent e(EVT_ENABLE_CHANGED);
        e.SetEventObject(this);
        GetEventHandler()->ProcessEvent(e);
    }
    return result;
}

void Button::SetCanFocus(bool canFocus)
{
    StaticBox::SetCanFocus(canFocus);
    this->canFocus = canFocus;
}

void Button::SetValue(bool state)
{
    if (GetValue() == state)
        return;
    state_handler.set_state(state ? StateHandler::Checked : 0, StateHandler::Checked);
}

bool Button::GetValue() const { return state_handler.states() & StateHandler::Checked; }

void Button::SetCenter(bool isCenter) { this->isCenter = isCenter; }

void Button::SetIndicator(bool on)
{
    if (m_show_indicator == on)
        return;
    m_show_indicator = on;
    messureSize();
    Refresh();
}

void Button::SetVertical(bool vertical)
{
    this->vertical = vertical;
    messureSize();
}

//                           Background                                             Foreground                       Border on focus
// Button Colors             0-Disabled 1-Pressed  2-Hover    3-Normal   4-Enabled  5-Disabled 6-Normal   7-Hover    8-Dark     9-Light
wxString btn_regular[10]  = {"#DFDFDF", "#DFDFDF", "#D4D4D4", "#DFDFDF", "#DFDFDF", "#6B6A6A", "#262E30", "#262E30", "#009688", "#009688"};
wxString btn_confirm[10]  = {"#DFDFDF", Slic3r::GUI::Branding::coral, Slic3r::GUI::Branding::coral_hover, Slic3r::GUI::Branding::coral, Slic3r::GUI::Branding::coral, "#6B6A6A", Slic3r::GUI::Branding::charcoal, Slic3r::GUI::Branding::charcoal, "#009688", "#009688"};
wxString btn_alert[10]    = {"#DFDFDF", "#DFDFDF", "#E14747", "#DFDFDF", "#DFDFDF", "#6B6A6A", "#262E30", "#FFFFFD", "#009688", "#009688"};
wxString btn_disabled[10] = {"#DFDFDF", "#DFDFDF", "#DFDFDF", "#DFDFDF", "#DFDFDF", "#6B6A6A", "#6B6A6A", "#262E30", "#DFDFDF", "#DFDFDF"};

void Button::SetStyle(const ButtonStyle style, const ButtonType type)
{
    if (type == ButtonType::Compact) {
        this->SetPaddingSize(FromDIP(wxSize(8, 3)));
        this->SetCornerRadius(this->FromDIP(8));
        this->SetFont(Label::Body_10);
    } else if (type == ButtonType::Window) {
        this->SetSize(FromDIP(wxSize(58, 24)));
        this->SetMinSize(FromDIP(wxSize(58, 24)));
        this->SetCornerRadius(this->FromDIP(12));
        this->SetFont(Label::Body_12);
    } else if (type == ButtonType::Choice) {
        this->SetMinSize(FromDIP(wxSize(100, 32)));
        this->SetPaddingSize(FromDIP(wxSize(12, 8)));
        this->SetCornerRadius(this->FromDIP(4));
        this->SetFont(Label::Body_14);
    } else if (type == ButtonType::Parameter) {
        this->SetMinSize(FromDIP(wxSize(120, 26)));
        this->SetSize(FromDIP(wxSize(120, 26)));
        this->SetCornerRadius(this->FromDIP(4));
        this->SetFont(Label::Body_14);
    } else if (type == ButtonType::Icon) {
        this->SetPaddingSize(FromDIP(wxSize(5, 5)));
        this->SetMinSize(FromDIP(wxSize(26, 26)));
        this->SetSize(FromDIP(wxSize(26, 26)));
        this->SetCornerRadius(this->FromDIP(4));
    } else if (type == ButtonType::Circle) {
        this->SetPaddingSize(FromDIP(wxSize(6, 6)));
        this->SetMinSize(FromDIP(wxSize(25, 25)));
        this->SetMaxSize(FromDIP(wxSize(25, 25)));
        this->SetSize(FromDIP(wxSize(25, 25)));
        this->SetCornerRadius(this->FromDIP(12));
    } else if (type == ButtonType::Expanded) {
        this->SetMinSize(FromDIP(wxSize(-1, 32)));
        this->SetPaddingSize(FromDIP(wxSize(12, 8)));
        this->SetCornerRadius(this->FromDIP(4));
        this->SetFont(Label::Body_14);
    }

    this->SetBorderWidth(this->FromDIP(1));

    bool is_dark = StateColor::darkModeColorFor("#FFFFFF") != wxColour("#FFFFFF");

    auto clr_arr = style == ButtonStyle::Regular  ? btn_regular :
                   style == ButtonStyle::Confirm  ? btn_confirm :
                   style == ButtonStyle::Alert    ? btn_alert :
                   style == ButtonStyle::Disabled ? btn_disabled :
                                                    btn_regular;

    auto bg_color = StateColor(std::pair(wxColour(clr_arr[0]), (int) StateColor::Disabled),
                               std::pair(wxColour(clr_arr[1]), (int) StateColor::Pressed),
                               std::pair(wxColour(clr_arr[2]), (int) StateColor::Hovered),
                               std::pair(wxColour(clr_arr[3]), (int) StateColor::Normal),
                               std::pair(wxColour(clr_arr[4]), (int) StateColor::Enabled));
    bg_color.setTakeFocusedAsHovered(false);
    this->SetBackgroundColor(bg_color);
    wxColour focus_clr = clr_arr[is_dark ? 8 : 9];
    auto border_color  = StateColor(std::pair(wxColour(clr_arr[0]), (int) StateColor::Disabled),
                                    std::pair(wxColour(clr_arr[2]), (int) (StateColor::Hovered | ~StateColor::Focused)),
                                    std::pair(wxColour(focus_clr), (int) StateColor::Focused),
                                    std::pair(wxColour(clr_arr[3]), (int) StateColor::Normal));
    border_color.setTakeFocusedAsHovered(false);
    this->SetBorderColor(border_color);
    this->SetTextColor(StateColor(std::pair(wxColour(clr_arr[5]), (int) StateColor::Disabled),
                                  std::pair(wxColour(clr_arr[7]), (int) StateColor::Hovered),
                                  std::pair(wxColour(clr_arr[6]), (int) StateColor::Normal)));

    m_has_style = true;
    m_style     = style;
    m_type      = type;
}

void Button::Rescale()
{
    // Only a named icon can be re-rasterized; one set from a wxBitmap has no source file,
    if (!this->active_icon.name().empty())
        this->active_icon.msw_rescale();

    messureSize();

    if (m_has_style)
        SetStyle(m_style, m_type);

    Refresh();
}

void Button::paintEvent(wxPaintEvent& evt)
{
    // depending on your system you may need to look at double-buffered dcs
    wxPaintDC dc(this);
    render(dc);
}

/*
 * Here we do the actual rendering. I put it in a separate
 * method so that it can work no matter what type of DC
 * (e.g. wxPaintDC or wxClientDC) is used.
 */
void Button::render(wxDC& dc)
{
    StaticBox::render(dc);
    int states  = state_handler.states();
    wxSize size = GetSize();
    dc.SetBrush(*wxTRANSPARENT_BRUSH);
    // calc content size
    wxSize szIcon;
    wxSize textSize = this->textSize.GetSize();

    const ScalableBitmap& icon = active_icon;
    wxSize padding             = this->paddingSize;
    int spacing                = m_icon_spacing;
    // Wrap text
    auto text = GetLabel();
    if (vertical && textSize.x + padding.x * 2 > size.x) {
        Label::split_lines(dc, size.x - padding.x * 2, text, text, 2);
        textSize = dc.GetMultiLineTextExtent(text);
        if (padding.x * 2 + textSize.x > size.x) {
            text     = wxControl::Ellipsize(text, dc, wxELLIPSIZE_END, size.x - padding.x * 2);
            textSize = dc.GetMultiLineTextExtent(text);
        }
    }
    auto szContent = textSize;
    // Whether the measured content reserved the text/icon gap. macOS measures an empty label
    // as 0-high, so the gap is skipped there; the dot must not advance past it in that case.
    const bool gap_reserved = !text.IsEmpty(); // ORCA check empty string instead text size. fixes icon centering on linux
    if (icon.bmp().IsOk()) {
        if (gap_reserved) {
            // BBS norrow size between text and icon
            if (vertical)
                szContent.y += spacing;
            else
                szContent.x += spacing;
        }
        szIcon = icon.GetBmpSize();
        if (vertical) {
            szContent.y += szIcon.y;
            if (szIcon.x > szContent.x)
                szContent.x = szIcon.x;
        } else {
            szContent.x += szIcon.x;
            if (szIcon.y > szContent.y)
                szContent.y = szIcon.y;
        }
        if (szContent.x > size.x) {
            int d = std::min(padding.x, (szContent.x - size.x) / 2);
            padding.x -= d;
            szContent.x -= d;
        }
    }
    if (m_show_indicator) {
        const int dot = FromDIP(6);
        if (vertical)
            szContent.y += dot + FromDIP(6);
        else
            szContent.x += dot + FromDIP(6);
    }
    // move to center
    wxRect rcContent = {{0, 0}, size};
    const bool pinned_icon = !isCenter && m_icon_right && !vertical;
    if (isCenter) {
        wxSize offset = (size - szContent) / 2;
        if (offset.x < 0)
            offset.x = 0;
        rcContent.Deflate(offset.x, offset.y);
    } else if (pinned_icon) {
        rcContent.Deflate(std::min(padding.x, size.x / 2), std::min(padding.y, size.y / 2));
    }
    // start draw
    wxPoint pt = rcContent.GetLeftTop();
    if (icon.bmp().IsOk()) {
        if (vertical)
            pt.x += (rcContent.width - szIcon.x) / 2;
        else
            pt.y += (rcContent.height - szIcon.y) / 2;
        wxPoint icon_position = pt;
        if (m_icon_right && !vertical) {
            icon_position.x += pinned_icon ? std::max(0, rcContent.width - szIcon.x) :
                std::min(textSize.x + (gap_reserved ? spacing : 0), std::max(0, rcContent.width - szIcon.x));
        }
        dc.DrawBitmap(icon.bmp(), icon_position);
        // BBS norrow size between text and icon
        if (vertical) {
            pt.y += szIcon.y + (gap_reserved ? spacing : 0);
            pt.x = rcContent.x;
        } else if (!m_icon_right) {
            pt.x += szIcon.x + (gap_reserved ? spacing : 0);
            pt.y = rcContent.y;
        } else {
            pt.y = rcContent.y;
        }
    }
    if (!text.IsEmpty()) {
        if (vertical) {
            pt.x += (rcContent.width - textSize.x) / 2;
        } else {
            const int trailing_icon = m_icon_right && icon.bmp().IsOk() ? szIcon.x + (gap_reserved ? spacing : 0) : 0;
            const int right = pinned_icon ? rcContent.GetRight() + 1 : size.x;
            if (pt.x + textSize.x > right - trailing_icon)
                text = wxControl::Ellipsize(text, dc, wxELLIPSIZE_END, std::max(0, right - pt.x - trailing_icon));
            pt.y += (rcContent.height - textSize.y) / 2;
        }
        dc.SetTextForeground(text_color.colorForStates(states));
#if 0
        dc.SetBrush(*wxLIGHT_GREY);
        dc.SetPen(wxPen(*wxLIGHT_GREY));
        dc.DrawRectangle(pt, textSize.GetSize());
#endif
        dc.DrawText(text, pt);
    }
    if (m_show_indicator) {
        const int dot = FromDIP(6); // diameter
        wxPoint dot_pt;
        dot_pt.x = pt.x + (text.IsEmpty() ? 0 : textSize.x) + FromDIP(6) + dot / 2;
        if (m_icon_right && !vertical && icon.bmp().IsOk())
            dot_pt.x += szIcon.x + (gap_reserved ? spacing : 0);
        // Centre on the content vertically; a bitmap-only (empty-label) tab has no text row.
        dot_pt.y = text.IsEmpty() ? rcContent.y + rcContent.height / 2 : pt.y + textSize.y / 2;
        const wxColour c = StateColor::darkModeColorFor(m_indicator_color);
        dc.SetBrush(wxBrush(c));
        dc.SetPen(wxPen(c));
        dc.DrawCircle(dot_pt, dot / 2);
    }
}

void Button::messureSize()
{
    wxClientDC dc(this);
    dc.GetTextExtent(GetLabel(), &textSize.width, &textSize.height, &textSize.x, &textSize.y);
    wxSize szContent = textSize.GetSize();
    if (this->active_icon.bmp().IsOk()) {
        if (szContent.y > 0) {
            // BBS narrow size between text and icon
            int spacing_after_icon = !GetLabel().IsEmpty() ? 0 : m_icon_spacing; // ORCA check empty string instead text size. fixes icon centering on linux
            if (vertical)
                szContent.y += spacing_after_icon;
            else
                szContent.x += spacing_after_icon;
        }
        wxSize szIcon = this->active_icon.GetBmpSize();
        if (vertical) {
            szContent.y += szIcon.y;
            if (szIcon.x > szContent.x)
                szContent.x = szIcon.x;
        } else {
            szContent.x += szIcon.x;
            if (szIcon.y > szContent.y)
                szContent.y = szIcon.y;
        }
    }
    if (m_show_indicator) {
        // Indicator dot sits to the right of the label: its diameter plus the gap from the text.
        const int dot = FromDIP(6);
        if (vertical)
            szContent.y += dot + FromDIP(6);
        else
            szContent.x += dot + FromDIP(6);
    }
    wxSize size = szContent + paddingSize * 2;
    if (minSize.GetHeight() > 0)
        size.SetHeight(minSize.GetHeight());

    if (auto w = GetMaxWidth(); w > 0 && size.GetWidth() > w) {
        size.SetWidth(GetMaxWidth());

        const wxString& tip_str = GetToolTipText();
        if (tip_str.IsEmpty()) {
            SetToolTip(GetLabel());
        }
    }

    if (minSize.GetWidth() > size.GetWidth())
        wxWindow::SetMinSize(minSize);
    else
        wxWindow::SetMinSize(size);
}

void Button::mouseDown(wxMouseEvent& event)
{
    event.Skip();
    pressedDown = true;
    if (canFocus)
        SetFocus();
    if (!HasCapture())
        CaptureMouse();
}

void Button::mouseReleased(wxMouseEvent& event)
{
    event.Skip();
    if (pressedDown) {
        pressedDown = false;
        if (HasCapture())
            ReleaseMouse();
        if (wxRect({0, 0}, GetSize()).Contains(event.GetPosition()))
            sendButtonEvent();
    }
}

void Button::mouseCaptureLost(wxMouseCaptureLostEvent& event)
{
    wxMouseEvent evt;
    mouseReleased(evt);
}

void Button::keyDownUp(wxKeyEvent& event)
{
    if (event.GetKeyCode() == WXK_SPACE || event.GetKeyCode() == WXK_RETURN) {
        wxMouseEvent evt(event.GetEventType() == wxEVT_KEY_UP ? wxEVT_LEFT_UP : wxEVT_LEFT_DOWN);
        event.SetEventObject(this);
        GetEventHandler()->ProcessEvent(evt);
        return;
    }
    if (event.GetEventType() == wxEVT_KEY_DOWN &&
        (event.GetKeyCode() == WXK_TAB || event.GetKeyCode() == WXK_LEFT || event.GetKeyCode() == WXK_RIGHT ||
         event.GetKeyCode() == WXK_UP || event.GetKeyCode() == WXK_DOWN))
        HandleAsNavigationKey(event);
    else
        event.Skip();
}

void Button::sendButtonEvent()
{
    wxCommandEvent event(wxEVT_COMMAND_BUTTON_CLICKED, GetId());
    event.SetEventObject(this);
    GetEventHandler()->ProcessEvent(event);
}

void Button::Click()
{
    if (IsEnabled())
        sendButtonEvent();
}

#ifdef __WXOSX__
void Button::DoSetToolTipText(const wxString& tip)
{
    wxWindow::DoSetToolTipText(tip);
    // Icon-only buttons are named by their tooltip, which callers set after Create().
    applyAccessibility();
}

void Button::DoEnable(bool enable)
{
    wxWindow::DoEnable(enable);
    // Keep the accessibility enabled state in sync; wx cascades DoEnable to children
    // when an ancestor is (re)enabled, and apply() reads the ancestor-aware IsEnabled().
    applyAccessibility();
}

void Button::applyAccessibility()
{
    Slic3r::GUI::Accessibility::Descriptor desc;
    desc.role  = Slic3r::GUI::Accessibility::Role::Button;
    desc.name  = GetLabel();
    desc.press = [this] { Click(); };
    Slic3r::GUI::Accessibility::apply(this, desc);
}
#endif

#if wxUSE_ACCESSIBILITY
wxAccessible* Button::CreateAccessible()
{
    return new ButtonAccessible(this);
}
#endif

#ifdef __WIN32__

WXLRESULT Button::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam)
{
    if (nMsg == WM_GETDLGCODE) {
        return DLGC_WANTMESSAGE;
    }
    if (nMsg == WM_KEYDOWN) {
        wxKeyEvent event(CreateKeyEvent(wxEVT_KEY_DOWN, wParam, lParam));
        switch (wParam) {
        case WXK_RETURN: { // WXK_RETURN key is handled by default button
            GetEventHandler()->ProcessEvent(event);
            return 0;
        }
        }
    }
    return wxWindow::MSWWindowProc(nMsg, wParam, lParam);
}

#endif

bool Button::AcceptsFocus() const { return canFocus; }

void Button::EnableTooltipEvenDisabled()
{
#if defined(_MSC_VER) || defined(_WIN32)
    auto parent = this->GetParent();
    if (parent) {
        parent->Bind(wxEVT_MOTION, &Button::OnParentMotion, this);
        parent->Bind(wxEVT_LEAVE_WINDOW, &Button::OnParentLeave, this);
    };
#endif
};

void Button::OnParentMotion(wxMouseEvent& event)
{
    auto parent = this->GetParent();
    if (!parent)
        return event.Skip();

    wxPoint pos        = parent->ClientToScreen(event.GetPosition());
    wxRect screen_rect = this->GetScreenRect();
    wxString tip       = this->GetToolTipText();
    if (!tip.IsEmpty() && !this->IsEnabled() && screen_rect.Contains(pos)) {
        if (!tipWindow) {
            tipWindow = wxTipWindow::New(this, tip);
            if (!tipWindow)
                return event.Skip();
            tipWindow->Enable(false);
        }

        if (tipWindow->GetLabel() != tip) {
            tipWindow->SetLabel(tip);
        }

        // Position tooltip relative to the button widget itself rather than
        // using wxGetMousePosition() which returns (0,0) on Wayland.
        tipWindow->Position(this->ClientToScreen(wxPoint(0, 0)), this->GetSize());
        tipWindow->Popup();
    } else {
        if (tipWindow) {
            tipWindow->Dismiss();
            tipWindow->Destroy();
            tipWindow = nullptr;
        }
    }

    event.Skip();
}

void Button::OnParentLeave(wxMouseEvent& event)
{
    auto parent = this->GetParent();
    if (!parent)
        return event.Skip();

    if (tipWindow) {
        wxPoint pos        = parent->ClientToScreen(event.GetPosition());
        wxRect screen_rect = this->GetScreenRect();
        wxString tip       = this->GetToolTipText();
        if (!screen_rect.Contains(pos)) {
            tipWindow->Dismiss();
            tipWindow->Destroy();
            tipWindow = nullptr;
        }
    }

    event.Skip();
}
