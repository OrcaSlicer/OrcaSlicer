#ifndef slic3r_GUI_LabeledStaticBox_hpp_
#define slic3r_GUI_LabeledStaticBox_hpp_

#include <wx/window.h>
#include <wx/dc.h>
#include <wx/dcgraph.h>
#include <wx/dcclient.h>
#include <wx/dcbuffer.h>
#include <wx/settings.h>
#include <wx/statbox.h>
#include <wx/pen.h>

#include "libslic3r/Utils.hpp"

#include "StateHandler.hpp"

#ifdef __WXOSX__
// macOS-only: strips the native NSBox border/margin so the box can be
// custom-drawn. Declared here (widgets layer), implemented in MacUtils.mm -
// the legacy declaration in slic3r/GUI/GUI_Utils.hpp is gone.
namespace Slic3r { namespace GUI {
void staticbox_remove_margin(wxStaticBox* sb);
} }
#endif


class LabeledStaticBox : public wxStaticBox
{
public:
    LabeledStaticBox();

    LabeledStaticBox(
        wxWindow*       parent,
        const wxString& label   = wxEmptyString,
        const wxPoint&  pos     = wxDefaultPosition,
        const wxSize&   size    = wxDefaultSize,
        long            style   = 0
    );

    bool Create(
        wxWindow*       parent,
        const wxString& label   = wxEmptyString,
        const wxPoint&  pos     = wxDefaultPosition,
        const wxSize&   size    = wxDefaultSize,
        long            style   = 0
    );

    void SetCornerRadius(int radius);

    void SetBorderWidth(int width);

    void SetBorderColor(StateColor const &color);

    bool SetFont(const wxFont& set_font);

    bool Enable(bool enable) override;

private:
    void PickDC(wxDC& dc);
    virtual void DrawBorderAndLabel(wxDC& dc);

protected:
    StateHandler state_handler;
    StateColor   text_color;
    StateColor   border_color;
    StateColor   background_color;
    int          m_border_width;
    int          m_radius;
    wxFont       m_font;
    wxString     m_label;
    int          m_label_height;
    int          m_label_width;
    float        m_scale;
    wxPoint      m_pos;

    void GetBordersForSizer(int *borderTop, int *borderOther) const override;

};

#endif // !slic3r_GUI_LabeledStaticBox_hpp_