#include "HyperLink.hpp"
#include "StateColor.hpp"
#include "../GUI_App.hpp"
#include "Label.hpp"
#include <wx/string.h>
#include <wx/wx.h>
#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/utils.h>

class wxWindow;

namespace Slic3r { namespace GUI {

// used slightly different color otherwise automatically uses ColorForDark that not visible enough
static wxColour normal_color() { return StateColor::darkModeColorFor(wxColour("#009687")); }

HyperLink::HyperLink(wxWindow* parent, const wxString& label, const wxString& url, long style)
    : wxStaticText(parent, wxID_ANY, label)
    , m_url(url)
{
    SetForegroundColour(normal_color());
    HyperLink::SetFont(Label::Head_14);
    SetCursor(wxCursor(wxCURSOR_HAND));

    if (!m_url.IsEmpty())
        SetToolTip(m_url);

    Bind(wxEVT_LEFT_DOWN, ([this](wxMouseEvent& e) {
             if (!m_url.IsEmpty())
                 wxLaunchDefaultBrowser(m_url);
         }));

    Bind(wxEVT_ENTER_WINDOW, ([this](wxMouseEvent& e) {
             SetForegroundColour(StateColor::AccentHoverColor(wxGetApp().dark_mode()));
             Refresh();
         }));
    Bind(wxEVT_LEAVE_WINDOW, ([this](wxMouseEvent& e) {
             SetForegroundColour(normal_color());
             Refresh();
         }));
}

bool HyperLink::SetFont(const wxFont& font)
{ // ensure it stays underlined
    wxFont f = font;
    f.SetUnderlined(true);
    return wxStaticText::SetFont(f);
}

void HyperLink::SetURL(const wxString& url)
{
    m_url = url;
    SetToolTip(m_url);
}

wxString HyperLink::GetURL() const { return m_url; }

}} // namespace Slic3r::GUI
