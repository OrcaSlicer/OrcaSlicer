#include "BBLStatusBarPrint.hpp"

#include <wx/event.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/types.h>
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <utility>
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/wxExtensions.hpp"
#include <algorithm>
#include <cstddef>
#include <wx/timer.h>
#include <wx/gauge.h>
#include <wx/button.h>
#include <wx/statusbr.h>
#include <wx/frame.h>
#include "wx/evtloop.h"
#include <wx/gdicmn.h>
#include <wx/window.h>

#include "I18N.hpp"

#include <iostream>
#include <regex>

namespace Slic3r {

wxDEFINE_EVENT(EVT_SHOW_ERROR_INFO, wxCommandEvent);

BBLStatusBarPrint::BBLStatusBarPrint(wxWindow *parent, int id)
 : m_self{new wxPanel(parent, id == -1 ? wxID_ANY : id)}
    , m_sizer(new wxBoxSizer(wxHORIZONTAL))
{
    m_self->SetBackgroundColour(*wxWHITE);
    wxBoxSizer *m_sizer_body = new wxBoxSizer(wxVERTICAL);
    wxBoxSizer *m_sizer_top = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer *m_sizer_bottom = new wxBoxSizer(wxHORIZONTAL);


    top_panel = new wxPanel(m_self, wxID_ANY);
    top_panel->SetBackgroundColour(*wxWHITE);
    top_panel->SetMinSize(wxSize(m_self->FromDIP(520), m_self->FromDIP(26)));
    top_panel->SetMaxSize(wxSize(m_self->FromDIP(520), m_self->FromDIP(26)));

    m_status_text = new wxStaticText(top_panel, wxID_ANY, wxEmptyString);
    m_status_text->SetForegroundColour(wxColour("#363636"));
    m_status_text->SetMaxSize(wxSize(m_self->FromDIP(STATUS_TEXT_WIDTH), m_self->FromDIP(STATUS_HEIGHT)));
    m_status_text->SetMinSize(wxSize(m_self->FromDIP(STATUS_TEXT_WIDTH), m_self->FromDIP(STATUS_HEIGHT)));
    m_status_text->SetFont(::Label::Body_13);

    m_cancelbutton = new Button(m_self, _L("Cancel"));
    m_cancelbutton->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    m_cancelbutton->Bind(wxEVT_BUTTON,
        [this](wxCommandEvent &evt) {
        m_was_cancelled = true;
        if (m_cancel_cb_fina)
            m_cancel_cb_fina();
    });

    m_stext_percent = new wxStaticText(top_panel, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, 0);
    m_stext_percent->SetForegroundColour(wxColour("#363636"));
    m_stext_percent->SetFont(::Label::Head_13);
    m_stext_percent->Wrap(-1);

    m_sizer_status_text = new wxBoxSizer(wxHORIZONTAL);
    m_link_show_error = new Label(top_panel, _L("Check the reason"));
    m_link_show_error->SetForegroundColour(wxColour("#009688"));
    m_link_show_error->SetFont(::Label::Head_13);
    m_link_show_error->Bind(wxEVT_ENTER_WINDOW, [this](auto &e) { this->m_self->SetCursor(wxCURSOR_HAND); });
    m_link_show_error->Bind(wxEVT_LEAVE_WINDOW, [this](auto &e) { this->m_self->SetCursor(wxCURSOR_ARROW); });

    m_bitmap_show_error_close = create_scaled_bitmap("link_more_error_close", nullptr, 7);
    m_bitmap_show_error_open = create_scaled_bitmap("link_more_error_open", nullptr, 7);
    m_static_bitmap_show_error = new wxStaticBitmap(top_panel, wxID_ANY, m_bitmap_show_error_open, wxDefaultPosition, wxSize(m_self->FromDIP(7), m_self->FromDIP(7)));

    m_link_show_error->Bind(wxEVT_ENTER_WINDOW, [this](auto& e) {this->m_self->SetCursor(wxCURSOR_HAND); });
    m_link_show_error->Bind(wxEVT_LEAVE_WINDOW, [this](auto& e) {this->m_self->SetCursor(wxCURSOR_ARROW); });
    m_link_show_error->Bind(wxEVT_LEFT_DOWN, [this](auto& e) {
        if (!m_show_error_info_state) { m_show_error_info_state = true; m_static_bitmap_show_error->SetBitmap(m_bitmap_show_error_close); }
        else { m_show_error_info_state = false; m_static_bitmap_show_error->SetBitmap(m_bitmap_show_error_open); }
        wxCommandEvent* evt = new wxCommandEvent(EVT_SHOW_ERROR_INFO);
        wxQueueEvent(this->m_self->GetParent(), evt);
    });


    m_link_show_error->Hide();
    m_static_bitmap_show_error->Hide();
    m_static_bitmap_show_error->Bind(wxEVT_ENTER_WINDOW, [this](auto& e) {this->m_self->SetCursor(wxCURSOR_HAND); });
    m_static_bitmap_show_error->Bind(wxEVT_LEAVE_WINDOW, [this](auto& e) {this->m_self->SetCursor(wxCURSOR_ARROW); });
    m_static_bitmap_show_error->Bind(wxEVT_LEFT_DOWN, [this](auto& e) {
        if (!m_show_error_info_state) {m_show_error_info_state = true;m_static_bitmap_show_error->SetBitmap(m_bitmap_show_error_close);}
        else {m_show_error_info_state = false;m_static_bitmap_show_error->SetBitmap(m_bitmap_show_error_open);}
        wxCommandEvent* evt = new wxCommandEvent(EVT_SHOW_ERROR_INFO);
        wxQueueEvent(this->m_self->GetParent(), evt);
    });

    m_sizer_status_text->Add(m_link_show_error, 0, wxALIGN_CENTER, 0);
    m_sizer_status_text->Add(0, 0, 0, wxLEFT, top_panel->FromDIP(4));
    m_sizer_status_text->Add(m_static_bitmap_show_error, 0, wxALIGN_CENTER, 0);


    m_prog = new wxGauge(m_self, wxID_ANY, 100, wxDefaultPosition, wxSize(-1, m_self->FromDIP(6)), wxGA_HORIZONTAL);
    m_prog->SetMinSize(wxSize(m_self->FromDIP(520), m_self->FromDIP(6)));
    m_prog->SetMaxSize(wxSize(m_self->FromDIP(520), m_self->FromDIP(6)));
    m_prog->SetValue(0);

    m_sizer_bottom->Add(m_prog, 1, wxALIGN_CENTER, 0);
    m_sizer_bottom->Add(0, 0, 1, wxEXPAND, 0);


    m_sizer_top->Add(m_status_text, 1, wxEXPAND, 0);
    m_sizer_top->Add(0, 0, 1, wxEXPAND, 0);
    m_sizer_top->Add(m_sizer_status_text, 0, wxALIGN_CENTER, 0);
    m_sizer_top->Add(m_stext_percent, 0, wxEXPAND, 0);

    top_panel->SetSizer(m_sizer_top);
    top_panel->Layout();

    m_sizer_body->Add(top_panel, 0, wxEXPAND, 0);
    m_sizer_body->Add(m_sizer_bottom, 0, wxEXPAND, 0);
    m_sizer_body->Add(0, 0, 1, wxEXPAND, 0);

    wxBoxSizer *m_sizer_button = new wxBoxSizer(wxVERTICAL);
    m_sizer_button->Add(m_cancelbutton, 0, wxALIGN_CENTER | wxLEFT, m_self->FromDIP(15));

    m_sizer->Add(m_sizer_body, 1, wxALIGN_CENTER, 0);
    m_sizer->Add(m_sizer_button, 0, wxALIGN_CENTER, 0);

    m_self->SetSizer(m_sizer);
    m_self->Layout();
    m_sizer->Fit(m_self);

    m_parent_min_height = parent->GetMinSize().y;
    m_parent_max_height = parent->GetMaxSize().y;
}

void BBLStatusBarPrint::set_prog_block()
{
}

int BBLStatusBarPrint::get_progress() const
{
    return m_prog->GetValue();
}

void BBLStatusBarPrint::set_progress(int val)
{
    if(val < 0) return;

    //add the logic for arrange/orient jobs, which don't call stop_busy
    if (!m_prog->IsShown()) {
        m_sizer->Show(m_prog);
        m_sizer->Show(m_cancelbutton);
    }
    m_prog->SetValue(val);
    set_percent_text(wxString::Format("%d%%", val));

    m_sizer->Layout();
}

int BBLStatusBarPrint::get_range() const
{
    return m_prog->GetRange();
}

void BBLStatusBarPrint::set_range(int val)
{
    if(val != m_prog->GetRange()) {
        m_prog->SetRange(val);
    }
}

void BBLStatusBarPrint::clear_percent()
{
    //set_percent_text(wxEmptyString);
    if (!m_link_show_error->IsShown()) /*do not hide cancel if there are errors*/ {
        m_cancelbutton->Hide();
    }
}

void BBLStatusBarPrint::show_error_info(wxString msg, int code, wxString description, wxString extra)
{
    set_status_text(msg);
    m_prog->Hide();
    m_stext_percent->Hide();
    m_link_show_error->Show();
    m_static_bitmap_show_error->Show();

    m_status_min_height = ERROR_STATUS_HEIGHT;
    fit_status_text_height();

    m_cancelbutton->Show();
    m_self->Layout();
    m_sizer->Layout();
}

void BBLStatusBarPrint::show_progress(bool show)
{
    if (show) {
        m_sizer->Show(m_prog);
        m_sizer->Layout();
    }
    else {
        m_sizer->Hide(m_prog);
        m_sizer->Layout();
    }
}

void BBLStatusBarPrint::start_busy(int rate)
{
    m_busy = true;
    show_progress(true);
    show_cancel_button();
}

void BBLStatusBarPrint::stop_busy()
{
    show_progress(false);
    hide_cancel_button();
    m_prog->SetValue(0);
    m_sizer->Layout();
    m_busy = false;
}

void BBLStatusBarPrint::set_cancel_callback_fina(BBLStatusBarPrint::CancelFn ccb)
{
    m_cancel_cb_fina = ccb;
     if (ccb) {
        m_sizer->Show(m_cancelbutton);
    } else {
        m_sizer->Hide(m_cancelbutton);
    }
}

void BBLStatusBarPrint::set_cancel_callback(BBLStatusBarPrint::CancelFn ccb) {
    /*  m_cancel_cb = ccb;
      if (ccb) {
          m_sizer->Show(m_cancelbutton);
      }
      else {
          m_sizer->Hide(m_cancelbutton);
      }
      m_sizer->Layout();*/
}

wxPanel* BBLStatusBarPrint::get_panel()
{
    return m_self;
}

bool BBLStatusBarPrint::is_english_text(wxString str)
{
    std::regex reg("^[0-9a-zA-Z]+$");
    std::smatch matchResult;

    std::string pattern_Special = "{}[]<>~!@#$%^&*(),.?/ :";
    for (auto i = 0; i < str.Length(); i++) {
        std::string regex_str = wxString(str[i]).ToStdString();
        if (std::regex_match(regex_str, matchResult, reg)) {
            continue;
        }
        else {
            int result = pattern_Special.find(regex_str.c_str());
            if (result < 0 || result > pattern_Special.length()) {
                return false;
            }
        }
    }
    return true;
}

bool BBLStatusBarPrint::format_text(wxStaticText* dc, int width, const wxString& text, wxString& multiline_text)
{
    bool multiline = false;
    multiline_text = text;
    if (width > 0 && dc->GetTextExtent(text).x > width) {
        size_t start = 0;
        while (true) {
            size_t idx = size_t(-1);
            for (size_t i = start; i < multiline_text.Len(); i++) {
                if (multiline_text[i] == ' ') {
                    if (dc->GetTextExtent(multiline_text.SubString(start, i)).x < width)
                        idx = i;
                    else {
                        if (idx == size_t(-1)) idx = i;
                        break;
                    }
                }
            }
            if (idx == size_t(-1)) break;
            multiline = true;
            multiline_text[idx] = '\n';
            start = idx + 1;
            if (dc->GetTextExtent(multiline_text.Mid(start)).x < width) break;
        }
    }
    return multiline;
    //return dc->GetTextExtent(multiline_text);
}


void BBLStatusBarPrint::set_status_text(const wxString& txt)
{
    //auto txtss = "Sending the printing task has timed out.\nPlease try again!";
    //auto txtss = "The printing project is being uploaded... 25%%";
    //m_status_text->SetLabelText(txtss);
    //wxString str;
    //format_text(m_status_text, m_self->FromDIP(300), txt, str);

    //if (m_status_text->GetTextExtent(txt).x > m_self->FromDIP(360)) {
    //    m_status_text->SetSize(m_self->FromDIP(360), m_self->FromDIP(40));
    //}
    //if (m_prog->IsShown()) {
    //    top_panel->SetMinSize(wxSize(m_self->FromDIP(550), m_self->FromDIP(26)));
    //    top_panel->SetMaxSize(wxSize(m_self->FromDIP(550), m_self->FromDIP(26)));
    //    m_status_text->SetMaxSize(wxSize(m_self->FromDIP(400), m_self->FromDIP(26)));
    //    m_status_text->SetMinSize(wxSize(m_self->FromDIP(400), m_self->FromDIP(26)));
    //} else {
    //    top_panel->SetMinSize(wxSize(m_self->FromDIP(550), m_self->FromDIP(32)));
    //    top_panel->SetMaxSize(wxSize(m_self->FromDIP(550), m_self->FromDIP(32)));
    //    m_status_text->SetMaxSize(wxSize(m_self->FromDIP(400), m_self->FromDIP(32)));
    //    m_status_text->SetMinSize(wxSize(m_self->FromDIP(400), m_self->FromDIP(32)));
    //}
    m_status_text->SetLabelText(txt);
    fit_status_text_height();
    m_self->Layout();

    //m_status_text->Wrap(m_self->FromDIP(360));
    //m_status_text->Layout();
    //m_self->Layout();
    //if (is_english_text(str)) m_status_text->Wrap(m_self->FromDIP(280));
}

void BBLStatusBarPrint::fit_parent_height(int extra_height)
{
    // A parent with a fixed height (the send dialog's page book is 32 DIP) would clip the extra lines, so its
    // min and max height grow by them while they are shown and go back to the original size after.
    wxWindow *parent = m_self->GetParent();
    if (parent == nullptr || m_parent_max_height == wxDefaultCoord)
        return;
    const int grow = std::max(0, extra_height);
    const int min_height = m_parent_min_height == wxDefaultCoord ? wxDefaultCoord : m_parent_min_height + grow;
    parent->SetMinSize(wxSize(parent->GetMinSize().x, min_height));
    parent->SetMaxSize(wxSize(parent->GetMaxSize().x, m_parent_max_height + grow));
}

int BBLStatusBarPrint::status_text_width() const
{
    int beside = 0;
    if (m_link_show_error->IsShown())
        beside = m_link_show_error->GetBestSize().x + m_static_bitmap_show_error->GetBestSize().x + m_self->FromDIP(4);
    else if (m_stext_percent->IsShown())
        beside = m_stext_percent->GetTextExtent("100%").x;
    const int width = m_self->FromDIP(STATUS_PANEL_WIDTH) - beside - m_self->FromDIP(STATUS_TEXT_GAP);
    return std::clamp(width, m_self->FromDIP(STATUS_TEXT_MIN), m_self->FromDIP(STATUS_TEXT_WIDTH));
}

void BBLStatusBarPrint::fit_status_text_height()
{
    // The status text box takes the row less what sits beside it. A message wider than that (longer translations,
    // or larger fonts as on GTK) wraps onto a second line, which a one-line-high box cuts off. Size the box, and
    // the dialog holding it, for the lines the text needs.
    const int width = status_text_width();
    wxString  wrapped;
    format_text(m_status_text, width, m_status_text->GetLabelText(), wrapped);
    const int lines  = 1 + static_cast<int>(std::count(wrapped.begin(), wrapped.end(), '\n'));
    const int height = std::max(m_self->FromDIP(m_status_min_height), lines * m_status_text->GetCharHeight() + m_self->FromDIP(STATUS_TEXT_PADDING));
    if (height == m_status_text->GetMinSize().y && width == m_status_text->GetMinSize().x)
        return;

    top_panel->SetMinSize(wxSize(m_self->FromDIP(STATUS_PANEL_WIDTH), height));
    top_panel->SetMaxSize(wxSize(m_self->FromDIP(STATUS_PANEL_WIDTH), height));
    m_status_text->SetMinSize(wxSize(width, height));
    m_status_text->SetMaxSize(wxSize(width, height));
    fit_parent_height(height - m_self->FromDIP(m_status_min_height));
    if (wxWindow *dialog = wxGetTopLevelParent(m_self)) {
        dialog->Layout();
        dialog->Fit();
    }
}

void BBLStatusBarPrint::set_percent_text(const wxString &txt)
{
    m_stext_percent->SetLabelText(txt);
}

void BBLStatusBarPrint::set_status_text(const std::string& txt)
{
    this->set_status_text(txt.c_str());
}

void BBLStatusBarPrint::set_status_text(const char *txt)
{
    this->set_status_text(wxString::FromUTF8(txt));
    get_panel()->GetParent()->Layout();
    get_panel()->GetParent()->Update();
}

void BBLStatusBarPrint::msw_rescale() {
    //set_prog_block();
    m_cancelbutton->Rescale(); // ORCA rescale applies style
}

wxString BBLStatusBarPrint::get_status_text() const
{
    return m_status_text->GetLabelText();
}

bool BBLStatusBarPrint::update_status(wxString &msg, bool &was_cancel, int percent, bool yield)
{
    set_status_text(msg);
    if (percent >= 0)
        this->set_progress(percent);

    if (yield)
        wxEventLoopBase::GetActive()->YieldFor(wxEVT_CATEGORY_UI | wxEVT_CATEGORY_USER_INPUT);
    was_cancel = m_was_cancelled;
    return true;
}

void BBLStatusBarPrint::reset()
{
    m_link_show_error->Hide();
    m_static_bitmap_show_error->Hide();
    m_prog->Show();
    m_stext_percent->Show();
    m_cancelbutton->Enable();
    m_cancelbutton->Show();
    m_was_cancelled = false;

    m_status_min_height = STATUS_HEIGHT;
    set_status_text("");
    set_progress(0);
    set_percent_text(wxString::Format("%d%%", 0));
}

void BBLStatusBarPrint::set_font(const wxFont &font)
{
    m_self->SetFont(font);
}

void BBLStatusBarPrint::show_cancel_button()
{
    m_sizer->Show(m_cancelbutton);
    m_sizer->Layout();
}

void BBLStatusBarPrint::hide_cancel_button()
{
    m_sizer->Hide(m_cancelbutton);
    m_cancelbutton->Hide();
    m_sizer->Layout();
}

void BBLStatusBarPrint::change_button_label(wxString name)
{
    m_cancelbutton->SetLabel(name);
}

void BBLStatusBarPrint::disable_cancel_button()
{
    m_cancelbutton->Disable();
}

void BBLStatusBarPrint::enable_cancel_button()
{
    m_cancelbutton->Enable();
}

}
