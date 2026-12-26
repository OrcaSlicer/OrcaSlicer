#ifndef slic3r_ProjectTabBar_hpp_
#define slic3r_ProjectTabBar_hpp_

#include <wx/bitmap.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/string.h>

#include <vector>

#include "wxExtensions.hpp"

class wxTextCtrl;

namespace Slic3r { namespace GUI {

class Plater;

// The strip above the main tabs that lists the open projects, each with its printer.
class ProjectTabBar : public wxPanel
{
public:
    ProjectTabBar(wxWindow* parent, Plater* plater);

    // Shows or hides the strip, and repaints it if a project's name, printer or unsaved state changed.
    void update();
    void msw_rescale();

private:
    struct Tab
    {
        wxString title;
        wxString printer;
        bool     dirty;
        bool     operator==(const Tab& other) const { return title == other.title && printer == other.printer && dirty == other.dirty; }
    };
    struct Hit
    {
        enum Part { None, Body, Close, Add } part{None};
        int  index{-1};
        bool operator==(const Hit& other) const { return part == other.part && index == other.index; }
    };

    wxRect tab_rect(int index) const;
    wxRect close_rect(int index) const;
    wxRect add_rect() const;
    Hit    hit_test(const wxPoint& pos) const;
    void   set_hovered(const Hit& hit);
    void   on_paint();
    void   on_click(const Hit& hit);
    void   show_menu(int index);
    // Edits the name in place. Enter or a click elsewhere keeps it, Esc drops it.
    void   start_rename(int index);
    void   finish_rename(bool keep);
    void   place_editor();

    Plater*          m_plater;
    std::vector<Tab> m_tabs;
    int              m_active{0};
    Hit              m_hovered;
    ScalableBitmap   m_icon;
    wxTextCtrl*      m_editor{nullptr};
    int              m_renamed{-1};
};

}} // namespace Slic3r::GUI

#endif // slic3r_ProjectTabBar_hpp_
