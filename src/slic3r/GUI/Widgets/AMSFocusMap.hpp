#pragma once

#include "AMSItem.hpp"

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
    bool      ext_exists{false};
    bool      ext_empty{false};
    bool      ext_loaded{false};
    wxString  ext_material;
    wxColour  ext_colour;

    bool operator==(const FocusToolCell& o) const
    {
        return tool == o.tool && label == o.label && current == o.current &&
               ext_exists == o.ext_exists && ext_empty == o.ext_empty &&
               ext_loaded == o.ext_loaded && ext_material == o.ext_material &&
               ext_colour == o.ext_colour;
    }
    bool operator!=(const FocusToolCell& o) const { return !(*this == o); }
};

struct FocusWireStyle
{
    bool     external{false};
    bool     dotted{false};
    wxColour colour;

    bool operator==(const FocusWireStyle& o) const
    {
        return external == o.external && dotted == o.dotted && colour == o.colour;
    }
    bool operator!=(const FocusWireStyle& o) const { return !(*this == o); }
};

struct FocusToolWire
{
    int             tool{-1};
    bool            active{false};
    FocusWireStyle  style;
};

// One-row tool rail. Each cell has a toolhead icon and a tool label; when the matching external
// holder has no card in the source row, its full filament tile sits to the left of the icon joined
// by a line in the holder's colour, solid while loaded and dotted otherwise. Clicking the tool
// selects it, clicking the tile selects the holder and clicking its edit icon opens the editor.
// The rail never shrinks its cells to fit: the surrounding focus map scrolls horizontally instead.
class AMSFocusToolRail : public wxWindow
{
public:
    using ToolFn    = std::function<void(int)>;
    using ExtFn     = std::function<void(int)>;
    using ExtEditFn = std::function<void(int)>;

    AMSFocusToolRail(wxWindow* parent, ToolFn on_tool, ExtFn on_ext, ExtEditFn on_ext_edit = {});

    void SetTools(std::vector<FocusToolCell> tools, int target_tool);
    void SetToolCenters(std::vector<int> centers);
    void SetWireStubs(std::vector<FocusToolWire> wires);
    bool ToolCenterInClient(int tool, int& x) const;
    int  ContentWidth() const;
    int  CellHeight() const;
    int  cell_width() const { return FromDIP(128); }
    int  cell_gap() const { return FromDIP(4); }
    void Relayout();
    void msw_rescale();

private:
    struct CellGeometry
    {
        wxRect   ext_title;
        wxRect   swatch;
        wxRect   edit;
        wxRect   icon;
        wxString shown;
        wxSize   text_size;
        int      label_x{0};
        bool     has_ext{false};
    };
    void        update_layout();
    int         cell_left(int index) const;
    CellGeometry cell_geometry(int index) const;
    int         hit_cell(const wxPoint& pt) const;
    bool hit_ext(const wxPoint& pt, int cell_index) const;
    bool hit_ext_edit(const wxPoint& pt, int cell_index) const;
    void on_paint(wxPaintEvent& event);
    void on_left_down(wxMouseEvent& event);
    void on_left_dclick(wxMouseEvent& event);
    void on_motion(wxMouseEvent& event);
    void on_size(wxSizeEvent& event);

    std::vector<FocusToolCell> m_tools;
    std::vector<int>           m_centers;
    std::vector<FocusToolWire> m_wire_stubs;
    int                        m_target{-1};
    ToolFn                     m_on_tool;
    ExtFn                      m_on_ext;
    ExtEditFn                  m_on_ext_edit;
    int                        m_cell_w{0};
    int                        m_start_x{0};
    int                        m_hover{-1};
    bool                       m_hover_ext{false};
    ScalableBitmap             m_toolhead_icon;
    ScalableBitmap             m_editable_icon;
    ScalableBitmap             m_editable_light_icon;
};

struct FocusWire
{
    int            from_x{0};
    int            x{0};
    bool           active{false};
    FocusWireStyle style;
};

// Wires from every lane group down to the tools it feeds.
class AMSFocusWires : public wxWindow
{
public:
    explicit AMSFocusWires(wxWindow* parent);

    void SetWires(std::vector<FocusWire> wires, const wxColour& active_colour);

private:
    void on_paint(wxPaintEvent& event);
    void on_size(wxSizeEvent& event);

    std::vector<FocusWire> m_wires;
    wxColour           m_active_colour;
};

}} // namespace Slic3r::GUI