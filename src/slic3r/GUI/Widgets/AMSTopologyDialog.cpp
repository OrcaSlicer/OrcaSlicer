#include "AMSTopologyDialog.hpp"
#include "Label.hpp"
#include "../I18N.hpp"
#include "../format.hpp"
#include "../GUI_App.hpp"
#include "../GUI_Utils.hpp"
#include "../DeviceManager.hpp"
#include "../wxExtensions.hpp"
#include "StateColor.hpp"

#include <wx/brush.h>
#include <wx/button.h>
#include <wx/colour.h>
#include <wx/control.h>
#include <wx/cursor.h>
#include <wx/dc.h>
#include <wx/dcbuffer.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/pen.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/window.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

struct UnitGeom
{
    wxRect card;
    std::vector<wxRect> lanes;
};

struct ToolGeom
{
    wxRect              tile;
    std::vector<wxRect> holders;
    std::vector<int>    holder_external; // indices into AMSTopologyModel::externals
};

struct Geom
{
    int W{0};
    int H{0};
    int units_x{0};
    int units_heading_y{0};
    int tools_x{0};
    int wire_y_top{0};
    int wire_y_bottom{0};
    std::vector<UnitGeom> units;
    std::vector<ToolGeom> tools;
    std::vector<wxRect>   loose_holders;
    std::vector<int>      loose_external;
};

struct WireTarget
{
    int  tool_id{-1};
    int  tool_index{-1};
    int  x{0};
    int  y{0};
    bool active{false};
    bool dashed{false};
};

struct WireSource
{
    int                    x{0};
    int                    y{0};
    int                    left{0};
    int                    right{0};
    int                    rank{0};
    std::vector<WireTarget> targets;
};

struct Palette
{
    wxColour canvas_bg;
    wxColour card_bg;
    wxColour tile_bg;
    wxColour text;
    wxColour muted;
    wxColour border;
    wxColour wire;
    wxColour accent;
};

Palette make_palette(bool dark)
{
    Palette p;
    p.canvas_bg = StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR);
    p.card_bg   = StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR);
    p.tile_bg   = StateColor::darkModeColorFor(*wxWHITE);
    p.text      = dark ? wxColour(240, 240, 245) : AMS_CONTROL_GRAY800;
    p.muted     = dark ? wxColour(190, 190, 205) : AMS_CONTROL_GRAY700;
    p.border    = dark ? wxColour(84, 84, 91) : AMS_CONTROL_DISABLE_COLOUR;
    p.wire      = dark ? wxColour(137, 141, 152) : wxColour(166, 171, 175);
    p.accent    = AMS_CONTROL_BRAND_COLOUR;
    return p;
}

wxString short_text(wxDC& dc, const wxString& text, int width)
{
    return wxControl::Ellipsize(text, dc, wxELLIPSIZE_END, std::max(0, width));
}

wxString tool_name_for(const AMSTopologyModel& model, int tool)
{
    if (const AMSTopologyTool* t = model.tool(tool))
        return t->label;
    return MachineObject::tool_display_name(tool);
}

wxString tools_summary(const AMSTopologyModel& model, const std::vector<int>& tools)
{
    wxString out;
    for (std::size_t i = 0; i < tools.size(); ++i) {
        if (i) out += ", ";
        out += tool_name_for(model, tools[i]);
    }
    return out.empty() ? _L("no reported tool") : out;
}

wxString lane_state_summary(const AMSTopologyUnit& unit, const AMSTopologyLane& lane)
{
    if (!unit.present)
        return _L("not connected");
    if (!lane.configured)
        return _L("not configured");
    if (lane.can.is_empty || lane.can.material_state == AMSCanType::AMS_CAN_TYPE_EMPTY)
        return _L("Empty");
    if (lane.can.material_name.empty())
        return _L("unknown");
    return lane.can.material_name;
}

wxColour can_colour(const Caninfo& can)
{
    wxColour colour = can.material_colour;
    if (colour.Alpha() == 0)
        colour = wxColour(230, 230, 230);
    return colour;
}

wxColour contrast_colour(const wxColour& colour)
{
    return colour.GetLuminance() < 0.55 ? *wxWHITE : wxColour(50, 58, 61);
}

std::size_t lane_group_end(const AMSTopologyUnit& unit, std::size_t start)
{
    std::size_t end = start + 1;
    while (end < unit.lanes.size() && unit.lanes[end].tools == unit.lanes[start].tools)
        ++end;
    return end;
}

} // namespace

class AMSTopologyCanvas : public wxScrolledWindow
{
public:
    using SelectFn = std::function<void(const std::string&, const std::string&, int, const wxString&)>;
    using ZoomFn   = std::function<void(double)>;

    AMSTopologyCanvas(wxWindow* parent, AMSTopologyModel model, SelectFn on_select)
        : wxScrolledWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxHSCROLL | wxVSCROLL)
        , m_model(std::move(model))
        , m_on_select(std::move(on_select))
    {
        SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR));
        m_toolhead_icon = ScalableBitmap(this, "single_nozzle_n", 48);
        SetScrollRate(1, 1);
        SetMinSize(wxSize(FromDIP(700), FromDIP(440)));
        SetName("TopologyOverview");
        Bind(wxEVT_PAINT, &AMSTopologyCanvas::on_paint, this);
        Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) { begin_pan(e.GetPosition(), true); });
        Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) { end_pan(e.GetPosition()); });
        Bind(wxEVT_MIDDLE_DOWN, [this](wxMouseEvent& e) { begin_pan(e.GetPosition(), false); });
        Bind(wxEVT_MIDDLE_UP, [this](wxMouseEvent& e) { end_pan(e.GetPosition()); });
        Bind(wxEVT_RIGHT_DOWN, [this](wxMouseEvent& e) { begin_pan(e.GetPosition(), false); });
        Bind(wxEVT_RIGHT_UP, [this](wxMouseEvent& e) { end_pan(e.GetPosition()); });
        Bind(wxEVT_MOTION, [this](wxMouseEvent& e) { update_pan(e.GetPosition()); });
        Bind(wxEVT_MOUSEWHEEL, &AMSTopologyCanvas::on_wheel, this);
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& e) {
            if (!m_pan_active)
                e.Skip();
        });
        Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent& e) {
            if (!m_pan_active)
                e.Skip();
        });
        Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
            m_pan_active = false;
            m_pan_moved = false;
            SetCursor(wxNullCursor);
        });
        Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
            update_virtual_size(compute_geometry());
            e.Skip();
            Refresh();
        });
    }

    double Zoom() const { return m_zoom; }
    void   SetZoomChanged(ZoomFn on_zoom) { m_on_zoom = std::move(on_zoom); }

    void ZoomBy(double factor)
    {
        zoom_at(m_zoom * factor, wxPoint(GetClientSize().x / 2, GetClientSize().y / 2));
    }

    void ZoomAtDelta(const wxPoint& client_pt, int rotation, int delta)
    {
        if (delta == 0 || rotation == 0)
            return;
        const double factor = std::pow(1.15, static_cast<double>(rotation) / delta);
        zoom_at(m_zoom * factor, client_pt);
    }

    void WheelAt(const wxPoint& client_pt, int rotation, int delta, bool horizontal)
    {
        if (delta == 0 || rotation == 0)
            return;
        if (horizontal) {
            int vx = 0, vy = 0;
            CalcUnscrolledPosition(0, 0, &vx, &vy);
            const int step = static_cast<int>(std::lround(static_cast<double>(FromDIP(56)) * rotation / delta));
            scroll_to_pixels(vx - step, vy);
            return;
        }
        ZoomAtDelta(client_pt, rotation, delta);
    }

    void ResetView()
    {
        m_zoom = 1.0;
        update_virtual_size(compute_geometry());
        Scroll(0, 0);
        Refresh();
        if (m_on_zoom)
            m_on_zoom(m_zoom);
    }

protected:
    void update_virtual_size(const Geom& g)
    {
        const int vw = std::max(GetClientSize().x, static_cast<int>(std::ceil(g.W * m_zoom)));
        const int vh = std::max(GetClientSize().y, static_cast<int>(std::ceil(g.H * m_zoom)));
        SetVirtualSize(vw, vh);
    }

    void draw_section_heading(wxDC& dc, const wxString& text, int x, int y, const Palette& pal) const
    {
        dc.SetFont(Label::Head_11);
        const wxSize ts = dc.GetTextExtent(text);
        const int bar_w = FromDIP(3);
        const int gap = FromDIP(6);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(pal.canvas_bg));
        dc.DrawRoundedRectangle(x - FromDIP(5), y - FromDIP(2), bar_w + gap + ts.x + FromDIP(10), ts.y + FromDIP(4), FromDIP(4));
        dc.SetBrush(wxBrush(pal.accent));
        dc.DrawRoundedRectangle(x, y + FromDIP(2), bar_w, std::max(FromDIP(4), ts.y - FromDIP(4)), FromDIP(2));
        dc.SetTextForeground(pal.muted);
        dc.DrawText(text, x + bar_w + gap, y);
    }

    int pill_width(wxDC& dc, const wxString& text) const
    {
        dc.SetFont(Label::Body_10);
        return dc.GetTextExtent(text).x + FromDIP(12);
    }

    void draw_pill(wxDC& dc, const wxString& text, int right_x, int y, const wxColour& colour, const Palette& pal) const
    {
        const int w = pill_width(dc, text);
        const wxSize ts = dc.GetTextExtent(text);
        const int h = std::max(FromDIP(18), ts.y + FromDIP(4));
        const wxRect r(right_x - w, y, w, h);
        dc.SetPen(wxPen(colour == pal.accent ? pal.accent : pal.border, 1, wxPENSTYLE_SOLID));
        dc.SetBrush(wxBrush(pal.card_bg));
        dc.DrawRoundedRectangle(r, h / 2);
        dc.SetTextForeground(colour);
        dc.DrawText(text, r.x + FromDIP(6), r.y + (h - ts.y) / 2);
    }

    void draw_material_name(wxDC& dc, const wxString& text, const wxRect& r, const wxColour& fg) const
    {
        dc.SetFont(Label::Body_10);
        dc.SetTextForeground(fg);
        const int width = std::max(FromDIP(4), r.width - FromDIP(8));
        wxString first, second;
        int split = wxNOT_FOUND;
        const int sp = text.Find(' ');
        const int ds = text.Find('-');
        if (sp != wxNOT_FOUND && ds != wxNOT_FOUND)
            split = std::min(sp, ds);
        else if (sp != wxNOT_FOUND)
            split = sp;
        else if (ds != wxNOT_FOUND)
            split = ds;
        if (split > 0 && split + 1 < static_cast<int>(text.length())) {
            const wxString a = text.Left(split);
            const wxString b = text.Mid(split + 1);
            if (dc.GetTextExtent(a).x <= width && dc.GetTextExtent(b).x <= width) {
                first = a;
                second = b;
            }
        }
        if (!first.empty()) {
            const wxSize ts1 = dc.GetTextExtent(first);
            const wxSize ts2 = dc.GetTextExtent(second);
            const int line_gap = FromDIP(1);
            const int top = r.y + (r.height - (ts1.y + ts2.y + line_gap)) / 2;
            dc.DrawText(first, r.x + (r.width - ts1.x) / 2, top);
            dc.DrawText(second, r.x + (r.width - ts2.x) / 2, top + ts1.y + line_gap);
            return;
        }
        const wxString shown = short_text(dc, text, width);
        const wxSize ts = dc.GetTextExtent(shown);
        dc.DrawText(shown, r.x + (r.width - ts.x) / 2, r.y + (r.height - ts.y) / 2);
    }

    void draw_material_tile(wxDC& dc, const wxRect& r, const Caninfo& can, bool present, bool configured, bool selected,
                            const Palette& pal) const
    {
        const int radius = FromDIP(6);
        const bool empty = !present || !configured || can.is_empty ||
                           can.material_state == AMSCanType::AMS_CAN_TYPE_EMPTY ||
                           can.material_state == AMSCanType::AMS_CAN_TYPE_NONE;
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(pal.tile_bg));
        dc.DrawRoundedRectangle(r, radius);
        if (!empty) {
            const wxColour colour = can_colour(can);
            dc.SetPen(wxPen(colour, 1));
            dc.SetBrush(wxBrush(colour));
            dc.DrawRoundedRectangle(r, radius);
            const wxString material = can.material_name.empty() ? wxString("?") : can.material_name;
            draw_material_name(dc, material, r, contrast_colour(colour));
        } else {
            const int inset = std::max(FromDIP(6), std::min(r.width, r.height) / 4);
            dc.SetPen(wxPen(pal.muted, 1, wxPENSTYLE_SOLID));
            dc.DrawLine(r.x + inset, r.GetBottom() - inset + 1, r.GetRight() - inset + 1, r.y + inset);
        }
        if (selected || (present && configured)) {
            dc.SetPen(wxPen(selected ? pal.accent : pal.border, selected ? FromDIP(2) : 1, wxPENSTYLE_SOLID));
        } else {
            dc.SetPen(wxPen(pal.border, 1, wxPENSTYLE_SHORT_DASH));
        }
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRoundedRectangle(r, radius);
    }

    int tool_index(int tool_id) const
    {
        for (std::size_t i = 0; i < m_model.tools.size(); ++i)
            if (m_model.tools[i].id == tool_id)
                return static_cast<int>(i);
        return -1;
    }

    int wire_source_count() const
    {
        if (m_model.tools.empty())
            return 0;
        int count = 0;
        for (const AMSTopologyUnit& unit : m_model.units) {
            for (std::size_t i = 0; i < unit.lanes.size(); i = lane_group_end(unit, i)) {
                const std::vector<int>& tools = unit.lanes[i].tools;
                if (std::any_of(tools.begin(), tools.end(), [this](int tool_id) { return tool_index(tool_id) >= 0; }))
                    ++count;
            }
        }
        return count;
    }

    std::vector<int> external_indices_for_tool(int tool_id) const
    {
        std::vector<int> out;
        for (int i = 0; i < static_cast<int>(m_model.externals.size()); ++i)
            if (m_model.externals[static_cast<std::size_t>(i)].tool == tool_id)
                out.push_back(i);
        return out;
    }

    std::vector<int> loose_external_indices() const
    {
        std::vector<int> out;
        for (int i = 0; i < static_cast<int>(m_model.externals.size()); ++i) {
            const AMSTopologyExternal& ext = m_model.externals[static_cast<std::size_t>(i)];
            if (ext.tool < 0 || m_model.tool(ext.tool) == nullptr)
                out.push_back(i);
        }
        return out;
    }

    Geom compute_geometry() const
    {
        Geom g;
        const int pad = FromDIP(18);
        const int headingH = FromDIP(22);
        const int headingGap = FromDIP(8);
        const int laneW = FromDIP(52);
        const int laneH = FromDIP(80);
        const int laneGap = FromDIP(4);
        const int unitPad = FromDIP(12);
        const int headerH = FromDIP(24);
        const int headerGap = FromDIP(8);
        const int slotH = FromDIP(16);
        const int footerGap = FromDIP(4);
        const int footerH = FromDIP(16);
        const int cardH = unitPad * 2 + headerH + headerGap + laneH + FromDIP(4) + slotH + footerGap + footerH;
        const int unitGap = FromDIP(16);
        const int toolW = FromDIP(136);
        const int toolH = FromDIP(82);
        const int holderW = FromDIP(46);
        const int holderH = FromDIP(56);
        const int holderGap = FromDIP(4);
        const int arrowW = FromDIP(20);
        const int toolGap = FromDIP(10);
        const int wireGap = FromDIP(std::clamp(44 + wire_source_count() * 14, 64, 220));
        const std::vector<int> loose = loose_external_indices();

        auto unit_width = [&](const AMSTopologyUnit& u) {
            const int lanes = std::max(1, static_cast<int>(u.lanes.size()));
            return std::max(FromDIP(264), lanes * laneW + std::max(0, lanes - 1) * laneGap + unitPad * 2);
        };
        int unitsW = 0;
        for (const auto& u : m_model.units)
            unitsW += unit_width(u);
        if (!m_model.units.empty())
            unitsW += (static_cast<int>(m_model.units.size()) - 1) * unitGap;

        auto holder_row_width = [&](int count) {
            return count > 0 ? count * holderW + (count - 1) * holderGap : 0;
        };
        auto tool_width = [&](const AMSTopologyTool& t) {
            const int holders = static_cast<int>(external_indices_for_tool(t.id).size());
            return holder_row_width(holders) + (holders > 0 ? arrowW : 0) + toolW;
        };
        int toolsW = 0;
        for (const auto& t : m_model.tools)
            toolsW += tool_width(t);
        if (!m_model.tools.empty())
            toolsW += (static_cast<int>(m_model.tools.size()) - 1) * toolGap;
        const int looseW = holder_row_width(static_cast<int>(loose.size()));

        const int baseClientW = std::max(1, static_cast<int>(std::floor(GetClientSize().x / m_zoom)));
        const int baseClientH = std::max(1, static_cast<int>(std::floor(GetClientSize().y / m_zoom)));
        const int minBaseW = static_cast<int>(std::ceil(FromDIP(640) / m_zoom));
        const int clientW = std::max(baseClientW, minBaseW);
        g.W = std::max(clientW, std::max({unitsW, toolsW, looseW}) + pad * 2);

        const bool has_units = !m_model.units.empty();
        const bool has_tools = !m_model.tools.empty();
        const bool has_loose = !loose.empty();
        int blockH = 0;
        if (has_units)
            blockH += headingH + headingGap + cardH;
        if (has_tools) {
            if (has_units)
                blockH += wireGap;
            blockH += toolH;
        }
        if (has_loose)
            blockH += FromDIP(14) + holderH + FromDIP(4);
        int y = std::max(pad, (baseClientH - blockH) / 2);

        if (has_units) {
            g.units_heading_y = y;
            y += headingH + headingGap;
            g.units_x = std::max(pad, (g.W - unitsW) / 2);
            int x = g.units_x;
            for (const auto& u : m_model.units) {
                const int w = unit_width(u);
                UnitGeom ug;
                ug.card = wxRect(x, y, w, cardH);
                const int lanes = static_cast<int>(u.lanes.size());
                const int stripW = lanes * laneW + std::max(0, lanes - 1) * laneGap;
                const int stripX = x + (w - stripW) / 2;
                const int laneY = y + unitPad + headerH + headerGap;
                ug.lanes.reserve(u.lanes.size());
                for (int i = 0; i < lanes; ++i)
                    ug.lanes.emplace_back(stripX + i * (laneW + laneGap), laneY, laneW, laneH);
                g.units.push_back(std::move(ug));
                x += w + unitGap;
            }
            y += cardH;
            g.wire_y_top = y;
        }

        if (has_tools) {
            if (has_units) {
                y += wireGap;
                g.wire_y_bottom = y;
            }
            g.tools_x = std::max(pad, (g.W - toolsW) / 2);
            int tx = g.tools_x;
            for (const auto& t : m_model.tools) {
                ToolGeom tg;
                const std::vector<int> holder_ids = external_indices_for_tool(t.id);
                int hx = tx;
                for (const int ext_idx : holder_ids) {
                    tg.holders.emplace_back(hx, y + FromDIP(8), holderW, holderH);
                    tg.holder_external.push_back(ext_idx);
                    hx += holderW + holderGap;
                }
                tg.tile = wxRect(tx + holder_row_width(static_cast<int>(holder_ids.size())) +
                                     (holder_ids.empty() ? 0 : arrowW), y, toolW, toolH);
                g.tools.push_back(tg);
                tx += tool_width(t) + toolGap;
            }
            y += toolH;
        }
        if (has_loose) {
            y += FromDIP(14);
            int lx = std::max(pad, (g.W - looseW) / 2);
            for (const int ext_idx : loose) {
                g.loose_holders.emplace_back(lx, y, holderW, holderH);
                g.loose_external.push_back(ext_idx);
                lx += holderW + holderGap;
            }
            y += holderH + FromDIP(4);
        }
        g.H = std::max(baseClientH, y + pad);
        return g;
    }

    void draw_wires(wxDC& dc, const Geom& g, const Palette& pal) const
    {
        std::vector<WireSource> sources;
        std::vector<std::vector<std::pair<int, int>>> tool_targets(g.tools.size());

        // Group contiguous lanes that share their reach so a lane_feeds box wires each group to its
        // own tool, while a switch box wires its whole strip to every tool it can reach.
        for (std::size_t ui = 0; ui < m_model.units.size() && ui < g.units.size(); ++ui) {
            const auto& unit = m_model.units[ui];
            const auto& ug = g.units[ui];
            if (unit.lanes.empty())
                continue;
            std::size_t i = 0;
            while (i < unit.lanes.size()) {
                const std::size_t j = lane_group_end(unit, i);

                int sum_x = 0;
                int count_x = 0;
                for (std::size_t k = i; k < j; ++k) {
                    if (k < ug.lanes.size()) {
                        sum_x += ug.lanes[k].x + ug.lanes[k].width / 2;
                        ++count_x;
                    }
                }
                WireSource src;
                src.x = count_x > 0 ? sum_x / count_x : ug.card.x + ug.card.width / 2;
                src.y = ug.card.y + ug.card.height;
                const bool selected_group = m_sel_unit == static_cast<int>(ui) &&
                                            m_sel_lane >= static_cast<int>(i) && m_sel_lane < static_cast<int>(j);
                for (const int tool_id : unit.lanes[i].tools) {
                    const int ti = tool_index(tool_id);
                    if (ti < 0 || ti >= static_cast<int>(g.tools.size()))
                        continue;
                    WireTarget target;
                    target.tool_id = tool_id;
                    target.tool_index = ti;
                    target.y = g.tools[static_cast<std::size_t>(ti)].tile.y;
                    target.active = selected_group && (m_sel_tool < 0 || m_sel_tool == tool_id);
                    target.dashed = !unit.present ||
                                    (unit.feeds.size() > 1 && unit.routed_tool && *unit.routed_tool != tool_id);
                    src.targets.push_back(target);
                }
                if (!src.targets.empty()) {
                    const int source_index = static_cast<int>(sources.size());
                    for (std::size_t t = 0; t < src.targets.size(); ++t)
                        tool_targets[static_cast<std::size_t>(src.targets[t].tool_index)].push_back(
                            { source_index, static_cast<int>(t) });
                    sources.push_back(std::move(src));
                }
                i = j;
            }
        }

        if (!sources.empty()) {
            // Give wires meeting the same tool separate entry points across its top edge, avoiding
            // source x positions so no vertical run is shared with another source's stem.
            std::set<int> used_target_x;
            const auto target_x_free = [&](int x, int source_index) {
                if (used_target_x.count(x) != 0)
                    return false;
                for (int idx = 0; idx < static_cast<int>(sources.size()); ++idx)
                    if (idx != source_index && sources[static_cast<std::size_t>(idx)].x == x)
                        return false;
                return true;
            };
            for (std::size_t ti = 0; ti < tool_targets.size(); ++ti) {
                auto& list = tool_targets[ti];
                if (list.empty())
                    continue;
                std::sort(list.begin(), list.end(), [&sources](const auto& a, const auto& b) {
                    return sources[static_cast<std::size_t>(a.first)].x < sources[static_cast<std::size_t>(b.first)].x;
                });
                const wxRect& tile = g.tools[ti].tile;
                const int n = static_cast<int>(list.size());
                const int span = std::max(FromDIP(8), tile.width - FromDIP(32));
                const int spacing = n > 1 ? std::max(FromDIP(1), std::min(FromDIP(14), span / (n - 1))) : FromDIP(14);
                const int min_x = tile.x + FromDIP(10);
                const int max_x = tile.GetRight() - FromDIP(10);
                for (int k = 0; k < n; ++k) {
                    const int offset = static_cast<int>(std::lround((k - (n - 1) * 0.5) * spacing));
                    const int source_index = list[static_cast<std::size_t>(k)].first;
                    WireSource& src = sources[static_cast<std::size_t>(source_index)];
                    WireTarget& target = src.targets[static_cast<std::size_t>(list[static_cast<std::size_t>(k)].second)];
                    int x = std::clamp(tile.x + tile.width / 2 + offset, min_x, max_x);
                    if (!target_x_free(x, source_index)) {
                        const int step = std::max(1, FromDIP(3));
                        for (int d = step; d <= FromDIP(18); d += step) {
                            if (x + d <= max_x && target_x_free(x + d, source_index)) {
                                x += d;
                                break;
                            }
                            if (x - d >= min_x && target_x_free(x - d, source_index)) {
                                x -= d;
                                break;
                            }
                        }
                    }
                    target.x = x;
                    used_target_x.insert(x);
                }
            }

            for (WireSource& src : sources) {
                src.left = src.x;
                src.right = src.x;
                for (const WireTarget& target : src.targets) {
                    src.left = std::min(src.left, target.x);
                    src.right = std::max(src.right, target.x);
                }
            }

            // Order the horizontal tracks so routes that can be separated do not cross.
            const int n = static_cast<int>(sources.size());
            if (n > 1) {
                const auto add_edge = [](std::vector<std::vector<int>>& edges, std::vector<int>& indegree, int from, int to) {
                    if (from == to ||
                        std::find(edges[static_cast<std::size_t>(from)].begin(), edges[static_cast<std::size_t>(from)].end(), to) !=
                            edges[static_cast<std::size_t>(from)].end())
                        return;
                    edges[static_cast<std::size_t>(from)].push_back(to);
                    ++indegree[static_cast<std::size_t>(to)];
                };
                std::vector<std::vector<int>> edges(static_cast<std::size_t>(n));
                std::vector<int> indegree(static_cast<std::size_t>(n), 0);
                for (int a_idx = 0; a_idx < n; ++a_idx) {
                    const WireSource& a = sources[static_cast<std::size_t>(a_idx)];
                    for (int b_idx = 0; b_idx < n; ++b_idx) {
                        if (a_idx == b_idx)
                            continue;
                        const WireSource& b = sources[static_cast<std::size_t>(b_idx)];
                        if (b.x > a.left && b.x < a.right)
                            add_edge(edges, indegree, b_idx, a_idx);
                        for (const WireTarget& target : a.targets) {
                            if (target.x <= b.left || target.x >= b.right)
                                continue;
                            const bool shared_target = std::any_of(b.targets.begin(), b.targets.end(),
                                                                   [&target](const WireTarget& bt) { return bt.tool_id == target.tool_id; });
                            if (!shared_target)
                                add_edge(edges, indegree, b_idx, a_idx);
                        }
                    }
                }
                std::vector<bool> done(static_cast<std::size_t>(n), false);
                int next_rank = 0;
                for (int placed = 0; placed < n; ++placed) {
                    int pick = -1;
                    for (int allow_blocked = 0; allow_blocked < 2 && pick < 0; ++allow_blocked) {
                        for (int idx = 0; idx < n; ++idx) {
                            if (done[static_cast<std::size_t>(idx)] ||
                                (allow_blocked == 0 && indegree[static_cast<std::size_t>(idx)] != 0))
                                continue;
                            if (pick < 0 || sources[static_cast<std::size_t>(idx)].x < sources[static_cast<std::size_t>(pick)].x)
                                pick = idx;
                        }
                    }
                    if (pick < 0)
                        break;
                    done[static_cast<std::size_t>(pick)] = true;
                    sources[static_cast<std::size_t>(pick)].rank = next_rank++;
                    for (int to : edges[static_cast<std::size_t>(pick)])
                        if (indegree[static_cast<std::size_t>(to)] > 0)
                            --indegree[static_cast<std::size_t>(to)];
                }
            }

            const int gap_top = g.wire_y_top;
            const int gap_bottom = g.wire_y_bottom > g.wire_y_top ? g.wire_y_bottom : g.tools.front().tile.y;
            const int gap_h = std::max(1, gap_bottom - gap_top);
            const int margin = std::min(FromDIP(10), gap_h / 4);
            const int usable = std::max(1, gap_h - margin * 2);
            const auto track_y = [&](int rank) {
                return gap_top + margin + usable * (2 * rank + 1) / (2 * std::max(1, n));
            };

            // Inactive routes under active ones, so the selected lane stays readable.
            for (int pass = 0; pass < 2; ++pass) {
                for (const WireSource& src : sources) {
                    const int y_track = track_y(src.rank);
                    for (const WireTarget& target : src.targets) {
                        if (static_cast<int>(target.active) != pass)
                            continue;
                        const wxColour colour = target.active ? pal.accent : pal.wire;
                        dc.SetPen(wxPen(colour, target.active ? FromDIP(2) : FromDIP(1),
                                        target.dashed ? wxPENSTYLE_SHORT_DASH : wxPENSTYLE_SOLID));
                        if (std::abs(target.x - src.x) <= 1) {
                            dc.DrawLine(src.x, src.y, target.x, target.y);
                        } else {
                            dc.DrawLine(src.x, src.y, src.x, y_track);
                            dc.DrawLine(src.x, y_track, target.x, y_track);
                            dc.DrawLine(target.x, y_track, target.x, target.y);
                        }
                        dc.SetPen(*wxTRANSPARENT_PEN);
                        dc.SetBrush(wxBrush(colour));
                        dc.DrawCircle(src.x, src.y, target.active ? FromDIP(3) : FromDIP(2));
                        dc.DrawCircle(target.x, target.y, target.active ? FromDIP(3) : FromDIP(2));
                    }
                }
            }
        }

        // External spool holders feed their tool sideways (never "after" the tool in the flow).
        for (std::size_t ti = 0; ti < m_model.tools.size() && ti < g.tools.size(); ++ti) {
            const auto& tool = m_model.tools[ti];
            const auto& tg = g.tools[ti];
            for (std::size_t hi = 0; hi < tg.holders.size() && hi < tg.holder_external.size(); ++hi) {
                const int ext_idx = tg.holder_external[hi];
                if (ext_idx < 0 || ext_idx >= static_cast<int>(m_model.externals.size()))
                    continue;
                const AMSTopologyExternal& ext = m_model.externals[static_cast<std::size_t>(ext_idx)];
                const wxRect& holder = tg.holders[hi];
                const int x1 = holder.GetRight() + 1;
                const int y1 = holder.y + holder.height / 2;
                const int x2 = tg.tile.x - FromDIP(2);
                const int arrow_len = FromDIP(5);
                const int arrow_base = x2 - arrow_len;
                const int y2 = tg.tile.y + tg.tile.height / 2;
                const bool active = tool.loaded_external && tool.loaded_ams_id == ext.ams_id;
                const wxColour colour = active ? pal.accent : pal.wire;
                const wxPenStyle style = active ? wxPENSTYLE_SOLID
                                                : (ext.present ? wxPENSTYLE_DOT : wxPENSTYLE_SHORT_DASH);
                dc.SetPen(wxPen(colour, active ? FromDIP(2) : FromDIP(1), style));
                // A tool fed by several holders shares its arrow-side entry; offset each line slightly.
                const int spread = static_cast<int>(hi) - static_cast<int>(tg.holders.size()) / 2;
                const int y2_here = y2 + spread * FromDIP(6);
                dc.DrawLine(x1, y1, arrow_base, y2_here);
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(colour));
                wxPoint pts[3] = { wxPoint(x2, y2_here), wxPoint(arrow_base, y2_here - FromDIP(3)),
                                   wxPoint(arrow_base, y2_here + FromDIP(3)) };
                dc.DrawPolygon(3, pts);
            }
        }
    }

    void on_paint(wxPaintEvent&)
    {
        wxAutoBufferedPaintDC dc(this);
        DoPrepareDC(dc);
        const bool dark = wxGetApp().dark_mode();
        const Geom g = compute_geometry();
        const Palette pal = make_palette(dark);

        dc.SetBackground(wxBrush(pal.canvas_bg));
        dc.Clear();
        dc.SetUserScale(m_zoom, m_zoom);

        if (m_model.units.empty() && m_model.tools.empty()) {
            dc.SetFont(Label::Body_12);
            dc.SetTextForeground(pal.muted);
            const wxString empty = _L("No filament units or tools reported");
            const wxSize ts = dc.GetTextExtent(empty);
            dc.DrawText(empty, std::max(FromDIP(12), (g.W - ts.x) / 2), std::max(FromDIP(12), (g.H - ts.y) / 2));
            return;
        }

        draw_wires(dc, g, pal);

        // Unit cards and lane tiles.
        for (std::size_t ui = 0; ui < m_model.units.size() && ui < g.units.size(); ++ui) {
            const auto& unit = m_model.units[ui];
            const auto& ug = g.units[ui];
            const int card_pad = FromDIP(12);
            const int header_h = FromDIP(24);
            const bool selected_unit = m_sel_unit == static_cast<int>(ui);

            dc.SetPen(wxPen(selected_unit ? pal.accent : pal.border, selected_unit ? FromDIP(2) : 1,
                            unit.present ? wxPENSTYLE_SOLID : wxPENSTYLE_SHORT_DASH));
            dc.SetBrush(wxBrush(pal.card_bg));
            dc.DrawRoundedRectangle(ug.card, FromDIP(8));

            wxString head = unit.label;
            if (!unit.name.empty()) {
                if (!head.empty())
                    head += " · ";
                head += unit.name;
            }
            const wxString state = !unit.present ? _L("not connected") : (!unit.has_topology ? _L("no topology") : wxString());
            const wxString dryer = unit.dryer ? _L_CONTEXT("dryer", "AMS unit feature") : wxString();
            int pills_w = 0;
            if (!dryer.empty())
                pills_w += pill_width(dc, dryer);
            if (!state.empty())
                pills_w += pill_width(dc, state);
            if (!dryer.empty() && !state.empty())
                pills_w += FromDIP(6);
            if (pills_w > 0)
                pills_w += FromDIP(8);
            const int head_avail = std::max(0, ug.card.width - card_pad * 2 - pills_w);
            dc.SetFont(Label::Head_12);
            dc.SetTextForeground(pal.text);
            head = short_text(dc, head, head_avail);
            const wxSize head_size = dc.GetTextExtent(head);
            const int header_top = ug.card.y + card_pad;
            dc.DrawText(head, ug.card.x + card_pad, header_top + (header_h - head_size.y) / 2);

            int pill_x = ug.card.GetRight() - card_pad;
            const int pill_y = header_top + (header_h - FromDIP(18)) / 2;
            if (!state.empty()) {
                const int w = pill_width(dc, state);
                draw_pill(dc, state, pill_x, pill_y, pal.muted, pal);
                pill_x -= w + FromDIP(6);
            }
            if (!dryer.empty())
                draw_pill(dc, dryer, pill_x, pill_y, pal.accent, pal);

            for (std::size_t li = 0; li < unit.lanes.size() && li < ug.lanes.size(); ++li) {
                const auto& lane = unit.lanes[li];
                const wxRect& r = ug.lanes[li];
                const bool selected = selected_unit && m_sel_lane == static_cast<int>(li);
                draw_material_tile(dc, r, lane.can, unit.present, lane.configured, selected, pal);

                dc.SetFont(Label::Body_10);
                dc.SetTextForeground(selected ? pal.accent : pal.muted);
                const wxString label = lane.label.empty() ? wxString::Format("%d", lane.slot_id + 1) : lane.label;
                const wxSize ls = dc.GetTextExtent(label);
                dc.DrawText(label, r.x + (r.width - ls.x) / 2, r.GetBottom() + FromDIP(4));
            }

            // Footer: the tools this unit/lane group feeds.
            // TRN %1% lists the toolheads a unit feeds, e.g. T1, T3.
            wxString foot = format_wxstr(_L("feeds %1%"), tools_summary(m_model, unit.feeds));
            if (unit.lanes.size() > 1) {
                const auto& first = unit.lanes.front().tools;
                std::set<int> all_tools;
                bool lanes_differ = false;
                for (const auto& lane : unit.lanes) {
                    lanes_differ = lanes_differ || lane.tools != first;
                    all_tools.insert(lane.tools.begin(), lane.tools.end());
                }
                // TRN %1% lists all toolheads the unit's lanes reach.
                if (lanes_differ)
                    foot = format_wxstr(_L("lanes reach %1%"), tools_summary(m_model, std::vector<int>(all_tools.begin(), all_tools.end())));
            }
            if (unit.routed_tool) {
                // TRN %1% is the unit status line, %2% the toolhead the unit is routed to.
                foot = format_wxstr(_L("%1%  routed to %2%"), foot, tool_name_for(m_model, *unit.routed_tool));
            }
            dc.SetFont(Label::Body_10);
            dc.SetTextForeground(pal.muted);
            const wxString shown_foot = short_text(dc, foot, ug.card.width - card_pad * 2);
            dc.DrawText(shown_foot, ug.card.x + card_pad, ug.card.GetBottom() - FromDIP(10) - FromDIP(16));
        }

        // Tool cards and external holders beside them.
        const auto draw_holder = [&](const wxRect& rect, int ext_idx) {
            if (ext_idx < 0 || ext_idx >= static_cast<int>(m_model.externals.size()))
                return;
            const AMSTopologyExternal& ext = m_model.externals[static_cast<std::size_t>(ext_idx)];
            const bool ext_selected = m_sel_kind == SelKind::External && m_sel_external == ext.ams_id;
            draw_material_tile(dc, rect, ext.can, ext.present, true, ext_selected, pal);
            dc.SetFont(Label::Body_10);
            dc.SetTextForeground(ext_selected ? pal.accent : pal.muted);
            wxString hl = short_text(dc, ext.label, rect.width + FromDIP(12));
            const wxSize hs = dc.GetTextExtent(hl);
            dc.DrawText(hl, rect.x + (rect.width - hs.x) / 2, rect.GetBottom() + FromDIP(4));
        };
        for (std::size_t ti = 0; ti < m_model.tools.size() && ti < g.tools.size(); ++ti) {
            const auto& tool = m_model.tools[ti];
            const auto& tg = g.tools[ti];
            const bool selected = m_sel_kind == SelKind::Tool && m_sel_tool == tool.id;
            const bool highlight = selected || tool.current;
            dc.SetPen(wxPen(highlight ? pal.accent : pal.border, highlight ? FromDIP(2) : 1, wxPENSTYLE_SOLID));
            dc.SetBrush(wxBrush(pal.card_bg));
            dc.DrawRoundedRectangle(tg.tile, FromDIP(8));

            const wxSize icon_size = m_toolhead_icon.GetBmpSize();
            const int icon_x = tg.tile.x + FromDIP(10);
            const int icon_y = tg.tile.y + (tg.tile.height - icon_size.y) / 2;
            if (m_toolhead_icon.bmp().IsOk())
                dc.DrawBitmap(m_toolhead_icon.bmp(), icon_x, icon_y, true);
            const int text_x = icon_x + (icon_size.x > 0 ? icon_size.x : FromDIP(48)) + FromDIP(8);
            const int text_w = std::max(0, tg.tile.GetRight() - FromDIP(10) - text_x);

            dc.SetFont(Label::Body_14);
            dc.SetTextForeground(pal.text);
            const wxSize label_size = dc.GetTextExtent(tool.label);
            const int label_y = tg.tile.y + FromDIP(13);
            dc.DrawText(short_text(dc, tool.label, text_w), text_x, label_y);
            if (tool.current) {
                dc.SetFont(Label::Body_10);
                dc.SetTextForeground(pal.accent);
                const wxString current = _L_CONTEXT("current", "Active tool state");
                const wxSize current_size = dc.GetTextExtent(current);
                dc.DrawText(current, tg.tile.GetRight() - FromDIP(10) - current_size.x,
                            label_y + std::max(0, (label_size.y - current_size.y) / 2));
            }

            wxString load = _L("no filament");
            bool loaded = false;
            if (tool.loaded) {
                loaded = true;
                if (tool.loaded_external)
                    load = _L("holder filament");
                else if (const AMSTopologyUnit* u = m_model.unit(tool.loaded_ams_id)) {
                    if (tool.loaded_slot >= 0 && tool.loaded_slot < static_cast<int>(u->lanes.size())) {
                        const AMSTopologyLane& lane = u->lanes[static_cast<std::size_t>(tool.loaded_slot)];
                        load = wxString::Format("%s  %s", lane.label, lane_state_summary(*u, lane));
                    }
                }
            }
            dc.SetFont(Label::Body_10);
            dc.SetTextForeground(loaded ? pal.text : pal.muted);
            dc.DrawText(short_text(dc, load, text_w), text_x, tg.tile.y + FromDIP(42));

            for (std::size_t hi = 0; hi < tg.holders.size() && hi < tg.holder_external.size(); ++hi)
                draw_holder(tg.holders[hi], tg.holder_external[hi]);
        }
        for (std::size_t hi = 0; hi < g.loose_holders.size() && hi < g.loose_external.size(); ++hi)
            draw_holder(g.loose_holders[hi], g.loose_external[hi]);

        if (!m_model.units.empty())
            draw_section_heading(dc, _L("Filament units"), g.units_x, g.units_heading_y, pal);
    }

    void handle_click(const wxPoint& client_pt)
    {
        int vx = 0, vy = 0;
        CalcUnscrolledPosition(client_pt.x, client_pt.y, &vx, &vy);
        const wxPoint pt(static_cast<int>(std::lround(vx / m_zoom)),
                         static_cast<int>(std::lround(vy / m_zoom)));
        const Geom g = compute_geometry();
        for (std::size_t ui = 0; ui < g.units.size() && ui < m_model.units.size(); ++ui) {
            const auto& ug = g.units[ui];
            const auto& unit = m_model.units[ui];
            for (std::size_t li = 0; li < ug.lanes.size() && li < unit.lanes.size(); ++li) {
                if (ug.lanes[li].Contains(pt)) {
                    select_lane(static_cast<int>(ui), static_cast<int>(li));
                    return;
                }
            }
        }
        for (std::size_t ti = 0; ti < g.tools.size() && ti < m_model.tools.size(); ++ti) {
            const auto& tg = g.tools[ti];
            const auto& tool = m_model.tools[ti];
            if (tg.tile.Contains(pt)) {
                select_tool(tool.id);
                return;
            }
            for (std::size_t hi = 0; hi < tg.holders.size() && hi < tg.holder_external.size(); ++hi) {
                if (tg.holders[hi].Contains(pt)) {
                    select_external(tg.holder_external[hi]);
                    return;
                }
            }
        }
        for (std::size_t hi = 0; hi < g.loose_holders.size() && hi < g.loose_external.size(); ++hi) {
            if (g.loose_holders[hi].Contains(pt)) {
                select_external(g.loose_external[hi]);
                return;
            }
        }
    }

    void scroll_to_pixels(int x, int y)
    {
        int x_unit = 1, y_unit = 1;
        GetScrollPixelsPerUnit(&x_unit, &y_unit);
        const int sx = x_unit > 0 ? x / x_unit : x;
        const int sy = y_unit > 0 ? y / y_unit : y;
        Scroll(std::max(0, sx), std::max(0, sy));
    }

    void begin_pan(const wxPoint& pos, bool select_on_end)
    {
        if (!HasFocus())
            SetFocus();
        m_pan_active = true;
        m_pan_moved = false;
        m_pan_select = select_on_end;
        m_pan_start = pos;
        int ox = 0, oy = 0;
        CalcUnscrolledPosition(0, 0, &ox, &oy);
        m_pan_scroll_x = ox;
        m_pan_scroll_y = oy;
        if (!HasCapture())
            CaptureMouse();
    }

    void update_pan(const wxPoint& pos)
    {
        if (!m_pan_active)
            return;
        const wxPoint delta = pos - m_pan_start;
        if (!m_pan_moved && std::abs(delta.x) + std::abs(delta.y) < FromDIP(4))
            return;
        if (!m_pan_moved) {
            m_pan_moved = true;
            SetCursor(wxCursor(wxCURSOR_SIZING));
        }
        scroll_to_pixels(m_pan_scroll_x - delta.x, m_pan_scroll_y - delta.y);
    }

    void end_pan(const wxPoint& pos)
    {
        if (!m_pan_active)
            return;
        const bool moved = m_pan_moved;
        const bool select = m_pan_select;
        m_pan_active = false;
        m_pan_moved = false;
        if (HasCapture())
            ReleaseMouse();
        SetCursor(wxNullCursor);
        if (!moved && select)
            handle_click(pos);
    }

    void zoom_at(double target_zoom, const wxPoint& anchor)
    {
        target_zoom = std::clamp(target_zoom, kMinZoom, kMaxZoom);
        if (std::abs(target_zoom - m_zoom) < 1e-6)
            return;
        int ux = 0, uy = 0;
        CalcUnscrolledPosition(anchor.x, anchor.y, &ux, &uy);
        const double base_x = ux / m_zoom;
        const double base_y = uy / m_zoom;
        m_zoom = target_zoom;
        update_virtual_size(compute_geometry());
        scroll_to_pixels(static_cast<int>(std::lround(base_x * m_zoom - anchor.x)),
                         static_cast<int>(std::lround(base_y * m_zoom - anchor.y)));
        Refresh();
        if (m_on_zoom)
            m_on_zoom(m_zoom);
    }

    void on_wheel(wxMouseEvent& event)
    {
        const int delta = event.GetWheelDelta();
        const int rotation = event.GetWheelRotation();
        if (delta == 0 || rotation == 0) {
            event.Skip();
            return;
        }
        const bool horizontal = event.ShiftDown() || event.GetWheelAxis() == wxMOUSE_WHEEL_HORIZONTAL;
        WheelAt(event.GetPosition(), rotation, delta, horizontal);
    }

private:
    enum class SelKind { None, Lane, Tool, External };

    void notify(const std::string& ams_id, const std::string& slot_id, int tool, const wxString& summary)
    {
        Refresh();
        if (m_on_select)
            m_on_select(ams_id, slot_id, tool, summary);
    }

    void select_lane(int ui, int li)
    {
        m_sel_kind = SelKind::Lane;
        m_sel_unit = ui;
        m_sel_lane = li;
        const auto& unit = m_model.units[static_cast<std::size_t>(ui)];
        const auto& lane = unit.lanes[static_cast<std::size_t>(li)];
        int tool = -1;
        for (const auto& t : m_model.tools) {
            if (t.loaded && !t.loaded_external && t.loaded_ams_id == unit.ams_id && t.loaded_slot == lane.slot_id) {
                tool = t.id;
                break;
            }
        }
        if (tool < 0 && unit.routed_tool && std::find(lane.tools.begin(), lane.tools.end(), *unit.routed_tool) != lane.tools.end())
            tool = *unit.routed_tool;
        if (tool < 0 && !lane.tools.empty())
            tool = lane.tools.front();
        m_sel_tool = tool;
        m_sel_external = -1;
        wxString summary;
        if (tool >= 0) {
            // TRN %1% lane label, %2% material state, %3% toolheads the lane reaches.
            summary = format_wxstr(_L("%1%  %2%  reaches %3%"), lane.label, lane_state_summary(unit, lane),
                                   tools_summary(m_model, lane.tools));
        } else {
            // TRN %1% lane label, %2% material state.
            summary = format_wxstr(_L("%1%  %2%"), lane.label, lane_state_summary(unit, lane));
        }
        notify(unit.ams_id >= 0 ? std::to_string(unit.ams_id) : std::string(),
               std::to_string(lane.slot_id), tool, summary);
    }

    void select_tool(int tool_id)
    {
        m_sel_kind = SelKind::Tool;
        m_sel_unit = -1;
        m_sel_lane = -1;
        m_sel_external = -1;
        m_sel_tool = tool_id;
        const AMSTopologyTool* tool = m_model.tool(tool_id);
        std::string ams_id, slot_id;
        const wxString label = tool ? tool->label : MachineObject::tool_display_name(tool_id);
        wxString summary;
        if (tool && tool->loaded) {
            ams_id = std::to_string(tool->loaded_ams_id);
            slot_id = std::to_string(tool->loaded_slot);
            // TRN %1% is the toolhead label, e.g. T1.
            summary = format_wxstr(_L("%1%  loaded"), label);
        } else {
            // TRN %1% is the toolhead label, e.g. T1.
            summary = format_wxstr(_L("%1%  no filament"), label);
        }
        notify(ams_id, slot_id, tool_id, summary);
    }

    void select_external(int ext_idx)
    {
        if (ext_idx < 0 || ext_idx >= static_cast<int>(m_model.externals.size()))
            return;
        const AMSTopologyExternal& ext = m_model.externals[static_cast<std::size_t>(ext_idx)];
        m_sel_kind = SelKind::External;
        m_sel_unit = -1;
        m_sel_lane = -1;
        m_sel_tool = ext.tool;
        m_sel_external = ext.ams_id;
        const wxString label = ext.label;
        wxString summary = label;
        if (!ext.present) {
            // TRN %1% is the spool holder label.
            summary = format_wxstr(_L("%1%  not reported"), label);
        } else if (ext.can.material_name.empty()) {
            // TRN %1% is the spool holder label, %2% the empty-state word.
            summary = format_wxstr(_L("%1%  %2%"), label, _L("Empty"));
        } else {
            // TRN %1% is the spool holder label, %2% the material name.
            summary = format_wxstr(_L("%1%  %2%"), label, ext.can.material_name);
        }
        notify(std::to_string(ext.ams_id), "0", ext.tool, summary);
    }

    AMSTopologyModel m_model;
    ScalableBitmap    m_toolhead_icon;
    SelectFn          m_on_select;
    ZoomFn            m_on_zoom;
    SelKind           m_sel_kind{SelKind::None};
    int               m_sel_unit{-1};
    int               m_sel_lane{-1};
    int               m_sel_tool{-1};
    int               m_sel_external{-1};
    double            m_zoom{1.0};
    bool              m_pan_active{false};
    bool              m_pan_moved{false};
    bool              m_pan_select{true};
    wxPoint           m_pan_start;
    int               m_pan_scroll_x{0};
    int               m_pan_scroll_y{0};
    static constexpr double kMinZoom = 0.5;
    static constexpr double kMaxZoom = 3.0;
};

AMSTopologyDialog::AMSTopologyDialog(wxWindow* parent, MachineObject* printer)
    : wxDialog(parent, wxID_ANY, _L("Filament topology"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    , m_model(build_ams_topology(printer))
{
    m_canvas = new AMSTopologyCanvas(this, m_model,
        [this](const std::string& ams_id, const std::string& slot_id, int tool, const wxString& summary) {
            on_canvas_selection(ams_id, slot_id, tool, summary);
        });
    m_summary = new wxStaticText(this, wxID_ANY, _L("Select a lane, tool or spool holder to inspect it."));
    m_summary->SetMinSize(wxSize(FromDIP(360), FromDIP(20)));

    auto* show = new wxButton(this, wxID_OK, _L("Show in panel"));
    auto* close = new wxButton(this, wxID_CANCEL, _L("Close"));
    m_show_button = show;
    show->Disable();
    show->Bind(wxEVT_BUTTON, &AMSTopologyDialog::on_show_in_panel, this);
    close->Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) { EndModal(wxID_CANCEL); });

    auto* footer = new wxBoxSizer(wxHORIZONTAL);
    footer->Add(m_summary, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(8));
    footer->Add(show, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
    footer->Add(close, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));

    // TRN Hint for the mouse controls of the filament topology overview dialog.
    auto* hint = new wxStaticText(this, wxID_ANY, _L("Scroll to zoom · Shift+scroll or drag to pan"));
    auto* zoom_out = new wxButton(this, wxID_ANY, _L("Zoom out"));
    auto* reset_view = new wxButton(this, wxID_ANY, _L("Reset view"));
    auto* zoom_in = new wxButton(this, wxID_ANY, _L("Zoom in"));
    auto* zoom_label = new wxStaticText(this, wxID_ANY, "100%", wxDefaultPosition, wxDefaultSize, wxALIGN_CENTER_HORIZONTAL);
    zoom_label->SetMinSize(wxSize(FromDIP(44), -1));
    zoom_out->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { m_canvas->ZoomBy(0.8); });
    reset_view->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { m_canvas->ResetView(); });
    zoom_in->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { m_canvas->ZoomBy(1.25); });
    m_canvas->SetZoomChanged([zoom_label](double zoom) {
        zoom_label->SetLabel(wxString::Format("%d%%", static_cast<int>(std::lround(zoom * 100.0))));
    });

    auto* toolbar = new wxBoxSizer(wxHORIZONTAL);
    toolbar->Add(hint, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
    toolbar->Add(zoom_out, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));
    toolbar->Add(zoom_label, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(4));
    toolbar->Add(zoom_in, 0, wxALIGN_CENTER_VERTICAL);
    toolbar->Add(reset_view, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));
    toolbar->Add(0, 0, 0, wxRIGHT, FromDIP(8));

    auto* root = new wxBoxSizer(wxVERTICAL);
    root->Add(toolbar, 0, wxEXPAND | wxTOP, FromDIP(4));
    root->Add(m_canvas, 1, wxEXPAND | wxALL, FromDIP(6));
    root->Add(footer, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(4));
    SetSizerAndFit(root);
    SetMinSize(wxSize(FromDIP(780), FromDIP(580)));
    fit_in_display(*this, wxSize(FromDIP(1080), FromDIP(720)));
    CentreOnParent();
}

void AMSTopologyDialog::on_canvas_selection(const std::string& ams_id, const std::string& slot_id, int tool, const wxString& summary)
{
    m_selected_ams_id = ams_id;
    m_selected_slot_id = slot_id;
    m_selected_tool = tool;
    if (m_summary)
        m_summary->SetLabel(summary);

    bool can_show = false;
    if (tool >= 0 && ams_id.empty()) {
        can_show = true;
    } else if (!ams_id.empty()) {
        try {
            const int aid = std::stoi(ams_id);
            const int slot = slot_id.empty() ? -1 : std::stoi(slot_id);
            if (const AMSTopologyExternal* ext = m_model.external_by_slot(aid)) {
                can_show = ext->present;
            }
            if (!can_show && slot >= 0) {
                if (const AMSTopologyUnit* unit = m_model.unit(aid); unit && unit->present) {
                    for (const AMSTopologyLane& lane : unit->lanes) {
                        if (lane.slot_id == slot) {
                            can_show = lane.configured;
                            break;
                        }
                    }
                }
            }
        } catch (...) {}
    }
    if (m_show_button)
        m_show_button->Enable(can_show);
    Layout();
}

void AMSTopologyDialog::on_show_in_panel(wxCommandEvent& event)
{
    (void)event;
    if (!m_show_button || !m_show_button->IsEnabled())
        return;
    if (m_selected_ams_id.empty() && m_selected_tool < 0)
        return;
    EndModal(wxID_OK);
}

}} // namespace Slic3r::GUI
