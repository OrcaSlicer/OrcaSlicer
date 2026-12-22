#include "AMSTopologyDialog.hpp"
#include "Label.hpp"
#include "../I18N.hpp"
#include "../format.hpp"
#include "../GUI_App.hpp"
#include "../GUI_Utils.hpp"
#include "../DeviceManager.hpp"
#include "../wxExtensions.hpp"
#include "StateColor.hpp"

#include <slic3r/GUI/Widgets/AMSTopology.hpp>
#include <cstddef>
#include <slic3r/GUI/Widgets/AMSItem.hpp>
#include <wx/bitmap.h>
#include <wx/brush.h>
#include <wx/button.h>
#include <wx/colour.h>
#include <wx/control.h>
#include <wx/cursor.h>
#include <wx/dc.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>
#include <wx/dcmemory.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/graphics.h>
#include <wx/image.h>
#include <wx/pen.h>
#include <wx/peninfobase.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/toplevel.h>
#include <wx/window.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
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
    wxRect              icon;
    int                 label_x{0};
    wxString            label_shown;
    std::vector<wxRect> holders;
    std::vector<int>    holder_external; // indices into AMSTopologyModel::externals
};

struct Metrics
{
    int pad{0};
    int headingH{0};
    int headingGap{0};
    int unitPad{0};
    int headerH{0};
    int headerPadX{0};
    int badgeSize{0};
    int statusH{0};
    int statusGap{0};
    int laneW{0};
    int laneH{0};
    int laneGap{0};
    int slotGap{0};
    int slotH{0};
    int footerGap{0};
    int footerH{0};
    int footerBottom{0};
    int cardH{0};
    int unitGap{0};
    int unitSingleW{0};
    int unitBaseW{0};
    int toolW{0};
    int toolH{0};
    int toolGap{0};
    int holderW{0};
    int holderH{0};
    int holderGap{0};
    int nozzleW{0};
    int nozzleH{0};
    int nozzleGap{0};
    int nozzleSectionGap{0};
    int arrowW{0};
    int wireGap{0};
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
    Metrics metrics;
    std::vector<UnitGeom> units;
    std::vector<ToolGeom> tools;
    int nozzles_heading_y{0};
    int nozzles_x{0};
    std::vector<wxRect>   nozzles;
    std::vector<wxRect>   loose_holders;
    std::vector<int>      loose_external;
};

struct WireTarget
{
    int      tool_id{-1};
    int      tool_index{-1};
    int      x{0};
    int      y{0};
    wxColour colour;
    bool     active{false};
    bool     dashed{false};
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
    p.border    = dark ? wxColour(86, 86, 98) : wxColour(214, 220, 228);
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
        m_toolhead_icon = ScalableBitmap(this, "single_nozzle_n", 64 * kIconScale);
        m_unit_badge = ScalableBitmap(this, "ams_unit_badge", 28 * kIconScale);
        m_single_badge = ScalableBitmap(this, "ams_single_badge", 28 * kIconScale);
        m_ext_badge = ScalableBitmap(this, "external_spool_badge", 28 * kIconScale);
        for (int i = 1; i <= 5; ++i) {
            const std::string suffix = std::to_string(i);
            m_humidity_level_light.emplace_back(this, "hum_level" + suffix + "_light", 20 * kIconScale);
            m_humidity_level_dark.emplace_back(this, "hum_level" + suffix + "_dark", 20 * kIconScale);
            m_humidity_no_num_light.emplace_back(this, "hum_level" + suffix + "_no_num_light", 16 * kIconScale);
            m_humidity_no_num_dark.emplace_back(this, "hum_level" + suffix + "_no_num_dark", 16 * kIconScale);
        }
        m_sun_icon = ScalableBitmap(this, "ams_drying", 20 * kIconScale);
        m_drying_icon = ScalableBitmap(this, "ams_is_drying", 20 * kIconScale);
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

    void SelectCurrentTool()
    {
        int current = -1;
        for (const AMSTopologyTool& tool : m_model.tools) {
            if (tool.current) {
                current = tool.id;
                break;
            }
        }
        if (current < 0 && !m_model.tools.empty())
            current = m_model.tools.front().id;
        if (current < 0)
            return;
        const AMSTopologyTool* tool = m_model.tool(current);
        if (tool && tool->loaded) {
            if (tool->loaded_external) {
                for (std::size_t i = 0; i < m_model.externals.size(); ++i) {
                    if (m_model.externals[i].ams_id == tool->loaded_ams_id) {
                        select_external(static_cast<int>(i));
                        return;
                    }
                }
            } else {
                for (std::size_t ui = 0; ui < m_model.units.size(); ++ui) {
                    const AMSTopologyUnit& unit = m_model.units[ui];
                    if (unit.ams_id != tool->loaded_ams_id)
                        continue;
                    for (std::size_t li = 0; li < unit.lanes.size(); ++li) {
                        if (unit.lanes[li].slot_id == tool->loaded_slot && unit.lanes[li].configured) {
                            select_lane(static_cast<int>(ui), static_cast<int>(li));
                            return;
                        }
                    }
                }
            }
        }
        select_tool(current);
    }

protected:
    void update_virtual_size(const Geom& g)
    {
        const int vw = std::max(GetClientSize().x, static_cast<int>(std::ceil(g.W * m_zoom)));
        const int vh = std::max(GetClientSize().y, static_cast<int>(std::ceil(g.H * m_zoom)));
        SetVirtualSize(vw, vh);
    }

    static wxSize logical_bmp_size(const ScalableBitmap& bmp)
    {
        const wxSize size = bmp.GetBmpSize();
        return wxSize(size.x / kIconScale, size.y / kIconScale);
    }

    void draw_icon(wxDC& dc, const ScalableBitmap& bmp, const wxRect& dest) const
    {
        const wxBitmap& bitmap = bmp.bmp();
        if (!bitmap.IsOk() || dest.width <= 0 || dest.height <= 0)
            return;
        if (wxGraphicsContext* gc = dc.GetGraphicsContext()) {
            gc->PushState();
            gc->SetInterpolationQuality(wxINTERPOLATION_BEST);
            gc->SetAntialiasMode(wxANTIALIAS_DEFAULT);
            gc->DrawBitmap(bitmap, dest.x, dest.y, dest.width, dest.height);
            gc->PopState();
            return;
        }
        wxImage image = bitmap.ConvertToImage();
        if (!image.IsOk())
            return;
        image.Rescale(dest.width, dest.height, wxIMAGE_QUALITY_HIGH);
        dc.DrawBitmap(wxBitmap(image), dest.x, dest.y, true);
    }

    void draw_section_heading(wxDC& dc, const wxString& text, int x, int y, const Palette& pal) const
    {
        dc.SetFont(Label::Head_11);
        const wxSize ts = dc.GetTextExtent(text);
        const int bar_w = FromDIP(3);
        const int gap = FromDIP(6);
        dc.SetPen(*wxTRANSPARENT_PEN);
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

    void draw_pill(wxDC& dc, const wxString& text, int center_x, int y, const wxColour& colour, const Palette& pal, int height) const
    {
        const int w = pill_width(dc, text);
        const wxSize ts = dc.GetTextExtent(text);
        const int h = std::max(FromDIP(18), height);
        const wxRect r(center_x - w / 2, y, w, h);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(pal.canvas_bg));
        dc.DrawRoundedRectangle(r, h / 2);
        dc.SetTextForeground(colour);
        dc.DrawText(text, r.x + FromDIP(6), r.y + (h - ts.y) / 2);
    }

    void draw_humidity_pill(wxDC& dc, const AMSTopologyUnit& unit, int center_x, int y, const Palette& pal, bool dark) const
    {
        if (!unit.has_humidity || unit.humidity_display_idx < 1 || unit.humidity_display_idx > 5)
            return;
        const int idx = unit.humidity_display_idx;
        const bool has_raw = unit.humidity_raw >= 0;
        const bool has_dry = unit.support_drying || unit.dryer;
        const int h = FromDIP(26);
        const int pad_x = FromDIP(7);
        const int gap = FromDIP(3);
        const std::vector<ScalableBitmap>& hum_icons = has_raw
            ? (dark ? m_humidity_no_num_dark : m_humidity_no_num_light)
            : (dark ? m_humidity_level_dark : m_humidity_level_light);
        if (idx - 1 >= static_cast<int>(hum_icons.size()))
            return;
        const ScalableBitmap& hum_icon = hum_icons[static_cast<std::size_t>(idx - 1)];
        const wxSize hum_size = logical_bmp_size(hum_icon);
        const ScalableBitmap& sun_icon = unit.left_dry_time > 0 ? m_drying_icon : m_sun_icon;
        const wxSize sun_size = logical_bmp_size(sun_icon);

        wxString num_text, pct_text;
        wxSize num_size, pct_size;
        if (has_raw) {
            dc.SetFont(Label::Body_12);
            num_text = wxString::Format("%d", unit.humidity_raw);
            num_size = dc.GetTextExtent(num_text);
            dc.SetFont(Label::Body_10);
            pct_text = _L("%");
            pct_size = dc.GetTextExtent(pct_text);
        }
        int content_w = hum_size.x;
        if (has_raw)
            content_w += gap + num_size.x + FromDIP(1) + pct_size.x;
        if (has_dry)
            content_w += FromDIP(6) + FromDIP(1) + FromDIP(6) + sun_size.x;
        const int w = content_w + pad_x * 2;
        const wxRect r(center_x - w / 2, y, w, h);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(pal.canvas_bg));
        dc.DrawRoundedRectangle(r, h / 2);

        const wxColour fg = StateColor::darkModeColorFor(AMS_CONTROL_BLACK_COLOUR);
        int x = r.x + pad_x;
        if (hum_icon.bmp().IsOk())
            draw_icon(dc, hum_icon, wxRect(x, r.y + (h - hum_size.y) / 2, hum_size.x, hum_size.y));
        x += hum_size.x;
        if (has_raw) {
            x += gap;
            dc.SetFont(Label::Body_12);
            dc.SetTextForeground(fg);
            dc.DrawText(num_text, x, r.y + (h - num_size.y) / 2);
            x += num_size.x + FromDIP(1);
            dc.SetFont(Label::Body_10);
            dc.DrawText(pct_text, x, r.y + (h - pct_size.y) / 2 + FromDIP(1));
            x += pct_size.x;
        }
        if (has_dry) {
            x += FromDIP(6);
            dc.SetPen(wxPen(wxColour(194, 194, 194), FromDIP(1), wxPENSTYLE_SOLID));
            dc.DrawLine(x, r.y + FromDIP(5), x, r.y + h - FromDIP(5));
            x += FromDIP(1) + FromDIP(6);
            if (sun_icon.bmp().IsOk())
                draw_icon(dc, sun_icon, wxRect(x, r.y + (h - sun_size.y) / 2, sun_size.x, sun_size.y));
        }
    }

    void draw_material_name(wxDC& dc, const wxString& text, const wxRect& r, const wxColour& fg) const
    {
        dc.SetFont(Label::Body_12);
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
        const int radius = FromDIP(4);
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
        } else if (present && configured) {
            dc.SetFont(Label::Body_10);
            dc.SetTextForeground(pal.muted);
            const wxString shown = short_text(dc, _L("Empty"), r.width - FromDIP(6));
            const wxSize ts = dc.GetTextExtent(shown);
            dc.DrawText(shown, r.x + (r.width - ts.x) / 2, r.y + (r.height - ts.y) / 2);
        } else {
            const int inset = std::max(FromDIP(6), std::min(r.width, r.height) / 4);
            dc.SetPen(wxPen(pal.muted, 1, wxPENSTYLE_SOLID));
            dc.DrawLine(r.x + inset, r.GetBottom() - inset + 1, r.GetRight() - inset + 1, r.y + inset);
        }
        if (selected) {
            dc.SetPen(wxPen(pal.accent, FromDIP(3), wxPENSTYLE_SOLID));
        } else if (present && configured) {
            dc.SetPen(wxPen(wxColour(130, 130, 128), FromDIP(1), wxPENSTYLE_SOLID));
        } else {
            dc.SetPen(wxPen(pal.border, FromDIP(1), wxPENSTYLE_SHORT_DASH));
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

    Metrics metrics() const
    {
        Metrics m;
        m.pad = FromDIP(18);
        m.headingH = FromDIP(22);
        m.headingGap = FromDIP(8);
        m.unitPad = FromDIP(8);
        m.headerH = FromDIP(32);
        m.headerPadX = FromDIP(8);
        m.badgeSize = FromDIP(28);
        m.statusH = FromDIP(26);
        m.statusGap = FromDIP(4);
        m.laneW = FromDIP(52);
        m.laneH = FromDIP(80);
        m.laneGap = FromDIP(10);
        m.slotGap = FromDIP(4);
        m.slotH = FromDIP(16);
        m.footerGap = FromDIP(4);
        m.footerH = FromDIP(16);
        m.footerBottom = FromDIP(10);
        m.cardH = m.unitPad + m.headerH + m.statusH + m.statusGap + m.laneH + m.slotGap + m.slotH +
                  m.footerGap + m.footerH + m.footerBottom;
        m.unitGap = FromDIP(16);
        m.unitSingleW = FromDIP(136);
        m.unitBaseW = FromDIP(264);
        const wxSize icon_size = logical_bmp_size(m_toolhead_icon);
        m.toolW = FromDIP(128);
        m.toolH = std::max(FromDIP(64), icon_size.y > 0 ? icon_size.y : FromDIP(64));
        m.toolGap = FromDIP(4);
        m.holderW = FromDIP(76);
        m.holderH = FromDIP(6) + m.badgeSize + FromDIP(2) + FromDIP(16) + FromDIP(4) + m.laneH + FromDIP(4);
        m.holderGap = FromDIP(4);
        m.nozzleW = FromDIP(64);
        m.nozzleH = FromDIP(54);
        m.nozzleGap = FromDIP(6);
        m.nozzleSectionGap = FromDIP(18);
        m.arrowW = FromDIP(24);
        m.wireGap = FromDIP(std::clamp(44 + wire_source_count() * 14, 64, 220));
        return m;
    }

    Geom compute_geometry() const
    {
        Geom g;
        g.metrics = metrics();
        const Metrics& m = g.metrics;
        const std::vector<int> loose = loose_external_indices();

        auto unit_width = [&](const AMSTopologyUnit& u) {
            const int lanes = std::max(1, static_cast<int>(u.lanes.size()));
            if (lanes <= 1)
                return m.unitSingleW;
            if (lanes <= 4)
                return m.unitBaseW;
            const int generic_gap = FromDIP(4);
            return std::max(m.unitBaseW, (lanes + 1) * (m.laneW + generic_gap));
        };
        int unitsW = 0;
        for (const auto& u : m_model.units)
            unitsW += unit_width(u);
        if (!m_model.units.empty())
            unitsW += (static_cast<int>(m_model.units.size()) - 1) * m.unitGap;

        auto holder_row_width = [&](int count) {
            return count > 0 ? count * m.holderW + (count - 1) * m.holderGap : 0;
        };
        auto tool_width = [&](const AMSTopologyTool& t) {
            const int holders = static_cast<int>(external_indices_for_tool(t.id).size());
            return holder_row_width(holders) + (holders > 0 ? m.arrowW : 0) + m.toolW;
        };
        int toolsW = 0;
        for (const auto& t : m_model.tools)
            toolsW += tool_width(t);
        if (!m_model.tools.empty())
            toolsW += (static_cast<int>(m_model.tools.size()) - 1) * m.toolGap;
        const int nozzle_count = static_cast<int>(m_model.nozzles.size());
        const int nozzlesW = nozzle_count > 0 ? nozzle_count * m.nozzleW + (nozzle_count - 1) * m.nozzleGap : 0;
        const int looseW = holder_row_width(static_cast<int>(loose.size()));

        const int baseClientW = std::max(1, static_cast<int>(std::floor(GetClientSize().x / m_zoom)));
        const int baseClientH = std::max(1, static_cast<int>(std::floor(GetClientSize().y / m_zoom)));
        const int minBaseW = static_cast<int>(std::ceil(FromDIP(640) / m_zoom));
        const int clientW = std::max(baseClientW, minBaseW);
        g.W = std::max(clientW, std::max({unitsW, toolsW, nozzlesW, looseW}) + m.pad * 2);

        const bool has_units = !m_model.units.empty();
        const bool has_tools = !m_model.tools.empty();
        const bool has_nozzles = nozzle_count > 0;
        const bool has_loose = !loose.empty();
        const bool has_tool_holders = std::any_of(m_model.tools.begin(), m_model.tools.end(),
                                                  [&](const AMSTopologyTool& t) { return !external_indices_for_tool(t.id).empty(); });
        const int rowH = has_tool_holders ? std::max(m.toolH, m.holderH) : m.toolH;
        int blockH = 0;
        if (has_units)
            blockH += m.headingH + m.headingGap + m.cardH;
        if (has_tools) {
            if (has_units)
                blockH += m.wireGap;
            blockH += rowH;
        }
        if (has_nozzles) {
            if (has_units || has_tools)
                blockH += m.nozzleSectionGap;
            blockH += m.headingH + m.headingGap + m.nozzleH;
        }
        if (has_loose)
            blockH += FromDIP(14) + m.holderH + FromDIP(4);
        int y = std::max(m.pad, (baseClientH - blockH) / 2);

        if (has_units) {
            g.units_heading_y = y;
            y += m.headingH + m.headingGap;
            g.units_x = std::max(m.pad, (g.W - unitsW) / 2);
            int x = g.units_x;
            for (const auto& u : m_model.units) {
                const int w = unit_width(u);
                UnitGeom ug;
                ug.card = wxRect(x, y, w, m.cardH);
                const int lanes = static_cast<int>(u.lanes.size());
                const int laneY = y + m.unitPad + m.headerH + m.statusH + m.statusGap;
                ug.lanes.reserve(u.lanes.size());
                if (lanes <= 4) {
                    const int stripW = lanes * m.laneW + std::max(0, lanes - 1) * m.laneGap;
                    const int stripX = x + (w - stripW) / 2;
                    for (int i = 0; i < lanes; ++i)
                        ug.lanes.emplace_back(stripX + i * (m.laneW + m.laneGap), laneY, m.laneW, m.laneH);
                } else {
                    for (int i = 0; i < lanes; ++i) {
                        const int center = x + w * (i + 1) / (lanes + 1);
                        ug.lanes.emplace_back(center - m.laneW / 2, laneY, m.laneW, m.laneH);
                    }
                }
                g.units.push_back(std::move(ug));
                x += w + m.unitGap;
            }
            y += m.cardH;
            g.wire_y_top = y;
        }

        if (has_tools) {
            if (has_units) {
                y += m.wireGap;
                g.wire_y_bottom = y;
            }
            g.tools_x = std::max(m.pad, (g.W - toolsW) / 2);
            const wxSize icon_size = logical_bmp_size(m_toolhead_icon);
            const int icon_w = icon_size.x > 0 ? icon_size.x : FromDIP(32);
            const int icon_h = icon_size.y > 0 ? icon_size.y : m.toolH;
            const int icon_gap = FromDIP(4);
            const int inner = FromDIP(2);
            const int avail = std::max(0, m.toolW - inner * 2);
            const int text_avail = std::max(0, avail - icon_w - icon_gap - FromDIP(10));
            wxBitmap measure_bmp(1, 1);
            wxMemoryDC measure(measure_bmp);
            measure.SetFont(Label::Body_14);
            int tx = g.tools_x;
            for (const auto& t : m_model.tools) {
                ToolGeom tg;
                const std::vector<int> holder_ids = external_indices_for_tool(t.id);
                int hx = tx;
                for (const int ext_idx : holder_ids) {
                    tg.holders.emplace_back(hx, y, m.holderW, m.holderH);
                    tg.holder_external.push_back(ext_idx);
                    hx += m.holderW + m.holderGap;
                }
                const int tool_x = tx + holder_row_width(static_cast<int>(holder_ids.size())) +
                                   (holder_ids.empty() ? 0 : m.arrowW);
                const int tile_y = y + (rowH - m.toolH) / 2;
                tg.tile = wxRect(tool_x, tile_y, m.toolW, m.toolH);
                const wxString label = t.label.empty() ? MachineObject::tool_display_name(t.id) : t.label;
                tg.label_shown = short_text(measure, label, text_avail);
                const int shown_w = measure.GetTextExtent(tg.label_shown).x;
                const int group_w = icon_w + icon_gap + shown_w;
                const int group_x = tool_x + inner + std::max(0, (avail - group_w) / 2);
                const int icon_y = tile_y + (m.toolH - icon_h) / 2;
                tg.icon = wxRect(group_x, icon_y, icon_w, icon_h);
                tg.label_x = tg.icon.x + icon_w + icon_gap;
                g.tools.push_back(std::move(tg));
                tx += tool_width(t) + m.toolGap;
            }
            y += rowH;
        }
        if (has_nozzles) {
            if (has_units || has_tools)
                y += m.nozzleSectionGap;
            g.nozzles_heading_y = y;
            y += m.headingH + m.headingGap;
            g.nozzles_x = std::max(m.pad, (g.W - nozzlesW) / 2);
            int nx = g.nozzles_x;
            for (int i = 0; i < nozzle_count; ++i) {
                g.nozzles.emplace_back(nx, y, m.nozzleW, m.nozzleH);
                nx += m.nozzleW + m.nozzleGap;
            }
            y += m.nozzleH;
        }
        if (has_loose) {
            y += FromDIP(14);
            int lx = std::max(m.pad, (g.W - looseW) / 2);
            for (const int ext_idx : loose) {
                g.loose_holders.emplace_back(lx, y, m.holderW, m.holderH);
                g.loose_external.push_back(ext_idx);
                lx += m.holderW + m.holderGap;
            }
            y += m.holderH + FromDIP(4);
        }
        g.H = std::max(baseClientH, y + m.pad);
        return g;
    }

    void draw_wires(wxDC& dc, const Geom& g, const Palette& pal) const
    {
        const bool dark = wxGetApp().dark_mode();
        const auto route_colour = [&](int tool_id, const wxColour& base) {
            if (m_sel_tool >= 0 && tool_id != m_sel_tool)
                return StateColor::BlendColour(base, pal.canvas_bg, 0.2);
            return base;
        };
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
                    target.y = g.tools[static_cast<std::size_t>(ti)].icon.y;
                    target.active = selected_group && (m_sel_tool < 0 || m_sel_tool == tool_id);
                    target.colour = pal.wire;
                    bool loaded_here = false;
                    if (const AMSTopologyTool* tool = m_model.tool(tool_id);
                        tool && tool->loaded && !tool->loaded_external && tool->loaded_ams_id == unit.ams_id) {
                        for (std::size_t k = i; k < j && k < unit.lanes.size(); ++k) {
                            const AMSTopologyLane& lane = unit.lanes[k];
                            if (!lane.configured || lane.slot_id != tool->loaded_slot)
                                continue;
                            if (!lane.can.is_empty &&
                                lane.can.material_state != AMSCanType::AMS_CAN_TYPE_EMPTY &&
                                lane.can.material_state != AMSCanType::AMS_CAN_TYPE_NONE) {
                                wxColour colour = can_colour(lane.can);
                                if (!dark && colour.GetLuminance() > 0.9)
                                    colour = AMS_CONTROL_GRAY500;
                                target.colour = colour;
                                loaded_here = true;
                            }
                            break;
                        }
                    }
                    target.dashed = !loaded_here && (!unit.present ||
                                    (unit.feeds.size() > 1 && unit.routed_tool && *unit.routed_tool != tool_id));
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
                const wxRect& icon = g.tools[ti].icon;
                const int n = static_cast<int>(list.size());
                const int span = std::max(FromDIP(4), icon.width - FromDIP(8));
                const int spacing = n > 1 ? std::max(FromDIP(1), std::min(FromDIP(10), span / (n - 1))) : 0;
                const int min_x = icon.x + FromDIP(2);
                const int max_x = icon.GetRight() - FromDIP(2);
                for (int k = 0; k < n; ++k) {
                    const int offset = n > 1 ? static_cast<int>(std::lround((k - (n - 1) * 0.5) * spacing)) : 0;
                    const int source_index = list[static_cast<std::size_t>(k)].first;
                    WireSource& src = sources[static_cast<std::size_t>(source_index)];
                    WireTarget& target = src.targets[static_cast<std::size_t>(list[static_cast<std::size_t>(k)].second)];
                    int x = std::clamp(icon.x + icon.width / 2 + offset, min_x, max_x);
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
            const int gap_bottom = g.wire_y_bottom > g.wire_y_top ? g.wire_y_bottom : g.tools.front().icon.y;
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
                        const wxColour colour = target.active ? pal.accent : route_colour(target.tool_id, target.colour);
                        dc.SetPen(wxPen(colour, FromDIP(2),
                                        target.dashed ? wxPENSTYLE_DOT : wxPENSTYLE_SOLID));
                        if (std::abs(target.x - src.x) <= 1) {
                            dc.DrawLine(src.x, src.y, target.x, target.y);
                        } else {
                            dc.DrawLine(src.x, src.y, src.x, y_track);
                            dc.DrawLine(src.x, y_track, target.x, y_track);
                            dc.DrawLine(target.x, y_track, target.x, target.y);
                        }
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
                const int x2 = tg.icon.x - FromDIP(2);
                const int arrow_len = FromDIP(5);
                const int arrow_base = x2 - arrow_len;
                const int y2 = tg.icon.y + tg.icon.height / 2;
                const bool selected_ext = m_sel_kind == SelKind::External && m_sel_external == ext.ams_id;
                const bool active = tool.loaded_external && tool.loaded_ams_id == ext.ams_id;
                const bool empty = !ext.present || ext.can.is_empty ||
                                   ext.can.material_state == AMSCanType::AMS_CAN_TYPE_EMPTY ||
                                   ext.can.material_state == AMSCanType::AMS_CAN_TYPE_NONE;
                wxColour base = pal.wire;
                if (!empty) {
                    base = can_colour(ext.can);
                    if (!dark && base.GetLuminance() > 0.9)
                        base = AMS_CONTROL_GRAY500;
                }
                const wxColour colour = route_colour(tool.id, selected_ext ? pal.accent : base);
                const wxPenStyle style = (active || selected_ext) ? wxPENSTYLE_SOLID
                                                                  : (ext.present ? wxPENSTYLE_DOT : wxPENSTYLE_SHORT_DASH);
                dc.SetPen(wxPen(colour, FromDIP(2), style));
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
        wxAutoBufferedPaintDC paint_dc(this);
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::CreateFromUnknownDC(paint_dc));
        if (gc) {
            wxGCDC dc(gc.release());
            paint(dc);
        } else {
            paint(paint_dc);
        }
    }

    void paint(wxDC& dc)
    {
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

        const Metrics& m = g.metrics;

        // Unit cards and lane tiles.
        for (std::size_t ui = 0; ui < m_model.units.size() && ui < g.units.size(); ++ui) {
            const auto& unit = m_model.units[ui];
            const auto& ug = g.units[ui];
            const bool selected_unit = m_sel_unit == static_cast<int>(ui);

            dc.SetPen(wxPen(selected_unit ? pal.accent : pal.border, selected_unit ? FromDIP(2) : FromDIP(1),
                            unit.present ? wxPENSTYLE_SOLID : wxPENSTYLE_SHORT_DASH));
            dc.SetBrush(wxBrush(pal.card_bg));
            dc.DrawRoundedRectangle(ug.card, FromDIP(10));

            const int header_top = ug.card.y + m.unitPad;
            const ScalableBitmap* badge = unit.lanes.size() <= 1 ? &m_single_badge : &m_unit_badge;
            int text_x = ug.card.x + m.headerPadX;
            if (badge && badge->bmp().IsOk()) {
                const wxSize badge_size = logical_bmp_size(*badge);
                draw_icon(dc, *badge, wxRect(text_x, header_top + (m.headerH - badge_size.y) / 2, badge_size.x, badge_size.y));
                text_x += badge_size.x + FromDIP(6);
            }
            wxString head = unit.label;
            if (!unit.name.empty()) {
                if (!head.empty())
                    head += " · ";
                head += unit.name;
            }
            dc.SetFont(Label::Body_12);
            dc.SetTextForeground(pal.text);
            head = short_text(dc, head, std::max(0, ug.card.GetRight() - m.headerPadX - text_x));
            const wxSize head_size = dc.GetTextExtent(head);
            dc.DrawText(head, text_x, header_top + (m.headerH - head_size.y) / 2);

            const bool has_humidity = unit.has_humidity && unit.humidity_display_idx >= 1 && unit.humidity_display_idx <= 5;
            const wxString dryer = unit.dryer ? _L_CONTEXT("dryer", "AMS unit feature") : wxString();
            const bool has_status = has_humidity || !dryer.empty();
            const wxString state = !unit.present ? _L("not connected") : (!unit.has_topology && !has_status ? _L("no topology") : wxString());
            const int center_x = ug.card.x + ug.card.width / 2;
            const int row_y = header_top + m.headerH;
            if (!state.empty()) {
                draw_pill(dc, state, center_x, row_y + (m.statusH - FromDIP(20)) / 2, pal.muted, pal, FromDIP(20));
            } else if (has_humidity) {
                draw_humidity_pill(dc, unit, center_x, row_y + (m.statusH - FromDIP(26)) / 2, pal, dark);
            } else if (!dryer.empty()) {
                draw_pill(dc, dryer, center_x, row_y + (m.statusH - FromDIP(20)) / 2, pal.accent, pal, FromDIP(20));
            }

            for (std::size_t li = 0; li < unit.lanes.size() && li < ug.lanes.size(); ++li) {
                const auto& lane = unit.lanes[li];
                const wxRect& r = ug.lanes[li];
                const bool selected = selected_unit && m_sel_lane == static_cast<int>(li);
                draw_material_tile(dc, r, lane.can, unit.present, lane.configured, selected, pal);

                dc.SetFont(Label::Body_10);
                dc.SetTextForeground(selected ? pal.accent : pal.muted);
                const wxString label = lane.label.empty() ? wxString::Format("%d", lane.slot_id + 1) : lane.label;
                const wxSize ls = dc.GetTextExtent(label);
                dc.DrawText(label, r.x + (r.width - ls.x) / 2, r.GetBottom() + m.slotGap);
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
            const wxString shown_foot = short_text(dc, foot, std::max(0, ug.card.width - FromDIP(12) * 2));
            const int foot_y = ug.card.GetBottom() - m.footerBottom - m.footerH;
            const wxSize foot_size = dc.GetTextExtent(shown_foot);
            dc.DrawText(shown_foot, ug.card.x + FromDIP(12), foot_y + std::max(0, (m.footerH - foot_size.y) / 2));
        }

        // Compact tool cells and external holder cards beside them.
        const auto draw_holder = [&](const wxRect& rect, int ext_idx) {
            if (ext_idx < 0 || ext_idx >= static_cast<int>(m_model.externals.size()))
                return;
            const AMSTopologyExternal& ext = m_model.externals[static_cast<std::size_t>(ext_idx)];
            const bool ext_selected = m_sel_kind == SelKind::External && m_sel_external == ext.ams_id;
            dc.SetPen(wxPen(ext_selected ? pal.accent : pal.border, ext_selected ? FromDIP(2) : FromDIP(1), wxPENSTYLE_SOLID));
            dc.SetBrush(wxBrush(pal.card_bg));
            dc.DrawRoundedRectangle(rect, FromDIP(10));

            const wxSize badge_size = logical_bmp_size(m_ext_badge);
            if (m_ext_badge.bmp().IsOk())
                draw_icon(dc, m_ext_badge, wxRect(rect.x + (rect.width - badge_size.x) / 2, rect.y + FromDIP(6), badge_size.x, badge_size.y));
            const int label_top = rect.y + FromDIP(6) + std::max(m.badgeSize, badge_size.y) + FromDIP(2);
            dc.SetFont(Label::Body_12);
            dc.SetTextForeground(ext_selected ? pal.accent : pal.text);
            const wxString hl = short_text(dc, ext.label, std::max(0, rect.width - FromDIP(8)));
            const wxSize hs = dc.GetTextExtent(hl);
            dc.DrawText(hl, rect.x + (rect.width - hs.x) / 2, label_top + (FromDIP(16) - hs.y) / 2);

            const wxRect tile(rect.x + (rect.width - m.laneW) / 2, label_top + FromDIP(16) + FromDIP(4), m.laneW, m.laneH);
            draw_material_tile(dc, tile, ext.can, ext.present, true, ext_selected, pal);
        };
        for (std::size_t ti = 0; ti < m_model.tools.size() && ti < g.tools.size(); ++ti) {
            const auto& tool = m_model.tools[ti];
            const auto& tg = g.tools[ti];
            const bool selected = m_sel_kind == SelKind::Tool && m_sel_tool == tool.id;
            const bool active = selected || tool.current;
            if (m_toolhead_icon.bmp().IsOk())
                draw_icon(dc, m_toolhead_icon, tg.icon);
            dc.SetFont(Label::Body_14);
            dc.SetTextForeground(active ? pal.accent : pal.text);
            const wxSize label_size = dc.GetTextExtent(tg.label_shown);
            dc.DrawText(tg.label_shown, tg.label_x, tg.icon.y + (tg.icon.height - label_size.y) / 2);
            if (tool.current) {
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(pal.accent));
                dc.DrawCircle(tg.label_x + label_size.x + FromDIP(5), tg.icon.y + tg.icon.height / 2, FromDIP(2));
            }

            for (std::size_t hi = 0; hi < tg.holders.size() && hi < tg.holder_external.size(); ++hi)
                draw_holder(tg.holders[hi], tg.holder_external[hi]);
        }
        if (!m_model.nozzles.empty()) {
            draw_section_heading(dc, _L("Nozzles"), g.nozzles_x, g.nozzles_heading_y, pal);
            for (std::size_t ni = 0; ni < m_model.nozzles.size() && ni < g.nozzles.size(); ++ni) {
                const AMSTopologyNozzle& nozzle = m_model.nozzles[ni];
                const wxRect& r = g.nozzles[ni];
                dc.SetPen(wxPen(nozzle.mounted ? pal.accent : (nozzle.installed ? pal.border : pal.muted),
                                nozzle.mounted ? FromDIP(2) : FromDIP(1),
                                nozzle.installed ? wxPENSTYLE_SOLID : wxPENSTYLE_SHORT_DASH));
                dc.SetBrush(wxBrush(pal.tile_bg));
                dc.DrawRoundedRectangle(r, FromDIP(6));

                dc.SetFont(Label::Body_10);
                dc.SetTextForeground(nozzle.mounted ? pal.accent : pal.text);
                const wxString num = wxString::Format("%d", nozzle.addr_id + 1);
                dc.DrawText(num, r.x + FromDIP(6), r.y + FromDIP(4));
                if (nozzle.mounted) {
                    dc.SetPen(*wxTRANSPARENT_PEN);
                    dc.SetBrush(wxBrush(pal.accent));
                    dc.DrawCircle(r.GetRight() - FromDIP(7), r.y + FromDIP(9), FromDIP(3));
                }
                const int text_w = std::max(FromDIP(4), r.width - FromDIP(8));
                const bool has_flow = nozzle.installed && !nozzle.flow.empty();
                const wxString primary = !nozzle.installed ? _L("Empty") : (nozzle.diameter.empty() ? wxString("--") : nozzle.diameter);
                const wxString shown = short_text(dc, primary, text_w);
                const wxSize ps = dc.GetTextExtent(shown);
                dc.SetTextForeground(nozzle.installed ? pal.text : pal.muted);
                dc.DrawText(shown, r.x + (r.width - ps.x) / 2, r.y + (has_flow ? FromDIP(19) : (r.height - ps.y) / 2 + FromDIP(4)));
                if (has_flow) {
                    dc.SetFont(Label::Body_9);
                    const wxString flow = short_text(dc, nozzle.flow, text_w);
                    const wxSize fs = dc.GetTextExtent(flow);
                    dc.SetTextForeground(pal.muted);
                    dc.DrawText(flow, r.x + (r.width - fs.x) / 2, r.y + FromDIP(35));
                }
            }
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
        for (std::size_t ni = 0; ni < g.nozzles.size() && ni < m_model.nozzles.size(); ++ni) {
            if (g.nozzles[ni].Contains(pt)) {
                if (m_model.nozzles[ni].tool >= 0)
                    select_tool(m_model.nozzles[ni].tool);
                return;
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
    ScalableBitmap    m_unit_badge;
    ScalableBitmap    m_single_badge;
    ScalableBitmap    m_ext_badge;
    std::vector<ScalableBitmap> m_humidity_level_light;
    std::vector<ScalableBitmap> m_humidity_level_dark;
    std::vector<ScalableBitmap> m_humidity_no_num_light;
    std::vector<ScalableBitmap> m_humidity_no_num_dark;
    ScalableBitmap    m_sun_icon;
    ScalableBitmap    m_drying_icon;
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
    static constexpr int    kIconScale = 4;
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
    m_canvas->SelectCurrentTool();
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
