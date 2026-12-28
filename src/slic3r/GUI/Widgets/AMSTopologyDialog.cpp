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
#include <slic3r/GUI/Widgets/ConnectionLines.hpp>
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
    int                 label_y{0};
    int                 count_y{0};
    wxString            label_shown;
    wxString            count_text;
    bool                has_rack{false};
    wxRect              rack;
    std::vector<wxRect> nozzles;
    std::vector<int>    nozzle_indices;  // indices into AMSTopologyModel::nozzles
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
    int toolW{0};
    int toolH{0};
    int toolGap{0};
    int toolPadY{0};
    int toolIcon{0};
    int toolGapY{0};
    int holderW{0};
    int holderH{0};
    int holderGap{0};
    int nozzleW{0};
    int nozzleH{0};
    int nozzleGap{0};
    int wireGap{0};
};

struct Geom
{
    int W{0};
    int H{0};
    int units_x{0};
    int units_heading_y{0};
    int tools_x{0};
    int tools_y{0};
    int wire_y_top{0};
    Metrics metrics;
    std::vector<UnitGeom> units;
    std::vector<wxRect>   holders;
    std::vector<int>      holder_external; // indices into AMSTopologyModel::externals
    std::vector<ToolGeom> tools;
    std::vector<wxRect>   loose_holders;
    std::vector<int>      loose_external;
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
    while (end < unit.lanes.size() && unit.lanes[end].tools == unit.lanes[start].tools &&
           unit.lanes[end].nozzle == unit.lanes[start].nozzle)
        ++end;
    return end;
}

bool unit_has_humidity(const AMSTopologyUnit& unit)
{
    return unit.has_humidity && unit.humidity_display_idx >= 1 && unit.humidity_display_idx <= 5;
}

wxString unit_dryer_text(const AMSTopologyUnit& unit)
{
    return unit.dryer ? _L_CONTEXT("dryer", "AMS unit feature") : wxString();
}

wxString unit_state_text(const AMSTopologyUnit& unit)
{
    if (!unit.present)
        return _L("not connected");
    if (!unit.has_topology && !unit_has_humidity(unit) && unit_dryer_text(unit).empty())
        return _L("no topology");
    return {};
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
        m_unit_badge = ScalableBitmap(this, "ams_unit_badge", 24 * kIconScale);
        m_single_badge = ScalableBitmap(this, "ams_single_badge", 24 * kIconScale);
        m_ext_badge = ScalableBitmap(this, "external_spool_badge", 24 * kIconScale);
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

    struct LegendRow
    {
        wxString label;
        wxColour colour;
        bool     dotted{false};
        int      width{0};
        bool     dot{false};
    };

    struct LegendLayout
    {
        int pad{0};
        int sample_w{0};
        int sample_gap{0};
        int row_gap{0};
        int heading_gap{0};
        int heading_h{0};
        int row_h{0};
        int box_w{0};
        int box_h{0};
        int margin{0};
    };

    std::vector<LegendRow> legend_rows(const Palette& pal) const
    {
        return {
            // TRN Legend row: a solid wire means the source feeds the tool.
            { _L("Feeds the tool"), pal.wire, false, FromDIP(2) },
            // TRN Legend row: a dotted wire means the source is absent, unrouted, or an unloaded holder.
            { _L("Absent, unrouted, or unloaded holder"), pal.wire, true, FromDIP(2) },
            // TRN Legend row: a thick accent wire marks the selected route.
            { _L("Selected route"), pal.accent, false, FromDIP(4) },
            // TRN Legend row: the accent dot on a toolhead card marks the current tool.
            { _L("Current tool"), pal.accent, false, 0, true },
        };
    }

    LegendLayout legend_layout(wxDC& dc, const std::vector<LegendRow>& rows) const
    {
        LegendLayout l;
        l.pad = FromDIP(14);
        l.sample_w = FromDIP(44);
        l.sample_gap = FromDIP(14);
        l.row_gap = FromDIP(8);
        l.heading_gap = FromDIP(8);
        l.margin = FromDIP(16);
        dc.SetFont(Label::Head_13);
        const wxSize heading = dc.GetTextExtent(_L("Legend"));
        l.heading_h = heading.y;
        int text_w = 0;
        dc.SetFont(Label::Body_12);
        for (const LegendRow& row : rows) {
            const wxSize extent = dc.GetTextExtent(row.label);
            text_w = std::max(text_w, extent.x);
            l.row_h = std::max(l.row_h, extent.y);
        }
        l.box_w = l.pad * 2 + std::max(l.sample_w + l.sample_gap + text_w, heading.x);
        l.box_h = l.pad * 2 + l.heading_h + l.heading_gap +
                  static_cast<int>(rows.size()) * l.row_h + (static_cast<int>(rows.size()) - 1) * l.row_gap;
        return l;
    }

    void draw_legend(wxDC& dc, const Palette& pal) const
    {
        dc.SetUserScale(1.0, 1.0);
        dc.SetDeviceOrigin(0, 0);

        const std::vector<LegendRow> rows = legend_rows(pal);
        const LegendLayout l = legend_layout(dc, rows);
        const wxRect box(l.margin, l.margin, l.box_w, l.box_h);

        dc.SetPen(wxPen(pal.border, FromDIP(1)));
        dc.SetBrush(wxBrush(pal.card_bg));
        dc.DrawRoundedRectangle(box, FromDIP(6));
        dc.SetFont(Label::Head_13);
        dc.SetTextForeground(pal.text);
        dc.DrawText(_L("Legend"), box.x + l.pad, box.y + l.pad);

        int y = box.y + l.pad + l.heading_h + l.heading_gap;
        dc.SetFont(Label::Body_12);
        dc.SetTextForeground(pal.text);
        for (const LegendRow& row : rows) {
            const int line_y = y + l.row_h / 2;
            if (row.dot) {
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(row.colour));
                dc.DrawCircle(box.x + l.pad + l.sample_w / 2, line_y, FromDIP(4));
            } else {
                dc.SetPen(wxPen(row.colour, row.width, row.dotted ? wxPENSTYLE_DOT : wxPENSTYLE_SOLID));
                dc.DrawLine(box.x + l.pad, line_y, box.x + l.pad + l.sample_w, line_y);
            }
            const wxSize extent = dc.GetTextExtent(row.label);
            dc.DrawText(row.label, box.x + l.pad + l.sample_w + l.sample_gap, y + (l.row_h - extent.y) / 2);
            y += l.row_h + l.row_gap;
        }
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

    int humidity_pill_width(int hum_w, int num_w, int pct_w, bool has_raw, int sun_w, bool has_dry) const
    {
        int content_w = hum_w;
        if (has_raw)
            content_w += FromDIP(3) + num_w + FromDIP(1) + pct_w;
        if (has_dry)
            content_w += FromDIP(6) + FromDIP(1) + FromDIP(6) + sun_w;
        return content_w + FromDIP(7) * 2;
    }

    void draw_humidity_pill(wxDC& dc, const AMSTopologyUnit& unit, int center_x, int y, const Palette& pal, bool dark) const
    {
        if (!unit_has_humidity(unit))
            return;
        const int idx = unit.humidity_display_idx;
        const bool has_raw = unit.humidity_raw >= 0;
        const bool has_dry = unit.support_drying || unit.dryer;
        const int h = FromDIP(24);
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
        const int w = humidity_pill_width(hum_size.x, num_size.x, pct_size.x, has_raw, sun_size.x, has_dry);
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

    int humidity_pill_width(wxDC& dc, const AMSTopologyUnit& unit) const
    {
        if (!unit_has_humidity(unit))
            return 0;
        const bool has_raw = unit.humidity_raw >= 0;
        const bool has_dry = unit.support_drying || unit.dryer;
        const std::vector<ScalableBitmap>& hum_icons = has_raw ? m_humidity_no_num_light : m_humidity_level_light;
        if (unit.humidity_display_idx - 1 >= static_cast<int>(hum_icons.size()))
            return 0;
        const wxSize hum_size = logical_bmp_size(hum_icons[static_cast<std::size_t>(unit.humidity_display_idx - 1)]);
        const wxSize sun_size = logical_bmp_size(unit.left_dry_time > 0 ? m_drying_icon : m_sun_icon);
        wxSize num_size, pct_size;
        if (has_raw) {
            dc.SetFont(Label::Body_12);
            num_size = dc.GetTextExtent(wxString::Format("%d", unit.humidity_raw));
            dc.SetFont(Label::Body_10);
            pct_size = dc.GetTextExtent(_L("%"));
        }
        return humidity_pill_width(hum_size.x, num_size.x, pct_size.x, has_raw, sun_size.x, has_dry);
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

    int tool_lane_count(int tool_id) const
    {
        int count = 0;
        for (const AMSTopologyUnit& unit : m_model.units)
            for (const AMSTopologyLane& lane : unit.lanes)
                if (std::find(lane.tools.begin(), lane.tools.end(), tool_id) != lane.tools.end())
                    ++count;
        return count;
    }

    std::vector<int> nozzles_for_tool(int tool_id) const
    {
        std::vector<int> out;
        for (int i = 0; i < static_cast<int>(m_model.nozzles.size()); ++i)
            if (m_model.nozzles[static_cast<std::size_t>(i)].tool == tool_id)
                out.push_back(i);
        return out;
    }

    int wire_source_count() const
    {
        if (m_model.tools.empty())
            return 0;
        int count = static_cast<int>(attached_external_indices().size());
        for (const AMSTopologyUnit& unit : m_model.units) {
            for (std::size_t i = 0; i < unit.lanes.size(); i = lane_group_end(unit, i)) {
                const std::vector<int>& tools = unit.lanes[i].tools;
                if (std::any_of(tools.begin(), tools.end(), [this](int tool_id) { return tool_index(tool_id) >= 0; }))
                    ++count;
            }
        }
        return count;
    }

    std::vector<int> attached_external_indices() const
    {
        std::vector<int> out;
        for (int i = 0; i < static_cast<int>(m_model.externals.size()); ++i) {
            const AMSTopologyExternal& ext = m_model.externals[static_cast<std::size_t>(i)];
            if (ext.tool >= 0 && m_model.tool(ext.tool) != nullptr)
                out.push_back(i);
        }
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

    const ScalableBitmap& unit_badge(const AMSTopologyUnit& unit) const
    {
        return unit.lanes.size() <= 1 ? m_single_badge : m_unit_badge;
    }

    Metrics metrics() const
    {
        Metrics m;
        m.pad = FromDIP(14);
        m.headingH = FromDIP(20);
        m.headingGap = FromDIP(6);
        m.unitPad = FromDIP(6);
        m.headerH = FromDIP(26);
        m.headerPadX = FromDIP(6);
        m.badgeSize = FromDIP(24);
        m.statusH = FromDIP(24);
        m.statusGap = FromDIP(2);
        m.laneW = FromDIP(46);
        m.laneH = FromDIP(64);
        m.laneGap = FromDIP(6);
        m.slotGap = FromDIP(2);
        m.slotH = FromDIP(14);
        m.footerGap = FromDIP(2);
        m.footerH = FromDIP(15);
        m.footerBottom = FromDIP(6);
        m.cardH = m.unitPad + m.headerH + m.statusH + m.statusGap + m.laneH + m.slotGap + m.slotH +
                  m.footerGap + m.footerH + m.footerBottom;
        m.unitGap = FromDIP(10);
        m.toolW = FromDIP(56);
        m.toolH = FromDIP(96);
        m.toolGap = FromDIP(6);
        m.toolPadY = FromDIP(6);
        m.toolIcon = FromDIP(40);
        m.toolGapY = FromDIP(2);
        m.holderW = m.laneW + FromDIP(16);
        m.holderH = FromDIP(6) + m.badgeSize + FromDIP(2) + FromDIP(16) + FromDIP(4) + m.laneH + FromDIP(4);
        m.holderGap = FromDIP(4);
        m.nozzleW = FromDIP(60);
        m.nozzleH = FromDIP(50);
        m.nozzleGap = FromDIP(4);
        m.wireGap = FromDIP(std::clamp(40 + wire_source_count() * 12, 56, 200));
        return m;
    }

    Geom compute_geometry() const
    {
        Geom g;
        g.metrics = metrics();
        Metrics& m = g.metrics;
        const std::vector<int> attached = attached_external_indices();
        const std::vector<int> loose = loose_external_indices();

        const wxSize natural_icon = logical_bmp_size(m_toolhead_icon);
        int icon_w = m.toolIcon;
        int icon_h = m.toolIcon;
        if (natural_icon.x > 0 && natural_icon.y > 0) {
            const double scale = std::min(static_cast<double>(m.toolIcon) / natural_icon.x,
                                          static_cast<double>(m.toolIcon) / natural_icon.y);
            icon_w = std::max(1, static_cast<int>(std::lround(natural_icon.x * scale)));
            icon_h = std::max(1, static_cast<int>(std::lround(natural_icon.y * scale)));
        }

        wxBitmap measure_bmp(1, 1);
        wxMemoryDC measure(measure_bmp);
        const LegendLayout legend = legend_layout(measure, legend_rows(make_palette(wxGetApp().dark_mode())));
        const int legend_top_reserved = static_cast<int>(
            std::ceil((legend.margin + legend.box_h + FromDIP(12)) / m_zoom));
        measure.SetFont(Label::Head_13);
        int max_label_w = 0;
        int label_h = measure.GetTextExtent("T1").y;
        for (const AMSTopologyTool& t : m_model.tools) {
            const wxString label = t.label.empty() ? MachineObject::tool_display_name(t.id) : t.label;
            const wxSize extent = measure.GetTextExtent(label);
            max_label_w = std::max(max_label_w, extent.x);
            label_h = std::max(label_h, extent.y);
        }
        measure.SetFont(Label::Body_12);
        const int count_h = measure.GetTextExtent("0").y;
        int max_count_w = 0;
        for (const AMSTopologyTool& t : m_model.tools)
            max_count_w = std::max(max_count_w, measure.GetTextExtent(wxString::Format("%d", tool_lane_count(t.id))).x);
        m.toolW = std::max({FromDIP(48), icon_w + FromDIP(12), max_label_w + FromDIP(14), max_count_w + FromDIP(14)});
        m.toolH = m.toolPadY * 2 + icon_h + m.toolGapY + label_h + m.toolGapY + count_h;

        auto unit_width = [&](const AMSTopologyUnit& u) {
            const int lanes = std::max(1, static_cast<int>(u.lanes.size()));
            const int strip_w = lanes * m.laneW + std::max(0, lanes - 1) * m.laneGap + FromDIP(20);
            wxString head = u.label;
            if (!u.name.empty()) {
                if (!head.empty())
                    head += " · ";
                head += u.name;
            }
            measure.SetFont(Label::Body_12);
            const ScalableBitmap& badge = unit_badge(u);
            const bool has_badge = badge.bmp().IsOk();
            const wxSize badge_size = has_badge ? logical_bmp_size(badge) : wxSize(0, 0);
            const int header_w = m.headerPadX * 2 + (has_badge ? badge_size.x + FromDIP(6) : 0) +
                                 measure.GetTextExtent(head).x;
            const wxString state = unit_state_text(u);
            const wxString dryer = unit_dryer_text(u);
            int status_w = 0;
            if (!state.empty()) {
                measure.SetFont(Label::Body_10);
                status_w = measure.GetTextExtent(state).x + FromDIP(12);
            } else if (unit_has_humidity(u)) {
                status_w = humidity_pill_width(measure, u);
            } else if (!dryer.empty()) {
                measure.SetFont(Label::Body_10);
                status_w = measure.GetTextExtent(dryer).x + FromDIP(12);
            }
            return std::max({strip_w, header_w, status_w, FromDIP(96)});
        };
        int unitsW = 0;
        for (const auto& u : m_model.units)
            unitsW += unit_width(u);
        if (!m_model.units.empty())
            unitsW += (static_cast<int>(m_model.units.size()) - 1) * m.unitGap;

        auto holder_row_width = [&](int count) {
            return count > 0 ? count * m.holderW + (count - 1) * m.holderGap : 0;
        };
        const int rack_pad = FromDIP(6);
        const int rack_gap = FromDIP(6);
        auto nozzle_row_width = [&](int count) {
            return count > 0 ? count * m.nozzleW + (count - 1) * m.nozzleGap : 0;
        };
        auto target_width = [&](const AMSTopologyTool& t) {
            const int nozzles = static_cast<int>(nozzles_for_tool(t.id).size());
            if (nozzles > 0)
                return rack_pad * 2 + m.toolW + rack_gap + nozzle_row_width(nozzles);
            return m.toolW;
        };
        int toolsW = 0;
        for (const auto& t : m_model.tools)
            toolsW += target_width(t);
        if (!m_model.tools.empty())
            toolsW += (static_cast<int>(m_model.tools.size()) - 1) * m.toolGap;
        const int holdersW = holder_row_width(static_cast<int>(attached.size()));
        const int looseW = holder_row_width(static_cast<int>(loose.size()));

        const bool has_units = !m_model.units.empty();
        const bool has_holders = !attached.empty();
        const bool has_sources = has_units || has_holders;
        const bool has_tools = !m_model.tools.empty();
        const bool has_loose = !loose.empty();
        const int sourcesW = unitsW + (has_units && has_holders ? m.unitGap : 0) + holdersW;

        const int baseClientW = std::max(1, static_cast<int>(std::floor(GetClientSize().x / m_zoom)));
        const int baseClientH = std::max(1, static_cast<int>(std::floor(GetClientSize().y / m_zoom)));
        const int minBaseW = static_cast<int>(std::ceil(FromDIP(640) / m_zoom));
        const int clientW = std::max(baseClientW, minBaseW);
        g.W = std::max(clientW, std::max({sourcesW, toolsW, looseW}) + m.pad * 2);

        const bool has_racks = std::any_of(m_model.tools.begin(), m_model.tools.end(),
                                           [&](const AMSTopologyTool& t) { return !nozzles_for_tool(t.id).empty(); });
        const int rack_h = m.toolH + rack_pad * 2;
        const int rowH = std::max(m.toolH, has_racks ? rack_h : 0);
        const int sourceRowH = std::max(has_units ? m.cardH : 0, has_holders ? m.holderH : 0);
        int blockH = 0;
        if (has_units)
            blockH += m.headingH + m.headingGap;
        if (has_sources) {
            blockH += sourceRowH;
            if (has_tools)
                blockH += m.wireGap;
        }
        if (has_tools)
            blockH += rowH;
        if (has_loose)
            blockH += FromDIP(14) + m.holderH + FromDIP(4);
        int y = std::max({m.pad, (baseClientH - blockH) / 2, legend_top_reserved});

        if (has_units) {
            g.units_heading_y = y;
            y += m.headingH + m.headingGap;
        }
        if (has_sources) {
            const int source_y = y;
            const int source_x = std::max(m.pad, (g.W - sourcesW) / 2);
            g.units_x = source_x;
            if (has_units) {
                const int unit_y = source_y + sourceRowH - m.cardH;
                int x = source_x;
                for (const auto& u : m_model.units) {
                    const int w = unit_width(u);
                    UnitGeom ug;
                    ug.card = wxRect(x, unit_y, w, m.cardH);
                    const int lanes = static_cast<int>(u.lanes.size());
                    const int laneY = unit_y + m.unitPad + m.headerH + m.statusH + m.statusGap;
                    ug.lanes.reserve(u.lanes.size());
                    const int stripW = lanes * m.laneW + std::max(0, lanes - 1) * m.laneGap;
                    const int stripX = x + (w - stripW) / 2;
                    for (int i = 0; i < lanes; ++i)
                        ug.lanes.emplace_back(stripX + i * (m.laneW + m.laneGap), laneY, m.laneW, m.laneH);
                    g.units.push_back(std::move(ug));
                    x += w + m.unitGap;
                }
            }
            g.wire_y_top = source_y + sourceRowH;
            if (has_holders) {
                const int holder_y = source_y + sourceRowH - m.holderH;
                int hx = source_x + (has_units ? unitsW + m.unitGap : 0);
                for (const int ext_idx : attached) {
                    g.holders.emplace_back(hx, holder_y, m.holderW, m.holderH);
                    g.holder_external.push_back(ext_idx);
                    hx += m.holderW + m.holderGap;
                }
            }
            y += sourceRowH;
        }

        if (has_tools) {
            if (has_sources)
                y += m.wireGap;
            g.tools_y = y;
            g.tools_x = std::max(m.pad, (g.W - toolsW) / 2);
            int tx = g.tools_x;
            for (const auto& t : m_model.tools) {
                ToolGeom tg;
                const int content_x = tx;
                const std::vector<int> nozzle_ids = nozzles_for_tool(t.id);
                int tool_x = content_x;
                int tile_y = y + (rowH - m.toolH) / 2;
                if (!nozzle_ids.empty()) {
                    const int rack_y = y + (rowH - rack_h) / 2;
                    tg.has_rack = true;
                    tg.rack = wxRect(content_x, rack_y, target_width(t), rack_h);
                    tool_x = content_x + rack_pad;
                    tile_y = rack_y + rack_pad;
                }
                tg.tile = wxRect(tool_x, tile_y, m.toolW, m.toolH);
                for (std::size_t ni = 0; ni < nozzle_ids.size(); ++ni) {
                    const int nx = tool_x + m.toolW + rack_gap + static_cast<int>(ni) * (m.nozzleW + m.nozzleGap);
                    const int ny = tile_y + (m.toolH - m.nozzleH) / 2;
                    tg.nozzles.emplace_back(nx, ny, m.nozzleW, m.nozzleH);
                    tg.nozzle_indices.push_back(nozzle_ids[ni]);
                }
                const wxString label = t.label.empty() ? MachineObject::tool_display_name(t.id) : t.label;
                measure.SetFont(Label::Head_13);
                tg.label_shown = short_text(measure, label, std::max(FromDIP(4), m.toolW - FromDIP(8)));
                const int shown_w = measure.GetTextExtent(tg.label_shown).x;
                tg.count_text = wxString::Format("%d", tool_lane_count(t.id));
                const int layout_top = tile_y + m.toolPadY;
                tg.icon = wxRect(tool_x + (m.toolW - icon_w) / 2, layout_top, icon_w, icon_h);
                tg.label_y = tg.icon.y + icon_h + m.toolGapY;
                tg.count_y = tg.label_y + label_h + m.toolGapY;
                tg.label_x = tool_x + (m.toolW - shown_w) / 2;
                g.tools.push_back(std::move(tg));
                tx += target_width(t) + m.toolGap;
            }
            y += rowH;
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
        std::vector<ConnectionLine> lines;
        int wire_bottom = 0;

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
                const int source_x = count_x > 0 ? sum_x / count_x : ug.card.x + ug.card.width / 2;
                const bool selected_group = m_sel_kind == SelKind::Lane && m_sel_unit == static_cast<int>(ui) &&
                                            m_sel_lane >= static_cast<int>(i) && m_sel_lane < static_cast<int>(j);
                for (const int tool_id : unit.lanes[i].tools) {
                    const int ti = tool_index(tool_id);
                    if (ti < 0 || ti >= static_cast<int>(g.tools.size()))
                        continue;
                    const ToolGeom& tg = g.tools[static_cast<std::size_t>(ti)];
                    const bool selected_line = selected_group && (m_sel_tool < 0 || m_sel_tool == tool_id);
                    const bool target_selected = m_sel_kind == SelKind::Tool && m_sel_tool == tool_id;
                    const bool sibling_line = m_sel_kind == SelKind::Lane && m_sel_tool == tool_id && !selected_line;
                    wxColour base = pal.wire;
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
                                base = can_colour(lane.can);
                                if (!dark && base.GetLuminance() > 0.9)
                                    base = AMS_CONTROL_GRAY500;
                                loaded_here = true;
                            }
                            break;
                        }
                    }
                    const wxRect* target_rect = &tg.tile;
                    int target_id = tool_id;
                    const int lane_nozzle = unit.lanes[i].nozzle;
                    if (lane_nozzle >= 0) {
                        for (std::size_t ni = 0; ni < tg.nozzles.size() && ni < tg.nozzle_indices.size(); ++ni) {
                            const int nozzle_idx = tg.nozzle_indices[ni];
                            if (nozzle_idx < 0 || nozzle_idx >= static_cast<int>(m_model.nozzles.size()))
                                continue;
                            const AMSTopologyNozzle& nozzle = m_model.nozzles[static_cast<std::size_t>(nozzle_idx)];
                            if (nozzle.tool == tool_id && nozzle.addr_id == lane_nozzle) {
                                target_rect = &tg.nozzles[ni];
                                target_id = -1 - nozzle_idx;
                                break;
                            }
                        }
                    }
                    const int target_inset = FromDIP(target_rect == &tg.tile ? 8 : 6);
                    const bool emphasised = selected_line || target_selected;
                    ConnectionLine line;
                    line.source_x = source_x;
                    line.target_id = target_id;
                    line.target_left = target_rect->x + target_inset;
                    line.target_right = target_rect->GetRight() - target_inset;
                    line.target_y = target_rect->y;
                    if (line.target_right < line.target_left)
                        line.target_right = line.target_left;
                    line.color = emphasised ? pal.accent : route_colour(tool_id, base);
                    line.width = FromDIP(emphasised || sibling_line ? 4 : 2);
                    line.dashed = !loaded_here && (!unit.present ||
                                    (unit.feeds.size() > 1 && unit.routed_tool && *unit.routed_tool != tool_id));
                    line.in_front = emphasised;
                    lines.push_back(line);
                    if (lines.size() == 1 || target_rect->y < wire_bottom)
                        wire_bottom = target_rect->y;
                }
                i = j;
            }
        }

        // External spool holders are sources too, so they sit in the top row and connect down to
        // their tool like a unit lane.
        for (std::size_t hi = 0; hi < g.holders.size() && hi < g.holder_external.size(); ++hi) {
            const int ext_idx = g.holder_external[hi];
            if (ext_idx < 0 || ext_idx >= static_cast<int>(m_model.externals.size()))
                continue;
            const AMSTopologyExternal& ext = m_model.externals[static_cast<std::size_t>(ext_idx)];
            const int ti = tool_index(ext.tool);
            if (ti < 0 || ti >= static_cast<int>(m_model.tools.size()) || ti >= static_cast<int>(g.tools.size()))
                continue;
            const AMSTopologyTool& tool = m_model.tools[static_cast<std::size_t>(ti)];
            const ToolGeom& tg = g.tools[static_cast<std::size_t>(ti)];
            const bool selected_ext = m_sel_kind == SelKind::External && m_sel_external == ext.ams_id;
            const bool target_selected = m_sel_kind == SelKind::Tool && m_sel_tool == tool.id;
            const bool sibling_line = m_sel_kind == SelKind::Lane && m_sel_tool == tool.id;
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
            const bool emphasised = selected_ext || target_selected;
            const int inset = FromDIP(8);
            ConnectionLine line;
            line.source_x = g.holders[hi].x + g.holders[hi].width / 2;
            line.target_id = tool.id;
            line.target_left = tg.tile.x + inset;
            line.target_right = tg.tile.GetRight() - inset;
            if (line.target_right < line.target_left)
                line.target_right = line.target_left;
            line.target_y = tg.tile.y;
            line.color = emphasised ? pal.accent : route_colour(tool.id, base);
            line.width = FromDIP(emphasised || sibling_line ? 4 : 2);
            line.dashed = !(active || emphasised);
            line.in_front = emphasised;
            lines.push_back(line);
            if (lines.size() == 1 || tg.tile.y < wire_bottom)
                wire_bottom = tg.tile.y;
        }

        if (!lines.empty()) {
            const int top = g.wire_y_top;
            const int bottom = std::max(top + 1, std::min(wire_bottom, g.tools_y));
            draw_connection_lines(dc, lines, top, bottom, FromDIP(12));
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
            const ScalableBitmap& badge = unit_badge(unit);
            int text_x = ug.card.x + m.headerPadX;
            if (badge.bmp().IsOk()) {
                const wxSize badge_size = logical_bmp_size(badge);
                draw_icon(dc, badge, wxRect(text_x, header_top + (m.headerH - badge_size.y) / 2, badge_size.x, badge_size.y));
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
            head = short_text(dc, head, std::max(0, ug.card.x + ug.card.width - m.headerPadX - text_x));
            const wxSize head_size = dc.GetTextExtent(head);
            dc.DrawText(head, text_x, header_top + (m.headerH - head_size.y) / 2);

            const wxString state = unit_state_text(unit);
            const wxString dryer = unit_dryer_text(unit);
            const int center_x = ug.card.x + ug.card.width / 2;
            const int row_y = header_top + m.headerH;
            if (!state.empty()) {
                draw_pill(dc, state, center_x, row_y + (m.statusH - FromDIP(20)) / 2, pal.muted, pal, FromDIP(20));
            } else if (unit_has_humidity(unit)) {
                draw_humidity_pill(dc, unit, center_x, row_y + (m.statusH - FromDIP(24)) / 2, pal, dark);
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
                const wxString shown_label = short_text(dc, label, r.width);
                const wxSize ls = dc.GetTextExtent(shown_label);
                dc.DrawText(shown_label, r.x + (r.width - ls.x) / 2, r.GetBottom() + m.slotGap);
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

        // Compact tool cells; external holder cards live in the source row above them.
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
        const auto draw_nozzle = [&](const wxRect& r, const AMSTopologyNozzle& nozzle) {
            dc.SetPen(wxPen(nozzle.mounted ? pal.accent : (nozzle.installed ? pal.border : pal.muted),
                            nozzle.mounted ? FromDIP(2) : FromDIP(1),
                            nozzle.installed ? wxPENSTYLE_SOLID : wxPENSTYLE_SHORT_DASH));
            dc.SetBrush(wxBrush(pal.tile_bg));
            dc.DrawRoundedRectangle(r, FromDIP(6));

            dc.SetFont(Label::Body_10);
            dc.SetTextForeground(nozzle.mounted ? pal.accent : pal.text);
            const wxString num = wxString::Format("%d", nozzle.addr_id + 1);
            dc.DrawText(num, r.x + FromDIP(5), r.y + FromDIP(3));
            if (nozzle.mounted) {
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(pal.accent));
                dc.DrawCircle(r.GetRight() - FromDIP(7), r.y + FromDIP(8), FromDIP(3));
            }
            const int text_w = std::max(FromDIP(4), r.width - FromDIP(8));
            const bool has_flow = nozzle.installed && !nozzle.flow.empty();
            const wxString primary = !nozzle.installed ? _L("Empty") : (nozzle.diameter.empty() ? wxString("--") : nozzle.diameter);
            const wxString shown = short_text(dc, primary, text_w);
            const wxSize ps = dc.GetTextExtent(shown);
            dc.SetTextForeground(nozzle.installed ? pal.text : pal.muted);
            dc.DrawText(shown, r.x + (r.width - ps.x) / 2, r.y + (has_flow ? FromDIP(17) : (r.height - ps.y) / 2 + FromDIP(3)));
            if (has_flow) {
                dc.SetFont(Label::Body_9);
                const wxString flow = short_text(dc, nozzle.flow, text_w);
                const wxSize fs = dc.GetTextExtent(flow);
                dc.SetTextForeground(pal.muted);
                dc.DrawText(flow, r.x + (r.width - fs.x) / 2, r.y + FromDIP(31));
            }
        };
        for (std::size_t ti = 0; ti < m_model.tools.size() && ti < g.tools.size(); ++ti) {
            const auto& tool = m_model.tools[ti];
            const auto& tg = g.tools[ti];
            const bool selected = m_sel_kind != SelKind::None && m_sel_tool == tool.id;
            const bool active = selected || tool.current;
            if (tg.has_rack) {
                dc.SetPen(wxPen(pal.border, FromDIP(1)));
                dc.SetBrush(*wxTRANSPARENT_BRUSH);
                dc.DrawRoundedRectangle(tg.rack, FromDIP(8));
            }
            dc.SetPen(wxPen(selected ? pal.accent : pal.border, selected ? FromDIP(2) : FromDIP(1)));
            dc.SetBrush(wxBrush(pal.card_bg));
            dc.DrawRoundedRectangle(tg.tile, FromDIP(6));
            if (m_toolhead_icon.bmp().IsOk())
                draw_icon(dc, m_toolhead_icon, tg.icon);
            dc.SetFont(Label::Head_13);
            dc.SetTextForeground(active ? pal.accent : pal.text);
            dc.DrawText(tg.label_shown, tg.label_x, tg.label_y);
            dc.SetFont(Label::Body_12);
            dc.SetTextForeground(active ? pal.accent : pal.muted);
            const wxSize count_size = dc.GetTextExtent(tg.count_text);
            dc.DrawText(tg.count_text, tg.tile.x + (tg.tile.width - count_size.x) / 2, tg.count_y);
            if (tool.current) {
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(pal.accent));
                dc.DrawCircle(tg.tile.GetRight() - FromDIP(8), tg.tile.y + FromDIP(8), FromDIP(2));
            }
            for (std::size_t ni = 0; ni < tg.nozzles.size() && ni < tg.nozzle_indices.size(); ++ni) {
                const int nozzle_idx = tg.nozzle_indices[ni];
                if (nozzle_idx >= 0 && nozzle_idx < static_cast<int>(m_model.nozzles.size()))
                    draw_nozzle(tg.nozzles[ni], m_model.nozzles[static_cast<std::size_t>(nozzle_idx)]);
            }
        }
        for (std::size_t hi = 0; hi < g.holders.size() && hi < g.holder_external.size(); ++hi)
            draw_holder(g.holders[hi], g.holder_external[hi]);
        for (std::size_t hi = 0; hi < g.loose_holders.size() && hi < g.loose_external.size(); ++hi)
            draw_holder(g.loose_holders[hi], g.loose_external[hi]);

        if (!m_model.units.empty())
            draw_section_heading(dc, _L("Filament units"), g.units_x, g.units_heading_y, pal);
        draw_legend(dc, pal);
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
            for (std::size_t ni = 0; ni < tg.nozzles.size() && ni < tg.nozzle_indices.size(); ++ni) {
                if (tg.nozzles[ni].Contains(pt)) {
                    const int nozzle_idx = tg.nozzle_indices[ni];
                    if (nozzle_idx >= 0 && nozzle_idx < static_cast<int>(m_model.nozzles.size()) &&
                        m_model.nozzles[static_cast<std::size_t>(nozzle_idx)].tool >= 0)
                        select_tool(m_model.nozzles[static_cast<std::size_t>(nozzle_idx)].tool);
                    else
                        select_tool(tool.id);
                    return;
                }
            }
            if (tg.tile.Contains(pt) || (tg.has_rack && tg.rack.Contains(pt))) {
                select_tool(tool.id);
                return;
            }
        }
        for (std::size_t hi = 0; hi < g.holders.size() && hi < g.holder_external.size(); ++hi) {
            if (g.holders[hi].Contains(pt)) {
                select_external(g.holder_external[hi]);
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
    m_summary = new wxStaticText(this, wxID_ANY, _L("Select a lane, tool or spool holder to inspect it."),
                                 wxDefaultPosition, wxDefaultSize, wxALIGN_CENTRE_HORIZONTAL | wxST_NO_AUTORESIZE | wxST_ELLIPSIZE_END);
    m_summary->SetMinSize(wxSize(FromDIP(40), FromDIP(20)));

    auto* show = new wxButton(this, wxID_OK, _L("Show in panel"));
    auto* close = new wxButton(this, wxID_CANCEL, _L("Close"));
    m_show_button = show;
    show->Disable();
    show->Bind(wxEVT_BUTTON, &AMSTopologyDialog::on_show_in_panel, this);
    close->Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) { EndModal(wxID_CANCEL); });

    auto* footer = new wxBoxSizer(wxHORIZONTAL);
    footer->AddStretchSpacer();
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
    toolbar->Add(hint, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
    toolbar->Add(m_summary, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(10));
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
    if (m_summary) {
        m_summary->SetLabel(summary);
        m_summary->SetToolTip(summary);
    }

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
