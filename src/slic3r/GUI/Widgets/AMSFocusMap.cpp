#include "AMSFocusMap.hpp"

#include "Label.hpp"
#include "../GUI_App.hpp"
#include "../I18N.hpp"
#include "../Utils/WxFontUtils.hpp"
#include "StateColor.hpp"
#include <wx/control.h>
#include <wx/dcbuffer.h>
#include <wx/dcclient.h>

#include <algorithm>
#include <utility>

namespace Slic3r { namespace GUI {

namespace {

wxColour panel_bg()
{
    return StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR);
}

wxColour card_bg()
{
    return StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR);
}

wxColour text_colour()
{
    return wxGetApp().dark_mode() ? wxColour(240, 240, 245) : AMS_CONTROL_GRAY800;
}

wxColour muted_colour()
{
    return wxGetApp().dark_mode() ? wxColour(190, 190, 205) : AMS_CONTROL_GRAY700;
}

wxString short_text(wxDC& dc, const wxString& text, int width)
{
    return wxControl::Ellipsize(text, dc, wxELLIPSIZE_END, std::max(0, width));
}

wxPen focus_wire_pen(const wxWindow& window, bool active, const FocusWireStyle& style, const wxColour& active_colour)
{
    if (active || !style.external)
        return wxPen(active ? active_colour : AMS_CONTROL_GRAY500, window.FromDIP(2), wxPENSTYLE_SOLID);
    const wxColour colour = style.colour.IsOk() ? style.colour : AMS_CONTROL_GRAY500;
    return wxPen(colour, window.FromDIP(2), style.dotted ? wxPENSTYLE_DOT : wxPENSTYLE_SOLID);
}

} // namespace

AMSFocusToolRail::AMSFocusToolRail(wxWindow* parent, ToolFn on_tool, ExtFn on_ext, ExtEditFn on_ext_edit)
    : wxWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    , m_on_tool(std::move(on_tool))
    , m_on_ext(std::move(on_ext))
    , m_on_ext_edit(std::move(on_ext_edit))
{
    SetName("Tools");
    m_toolhead_icon = ScalableBitmap(this, "single_nozzle_n", 48);
    m_editable_icon = ScalableBitmap(this, "ams_editable", 14);
    m_editable_light_icon = ScalableBitmap(this, "ams_editable_light", 14);
    SetBackgroundColour(panel_bg());
    Bind(wxEVT_PAINT, &AMSFocusToolRail::on_paint, this);
    Bind(wxEVT_LEFT_DOWN, &AMSFocusToolRail::on_left_down, this);
    Bind(wxEVT_LEFT_DCLICK, &AMSFocusToolRail::on_left_dclick, this);
    Bind(wxEVT_MOTION, &AMSFocusToolRail::on_motion, this);
    Bind(wxEVT_SIZE, &AMSFocusToolRail::on_size, this);
    Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& e) { m_hover = -1; m_hover_ext = false; SetToolTip(wxEmptyString); Refresh(); e.Skip(); });
}

void AMSFocusToolRail::Relayout()
{
    update_layout();
    Refresh();
}

void AMSFocusToolRail::msw_rescale()
{
    m_toolhead_icon.msw_rescale();
    m_editable_icon.msw_rescale();
    m_editable_light_icon.msw_rescale();
    Refresh();
}

void AMSFocusToolRail::SetTools(std::vector<FocusToolCell> tools, int target_tool)
{
    m_tools = std::move(tools);
    m_target = target_tool;
    m_hover = -1;
    m_hover_ext = false;
    update_layout();
    Refresh();
}

void AMSFocusToolRail::SetToolCenters(std::vector<int> centers)
{
    if (m_centers == centers)
        return;
    m_centers = std::move(centers);
    Refresh();
}

void AMSFocusToolRail::SetWireStubs(std::vector<FocusToolWire> wires)
{
    bool changed = wires.size() != m_wire_stubs.size();
    if (!changed) {
        for (std::size_t i = 0; i < wires.size(); ++i)
            if (wires[i].tool != m_wire_stubs[i].tool || wires[i].active != m_wire_stubs[i].active ||
                wires[i].style != m_wire_stubs[i].style) {
                changed = true;
                break;
            }
    }
    if (!changed)
        return;
    m_wire_stubs = std::move(wires);
    Refresh();
}

void AMSFocusToolRail::update_layout()
{
    const int gap = cell_gap();
    const int cell_w = cell_width();
    const int avail = std::max(FromDIP(100), GetClientSize().x);
    const int count = static_cast<int>(m_tools.size());
    const int total = count * cell_w + std::max(0, count - 1) * gap;
    m_cell_w = cell_w;
    m_start_x = total <= avail ? (avail - total) / 2 : 0;
}

int AMSFocusToolRail::ContentWidth() const
{
    if (!m_centers.empty()) {
        int right = 0;
        for (int center : m_centers)
            if (center >= 0)
                right = std::max(right, center + FromDIP(44));
        return right;
    }
    const int count = static_cast<int>(m_tools.size());
    return count > 0 ? count * cell_width() + (count - 1) * cell_gap() : 0;
}

int AMSFocusToolRail::CellHeight() const
{
    return FromDIP(108);
}

int AMSFocusToolRail::cell_left(int index) const
{
    return m_start_x + index * (m_cell_w + cell_gap());
}

AMSFocusToolRail::CellGeometry AMSFocusToolRail::cell_geometry(int index) const
{
    CellGeometry geometry;
    if (index < 0 || index >= static_cast<int>(m_tools.size()))
        return geometry;
    const FocusToolCell& cell = m_tools[static_cast<size_t>(index)];
    const wxSize icon_size = m_toolhead_icon.GetBmpSize();
    const int margin = FromDIP(2);
    const int icon_gap = FromDIP(4);
    const int card_w = cell.ext_exists ? FromDIP(52) : 0;
    const int line_gap = cell.ext_exists ? FromDIP(20) : 0;
    const int avail = std::max(0, m_cell_w - margin * 2);
    wxClientDC dc(const_cast<AMSFocusToolRail*>(this));
    dc.SetFont(Label::Body_14);
    const int text_avail = std::max(0, avail - card_w - line_gap - icon_size.x - icon_gap);
    geometry.shown = short_text(dc, cell.label, text_avail);
    geometry.text_size = dc.GetTextExtent(geometry.shown);
    const bool custom_center = index < static_cast<int>(m_centers.size()) && m_centers[static_cast<size_t>(index)] >= 0;
    int group_x = 0;
    if (custom_center) {
        const int icon_x = m_centers[static_cast<size_t>(index)] - icon_size.x / 2;
        group_x = icon_x - (cell.ext_exists ? card_w + line_gap : 0);
    } else {
        const int group_w = card_w + line_gap + icon_size.x + icon_gap + geometry.text_size.x;
        group_x = cell_left(index) + margin + std::max(0, (avail - group_w) / 2);
    }
    const int icon_y = (CellHeight() - icon_size.y) / 2;
    geometry.has_ext = cell.ext_exists;
    if (cell.ext_exists) {
        const int title_h = FromDIP(20);
        const int title_gap = FromDIP(4);
        const int card_h = FromDIP(80);
        const int top = (CellHeight() - (title_h + title_gap + card_h)) / 2;
        geometry.ext_title = wxRect(group_x, top, card_w, title_h);
        geometry.swatch = wxRect(group_x, top + title_h + title_gap, card_w, card_h);
        geometry.edit = wxRect(geometry.swatch.x, geometry.swatch.GetBottom() - FromDIP(22), geometry.swatch.width, FromDIP(22));
        geometry.icon = wxRect(group_x + card_w + line_gap, icon_y, icon_size.x, icon_size.y);
    } else {
        geometry.icon = wxRect(group_x, icon_y, icon_size.x, icon_size.y);
    }
    geometry.label_x = geometry.icon.x + geometry.icon.width + icon_gap;
    return geometry;
}

int AMSFocusToolRail::hit_cell(const wxPoint& pt) const
{
    if (pt.y < 0 || pt.y > CellHeight())
        return -1;
    for (int i = 0; i < static_cast<int>(m_tools.size()); ++i) {
        const bool custom_center = i < static_cast<int>(m_centers.size()) && m_centers[static_cast<size_t>(i)] >= 0;
        if (custom_center) {
            const CellGeometry geometry = cell_geometry(i);
            const int left = geometry.has_ext ? geometry.swatch.x : geometry.icon.x;
            const int right = geometry.label_x + geometry.text_size.x;
            if (pt.x >= left - FromDIP(2) && pt.x <= right + FromDIP(2))
                return i;
            continue;
        }
        const int left = cell_left(i);
        if (pt.x >= left && pt.x < left + m_cell_w)
            return i;
    }
    return -1;
}

bool AMSFocusToolRail::hit_ext(const wxPoint& pt, int cell_index) const
{
    const CellGeometry geometry = cell_geometry(cell_index);
    if (!geometry.has_ext)
        return false;
    wxRect swatch = geometry.swatch;
    swatch.Inflate(FromDIP(2));
    swatch.y = geometry.ext_title.y;
    swatch.height = geometry.swatch.GetBottom() - swatch.y + FromDIP(2);
    return swatch.Contains(pt);
}

bool AMSFocusToolRail::hit_ext_edit(const wxPoint& pt, int cell_index) const
{
    const CellGeometry geometry = cell_geometry(cell_index);
    return geometry.has_ext && geometry.edit.Contains(pt);
}

void AMSFocusToolRail::on_left_down(wxMouseEvent& event)
{
    const int index = hit_cell(event.GetPosition());
    if (index >= 0 && index < static_cast<int>(m_tools.size())) {
        const FocusToolCell& cell = m_tools[static_cast<size_t>(index)];
        if (cell.ext_exists && hit_ext(event.GetPosition(), index)) {
            if (hit_ext_edit(event.GetPosition(), index)) {
                if (m_on_ext_edit)
                    m_on_ext_edit(cell.tool);
            } else if (m_on_ext) {
                m_on_ext(cell.tool);
            }
        } else if (m_on_tool) {
            m_on_tool(cell.tool);
        }
    }
    event.Skip();
}

void AMSFocusToolRail::on_left_dclick(wxMouseEvent& event)
{
    const int index = hit_cell(event.GetPosition());
    if (index >= 0 && index < static_cast<int>(m_tools.size())) {
        const FocusToolCell& cell = m_tools[static_cast<size_t>(index)];
        if (cell.ext_exists && hit_ext(event.GetPosition(), index) && m_on_ext_edit)
            m_on_ext_edit(cell.tool);
    }
    event.Skip();
}

void AMSFocusToolRail::on_motion(wxMouseEvent& event)
{
    const int index = hit_cell(event.GetPosition());
    const bool ext = index >= 0 && m_tools[static_cast<size_t>(index)].ext_exists &&
                     hit_ext(event.GetPosition(), index);
    if (index != m_hover || ext != m_hover_ext) {
        m_hover = index;
        m_hover_ext = ext;
        if (index >= 0 && index < static_cast<int>(m_tools.size()))
            SetToolTip(m_tools[static_cast<size_t>(index)].label);
        else
            SetToolTip(wxEmptyString);
        Refresh();
    }
    event.Skip();
}

void AMSFocusToolRail::on_size(wxSizeEvent& event)
{
    update_layout();
    event.Skip();
}

bool AMSFocusToolRail::ToolCenterInClient(int tool, int& x) const
{
    for (int i = 0; i < static_cast<int>(m_tools.size()); ++i) {
        if (m_tools[static_cast<size_t>(i)].tool != tool)
            continue;
        const CellGeometry geometry = cell_geometry(i);
        x = geometry.icon.x + geometry.icon.width / 2;
        return true;
    }
    return false;
}

void AMSFocusToolRail::on_paint(wxPaintEvent& event)
{
    wxAutoBufferedPaintDC dc(this);
    dc.SetBackground(wxBrush(panel_bg()));
    dc.Clear();
    for (int i = 0; i < static_cast<int>(m_tools.size()); ++i) {
        const FocusToolCell& cell = m_tools[static_cast<size_t>(i)];
        const bool target = cell.tool >= 0 && cell.tool == m_target;
        const bool hover = i == m_hover && !m_hover_ext;
        const bool ext_hover = i == m_hover && m_hover_ext;
        const CellGeometry geometry = cell_geometry(i);

        for (const FocusToolWire& stub : m_wire_stubs) {
            if (stub.tool != cell.tool)
                continue;
            dc.SetPen(focus_wire_pen(*this, stub.active, stub.style, AMS_CONTROL_BRAND_COLOUR));
            dc.DrawLine(geometry.icon.x + geometry.icon.width / 2, 0,
                        geometry.icon.x + geometry.icon.width / 2, geometry.icon.y);
            break;
        }

        dc.SetTextForeground(cell.tool < 0 ? muted_colour() : (target || hover ? AMS_CONTROL_BRAND_COLOUR : text_colour()));
        dc.SetFont(Label::Body_14);
        if (m_toolhead_icon.bmp().IsOk())
            dc.DrawBitmap(m_toolhead_icon.bmp(), geometry.icon.x, geometry.icon.y, true);
        dc.DrawText(geometry.shown, geometry.label_x, geometry.icon.y + (geometry.icon.height - geometry.text_size.y) / 2);

        if (cell.ext_exists) {
            wxColour line_col = ext_hover ? AMS_CONTROL_BRAND_COLOUR : (cell.ext_empty ? AMS_CONTROL_GRAY500 : cell.ext_colour);
            if (!ext_hover && !wxGetApp().dark_mode() && line_col.GetLuminance() > 0.9)
                line_col = AMS_CONTROL_GRAY500;
            const int line_y = geometry.icon.y + geometry.icon.height / 2;
            dc.SetPen(wxPen(line_col, FromDIP(2),
                            cell.ext_loaded ? wxPENSTYLE_SOLID : wxPENSTYLE_DOT));
            dc.DrawLine(geometry.swatch.GetRight() + FromDIP(1), line_y, geometry.icon.x - FromDIP(2), line_y);

            dc.SetFont(Label::Body_13);
            WxFontUtils::get_suitable_font_size(0.7 * FromDIP(28), dc);
            dc.SetTextForeground(ext_hover ? AMS_CONTROL_BRAND_COLOUR : StateColor::darkModeColorFor(AMS_CONTROL_GRAY800));
            const wxString ext_title = _L("Ext");
            const wxSize title_size = dc.GetTextExtent(ext_title);
            dc.DrawText(ext_title, geometry.ext_title.x + (geometry.ext_title.width - title_size.x) / 2,
                        geometry.ext_title.y + (geometry.ext_title.height - title_size.y) / 2);

            if (cell.ext_empty) {
                dc.SetPen(wxPen(ext_hover ? AMS_CONTROL_BRAND_COLOUR : AMS_CONTROL_GRAY500, ext_hover ? 2 : 1));
                dc.SetBrush(wxBrush(card_bg()));
            } else {
                dc.SetPen(wxPen(ext_hover ? AMS_CONTROL_BRAND_COLOUR : AMS_CONTROL_DISABLE_COLOUR, ext_hover ? 2 : 1));
                dc.SetBrush(wxBrush(cell.ext_colour));
            }
            dc.DrawRoundedRectangle(geometry.swatch, FromDIP(4));
            if (cell.ext_empty) {
                dc.SetPen(wxPen(AMS_CONTROL_DISABLE_COLOUR, 1, wxPENSTYLE_SOLID));
                dc.DrawLine(geometry.swatch.x + FromDIP(4), geometry.swatch.GetBottom() - FromDIP(4),
                            geometry.swatch.GetRight() - FromDIP(4), geometry.swatch.y + FromDIP(4));
            }

            wxColour mat_fg = text_colour();
            if (!cell.ext_empty)
                mat_fg = cell.ext_colour.GetLuminance() < 0.6 ? *wxWHITE : AMS_CONTROL_GRAY800;
            dc.SetTextForeground(mat_fg);
            dc.SetFont(Label::Body_12);
            const wxString material = cell.ext_empty ? _L("Empty")
                                                     : (cell.ext_material.empty() ? wxString("?") : cell.ext_material);
            const wxString shown_material = short_text(dc, material, geometry.swatch.width - FromDIP(6));
            const wxSize mat_size = dc.GetTextExtent(shown_material);
            dc.DrawText(shown_material, geometry.swatch.x + (geometry.swatch.width - mat_size.x) / 2,
                        geometry.swatch.y + (geometry.swatch.height - mat_size.y) / 2 - FromDIP(7));

            const bool light_icon = cell.ext_empty ? wxGetApp().dark_mode() : cell.ext_colour.GetLuminance() < 0.6;
            const ScalableBitmap& pencil = light_icon ? m_editable_light_icon : m_editable_icon;
            if (pencil.bmp().IsOk()) {
                const wxSize pencil_size = pencil.GetBmpSize();
                dc.DrawBitmap(pencil.bmp(), geometry.swatch.x + (geometry.swatch.width - pencil_size.x) / 2,
                              geometry.swatch.GetBottom() - FromDIP(8) - pencil_size.y, true);
            }
        }

        if (cell.current) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(AMS_CONTROL_BRAND_COLOUR));
            dc.DrawCircle(geometry.icon.x - FromDIP(4), geometry.icon.y + FromDIP(3), FromDIP(2));
        }
    }
}

AMSFocusWires::AMSFocusWires(wxWindow* parent)
    : wxWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    , m_active_colour(AMS_CONTROL_BRAND_COLOUR)
{
    SetName("Filament wires");
    SetBackgroundColour(panel_bg());
    SetMinSize(wxSize(-1, FromDIP(8)));
    Bind(wxEVT_PAINT, &AMSFocusWires::on_paint, this);
    Bind(wxEVT_SIZE, &AMSFocusWires::on_size, this);
}

void AMSFocusWires::SetWires(std::vector<FocusWire> wires, const wxColour& active_colour)
{
    m_wires = std::move(wires);
    m_active_colour = active_colour;
    Refresh();
}

void AMSFocusWires::on_size(wxSizeEvent& event)
{
    Refresh();
    event.Skip();
}

void AMSFocusWires::on_paint(wxPaintEvent& event)
{
    wxAutoBufferedPaintDC dc(this);
    dc.SetBackground(wxBrush(panel_bg()));
    dc.Clear();
    const wxSize size = GetClientSize();
    if (m_wires.empty())
        return;
    const int height = std::max(1, size.y);

    struct Track
    {
        int              from_x{0};
        int              left{0};
        int              right{0};
        std::vector<int> targets;
        int              rank{0};
    };
    std::vector<Track> tracks;
    for (const FocusWire& wire : m_wires) {
        auto it = std::find_if(tracks.begin(), tracks.end(),
                               [&wire](const Track& track) { return track.from_x == wire.from_x; });
        if (it == tracks.end()) {
            tracks.push_back({ wire.from_x, std::min(wire.from_x, wire.x), std::max(wire.from_x, wire.x), { wire.x }, 0 });
            continue;
        }
        it->left = std::min(it->left, wire.x);
        it->right = std::max(it->right, wire.x);
        if (std::find(it->targets.begin(), it->targets.end(), wire.x) == it->targets.end())
            it->targets.push_back(wire.x);
    }

    const int track_count = static_cast<int>(tracks.size());
    if (track_count > 1) {
        const auto add_edge = [](std::vector<std::vector<int>>& edges, std::vector<int>& indegree, int from, int to) {
            if (from == to || std::find(edges[static_cast<size_t>(from)].begin(), edges[static_cast<size_t>(from)].end(), to) !=
                                  edges[static_cast<size_t>(from)].end())
                return;
            edges[static_cast<size_t>(from)].push_back(to);
            ++indegree[static_cast<size_t>(to)];
        };
        std::vector<std::vector<int>> edges(static_cast<size_t>(track_count));
        std::vector<int> indegree(static_cast<size_t>(track_count), 0);
        for (int i = 0; i < track_count; ++i) {
            const Track& a = tracks[static_cast<size_t>(i)];
            for (int j = 0; j < track_count; ++j) {
                if (i == j)
                    continue;
                const Track& b = tracks[static_cast<size_t>(j)];
                if (b.from_x > a.left && b.from_x < a.right)
                    add_edge(edges, indegree, j, i);
                for (int target : a.targets) {
                    if (target <= b.left || target >= b.right)
                        continue;
                    if (std::find(b.targets.begin(), b.targets.end(), target) != b.targets.end())
                        continue;
                    add_edge(edges, indegree, j, i);
                }
            }
        }
        std::vector<bool> done(static_cast<size_t>(track_count), false);
        int next_rank = 0;
        for (int placed = 0; placed < track_count; ++placed) {
            int pick = -1;
            for (int allow_blocked = 0; allow_blocked < 2 && pick < 0; ++allow_blocked) {
                for (int i = 0; i < track_count; ++i) {
                    if (done[static_cast<size_t>(i)] || (allow_blocked == 0 && indegree[static_cast<size_t>(i)] != 0))
                        continue;
                    if (pick < 0 || tracks[static_cast<size_t>(i)].from_x < tracks[static_cast<size_t>(pick)].from_x)
                        pick = i;
                }
            }
            if (pick < 0)
                break;
            done[static_cast<size_t>(pick)] = true;
            tracks[static_cast<size_t>(pick)].rank = next_rank++;
            for (int to : edges[static_cast<size_t>(pick)])
                if (indegree[static_cast<size_t>(to)] > 0)
                    --indegree[static_cast<size_t>(to)];
        }
    }

    const int pad = std::min(FromDIP(4), height / 2);
    const int usable = std::max(1, height - pad * 2);
    const auto track_y = [&](int from_x) {
        int rank = 0;
        for (const Track& track : tracks)
            if (track.from_x == from_x) {
                rank = track.rank;
                break;
            }
        return pad + usable * (2 * rank + 1) / (2 * std::max(1, track_count));
    };

    for (int pass = 0; pass < 2; ++pass) {
        for (const FocusWire& wire : m_wires) {
            if (static_cast<int>(wire.active) != pass)
                continue;
            dc.SetPen(focus_wire_pen(*this, wire.active, wire.style, m_active_colour));
            if (wire.from_x == wire.x) {
                dc.DrawLine(wire.from_x, 0, wire.x, height);
            } else {
                const int y = track_y(wire.from_x);
                dc.DrawLine(wire.from_x, 0, wire.from_x, y);
                dc.DrawLine(wire.from_x, y, wire.x, y);
                dc.DrawLine(wire.x, y, wire.x, height);
            }
        }
    }
}

}} // namespace Slic3r::GUI
