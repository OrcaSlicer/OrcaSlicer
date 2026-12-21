#pragma once

#include "AMSItem.hpp"

#include <wx/string.h>
#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <slic3r/GUI/wxExtensions.hpp>
#include <wx/window.h>

#include <functional>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

struct FocusToolCell
{
    int       tool{-1};
    wxString  label;
    bool      current{false};

    bool operator==(const FocusToolCell& o) const
    {
        return tool == o.tool && label == o.label && current == o.current;
    }
    bool operator!=(const FocusToolCell& o) const { return !(*this == o); }
};

struct FocusWireStyle
{
    bool     dotted{false};
    wxColour colour;

    bool operator==(const FocusWireStyle& o) const
    {
        return dotted == o.dotted && colour == o.colour;
    }
    bool operator!=(const FocusWireStyle& o) const { return !(*this == o); }
};

struct FocusToolWire
{
    int             tool{-1};
    bool            active{false};
    FocusWireStyle  style;
    int             x{-1};
    bool            enter_left{false};
};

// One-row tool rail. Each cell has a toolhead icon and a tool label; clicking the cell selects
// the tool. The rail never shrinks its cells to fit: the surrounding focus map scrolls
// horizontally instead.
class AMSFocusToolRail : public wxWindow
{
public:
    using ToolFn = std::function<void(int)>;

    AMSFocusToolRail(wxWindow* parent, ToolFn on_tool);

    void SetTools(std::vector<FocusToolCell> tools, int target_tool);
    void SetToolCenters(std::vector<int> centers);
    void SetWireStubs(std::vector<FocusToolWire> wires);
    bool ToolCenterInClient(int tool, int& x) const;
    bool ToolIconRectInClient(int tool, wxRect& rect) const;
    int  ContentWidth() const;
    int  CellHeight() const;
    int  cell_width() const { return FromDIP(128); }
    int  cell_gap() const { return FromDIP(4); }
    void Relayout();
    void msw_rescale();

private:
    struct CellGeometry
    {
        wxRect   icon;
        wxString shown;
        wxSize   text_size;
        int      label_x{0};
    };
    void        update_layout();
    int         cell_left(int index) const;
    CellGeometry cell_geometry(int index) const;
    int         hit_cell(const wxPoint& pt) const;
    void on_paint(wxPaintEvent& event);
    void on_left_down(wxMouseEvent& event);
    void on_motion(wxMouseEvent& event);
    void on_size(wxSizeEvent& event);

    std::vector<FocusToolCell> m_tools;
    std::vector<int>           m_centers;
    std::vector<FocusToolWire> m_wire_stubs;
    int                        m_target{-1};
    ToolFn                     m_on_tool;
    int                        m_cell_w{0};
    int                        m_start_x{0};
    int                        m_hover{-1};
    ScalableBitmap             m_toolhead_icon;
};

struct FocusWire
{
    int            from_x{0};
    int            x{0};
    bool           active{false};
    FocusWireStyle style;
    int            tool{-1};
    bool           enter_left{false};
};

// Wires from every lane group down to the tools it feeds.
class AMSFocusWires : public wxWindow
{
public:
    explicit AMSFocusWires(wxWindow* parent);

    void SetWires(std::vector<FocusWire> wires, const wxColour& active_colour, int selected_tool = -1);

private:
    void on_paint(wxPaintEvent& event);
    void on_size(wxSizeEvent& event);

    std::vector<FocusWire> m_wires;
    wxColour           m_active_colour;
    int                m_selected_tool{-1};
};

}} // namespace Slic3r::GUI