#include "slic3r/GUI/CAD/CadmpegImport.hpp"
#include "slic3r/GUI/CAD/DesignPanel.hpp"
#include <iterator>
#include <libslic3r/CAD/Quotes.hpp>
#include <BRepAdaptor_Surface.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRep_Tool.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Vertex.hxx>
#include "libslic3r_version.h"
#include "slic3r/GUI/CAD/DesignCanvas.hpp"
#include "slic3r/GUI/CAD/DesignSketchTool.hpp"
#include "slic3r/GUI/CAD/DesignTextDialog.hpp"           // Text: font, height, live outline
#include "slic3r/GUI/CAD/DesignCardModel.hpp"
#include "slic3r/GUI/CAD/DesignRowList.hpp"              // Feature tree and Bodies rows with their own actions
#include "slic3r/GUI/CAD/DesignRibbonTable.hpp"
#include "slic3r/GUI/CAD/DesignOffer.hpp"                // generated offer table — see scripts/CAD/tool_atlas.json
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/Mcp/McpToolsDesign.hpp"                // cad_body_vertices: a vertex id as body_describe numbers it
#include "slic3r/GUI/SyntheticInput.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"   // face_by_index for face-extrude gizmo anchor
#include "libslic3r/AppConfig.hpp"        // design_* view preferences
#include "libslic3r/TriangleMesh.hpp"     // mesh import: STL/OBJ -> indexed_triangle_set
#include "libslic3r/Format/OBJ.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"   // put_other_changes: mark the project dirty outside the undo stack

#include <TopoDS_Face.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Shape.hxx>
#include <Eigen/Geometry>
#include <TopAbs_Orientation.hxx>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/filesystem/path.hpp>
#include <chrono>
#include <optional>
#include <boost/filesystem/operations.hpp>
#include <libslic3r/Utils.hpp>
#include <boost/log/trivial.hpp>          // the offer/atlas join check reports on the log
#include <wx/aui/framemanager.h>
#include <wx/longlong.h>
#include <wx/stopwatch.h>

#include <cassert>
#include <cstdarg>                        // offer_trace: the offer menu's items on stderr under ORCA_CAD_KEYTRACE
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/Quotes.hpp"
#include "libslic3r/Point.hpp"
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include <map>
#include <math.h>
#include <optional>
#include <set>
#include <wx/accel.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/chartype.h>
#include <vector>
#include <wx/scrolwin.h>
#include <wx/anybutton.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <utility>
#include <wx/listbase.h>
#include <wx/busycursor.h>
#include <wx/colourdata.h>
#include "slic3r/GUI/CAD/DesignInteraction.hpp"
#include <wx/sizer.h>
#include <wx/button.h>
#include <wx/spinbutt.h>
#include <wx/stattext.h>
#include <wx/checkbox.h>
#include <wx/checklst.h>
#include <wx/spinctrl.h>
#include <wx/listctrl.h>
#include <wx/string.h>
#include <wx/tglbtn.h>
#include <wx/textctrl.h>
#include <wx/time.h>
#include <wx/toplevel.h>
#include <wx/translation.h>
#include <wx/statline.h>
#include <wx/statbmp.h>
#include <wx/image.h>
#include <wx/font.h>
#include <wx/textdlg.h>
#include <wx/filedlg.h>
#include <wx/dialog.h>
#include <wx/colordlg.h>
#include <wx/menu.h>
#include <wx/progdlg.h>
#include <wx/unichar.h>
#include <wx/utils.h>    // wxWindowDisabler, wxMilliSleep

#include <string>
#include <memory>
#include <functional>
#include <cmath>
#include <algorithm>
#include <thread>
#include <atomic>
#include <wx/window.h>

#include "slic3r/GUI/wxExtensions.hpp"   // ScalableButton, create_scaled_bitmap
#include "slic3r/GUI/Widgets/Label.hpp"             // HarmonyOS Sans fonts (Head_*/Body_*) shared with the rest of Orca
#include "slic3r/GUI/Widgets/DropDown.hpp"          // Orca-themed combo dropdown (white/teal selector) for the tool flyouts
#include "slic3r/GUI/Widgets/CheckBox.hpp"          // Orca teal check (label lives in the row's left column)
#include "slic3r/GUI/Widgets/ComboBox.hpp"          // Orca dropdown — replaces wxChoice in every Design card
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "slic3r/GUI/Widgets/DialogButtons.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/GUI/Widgets/StaticBox.hpp"         // Prepare's rounded white card frame around each tool dialog
#include "libslic3r/CAD/SketchImport.hpp"    // text_to_regions / svg_to_regions
#include "libslic3r/Emboss.hpp"              // Emboss::FontFile: the loaded font text is outlined in
#include "slic3r/Utils/WxFontUtils.hpp"      // a wxFont to the font file, and to the stored text_font
#include <wx/fontenum.h>                     // wxFontEnumerator::IsValidFacename
#include "libslic3r/CAD/ThreadStandards.hpp" // ISO metric / Unified imperial thread tables
#include "libslic3r/Model.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/Shortcuts.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/CAD/DesignImGuiUi.hpp"
#include <wx/arrstr.h>
#include <wx/timer.h>
#include <wx/weakref.h>
#include <gp_Pnt.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include "slic3r/GUI/format.hpp"

namespace Slic3r { namespace GUI {

// Mesh -> B-rep import defaults (see GeometryEngine::mesh_to_brep).
// Tolerance is a vertex-dedup cell, not a sew tolerance: 10 um is well under any printable
// feature yet coarse enough to weld the float noise a mesh exporter leaves on shared vertices.
static constexpr double MESH_IMPORT_TOLERANCE        = 0.01;   // mm
// Merge coplanar neighbours so the body has real, pickable faces instead of one face per
// triangle. 5 deg tolerates the small normal jitter of an exported/scanned flat face while
// still keeping genuinely curved regions faceted.
static constexpr double MESH_IMPORT_MERGE_ANGLE_DEG  = 5.0;
// Above this, warn before converting: the build is one OCCT face per triangle.
static constexpr size_t MESH_IMPORT_TRIANGLE_WARN    = 50000;


// Append a row that carries a feature/body index as client data.
//
// It must go through SetClientData(), not Append()'s clientData argument. Orca's ComboBox keeps
// client data in its own vector and its Append() writes that vector directly, never routing
// through wxItemContainer — so the container's m_clientDataItemsType stays wxClientData_None.
// wxItemContainer::GetClientData() opens with
//     wxCHECK_MSG( HasClientUntypedData(), NULL, ... );
// and wxCHECK_MSG is an early RETURN, not a debug-only assert. So the read handed back NULL for
// every row and every caller resolved it to index 0 no matter what the user had picked — silently,
// because index 0 is a legal answer. SetClientData() flips the type to wxClientData_Void, after
// which the value survives the round trip.
template<class C> static int combo_append_index(C* c, const wxString& label, int index)
{
    const int row = c->Append(label, wxNullBitmap);
    c->SetClientData(unsigned(row), reinterpret_cast<void*>(intptr_t(index)));
    return row;
}

// Format a value with the international ('.') decimal separator regardless of the
// app's LC_NUMERIC locale (wx sets it to the user locale at startup). snprintf may
// emit a comma, so normalise it.
static wxString en_format(double v, int digits = 2)
{
    char fmt[16];
    std::snprintf(fmt, sizeof(fmt), "%%.%df", digits);
    char buf[64];
    std::snprintf(buf, sizeof(buf), fmt, v);
    for (char* c = buf; *c; ++c) if (*c == ',') *c = '.';
    return wxString::FromUTF8(buf);
}
// Parse a user-typed value accepting either '.' or ',' as the decimal separator.
static bool en_parse(const wxString& text, double& out)
{
    wxString t(text);
    t.Replace(wxT(","), wxT("."));
    return t.ToCDouble(&out);
}

// Design-tab chrome tokens, one {light, dark} pair each. Controls are coloured from these at
// construction; on a theme switch on_sys_color_changed() walks the panel and moves every colour
// that is one theme's token onto the other theme's, so the tab follows the app theme live.
struct DpToken { wxColour light, dark; };
enum DpTok { TokRibbonBg, TokRibbonHover, TokPanelBg, TokSecText, TokCtlText, TokItemText, TokItemDim,
             TokBorder, TokCount };
static const DpToken kDpTokens[TokCount] = {
    { wxColour(0xEC,0xEC,0xEE), wxColour(0x36,0x36,0x3C) },   // ribbon
    { wxColour(0xD7,0xD7,0xDB), wxColour(0x4D,0x4D,0x54) },   // ribbon hover
    { wxColour(0xFB,0xFB,0xFD), wxColour(0x2D,0x2D,0x30) },   // sidebar / lists
    { wxColour(0x66,0x66,0x68), wxColour(0x81,0x81,0x83) },   // secondary text
    { wxColour(0x35,0x35,0x37), wxColour(0xC8,0xC8,0xC8) },   // control text
    { wxColour(0x2C,0x2C,0x2E), wxColour(0xE0,0xE0,0xE0) },   // list item text
    { wxColour(0xA0,0xA0,0xA2), wxColour(0x80,0x80,0x80) },   // dimmed list item
    // Prepare's control-outline grey, sampled from its sidebar: #DBDBDB on light, #4A4A51 on the
    // #2D2D31 dark panel. Every framed thing in Design uses this so the tab matches.
    { wxColour(0xDB,0xDB,0xDB), wxColour(0x4A,0x4A,0x51) },
};
static bool     dp_dark()         { return wxGetApp().dark_mode(); }
static wxColour dp_tok(DpTok t)   { return dp_dark() ? kDpTokens[t].dark : kDpTokens[t].light; }
static wxColour dp_ribbon_bg()    { return dp_tok(TokRibbonBg); }
static wxColour dp_ribbon_hover() { return dp_tok(TokRibbonHover); }
static wxColour dp_panel_bg()     { return dp_tok(TokPanelBg); }
static wxColour dp_sec_text()     { return dp_tok(TokSecText); }
static wxColour dp_ctl_text()     { return dp_tok(TokCtlText); }
static wxColour dp_item_text()    { return dp_tok(TokItemText); }
static wxColour dp_item_dim()     { return dp_tok(TokItemDim); }

// The other theme's value of a token colour, or `c` itself when it is no token.
static wxColour dp_retheme(const wxColour& c, bool to_dark)
{
    for (const DpToken& t : kDpTokens)
        if (c == (to_dark ? t.light : t.dark))
            return to_dark ? t.dark : t.light;
    return c;
}

// The sidebar's icon-only buttons (card headers, constraint rows) highlight under the pointer with
// a rounded chip. Orca's ::Button rather than a ScalableButton: a native button cannot take that
// hover colour (macOS ignores a button background, MSW turns the button owner-drawn), while
// ::Button paints itself the same on every platform. Its sizes are in pixels, and the panel
// background is a Design token the dark map does not know, so refresh_icons() re-applies this
// after a DPI or theme change to every button named "design_icon_btn".
static void style_sidebar_icon_btn(::Button* b)
{
    b->SetPaddingSize(b->FromDIP(wxSize(2, 2)));
    b->SetMinSize(b->FromDIP(wxSize(24, 24)));   // square, whatever the icon size
    b->SetCornerRadius(b->FromDIP(4));
    b->SetBackgroundColor(StateColor(
        std::pair<wxColour, int>(wxColour(DesignRowList::hover_chip), StateColor::Hovered),   // dark-mapped at paint
        std::pair<wxColour, int>(dp_panel_bg(),                       StateColor::Normal)));   // must stay last
}

static ::Button* sidebar_icon_btn(wxWindow* parent, const char* icon, const wxString& tip, int px = 20)
{
    auto* b = new ::Button(parent, "", icon, wxBORDER_NONE, px);
    b->SetName("design_icon_btn");
    b->SetCanFocus(false);
    b->SetIconSpacing(0);   // off macOS an empty label still reserves the icon-text gap
    b->SetBorderColor(StateColor());
    b->SetToolTip(tip);
    style_sidebar_icon_btn(b);
    return b;
}

// Commit to Plate's faces: Prepare's add-plate glyph, drawn for its light GL toolbar, and the same
// glyph with a body on the plate for "as bodies". Each ships a "_dark" twin for the dark ribbon,
// picked the way GLToolbar picks it.
static std::string commit_icon(bool bodies)
{
    const std::string name = bodies ? "toolbar_add_plate_bodies" : "toolbar_add_plate";
    return dp_dark() ? name + "_dark" : name;
}

// The icons on each Feature tree and Bodies row (DesignRowList::Action::id).
enum RowAction { RowEdit, RowMove, RowVisibility, RowDelete, RowZoom };
// The rows of the Feature tree's pinned block, above the features.
static constexpr int kOriginRow = 0, kBedRow = 1, kToolbarRow = 2;

// A row's eye shows the state the row is in; its tip names what a click does.
static DesignRowList::Action eye_action(bool shown)
{
    return { RowVisibility, shown ? "design_eye" : "design_eye_off", shown ? _L("Hide") : _L("Show") };
}

// What the Origin row's eye and its menu item do.
static wxString origin_toggle_text(bool shown)
{
    return shown ? _L("Hide reference planes and axes") : _L("Show reference planes and axes");
}

// What the Bed row's eye and its menu item do.
static wxString toolbar_toggle_text(bool shown)
{
    return shown ? _L("Hide the toolbar") : _L("Show the toolbar");
}
static wxString bed_toggle_text(bool shown)
{
    return shown ? _L("Hide the printer bed and its plate grid")
                 : _L("Show the printer bed and its plate grid");
}

// What Sketch asks for while it waits for a plane (DesignPanel::start_sketch).
static wxString sketch_plane_prompt()
{
    return _L("Click a reference plane or a flat face to sketch on it — Esc cancels");
}

// Prepare outlines every numeric field (rounded, #4A4A51 on dark). wxSpinCtrlDouble is a
// native GTK control that cannot draw that, and Orca's own SpinInput is int-only — it would
// silently truncate a 2.5 mm radius. So the double spin keeps its arrows and validation and
// sits inside an Orca StaticBox that supplies the frame. spin_frame() returns that box, which
// is what goes into the layout sizer.
static wxSpinCtrlDouble* make_spin(wxWindow* parent, double val,
                                   double mn = 0.1, double mx = 1000.0)
{
    auto* box = new StaticBox(parent);
    box->SetCornerRadius(4);
    box->SetBorderColor(StateColor(kDpTokens[TokBorder].light));
    auto* s = new wxSpinCtrlDouble(box, wxID_ANY, "", wxDefaultPosition, parent->FromDIP(wxSize(90, -1)),
                                   wxSP_ARROW_KEYS | wxBORDER_NONE);
    s->SetRange(mn, mx);
    s->SetDigits(2);
    s->SetValue(val);
    // THE WHEEL SCROLLS THE PANEL, IT DOES NOT EDIT THE VALUE. wxSpinCtrlDouble takes the wheel
    // whenever the pointer is over it, so a card taller than the panel could not be scrolled past
    // without silently incrementing whatever field happened to be under the cursor — measured:
    // eight notches turned an X hint from 1,00 into 6,00, and the same gesture over an Extrude
    // distance or a mate Offset is a silent model change made by someone who thought they were
    // navigating. Skipping the event lets it reach the scrolled cards panel. A spin the user has
    // deliberately focused still takes the wheel, which is the one case where editing is meant.
    s->Bind(wxEVT_MOUSEWHEEL, [s](wxMouseEvent& e) {
        if (wxWindow::FindFocus() == s) e.Skip();          // focused: wheel edits, as expected
        else if (wxWindow* p = s->GetParent())             // otherwise hand it to the panel
            wxPostEvent(p, e);
    });
    auto* sz = new wxBoxSizer(wxHORIZONTAL);
    sz->Add(s, 1, wxEXPAND | wxALL, parent->FromDIP(2));
    box->SetSizer(sz);
    return s;
}

// The framed spin's parent IS its frame; lay that out instead of the bare control.
static wxWindow* spin_frame(wxWindow* spin) { return spin->GetParent(); }

static SketchPlane plane_from_index(int i)
{
    switch (i) {
        case 1:  return SketchPlane::XZ();
        case 2:  return SketchPlane::YZ();
        default: return SketchPlane::XY();
    }
}

// Inverse of plane_from_index: recover the ComboBox row from a plane's normal.
// XY normal=(0,0,1)->0, XZ normal=(0,1,0)->1, YZ normal=(1,0,0)->2.
static int index_from_plane(const SketchPlane& p)
{
    if (std::abs(p.normal.y()) > 0.5) return 1; // XZ
    if (std::abs(p.normal.x()) > 0.5) return 2; // YZ
    return 0;                                   // XY
}

// Does this plane survive a round trip through the Hole/Thread plane dropdown? The dropdown holds
// only XY/XZ/YZ and index_from_plane SNAPS anything else to the nearest of the three, so a plane
// that is not one of them cannot be restored from the row and has to be carried explicitly.
// Origin is compared too, not just the axes: a face plane parallel to XY but 12 mm up snaps to
// row 0 and would otherwise come back at z=0. Vector norms rather than isApprox, which compares
// relative to magnitude and so is useless against the zero origin.
// modeling_origin is not optional: hole_plane()/thread_plane() ADD it to the dropdown plane before
// the feature stores it, so on a document with a shifted origin every dropdown hole would fail a
// bare XY/XZ/YZ comparison and be mistaken for a face pick.
static bool is_base_plane(const SketchPlane& p, const Vec3d& modeling_origin)
{
    SketchPlane  b = plane_from_index(index_from_plane(p));
    b.origin += modeling_origin;
    const double e = 1e-6;
    return (p.origin - b.origin).norm() < e && (p.normal - b.normal).norm() < e
        && (p.x_axis - b.x_axis).norm() < e && (p.y_axis - b.y_axis).norm() < e;
}

DesignPanel::DesignPanel(wxWindow* parent)
    : wxPanel(parent, wxID_ANY)
{
    // The tab is built on its first show; where that time goes is logged, per phase, because it
    // varies by an order of magnitude between machines.
    wxStopWatch build_clock;
    long        build_mark = 0;
    auto        build_phase = [&build_clock, &build_mark](const char* phase) {
        const long now = build_clock.Time();
        BOOST_LOG_TRIVIAL(info) << "Design tab build: " << phase << " " << now - build_mark << " ms";
        build_mark = now;
    };
    // Left column: a slim feature-tree + docked tool-dialog column. All form
    // controls are parented to m_form so it can scroll independently of the
    // live GL viewport. The tool buttons live in the top toolbar (built below).
    auto* body_panel = new wxPanel(this, wxID_ANY);   // below the toolbar, managed by m_aui
    m_form = new wxScrolledWindow(body_panel, wxID_ANY);
    // Explicit token background in both themes, so a theme switch can move it (an inherited
    // colour stays whatever the theme was when the panel was built).
    SetBackgroundColour(dp_panel_bg());
    body_panel->SetBackgroundColour(dp_panel_bg());
    m_form->SetBackgroundColour(dp_panel_bg());

    auto* root = new wxBoxSizer(wxVERTICAL);   // the form holds nothing now: the sidebar is drawn from the tables

    // === Top contextual toolbar (Onshape-style icon strip) ===
    // Parented to the panel (sits above the form/viewport row). Only the active
    // mode's group is shown; the others are hidden by set_ui_mode().
    // Scrollable ribbon: on a narrow/windowed screen the far-right action bar (Confirm/Cancel)
    // would otherwise be clipped off the edge with no way to reach it. Horizontal-only scroll
    // (vertical rate 0) keeps it reachable; on a wide screen the stretch spacer still pins it
    // far-right.
    m_toolbar = new wxScrolledWindow(this, wxID_ANY);
    m_toolbar->SetScrollRate(15, 0);
    m_toolbar->ShowScrollbars(wxSHOW_SB_DEFAULT, wxSHOW_SB_NEVER);
    // A resize can show or hide the horizontal scrollbar, which changes the height the bar asks for;
    // the scrollbar settles in the resize's own handling, so the height is checked after it.
    m_toolbar->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
        e.Skip();
        CallAfter([this] { fit_toolbar_height(); });
    });
    // Theme-aware tool ribbon: dark uses Orca's elevated surface (#36363C / hover
    // #4D4D54); light maps onto the app's light chrome so the strip follows the theme.
    m_toolbar->SetBackgroundColour(dp_ribbon_bg());

    auto icon_btn = [this](const char* icon, const wxString& tip) {
        // Prepare's main toolbar: 40 px icon cell, 4 px gap (GLToolbar::Default_Icons_Size
        // and set_gap_size(4)) -> 44 px pitch. Match it exactly.
        auto* b = new ScalableButton(m_toolbar, wxID_ANY, icon, "", FromDIP(wxSize(40, 40)),
                                     wxDefaultPosition, wxBU_EXACTFIT | wxBORDER_NONE, false, 34);
        b->SetToolTip(tip);
        b->SetBackgroundColour(dp_ribbon_bg());
        m_tool_btns.push_back(b);
        // Hover affordance, honouring the active-tool teal state.
        b->Bind(wxEVT_ENTER_WINDOW, [this, b](wxMouseEvent& e) {
            b->SetBackgroundColour(b == m_active_tool_btn ? wxColour(0x52, 0xC7, 0xB8) : dp_ribbon_hover());
            b->Refresh(); e.Skip(); });
        b->Bind(wxEVT_LEAVE_WINDOW, [this, b](wxMouseEvent& e) {
            b->SetBackgroundColour(b == m_active_tool_btn ? wxColour(0x00, 0x96, 0x88) : dp_ribbon_bg());
            b->Refresh(); e.Skip(); });
        // Mark this tool active (teal) on press — a separate event from the
        // button's command handler, so it never swallows the click action.
        b->Bind(wxEVT_LEFT_DOWN, [this, b](wxMouseEvent& e) {
            set_active_tool_btn(b); e.Skip(); });
        return b;
    };
    // Small grey group caption (Onshape-style section hint) for each toolbar mode.
    auto caption = [this](const wxString& t) {
        auto* s = new wxStaticText(m_toolbar, wxID_ANY, t);
        wxFont f = Label::Body_12; f.SetWeight(wxFONTWEIGHT_BOLD);
        s->SetFont(f);
        s->SetForegroundColour(dp_sec_text());   // Orca dark secondary text
        return s;
    };
    auto add_sep = [this](wxSizer* row) {
        row->AddSpacer(5);
        row->Add(new wxStaticLine(m_toolbar, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(1, 22)), wxLI_VERTICAL),
                 0, wxALIGN_CENTER_VERTICAL);
        row->AddSpacer(5);
    };

    // Shared sketch-tool selector: begins a session on first use, then switches
    // the active entity tool. The Construction toggle marks following entities as
    // construction geometry (excluded from the wire).
    m_construction = new wxCheckBox(m_toolbar, wxID_ANY, _L("Construction"));
    m_construction->SetForegroundColour(dp_ctl_text());
    auto select_tool = [this](DesignSketchTool::Mode mode, const wxString& hint) {
        if (!m_viewport) return;
        // Sketch mode opens with its session (start_sketch_on_target); this covers a mode a
        // failed Constrain left without one.
        if (!m_viewport->is_sketching())
            start_sketch_on_target(false);
        m_viewport->set_sketch_tool(mode);
        m_viewport->set_sketch_construction(m_construction->GetValue());
        push_grid_snap();   // also covers a session opened by editing an existing sketch
        set_status(StatusKind::Info, m_sketch_on.IsEmpty() ? hint
                           : wxString::Format(_L("%s  ·  plane: %s"), hint, m_sketch_on));
    };

    // Sketch-tool shortcuts (single letters, active only while a sketch is open). Family tools
    // bind to their default mode; the other modes stay in the toolbar flyout. Registered here
    // where select_tool is in scope; the closures run at key-press time (members are live by then).
    auto sk_key = [this, select_tool](int ch, DesignSketchTool::Mode m, const wxString& h) {
        m_keys_sketch[ch] = [select_tool, m, h] { select_tool(m, h); };
    };
    sk_key('L', DesignSketchTool::Mode::Line,         _L("Line — click start, then end"));
    sk_key('R', DesignSketchTool::Mode::CornerRect,   _L("Rectangle — click two opposite corners"));
    sk_key('C', DesignSketchTool::Mode::CenterCircle, _L("Circle — click center, then radius"));
    sk_key('A', DesignSketchTool::Mode::ThreePointArc,_L("Arc — click start, end, then a point"));
    sk_key('S', DesignSketchTool::Mode::Slot,         _L("Slot — two centerline ends, then the width"));
    sk_key('E', DesignSketchTool::Mode::Ellipse,      _L("Ellipse — center, major end, minor point"));
    sk_key('B', DesignSketchTool::Mode::BSpline,      _L("Spline — click control points"));
    sk_key('P', DesignSketchTool::Mode::Point,        _L("Point — click to place"));
    sk_key('D', DesignSketchTool::Mode::Dimension,    _L("Dimension — click 2 points or an entity"));
    sk_key('T', DesignSketchTool::Mode::Trim,         _L("Trim — click a segment to trim it"));
    // Split has no letter left (the alphabet is spent): its key is "/", and the toolbar button and the Offer row arm it too.
    const auto arm_split = [select_tool] {
        select_tool(DesignSketchTool::Mode::Split, _L("Split — click a line or an arc to cut it in two there"));
    };
    m_verb_actions["btn:sk_split"] = arm_split;
    m_keys_sketch['/'] = arm_split;
    sk_key('X', DesignSketchTool::Mode::Extend,       _L("Extend — click a line/arc to extend it"));
    sk_key('O', DesignSketchTool::Mode::Offset,       _L("Offset — pick an entity, drag the distance"));
    sk_key('M', DesignSketchTool::Mode::Mirror,       _L("Mirror — pick axis, then entities"));
    sk_key('F', DesignSketchTool::Mode::Fillet,       _L("Fillet — pick two lines, set the radius"));
    sk_key('H', DesignSketchTool::Mode::Chamfer,      _L("Chamfer — pick two lines, set the distance"));
    sk_key('W', DesignSketchTool::Mode::Move,         _L("Move — pick entities, then drag the handle or click the distance"));
    sk_key('Y', DesignSketchTool::Mode::Rotate,       _L("Rotate — pick entities, then drag around the pivot or click the angle"));
    sk_key('Z', DesignSketchTool::Mode::Scale,        _L("Scale — pick entities, then drag the handle or click the factor"));
    // Polygon needs its side count / circumscribed flag pushed to the tool before it starts.
    m_keys_sketch['G'] = [this, select_tool] {
        if (m_viewport) {
            push_polygon_params();
        }
        select_tool(DesignSketchTool::Mode::Polygon, _L("Polygon — click center, then a vertex"));
    };
    // Constrain (finish the live sketch + enter constrain), and Construction toggle.
    // V for Value: type the defining number of whatever is selected — a line's length, an arc's
    // radius, a circle's diameter, the angle between two lines. One handler behind three offer
    // items, because the quantity comes from the selection, not from which item was clicked.
    //
    // It needs a KEY, not just a menu item. The deck profile in VSD_n1_streamcontroller is
    // generated from these two key tables, so a verb with no shortcut cannot be put on a
    // physical button at all — which is the whole point of that profile for a user who drives
    // the app from buttons rather than a menu.
    m_keys_sketch['V'] = [this] {
        if (m_viewport && m_viewport->is_sketching() && !m_viewport->edit_sketch_selection_value())
            set_status(_L("Nothing here has a value to type — pick a line, an arc, a circle, or two entities"));
    };
    m_keys_sketch['K'] = [this] { enter_constrain_inline(); };
    // U: Include. The edges of the model that lie in this sketch's plane come in as fixed construction lines, so what is drawn can be
    // dimensioned and constrained to the part it sits on (a hole to the edge of the face, a boss to its outline).
    m_keys_sketch['U'] = [this] {
        if (!m_viewport || !m_viewport->is_sketching()) return;
        const int n = m_viewport->include_into_sketch(m_doc.in_plane_edges(m_viewport->sketch_plane()));
        set_status(n > 0 ? StatusKind::Info : StatusKind::Warning,
                   n > 0 ? wxString::Format(_L_PLURAL("Included %d edge of the model as a fixed reference line", "Included %d edges of the model as fixed reference lines", unsigned(n)), n)
                         : _L("No edge of the model lies in this sketch's plane (or they are already included)"));
    };
    // N: square up to the plane. Not a view preference but part of drawing — a sketch read at an
    // angle is a sketch whose right angles do not look like right angles, and no hand-orbit lands
    // exactly normal. Sketch map only: in Feature mode the navigator orb owns orientation.
    m_keys_sketch['N'] = [this] {
        if (m_viewport && m_viewport->view_normal_to_sketch()) {
            set_status(StatusKind::Info, _L("Normal to the sketch plane"));
        }
    };
    m_keys_sketch['I'] = [this] {   // the grid magnet: points snap to the grid, or move freely
        m_grid_magnet = !m_grid_magnet;
        push_grid_snap();
        set_status(StatusKind::Info, m_grid_magnet ? _L("Snap to grid: on (Shift bypasses it for one click)") : _L("Snap to grid: off"));
    };
    m_keys_sketch['J'] = [this] {   // dimensions: number <-> the variable behind it
        if (!m_viewport) return;
        DesignSketchTool* t = &m_viewport->mcp_sketch_tool();
        t->toggle_dim_names();
        set_status(StatusKind::Info, !t->dim_names() ? _L("Dimensions show their values")
                                   : t->has_dim_exprs() ? _L("Dimensions show their variables")
                                                        : _L("Dimensions show their variables — none in this sketch is bound to one yet"));
        m_viewport->request_repaint();
    };
    m_keys_sketch['Q'] = [this] {
        // With geometry selected, Q converts THAT geometry (6zic) — the reading
        // everyone arrives with from other sketchers. With nothing selected it keeps its
        // old meaning: arm construction for whatever you draw next.
        if (m_viewport && m_viewport->is_sketching() && m_viewport->sketch_is_selecting() &&
            m_viewport->toggle_sketch_construction_selection() > 0) {
            set_status(_L("Converted the selection between construction and real geometry"));
            return;
        }
        if (m_construction) {
            m_construction->SetValue(!m_construction->GetValue());
            if (m_viewport && m_viewport->is_sketching())
                m_viewport->set_sketch_construction(m_construction->GetValue());
        }
    };

    // Shift+letter encoder for the feature-tool shortcuts (registered via FeatVar::key below,
    // and explicitly for the standalone feature buttons).
    auto SHIFT = [](int ch) { return ch | SC_SHIFT; };

    // View toggles (single letters, active when no sketch is open): P origin planes, A world
    // axes, X section view (Alt+Wheel slides the cut). Distinct from Shift+P/Shift+X features.
    auto status_flag = [this](const wxString& on_msg, const wxString& off_msg, bool on) {
        set_status(StatusKind::Info, on ? on_msg : off_msg);
    };
    m_keys_feature['P'] = [this, status_flag] {
        if (m_viewport) status_flag(_L("Origin planes shown"), _L("Origin planes hidden"),
                                    m_viewport->toggle_planes());
    };
    m_keys_feature['A'] = [this, status_flag] {
        if (m_viewport) status_flag(_L("World axes shown"), _L("World axes hidden"),
                                    m_viewport->toggle_axes());
    };
    m_keys_feature['X'] = [this] { toggle_section_view(); };   // toggle the single section on/off
    // F: Place on Face. Lives in this map, not in the canvas, so it works whatever holds focus
    // (charter 6.2). While the section view is on, F flips the kept half instead (handled above).
    m_keys_feature['F'] = [this] { place_on_face(); };

    // Home: axonometric view, fitted to the model.
    //
    // DesignCanvas::set_view() and fit_view() were written and then never called from
    // anywhere in the tree, so the Design viewport had NO way back to a standard view —
    // no key, no button, nothing but orbiting by hand until the model happened to be in
    // frame. A camera left pointing along the bed plane looks exactly like a renderer
    // that has failed, which is how this was found.
    //
    // Home rather than a letter because every letter A-Z is already a Shift+letter tool
    // shortcut, and because Home is the reset-the-view key users arrive with. set_view()
    // already does select_view + zoom_to_volumes, so this is fit and orient in one.
    m_keys_feature[WXK_HOME] = [this] {
        if (!m_viewport) return;
        m_viewport->set_view("iso");
        set_status(_L("Axonometric view, fitted"));
    };

    // Commit to Plate and the bed and origin toggles are mouse targets — a toolbar button and the
    // Feature tree's Bed and Origin rows, which never take the focus — so without an accelerator
    // none could be reached from the keyboard, nor by anything driving the keyboard. Ctrl+Shift+P
    // is Plate, Ctrl+Shift+B is Bed, Ctrl+Shift+O is Origin; none collides with Orca's own
    // Ctrl+Shift+S (Save as) or Ctrl+Shift+G (Print plate).
    m_keys_feature['P' | SC_SHIFT | SC_CTRL] = [this] { on_commit(); };
    m_keys_feature['B' | SC_SHIFT | SC_CTRL] = [this] {
        toggle_bed();
        set_status(m_show_bed ? _L("Bed shown") : _L("Bed hidden"));
    };
    m_keys_feature['O' | SC_SHIFT | SC_CTRL] = [this] {
        toggle_origin();
        set_status(m_show_origin ? _L("Reference planes shown") : _L("Reference planes hidden"));
    };

    // Flyout rows show the design_* glyphs as they are: drawn in Orca's icon grey (#949494), which
    // the icon cache maps per theme like every other sidebar icon, so they need no re-tint.

    // --- Feature group: Sketch / Extrude / Fillet-Chamfer / Hole / Thread / Constrain
    m_tb_feature = new wxBoxSizer(wxHORIZONTAL);
    // Buttons are created in whatever order reads best in code, but laid out in the order the
    // user specified. fadd() records into tb_slot; the flush below the doc group emits them.
    // A dropdown occupies two entries (button + chevron) that must stay adjacent.
    std::map<std::string, std::vector<wxWindow*>> tb_slot;
    // THE TOOLBAR IS CHROME. Every CAD verb is reached from the offer, so a tool's button is
    // still BUILT — that is what registers its "fly:<family>#<row>" address and its Shift+key —
    // but it is never placed on the bar. Hiding rather than skipping construction is deliberate:
    // the addresses are created inside the widget-building loops, so not building would silently
    // delete 42 verbs from the offer while they still rendered. 7ih records the cleanup
    // that lets the construction go away too.
    // What stays: the view controls, which are chrome_only in the atlas and so have no offer item
    // to fall back on, and Sketch, the group's lead. All four are built with the doc buttons.
    static const std::set<std::string> kBarKeep = { "place", "section", "flip" };
    auto fadd = [&tb_slot](const char* id, wxWindow* w) {
        if (kBarKeep.count(id) == 0) { w->Hide(); return; }
        tb_slot[id].push_back(w);
    };
    {
        // Onshape-style FEATURE flyouts: same themed-DropDown pattern as the sketch toolbar
        // (tinted glyphs, Body_14 measure, content-width popup) but each entry runs an
        // arbitrary action — the existing per-feature handler — instead of selecting a Mode.
        struct FeatVar { const char* icon; wxString tip; wxString hint; std::function<void()> action; int key = 0; };
        struct FeatFlyout {
            std::vector<DropDown::Item> items;   // mainline DropDown is Item-based (text/tip/icon per row)
            std::vector<std::function<void()>> actions;
            std::vector<std::string> icon_names;
            ScalableButton* btn = nullptr;
            DropDown drop;                 // declared LAST: destroyed before the vector it references
            FeatFlyout() : drop(items) {}
        };
        auto feat_dropdown = [&](const char* id, const char* def_icon, const wxString& grp, std::vector<FeatVar> vars) {
            // REGISTER FIRST, BUILD SECOND. A verb's two addresses — "fly:<family>#<row>" for the
            // offer and its Shift+key — are data. The widget is one door onto them, not their
            // owner. Doing this before any wxWindow exists is what lets the build below be skipped
            // outright for a family the bar no longer carries. Registered INSIDE the build loop,
            // a retired family would still have to be constructed and then Hide()n, since skipping
            // it would delete its verbs from the offer while their items still rendered and do
            // nothing when picked.
            // Keyed on "fly:<family>#<row>" so the generated table can name a variant without the
            // item struct growing a field at 26 call sites.
            for (size_t i = 0; i < vars.size(); ++i) {
                if (vars[i].key) m_keys_feature[vars[i].key] = vars[i].action;   // key runs the same action
                m_verb_actions["fly:" + std::string(id) + "#" + std::to_string(i)] = vars[i].action;
            }
            if (kBarKeep.count(id) == 0)
                return;   // reached from the offer alone — no button, no chevron, no popup
            auto* b = icon_btn(def_icon, grp);
            b->SetFont(Label::Body_14);   // measure popup labels in the popup's font (no truncation)
            auto fo = std::make_shared<FeatFlyout>();
            for (auto& v : vars) {
                DropDown::Item it;
                it.text = v.tip;
                it.tip  = v.hint;
                it.icon = create_scaled_bitmap(v.icon, m_form, 18);
                fo->items.push_back(it);
                fo->actions.push_back(std::move(v.action));
                fo->icon_names.emplace_back(v.icon);
            }
            fo->btn = b;
            fo->drop.Create(b);
            m_icon_refresh.push_back([this, fp = fo.get()] {
                for (size_t i = 0; i < fp->items.size(); ++i)
                    fp->items[i].icon = create_scaled_bitmap(fp->icon_names[i], m_form, 18);
                fp->drop.Invalidate(true);
            });
            fo->drop.SetUseContentWidth(true, false);
            fo->drop.Invalidate(true);
            FeatFlyout* fp = fo.get();
            fo->drop.Bind(wxEVT_COMBOBOX, [this, fp](wxCommandEvent& e) {
                int i = e.GetInt();
                if (i >= 0 && i < (int) fp->actions.size()) {
                    fp->btn->SetBitmap_(fp->icon_names[i]);   // button face follows the last pick
                    fp->actions[i]();
                    set_active_tool_btn(fp->btn);
                }
            });
            b->Bind(wxEVT_BUTTON, [b, fp](wxCommandEvent&) {
                // Force a fresh content measure before Popup() (ComboBox does this via the
                // private autoPosition()); otherwise the popup maps at a stale narrow size.
                fp->drop.Invalidate(true);
                fp->drop.SetUseContentWidth(false, false);
                fp->drop.SetUseContentWidth(true, false);
                wxPoint pos = b->ClientToScreen(wxPoint(0, -6));
                fp->drop.Position(pos, wxSize(0, b->GetSize().y + b->FromDIP(12)));
                fp->drop.Popup();
            });
            m_flyout_keepalive.push_back(fo);
            fadd(id, b);
            auto* chev = new wxStaticText(m_toolbar, wxID_ANY, wxString::FromUTF8("\xE2\x96\xBE"));
            chev->SetForegroundColour(dp_sec_text());
            chev->SetFont(Label::Body_9);
            fadd(id, chev);
        };

        // Sketch opens a sketch on the face or plane already picked, or asks for one first
        // (start_sketch): sketch mode is never entered without a plane under it. Its button is
        // built with the doc buttons below.
        m_keys_feature[SHIFT('S')] = [this] { start_sketch(); };
        // Add material: every feature that grows new solid material — from a profile
        // (extrude/revolve/sweep/loft), from a face (thicken) or from a line (rib).
        feat_dropdown("material", "design_extrude", _L("Add material (extrude / revolve / sweep / loft / thicken / rib)"), {
            {"design_extrude", _L_CONTEXT("Extrude", "Design"), _L("Extrude a sketch profile, or push/pull a picked face"),
             [this] {
                // Onshape push/pull: an explicitly picked solid face (Face-level cycle, no loop
                // selected) is extruded as the profile — this takes priority over re-extruding an
                // already-consumed sketch (resolve_extrude_sketch always returns the last Sketch).
                if (m_sel_solid_face >= 0 && !m_doc.body.IsNull()
                    && (m_viewport == nullptr || m_viewport->loop_pick_region() < 0)) {
                    m_extrude_face_src   = m_sel_solid_face;
                    m_extrude_sketch_ref = -1;
                    open_tool(Tool::Extrude);
                    return;
                }
                m_extrude_face_src   = -1;   // ordinary sketch/loop extrude
                m_extrude_sketch_ref = resolve_extrude_sketch();
                if (m_extrude_sketch_ref < 0) {
                    set_status(StatusKind::Warning, _L("Create a sketch, or pick a solid face, first"));
                    open_tool(Tool::Extrude);   // the card opens and says what it still needs
                    return;
                }
                open_tool(Tool::Extrude);
             }, SHIFT('E')},
            {"design_revolve", _L("Revolve"), _L("Revolve a profile about an axis"),
             [this] {
                m_revolve_sketch_ref = resolve_extrude_sketch();
                if (m_revolve_sketch_ref < 0) {
                    set_status(StatusKind::Warning, _L("Create a sketch profile to revolve first"));
                    open_tool(Tool::Revolve);   // the card opens and says what it still needs
                    return;
                }
                fill_revolve_axes(m_revolve_axis, m_revolve_axis_ents, m_revolve_sketch_ref, 0, -2);
                open_tool(Tool::Revolve);
             }, SHIFT('R')},
            {"design_sweep", _L("Sweep"), _L("Sweep a profile along a path"),
             [this] {
                init_sweep_picks(resolve_extrude_sketch());
                if (m_sweep_profile_ref < 0) {
                    set_status(StatusKind::Warning, _L("Create a profile sketch to sweep first, or click a face of a body as the profile"));
                    open_tool(Tool::Sweep);   // the card opens and says what it still needs
                    return;
                }
                open_tool(Tool::Sweep);
             }, SHIFT('W')},
            {"design_loft", _L("Loft"), _L("Loft (skin) between two or more profiles"),
             [this] {
                // Loft skins 2+ profile sketches; need at least two to be meaningful.
                int n = 0;
                for (const auto& f : m_doc.features)
                    if (f.type == CadFeatureType::Sketch) ++n;
                if (n < 2) {
                    set_status(StatusKind::Warning, _L("Create at least two profile sketches to loft"));
                    open_tool(Tool::Loft);   // the card opens and says what it still needs
                    return;
                }
                m_loft_refs.clear();   // fresh loft: nothing pre-checked
                m_loft_faces.clear();
                open_tool(Tool::Loft);
             }, SHIFT('L')},
            {"design_thicken", _L("Thicken"), _L("Offset a solid face into a thin plate (new body)"),
             [this] {
                if (m_doc.bodies.empty()) {
                    set_status(StatusKind::Warning, _L("Thicken needs a solid body — add or import one first"));
                    open_tool(Tool::Thicken);   // the card opens and says what it still needs
                    return;
                }
                {
                    m_thicken_body->Clear();
                    for (size_t i = 0; i < m_doc.bodies.size(); ++i) {
                        const std::string& n = m_doc.bodies[i].name;
                        m_thicken_body->Append(n.empty() ? wxString::Format(_L("Body %zu"), i + 1) : wxString::FromUTF8(n));
                    }
                    if (m_thicken_body->GetCount() > 0)
                        m_thicken_body->SetSelection(std::min(selected_body_default(),
                                                       int(m_thicken_body->GetCount()) - 1));
                }
                // KEEP a face the user has already picked. Clearing it unconditionally was right
                // when the only door was a toolbar button, which carries no selection: you pressed
                // Thicken and were then asked to point at something. Reached from the offer the
                // verb is invoked ON a face, so discarding it opened the card reading "(pick a
                // solid face)" over an immediate "thicken: face not found" — the user pointed at
                // the face and the card said it could not find one. kgx.
                // The index is per-body, so it only survives if the body combo landed on the body
                // it came from; selected_body_default() above returns exactly that when valid.
                if (m_thicken_body->GetSelection() != m_sel_solid_body)
                    m_sel_solid_face = -1;
                open_tool(Tool::Thicken);   // syncs m_thicken_face_label from m_sel_solid_face
             }, 0},
            {"design_rib", _L_CONTEXT("Rib", "Design"), _L("Grow a thin wall from an open sketch line, fused to a body"),
             [this] {
                if (m_doc.bodies.empty()) {
                    set_status(StatusKind::Warning, _L("Rib needs a solid body — add or import one first"));
                    open_tool(Tool::Rib);   // the card opens and says what it still needs
                    return;
                }
                {
                    m_rib_body->Clear();
                    for (size_t i = 0; i < m_doc.bodies.size(); ++i) {
                        const std::string& n = m_doc.bodies[i].name;
                        m_rib_body->Append(n.empty() ? wxString::Format(_L("Body %zu"), i + 1) : wxString::FromUTF8(n));
                    }
                    if (m_rib_body->GetCount() > 0)
                        m_rib_body->SetSelection(std::min(selected_body_default(),
                                                       int(m_rib_body->GetCount()) - 1));
                }
                {
                    m_rib_sketch->Clear();
                    for (int i = 0; i < int(m_doc.features.size()); ++i) {
                        // 3-arg Append: ComboBox's own Append(text, bitmap) hides
                        // wxItemContainer's (text, void*) — see the Sweep picker.
                        // Project features too: they carry Line entities the kernel ribs from
                        // just like a drawn sketch, so a projected body edge is a valid path.
                        if (m_doc.features[i].type == CadFeatureType::Sketch ||
                            m_doc.features[i].type == CadFeatureType::Project)
                            combo_append_index(m_rib_sketch, wxString::FromUTF8(m_doc.features[i].name), i);
                    }
                    if (m_rib_sketch->GetCount() > 0) m_rib_sketch->SetSelection(0);
                    else {
                        set_status(StatusKind::Warning, _L("Create a sketch with an open line first"));
                        open_tool(Tool::Rib);   // the card opens and says what it still needs
                        return;
                    }
                }
                open_tool(Tool::Rib);
             }, 'R'},   // plain R, not SHIFT+R (that is Revolve): every SHIFT letter A-Z
                       // was already taken, and the feature map already carries unshifted
                       // keys (P, A, X). Without it Rib would be the only verb in this
                       // dropdown with no shortcut, its card unreachable from the keyboard.
        });

        auto* b_pattern = icon_btn("design_pattern", _L_CONTEXT("Pattern", "Design"));
        std::function<void()> act_pattern = [this] {
            // Pattern replicates an existing body — needs at least one solid.
            if (m_doc.bodies.empty()) {
                set_status(StatusKind::Warning, _L("Create a solid body to pattern first"));
                open_tool(Tool::Pattern);   // the card opens and says what it still needs
                return;
            }
            open_tool(Tool::Pattern);
        };
        b_pattern->Bind(wxEVT_BUTTON, [act_pattern](wxCommandEvent&) { act_pattern(); });
        m_keys_feature[SHIFT('N')] = act_pattern;
        fadd("pattern", b_pattern);
        m_body_gates.push_back({b_pattern, 1, b_pattern->GetToolTipText(),
                                _L("Pattern — needs a solid body to replicate")});

        // Surface: sheet-body tools (extrude / revolve / loft / fill / offset / thicken)
        // The drawer BUTTON is design_surface, not design_extrude: sharing a face with the
        // Add-material drawer made the two buttons indistinguishable in the bar. The entries
        // inside may reuse the solid glyphs — a menu item carries its own text label.
        feat_dropdown("surface", "design_surface", _L("Surface (extrude / revolve / loft / fill / offset / thicken)"), {
            {"design_extrude", _L("Surface Extrude"), _L("Extrude a sketch into a sheet body (no end caps)"),
             [this] {
                m_surf_extrude_sketch_ref = resolve_extrude_sketch();
                if (m_surf_extrude_sketch_ref < 0) {
                    set_status(StatusKind::Warning, _L("Create a sketch first"));
                    open_tool(Tool::SurfaceExtrude);   // the card opens and says what it still needs
                    return;
                }
                open_tool(Tool::SurfaceExtrude);
             }, SHIFT('G')},
            {"design_revolve", _L("Surface Revolve"), _L("Revolve a sketch profile into a sheet body"),
             [this] {
                m_surf_revolve_sketch_ref = resolve_extrude_sketch();
                if (m_surf_revolve_sketch_ref < 0) {
                    set_status(StatusKind::Warning, _L("Create a sketch profile to revolve first"));
                    open_tool(Tool::SurfaceRevolve);   // the card opens and says what it still needs
                    return;
                }
                fill_revolve_axes(m_surf_revolve_axis, m_surf_revolve_axis_ents, m_surf_revolve_sketch_ref, 0, -2);
                open_tool(Tool::SurfaceRevolve);
             }, SHIFT('J')},
            {"design_loft", _L("Surface Loft"), _L("Loft (skin) between 2+ profiles, open (no end caps)"),
             [this] {
                int n = 0;
                for (const auto& f : m_doc.features)
                    if (f.type == CadFeatureType::Sketch) ++n;
                if (n < 2) {
                    set_status(StatusKind::Warning, _L("Create at least two profile sketches to loft"));
                    open_tool(Tool::SurfaceLoft);   // the card opens and says what it still needs
                    return;
                }
                m_surf_loft_refs.clear();
                open_tool(Tool::SurfaceLoft);
             }, SHIFT('O')},
            {"design_surface", _L("Surface Fill"), _L("Fill a sketch boundary with a smooth face"),
             [this] {
                m_surf_fill_sketch_ref = resolve_extrude_sketch();
                if (m_surf_fill_sketch_ref < 0) {
                    set_status(StatusKind::Warning, _L("Create a sketch profile to fill first"));
                    open_tool(Tool::SurfaceFill);   // the card opens and says what it still needs
                    return;
                }
                open_tool(Tool::SurfaceFill);
             }, SHIFT('Q')},
            {"design_offset", _L("Surface Offset"), _L("Offset a sheet body's shell by a signed distance"),
             [this] {
                populate_sheet_body_choices(m_surf_offset_body);
                if (m_surf_offset_body->GetCount() == 0) {
                    set_status(StatusKind::Warning, _L("No sheet body to offset — create a surface feature first"));
                    open_tool(Tool::SurfaceOffset);   // the card opens and says what it still needs
                    return;
                }
                open_tool(Tool::SurfaceOffset);
             }, SHIFT('U')},
            {"design_thicken", _L("Thicken Surface"), _L("Thicken a sheet body into a solid"),
             [this] {
                populate_sheet_body_choices(m_surf_thicken_body);
                if (m_surf_thicken_body->GetCount() == 0) {
                    set_status(StatusKind::Warning, _L("No sheet body to thicken — create a surface feature first"));
                    open_tool(Tool::ThickenSurface);   // the card opens and says what it still needs
                    return;
                }
                open_tool(Tool::ThickenSurface);
             }, SHIFT('V')},
        });

        feat_dropdown("plane", "design_plane", _L("Datum / Curve (plane / axis / coord sys / helix / project)"), {
            {"design_plane", _L_CONTEXT("Plane", "Design"), _L("Reference plane (offset / tilt / midplane / tangent / two edges / coincident)"),
             [this] {
                 populate_plane_choices(m_plane_base);
                 reset_plane_refs();
                 open_tool(Tool::Plane);
             }, SHIFT('P')},
            {"design_line", _L("Axis"), _L("Datum axis (two points, face normal, cylinder centerline, two planes, along edge)"),
             [this] {
                 populate_plane_choices(m_axis_plane_a);
                 populate_plane_choices(m_axis_plane_b);
                 reset_axis_refs();
                 open_tool(Tool::Axis);
             }, SHIFT('A')},
            {"design_point", _L("Coordinate system"), _L("Datum coordinate system (world point, or face + direction edge)"),
             [this] {
                 reset_coordsys_refs();
                 open_tool(Tool::CoordSys);
             }, SHIFT('C')},
            {"design_thread", _L("Helix"), _L("Helical curve (spring path) — use as a sweep path for coils / springs / augers"),
             [this] {
                 populate_plane_choices(m_helix_plane);
                 open_tool(Tool::Helix);
             }, 0},
            // Project belongs here, not in Dress-up: it consumes a body but PRODUCES sketch
            // geometry, so it is reference/curve creation like the four above, not a finishing op.
            {"design_sketch", _L_CONTEXT("Project", "Design"), _L("Project body edges onto a plane as sketch entities"),
             [this] {
                fill_project_sources(-1, false, selected_body_default());
                if (m_proj_src_map.empty()) {
                    set_status(StatusKind::Warning, _L("Project needs a body or a sketch — add or import one first"));
                    open_tool(Tool::Project);   // the card opens and says what it still needs
                    return;
                }
                populate_plane_choices(m_proj_plane);
                // Keep what the user pointed at (L3): a picked face on the source body is the
                // face to project, exactly as the offer promised when it showed Project on it.
                // Only a pick on ANOTHER body is dropped, since it cannot belong to this source.
                const int psel = m_proj_source_body->GetSelection();
                const int src = (psel >= 0 && psel < int(m_proj_src_map.size())) ? m_proj_src_map[psel] : -1;
                if (m_sel_solid_face >= 0 && m_sel_solid_body != src) m_sel_solid_face = -1;
                m_proj_face_label->SetLabel(m_sel_solid_face >= 0
                    ? wxString::Format(_L("Face %d"), m_sel_solid_face)
                    : _L("(all edges)"));
                open_tool(Tool::Project);
             }, 0},
        });

        // Placement — operations that MOVE a body without changing its shape. Transform and
        // Mirror place one body directly; a Mate places one body relative to another. They were
        // in Dress-up (fillet/draft/shell) and Datum, which mixed shape-finishing and reference
        // geometry with rigid-body placement.
        // Own slot id: "place" is taken by the Place-on-Face button, and put() formats slot
        // item 0 as the control and every later item as its chevron, so sharing a slot would
        // bottom-align this drawer's button like a chevron.
        feat_dropdown("placement", "design_move", _L("Placement (transform / mirror / mate)"), {
            {"design_move", _L("Transform"), _L("Move and/or rotate an existing body"),
             [this] {
                if (m_doc.bodies.empty()) {
                    set_status(StatusKind::Warning, _L("Transform needs a body — add or import one first"));
                    open_tool(Tool::Transform);   // the card opens and says what it still needs
                    return;
                }
                {
                    m_xf_body->Clear();
                    for (size_t i = 0; i < m_doc.bodies.size(); ++i) {
                        const std::string& n = m_doc.bodies[i].name;
                        m_xf_body->Append(n.empty() ? wxString::Format(_L("Body %zu"), i + 1) : wxString::FromUTF8(n));
                    }
                    if (m_xf_body->GetCount() > 0)
                        m_xf_body->SetSelection(std::min(selected_body_default(),
                                                       int(m_xf_body->GetCount()) - 1));
                }
                open_tool(Tool::Transform);
             }, SHIFT('Y')},
            {"design_mirror", _L_CONTEXT("Mirror", "Design"), _L("Reflect a body about a plane"),
             [this] {
                if (m_doc.bodies.empty()) {
                    set_status(StatusKind::Warning, _L("Mirror needs a body — add or import one first"));
                    open_tool(Tool::Mirror);   // the card opens and says what it still needs
                    return;
                }
                {
                    m_mirror_body->Clear();
                    for (size_t i = 0; i < m_doc.bodies.size(); ++i) {
                        const std::string& n = m_doc.bodies[i].name;
                        m_mirror_body->Append(n.empty() ? wxString::Format(_L("Body %zu"), i + 1) : wxString::FromUTF8(n));
                    }
                    if (m_mirror_body->GetCount() > 0)
                        m_mirror_body->SetSelection(std::min(selected_body_default(),
                                                       int(m_mirror_body->GetCount()) - 1));
                }
                populate_plane_choices(m_mirror_plane);
                open_tool(Tool::Mirror);
             }, SHIFT('Z')},
            {"design_c_coincident", _L("Mate"), _L("Assembly: align two coordinate systems (fastened, planar, revolute, slider, cylindrical)"),
             [this] {
                 open_tool(Tool::Mate);
             }, 0},
        });

        auto* b_boolean = icon_btn("design_boolean", _L("Boolean (combine bodies)"));
        std::function<void()> act_boolean = [this] { on_boolean_tool(); };
        b_boolean->Bind(wxEVT_BUTTON, [act_boolean](wxCommandEvent&) { act_boolean(); });
        m_keys_feature[SHIFT('B')] = act_boolean;
        fadd("boolean", b_boolean);
        m_body_gates.push_back({b_boolean, 2, b_boolean->GetToolTipText(),
                                _L("Boolean — needs two solid bodies to combine")});

        auto* b_cut = icon_btn("design_cut", _L("Cut (split a body with a plane)"));
        std::function<void()> act_cut = [this] {
            // A plane cut needs at least one solid to slice.
            if (m_doc.bodies.empty()) {
                set_status(StatusKind::Warning, _L("Create a solid body to cut first"));
                open_tool(Tool::Cut);   // the card opens and says what it still needs
                return;
            }
            populate_plane_choices(m_cut_plane);
            populate_body_choices();
            open_tool(Tool::Cut);
        };
        b_cut->Bind(wxEVT_BUTTON, [act_cut](wxCommandEvent&) { act_cut(); });
        m_keys_feature[SHIFT('X')] = act_cut;
        fadd("cut", b_cut);
        m_body_gates.push_back({b_cut, 1, b_cut->GetToolTipText(),
                                _L("Cut — needs a solid body to slice")});

        // Color — override the selected body's display colour (per-body, survives recompute).
        auto* b_color = icon_btn("color_palette", _L("Color — set the selected body's display color"));
        b_color->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { on_set_body_color(); });
        fadd("color", b_color);
        m_verb_actions["btn:sketch3d"] = [this] { start_sketch3d(); };
        m_verb_actions["btn:colour"] = [this] { on_set_body_color(); };
        m_verb_actions["btn:zoom_to"] = [this] { zoom_to_selection(); };
        m_verb_actions["btn:delete"] = [this] { on_delete_feature(); };
        // A row's double-click is Edit, so renaming needs a door of its own. The offer is this
        // tab's only tool vocabulary and the row IS the object, so rename sits in the offer, in
        // the feature row's right-click menu and on F2, and opens the editor on the row itself.
        auto rename_feature = [this] {
            // A BODY renames ITSELF. The earlier version resolved the body to
            // CadBody::source_feature and renamed that feature, which is the wrong object: a
            // body accumulates many features and the first one is not its name. The body row
            // is editable now (CadBody::user_name), so the verb opens the editor there.
            if (const int b = tree_body_selection(); b >= 0)
                m_parts->begin_rename(b);
            else if (tree_selection() != wxNOT_FOUND)
                m_tree->begin_rename(m_tree->selection());
            else
                set_status(_L("Select a feature, or a body, first — then rename it"));   // not an error
        };
        m_verb_actions["btn:rename"] = rename_feature;
        m_keys_feature[WXK_F2]        = rename_feature;   // a function key, so no letter space spent
        // The sketch's own Delete, apart from the feature tree's "btn:delete": sharing that one,
        // Delete on a selected LINE would run on_delete_feature() and remove a tree row (or
        // nothing) while the line stayed.
        m_verb_actions["btn:sk_delete"] = [this] {
            if (m_viewport && m_viewport->is_sketching())
                delete_sketch_selection();
            else
                on_delete_feature();
        };

        m_verb_actions["btn:delete_body"] = [this] { on_delete_body(); };
        m_verb_actions["btn:edit"]   = [this] { on_edit_feature(); };
        m_verb_actions["btn:mass"]   = [this] { on_mass_properties(); };
        m_verb_actions["btn:quotes"] = [this] { on_toggle_quotes(); };
        m_verb_actions["btn:interference"] = [this] { on_check_interference(); };
        // Reachable from the offer menu on a SELECTED SKETCH, not only from the toolbar icon.
        // A user evaluating against Onshape reported that "adding constraints seems to be
        // missing" — with nineteen constraint types and a solver shipped. The only paths in
        // were an icon-only button and a sketch-mode-only offer item filed under "Reference",
        // so after finishing a sketch there was no affordance where users actually look.
        m_verb_actions["btn:constrain"] = [this] {
            on_begin_constrain();
            if (m_viewport && (m_viewport->is_constraining() || m_viewport->is_constraining_entities()))
                set_ui_mode(UiMode::Constrain);
        };

        // Dress-up: finishing operations on the faces and edges of an existing solid — nothing
        // that moves a body (see the Placement drawer) and nothing that creates geometry.
        feat_dropdown("dressup", "design_dressup", _L("Fillet / chamfer / draft / shell / delete face"), {
            {"design_dressup", _L("Fillet / Chamfer"), _L("Round or bevel a picked edge"),
             [this] { open_tool(Tool::Dressup); }, SHIFT('F')},
            {"design_draft", _L("Draft (taper a face)"), _L("Tilt a picked face by a draft angle"),
             [this] { open_tool(Tool::Draft); }, SHIFT('D')},
            {"design_shell", _L_CONTEXT("Shell", "Design"), _L("Hollow the body to a wall thickness, opening a picked face"),
             [this] { open_tool(Tool::Shell); }, SHIFT('K')},
            {"design_delete", _L("Delete Face"), _L("Remove faces from a body and heal the solid"),
             [this] {
                if (m_doc.bodies.empty()) {
                    set_status(StatusKind::Warning, _L("Delete Face needs a body — add or import one first"));
                    open_tool(Tool::DeleteFace);   // the card opens and says what it still needs
                    return;
                }
                {
                    m_del_face_body->Clear();
                    for (size_t i = 0; i < m_doc.bodies.size(); ++i) {
                        const std::string& n = m_doc.bodies[i].name;
                        m_del_face_body->Append(n.empty() ? wxString::Format(_L("Body %zu"), i + 1) : wxString::FromUTF8(n));
                    }
                    if (m_del_face_body->GetCount() > 0)
                        m_del_face_body->SetSelection(std::min(selected_body_default(),
                                                       int(m_del_face_body->GetCount()) - 1));
                }
                m_del_faces.clear();
                m_del_face_list->SetLabel(_L("(none)"));
                open_tool(Tool::DeleteFace);
             }, 0},
        });

        // Sheet metal: bent plate work. One card (Tool::Sheet) with the operation preset by the verb.
        feat_dropdown("sheet", "design_sheet", _L("Sheet metal (rule / base flange / edge flange / contour flange / hem / unfold / refold)"), {
            {"design_sheet_base", _L("Base flange"), _L("A plate of the sheet thickness from a closed sketch"),
             [this] { open_sheet(1); }, 0},
            {"design_sheet_flange", _L("Edge flange"), _L("Bend a flange up from the picked end edges of the sheet"),
             [this] { open_sheet(2); }, 0},
            {"design_sheet_contour", _L("Contour flange"), _L("A bent sheet from an open chain of lines"),
             [this] { open_sheet(3); }, 0},
            {"design_sheet_hem", _L("Hem"), _L("Fold the end of a flange back over itself"),
             [this] { open_sheet(4); }, 0},
            {"design_sheet_unfold", _L("Unfold"), _L("Flatten every bend"),
             [this] { open_sheet(5); }, 0},
            {"design_sheet_refold", _L("Refold"), _L("Fold a flattened sheet back, carrying the cuts made while flat"),
             [this] { open_sheet(6); }, 0},
            {"design_sheet_rule", _L("Sheet rule"), _L("Thickness, bend radius, K-factor and hem gap for the sheet features after it"),
             [this] { open_sheet(0); }, 0},
        });

        // Hole / Thread — drilling into a solid (both face-aware)
        feat_dropdown("hole", "design_hole", _L("Hole / thread"), {
            {"design_hole", _L_CONTEXT("Hole", "Design"), _L("Drill a hole, centered on a picked face or placed on a plane"),
             [this] {
                // #2: drill on the picked solid face, centred on it (origin = face centroid,
                // normal = inward). Otherwise fall back to the plane dropdown. m_hole_x/y then
                // read as the offset from the face centre (editable for precise placement).
                m_hole_on_face   = false;
                m_hole_face_body = -1;
                m_hole_face      = -1;
                m_hole_has_bounds = false;
                set_hole_target_label(-1);
                // The hole goes where the user pointed (L1): a picked face. The keyboard route
                // invents none (such as the top face of the first body); with nothing picked it
                // refuses the verb, as the offer does.
                const int hb = m_sel_solid_body, hf = m_sel_solid_face;
                if (hf < 0 || hb < 0 || hb >= int(m_doc.bodies.size())) {
                    set_status(StatusKind::Warning, _L("Pick a face or a plane to drill into"));
                    open_tool(Tool::Hole);   // the card opens and says what it still needs
                    return;
                }
                if (hf >= 0 && hb >= 0 && hb < int(m_doc.bodies.size())) {
                    const TopoDS_Face face = GeometryEngine::face_by_index(
                        m_doc.bodies[hb].shape, hf);
                    if (!face.IsNull() && m_doc.inward_plane_of_face(hb, hf, m_hole_face_plane)) {
                        m_hole_on_face    = true;
                        m_hole_face_body  = hb;
                        m_hole_face       = hf;
                        set_hole_target_label(hf);   // may be the top-face default, not a pick
                        // Face (u,v) extents so the hole dims read from the sides (#2 Part B).
                        m_hole_has_bounds = GeometryEngine::face_plane_bounds(
                            face, m_hole_face_plane.origin, m_hole_face_plane.x_axis,
                            m_hole_face_plane.y_axis, m_hole_umin, m_hole_umax, m_hole_vmin, m_hole_vmax);
                        if (m_hole_x) m_hole_x->SetValue(0.0);   // start at the face centre
                        if (m_hole_y) m_hole_y->SetValue(0.0);
                        // Reflect the face's orientation in the dropdown so it doesn't keep
                        // showing a stale "XY" while the hole actually drills on this face.
                        if (m_hole_plane)
                            m_hole_plane->SetSelection(index_from_plane(m_hole_face_plane));
                    }
                }
                open_tool(Tool::Hole);
             }, SHIFT('H')},
            {"design_thread", _L("Thread"), _L("Thread a cylindrical surface (inner bore / outer) or a circular edge"),
             [this] {
                // Driven by a picked CYLINDRICAL surface (inner bore = internal, outer = external)
                // OR a circular EDGE (a cylinder's rim) — axis + diameter come from the geometry, so
                // the user never types a radius. The diameter field shows what was derived.
                m_thread_on_face   = false;
                m_thread_face_body = -1;
                m_thread_face      = -1;
                set_thread_target_label(-1, -1);
                GeometryEngine::CylinderFace cf;
                SketchPlane p;            // plane on the axis (origin at the base)
                bool from_face = false;   // which of the two the cylinder actually came from
                if (m_doc.thread_target(m_sel_solid_body, m_sel_solid_face, m_sel_solid_edge, p, cf, &from_face)) {
                    m_thread_face_plane = p;
                    m_thread_on_face    = true;
                    m_thread_face_body  = m_sel_solid_body;
                    m_thread_face       = from_face ? m_sel_solid_face : -1;
                    set_thread_target_label(from_face ? m_sel_solid_face : -1,
                                            from_face ? -1 : m_sel_solid_edge);
                    if (m_thread_internal) m_thread_internal->SetValue(cf.internal);
                    infer_thread_spec(2.0 * cf.radius, cf.internal);   // M size + pitch + depth from the cylinder
                    if (m_thread_height && cf.height > 1e-6) m_thread_height->SetValue(cf.height);
                    if (m_thread_x) m_thread_x->SetValue(0.0);   // on the axis
                    if (m_thread_y) m_thread_y->SetValue(0.0);
                } else if (m_sel_solid_face >= 0 || m_sel_solid_edge >= 0) {
                    // Refuse and stay closed: opening the card anyway overwrote this reason with
                    // the preview's status one line later, and left a thread card with no target.
                    set_status(StatusKind::Warning, _L("Pick a cylindrical surface (bore / outer) or a circular edge for a thread"));
                    open_tool(Tool::Thread);   // the card opens and says what it still needs
                    return;
                }
                open_tool(Tool::Thread);
             }, SHIFT('T')},
        });
        // Text / SVG insert tools live in the SKETCH toolbar (they produce 2D profiles =
        // sketches), not here. Import STEP / mesh are document actions: see the doc row.
        auto* b_constrain = icon_btn("design_constrain", _L("Constrain selected sketch"));
        b_constrain->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            on_begin_constrain();
            if (m_viewport && (m_viewport->is_constraining() || m_viewport->is_constraining_entities()))
                set_ui_mode(UiMode::Constrain);
        });
        fadd("constrain", b_constrain);
    }

    // --- Sketch group: plane + entity tools + Construction + Finish
    m_tb_sketch = new wxBoxSizer(wxHORIZONTAL);
    // The drawing tools live in the offer, so the SKETCH group's bar holds only Delete selected (sadd_bar).
    // The other tool buttons are still made and sadd() hides them, so their sk_key/fly: registrations and
    // the flyout popups survive.
    auto sadd     = [](wxWindow* w) { w->Hide(); };
    auto sadd_bar = [this](wxWindow* w) { m_tb_sketch->Add(w, 0, wxALIGN_CENTER_VERTICAL); };
    m_tb_sketch->Add(caption(_L("SKETCH")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    {
        // The plane/orientation choice lives in the docked Sketch card (Phase 3),
        // not in the toolbar; the toolbar carries only the drawing tools.
        auto skbtn = [&](const char* icon, DesignSketchTool::Mode mode,
                         const wxString& tip, const wxString& hint) {
            auto* b = icon_btn(icon, tip);
            b->Bind(wxEVT_BUTTON, [select_tool, mode, hint](wxCommandEvent&) { select_tool(mode, hint); });
            sadd(b);
        };
        // Onshape-style family flyout, rendered with Orca's themed DropDown
        // (white/teal selector, #DBDBDB border, HarmonyOS Body_14) — same widget
        // as the settings combo dropdowns. The button shows the current variant's
        // icon; clicking drops the variants; a small chevron marks it as a group.
        struct SkVar { const char* icon; DesignSketchTool::Mode mode; wxString tip; wxString hint; };
        struct ToolFlyout {
            std::vector<DropDown::Item> items;   // mainline DropDown is Item-based (text/tip/icon per row)
            std::vector<DesignSketchTool::Mode> modes;
            std::vector<wxString> hints;
            std::vector<std::string> icon_names;
            ScalableButton* btn = nullptr;
            DropDown drop;                 // declared LAST: destroyed before the vector it references
            ToolFlyout() : drop(items) {}
        };
        auto dropdown = [&](const char* def_icon, const wxString& grp, std::vector<SkVar> vars) {
            // Register first, build second — the same law as feat_dropdown, for the same reason.
            // The offer reaches each tool by its ratified address; without these the offer could
            // name a family but only ever arm its FIRST tool: picking "Rectangle" ran key:R and
            // gave you a corner rectangle, with oblique and rounded unreachable. Keyed on the icon
            // id (already unique per family) so no call site grows an argument. 6vs.
            for (size_t i = 0; i < vars.size(); ++i) {
                const DesignSketchTool::Mode mode = vars[i].mode;
                const wxString               hint = vars[i].hint;
                m_verb_actions["fly:" + std::string(def_icon) + "#" + std::to_string(i)] =
                    [mode, hint, select_tool] { select_tool(mode, hint); };
            }
            if (kBarKeep.count(def_icon) == 0)
                return;   // the drawing tools live in the offer; nothing of this family is built
            auto* b = icon_btn(def_icon, grp);
            // messureSize() measures labels with the PARENT's font (this button) but the
            // popup draws them in Body_14 — so an under-sized button font truncates rows.
            // The button is icon-only (no label), so giving it Body_14 is invisible and
            // makes the content-width measure match the draw.
            b->SetFont(Label::Body_14);
            auto fo = std::make_shared<ToolFlyout>();
            for (auto& v : vars) {
                DropDown::Item it;
                it.text = v.tip;
                it.tip  = v.hint;
                it.icon = create_scaled_bitmap(v.icon, m_form, 18);
                fo->items.push_back(it);
                fo->modes.push_back(v.mode);
                fo->hints.push_back(v.hint);
                fo->icon_names.emplace_back(v.icon);
            }
            fo->btn = b;
            fo->drop.Create(b);
            m_icon_refresh.push_back([this, fp = fo.get()] {
                for (size_t i = 0; i < fp->items.size(); ++i)
                    fp->items[i].icon = create_scaled_bitmap(fp->icon_names[i], m_form, 18);
                fp->drop.Invalidate(true);
            });
            fo->drop.SetUseContentWidth(true, false);
            fo->drop.Invalidate(true);
            ToolFlyout* fp = fo.get();
            fo->drop.Bind(wxEVT_COMBOBOX, [this, fp, select_tool](wxCommandEvent& e) {
                int i = e.GetInt();
                if (i >= 0 && i < (int) fp->modes.size()) {
                    fp->btn->SetBitmap_(fp->icon_names[i]);
                    select_tool(fp->modes[i], fp->hints[i]);
                    set_active_tool_btn(fp->btn);
                }
            });
            b->Bind(wxEVT_BUTTON, [b, fp](wxCommandEvent&) {
                // autoPosition()/messureSize() are private; ComboBox calls them before
                // Popup() so the window is sized to its content first. Without that the
                // popup maps at a stale narrow size and labels ellipsize ("Oblique
                // rectang…"). Force a fresh content measure by toggling use_content_width
                // (messureSize only runs when the flag actually changes), then show.
                fp->drop.Invalidate(true);
                fp->drop.SetUseContentWidth(false, false);
                fp->drop.SetUseContentWidth(true, false);
                wxPoint pos = b->ClientToScreen(wxPoint(0, -6));
                fp->drop.Position(pos, wxSize(0, b->GetSize().y + b->FromDIP(12)));
                fp->drop.Popup();
            });
            m_flyout_keepalive.push_back(fo);
            sadd(b);
            auto* chev = new wxStaticText(m_toolbar, wxID_ANY, wxString::FromUTF8("\xE2\x96\xBE"));
            chev->SetForegroundColour(dp_sec_text());
            chev->SetFont(Label::Body_9);
            sadd(chev);   // follows its button off the bar
        };
        skbtn("design_select",    DesignSketchTool::Mode::Select,           _L("Select"),
              _L("Click to select; Shift to add; double-click for a whole loop"));
        skbtn("design_dimension", DesignSketchTool::Mode::Dimension, _L("Dimension"),
              _L("Click 2 points or a line / circle / arc to place a dimension"));
        // (separator dropped: the group it divided is now reached from the offer)
        dropdown("design_line", _L("Line / polyline"), {
            {"design_line",     DesignSketchTool::Mode::Line,     _L_CONTEXT("Line", "Design"),     _L("Click start, then end — then set the exact length")},
            {"design_polyline", DesignSketchTool::Mode::Polyline, _L("Polyline"), _L("Click points; click the first point to close the loop, right-click or Enter to end the chain")} });
        dropdown("design_rect", _L("Rectangle"), {
            {"design_rect",         DesignSketchTool::Mode::CornerRect,  _L("Corner rectangle"),  _L("Click two opposite corners")},
            {"design_crect",        DesignSketchTool::Mode::CenterRect,  _L("Center rectangle"),  _L("Click center, then a corner")},
            {"design_rect_oblique", DesignSketchTool::Mode::ObliqueRect, _L("Oblique rectangle"), _L("Click two corners of one edge, then a point for the width")},
            {"design_rect_rounded", DesignSketchTool::Mode::RoundedRect, _L("Rounded rectangle"), _L("Click two opposite corners, then a point for the corner radius")} });
        dropdown("design_circle", _L("Circle"), {
            {"design_circle",    DesignSketchTool::Mode::CenterCircle,     _L("Center circle"),  _L("Click center, then radius")},
            {"design_circle2pt", DesignSketchTool::Mode::TwoPointCircle,   _L("2-point circle"), _L("Click two ends of the diameter")},
            {"design_circle3pt", DesignSketchTool::Mode::ThreePointCircle, _L("3-point circle"), _L("Click three points on the circle")} });
        dropdown("design_arc3pt", _L("Arc"), {
            {"design_arc3pt",     DesignSketchTool::Mode::ThreePointArc, _L("3-point arc"),      _L("Click start, end, then a point on the arc")},
            {"design_tangentarc", DesignSketchTool::Mode::TangentArc,    _L("Tangent arc"),      _L("Click start (on the last entity) then end")},
            {"design_arc_center", DesignSketchTool::Mode::CenterArc,     _L("Center-point arc"), _L("Click center, then start, then a point for the end angle")} });
        dropdown("design_slot", _L("Slot"), {
            {"design_slot",     DesignSketchTool::Mode::Slot,    _L("Slot"),     _L("Click two centerline ends, then a point for the width")},
            {"design_slot_arc", DesignSketchTool::Mode::ArcSlot, _L("Arc slot"), _L("Click center, start, end, then a point for the width")} });
        dropdown("design_ellipse", _L("Ellipse"), {
            {"design_ellipse",     DesignSketchTool::Mode::Ellipse,    _L("Ellipse"),        _L("Click center, a major-axis end, then a point for the minor axis")},
            {"design_ellipse_arc", DesignSketchTool::Mode::EllipseArc, _L("Elliptical arc"), _L("Click center, major-axis end, minor point, then arc start and end")} });
        skbtn("design_bspline", DesignSketchTool::Mode::BSpline, _L("Spline"),
              _L("Click control points; double-click, right-click or Enter to finish"));
        skbtn("design_point",   DesignSketchTool::Mode::Point,   _L("Point"),
              _L("Click to place a point"));
        // (separator dropped: the group it divided is now reached from the offer)
        // Insert tools — Text / SVG produce a 2D profile (a sketch), so they belong with
        // the sketch tools, not in the generic Features strip. Each places the art
        // in-canvas, then commits via the Insert card's Confirm.
        {
            // In Sketch MODE the art must land in the sketch. The mode opens with its session
            // (start_sketch_on_target), but a failed Constrain can leave it without one, and Text
            // would then find no session and commit a separate feature. Arm Select first: it
            // starts the session without drawing anything. (MODE vs SESSION — the distinction
            // that has bitten this panel before.)
            auto ensure_sketch = [this, select_tool] {
                if (m_ui_mode == UiMode::Sketch && m_viewport && !m_viewport->is_sketching())
                    select_tool(DesignSketchTool::Mode::Select,
                                _L("Select — click to select; Shift to add"));
            };
            auto* b_text = icon_btn("design_text", _L("Text — emboss text as a profile"));
            b_text->Bind(wxEVT_BUTTON, [this, ensure_sketch](wxCommandEvent&) {
                ensure_sketch(); on_add_text(); });
            sadd(b_text);
            auto* b_svg = icon_btn("design_svg", _L("SVG — import an outline as a profile"));
            b_svg->Bind(wxEVT_BUTTON, [this, ensure_sketch](wxCommandEvent&) {
                ensure_sketch(); on_import_svg(); });
            sadd(b_svg);
            // …and reachable from the offer's Create row. These were on the atlas's chrome_only
            // list under "document-level actions act on the DOCUMENT, not on a selection" — which
            // is not what they do: both call add_imported_sketch(), which drops the art ON a
            // picked solid face (SketchPlane::from_face, centred on it) exactly as Sketch does.
            // Selection-consuming profile creators, so they belong with the other Create verbs.
            m_verb_actions["btn:text"] = [this, ensure_sketch] { ensure_sketch(); on_add_text(); };
            m_verb_actions["btn:svg"]  = [this, ensure_sketch] { ensure_sketch(); on_import_svg(); };
        }
        // (separator dropped: the group it divided is now reached from the offer)
        // In-canvas edit-op tools (drag gizmo / click label), grouped by family.
        dropdown("design_filletedge", _L("Fillet / chamfer"), {
            {"design_filletedge", DesignSketchTool::Mode::Fillet,  _L("Fillet"),  _L("Pick two lines, then drag the arrow or click the radius to set it")},
            {"design_chamfer",    DesignSketchTool::Mode::Chamfer, _L("Chamfer"), _L("Pick two lines, then drag the arrow or click the distance to set it")} });
        skbtn("design_offset", DesignSketchTool::Mode::Offset, _L("Offset"),
              _L("Pick an entity, then drag the arrow or click the distance; Enter or the check mark applies, Esc discards"));
        skbtn("design_mirror", DesignSketchTool::Mode::Mirror, _L_CONTEXT("Mirror", "Design"),
              _L("Pick a mirror-axis line, then the entities to mirror; Enter or the check mark applies, Esc discards"));
        // Trim / Extend scissors — standalone sketch tools (NOT inside Constrain): click a
        // segment to cut it back to / out to its nearest intersection. One cut per click.
        skbtn("design_trim",   DesignSketchTool::Mode::Trim,   _L("Trim"),
              _L("Click a segment to trim it back to its nearest intersection; Esc exits"));
        skbtn("design_extend", DesignSketchTool::Mode::Extend, _L("Extend"),
              _L("Click a line or arc to extend it to the nearest entity; Esc exits"));
        skbtn("design_split",  DesignSketchTool::Mode::Split,  _L("Split"),
              _L("Click a line or an arc to cut it in two at that point; Esc exits"));
        // Constrain — grouped with the edit tools so it's easy to find (nde #13: it was buried
        // far-right next to Construction and went unnoticed). Commits the live sketch in place
        // and drops into Constrain mode (the CONSTRAIN group's geometric and dimensional constraints).
        auto* b_constrain_sk = icon_btn("design_constrain",
            _L("Constrain — add geometric/dimensional relations"));
        b_constrain_sk->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { enter_constrain_inline(); });
        sadd(b_constrain_sk);
        dropdown("design_move", _L("Move / rotate / scale"), {
            {"design_move",   DesignSketchTool::Mode::Move,   _L("Move (translate)"),        _L("Pick entities, then drag the handle or click the distance; Enter or the check mark applies, Esc discards")},
            {"design_rotate", DesignSketchTool::Mode::Rotate, _L("Rotate (about centroid)"), _L("Pick entities, then drag around the pivot or click the angle; Enter or the check mark applies, Esc discards")},
            {"design_scale",  DesignSketchTool::Mode::Scale,  _L("Scale (about centroid)"),  _L("Pick entities, then drag the handle or click the factor; Enter or the check mark applies, Esc discards")} });
        dropdown("design_array", _L("Linear / polar array"), {
            {"design_array",      DesignSketchTool::Mode::Array,      _L("Linear array"),                 _L("Pick entities, drag the spacing handle, click the count; Enter or the check mark applies, Esc discards")},
            {"design_polararray", DesignSketchTool::Mode::PolarArray, _L("Polar array (about centroid)"), _L("Pick entities, drag the sweep handle, click the count; Enter or the check mark applies, Esc discards")} });

        // Polygon's side count and fit are TOOL PARAMETERS, so they are chosen from the tool:
        // the offer's Create > Polygon submenu. Inline in this row, or in a sidebar card, the
        // choice would sit somewhere you have to leave the geometry to reach, and the count
        // cannot be recovered afterwards (a drawn polygon's inline editor offers Side and Angle,
        // never the count).
        auto arm_polygon = [this, select_tool] {
            push_polygon_params();
            select_tool(DesignSketchTool::Mode::Polygon,
                        wxString::Format(m_poly_circumscribed
                                             ? _L_PLURAL("Click center then a vertex — %d side, circumscribed",
                                                         "Click center then a vertex — %d sides, circumscribed", m_poly_sides)
                                             : _L_PLURAL("Click center then a vertex — %d side, inscribed",
                                                         "Click center then a vertex — %d sides, inscribed", m_poly_sides),
                                         m_poly_sides));
        };
        for (int n : {3, 4, 5, 6, 8, 12})
            m_verb_actions["btn:poly#" + std::to_string(n)] =
                [this, arm_polygon, n] { m_poly_sides = n; arm_polygon(); };
        for (int c : {0, 1})
            m_verb_actions["btn:polyfit#" + std::to_string(c)] =
                [this, arm_polygon, c] { m_poly_circumscribed = (c == 1); arm_polygon(); };

        // Same defect, one level up: a combo whose entries are different VERBS wearing a single
        // name. "Dress-up" is Fillet or Chamfer; "Combine" is union, subtract or intersect;
        // "Pattern" is linear or circular. The choice decides WHAT YOU ARE DOING, so it belongs
        // where you chose the tool — not behind a card you must open to discover it existed.
        // Each address opens the tool exactly as its shortcut does, then says which one.
        // The members are read at INVOCATION, not capture: the cards are built after this row.
        // e1p.
        auto open_feature = [this](int key) {
            auto it = m_keys_feature.find(key);
            if (it != m_keys_feature.end() && it->second) it->second();
        };
        // SHIFT() is a constructor-local helper, so resolve the codes here rather than inside
        // the stored lambdas, which outlive it.
        const int k_dress = SHIFT('F'), k_bool = SHIFT('B'), k_pat = SHIFT('N');
        // Choose FIRST, then open: open_tool() titles the card from m_dressup_type, so setting
        // it afterwards left the header reading "Fillet 1" over a chamfer. Nothing in the
        // opener resets the combo, so this order is safe.
        m_verb_actions["btn:dress#0"] = [this, open_feature] {
            if (m_dressup_type) m_dressup_type->SetSelection(0); open_feature(k_dress); };
        m_verb_actions["btn:dress#1"] = [this, open_feature] {
            if (m_dressup_type) m_dressup_type->SetSelection(1); open_feature(k_dress); };
        // Same order for all three families: choose the variant, then open, so the card, its
        // header and the first preview are built for the variant that was picked (otherwise a
        // circular pattern would open showing the linear ghost and gizmo).
        for (int op = 0; op < 3; ++op)
            m_verb_actions["btn:bool#" + std::to_string(op)] = [this, open_feature, op] {
                if (m_bool_op) m_bool_op->SetSelection(op);   // the variant first, so the card opens on it
                open_feature(k_bool); };
        for (int t = 0; t < 2; ++t)
            m_verb_actions["btn:pat#" + std::to_string(t)] = [this, open_feature, t] {
                if (m_pattern_type) m_pattern_type->SetSelection(t);
                open_feature(k_pat); };

        auto* b_poly = icon_btn("design_polygon", _L("Polygon"));
        b_poly->Bind(wxEVT_BUTTON, [arm_polygon](wxCommandEvent&) { arm_polygon(); });
        sadd(b_poly);
        // (separator dropped: the group it divided is now reached from the offer)
        // Q's semantics, on the control that carries the word. With geometry selected the box
        // CONVERTS it — that is what a user who has just selected a construction circle and
        // reached for the box labelled "Construction" is asking for, and until now it was the
        // only one of the three routes (Q, the offer's Reference row, this box) that could not
        // do it: it armed the mode for the NEXT entity, silently, changing nothing about the
        // shape on screen and flipping the draw mode behind the user's back. The tick is a MODE
        // indicator, so after a conversion it goes back to what it was.
        m_construction->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
            if (!m_viewport || !m_viewport->is_sketching())
                return;
            // ONLY IN SELECT MODE. Drawing auto-selects what was just drawn (draw-then-edit), so
            // with a draw tool armed "there is a selection" does not mean the user picked
            // anything — it means they finished a line. Converting there turns the box into a
            // trap: arm construction, draw the axis, click the box to go back to real geometry,
            // and instead of disarming the mode it converts the axis you just drew. The gesture
            // ladder's mirror rung does exactly that and reported three construction entities
            // where it wanted one. In Select mode the intent is unambiguous.
            const int n = m_viewport->sketch_is_selecting()
                        ? m_viewport->toggle_sketch_construction_selection() : 0;
            if (n > 0) {
                m_construction->SetValue(!m_construction->GetValue());   // the mode did not move
                set_status(StatusKind::Info, wxString::Format(
                    _L_PLURAL("Converted %d entity between construction and real geometry",
                              "Converted %d entities between construction and real geometry", n),
                    n));
                return;
            }
            m_viewport->set_sketch_construction(m_construction->GetValue()); });
        // STAYS on the bar. Construction is not a tool, it is a persistent MODE — the same kind
        // of thing as the Feature tree's Bed row — and the sketch bar is already shown only in
        // Sketch mode, so it appears exactly while it can apply. Hiding it left Q and the offer's
        // Construction item still toggling a checkbox nobody could see: you could not tell whether
        // the next line would be construction geometry. A stateful toggle has to show its state.
        sadd_bar(m_construction);
        {
            // Grid snap: a mode like Construction, so it stays on the bar. Shift bypasses it (the
            // same modifier that already suppresses inference snapping); Preferences' camera
            // styles read Shift only on a drag, never on the click that places a point.
            AppConfig* cfg = wxGetApp().app_config;
            m_grid_snap = new wxCheckBox(m_toolbar, wxID_ANY, _L("Grid snap"));
            m_grid_snap->SetForegroundColour(dp_ctl_text());
            m_grid_snap->SetToolTip(_L("Place points on a grid. Hold Shift to bypass it for one click."));
            m_grid_snap->SetValue(cfg->get_bool("design_grid_snap"));
            m_grid_magnet = cfg->get("design_grid_magnet").empty() ? cfg->get_bool("design_grid_snap") : cfg->get_bool("design_grid_magnet");
            m_grid_step = make_spin(m_toolbar, 1.0, 0.01, 1000.0);
            double step = 1.0;
            if (const std::string s = cfg->get("design_grid_step"); !s.empty()) step = std::atof(s.c_str());
            m_grid_step->SetValue(step > 0. ? step : 1.0);
            m_grid_step->SetToolTip(_L("Grid step in mm"));
            m_grid_snap->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { push_grid_snap(); });
            m_grid_step->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { push_grid_snap(); });
            sadd_bar(m_grid_snap);
            sadd_bar(spin_frame(m_grid_step));
        }
        add_sep(m_tb_sketch);
        auto* b_del = icon_btn("design_delete", _L("Delete selected"));
        b_del->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            delete_sketch_selection(); });
        sadd_bar(b_del);   // keep-list: Delete selected stays on the bar
        // Finish sketch = the unified ✓ Confirm in the action bar (tool_confirm).
    }

    // --- Constrain group: geometric constraints + dimensions + edit ops + Done
    // Fase 4.2 live path: these buttons are shown during a SKETCH too, not only in Constrain
    // mode, so a constraint applies to the live selection without committing first. The caption
    // travels with them; the session's Confirm/Cancel stay in m_tb_action (mode-appropriate).
    m_tb_relations = new wxBoxSizer(wxHORIZONTAL);
    auto cadd = [this](wxWindow* w) { m_tb_relations->Add(w, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 2); };
    m_tb_relations->Add(caption(_L("CONSTRAIN")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    {
        auto cbtn = [&](const char* icon, const wxString& tip, SketchConstraintType type) {
            const char* need = constraint_requirement(type);   // what to select first, before the click rather than in a refusal after it
            auto* b = icon_btn(icon, need != nullptr ? tip + wxString::FromUTF8(" — ") + wxString::FromUTF8(need) : tip);
            b->Bind(wxEVT_BUTTON, [this, type](wxCommandEvent&) { apply_constraint(type); });
            cadd(b);
        };
        cbtn("design_c_horizontal",    _L_CONTEXT("Horizontal", "Sketch Constraint"),    SketchConstraintType::Horizontal);
        cbtn("design_c_vertical",      _L_CONTEXT("Vertical", "Sketch Constraint"),      SketchConstraintType::Vertical);
        cbtn("design_c_parallel",      _L_CONTEXT("Parallel", "Sketch Constraint"),      SketchConstraintType::Parallel);
        cbtn("design_c_perpendicular", _L_CONTEXT("Perpendicular", "Sketch Constraint"), SketchConstraintType::Perpendicular);
        cbtn("design_c_coincident",    _L_CONTEXT("Coincident", "Sketch Constraint"),    SketchConstraintType::Coincident);
        cbtn("design_c_equal",         _L_CONTEXT("Equal length", "Sketch Constraint"),  SketchConstraintType::EqualLength);
        cbtn("design_c_equal_radius", _L_CONTEXT("Equal radius", "Sketch Constraint"), SketchConstraintType::EqualRadius);
        cbtn("design_c_collinear",    _L_CONTEXT("Collinear", "Sketch Constraint"),    SketchConstraintType::Collinear);
        cbtn("design_c_concentric",    _L_CONTEXT("Concentric", "Sketch Constraint"),    SketchConstraintType::Concentric);
        cbtn("design_c_tangent",       _L_CONTEXT("Tangent", "Sketch Constraint"),       SketchConstraintType::Tangent);
        cbtn("design_c_midpoint",      _L_CONTEXT("Midpoint", "Sketch Constraint"),      SketchConstraintType::Midpoint);
        cbtn("design_c_symmetric",     _L_CONTEXT("Symmetric", "Sketch Constraint"),     SketchConstraintType::Symmetric);
        cbtn("design_c_sym_v", _L_CONTEXT("Symmetric about the vertical axis", "Sketch Constraint"),   SketchConstraintType::SymmetricAboutY);
        cbtn("design_c_sym_h", _L_CONTEXT("Symmetric about the horizontal axis", "Sketch Constraint"), SketchConstraintType::SymmetricAboutX);
        cbtn("design_c_angle",         _L_CONTEXT("Angle", "Sketch Constraint"),         SketchConstraintType::Angle);
        cbtn("design_c_radius",        _L_CONTEXT("Radius", "Sketch Constraint"),        SketchConstraintType::Radius);
        cbtn("design_c_diameter",      _L_CONTEXT("Diameter", "Sketch Constraint"),      SketchConstraintType::Diameter);
        cbtn("design_c_fix",           _L_CONTEXT("Fix point (anchor in place)", "Sketch Constraint"), SketchConstraintType::Fix);
        cbtn("design_c_dist_x", _L_CONTEXT("Horizontal distance", "Sketch Constraint"), SketchConstraintType::DistanceX);
        cbtn("design_c_dist_y", _L_CONTEXT("Vertical distance", "Sketch Constraint"),   SketchConstraintType::DistanceY);
        // Trim/Extend are now standalone SKETCH scissors (Mode::Trim/Extend) in the sketch
        // toolbar, NOT Constrain buttons. The other edit ops (Mirror/Offset/Fillet/Chamfer/
        // Move/…) are first-class sketch tools too. Done constraining = the action-bar ✓.
    }

    // Unified action bar: the ONE Confirm/Cancel surface for every tool and mode. Lives at
    // the right end of the ribbon (the "tool dashboard"); shown only while a tool/mode is
    // active (update_action_bar). Replaces the 13 per-card buttons + sketch Finish + Done.
    m_tb_action = new wxBoxSizer(wxHORIZONTAL);
    {
        auto* ok = new ::Button(m_toolbar, _L("Confirm"));
        ok->SetStyle(ButtonStyle::Confirm, ButtonType::Window);
        ok->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { tool_confirm(); });
        m_confirm_btns.push_back(ok);   // refresh_preview greys this on an invalid candidate
        auto* no = new ::Button(m_toolbar, _L("Cancel"));
        no->SetStyle(ButtonStyle::Regular, ButtonType::Window);
        no->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { tool_cancel(); });
        m_tb_action->Add(ok, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
        m_tb_action->Add(no, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10);
    }

    // Document actions, always visible (not mode-gated like the tools): momentary actions,
    // never the teal active-tool state.
    m_tb_doc = new wxBoxSizer(wxHORIZONTAL);
    {
        // Some Orca glyphs (toolbar_flatten) are drawn for Prepare's light GL toolbar and come out
        // the same tone as a dark ribbon. Those ship a "_dark" twin, picked per theme here (and
        // again on a theme switch) the way GLToolbar picks it.
        auto doc_btn = [this](const char* icon, const wxString& tip, bool has_dark_twin = false,
                              int cell_w = 40, int icon_px = 34) {
            const std::string name(icon);
            auto themed = [name, has_dark_twin] { return has_dark_twin && dp_dark() ? name + "_dark" : name; };
            auto* b = new ScalableButton(m_toolbar, wxID_ANY, themed(), "", FromDIP(wxSize(cell_w, 40)),
                                         wxDefaultPosition, wxBU_EXACTFIT | wxBORDER_NONE, false, icon_px);
            if (has_dark_twin)
                m_icon_refresh.push_back([b, themed] { b->SetBitmap_(themed()); });
            b->SetToolTip(tip);
            b->SetBackgroundColour(dp_ribbon_bg());
            b->Bind(wxEVT_ENTER_WINDOW, [b](wxMouseEvent& e) {
                if (b->IsEnabled()) { b->SetBackgroundColour(dp_ribbon_hover()); b->Refresh(); } e.Skip(); });
            b->Bind(wxEVT_LEAVE_WINDOW, [b](wxMouseEvent& e) {
                b->SetBackgroundColour(dp_ribbon_bg()); b->Refresh(); e.Skip(); });
            return b;
        };
        auto add_doc = [this](ScalableButton* b) {
            m_tb_doc->Add(b, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4); };

        // The document actions, one list for this row and for the canvas top bar that stands in for it.
        // Import CAD: a STEP, or any native CAD file cadmpeg can convert to one, comes in as a whole editable
        // B-rep body, not a profile. Its tooltip says up front whether the converter is installed. Import mesh
        // ends in the same kind of body, rebuilt from triangles first (GeometryEngine::mesh_to_brep).
        m_doc_actions = {
            {"design_new", _u8L("New Design — clear the feature tree"), [this] { on_new_design(); }},
            {"design_step", std::string((cadmpeg_executable().empty()
                ? _L("Import CAD: STEP as an editable B-rep solid (SolidWorks, Fusion, Inventor, CATIA, FreeCAD, Rhino, IGES need the cadmpeg tool: not found)")
                : _L("Import CAD: STEP, SolidWorks, Fusion, Inventor, CATIA, FreeCAD, Rhino or IGES file as an editable B-rep solid")).ToUTF8().data()),
             [this] { on_import_step(); }},
            {"design_import_mesh", _u8L("Import mesh (STL/OBJ) as an editable B-rep solid"), [this] { on_import_mesh(); }},
            {"design_export", _u8L("Export STEP…"), [this] { on_export_step(); }},
        };
        for (const DesignTopBar::Doc& d : m_doc_actions) {
            auto* b = doc_btn(d.icon.c_str(), wxString::FromUTF8(d.tip));
            b->Bind(wxEVT_BUTTON, [run = d.run](wxCommandEvent&) { run(); });
            add_doc(b);
        }
        m_keys_feature[SHIFT('I')] = [this] { on_import_step(); };
        m_keys_feature[SHIFT('M')] = [this] { on_import_mesh(); };
        // Sketch leads the feature group. Momentary like the imports: start_sketch() may only ask
        // for a plane, or refuse, and a teal active-tool state would outlive either.
        auto* b_sketch = doc_btn("design_new_sketch", _L("Create a new sketch"));
        b_sketch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { start_sketch(); });
        tb_slot["sketch"].push_back(b_sketch);

        // These act on bodies / the view, so they ride in the feature group, in the slots
        // the user assigned them (9, 11bis, 16).
        auto* b_place = doc_btn("toolbar_flatten", _L("Place on Face (F) — lay the picked face on the bed"),
                                true);
        b_place->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { place_on_face(); });
        tb_slot["place"].push_back(b_place);

        auto* b_section = doc_btn("split_parts", _L("Section View — hide part of the model to see inside. "
                                                   "PageUp/PageDown move the plane; Delete removes it."),
                                  true);
        b_section->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { toggle_section_view(); });
        tb_slot["section"].push_back(b_section);

        m_section_flip_btn = doc_btn("design_mirror", _L("Flip Section — show the opposite half"));
        m_section_flip_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { flip_section_view(); });
        m_section_flip_btn->Enable(false);   // only usable while a section view is active
        tb_slot["flip"].push_back(m_section_flip_btn);

        // Commit is the tab's primary action and sits far right, next to Confirm/Cancel. A split
        // button like Prepare's Slice: the face commits in the current mode, the chevron's
        // dropdown only switches the mode.
        m_tb_commit = new wxBoxSizer(wxHORIZONTAL);
        m_commit_btn = doc_btn("toolbar_add_plate", wxEmptyString);   // face and tip: set_commit_mode
        m_commit_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { on_commit(); });
        auto* b_mode = doc_btn("drop_down", _L("Choose how Commit to Plate sends the bodies"), false, 16, 16);
        m_tb_commit->Add(m_commit_btn, 0, wxALIGN_CENTER_VERTICAL);
        m_tb_commit->Add(b_mode, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);

        // Same themed-DropDown shape as the FEATURE flyouts; row index == int(CommitMode).
        struct CommitFlyout {
            std::vector<DropDown::Item> items;
            wxLongLong closed_ms;          // when the list last closed (wxGetLocalTimeMillis)
            DropDown drop;                 // declared LAST: destroyed before the vector it references
            CommitFlyout() : drop(items) {}
        };
        auto cf = std::make_shared<CommitFlyout>();
        cf->items.resize(2);
        cf->items[int(CommitMode::Assembly)].text = _L("Commit to Plate");
        cf->items[int(CommitMode::Assembly)].tip  = _L("All bodies become one object with a part per body, "
                                                       "keeping their relative positions");
        cf->items[int(CommitMode::Bodies)].text   = _L("Commit to Plate (as bodies)");
        cf->items[int(CommitMode::Bodies)].tip    = _L("Each body becomes its own object, placed on its own");
        CommitFlyout* cp = cf.get();
        auto refresh_rows = [this, cp] {
            for (size_t i = 0; i < cp->items.size(); ++i)
                cp->items[i].icon = create_scaled_bitmap(commit_icon(i == size_t(CommitMode::Bodies)), m_toolbar, 18);
        };
        refresh_rows();
        cp->drop.Create(m_commit_btn);
        cp->drop.SetUseContentWidth(true, false);
        cp->drop.Invalidate(true);
        m_commit_drop = &cp->drop;
        cp->drop.Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) {
            const bool bodies = e.GetInt() == int(CommitMode::Bodies);
            set_commit_mode(bodies ? CommitMode::Bodies : CommitMode::Assembly);
            wxGetApp().app_config->set("design_commit_mode", bodies ? "bodies" : "assembly");
        });
        cp->drop.Bind(EVT_DISMISS, [cp](wxCommandEvent&) { cp->closed_ms = wxGetLocalTimeMillis(); });
        b_mode->Bind(wxEVT_BUTTON, [this, b_mode, cp](wxCommandEvent&) {
            // A click on ▾ while the list is open closes it, and that same click reaches this
            // button too (on MSW the list's deferred dismissal runs before the button's mouse-up):
            // it must not reopen the list.
            if (cp->drop.IsShown() || wxGetLocalTimeMillis() - cp->closed_ms < 300)
                return;
            // A fresh content measure before Popup(), as the FEATURE flyouts do. Invalidate(true)
            // also clears the selection, which is the check on the current mode: put it back.
            m_commit_drop->Invalidate(true);
            m_commit_drop->SetUseContentWidth(false, false);
            m_commit_drop->SetUseContentWidth(true, false);
            m_commit_drop->SetSelection(int(m_commit_mode));
            // Right-aligned under the split button, which sits at the ribbon's far right.
            wxPoint pos = b_mode->ClientToScreen(wxPoint(b_mode->GetSize().x, -6));
            pos.x -= m_commit_drop->GetSize().x;
            m_commit_drop->Position(pos, wxSize(0, b_mode->GetSize().y + b_mode->FromDIP(12)));
            m_commit_drop->Popup();
        });
        m_icon_refresh.push_back([this, refresh_rows] {
            refresh_rows();
            m_commit_drop->Invalidate(true);
            set_commit_mode(m_commit_mode);   // the face's theme twin, and the check Invalidate cleared
        });
        m_flyout_keepalive.push_back(cf);
        // Assembly unless the user picked "as bodies": it is the mode that keeps the design as drawn.
        set_commit_mode(wxGetApp().app_config->get("design_commit_mode") == "bodies" ? CommitMode::Bodies
                                                                                     : CommitMode::Assembly);
    }

    // Feature-group layout, in the requested left-to-right order.
    {
        auto put = [&](const char* id) {
            auto it = tb_slot.find(id);
            if (it == tb_slot.end()) return;
            for (size_t i = 0; i < it->second.size(); ++i)
                m_tb_feature->Add(it->second[i], 0,
                                  i == 0 ? (wxALIGN_CENTER_VERTICAL | wxRIGHT)
                                         : (wxALIGN_BOTTOM | wxBOTTOM | wxRIGHT),
                                  i == 0 ? 4 : 5);
        };
        put("sketch");    put("constrain");            // 7, 7bis
        add_sep(m_tb_feature);
        put("material");  put("place");   put("placement"); put("plane"); // 8, 9, 9bis, 10
        put("dressup");   put("section");                // 11, 11bis
        put("hole");      put("boolean"); put("cut");   // 12, 13, 14
        put("surface");   put("color");   put("flip");  // 14bis, 15, 16
        put("pattern");                                 // kept, at the end
    }

    build_toolbox();

    auto* tbrow = new wxBoxSizer(wxHORIZONTAL);
    tbrow->AddSpacer(8);
    tbrow->Add(m_tb_doc,       0, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM, 5);
    add_sep(tbrow);
    tbrow->Add(m_tb_tools,     0, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM, 5);
    add_sep(tbrow);
    tbrow->Add(m_tb_feature,   0, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM, 5);
    tbrow->Add(m_tb_sketch,    0, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM, 5);
    tbrow->Add(m_tb_relations, 0, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM, 5);
    tbrow->AddStretchSpacer();
    tbrow->Add(m_tb_commit,    0, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM, 5);
    tbrow->Add(m_tb_action,    0, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM, 5);
    tbrow->AddSpacer(8);
    m_toolbar->SetSizer(tbrow);
    build_phase("toolbar");
    // Apply the body gates once now: an empty document is exactly the state the bug was reported
    // in, and feed_bodies() has not run yet on a fresh tab.
    update_body_gates();

    // Every tool dialog lives inside ONE framed card (only one is ever visible), so the
    // active dialog reads as a bordered panel like Prepare's sidebar boxes instead of
    // free-floating rows. `cards` is the frame's sizer; open_tool() shows/hides within it.

    // The first four tool cards are TABLES (DesignCardModel.hpp), not wx controls: the ImGui sidebar draws them from here.
    // Each is shown or hidden by CardModel::Show; the sidebar draws the shown ones in this order.
    auto add_card = [this](CardModel*& box, const char* icon, const wxString& title) -> CardModel* {
        m_card_models.emplace_back(new CardModel(icon, title));
        box = m_card_models.back().get();
        box->set_sink(m_form);
        return box;
    };

    // --- Sketch dialog (shape definition only — no distance/mode) ---
    {
        CardModel* c = add_card(m_box_sketch, "design_sketch", _L("Sketch"));
        m_hdr_sketch = c->title();

        m_shape = c->combo(_L("Shape"));
        m_shape->Append(_L("Rectangle"));
        m_shape->Append(_L("Circle"));
        m_shape->SetSelection(0);

        // NO plane row. A sketch takes its plane from what is picked in the VIEWPORT — a planar face
        // on a solid, or one of the reference-plane ghosts clicked in 3D — resolved by
        // sketch_plane_from_selection(). A three-row XY/XZ/YZ combo could not express either of those
        // targets, so it displayed a value that was at best redundant and at worst false. e1p.

        m_width  = c->spin(_L("Width / X"), 20);
        m_height = c->spin(_L("Height / Y"), 20);
        m_radius = c->spin(_L("Radius"), 10);
    }

    // --- Move / Rotate body ---
    {
        CardModel* c = add_card(m_box_move, "design_move", _L("Move / Rotate"));
        m_hdr_move = c->title();
        m_move_dx = c->spin(_L("Distance X"), 0.0, -100000.0, 100000.0);
        m_move_dy = c->spin(_L("Distance Y"), 0.0, -100000.0, 100000.0);
        m_move_dz = c->spin(_L("Distance Z"), 0.0, -100000.0, 100000.0);

        m_move_axis = c->combo(_L("Rotation axis"));
        m_move_axis->Append(_L_CONTEXT("X", "Axis"));
        m_move_axis->Append(_L_CONTEXT("Y", "Axis"));
        m_move_axis->Append(_L_CONTEXT("Z", "Axis"));
        m_move_axis->SetSelection(2);

        m_move_angle = c->spin(_L("Angle (°)"), 0.0, -360.0, 360.0);

        for (NumField* sp : { m_move_dx, m_move_dy, m_move_dz, m_move_angle })
            sp->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent& e) { apply_move_card(); e.Skip(); });
        m_move_axis->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) { apply_move_card(); e.Skip(); });
    }

    // --- Polygon (sketch tool options) ---
    {
        // NO polygon card. Sides and Circumscribed are tool parameters and are chosen from the
        // tool — the offer's Create > Polygon submenu names the common side counts and the two
        // fits, and arming from there sets both. A spin field on the left could not be reached
        // without leaving the geometry, and the count is unrecoverable afterwards: the inline
        // editor a drawn polygon opens offers Side and Angle, never the count. e1p.
    }

    // --- Extrude dialog (consumes the selected sketch) ---
    {
        CardModel* c = add_card(m_box_extrude, "design_extrude", _L_CONTEXT("Extrude", "Design"));
        m_hdr_extrude = c->title();
        m_extrude_sketch_label = c->note(_L("Sketch: —"));
        m_extrude_sketch_label->SetReference();

        // A negative distance extrudes the other way — Onshape behaviour, where a negative
        // depth IS the flip. The default 0.1 floor made that impossible to type, so the only
        // way inward was the Flip box, and a user who typed "-5" silently got +0.1 instead.
        // Flip and a negative distance double-negate, which is what setting both asked for.
        m_distance = c->spin(_L("Extrude dist"), 10, -1000.0, 1000.0);

        // End condition (order MUST match ExtrudeEnd: Blind/Symmetric/TwoSided/ThroughAll/
        // UpToFace/UpToVertex). Up-to-face uses the currently click-selected solid face.
        m_extrude_end = c->combo(_L("End"));
        for (const char* s : { L("Blind"), L("Symmetric"), L("Two-sided"), L("Through all"),
                               L("Up to face"), L("Up to vertex") })
            m_extrude_end->Append(_L(s));
        m_extrude_end->SetSelection(0);

        m_distance2 = c->spin(_L("2nd dist"), 5, 0.0, 100000.0);   // second-side depth (Two-sided)
        m_taper     = c->spin(_L("Taper (°)"), 0.0, -89.0, 89.0);   // draft angle (deg)

        m_mode = c->combo(_L("Result"));
        // Order is load-bearing: index maps to BooleanMode (New=0, Add=1, Cut=2, Intersect=3).
        // Labels use Onshape wording so the choice reads as the user thinks of it.
        m_mode->Append(_L("New body"));   // separate coexisting solid
        m_mode->Append(_L_CONTEXT("Join", "Boolean Mode"));       // fuse into the target body (was "Add")
        m_mode->Append(_L_CONTEXT("Cut", "Boolean Mode"));        // subtract from the target body
        m_mode->Append(_L("Intersect"));  // keep only the overlap
        m_mode->SetSelection(0);

        m_flip = c->check(_L("Flip direction"));

        // Thin extrude: a wall around the closed outline instead of the filled area (0 and 0 = a normal extrude).
        m_thin_in  = c->spin(_L("Wall inside"), 0.0, 0.0, 1000.0);
        m_thin_out = c->spin(_L("Wall outside"), 0.0, 0.0, 1000.0);
        for (NumField* sp : { m_thin_in, m_thin_out })
            sp->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    }

    // --- Dress-up (Fillet / Chamfer) ---
    {
        CardModel* c = add_card(m_box_dressup, "design_dressup", _L("Fillet / Chamfer"));
        m_hdr_dressup = c->title();

        m_dressup_type = c->combo(_L("Type"));
        m_dressup_type->Append(_L("Fillet"));
        m_dressup_type->Append(_L("Chamfer"));
        m_dressup_type->SetSelection(0);

        // The card can dress ONE picked edge or a whole face-group, and which one it will do is
        // decided by a viewport pick the card previously said nothing about — so a user who had not
        // picked an edge saw only the group combo and concluded per-edge rounding did not exist,
        // while a user who HAD picked one saw the combo still reading "All" and was told the opposite
        // of what Confirm would do. This row states the actual target, as Shell and Draft already do.
        m_dressup_edge_label = c->text(_L("Target"), _L("(no edge picked — group below)"));

        m_face_group = c->combo(_L("Edges"));
        m_face_group->Append(_L("Top"));      // index 0 -> FaceGroup::Top
        m_face_group->Append(_L("Bottom"));   // 1 -> Bottom
        // TRN Fillet/Chamfer edge group used when no edge is picked: the side edges, as opposed to the top and bottom ones.
        m_face_group->Append(_L("Lateral"));  // 2 -> Lateral
        m_face_group->Append(_L("All"));      // 3 -> All
        m_face_group->SetSelection(3);

        m_dressup_size = c->spin(_L("Size (r/dist)"), 2.0);

        // Fillet size law. Constant radius is the plain fillet; Variable runs the radius linearly along the edge from "Size" at the
        // edge's start to the end radius; Chord length reads "Size" as the width of the round measured across it.
        m_dressup_law = c->combo(_L("Size law"));
        m_dressup_law->Append(_L("Constant radius"));
        m_dressup_law->Append(_L("Variable radius"));
        m_dressup_law->Append(_L("Chord length"));
        m_dressup_law->SetSelection(0);
        m_dressup_size2 = c->spin(_L("End radius"), 4.0, 0.0, 1000.0);
        m_dressup_size2->Enable(false);
        m_dressup_law->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
            m_dressup_size2->Enable(m_dressup_law->GetSelection() == 1 && m_dressup_type->GetSelection() == 0);
            refresh_preview();
        });
        m_dressup_size2->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
        m_dressup_type->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) {   // a chamfer has no size law
            const bool fillet = m_dressup_type->GetSelection() == 0;
            m_dressup_law->Enable(fillet);
            m_dressup_size2->Enable(fillet && m_dressup_law->GetSelection() == 1);
            e.Skip();
        });
    }

    // --- Hole (positioned circular cut) ---
    CardModel* c_m_box_hole = add_card(m_box_hole, "design_hole", _L_CONTEXT("Hole", "Design"));
    m_hdr_hole = c_m_box_hole->title();
    m_hole_plane = c_m_box_hole->make_combo();
    
    m_hole_plane->Append(_L_CONTEXT("XY", "Axis"));
    
    m_hole_plane->Append(_L_CONTEXT("XZ", "Axis"));
    
    m_hole_plane->Append(_L_CONTEXT("YZ", "Axis"));
    
    m_hole_plane->SetSelection(0);

    // Picking a plane here is an explicit choice: drop any on-face hijack (a stale face pick
    // could keep m_hole_on_face true, so the dropdown was ignored and the hole drilled on the
    // face's plane instead of the chosen XY/XZ/YZ).
    m_hole_plane->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) {
        m_hole_on_face    = false;
        m_hole_face       = -1;
        m_hole_has_bounds = false;
        set_hole_target_label(-1);
        update_hole_gizmo();
        refresh_preview();
        e.Skip();
    });
    c_m_box_hole->row(_L("Hole plane"), m_hole_plane);
    m_hole_diameter = c_m_box_hole->make_spin(6.0);
    c_m_box_hole->row(_L("Diameter"), m_hole_diameter);
    m_hole_depth = c_m_box_hole->make_spin(10.0);
    c_m_box_hole->row(_L("Depth (blind)"), m_hole_depth);
    m_hole_x = c_m_box_hole->make_spin(0.0, -1000.0, 1000.0);
    c_m_box_hole->row(_L("Pos X"), m_hole_x);
    m_hole_y = c_m_box_hole->make_spin(0.0, -1000.0, 1000.0);
    c_m_box_hole->row(_L("Pos Y"), m_hole_y);
    m_hole_through = c_m_box_hole->make_check();
    
    m_hole_through->SetValue(true);
    c_m_box_hole->row(_L("Through"), m_hole_through);
    m_hole_target_label = c_m_box_hole->make_text(_L("(none — uses Hole plane)"));
    m_hole_target_label->SetReference();
    c_m_box_hole->row(_L("On face"), m_hole_target_label);

    // --- Thread (helical) ---
    CardModel* c_m_box_thread = add_card(m_box_thread, "design_thread", _L("Thread"));
    m_hdr_thread = c_m_box_thread->title();
    m_thread_plane = c_m_box_thread->make_combo();
    
    m_thread_plane->Append(_L_CONTEXT("XY", "Axis"));
    
    m_thread_plane->Append(_L_CONTEXT("XZ", "Axis"));
    
    m_thread_plane->Append(_L_CONTEXT("YZ", "Axis"));
    
    m_thread_plane->SetSelection(0);
    c_m_box_thread->row(_L("Thread plane"), m_thread_plane);


    // Standard designation picker — fills pitch/depth (and nominal radius) from the
    // ISO metric / Unified imperial tables. "Custom" leaves the manual spins alone.
    m_thread_std = c_m_box_thread->make_combo();
    
    m_thread_std->Append(_L("Custom"));
    
    for (const ThreadSpec& s : thread_standards())
        m_thread_std->Append(s.name);
    
    m_thread_std->SetSelection(0);
    
    m_thread_std->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { apply_thread_standard(); });
    c_m_box_thread->row(_L_CONTEXT("Standard", "Thread standard"), m_thread_std);


    // Threads are specified by DIAMETER (M6 = Ø6); the value is derived from the picked cylindrical
    // surface / circular edge, so it's a readout users rarely type. Stored field holds the diameter.
    m_thread_radius = c_m_box_thread->make_spin(10.0);
    c_m_box_thread->row(_L("Diameter"), m_thread_radius);
    m_thread_pitch = c_m_box_thread->make_spin(2.0);
    c_m_box_thread->row(_L("Pitch"), m_thread_pitch);
    m_thread_height = c_m_box_thread->make_spin(10.0);
    c_m_box_thread->row(_L("Length"), m_thread_height);
    m_thread_depth = c_m_box_thread->make_spin(1.0);
    c_m_box_thread->row(_L("Thread depth"), m_thread_depth);
    m_thread_x = c_m_box_thread->make_spin(0.0, -1000.0, 1000.0);
    c_m_box_thread->row(_L("Pos X"), m_thread_x);
    m_thread_y = c_m_box_thread->make_spin(0.0, -1000.0, 1000.0);
    c_m_box_thread->row(_L("Pos Y"), m_thread_y);
    m_thread_internal = c_m_box_thread->make_check();
    
    m_thread_internal->SetValue(false);

    // The diameter field is the NOMINAL (major) diameter either way; what the role changes is
    // the depth — an internal thread's groove runs from the tap-drill (minor) diameter out to
    // the major one, an external one's from the major in to the root — so re-derive it.
    m_thread_internal->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& e) {
        apply_thread_standard();
        e.Skip();
    });
    c_m_box_thread->row(_L("Internal"), m_thread_internal);
    m_thread_target_label = c_m_box_thread->make_text(_L("(none — uses Thread plane)"));
    m_thread_target_label->SetReference();
    c_m_box_thread->row(_L("On face"), m_thread_target_label);

    // --- Revolve (sweep a sketch profile about an in-plane axis) ---
    CardModel* c_m_box_revolve = add_card(m_box_revolve, "design_revolve", _L("Revolve"));
    m_hdr_revolve = c_m_box_revolve->title();
    m_revolve_profile_slot = c_m_box_revolve->slot(_L("Profile"), _L("Click a sketch in the viewport"));
    m_revolve_profile_slot->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_slot(m_revolve_profile_slot); });
    m_revolve_axis_slot = c_m_box_revolve->slot(_L("Axis"), _L("Click a line of the sketch"));
    m_revolve_axis_slot->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_slot(m_revolve_axis_slot); });
    m_revolve_hint = c_m_box_revolve->make_text();
    c_m_box_revolve->note_text(m_revolve_hint);
    
    {    m_revolve_angle = c_m_box_revolve->make_spin(360.0, 1.0, 360.0);
    c_m_box_revolve->row(_L("Angle (°)"), m_revolve_angle);
    m_revolve_axis = c_m_box_revolve->make_combo();
    
        m_revolve_axis->Append(_L("Plane X"));
    
        m_revolve_axis->Append(_L("Plane Y"));
    
        m_revolve_axis->SetSelection(0);
    c_m_box_revolve->row(_L("Axis from list"), m_revolve_axis);
    m_revolve_axis->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) { m_revolve_axis_chosen = true; if (m_armed_slot == m_revolve_axis_slot) m_armed_slot = nullptr; e.Skip(); });
    m_revolve_mode = c_m_box_revolve->make_combo();
    
        m_revolve_mode->Append(_L("New body"));
   // same four words as Extrude
        m_revolve_mode->Append(_L_CONTEXT("Join", "Boolean Mode"));
    
        m_revolve_mode->Append(_L_CONTEXT("Cut", "Boolean Mode"));
    
        m_revolve_mode->Append(_L("Intersect"));
    
        m_revolve_mode->SetSelection(0);
    c_m_box_revolve->row(_L("Result"), m_revolve_mode);
    m_revolve_flip = c_m_box_revolve->make_check();
    c_m_box_revolve->row(_L("Flip direction"), m_revolve_flip);
    
    }
    // --- Sweep (sweep a profile sketch along a path sketch) ---
    CardModel* c_m_box_sweep = add_card(m_box_sweep, "design_sweep", _L("Sweep"));
    m_hdr_sweep = c_m_box_sweep->title();
    m_sweep_profile_slot = c_m_box_sweep->slot(_L("Profile"), _L("Click a sketch in the viewport"));
    m_sweep_profile_slot->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_slot(m_sweep_profile_slot); });
    
    {    m_sweep_path = c_m_box_sweep->make_combo();
    c_m_box_sweep->row(_L("Path"), m_sweep_path);
    m_sweep_mode = c_m_box_sweep->make_combo();
    
        m_sweep_mode->Append(_L("New body"));
   // same four words as Extrude
        m_sweep_mode->Append(_L_CONTEXT("Join", "Boolean Mode"));
    
        m_sweep_mode->Append(_L_CONTEXT("Cut", "Boolean Mode"));
    
        m_sweep_mode->Append(_L("Intersect"));
    
        m_sweep_mode->SetSelection(0);
    c_m_box_sweep->row(_L("Result"), m_sweep_mode);
    
    }
    // --- Pattern (replicate the target body: linear or circular) ---
    {
        CardModel* c = add_card(m_box_pattern, "design_pattern", _L_CONTEXT("Pattern", "Design"));
        m_hdr_pattern = c->title();

        m_pattern_what = c->combo(_L("Repeat"));
        m_pattern_what->Append(_L("Whole body"));
        m_pattern_what->Append(_L("Selected features"));
        m_pattern_what->SetSelection(0);
        m_pattern_what->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { sync_pattern_mode(); refresh_preview(); });

        m_pattern_type = c->combo(_L("Type"));
        m_pattern_type->Append(_L_CONTEXT("Linear", "Design"));
        m_pattern_type->Append(_L_CONTEXT("Circular", "Design"));
        m_pattern_type->Append(_L("Mirror"));   // of selected features only
        m_pattern_type->SetSelection(0);
        m_pattern_type->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { sync_pattern_mode(); refresh_preview(); });

        m_pattern_count   = c->spin(_L("Count"), 3, 1, 999);
        m_pattern_spacing = c->spin(_L("Spacing"), 20.0, 0.01, 100000.0);

        m_pattern_dir = c->combo(_L("Direction"));
        m_pattern_dir->Append(_L("Plane X"));
        m_pattern_dir->Append(_L("Plane Y"));
        m_pattern_dir->SetSelection(0);

        m_pattern_angle = c->spin(_L("Total angle (°)"), 360.0, 1.0, 360.0);

        for (NumField* sp : { m_pattern_count, m_pattern_spacing, m_pattern_angle })
            sp->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
        m_pattern_dir->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });

        // Selected-features mode: which features, along which world axis, a second grid direction, a mirror-plane offset.
        m_pattern_feat_group = c->begin_group();
        m_pattern_feat_list = c->checklist(_L("Features to repeat"));
        m_pattern_feat_list->Bind(wxEVT_CHECKLISTBOX, [this](wxCommandEvent&) { refresh_preview(); });
        auto axis_combo = [this, c](const wxString& label) {
            ChoiceField* a = c->combo(label);
            a->Append(_L("World X")); a->Append(_L("World Y")); a->Append(_L("World Z"));
            a->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
            return a;
        };
        m_pattern_axis = axis_combo(_L("Axis / normal"));
        m_pattern_axis->SetSelection(0);
        m_pattern_count2   = c->spin(_L("2nd count"), 1, 1, 500);
        m_pattern_spacing2 = c->spin(_L("2nd spacing"), 20.0, 0.01, 100000.0);
        m_pattern_axis2 = axis_combo(_L("2nd axis"));
        m_pattern_axis2->SetSelection(1);
        m_pattern_mirror_off = c->spin(_L("Mirror offset"), 0.0, -100000.0, 100000.0);
        for (NumField* sp : { m_pattern_count2, m_pattern_spacing2, m_pattern_mirror_off })
            sp->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
        c->end_group();
    }

    // --- Boolean (combine two existing bodies: union / subtract / intersect) ---
    CardModel* c_m_box_boolean = add_card(m_box_boolean, "design_boolean", _L("Boolean"));
    m_hdr_boolean = c_m_box_boolean->title();
    
    {    m_bool_op = c_m_box_boolean->make_combo();
    
        m_bool_op->Append(_L_CONTEXT("Join", "Boolean Mode"));
   // the Extrude result word; the offer row says the same
        m_bool_op->Append(_L("Subtract"));
    
        m_bool_op->Append(_L("Intersect"));
    
        m_bool_op->SetSelection(0);
    
        m_bool_op->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_boolean->row(_L("Operation"), m_bool_op);
    m_bool_target = c_m_box_boolean->make_combo();
    
        m_bool_target->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_boolean->row(_L("Target (kept)"), m_bool_target);
    m_bool_tool = c_m_box_boolean->make_combo();
    
        m_bool_tool->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_boolean->row(_L("Tool"), m_bool_tool);


        // Fuzzy tolerance (mm): the main use is a tool body cutting a destination — a small
        // tolerance lets near-coincident mating faces resolve into a clean cut instead of a
        // failed boolean or sliver faces. 0 = exact.
    m_bool_tol = c_m_box_boolean->make_spin(0.0, 0.0, 100.0);
    
        m_bool_tol->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_boolean->row(_L("Tolerance"), m_bool_tol);
    m_bool_keep = c_m_box_boolean->make_check();
    
        m_bool_keep->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_boolean->row(_L("Keep tool body"), m_bool_keep);
    
    }
    // --- Cut (split a body with a plane): parameters only; ✓/✗ live on the ribbon ---
    CardModel* c_m_box_cut = add_card(m_box_cut, "design_cut", _L_CONTEXT("Cut", "Design"));
    m_hdr_cut = c_m_box_cut->title();
    
    {    m_cut_target = c_m_box_cut->make_combo();
    
        m_cut_target->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_cut->row(_L("Body"), m_cut_target);
    m_cut_plane = c_m_box_cut->make_combo();
    
        m_cut_plane->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_cut->row(_L_CONTEXT("Plane", "Design"), m_cut_plane);
    m_cut_offset = c_m_box_cut->make_spin(0.0, -10000.0, 10000.0);
    
        m_cut_offset->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_cut->row(_L("Offset"), m_cut_offset);
    }

    // --- Insert (Text / SVG placement): Confirm/Cancel for the in-canvas art transform ---
    CardModel* c_m_box_insert = add_card(m_box_insert, "design_text", _L("Insert"));
    m_hdr_insert = c_m_box_insert->title();
    c_m_box_insert->note(_L("Drag a corner to size, the center to move.\nConfirm or Cancel in the toolbar above."));

    // --- Plane (datum/reference plane: offset + tilt from a base plane; no solid) ---
    CardModel* c_m_box_plane = add_card(m_box_plane, "design_plane", _L_CONTEXT("Plane", "Design"));
    m_hdr_plane = c_m_box_plane->title();
    
    {
        // Plane type chooses which inputs matter (Onshape/Fusion parity):
        //   Offset      = Base (or Face A) + Offset (+ Tilt about a base axis)
        //   Angle       = Edge A (line) + Base/Face A reference + Angle°
        //   Midplane    = Face A + Face B (halfway between)
        //   Tangent     = Face A (a cylinder) + Angle° around its axis
        //   Two edges   = Edge A + Edge B
        //   Coincident  = Face A (lie on that face)
    m_plane_type = c_m_box_plane->make_combo();
    
        for (const wxString& t : { _L("Offset"), _L("Angle"), _L("Midplane"),
                                   _L("Tangent"), _L("Two edges"), _L("Coincident") })
            m_plane_type->Append(t);
    
        m_plane_type->SetSelection(0);
    c_m_box_plane->note(_L("Plane type"));
    c_m_box_plane->wide(m_plane_type);
    m_plane_base = c_m_box_plane->make_combo();
    
        populate_plane_choices(m_plane_base);
   // XY/XZ/YZ + any existing datum planes
        // TRN Plane tool: the reference plane (XY, XZ, YZ or a datum) the new plane is built from.
    c_m_box_plane->row(_L("Base"), m_plane_base);
    m_plane_offset = c_m_box_plane->make_spin(20.0, -100000.0, 100000.0);
    c_m_box_plane->row(_L("Offset"), m_plane_offset);
    m_plane_tilt = c_m_box_plane->make_spin(0.0, -180.0, 180.0);
    c_m_box_plane->row(_L("Angle (°)"), m_plane_tilt);
    m_plane_tilt_axis = c_m_box_plane->make_combo();
    
        m_plane_tilt_axis->Append(_L("Base X"));
    
        m_plane_tilt_axis->Append(_L("Base Y"));
    
        m_plane_tilt_axis->SetSelection(0);
    c_m_box_plane->row(_L("Tilt axis"), m_plane_tilt_axis);


        // Contextual reference picks: arm a target, then click a solid face/edge in the canvas.
    c_m_box_plane->pick(_L("Pick Face A"), m_plane_pick_faceA, m_plane_faceA_lbl, _L("(none)"));
    
    m_plane_pick_faceA->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_plane_pick(PlanePick::FaceA); });
    c_m_box_plane->pick(_L("Pick Face B"), m_plane_pick_faceB, m_plane_faceB_lbl, _L("(none)"));
    
    m_plane_pick_faceB->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_plane_pick(PlanePick::FaceB); });
    c_m_box_plane->pick(_L("Pick Edge A"), m_plane_pick_edgeA, m_plane_edgeA_lbl, _L("(none)"));
    
    m_plane_pick_edgeA->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_plane_pick(PlanePick::EdgeA); });
    c_m_box_plane->pick(_L("Pick Edge B"), m_plane_pick_edgeB, m_plane_edgeB_lbl, _L("(none)"));
    
    m_plane_pick_edgeB->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_plane_pick(PlanePick::EdgeB); });
    m_plane_usize = c_m_box_plane->make_spin(60.0, 1.0, 100000.0);
    c_m_box_plane->row(_L("Size U"), m_plane_usize);
    m_plane_vsize = c_m_box_plane->make_spin(60.0, 1.0, 100000.0);
    c_m_box_plane->row(_L("Size V"), m_plane_vsize);
    
    }
    // --- Loft (skin a solid through 2+ ordered profile sketches) ---
    CardModel* c_m_box_loft = add_card(m_box_loft, "design_loft", _L("Loft"));
    m_hdr_loft = c_m_box_loft->title();
    c_m_box_loft->note(_L("Profiles (check 2+, in order):"));
    m_loft_list = c_m_box_loft->make_checklist();
    
    m_loft_list->Bind(wxEVT_CHECKLISTBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_loft->wide(m_loft_list);
    
    {    m_loft_mode = c_m_box_loft->make_combo();
    
        m_loft_mode->Append(_L("New body"));
   // same four words as Extrude
        m_loft_mode->Append(_L_CONTEXT("Join", "Boolean Mode"));
    
        m_loft_mode->Append(_L_CONTEXT("Cut", "Boolean Mode"));
    
        m_loft_mode->Append(_L("Intersect"));
    
        m_loft_mode->SetSelection(0);
    c_m_box_loft->row(_L("Result"), m_loft_mode);
    
    }    m_loft_ruled = c_m_box_loft->make_check();
    
    {    c_m_box_loft->row(_L("Ruled (straight) sections"), m_loft_ruled);
    m_loft_start_cond = c_m_box_loft->make_combo();
    
        m_loft_start_cond->Append(_L("Contact"));
    
        m_loft_start_cond->Append(_L("Normal to profile"));
    
        m_loft_start_cond->SetSelection(0);
    
        m_loft_start_cond->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_loft->row(_L("Start condition"), m_loft_start_cond);
    m_loft_end_cond = c_m_box_loft->make_combo();
    
        m_loft_end_cond->Append(_L("Contact"));
    
        m_loft_end_cond->Append(_L("Normal to profile"));
    
        m_loft_end_cond->SetSelection(0);
    
        m_loft_end_cond->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_loft->row(_L("End condition"), m_loft_end_cond);
    
    }

    // --- Surface Extrude (sheet body from sketch) ---
    CardModel* c_m_box_surf_extrude = add_card(m_box_surf_extrude, "design_extrude", _L("Surface Extrude"));
    m_hdr_surf_extrude = c_m_box_surf_extrude->title();
    m_surf_extrude_sketch_label = c_m_box_surf_extrude->make_text(_L("Sketch: —"));
    m_surf_extrude_sketch_label->SetReference();
    c_m_box_surf_extrude->note_text(m_surf_extrude_sketch_label);
    
    {    m_surf_extrude_distance = c_m_box_surf_extrude->make_spin(10);
    c_m_box_surf_extrude->row(_L("Distance"), m_surf_extrude_distance);
    
    }
    // --- Surface Revolve (sheet body from sketch about axis) ---
    CardModel* c_m_box_surf_revolve = add_card(m_box_surf_revolve, "design_revolve", _L("Surface Revolve"));
    m_hdr_surf_revolve = c_m_box_surf_revolve->title();
    m_surf_revolve_profile_slot = c_m_box_surf_revolve->slot(_L("Profile"), _L("Click a sketch in the viewport"));
    m_surf_revolve_profile_slot->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_slot(m_surf_revolve_profile_slot); });
    m_surf_revolve_axis_slot = c_m_box_surf_revolve->slot(_L("Axis"), _L("Click a line of the sketch"));
    m_surf_revolve_axis_slot->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_slot(m_surf_revolve_axis_slot); });
    m_surf_revolve_hint = c_m_box_surf_revolve->make_text();
    c_m_box_surf_revolve->note_text(m_surf_revolve_hint);
    
    {    m_surf_revolve_angle = c_m_box_surf_revolve->make_spin(360.0, 1.0, 360.0);
    c_m_box_surf_revolve->row(_L("Angle (°)"), m_surf_revolve_angle);
    m_surf_revolve_axis = c_m_box_surf_revolve->make_combo();
    
        m_surf_revolve_axis->Append(_L("Plane X"));
    
        m_surf_revolve_axis->Append(_L("Plane Y"));
    
        m_surf_revolve_axis->SetSelection(0);
    c_m_box_surf_revolve->row(_L("Axis from list"), m_surf_revolve_axis);
    m_surf_revolve_axis->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) { m_surf_revolve_axis_chosen = true; if (m_armed_slot == m_surf_revolve_axis_slot) m_armed_slot = nullptr; e.Skip(); });
    m_surf_revolve_flip = c_m_box_surf_revolve->make_check();
    c_m_box_surf_revolve->row(_L("Flip direction"), m_surf_revolve_flip);
    
    }
    // --- Surface Loft (sheet skin through 2+ ordered profile sketches) ---
    CardModel* c_m_box_surf_loft = add_card(m_box_surf_loft, "design_loft", _L("Surface Loft"));
    m_hdr_surf_loft = c_m_box_surf_loft->title();
    c_m_box_surf_loft->note(_L("Profiles (check 2+, in order):"));
    m_surf_loft_list = c_m_box_surf_loft->make_checklist();
    
    m_surf_loft_list->Bind(wxEVT_CHECKLISTBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_surf_loft->wide(m_surf_loft_list);
    m_surf_loft_ruled = c_m_box_surf_loft->make_check();
    
    {    c_m_box_surf_loft->row(_L("Ruled (straight) sections"), m_surf_loft_ruled);
    
    }

    // --- Surface Fill (one-face sheet from sketch boundary) ---
    CardModel* c_m_box_surf_fill = add_card(m_box_surf_fill, "design_surface", _L("Surface Fill"));
    m_hdr_surf_fill = c_m_box_surf_fill->title();
    m_surf_fill_sketch_label = c_m_box_surf_fill->make_text(_L("Sketch: —"));
    m_surf_fill_sketch_label->SetReference();
    c_m_box_surf_fill->note_text(m_surf_fill_sketch_label);
    c_m_box_surf_fill->note(_L("Fills the sketch's closed boundary with a smooth face."));

    // --- Surface Offset (offset a sheet body) ---
    CardModel* c_m_box_surf_offset = add_card(m_box_surf_offset, "design_offset", _L("Surface Offset"));
    m_hdr_surf_offset = c_m_box_surf_offset->title();
    
    {    m_surf_offset_body = c_m_box_surf_offset->make_combo();
    
        m_surf_offset_body->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_surf_offset->row(_L("Sheet body"), m_surf_offset_body);
    m_surf_offset_distance = c_m_box_surf_offset->make_spin(1.0, -100000.0, 100000.0);
    
        m_surf_offset_distance->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_surf_offset->row(_L("Offset"), m_surf_offset_distance);
    c_m_box_surf_offset->note(_L("Offsets a sheet body's shell. Positive = outward, negative = inward."));
    
    }
    // --- Thicken Surface (thicken a sheet body into a solid) ---
    CardModel* c_m_box_surf_thicken = add_card(m_box_surf_thicken, "design_thicken", _L("Thicken Surface"));
    m_hdr_surf_thicken = c_m_box_surf_thicken->title();
    
    {    m_surf_thicken_body = c_m_box_surf_thicken->make_combo();
    
        m_surf_thicken_body->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_surf_thicken->row(_L("Sheet body"), m_surf_thicken_body);
    m_surf_thicken_thickness = c_m_box_surf_thicken->make_spin(1.0, 0.01, 100000.0);
    
        m_surf_thicken_thickness->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_surf_thicken->row(_L("Thickness"), m_surf_thicken_thickness);
    m_surf_thicken_flip = c_m_box_surf_thicken->make_check();
    
        m_surf_thicken_flip->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_surf_thicken->row(_L("Flip direction"), m_surf_thicken_flip);
    c_m_box_surf_thicken->note(_L("Thickens a sheet body into a solid. Flip reverses the direction."));
    
    }
    // --- Shell (hollow the current body to a wall thickness, removing one picked face) ---
    CardModel* c_m_box_shell = add_card(m_box_shell, "design_shell", _L_CONTEXT("Shell", "Design"));
    m_hdr_shell = c_m_box_shell->title();
    m_shell_thickness = c_m_box_shell->make_spin(2.0, 0.01, 100000.0);
    c_m_box_shell->row(_L("Thickness"), m_shell_thickness);
    m_shell_face_label = c_m_box_shell->make_text(_L("(all faces — closed hollow)"));
    m_shell_face_label->SetReference();   // optional: no face is a closed hollow
    c_m_box_shell->row(_L("Open face"), m_shell_face_label);
    m_shell_add_btn = c_m_box_shell->make_button(_L("Add picked face"));
    
    m_shell_add_btn->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);
    
    m_shell_add_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (m_sel_solid_face < 0) { set_status(StatusKind::Error, _L("Click a face on the body first, then Add picked face")); return; }
        if (std::find(m_shell_extra.begin(), m_shell_extra.end(), m_sel_solid_face) == m_shell_extra.end()) m_shell_extra.push_back(m_sel_solid_face);
        sync_face_list_labels();
        refresh_preview();
    });
    c_m_box_shell->row(wxString(), m_shell_add_btn);
    c_m_box_shell->note(_L("Pick a solid face to open it, then set the wall thickness."));

    // --- Draft (taper a single picked solid face about the body bottom) ---
    CardModel* c_m_box_draft = add_card(m_box_draft, "design_draft", _L("Draft"));
    m_hdr_draft = c_m_box_draft->title();
    m_draft_angle = c_m_box_draft->make_spin(5.0, -89.0, 89.0);
    c_m_box_draft->row(_L("Angle (°)"), m_draft_angle);
    m_draft_face_label = c_m_box_draft->make_text(_L("(pick a side face)"));
    m_draft_face_label->SetReference();
    c_m_box_draft->row(_L("Face"), m_draft_face_label);
    m_draft_add_btn = c_m_box_draft->make_button(_L("Add picked face"));
    
    m_draft_add_btn->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);
    
    m_draft_add_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (m_sel_solid_face < 0) { set_status(StatusKind::Error, _L("Click a face on the body first, then Add picked face")); return; }
        if (std::find(m_draft_extra.begin(), m_draft_extra.end(), m_sel_solid_face) == m_draft_extra.end()) m_draft_extra.push_back(m_sel_solid_face);
        sync_face_list_labels();
        refresh_preview();
    });
    c_m_box_draft->row(wxString(), m_draft_add_btn);
    c_m_box_draft->note(_L("Pick a side face, then set the draft angle. The face pivots about the body base."));

    // --- Transform (rigid move/rotate of an existing body) ---
    CardModel* c_m_box_transform = add_card(m_box_transform, "design_move", _L("Transform"));
    m_hdr_transform = c_m_box_transform->title();
    
    {    m_xf_body = c_m_box_transform->make_combo();
    
        m_xf_body->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Body"), m_xf_body);
    m_xf_dx = c_m_box_transform->make_spin(0.0, -100000.0, 100000.0);
    
        m_xf_dx->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Translate X"), m_xf_dx);
    m_xf_dy = c_m_box_transform->make_spin(0.0, -100000.0, 100000.0);
    
        m_xf_dy->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Translate Y"), m_xf_dy);
    m_xf_dz = c_m_box_transform->make_spin(0.0, -100000.0, 100000.0);
    
        m_xf_dz->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Translate Z"), m_xf_dz);
    m_xf_axis = c_m_box_transform->make_combo();
    
        m_xf_axis->Append(_L_CONTEXT("X", "Axis"));
    
        m_xf_axis->Append(_L_CONTEXT("Y", "Axis"));
    
        m_xf_axis->Append(_L_CONTEXT("Z", "Axis"));
    
        m_xf_axis->SetSelection(2);
  // default Z
        m_xf_axis->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Rotate axis"), m_xf_axis);
    m_xf_angle = c_m_box_transform->make_spin(0.0, -360.0, 360.0);
    
        m_xf_angle->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Angle (°)"), m_xf_angle);
    m_xf_pivot_x = c_m_box_transform->make_spin(0.0, -100000.0, 100000.0);
    
        m_xf_pivot_x->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Pivot X"), m_xf_pivot_x);
    m_xf_pivot_y = c_m_box_transform->make_spin(0.0, -100000.0, 100000.0);
    
        m_xf_pivot_y->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Pivot Y"), m_xf_pivot_y);
    m_xf_pivot_z = c_m_box_transform->make_spin(0.0, -100000.0, 100000.0);
    
        m_xf_pivot_z->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Pivot Z"), m_xf_pivot_z);
    m_xf_copy = c_m_box_transform->make_check();
    
        m_xf_copy->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_transform->row(_L("Keep original (make a copy)"), m_xf_copy);
    c_m_box_transform->note(_L("Translate and/or rotate the selected body. Rotation is applied about the pivot, then translation follows."));
    
    }
    // --- Mirror (reflect a body about a plane) ---
    CardModel* c_m_box_mirror = add_card(m_box_mirror, "design_mirror", _L_CONTEXT("Mirror", "Design"));
    m_hdr_mirror = c_m_box_mirror->title();
    
    {    m_mirror_body = c_m_box_mirror->make_combo();
    
        m_mirror_body->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_mirror->row(_L("Body"), m_mirror_body);
    m_mirror_plane = c_m_box_mirror->make_combo();
    
        m_mirror_plane->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_mirror->row(_L("Mirror plane"), m_mirror_plane);
    m_mirror_keep = c_m_box_mirror->make_check();
    
        m_mirror_keep->SetValue(true);
    
        m_mirror_keep->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_mirror->row(_L("Keep original"), m_mirror_keep);
    c_m_box_mirror->note(_L("Reflect the selected body about a plane. The mirror is always a new body; keeping the original gives you both."));
    
    }
    // --- Thicken (offset one solid face into a thin plate) ---
    CardModel* c_m_box_thicken = add_card(m_box_thicken, "design_thicken", _L("Thicken"));
    m_hdr_thicken = c_m_box_thicken->title();
    
    {    m_thicken_body = c_m_box_thicken->make_combo();
    
        m_thicken_body->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_thicken->row(_L("Body"), m_thicken_body);
    m_thicken_face_label = c_m_box_thicken->make_text(_L("(pick a solid face)"));
    m_thicken_face_label->SetReference();
    c_m_box_thicken->row(_L("Face"), m_thicken_face_label);
    m_thicken_thickness = c_m_box_thicken->make_spin(2.0, 0.01, 100000.0);
    
        m_thicken_thickness->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_thicken->row(_L("Thickness"), m_thicken_thickness);
    m_thicken_flip = c_m_box_thicken->make_check();
    
        m_thicken_flip->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_thicken->row(_L("Flip direction"), m_thicken_flip);
    c_m_box_thicken->note(_L("Pick a solid face and offset it into a new thin body. Not for sheet bodies — use Thicken Surface for those."));
    
    }
    // --- Rib (thin wall from an open sketch line, fused to a body) ---
    CardModel* c_m_box_rib = add_card(m_box_rib, "design_rib", _L_CONTEXT("Rib", "Design"));
    m_hdr_rib = c_m_box_rib->title();
    
    {    m_rib_body = c_m_box_rib->make_combo();
    
        m_rib_body->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_rib->row(_L("Target body"), m_rib_body);
    m_rib_sketch = c_m_box_rib->make_combo();
    
        m_rib_sketch->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_rib->row(_L("Sketch"), m_rib_sketch);
    m_rib_entity = c_m_box_rib->make_spin(0, 0, 999);
    m_rib_entity->SetDigits(0);
    
        m_rib_entity->SetRange(0, 999);
    
        m_rib_entity->SetValue(0);
    
        m_rib_entity->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_rib->row(_L("Entity index"), m_rib_entity);
    m_rib_thickness = c_m_box_rib->make_spin(2.0, 0.01, 100000.0);
    
        m_rib_thickness->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_rib->row(_L("Thickness"), m_rib_thickness);
    m_rib_depth = c_m_box_rib->make_spin(10.0, 0.01, 100000.0);
    
        m_rib_depth->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_rib->row(_L("Depth"), m_rib_depth);
    c_m_box_rib->note(_L("Grow a thin wall from an open sketch Line entity, fused to the target body. Entity index is the position of the open Line in the sketch."));
    
    }

    // --- Sheet metal (rule, base flange, edge flange, contour flange, hem, unfold, refold) ---
    {
        CardModel* c = add_card(m_box_sheet, "design_sheet", _L("Sheet metal"));
        m_hdr_sheet = c->title();
        c->foldable("sheet");   // the arrow hides every row below; the groups pick which rows the mode shows
        add_fold_key("sheet");
        auto spin = [this, c](const wxString& label, double v, double lo, double hi) {
            NumField* sp = c->spin(label, v, lo, hi);
            sp->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
            return sp;
        };

        m_sheet_mode = c->combo(_L("Operation"));
        m_sheet_mode->Append(_L("Rule"));
        m_sheet_mode->Append(_L("Base flange"));
        m_sheet_mode->Append(_L("Edge flange"));
        m_sheet_mode->Append(_L("Contour flange"));
        m_sheet_mode->Append(_L("Hem"));
        m_sheet_mode->Append(_L("Unfold"));
        m_sheet_mode->Append(_L("Refold"));
        m_sheet_mode->SetSelection(1);
        m_sheet_mode->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
            sheet_sync_mode();
            refresh_preview();
        });

        m_sheet_g_rule = c->begin_group();
        m_sheet_t   = spin(_L("Thickness"), 2.5, 0.01, 1000.0);
        m_sheet_r   = spin(_L("Bend radius (0 = thickness)"), 0.0, 0.0, 1000.0);
        m_sheet_k   = spin(_L("K-factor"), 0.44, 0.0, 1.0);
        m_sheet_gap = spin(_L("Hem gap"), 0.01, 0.0, 100.0);
        c->end_group();

        m_sheet_g_sketch = c->begin_group();
        m_sheet_sketch = c->combo(_L("Sketch"));
        m_sheet_sketch->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
        c->end_group();

        m_sheet_g_edges = c->begin_group();
        m_sheet_edges_label = c->text(_L("Edges"), _L("(click the sheet's end edge)"));
        m_sheet_edges_label->SetReference();
        c->end_group();

        m_sheet_g_flange = c->begin_group();
        m_sheet_height = spin(_L("Height"), 20.0, 0.01, 100000.0);
        m_sheet_angle  = spin(_L("Angle"), 90.0, 1.0, 170.0);
        c->end_group();

        m_sheet_g_len = c->begin_group();
        m_sheet_len_label = c->make_text(_L("Width"));
        m_sheet_len = c->make_spin(20.0, 0.01, 100000.0);
        m_sheet_len->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
        c->row_t(m_sheet_len_label, m_sheet_len);
        c->end_group();

        m_sheet_g_unfold = c->begin_group();
        m_sheet_unfold = c->combo(_L("Unfold"));
        m_sheet_unfold->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
        c->end_group();

        m_sheet_g_flip = c->begin_group();
        m_sheet_flip = c->check(_L("Flip direction"));
        m_sheet_flip->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent&) { refresh_preview(); });
        c->end_group();

        m_sheet_hint = c->note(wxString());
    }

    // --- Project (project body edges onto a plane as sketch entities) ---
    CardModel* c_m_box_project = add_card(m_box_project, "design_sketch", _L_CONTEXT("Project", "Design"));
    m_hdr_project = c_m_box_project->title();
    
    {    m_proj_source_body = c_m_box_project->make_combo();
    
        m_proj_source_body->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_project->row(_L("Source"), m_proj_source_body);
    m_proj_face_label = c_m_box_project->make_text(_L("(all edges)"));
    m_proj_face_label->SetReference();
    c_m_box_project->row(_L("Face"), m_proj_face_label);
    m_proj_plane = c_m_box_project->make_combo();
    
        populate_plane_choices(m_proj_plane);
    
        m_proj_plane->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_project->row(_L("Target plane"), m_proj_plane);
    c_m_box_project->note(_L("Project the edges of a body, or a whole sketch (Use), onto a plane. A projected sketch stays linked: edit the original and the projection follows. Pick a face to project only its edges, or leave the face empty to project the whole body."));
    
    }
    // --- Delete Face (remove faces, heal the solid) ---
    CardModel* c_m_box_delete_face = add_card(m_box_delete_face, "design_delete", _L("Delete Face"));
    m_hdr_delete_face = c_m_box_delete_face->title();
    
    {    m_del_face_body = c_m_box_delete_face->make_combo();
    
        m_del_face_body->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_delete_face->row(_L("Body"), m_del_face_body);
    m_del_face_add_btn = c_m_box_delete_face->make_button(_L("Add picked face"));
    
        m_del_face_add_btn->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);
    
        m_del_face_add_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            // Say why nothing happened. Clicking with no face picked would otherwise be a silent
            // no-op, which is indistinguishable from the button being broken.
            if (m_sel_solid_face < 0) {
                set_status(StatusKind::Error, _L("Click a face on the body first, then Add picked face"));
                return;
            }
            // Adding the same face twice puts a duplicate id in delete_faces, which the
            // defeaturing algorithm has no reason to cope with. Re-clicking is a no-op, not an error.
            if (std::find(m_del_faces.begin(), m_del_faces.end(), m_sel_solid_face) != m_del_faces.end()) {
                set_status(StatusKind::Info, wxString::Format(_L("Face %d is already in the list"), m_sel_solid_face));
                return;
            }
            {
                m_del_faces.push_back(m_sel_solid_face);
                wxString s;
                for (size_t i = 0; i < m_del_faces.size(); ++i) {
                    if (i > 0) s += ", ";
                    s += wxString::Format(_L("Face %d"), m_del_faces[i]);
                }
                m_del_face_list->SetLabel(s.empty() ? _L("(none)") : s);
                m_del_face_list->Refresh();
                refresh_preview();
            }
        });
    c_m_box_delete_face->row(_L("Faces to delete"), m_del_face_add_btn);
    m_del_face_list = c_m_box_delete_face->make_text(_L("(none)"));
    c_m_box_delete_face->row(wxString(), m_del_face_list);
    c_m_box_delete_face->note(_L("Pick a solid face, then click 'Add picked face' to accumulate faces. Confirm to remove all listed faces and heal the solid."));
    
    }
    // --- Helix (helical curve) ---
    CardModel* c_m_box_helix = add_card(m_box_helix, "design_thread", _L("Helix"));
    m_hdr_helix = c_m_box_helix->title();
    
    {    m_helix_plane = c_m_box_helix->make_combo();
    
        populate_plane_choices(m_helix_plane);
    
        m_helix_plane->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_helix->row(_L_CONTEXT("Plane", "Design"), m_helix_plane);
    m_helix_radius = c_m_box_helix->make_spin(10.0, 0.01, 10000.0);
    
        m_helix_radius->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_helix->row(_L("Radius"), m_helix_radius);
    m_helix_pitch = c_m_box_helix->make_spin(5.0, 0.01, 10000.0);
    
        m_helix_pitch->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_helix->row(_L("Pitch"), m_helix_pitch);
    m_helix_height = c_m_box_helix->make_spin(20.0, 0.01, 10000.0);
    
        m_helix_height->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_helix->row(_L("Height"), m_helix_height);
    m_helix_left_handed = c_m_box_helix->make_check();
    
        m_helix_left_handed->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent&) { refresh_preview(); });
    c_m_box_helix->row(_L("Left-handed"), m_helix_left_handed);
    m_helix_taper = c_m_box_helix->make_spin(0.0, -89.0, 89.0);
    
        m_helix_taper->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    c_m_box_helix->row(_L("Taper (°)"), m_helix_taper);
    c_m_box_helix->note(_L("A helical curve (spring path). Use as a sweep path to build springs, coils, or augers."));
    
    }
    // --- Axis (datum axis: line through two points or derived from geometry) ---
    CardModel* c_m_box_axis = add_card(m_box_axis, "design_line", _L("Axis"));
    m_hdr_axis = c_m_box_axis->title();
    
    {    m_axis_type = c_m_box_axis->make_combo();
    
        for (const wxString& t : { _L("Two points"), _L("Face normal"), _L("Cylinder centerline"),
                                   _L("Plane intersection"), _L("Along edge") })
            m_axis_type->Append(t);
    
        m_axis_type->SetSelection(0);
    c_m_box_axis->note(_L("Axis type"));
    c_m_box_axis->wide(m_axis_type);
    

    c_m_box_axis->pick(_L("Pick Face"), m_axis_pick_face, m_axis_face_lbl, _L("(none)"));
    m_axis_pick_face->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_axis_pick(AxisPick::Face); });
    
    c_m_box_axis->pick(_L("Pick Edge"), m_axis_pick_edge, m_axis_edge_lbl, _L("(none)"));
    m_axis_pick_edge->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_axis_pick(AxisPick::Edge); });
    m_axis_plane_a = c_m_box_axis->make_combo();
    
        populate_plane_choices(m_axis_plane_a);
    c_m_box_axis->row(_L("Plane A"), m_axis_plane_a);
    m_axis_plane_b = c_m_box_axis->make_combo();
    
        populate_plane_choices(m_axis_plane_b);
    c_m_box_axis->row(_L("Plane B"), m_axis_plane_b);
    m_axis_p1x = c_m_box_axis->make_spin(0.0, -100000.0, 100000.0);
    m_axis_p1y = c_m_box_axis->make_spin(0.0, -100000.0, 100000.0);
    m_axis_p1z = c_m_box_axis->make_spin(0.0, -100000.0, 100000.0);
    c_m_box_axis->row(_L("Point 1 X"), m_axis_p1x);
    c_m_box_axis->row(_L("Point 1 Y"), m_axis_p1y);
    c_m_box_axis->row(_L("Point 1 Z"), m_axis_p1z);
    m_axis_p2x = c_m_box_axis->make_spin(10.0, -100000.0, 100000.0);
    m_axis_p2y = c_m_box_axis->make_spin(0.0, -100000.0, 100000.0);
    m_axis_p2z = c_m_box_axis->make_spin(0.0, -100000.0, 100000.0);
    c_m_box_axis->row(_L("Point 2 X"), m_axis_p2x);
    c_m_box_axis->row(_L("Point 2 Y"), m_axis_p2y);
    c_m_box_axis->row(_L("Point 2 Z"), m_axis_p2z);
    
    }
    // --- CoordSys (datum coordinate system: point + orthonormal frame) ---
    {
        CardModel* c = add_card(m_box_coordsys, "design_point", _L("Coordinate system"));
        m_hdr_coordsys = c->title();
        c->note(_L("Type"));
        m_coordsys_type = c->make_combo();
        for (const wxString& t : { _L("Point (world)"), _L("Face + direction") })
            m_coordsys_type->Append(t);
        m_coordsys_type->SetSelection(0);
        c->wide(m_coordsys_type);

        c->note(_L("Body"));
        m_cs_body = c->make_combo();
        m_cs_body->Append(_L("(all)"));
        m_cs_body->SetSelection(0);
        m_cs_body->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
            if (m_viewport) m_viewport->set_xray_focus(m_cs_body->GetSelection() - 1);
        });
        c->wide(m_cs_body);
        c->note(_L("Restrict picking to one body — the others go see-through and stop catching clicks"));

        m_cs_x = c->spin(_L_CONTEXT("X", "Axis"), 0.0, -100000.0, 100000.0);
        m_cs_y = c->spin(_L_CONTEXT("Y", "Axis"), 0.0, -100000.0, 100000.0);
        m_cs_z = c->spin(_L_CONTEXT("Z", "Axis"), 0.0, -100000.0, 100000.0);

        c->pick(_L("Pick Face"), m_cs_pick_face, m_cs_face_lbl, _L("(none)"));
        m_cs_pick_face->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_coordsys_pick(CoordSysPick::Face); });

        // ponytail: edge pick for CoordSys with rotation-direction hint
        c->pick(_L("Edge (sets in-plane direction)"), m_cs_pick_edge, m_cs_edge_lbl, _L("(none)"));
        m_cs_pick_edge->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { arm_coordsys_pick(CoordSysPick::Edge); });
        c->row(wxString(), c->make_text(_L("Without an edge the frame takes X from the face's first edge — pick one to choose it yourself")));

        m_cs_hx = c->spin(_L("X direction X"), 1.0, -100000.0, 100000.0);
        m_cs_hy = c->spin(_L("X direction Y"), 0.0, -100000.0, 100000.0);
        m_cs_hz = c->spin(_L("X direction Z"), 0.0, -100000.0, 100000.0);
    }

    // --- Mate (assembly: align two coordinate systems) ---
    {
        CardModel* c = add_card(m_box_mate, "design_c_coincident", _L("Mate"));
        m_hdr_mate = c->title();

        m_mate_kind = c->combo(_L("Kind"));
        m_mate_kind->Append(_L("Fastened — 6 DOF locked, B driven onto A exactly"));
        m_mate_kind->Append(_L("Planar — z aligned, offset distance; free in-plane slide"));
        m_mate_kind->Append(_L("Revolute — axes collinear; free rotation about z"));
        m_mate_kind->Append(_L("Slider — orientation locked; free axial slide"));
        m_mate_kind->Append(_L("Cylindrical — axes collinear; free spin + axial slide"));
        m_mate_kind->SetSelection(0);

        // Populate the CoordSys pickers on open; show "A (fixed)" and "B (moves)" combos.
        m_mate_cs_a = c->combo(_L("A (fixed)"));
        m_mate_cs_b = c->combo(_L("B (moves)"));

        m_offset_label = c->make_text(_L("Offset"));
        m_mate_offset = c->make_spin(0.0, -100000.0, 100000.0);
        c->row_t(m_offset_label, m_mate_offset);

        m_angle_label = c->make_text(_L("Angle °"));
        m_mate_angle = c->make_spin(0.0, -360.0, 360.0);
        c->row_t(m_angle_label, m_mate_angle);

        m_mate_flip = c->check(_L("Flip (oppose z axes)"));

        // Retitle offset/angle labels when the kind changes.
        m_mate_kind->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) {
            const int kind = m_mate_kind->GetSelection();
            switch (kind) {
            case 0: // Fastened
                m_offset_label->SetLabel(_L("Offset"));
                m_angle_label->SetLabel(_L("Angle °"));
                break;
            case 1: // Planar
                m_offset_label->SetLabel(_L("Plane distance"));
                m_angle_label->SetLabel(_L("Angle °"));
                break;
            case 2: // Revolute
                m_offset_label->SetLabel(_L("Axial position"));
                m_angle_label->SetLabel(_L("Angle °"));
                break;
            case 3: // Slider
                m_offset_label->SetLabel(_L("Axial position"));
                m_angle_label->SetLabel(_L("Angle °"));
                break;
            case 4: // Cylindrical
                m_offset_label->SetLabel(_L("Axial position"));
                m_angle_label->SetLabel(_L("Angle °"));
                break;
            }
            refresh_preview();
            e.Skip();
        });
    }
    // Refresh the confirm state whenever the mate inputs change.
    m_mate_cs_a->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    m_mate_cs_b->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { refresh_preview(); });
    m_mate_offset->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    m_mate_angle->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent&) { refresh_preview(); });
    m_mate_flip->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent&) { refresh_preview(); });

    // --- Expression binding card (visible during feature edit only) ---
    // Lets the user bind a numeric field to a document-variable expression. Field-name
    // combo is populated per feature type and is editable for power users. Set applies
    // the binding with checkpoint+recompute+undo-on-failure; Clear removes it.
    {
        CardModel* c = add_card(m_box_expr, "design_constrain", _L("Expression"));

        // The only editable choice in this panel: what the user types names a field the list does not
        // hold, which is what makes the feature types without a mapped list reachable at all.
        m_expr_field = c->make_combo();
        m_expr_field->SetEditable(true);
        c->row(_L("Field"), m_expr_field);

        m_expr_text = c->make_edit();
        m_expr_text->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { on_set_expr(); });
        c->row(_L("Expr"), m_expr_text);

        m_expr_set_btn   = c->make_button(_L("Set"));
        m_expr_clear_btn = c->make_button(_L("Clear"));
        m_expr_set_btn->Bind(wxEVT_BUTTON,   [this](wxCommandEvent&) { on_set_expr(); });
        m_expr_clear_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { on_clear_expr(); });
        c->buttons(m_expr_set_btn, m_expr_clear_btn);

        m_expr_status = c->note(_L("(no bindings)"));
        m_expr_status->SetForegroundColour(dp_sec_text());
    }

    // --- Docked value-entry card (Onshape Button->Dialog->Confirm for dimensions) ---
    {
        // Header title doubles as the operation label (set by request_value()).
        CardModel* c = add_card(m_box_value, "design_constrain", _L("Value"));
        m_value_label = c->title();
        // Enter applies it (the natural CAD-dimension gesture), not only the Confirm button. A plain text
        // field, not a spin: the value is formatted here, so the decimals are always '.'.
        m_value_input = c->make_edit();
        m_value_input->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { confirm_value(); });
        c->row(_L("Value"), m_value_input);
    }

    // --- Sketch-entry card (Phase 3): plane/orientation, opens on "New sketch",
    //     persists until Finish. The toolbar holds only the drawing tools. ---
    {
        CardModel* c = add_card(m_box_sketch_session, "design_sketch", _L("Sketch"));
        m_hdr_sketch_session = c->title();
        // NO plane dropdown. The sketch plane comes from what is picked in the VIEWPORT — a face
        // on a solid, or one of the reference-plane ghosts — because that is where the user is
        // looking and pointing. A combo duplicated that decision somewhere the geometry could not
        // see it, and once a face could be picked it went further and displayed a stale row that
        // contradicted the real target. e1p.
        // A member, not a local: it names the plane the session opened on, which is known only
        // when it opens (start_sketch_on_target writes it), so the card and the status line agree.
        m_sketch_hint = c->note(_L("Pick a tool, or press Menu for the list."));
        m_sketch_hint->SetForegroundColour(dp_sec_text());
    }

    // --- Constraint-manager card (C3.4): the open sketch's constraints, one row each, laid out
    //     as the Feature tree's rows are: the constraint's icon and name, then Zoom to selection
    //     and Delete. A row and the constraint's badge on the canvas are one selection. Shown
    //     while a sketch is open and in Constrain mode; rebuilt by rebuild_constraint_list().
    {
        CardModel* c = add_card(m_box_constraints, "design_constrain", _L("Constraints"));
        m_hdr_constraints = c->title();
        c->foldable("constraints");
        add_fold_key("constraints");
        // The rows scroll past eight: a constrained sketch has dozens, and an unbounded list pushed the whole panel off screen.
        m_constraint_list = c->make_rows(8);
    }
    // A row picked here selects its constraint on the canvas, whose report of the change
    // (on_constraint_selected) finds the list already on that row.
    m_constraint_list->on_select = [this] {
        if (m_viewport) m_viewport->select_sketch_constraint(m_constraint_list->selection());
    };
    m_constraint_list->on_action = [this](int row, int id) {
        switch (id) {
        case RowZoom:   zoom_to_constraint(row); break;
        case RowDelete: delete_constraint(row);  break;
        }
    };
    m_constraint_list->on_menu = [this](int row, const wxPoint& screen) {
        wxMenu    menu;
        const int id_zoom = wxWindow::NewControlId();
        const int id_del  = wxWindow::NewControlId();
        menu.Append(id_zoom, _L("Zoom to selection"));
        menu.AppendSeparator();
        menu.Append(id_del, _L("Delete constraint"));
        menu.Bind(wxEVT_MENU, [this, row](wxCommandEvent&) { zoom_to_constraint(row); }, id_zoom);
        menu.Bind(wxEVT_MENU, [this, row](wxCommandEvent&) { delete_constraint(row); }, id_del);
        popup_menu(*this, menu, ScreenToClient(screen));
    };


    // Feature tree card. What acts on one feature sits on that feature's row; the header keeps reordering and the
    // interference check.
    {
        m_list_cards.emplace_back(new CardModel("design_sketch", _L("Feature tree")));
        m_tree_box = m_list_cards.back().get();
        m_tree_box->set_sink(m_form);
        m_hdr_tree = m_tree_box->title();
        m_tree_box->foldable("tree");
        add_fold_key("tree");
        // The Origin and Bed switches sit on the card itself, above the features' own list: view switches, not history. A
        // list of their own so they stay put while the features scroll, and a non-selectable one because selecting them
        // would do nothing: only their eyes answer.
        m_pinned = m_tree_box->make_rows(3, false);
        // Sized to its rows, so a short history wastes no block, and scrolling past 9 features.
        m_tree = m_tree_box->make_rows(9);
        m_tree->filterable = true;
    }

    m_pinned->on_action = [this](int row, int) {
        if (row == kBedRow)
            toggle_bed();
        else if (row == kOriginRow)
            toggle_origin();
        else if (row == kToolbarRow)
            toggle_toolbar();
    };
    // Exactly what the eye does, named.
    m_pinned->on_menu = [this](int row, const wxPoint& screen) {
        wxMenu     menu;
        const int  id_toggle = wxWindow::NewControlId();
        menu.Append(id_toggle, row == kBedRow ? bed_toggle_text(m_show_bed)
                             : row == kToolbarRow ? toolbar_toggle_text(m_show_toolbar)
                             : origin_toggle_text(m_show_origin));
        menu.Bind(wxEVT_MENU, [this, row](wxCommandEvent&) {
            if (row == kBedRow) toggle_bed();
            else if (row == kToolbarRow) toggle_toolbar();
            else toggle_origin();
        }, id_toggle);
        popup_menu(*this, menu, ScreenToClient(screen));
    };

    // Selecting a feature that leaves a body (Extrude, Fillet, Chamfer, Hole, ...) lights the
    // faces it made in the viewport — the fillet's round, not the whole part it sits on.
    m_tree->on_select = [this] {
        if (!m_viewport) return;
        // Picking a feature drops any body selection, so the two lists never both claim to be
        // "the target" — but ONLY when this tree has a selection. Each list notifies on every
        // change, so clicking a body row runs apply_body_row, whose m_tree->unselect() fires
        // THIS handler, which would otherwise clear the body row the user had just clicked.
        if (m_parts && m_tree->selection() != wxNOT_FOUND) m_parts->unselect();
        const int sel = tree_selection();
        // Likewise a viewport pick, which would be drawn just like the feature's faces. Not while
        // a card is open: the card reads that pick.
        if (sel != wxNOT_FOUND && m_active == Tool::None)
            drop_solid_pick();   // not the loop pick: clicking a sketch loop selects its row
        request_feature_highlight();
        // A conflicting mate says WHY on selection, and names the one action that resolves it.
        // Suppress is the generic per-feature enable toggle (the eye), so the answer is already
        // one click away on a row the user has just selected — the message points at it instead
        // of describing a problem with no way out.
        if (const std::string* why = (sel >= 0) ? mate_conflict_reason(sel) : nullptr) {
            set_status(StatusKind::Error, wxString::Format(_L("%s. Click the eye icon to suppress this mate."), wxString::FromUTF8(*why)));
        } else if (sel >= 0 && sel < int(m_doc.features.size())) {
            // Name the two gestures the row supports, because neither is visible on it.
            set_status(StatusKind::Info, wxString::Format(
                _L("%s selected — F2 or right-click renames it, double-click edits it"),
                wxString::FromUTF8(m_doc.features[sel].name)));
        }
    };

    // Double-click a row = Edit, the same gesture that re-opens a committed sketch on the canvas.
    m_tree->on_activate = [this] {
        if (tree_selection() != wxNOT_FOUND) on_edit_feature();
    };

    // The row's own Zoom to selection / Edit / Show-hide / Delete, on the row the click selected.
    // The body list is cleared here too, not left to on_select, which re-clicking the selected row
    // does not run: a body row still selected would be what on_toggle_visibility acts on.
    m_tree->on_action = [this](int row, int id) {
        if (m_parts) m_parts->unselect();
        // The action cell does not select its row (only the label does), and Edit / Show-hide / Delete act on the SELECTION: without
        // this every eye toggled whichever row was selected before, typically the first sketch.
        m_tree->select(row);
        switch (id) {
        case RowZoom:       zoom_to_feature(row);   break;
        case RowEdit:       on_edit_feature();      break;
        case RowVisibility: on_toggle_visibility(); break;
        case RowDelete:     on_delete_feature();    break;
        }
    };

    // Right-click a row: everything a row can do. Renaming had no discoverable route at all — a
    // double-click is Edit, and F2 is a function key nothing announces. A user who wants to name
    // a sketch tries the row, and the row answers.
    m_tree->on_menu = [this](int row, const wxPoint& screen) {
        // EVERYTHING A ROW CAN DO, in one place. The row's icons are the quick bar, but the menu
        // is the reference: the element you click answers with what applies to it, and a menu
        // grows without spending an icon nobody recognises. Split into what the row IS (name,
        // contents), where it SITS (order, visibility) and what removes it.
        wxMenu menu;
        const int id_rename = wxWindow::NewControlId();
        const int id_edit   = wxWindow::NewControlId();
        const int id_up     = wxWindow::NewControlId();
        const int id_down   = wxWindow::NewControlId();
        const int id_vis    = wxWindow::NewControlId();
        const int id_zoom   = wxWindow::NewControlId();
        const int id_art    = wxWindow::NewControlId();
        const int id_del    = wxWindow::NewControlId();
        menu.Append(id_rename, _L("Rename\tF2"));
        menu.Append(id_edit,   _L("Edit"));
        // Scale artwork acts on THIS feature's imported outline, so it belongs to the row and
        // is offered only where it means something, not inside the header's Move button, which
        // moves a body: that would be two different subjects on one icon.
        const bool art = row < int(m_doc.features.size()) &&
                         !m_doc.features[row].imported_regions.empty();
        if (art) menu.Append(id_art, _L("Scale artwork"));
        menu.AppendSeparator();
        menu.Append(id_up,     _L("Move up"));
        menu.Append(id_down,   _L("Move down"));
        menu.Append(id_vis,    _L("Show / hide"));
        // Offered where the row's own icon is: on a row with something to frame.
        const bool zoom = can_zoom_to_feature(row);
        if (zoom) menu.Append(id_zoom, _L("Zoom to selection"));
        menu.AppendSeparator();
        const int id_canvas = wxWindow::NewControlId();
        menu.Append(id_canvas, _L("Draw the tree on the canvas"));
        menu.AppendSeparator();
        menu.Append(id_del,    _L("Delete"));
        menu.Bind(wxEVT_MENU, [this](wxCommandEvent&) { set_imgui_tree(true); }, id_canvas);
        menu.Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_verb_actions["btn:rename"](); }, id_rename);
        menu.Bind(wxEVT_MENU, [this](wxCommandEvent&) { on_edit_feature(); },      id_edit);
        menu.Bind(wxEVT_MENU, [this](wxCommandEvent&) { on_move_feature(-1); },    id_up);
        menu.Bind(wxEVT_MENU, [this](wxCommandEvent&) { on_move_feature(+1); },    id_down);
        menu.Bind(wxEVT_MENU, [this](wxCommandEvent&) { on_toggle_visibility(); }, id_vis);
        menu.Bind(wxEVT_MENU, [this](wxCommandEvent&) { on_delete_feature(); },    id_del);
        if (art)
            menu.Bind(wxEVT_MENU, [this, row](wxCommandEvent&) {
                reset_edit_state();
                edit_art_placement(row);
            }, id_art);
        if (zoom)
            menu.Bind(wxEVT_MENU, [this, row](wxCommandEvent&) { zoom_to_feature(row); }, id_zoom);
        popup_menu(*this, menu, ScreenToClient(screen));
    };

    // In-place rename of a feature row (F2, the offer's Rename verb, or the row's menu). The name
    // is what makes a tree of eight sketches readable, and the tree row IS the object — so
    // renaming belongs on the row, not in a side-panel field. The list hands the name over after
    // its editor's events have finished, so rebuilding the rows here is safe.
    m_tree->on_rename = [this](int row, const wxString& name) {
        rename_feature(row, std::string(name.ToUTF8().data()));
    };

    // The header keeps what is not one row's own action: reordering, which moves the selected feature among the others,
    // and the interference check, which reports on every body.
    // NO Move here. Moving a body is not a feature-row action — this header sits over the FEATURE tree, and the button had
    // to guess its subject from whatever happened to be selected. It lives where a body lives: on each body's row in the
    // Bodies list, and in the offer for a selected body. Scaling imported artwork, which shared this button, moved to the
    // row's own menu.
    m_tree_box->header_button("design_moveup",   _L("Move up"),   [this] { on_move_feature(-1); });
    m_tree_box->header_button("design_movedown", _L("Move down"), [this] { on_move_feature(+1); });
    m_tree_box->header_button("color_palette",   _L("Check interference — find overlapping bodies"), [this] { on_check_interference(); });

    // Parts list (Onshape's Features + Parts split). Bodies used to be appended after the features INSIDE the feature tree,
    // so they were pushed out of view as the history grew — with no way to select a body at all. Their own list keeps them
    // reachable regardless.
    {
        m_list_cards.emplace_back(new CardModel("design_extrude", _L("Bodies")));
        m_parts_box = m_list_cards.back().get();
        m_parts_box->set_sink(m_form);
        m_parts_label = m_parts_box->title();
        m_parts_box->foldable("bodies");
        add_fold_key("bodies");
        // The bodies card header carries the body actions that are not one row's own. Boolean is the one body-body operation,
        // gated through on_boolean_tool, and Colour recolours the selected body, resolving it itself (on_set_body_color), so
        // nothing here decides policy. Move, Show/hide and Delete act on one body, so they sit on its row.
        m_parts_box->header_button("design_boolean", _L("Boolean — join, subtract or intersect with another body"), [this] { on_boolean_tool(); });
        m_parts_box->header_button("color_palette",  _L("Color"), [this] { on_set_body_color(); });
        m_parts = m_parts_box->make_rows(6);   // scrolls past 6
        m_parts->swatch = [this](int b) {   // the body's colour in the view, so a row and its body match
            if (m_viewport == nullptr) return wxColour();
            const ColorRGBA c = m_viewport->body_color(b);
            return wxColour(c.r_uchar(), c.g_uchar(), c.b_uchar());
        };
        // Start hidden: a fresh document has no bodies, and refresh_parts() only runs on the first tree rebuild.
        m_parts_box->Show(false);
    }
    // Taking a body from the list means the SAME state change however it was asked for, so the
    // normalisation lives here and not inside a selection handler. That distinction is not
    // pedantry: selecting a row that is ALREADY selected notifies nobody, so code that ran only
    // on selection would leave a stale vertex/edge from an earlier viewport pick in place — and
    // offer_selection_kind() tests vertex FIRST, so right-clicking the body row would serve the
    // VERTEX offer (Fillet greyed, Mirror in place of Repeat) while the row sat highlighted.
    auto apply_body_row = [this](int b) {
        if (!m_viewport || b < 0) return;
        // One selection at a time: a body row and a feature row mean different things to the
        // op bar, so clear the feature tree's highlight when a body takes over.
        if (m_tree) m_tree->unselect();
        m_viewport->select_body(b);              // also drops the vertex/edge marker
        m_sel_solid_body   = b;
        m_sel_solid_face   = m_sel_solid_edge = -1;
        m_sel_solid_vertex = false;
        m_pick_face = m_pick_face_body = -1;   // chosen from the list, no face was pointed at
        set_status(StatusKind::Info, wxString::Format(_L("Body %d selected — right-click for what applies to it"), b + 1));
    };
    m_parts->on_select = [this, apply_body_row] { apply_body_row(tree_body_selection()); };
    // The row's own Zoom to selection / Move / Show-hide / Delete. apply_body_row runs
    // unconditionally, as for the menu below: a face picked in the viewport since the row was
    // selected has moved m_sel_solid_body, which is the body on_move_body and on_delete_body act
    // on.
    m_parts->on_action = [this, apply_body_row](int row, int id) {
        m_parts->select(row);   // see m_tree->on_action: the action cell does not select its row
        apply_body_row(row);
        switch (id) {
        case RowZoom:       zoom_to_body(row);      break;
        case RowMove:       on_move_body();         break;
        case RowVisibility: on_toggle_visibility(); break;
        case RowDelete:     on_delete_body();       break;
        }
    };
    // The third door onto the offer, after the viewport right-click and the Menu key. A body ROW
    // is an unambiguous body, so the offer reports BodySolid and the body verbs act on the row you
    // can see highlighted. That is the confirmation a face pick cannot give: pointing at a face
    // lights the face, never the body the verb will actually change. The status line above has
    // been promising this right-click since before it existed.
    m_parts->on_menu = [this, apply_body_row](int row, const wxPoint& screen) {
        apply_body_row(row);   // unconditional — see above
        // From inside the event, as the feature rows do, never CallAfter'd: wxGTK sends the
        // context menu on the right PRESS, and a menu GTK pops after that event has finished
        // has no trigger time, so the button's release closes it the moment it opens.
        show_offer_menu(screen);
    };
    // Renaming a BODY names the body itself. It does NOT rename the feature that created it:
    // an Extrude, a Cut and a Fillet all land on one body, so source_feature is one operation in
    // its history and renaming that is renaming the wrong object — reported, correctly, as "you
    // consider the extrusion = the body". CadBody::user_name is carried across recompute() by
    // index and written into the recipe, so the name outlives both the rebuild and the save.
    m_parts->on_rename = [this](int b, const wxString& name) {
        rename_body(b, std::string(name.ToUTF8().data()));
    };

    // --- Variables (document-scope named expressions) ---
    // Below the feature tree + parts, always visible. wxListCtrl in report mode with two
    // columns (Name, Expression). Add / edit open a small dialog; delete removes the
    // selected row. Every mutation goes through checkpoint+recompute+undo-on-failure.
    {
        m_list_cards.emplace_back(new CardModel("design_constrain", _L("Variables")));
        m_var_box = m_list_cards.back().get();
        m_var_box->set_sink(m_form);
        m_var_box->foldable("variables");
        add_fold_key("variables");
        // Icon actions in the card header, as the Feature tree and Bodies cards have them.
        m_var_box->header_button("add",           _L("Add variable"),    [this] { on_add_variable(); });
        m_var_box->header_button("design_edit",   _L("Edit variable"),   [this] { on_edit_variable(); });
        m_var_box->header_button("design_delete", _L("Delete variable"), [this] { on_remove_variable(); });
        m_var_list = m_var_box->make_table();
        m_var_list->AppendColumn(_L("Name"));
        m_var_list->AppendColumn(_L("Expression"));
        m_var_list->on_activate = [this] { on_edit_variable(); };
    }

    // Orca-styled full-width buttons (ButtonType::Expanded), so the Design sidebar reads like
    // Prepare's instead of showing raw OS-default wxButtons.
    const int cm = FromDIP(SidebarProps::ContentMargin());

    // The status line is drawn over the viewport (see set_status()); this holds its text and colour.
    m_status_text.reset(new CardText());
    m_status = m_status_text.get();

    // DoF / constraint-state readout (P3). Dedicated line so it never clobbers the tool hint in m_status; updated by the
    // on_solve_state callback after each solve.
    m_dof_status_text.reset(new CardText());
    m_dof_status = m_dof_status_text.get();
    m_dof_status->Show(false);


    m_shape->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) { on_shape_changed(); e.Skip(); });
    on_shape_changed();

    // Any parameter edit refreshes the translucent preview. Command events from the
    // spin/choice/checkbox children propagate up to m_form, so one binding each suffices.
    m_form->Bind(wxEVT_SPINCTRLDOUBLE, [this](wxSpinDoubleEvent& e) { refresh_preview(); e.Skip(); });
    m_form->Bind(wxEVT_COMBOBOX,         [this](wxCommandEvent& e)    { refresh_preview(); e.Skip(); });
    m_form->Bind(wxEVT_CHECKBOX,       [this](wxCommandEvent& e)    { refresh_preview(); e.Skip(); });
    m_form->Bind(wxEVT_TOGGLEBUTTON,   [this](wxCommandEvent& e)    { refresh_preview(); e.Skip(); });

    require_references();
    m_form->SetSizer(root);

    // Start with every tool dialog hidden (only the toolbar + tree + Commit show).
    m_box_sketch->Show(false);
    m_box_move->Show(false);
    m_box_extrude->Show(false);
    m_box_revolve->Show(false);
    m_box_sweep->Show(false);
    m_box_pattern->Show(false);
    m_box_plane->Show(false);
    m_box_axis->Show(false);
    m_box_coordsys->Show(false);
    m_box_loft->Show(false);
    m_box_draft->Show(false);
    m_box_boolean->Show(false);
    m_box_cut->Show(false);
    m_box_insert->Show(false);
    m_box_dressup->Show(false);
    m_box_hole->Show(false);
    m_box_thread->Show(false);
    m_box_shell->Show(false);
    m_box_surf_extrude->Show(false);
    m_box_surf_revolve->Show(false);
    m_box_surf_loft->Show(false);
    m_box_surf_fill->Show(false);
    m_box_surf_offset->Show(false);
    m_box_surf_thicken->Show(false);
    m_box_value->Show(false);
    m_box_sketch_session->Show(false);
    m_box_constraints->Show(false);
    m_box_expr->Show(false);
    // A card added to the cards sizer is VISIBLE until something hides it. close_tool()'s
    // hide-all only runs on a tool switch, so any card missing from THIS block renders
    // stacked in the sidebar from the moment the tab opens. These eight were wired into
    // close_tool() but not here, which is what bloated the panel.
    m_box_transform->Show(false);
    m_box_mirror->Show(false);
    m_box_thicken->Show(false);
    m_box_rib->Show(false);
    m_box_sheet->Show(false);   // missing here and in close_tool(): the card was on screen from startup and stayed after the tool ended
    m_box_project->Show(false);
    m_box_delete_face->Show(false);
    m_box_helix->Show(false);
    m_box_mate->Show(false);

    m_form->FitInside();
    m_form->SetScrollRate(0, FromDIP(20));   // vertical only, like Prepare's sidebar: never scroll labels out
    m_form->SetMinSize(FromDIP(wxSize(264, -1)));

    build_phase("sidebar and tool cards");
    // Right column: a small view toolbar over the live 3D viewport that mirrors
    // the CadDocument body.
    auto* view_col = new wxPanel(body_panel, wxID_ANY);   // the centre pane: sketch banner over the viewport
    view_col->SetBackgroundColour(dp_panel_bg());
    m_viewport = new DesignCanvas(view_col);
    m_viewport->quote_overlay().quotes = [this]() -> const std::vector<Quotes::Quote>& { return quotes_for_view(); };
    build_phase("3D canvas");

    m_viewport->set_on_sketch_commit([this](const SketchProfile& prof, const SketchPlane& plane) {
        m_doc.checkpoint();   // undo boundary: committing a sketch
        m_feature_counter++;
        m_doc.add_sketch_profile(prof, plane, feature_name(_L("Sketch")));
        m_doc.recompute();
        set_status(StatusKind::Info, _L("Sketch created — select it, then right-click to Extrude"));
        refresh_tree();
    });

    m_viewport->set_on_sketch_entities_commit(
        [this](const std::vector<SketchEntity>& ents,
               const std::vector<SketchEntityConstraintDef>& cons,
               const SketchPlane& plane) {
            m_sketch_finish = SketchFinish{};
            // The session has ended either way (DesignSketchTool::finish()), so a re-opened sketch's edit ends
            // with it: an index left set would let the next new sketch replace this one, and keep every Design
            // command refused as if a card were open.
            if (ents.empty() || (m_edit_index < 0 && DesignSketchTool::is_only_origin_reference(ents, cons))) {
                end_sketch_edit();   // a re-opened sketch keeps what it had
                m_sketch_finish.error = "the sketch is empty";
                set_status(StatusKind::Error, _L("Sketch empty — nothing committed"));
                return;
            }
            // The bar hid what is built on a re-opened sketch only while it was open: it is no part of this undo step,
            // which would otherwise put it back when the edit is refused.
            end_edit_rollback(true);
            m_doc.checkpoint();   // undo boundary: committing / re-editing an entity sketch
            // Re-edit of a committed entity sketch: REPLACE it in place (keep its name +
            // tree position) instead of appending a duplicate.
            if (m_edit_index >= 0 && m_edit_index < int(m_doc.features.size()) &&
                m_doc.features[m_edit_index].type == CadFeatureType::Sketch) {
                CadFeature edited = m_doc.features[m_edit_index];
                edited.entities           = ents;
                edited.entity_constraints = cons;
                edited.plane              = plane;
                // Formulas and names are bound to a dimension by its constraint INDEX; the edit may have erased or moved constraints,
                // so take them back from the tool, which kept them on their constraints.
                if (m_viewport) {
                    const DesignSketchTool& t = m_viewport->mcp_sketch_tool();
                    for (auto it = edited.expr.begin(); it != edited.expr.end();)
                        it = it->first.rfind("dim:", 0) == 0 ? edited.expr.erase(it) : std::next(it);
                    for (const auto& [k, ex] : t.dim_exprs())      // a value retyped in the session has left its formula behind
                        if (k >= 0 && k < int(cons.size()) && std::abs(cons[k].value - ex.second) < 1e-6)
                            edited.expr["dim:" + std::to_string(k)] = ex.first;
                    edited.dim_names = t.dim_named();
                }
                if (m_doc.replace_feature(m_edit_index, edited)) {
                    if (!cons.empty()) m_doc.solve_sketch_feature(m_edit_index);
                    m_doc.recompute();
                    set_status(StatusKind::Info, _L("Sketch updated"));
                    m_sketch_finish = SketchFinish{true, true, m_edit_index, {}};
                    end_sketch_edit();
                    return;
                }
                // A feature built on the sketch no longer rebuilds: replace_feature() has put the features back, so
                // the step is dropped, and the edits are lost with the session, which the status line says.
                m_doc.abandon_checkpoint();
                m_sketch_finish.error = m_doc.error;
                end_sketch_edit();
                // TRN Design tab status after Confirm on a sketch re-opened for editing. %1% is why the model could
                // not be rebuilt with the edited sketch, such as a fillet that no longer fits.
                set_status(StatusKind::Error, format_wxstr(_L("The sketch could not be replaced: %1%"),
                                                           kernel_error_text(m_doc.error)));
                return;
            }
            m_feature_counter++;
            const int sk = m_doc.add_sketch_entities(ents, plane,
                               feature_name(_L("Sketch")), cons);
            if (m_attach_face >= 0) {   // the sketch is on a face: record it, if the committed plane really is that face's plane
                SketchPlane fp;
                if (m_doc.plane_of_face(m_attach_body, m_attach_face, fp)
                    && std::abs(fp.normal.normalized().dot(plane.normal.normalized())) > 1.0 - 1e-6
                    && std::abs((plane.origin - fp.origin).dot(fp.normal.normalized())) < 1e-6) {
                    m_doc.features[sk].attach_body = m_attach_body;
                    m_doc.features[sk].attach_face = m_attach_face;
                }
                m_attach_body = m_attach_face = -1;
            }
            m_sketch_finish = SketchFinish{true, false, sk, {}};
            if (!cons.empty()) m_doc.solve_sketch_feature(sk);   // enforce driving dimensions
            m_doc.recompute();
            set_status(StatusKind::Info, cons.empty()
                ? _L("Sketch created — select it, then right-click to Extrude")
                : wxString::Format(_L_PLURAL("Sketch created (%zu driving dim) — select it, then right-click to Extrude",
                                             "Sketch created (%zu driving dims) — select it, then right-click to Extrude",
                                             unsigned(cons.size())),
                                   cons.size()));
            refresh_tree();
            sync_sketch_display();   // keep the just-committed sketch visible as a face
        });

    // Live length/angle readout while drawing a Line/Polyline segment.
    m_viewport->set_on_cursor_metrics([this](double len, double ang_deg, bool locked) {
        double a = ang_deg; if (a < 0.0) a += 360.0;   // show bearing 0..360
        // APPENDED to the step guidance, never in place of it. This fires on every mouse move
        // while a segment is being dragged, so replacing the line wiped the instruction for the
        // step the user is in the middle of — one mouse move after the click that armed it.
        wxString metrics = wxString::Format(_L("Length %.2f mm, angle %.1f°"), len, a);
        if (locked) metrics += "  " + _L("(locked)");
        set_status(m_sketch_step.IsEmpty() ? metrics
                                           : m_sketch_step + L"   ·   " + metrics);
        m_status->Refresh();
    });

    // Live per-step guidance: the armed tool says which step it is on, we write the sentence.
    m_viewport->set_on_sketch_step([this](DesignSketchTool::Mode mode, int step, int picks) {
        on_sketch_step(int(mode), step, picks);
    });

    // A live constraint appeared or went away: refill the rows. CallAfter, not a direct call —
    // one of the callers is the ✗ button's own click handler, and rebuild_constraint_list
    // destroys those buttons; deleting the window whose handler is still on the stack is a
    // use-after-free. Deferring to the next event-loop turn lets the handler return first.
    m_viewport->set_on_sketch_constraints_changed([this]() {
        CallAfter([this]() { rebuild_constraint_list(); });
    });
    // A badge clicked on the canvas, or a selection dropped there, moves the list with it.
    m_viewport->set_on_sketch_constraint_selected([this](int con) { on_constraint_selected(con); });

    // DoF feedback (P3): after each live solve, report constraint state on its own
    // line. Green = fully constrained, red = conflicting, neutral = N remaining DoF.
    m_viewport->set_on_solve_state([this](int dof, bool ok, bool has_constraints) {
        // Remembered as well as shown: the readout is fed ONLY by a live solve, and entering
        // Constrain mode triggers none — so without a cache the very line the user goes to
        // Constrain to read stays blank until they happen to change something.
        m_dof_last = dof; m_dof_last_ok = ok; m_dof_last_has = has_constraints;
        apply_dof_status(dof, ok, has_constraints);
        update_undo_redo_buttons();   // every edit of the live sketch re-solves, so this tracks it
    });

    // Selection no longer writes the status line: on_sketch_step owns it, says the same thing
    // for Select mode and — unlike this callback, which also fired while an edit-op mirrored its
    // picks into the selection — never claims "N selected, Delete removes them" in the middle of
    // a Mirror gesture, where Delete does nothing of the sort. 1c0c.

    // Onshape flow: clicking inside a closed-loop face commits the sketch and opens
    // the Extrude dialog (with a ghost preview) targeting that sketch.
    m_viewport->set_on_sketch_face_selected([this](int region) {
        if (!m_viewport) return;
        if (!finish_sketch_first()) return;   // a re-opened sketch not put back: the region is the unkept edit's
        m_extrude_sketch_ref = resolve_extrude_sketch();
        if (m_extrude_sketch_ref < 0) {
            set_status(StatusKind::Error, _L("Could not resolve the sketch to extrude"));
            return;
        }
        set_ui_mode(UiMode::Feature);
        open_tool(Tool::Extrude);
        // AFTER open_tool, not before: opening the tool re-derives the selection state, so a
        // region recorded ahead of it is wiped before Extrude ever reads it.
        m_sel_solid_face = m_sel_solid_edge = -1;
        m_pick_face = m_pick_face_body = -1;
        m_viewport->set_loop_pick(m_extrude_sketch_ref, region);
        set_status(StatusKind::Info, _L("Face selected — set the depth and Confirm"));
    });

    // Clicking a committed sketch loop on the plate (no live session) selects THAT loop:
    // the viewport highlights only it (cyan) and its Sketch feature's tree row is selected.
    // The viewport keeps the (feature, region) pair so Extrude builds just that one loop.
    m_viewport->set_on_display_sketch_selected([this](int feat, int region, int entity) {
        if (feat < 0 || feat >= int(m_doc.features.size())) return;
        // Last pick wins (symmetric with the solid-pick handler): selecting a sketch loop drops
        // any stale solid face/edge pick so Extrude treats this loop as the profile.
        m_sel_solid_face = m_sel_solid_edge = -1;
        m_pick_face = m_pick_face_body = -1;
        if (sketch_take_pick(feat, entity)) { refresh_preview(); set_tree_selection(feat); return; }
        // Rib card open: point at the LINE, do not type its index. 'Entity index' was a bare
        // wxSpinCtrl ranged 0-999 standing in for a line sitting visible on screen, with nothing
        // anywhere telling you which integer was which — the purest case of the thing this epic
        // exists to remove. Only a stroke hit carries an entity (an interior click is a region,
        // not a line), so a click inside a loop deliberately leaves the field alone rather than
        // resetting it to something arbitrary. The sketch picker follows the same pick, so
        // pointing at a line in a different sketch retargets both together. 3648.
        if (m_active == Tool::Rib && entity >= 0) {
            if (m_rib_sketch != nullptr)
                for (unsigned i = 0; i < m_rib_sketch->GetCount(); ++i)
                    if (int(reinterpret_cast<intptr_t>(m_rib_sketch->GetClientData(i))) == feat) {
                        m_rib_sketch->SetSelection(i);
                        break;
                    }
            if (m_rib_entity != nullptr) m_rib_entity->SetValue(entity);
            refresh_preview();
        }
        // Sweep card open: the sketch you point at becomes the PATH. The profile is already
        // settled selection-first — you pick a sketch and then invoke Sweep, which is the design
        // law's own canonical example — so the path is the input that was still trapped in a
        // combo. The picker excludes the profile, so pointing at the profile correctly does
        // nothing. e1p item 6; same shape as the Boolean and Mirror fixes.
        if (m_active == Tool::Sweep && m_sweep_path != nullptr) {
            // An open curve that is the profile cannot be one: pointing at it makes it the path (the list below leaves the profile out).
            if (feat == m_sweep_profile_ref && CadDocument::sketch_closed_loops(m_doc.features[feat]).empty()) {
                m_sweep_profile_ref = -1;
                m_sweep_profile_loop.clear();
                m_sweep_path_ref = feat;
                fill_sweep_paths();
                sync_slots();
            }
            for (unsigned i = 0; i < m_sweep_path->GetCount(); ++i) {
                if (int(reinterpret_cast<intptr_t>(m_sweep_path->GetClientData(i))) != feat) continue;
                m_sweep_path->SetSelection(i);
                m_sweep_path_ref = feat;
                refresh_preview();
                break;
            }
        }
        // Loft card open: pointing at a sketch TOGGLES its membership, so a loft is built by
        // clicking the profiles in the viewport instead of hunting rows in a check-list. The
        // list stays visible as the typed half and still shows the order, which matters here —
        // loft order is not commutative.
        if (m_active == Tool::Loft && m_loft_list != nullptr) {
            // A sketch with several closed loops has one row per loop: the click names a loop by the stroke it hit, or, inside a
            // region, by the entities of the region that was picked.
            const std::vector<SketchEntity> inside = region >= 0 && entity < 0 ? m_viewport->selected_loop_entities() : std::vector<SketchEntity>{};
            const auto same_ent = [](const SketchEntity& a, const SketchEntity& b) {
                return a.type == b.type && a.p0 == b.p0 && a.p1 == b.p1 && a.center == b.center && a.radius == b.radius;
            };
            int rows_of_feat = 0, hit_row = -1;
            for (size_t i = 0; i < m_loft_sketch_idx.size() && i < m_loft_list->GetCount(); ++i) {
                if (m_loft_sketch_idx[i] != feat) continue;
                ++rows_of_feat;
                const std::vector<int>& loop = m_loft_row_loop[i];
                if (loop.empty()) { hit_row = int(i); continue; }
                for (int id : loop) {
                    if (id == entity || (!inside.empty() && id < int(m_doc.features[feat].entities.size())
                                         && same_ent(m_doc.features[feat].entities[size_t(id)], inside.front()))) { hit_row = int(i); break; }
                }
            }
            if (hit_row >= 0) {
                m_loft_list->Check(unsigned(hit_row), !m_loft_list->IsChecked(unsigned(hit_row)));
                refresh_preview();
            } else if (rows_of_feat > 1) {
                set_status(StatusKind::Warning, _L("This sketch has several closed shapes: click the outline of the one to use, or tick its row"));
                return;
            }
        }
        set_tree_selection(feat);
        set_status(StatusKind::Info, region >= 0
            // "Region", not "Loop": what is selected — and what Extrude will consume — is the
            // bounded area including any holes in it, not a single closed curve.
            ? _L("Region selected — right-click to Extrude, or double-click to edit")
            : _L("Sketch selected — right-click to Extrude, or double-click to edit"));
    });

    // Double-click a committed sketch stroke: open THAT sketch for editing, where its entities
    // are individually selectable and their quotes editable. on_edit_feature already does the
    // whole job — it was only ever reachable from the tree, which is precisely the side-panel
    // dependency being retired. The pick has already lit the right tree row by the time the
    // double-click arrives, but set it again so the path does not depend on that ordering.
    m_viewport->set_on_display_sketch_activated([this](int feat) {
        if (feat < 0 || feat >= int(m_doc.features.size())) return;
        set_tree_selection(feat);
        on_edit_feature();
    });

    m_viewport->quote_overlay().quotes = [this]() -> const std::vector<Quotes::Quote>& { return quotes_for_view(); };
    m_viewport->quote_overlay().edit   = [this](int feat) {   // runs outside the frame: the card it opens must not be built mid-render
        CallAfter([this, feat] {
            if (feat < 0 || feat >= int(m_doc.features.size())) return;
            set_tree_selection(feat);
            on_edit_feature();
        });
    };

    // F key (Prepare's Place on Face): the tool forwards it here when the Design viewport
    // has focus; we lay the selected body face on the bed. Returns false when no face is
    // selected so the key can fall through to the default handler.

    // Clicking a solid cycles whole -> face -> edge. The tool draws the selection for every
    // level, per body, so other bodies keep their own look.
    m_viewport->set_on_solid_selection_changed([this](int level, int body, int face, int edge) {
        // One selection at a time: a pick replaces the Feature tree row. Not while a card is open:
        // the feature being edited keeps its row while the card's picks are made.
        if (level >= 1 && m_active == Tool::None && m_tree) m_tree->unselect();
        // Remember which body + face/edge so Extrude / dress-up target the RIGHT body.
        m_sel_solid_body = (level >= 1) ? body : -1;
        m_sel_solid_face = (level == 2) ? face : -1;   // 4 = Vertex: a corner is not its face
        m_sel_solid_edge = (level == 3) ? edge : -1;
        m_sel_solid_edges = (level == 3) ? m_viewport->selected_solid_edges() : std::vector<int>();
        m_sel_solid_vertex = (level == 4);
        if (m_tree) m_tree->owner = -1;
        // The body that was picked is tinted in the Bodies list as the feature is in the tree (any level: a body, a face or an edge of it).
        if (m_parts) m_parts->owner = (level >= 1 && m_active == Tool::None && body >= 0 && body < int(m_parts->GetItemCount())) ? body : -1;
        if (level == 2 && m_active == Tool::None && face >= 0) CallAfter([this] { find_pick_owner(); });
        // A card whose input is a FACE takes the face under the click even at the whole-body level: the first click on a body selects the
        // whole body and leaves m_sel_solid_face at -1, so the pick silently failed until a second click cycled to the face (the same
        // bug the Plane, CoordSys and Axis tools had). The label and ghost below read m_sel_solid_face.
        if (level == 1 && face >= 0 && (m_active == Tool::Thicken || m_active == Tool::Shell || m_active == Tool::Draft
                                        || m_active == Tool::DeleteFace || m_active == Tool::Project))
            m_sel_solid_face = face;
        // Keep the hit face even at whole-body level: the cycle's first click means "this body",
        // but the user pointed AT a face and a sketch should be able to use it. 3a2.
        m_pick_face_body = (level >= 1) ? body : -1;
        m_pick_face      = (level >= 1) ? face : -1;
        // Last pick wins: a leftover loop pick would block Extrude's face push/pull branch, so
        // Extrude would extrude a sketch instead of push/pulling the clicked face. And a reference
        // plane picked before stops being the one chosen, as a plane pick drops a face: otherwise it
        // would come back as the sketch plane, and be drawn selected, once this pick is let go.
        if (level >= 1) {
            m_viewport->clear_loop_pick();
            m_plane_picked = false;
        }
        // Sketch is waiting for a plane: a flat face is one. m_pick_face is the face the click
        // landed on whether it took the face, one of its edges or a corner — the rule Sketch
        // applies to a face picked beforehand. A curved face says why it was not taken; a swept
        // body or a click that let go of the pick leaves the prompt up.
        if (sketch_plane_pick_live()) {
            wxString on;
            if (level >= 1 && sketch_plane_target(on)) {
                start_sketch_on_target(true);
                return;
            }
            set_status(StatusKind::Info, level >= 1 && m_pick_face >= 0
                ? _L("That face is not flat — click a flat face or a reference plane")
                : sketch_plane_prompt());
            m_status->Refresh();
            return;
        }
        // Say what got picked. Without this the ONLY feedback is the viewport highlight, so a
        // pick that registers but draws faintly is indistinguishable from one that never
        // happened — which is precisely how this failure was reported and why it resisted
        // diagnosis. Cards that show their own labels still do. The label itself is written
        // ONCE, at the end of this handler — a second writer here only ever produced text that
        // the later one overwrote before a frame was drawn, and reading it as the live string
        // is how a vertex pick came to be "fixed" in a branch that never reaches the screen.
        // If the Fillet/Chamfer card is open, re-anchor (or drop) the radius arrow on the new pick
        // and rebuild the ghost — once an edge is picked the preview-only mode hides the base body.
        if (m_active == Tool::Dressup) { sync_dressup_target(); update_fillet_gizmo(); refresh_preview(); }
        if (m_active == Tool::Sheet) { sheet_sync_edges(); refresh_preview(); }
        // Boolean card open: the VIEWPORT is how you choose the two operands. Until now they
        // could only come from two combos — the one control the charter names for this tool
        // (e1p item 4), and the same pair 7xx caught silently resolving every row to
        // index 0. The highlight already flowed card -> viewport; this closes the loop the
        // other way. First pick is the target (kept), second is the tool (consumed); the
        // combos mirror both, so the typed half of L2 still works and still round-trips.
        // A body cannot be both operands — that boolean is a no-op — but the resolution is to
        // SWAP, never to refuse: the pick is the user pointing at a body, and it has to win.
        // Refusing it was measurably wrong. Both combos are pre-filled when the card opens
        // (target = body 0, tool = a different one), so the very first viewport pick usually
        // names a body the other slot already holds; ignoring it left the defaults in place and
        // the commit produced body0 - body1 (75000 mm3) when the picks asked for body1 - body0
        // (43000 mm3). Swapping keeps the pair distinct AND honours the click.
        if (m_active == Tool::Boolean && m_sel_solid_body >= 0) {
            ChoiceField* dst   = (m_bool_next_slot == 0) ? m_bool_target : m_bool_tool;
            ChoiceField* other = (m_bool_next_slot == 0) ? m_bool_tool   : m_bool_target;
            const int row   = m_sel_solid_body;          // selection index == body index
            if (dst != nullptr && row < int(dst->GetCount())) {
                const int prev = dst->GetSelection();
                dst->SetSelection(row);
                if (other != nullptr && other->GetSelection() == row && prev >= 0 && prev != row)
                    other->SetSelection(prev);            // displaced operand takes the old slot
                m_bool_next_slot ^= 1;
                refresh_preview();                        // re-tints the operands + rebuilds the ghost
            }
        }
        // Mirror card open: the body you point at is the body that gets mirrored. Same one-way
        // flow Boolean had (310o) and the same fix — the combo stays as the typed half.
        // Only one operand here, so there is no slot to alternate and no swap to do.
        if (m_active == Tool::Mirror && m_sel_solid_body >= 0 && m_mirror_body != nullptr &&
            m_sel_solid_body < int(m_mirror_body->GetCount())) {
            m_mirror_body->SetSelection(m_sel_solid_body);   // selection index == body index
            refresh_preview();
        }
        // If the Shell card is open, a face pick chooses the open face: update the label + gizmo
        // + ghost so the hollow updates live.
        if (m_active == Tool::Shell) {
            sync_face_list_labels();
            refresh_preview();   // rebuilds the shell ghost + re-anchors the thickness gizmo
        }
        // Thicken card open: the face pick IS the feature's input, and until now nothing here
        // wrote its label — the value reached m_sel_solid_face and Confirm worked, but the card
        // read "(pick a solid face)" however many faces you had picked. Invisible because the
        // ghost did update, so the card looked wrong while behaving right.
        if (m_active == Tool::Thicken) {
            m_thicken_face_label->SetLabel(m_sel_solid_face >= 0
                ? wxString::Format(_L("Face %d"), m_sel_solid_face)
                : _L("(pick a solid face)"));
            refresh_preview();
        }
        // Draft card open: a face pick chooses the face to taper; update label + ghost live.
        if (m_active == Tool::Draft) {
            m_draft_face_label->SetLabel(m_sel_solid_face >= 0
                ? wxString::Format(_L("Face %d"), m_sel_solid_face)
                : _L("(pick a side face)"));
            refresh_preview();
        }
        // Loft card open: clicking a body's face makes it a profile (the start of the loft, then the end).
        if (m_active == Tool::Loft && m_loft_list != nullptr && face >= 0 && body >= 0 && body < int(m_doc.bodies.size())) {
            loft_pick_face(body, face);
            return;
        }
        // Hole card open: clicking a solid FACE re-targets the hole ONTO that face (Orca-style),
        // so the hole lives on the object's face — not on a stale dropdown/datum plane. Uses the
        // face under the cursor from the FIRST click (handle_solid_click reports it even at the
        // Whole level), so no whole->face cycle is needed.
        // The face is read in the model the pick was made in (pick_doc()).
        if (m_active == Tool::Hole && face >= 0 && body >= 0 && body < int(pick_doc().bodies.size())) {
            const TopoDS_Face fc = GeometryEngine::face_by_index(pick_doc().bodies[body].shape, face);
            if (!fc.IsNull() && pick_doc().inward_plane_of_face(body, face, m_hole_face_plane)) {
                m_hole_on_face    = true;
                m_hole_face_body  = body;
                m_hole_face       = face;
                set_hole_target_label(face);
                m_hole_has_bounds = GeometryEngine::face_plane_bounds(
                    fc, m_hole_face_plane.origin, m_hole_face_plane.x_axis,
                    m_hole_face_plane.y_axis, m_hole_umin, m_hole_umax, m_hole_vmin, m_hole_vmax);
                if (m_hole_x) m_hole_x->SetValue(0.0);   // centre of the picked face
                if (m_hole_y) m_hole_y->SetValue(0.0);
                if (m_hole_plane) m_hole_plane->SetSelection(index_from_plane(m_hole_face_plane));
                refresh_preview();   // re-place the gizmo + ghost on the new face
            }
        }
        // Thread card open: clicking a cylindrical face or circular edge re-derives the thread.
        if (m_active == Tool::Thread) {
            GeometryEngine::CylinderFace cf;
            SketchPlane p;
            bool from_face = false;   // which of the two the cylinder actually came from
            if (pick_doc().thread_target(body, face, edge, p, cf, &from_face)) {
                m_thread_face_plane = p;
                m_thread_on_face    = true;
                m_thread_face_body  = m_sel_solid_body;
                m_thread_face       = from_face ? face : -1;
                set_thread_target_label(from_face ? face : -1, from_face ? -1 : edge);
                if (m_thread_internal) m_thread_internal->SetValue(cf.internal);
                infer_thread_spec(2.0 * cf.radius, cf.internal);   // M size + pitch + depth from the cylinder
                if (m_thread_height && cf.height > 1e-6) m_thread_height->SetValue(cf.height);
                refresh_preview();
            }
        }
        // Sweep card open: a click on a body's FACE makes its outer boundary the profile (nothing else in this card takes a face click).
        // Face and body come from the click itself, as in the Plane tool: the first click on a body leaves m_sel_solid_face at -1.
        if (m_active == Tool::Sweep && face >= 0 && body >= 0 && body < int(m_doc.bodies.size())) {
            m_sweep_profile_face = face; m_sweep_profile_face_body = body;
            m_sweep_profile_loop.clear();
            m_sweep_profile_ref = -1;
            m_sweep_path_ref    = -1;
            fill_sweep_paths();
            m_armed_slot = nullptr;
            sync_slots();
            refresh_preview();
            set_status(StatusKind::Info, _L("Face is the sweep profile — click the path sketch"));
        }
        // Plane tool: a click on a body's FACE is Face A (a plane is most often made from a face, so it must not need the "Pick face A"
        // button first), and with a pick armed the click fills that reference. The face and edge under the cursor come from the click
        // itself (`face`, `edge`), not from m_sel_solid_*: the first click on a body selects the WHOLE body and leaves those at -1,
        // which is why a face could not be chosen at all. A click of the wrong kind leaves the pick armed.
        if (m_active == Tool::Plane && body >= 0 && body < int(m_doc.bodies.size())) {
            const PlanePick pk = m_plane_pick != PlanePick::None ? m_plane_pick : (face >= 0 ? PlanePick::FaceA : PlanePick::None);
            bool got = false;
            switch (pk) {
            case PlanePick::FaceA: if (face >= 0) { m_pl_faceA_body = body; m_pl_faceA = face; got = true; } break;
            case PlanePick::FaceB: if (face >= 0) { m_pl_faceB_body = body; m_pl_faceB = face; got = true; } break;
            case PlanePick::EdgeA: if (edge >= 0) { m_pl_edgeA_body = body; m_pl_edgeA = edge; got = true; } break;
            case PlanePick::EdgeB: if (edge >= 0) { m_pl_edgeB_body = body; m_pl_edgeB = edge; got = true; } break;
            default: break;
            }
            if (got) {
                m_plane_pick = PlanePick::None;
                refresh_plane_labels();
                if (m_viewport) m_viewport->set_escalate_on_repick(true);
                refresh_preview();
            }
        }
        // Axis tool: a click on a body's FACE is the axis' face (no "Pick Face" button first); with a pick armed the click fills that
        // reference. Body, face and edge come from the click itself, not from m_sel_solid_*: the first click on a body selects the whole
        // body and leaves those at -1, so the pick silently failed (same as the Plane and CoordSys tools).
        if (m_active == Tool::Axis && body >= 0 && body < int(m_doc.bodies.size())) {
            const AxisPick pk = m_axis_pick != AxisPick::None ? m_axis_pick : (face >= 0 ? AxisPick::Face : AxisPick::None);
            bool got = false;
            switch (pk) {
            case AxisPick::Face: if (face >= 0) { m_ax_face_body = body; m_ax_face = face; got = true; } break;
            case AxisPick::Edge: if (edge >= 0) { m_ax_face_body = body; m_ax_edge = edge; got = true; } break;
            default: break;
            }
            if (got) {
                m_axis_pick = AxisPick::None;
                refresh_axis_labels();
                if (m_viewport) m_viewport->set_escalate_on_repick(true);
            }
        }
        // CoordSys tool: a click on a body's FACE is the connector's face (no "Pick Face" button first), and with a pick armed the click
        // fills that reference. Face, edge and body come from the click itself, not from m_sel_solid_*: those lag the click, which is how
        // a second connector ended up on the first one's body.
        if (m_active == Tool::CoordSys && body >= 0 && body < int(m_doc.bodies.size())) {
            const bool fd = m_coordsys_type && m_coordsys_type->GetSelection() == (int)CoordSysType::FaceAndDirection;
            const CoordSysPick pk = m_coordsys_pick != CoordSysPick::None ? m_coordsys_pick
                                  : (fd && face >= 0 ? CoordSysPick::Face : CoordSysPick::None);
            bool got = false;
            switch (pk) {
            case CoordSysPick::Face: if (face >= 0) { m_cs_face_body = body; m_cs_face = face; m_cs_snap = -1; got = true; } break;
            case CoordSysPick::Edge: if (edge >= 0) { m_cs_face_body = body; m_cs_edge = edge; got = true; } break;
            default: break;
            }
            if (got) {
                // A picked face or edge is only meaningful to FaceAndDirection; left on the default Point (world) datum_frame ignores
                // it and two connectors share one frame, so a mate between them is an identity that "succeeds" and moves nothing.
                // Picking a face IS the choice of a face-based frame, so the type follows the pick.
                if (m_coordsys_type && m_coordsys_type->GetSelection() != (int)CoordSysType::FaceAndDirection)
                    m_coordsys_type->SetSelection((int)CoordSysType::FaceAndDirection);
                m_coordsys_pick = CoordSysPick::None;
                refresh_coordsys_labels();
                if (m_viewport) m_viewport->set_escalate_on_repick(true);
            }
        }
        const int nb = int(m_doc.bodies.size());
        const bool bodytag = nb > 1;
        // Each sub-element line ends by naming the NEXT click (gem). Escalation to the
        // whole body is a gesture nothing on screen would otherwise reveal, and the status line
        // is the only surface that can teach it at the moment it applies. It REPLACES the old
        // per-level verb hints ("right-click to push/pull it", "Fillet/Chamfer to dress it")
        // rather than joining them: the line is clipped at the panel edge past ~55 characters
        // (set_status's Wrap() does not take effect — 8cc), and those verbs are shown
        // with their icons in the offer anyway, while this gesture is shown nowhere else.
        // Both clauses fit now that the line is drawn over the viewport instead of squeezed
        // into the panel. Say "what applies to it", never "verbs" — that is this codebase's
        // word for a tool-offer entry, not a word the drawing office uses, and the plane and
        // bodies-list lines already say it the right way.
        set_status(level == 4 ? (bodytag ? wxString::Format(_L("Body %d: vertex selected — click again for the whole body"), body + 1)
                                         : _L("Vertex selected — click again for the whole body"))
                 : level == 1 ? (bodytag ? wxString::Format(_L("Body %d selected (whole body) — right-click for what applies to it"), body + 1)
                                         : _L("Whole body selected — right-click for what applies to it"))
                 : level == 2 ? (bodytag ? wxString::Format(_L("Body %d: face %d selected — right-click to push/pull it, or click again for the whole body"), body + 1, face)
                                         : wxString::Format(_L("Face %d selected — right-click to push/pull it, or click again for the whole body"), face))
                 : level == 3 && m_sel_solid_edges.size() > 1
                              ? (bodytag ? wxString::Format(_L_PLURAL("Body %d: %zu edge selected — Shift+click adds or removes one, Fillet/Chamfer dresses them all",
                                                                      "Body %d: %zu edges selected — Shift+click adds or removes one, Fillet/Chamfer dresses them all",
                                                                      unsigned(m_sel_solid_edges.size())), body + 1, m_sel_solid_edges.size())
                                         : wxString::Format(_L_PLURAL("%zu edge selected — Shift+click adds or removes one, Fillet/Chamfer dresses them all",
                                                                      "%zu edges selected — Shift+click adds or removes one, Fillet/Chamfer dresses them all",
                                                                      unsigned(m_sel_solid_edges.size())), m_sel_solid_edges.size()))
                 : level == 3 ? (bodytag ? wxString::Format(_L("Body %d: edge %d selected — Shift+click to add edges, or click again for the whole body"), body + 1, edge)
                                         : wxString::Format(_L("Edge %d selected — Shift+click to add edges, or click again for the whole body"), edge))
                              : _L("Nothing selected"));
        m_status->Refresh();
    });
    // A click on nothing drops a list row as it drops a pick. Not while a card is open: the
    // feature being edited keeps its row.
    m_viewport->set_on_empty_pick([this] {
        if (m_active != Tool::None) return;
        const bool row = deselect_rows();
        if (drop_plane_pick() || row)
            set_status(StatusKind::Info, _L("Nothing selected"));
    });

    // Visual Extrude gizmo (C5b): dragging/editing the in-canvas depth arrow writes the
    // matching spin field and re-previews (which re-feeds the gizmo with the new depth).
    m_viewport->set_on_extrude_depth_changed([this](double depth, bool second) {
        // One arrow, three tools: Extrude owns the two-sided pair, the other two have a single
        // distance each. Routing here rather than arming three near-identical gizmos is the whole
        // reason these two tools got a handle at all — the arrow was already written.
        if (m_active == Tool::SurfaceExtrude) {
            if (m_surf_extrude_distance) m_surf_extrude_distance->SetValue(depth);
        } else if (m_active == Tool::Thicken) {
            if (m_thicken_thickness) m_thicken_thickness->SetValue(depth);
        } else if (m_active == Tool::Rib) {
            if (m_rib_depth) m_rib_depth->SetValue(depth);   // depth; thickness has its own in-plane pair
        } else if (m_active == Tool::SurfaceOffset) {
            if (m_surf_offset_distance) m_surf_offset_distance->SetValue(depth);
        } else if (m_active == Tool::ThickenSurface) {
            if (m_surf_thicken_thickness) m_surf_thicken_thickness->SetValue(depth);
        } else if (second) { if (m_distance2) m_distance2->SetValue(depth); }
        else               { if (m_distance)  m_distance->SetValue(depth); }
        refresh_preview();
    });

    // Datum-plane resize handles (C3): a handle drag reports the new u/v extent. Mirror it into the
    // Size spins and, when editing a committed datum, into the feature so the rendered rectangle
    // follows live. SetValue doesn't emit a command event, so no refresh_preview recursion.
    m_viewport->set_on_datum_size_changed([this](double u, double v) {
        if (m_plane_usize) m_plane_usize->SetValue(u);
        if (m_plane_vsize) m_plane_vsize->SetValue(v);
        if (m_edit_index >= 0 && m_edit_index < int(m_doc.features.size()) &&
            m_doc.features[m_edit_index].type == CadFeatureType::Plane) {
            m_doc.features[m_edit_index].plane_u_size = u;
            m_doc.features[m_edit_index].plane_v_size = v;
            refresh_datum_planes();   // committed datum rectangle follows the drag
        }
        m_viewport->request_repaint();
    });

    // Offset arrow drag: mirror the new offset into the spin + (when editing) the committed feature.
    m_viewport->set_on_datum_offset_changed([this](double off) {
        if (m_plane_offset) m_plane_offset->SetValue(off);
        if (m_edit_index >= 0 && m_edit_index < int(m_doc.features.size()) &&
            m_doc.features[m_edit_index].type == CadFeatureType::Plane) {
            m_doc.features[m_edit_index].plane_offset = off;
            refresh_datum_planes();
        }
        m_viewport->request_repaint();
    });

    // Helix handles: a drag reports the whole triple, since pitch and height are coupled
    // through the turn count and reading one without the others would show a stale curve.
    m_viewport->set_on_helix_changed([this](double radius, double pitch, double height) {
        if (m_helix_radius) m_helix_radius->SetValue(radius);
        if (m_helix_pitch)  m_helix_pitch->SetValue(pitch);
        if (m_helix_height) m_helix_height->SetValue(height);
        update_helix_gizmo();      // re-feed so the curve follows the drag
        m_viewport->request_repaint();
    });

    // Rib thickness handle: writes the spin and re-feeds the ghost, same as the depth arrow.
    m_viewport->set_on_rib_thickness_changed([this](double thickness) {
        if (m_rib_thickness) m_rib_thickness->SetValue(thickness);
        refresh_preview();   // Rib HAS a solid ghost, so the full preview path is correct here
    });

    // Clicking a ghost base plane sets the base graphically (replaces the dropdown). A base pick
    // drops any offset-from-face choice so the picked base plane wins, then re-resolves the preview.
    m_viewport->set_on_datum_base_picked([this](int base) {
        if (m_active == Tool::Plane) {
            // Plane tool open: the click sets the datum's base plane (replaces the dropdown).
            if (m_plane_base && base >= 0 && base < int(m_plane_base->GetCount()))
                m_plane_base->SetSelection(base);
            m_pl_faceA_body = m_pl_faceA = -1;
            refresh_plane_labels();
            refresh_preview();   // re-resolve the frame + move the gizmo/ghosts to the new base
        } else {
            // Clicking a reference plane in 3D IS how a sketch plane is chosen. The planes are
            // only pickable outside a session (DesignSketchTool hit-tests them while no session
            // is live), and the canvas reports the click after clearing the solid selection on the
            // same miss, so the face pick is already empty and the sketch falls back to this plane.
            if (base >= 0) {
                m_ref_plane = base;
                m_plane_picked = true;                 // chosen, not merely defaulted to
                m_pick_face = m_pick_face_body = -1;   // last pick wins: a plane beats a stale face
            }
            if (base >= 0 && sketch_plane_pick_live()) {
                start_sketch_on_target(true);         // Sketch was waiting for exactly this
                return;
            }
            const wxString nm = ref_plane_name(base);
            // Name the gesture that works, and what a plain click does, since the two are easy to
            // confuse on a plane.
            set_status(StatusKind::Ok,
                wxString::Format(_L("%s plane selected — right-click to sketch on it, "
                                    "or click an object to select it"), nm));
            m_status->Refresh();
        }
    });
    // Double-click a plane = sketch on it. Only from plain Feature mode: inside a card or a
    // session the click means something else (the Plane card's own base pick above).
    m_viewport->set_on_datum_base_activated([this](int base) {
        if (base < 0 || m_active != Tool::None || m_ui_mode != UiMode::Feature) return;
        m_ref_plane = base;
        m_plane_picked = true;
        m_pick_face = m_pick_face_body = -1;
        start_sketch_on_target(true);
    });
    // The reference plane drawn selected: the Plane card's base, or else the plane a sketch would go
    // on — chosen, and not overridden by a picked face (sketch_plane_target's test, without its
    // per-face OCCT lookup, as this is asked every frame).
    m_viewport->set_selected_base([this] {
        if (m_active == Tool::Plane)
            return m_plane_base != nullptr && m_pl_faceA < 0 ? m_plane_base->GetSelection() : -1;
        const bool face = (m_sel_solid_face >= 0 && m_sel_solid_body >= 0) || (m_pick_face >= 0 && m_pick_face_body >= 0);
        return m_plane_picked && !face ? m_ref_plane : -1;
    });

    // Move-body gizmo (M5): each drag/edit reports the body's new translation. Store it as a
    // display-only per-body transform and re-feed the moved meshes (the OCCT shape is untouched,
    // so face/edge ids the dress-up ops target stay valid).
    m_viewport->set_on_body_move_changed([this](int body, const Transform3d& xform) {
        sync_body_xform();
        if (body < 0 || body >= int(m_body_xform.size())) return;
        m_body_xform[body] = xform;   // full move+rotate transform, baked into the mesh at Commit
        feed_bodies();   // rebuilds the transformed meshes in place + refreshes display + pick
        // When the move gizmo is serving the Transform card, mirror the drag into the card's
        // numeric fields (the card is the typed half, the gizmo the geometry-first half).
        if (body == m_xf_gizmo_body && m_active == Tool::Transform) {
            const Transform3d d = xform * m_xf_gizmo_base.inverse();
            const Vec3d       t = d.translation();
            if (m_xf_dx) m_xf_dx->SetValue(t.x());
            if (m_xf_dy) m_xf_dy->SetValue(t.y());
            if (m_xf_dz) m_xf_dz->SetValue(t.z());
            const Eigen::AngleAxisd aa(Eigen::Quaterniond(d.linear()).normalized());
            // The gizmo's rings are per-world-axis, so a ring drag yields an exactly axial
            // rotation and this is lossless for the normal interaction. A composed multi-ring
            // pose is not axial; the card can only express one axis, so report the dominant one
            // rather than refusing to answer.
            int ax = 0; double best = std::abs(aa.axis().x());
            if (std::abs(aa.axis().y()) > best) { ax = 1; best = std::abs(aa.axis().y()); }
            if (std::abs(aa.axis().z()) > best) { ax = 2; best = std::abs(aa.axis().z()); }
            const double sign = (aa.axis()[ax] < 0.0) ? -1.0 : 1.0;
            if (m_xf_axis)  m_xf_axis->SetSelection(ax);
            if (m_xf_angle) m_xf_angle->SetValue(sign * aa.angle() * 180.0 / M_PI);
        }
        const int nb = int(m_doc.bodies.size());
        const Vec3d t = xform.translation();
        set_status(StatusKind::Info, nb > 1
            ? wxString::Format(_L("Body %d placed at (%.1f, %.1f, %.1f) mm — drag arrows to move, rings to rotate"),
                               body + 1, t.x(), t.y(), t.z())
            : wxString::Format(_L("Placed at (%.1f, %.1f, %.1f) mm — drag arrows to move, rings to rotate"),
                               t.x(), t.y(), t.z()));
    });

    // Fillet/Chamfer radius gizmo: dragging (or editing) the edge-anchored arrow writes the
    // Dress-up size and refreshes the ghost. SetValue is silent in wx, so refresh explicitly.
    m_viewport->set_on_fillet_radius_changed([this](double radius) {
        if (m_dressup_size) m_dressup_size->SetValue(radius);
        refresh_preview();   // rebuilds the candidate fillet ghost at the new radius
    });

    // Hole gizmo: dragging/editing the centre, diameter, or depth handle writes the four Hole-card
    // spins and refreshes the ghost. SetValue is silent in wx, so refresh explicitly.
    m_viewport->set_on_hole_changed([this](double x, double y, double diameter, double depth) {
        if (m_hole_x)        m_hole_x->SetValue(x);
        if (m_hole_y)        m_hole_y->SetValue(y);
        if (m_hole_diameter) m_hole_diameter->SetValue(diameter);
        if (m_hole_depth)    m_hole_depth->SetValue(depth);
        refresh_preview();   // rebuilds the candidate hole ghost at the new position/size
    });

    // Thread gizmo: dragging/editing the centre, radius, or length handle writes the Thread-card
    // spins and refreshes the ghost (SetValue is silent in wx).
    m_viewport->set_on_thread_changed([this](double x, double y, double radius, double height) {
        if (m_thread_x)      m_thread_x->SetValue(x);
        if (m_thread_y)      m_thread_y->SetValue(y);
        if (m_thread_radius) m_thread_radius->SetValue(2.0 * radius);   // gizmo reports radius; field = diameter
        if (m_thread_height) m_thread_height->SetValue(height);
        refresh_preview();
    });

    // Shell gizmo: dragging/editing the inward thickness arrow writes the Shell-card thickness
    // and refreshes the ghost (SetValue is silent in wx).
    m_viewport->set_on_shell_thickness_changed([this](double thickness) {
        if (m_shell_thickness) m_shell_thickness->SetValue(thickness);
        refresh_preview();
    });

    m_viewport->set_on_revolve_angle_changed([this](double angle) {
        if (m_revolve_angle) m_revolve_angle->SetValue(angle);
        refresh_preview();
    });

    m_viewport->set_on_draft_angle_changed([this](double angle) {
        if (m_draft_angle) m_draft_angle->SetValue(angle);
        refresh_preview();
    });

    // Cut gizmo: dragging the offset arrow writes the Cut-card offset and refreshes the ghost.
    m_viewport->set_on_cut_offset_changed([this](double v) {
        if (m_cut_offset) m_cut_offset->SetValue(v);
        refresh_preview();
    });

    m_viewport->set_on_pattern_changed([this](double value) {
        // Linear drag feeds spacing; circular drag feeds angle. The card knows which is live.
        if (m_pattern_type && m_pattern_type->GetSelection() == 1) {
            if (m_pattern_angle) m_pattern_angle->SetValue(value);
        } else if (m_pattern_spacing) {
            m_pattern_spacing->SetValue(value);
        }
        refresh_preview();
    });

    // Leaving an EMPTY sketch session: restore Feature mode + the committed-sketch overlay.
    // request_exit() calls this only for an idle Select session that holds no geometry, so
    // nothing a user drew can reach here — discarding drawn work goes through tool_cancel's
    // confirmation instead.
    m_viewport->set_on_sketch_exit([this]() {
        // While placing imported Text/SVG art, right-click = Confirm (keep the art) — the
        // Insert card is the explicit gate, this is the in-canvas shortcut to it.
        if (m_active == Tool::Insert) { finalize_insert(); return; }
        if (m_viewport) m_viewport->cancel_sketch();
        end_edit_rollback();
        m_edit_index = -1;
        set_ui_mode(UiMode::Feature);
        sync_sketch_display();
        refresh_tree();
        set_status(StatusKind::Info, _L("Tool exited"));
    });

    // The tool declined to leave because the session holds geometry. There is no "press it again"
    // any more — the answer is a deliberate Finish or Cancel — so this is a plain statement of
    // where you are, not a warning shot. Only the STATUS LINE lives here; the tool reports via
    // this callback instead of writing text itself.
    m_viewport->set_on_sketch_notice([this](const std::string& msg, bool error) {
        set_status(error ? StatusKind::Error : StatusKind::Info, wxString::FromUTF8(msg));
    });
    m_viewport->set_on_sketch_exit_refused([this]() {
        set_status(StatusKind::Info, _L("Sketch kept — Confirm to commit it, Cancel to discard"));
    });

    wire_palette();

    // Ctrl+Z / Ctrl+Shift+Z (Ctrl+Y) from the viewport → feature-history undo/redo.

    // Esc = the unified Cancel everywhere. Feature cards had no key exit (only the button);
    // CHAR_HOOK on the panel catches Esc from the card or viewport and routes to tool_cancel.
    // Sketch/Constrain keep the viewport's per-gesture Esc (abort the current point first),
    // so we only intercept Esc here when a feature/insert card is the thing to dismiss.
    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
        const int  key  = e.GetKeyCode();
        const bool ctrl = e.ControlDown() || e.CmdDown();
        const bool sketching = (m_ui_mode == UiMode::Sketch) && m_viewport && m_viewport->is_sketching();
        // Which key MAP applies is a question about the MODE, not about the canvas tool:
        // is_sketching() is true in Constrain too, which keeps the feature map.
        const bool sketch_mode = (m_ui_mode == UiMode::Sketch);
        // Never steal editing keys from a focused text field or an open in-canvas value field —
        // Delete/Ctrl+Z there must edit the text, not the model.
        const bool in_text = (dynamic_cast<wxTextCtrl*>(wxWindow::FindFocus()) != nullptr)
                             || (m_viewport && m_viewport->inline_busy())
                             || imgui_wants_text();   // the palette box, a tree rename, any ImGui field
        if (getenv("ORCA_CAD_KEYTRACE")) {
            wxWindow* fw = wxWindow::FindFocus();
            fprintf(stderr, "[KEYTRACE] key=%d ui_mode=%d is_sketching=%d in_text=%d inline_busy=%d focus=%s\n",
                    key, int(m_ui_mode), (m_viewport && m_viewport->is_sketching()) ? 1 : 0, in_text ? 1 : 0,
                    (m_viewport && m_viewport->inline_busy()) ? 1 : 0,
                    // wxString, not a cast: GetClassName() returns const wxChar* — wchar_t* in
                    // this build — and casting THAT to const char* and printing it with %s would
                    // emit the first byte and stop at the padding NUL, so "wxGLCanvas" would
                    // print as "w". An instrument that silently truncates its most important
                    // field is worse than no instrument.
                    fw ? wxString(fw->GetClassInfo()->GetClassName()).utf8_str().data() : "(none)");
            fflush(stderr);
        }

        // The command box owns the arrows and Enter while it is open (the text field keeps the letters).
        if (m_viewport && m_viewport->palette().is_open()
            && (key == WXK_UP || key == WXK_DOWN || key == WXK_RETURN || key == WXK_NUMPAD_ENTER)) {
            m_viewport->palette().nav(key == WXK_UP ? -1 : key == WXK_DOWN ? 1 : 0);
            m_viewport->request_repaint();
            return;
        }
        // AFTER the KEYTRACE block on purpose: this returns early, and placed first it would hide
        // the keys it takes from the tracer.
        // The in-canvas value field (SketchInlineEditor) is an ImGui text widget drawn INSIDE the
        // GL canvas, fed through the canvas's own key events. While its widget is active it owns
        // the keyboard, and nothing here touches its keys. A click elsewhere deactivates the
        // widget but leaves the field open, and ImGui then no longer sees Enter or Tab, so the
        // panel commits the field for them; otherwise the queued-dimension chain (a line queues
        // Length then Angle) could not be walked from the keyboard.
        if (m_viewport && m_viewport->inline_busy() && !m_viewport->inline_has_focus()) {
            if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER || key == WXK_TAB) {
                m_viewport->inline_commit();
                return;
            }
            // No other key is forwarded. Characters reach the field the way every ImGui widget in
            // this app is fed (GLCanvas3D::on_char -> ImGuiWrapper::update_key_data ->
            // io.AddInputCharacter), and Esc goes to escape() below, where the open field is
            // CadLevel::Transient, so it closes the field and stops there.
        }

        // 3D sketch owns Tab / Enter / Backspace / S / Esc while it is live.
        if (m_viewport && m_viewport->sketch3d_active() && !in_text && m_viewport->sketch3d_key(key))
            return;
        // An open overlay popup (ribbon dropdown, tree row menu) takes the first Esc: it closes and
        // nothing underneath is touched, so a half-opened dropdown never leaves a tool armed.
        if (key == WXK_ESCAPE && imgui_popup_open()) { imgui_close_popups(); if (m_viewport) m_viewport->request_repaint(); return; }
        // ONE Esc, ONE route, whatever holds focus. Which widget has focus is an accident of where
        // the user last clicked (a toolbar button, the Construction checkbox), and Esc must not
        // depend on it. Answered in places that cannot see each other (the inline field above, a
        // sketch branch, a feature-card branch, the canvas), a press aimed at one of them would
        // fall through to the next and a SECOND press could reach a layer that discards the live
        // sketch. escape() picks the single deepest live level and acts on that one only; see
        // DesignInteraction.hpp for the ladder and its invariant.
        // An active ImGui text field (a row's rename, the command box, a card's field) is the transient level: Esc goes on to
        // the canvas, where ImGui closes the field and nothing else moves. The two value fields are escape()'s own.
        if (key == WXK_ESCAPE && imgui_wants_text() && m_value_cont == nullptr && !(m_viewport && m_viewport->inline_busy())) { e.Skip(); return; }
        if (key == WXK_ESCAPE) { escape(); return; }

        // Type-first length: a digit with a line's first point down completes the segment and types into its Length field.
        if (sketching && !in_text && !ctrl && !e.AltDown() && m_viewport &&
            ((key >= '0' && key <= '9') || key == '.' || (key >= WXK_NUMPAD0 && key <= WXK_NUMPAD9))) {
            const char ch = key == '.' ? '.' : char(key >= WXK_NUMPAD0 ? '0' + (key - WXK_NUMPAD0) : key);
            if (m_viewport->begin_typed_length(ch)) { m_viewport->request_repaint(); return; }
        }

        // Enter mirrors the ✓ as Esc mirrors the ✗ (charter 4.2, L9): a ready sketch edit-op or
        // transform first, else whatever the ✓ would confirm — gated exactly as the greyed button
        // is, so a broken candidate cannot be committed from the keyboard either. An open value
        // field keeps its own Enter (handled above or inside the field).
        // Inside a sketch, Enter first ends what is in progress — applies a ready edit-op or
        // transform, finishes a polyline/spline chain — then ends the armed draw tool (a
        // continuous tool is ended, not confirmed, charter 4.2); only from Select does it finish
        // the sketch, exactly as the ✓ does.
        if (!in_text && !ctrl && (key == WXK_RETURN || key == WXK_NUMPAD_ENTER)) {
            if (sketch_mode && m_viewport && m_viewport->is_sketching()) {
                if (m_viewport->sketch_confirm_pending()) { update_undo_redo_buttons(); return; }
                if (m_viewport->sketch_disarm_tool()) { set_status(_L("Select")); return; }
            }
            if (confirm_enabled()) { tool_confirm(); return; }
        }

        // The offer from the keyboard (charter 4.1): the Menu key, or Shift+F10 for keyboards that
        // do not have one. Same menu the right-click opens — show_offer_menu already decides which
        // half of the map applies via sketch_map_applies(), so nothing about the content is decided
        // here. With no press to anchor it, offer_anchor() puts it on the viewport.
        // WXK_MENU is the GTK code for the physical Menu key (GDK_KEY_Menu); wxMSW instead sends
        // WXK_WINDOWS_MENU for VK_APPS and maps Alt to WXK_ALT, so accepting both is safe
        // everywhere. CallAfter because the menu is modal: let the key event finish dispatching
        // before a nested loop takes the queue, the same reason the Sketch entry does it.
        if (!in_text && !ctrl
            && (key == WXK_MENU || key == WXK_WINDOWS_MENU || (key == WXK_F10 && e.ShiftDown()))) {
            CallAfter([this] { show_offer_menu(offer_anchor()); });
            return;
        }

        // Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y — undo/redo handled here (not only in the GL canvas) so
        // it works even when the canvas lost keyboard focus. In a sketch, undo drops the last entity.
        if (!in_text && ctrl && (key == 'Z' || key == 'z' || key == WXK_CONTROL_Z ||
                                 key == 'Y' || key == 'y' || key == WXK_CONTROL_Y)) {
            const bool redo = (key == 'Y' || key == 'y' || key == WXK_CONTROL_Y) || e.ShiftDown();
            do_undo_redo(redo);   // the same route as the Undo/Redo buttons
            return;
        }
        // Delete — the selected sketch entities, or the selected feature in Feature mode. Only
        // an explicit selection is ever destroyed (DesignInteraction.hpp): with nothing picked
        // the key says so instead of deleting whatever happened to be drawn last.
        // Focus-independent, same reason as undo above.
        // WXK_BACK too: on a keyboard whose Del is a chord (every laptop this runs on), Del is
        // the one destructive key nobody can reach, and Backspace is what users press. oql1.
        // In Constrain mode the selection is the constraint picked in the list or on the canvas.
        const bool constraining = m_ui_mode == UiMode::Constrain && m_viewport && m_viewport->is_sketching();
        if (!in_text && (key == WXK_DELETE || (key == WXK_BACK && (sketching || constraining)))) {
            if (sketching || constraining) {
                if (!delete_sketch_selection())
                    set_status(_L("Select something to delete"));
                return;
            }
            if (m_ui_mode == UiMode::Feature && m_active == Tool::None
                && tree_selection() != wxNOT_FOUND) { on_delete_feature(); return; }
        }
        // Section view controls while it is on (Alt+Wheel is unreliable under remote desktops / is
        // grabbed by GLCanvas3D, so the keyboard drives it): PageUp/PageDown move the plane, F flips
        // which half is kept (so you can inspect the opposite part).
        if (!in_text && !sketch_mode && m_section_on) {
            if (key == WXK_PAGEUP || key == WXK_PAGEDOWN) {
                m_section_cut_z += (key == WXK_PAGEUP ? 2.0 : -2.0);
                if (m_viewport) m_viewport->set_section_plane(true, m_section_cut_z, m_section_upper);
                return;
            }
            if (key == 'F' || key == 'f') { flip_section_view(); return; }
        }
        // Tool shortcuts (Onshape-style). While a sketch is open, single letters drive sketch
        // tools; otherwise Shift+letter drives feature tools and single letters drive view
        // toggles / section. Ctrl-combos and focused text fields are never intercepted.
        // A SKETCH SHORTCUT MAY LEAVE AN OPEN VALUE FIELD. in_text is true while an inline
        // dimension editor is up, and drawing a rectangle opens one automatically for its
        // Width/Height — so after a rectangle every single-letter tool key was swallowed and the
        // sketch could not be continued at all. A value field holds a NUMBER; a letter is never
        // meant for it, so a letter that names a sketch tool is unambiguously a tool switch.
        // set_tool() commits the field on the way through, so the typed value is kept.
        // Deliberately narrow: sketch mode only, only keys that are actually bound, and only the
        // in-canvas field — a focused wxTextCtrl elsewhere (the variables table, a card spin)
        // still keeps every key.
        const bool inline_field_only = (dynamic_cast<wxTextCtrl*>(wxWindow::FindFocus()) == nullptr)
                                       && m_viewport && m_viewport->inline_busy();
        if (in_text && inline_field_only && sketch_mode && !ctrl) {
            const int up2 = (key >= 'a' && key <= 'z') ? key - 'a' + 'A' : key;
            auto it2 = m_keys_sketch.find(up2);
            if (it2 != m_keys_sketch.end()) { it2->second(); return; }
        }
        // Ctrl+K: the command box. S is the Slot tool while sketching, so the box gets a chord that
        // means the same in both modes.
        if (!in_text && ctrl && !e.ShiftDown() && (key == 'K' || key == 'k' || key == 11) && m_viewport) {
            m_viewport->open_palette();
            return;
        }
        // Ctrl+Shift first: the block below deliberately ignores every Ctrl-combo, which is
        // exactly what makes this layer free to use.
        if (!in_text && ctrl && e.ShiftDown()) {
            const int up = (key >= 'a' && key <= 'z') ? key - 'a' + 'A' : key;
            auto it = m_keys_feature.find(up | SC_SHIFT | SC_CTRL);
            if (it != m_keys_feature.end()) { it->second(); return; }
        }
        if (!in_text && !ctrl) {
            const int up = (key >= 'a' && key <= 'z') ? key - 'a' + 'A' : key;   // normalise case
            if (sketch_mode) {
                auto it = m_keys_sketch.find(up);
                if (it != m_keys_sketch.end()) { it->second(); return; }
            } else {
                auto it = m_keys_feature.find(up | (e.ShiftDown() ? SC_SHIFT : 0));
                if (it != m_keys_feature.end()) { it->second(); return; }
            }
        }
        e.Skip();
    });

    // The offer (§4.1): right-click the geometry, get the verbs that apply to it. Left-click
    // still only selects, so pointing at things stays quiet.
    m_viewport->set_on_context_menu([this](const wxPoint& p) { show_offer_menu(p); });

    // The Line tool's length and the Dimension tool's value are both entered in-canvas now
    // (live quote labels + the floating SketchInlineEditor), so the old docked-card
    // callbacks (on_segment_drawn / on_dimension_pick_complete) are no longer wired.

    // Imported-art bbox transform streams the live offset/scale back here; write them to
    // the feature and re-sync the overlay so the art tracks the drag.
    m_viewport->set_on_imported_transform([this](int feat, Vec2d off, double sx, double sy) {
        if (feat < 0 || feat >= int(m_doc.features.size())) return;
        CadFeature& f = m_doc.features[feat];
        if (f.imported_regions.empty()) return;
        f.import_offset  = off;
        f.import_scale_x = sx;
        f.import_scale_y = sy;
        m_doc.recompute();
        sync_sketch_display();
    });

    auto* vcol = new wxBoxSizer(wxVERTICAL);
    // The sketch banner sits ABOVE the viewport rather than floating inside it: a child window
    // over a wxGLCanvas is a platform argument (it is a native window on GTK and does not
    // reliably stack over GL), and the banner's job is to be unmissable, not to be clever.
    m_sketch_banner = new wxPanel(view_col, wxID_ANY);
    m_sketch_banner->SetBackgroundColour(wxColour(0, 122, 116));   // Orca teal: not a plate colour
    m_sketch_banner_txt = new wxStaticText(m_sketch_banner, wxID_ANY, wxString());
    m_sketch_banner_txt->SetForegroundColour(*wxWHITE);
    {
        wxFont f = m_sketch_banner_txt->GetFont();
        f.SetWeight(wxFONTWEIGHT_BOLD);
        m_sketch_banner_txt->SetFont(f);
        auto* bs = new wxBoxSizer(wxHORIZONTAL);
        bs->Add(m_sketch_banner_txt, 0, wxALIGN_CENTER_VERTICAL | wxALL, FromDIP(6));
        m_sketch_banner->SetSizer(bs);
    }
    m_sketch_banner->Hide();
    vcol->Add(m_sketch_banner, 0, wxEXPAND);
    // The bottom 3D-navigator orb handles all view orientation, so no separate view buttons.
    // Fit view is a double-click on the viewport (the tool intercepts it -> zoom_to_volumes).
    vcol->Add(m_viewport, 1, wxEXPAND);
    view_col->SetSizer(vcol);

    // Onshape layout: top toolbar over [ slim left column | center viewport ], with the column
    // docked like Prepare's sidebar: left by default, movable to the right or floating, resizable
    // and collapsible.
    m_aui.init(body_panel);
    m_aui.AddPane(m_form, AuiMgr::sidebar_pane_info().MinSize(m_form->GetMinSize()));
    m_aui.AddPane(view_col, wxAuiPaneInfo().Name("main").CenterPane().PaneBorder(false));
    m_default_layout = m_aui.SavePerspective();
    load_window_layout();
    m_aui.track_docked_size(m_form);
    // The collapse button sits on the canvas edge the sidebar is docked on, and is gone while it
    // floats. A click arrives inside the canvas's mouse handler, so the relayout waits for it.
    m_viewport->set_sidebar_collapse(
        [this] {
            if (m_imgui_sidebar)   // the ImGui sidebar has its own collapse arrow; only a collapsed one needs the canvas button
                return m_sidebar_collapsed ? CollapseSide::Left : CollapseSide::None;
            const wxAuiPaneInfo& sidebar = m_aui.GetPane(m_form);
            if (!sidebar.IsOk() || sidebar.IsFloating())
                return CollapseSide::None;
            return sidebar.dock_direction == wxAUI_DOCK_RIGHT ? CollapseSide::Right : CollapseSide::Left;
        },
        [this] { CallAfter([this] { collapse_sidebar(!m_sidebar_collapsed); }); });
    collapse_sidebar(m_sidebar_collapsed);   // the button's tooltip

    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(m_toolbar, 0, wxEXPAND);
    outer->Add(new wxStaticLine(this, wxID_ANY), 0, wxEXPAND);
    outer->Add(body_panel, 1, wxEXPAND);
    SetSizer(outer);

    // The atlas says a verb is wired; the registrations above say what it runs. Nothing else checks
    // that the two agree, and a broken join is INVISIBLE — the item renders, is enabled, and does
    // nothing when picked — and cannot be seen by reading either side alone. Verify the join once,
    // here, where every registration is complete. Cheap: 89 map lookups, once per panel.
    {
        std::vector<std::string> dead;
        for (int i = 0; i < kDesignToolCount; ++i) {
            const DesignTool& v = kDesignTools[i];
            if (v.action == nullptr || *v.action == '\0')
                continue;               // kernel support, no GUI path — the item shows disabled
            const std::string a(v.action);
            bool ok = false;
            if (a.rfind("key:", 0) == 0) {   // resolved exactly as run_offer_action() resolves it
                const std::string k = a.substr(4);
                if (k.size() >= 3 && k[0] == 'S' && k[1] == '+') {
                    auto it = m_keys_feature.find(int(k[2]) | SC_SHIFT);
                    ok = it != m_keys_feature.end() && bool(it->second);
                } else if (!k.empty()) {
                    auto it = m_keys_sketch.find(int(k[0]));
                    ok = it != m_keys_sketch.end() && bool(it->second);
                }
            } else {
                auto it = m_verb_actions.find(a);
                ok = it != m_verb_actions.end() && bool(it->second);
            }
            if (!ok)
                dead.emplace_back(std::string(v.id) + " -> " + a);
        }
        for (const std::string& d : dead)
            BOOST_LOG_TRIVIAL(error) << "Design offer: wired verb has no action: " << d;
        assert(dead.empty());   // debug builds stop here; release ships the log line
    }

    m_show_origin = wxGetApp().app_config->get_bool("design_show_origin");
    // The tree on the canvas is applied once the viewport exists (see set_imgui_tree callers).
    m_show_bed    = wxGetApp().app_config->get_bool("design_show_bed");
    m_show_toolbar = wxGetApp().app_config->get("design_show_toolbar") != "0";
    if (m_viewport) m_viewport->set_show_bed(m_show_bed);
    set_ui_mode(UiMode::Feature);
    // The Origin and Bed rows from the first paint: nothing else builds them before the first
    // edit, project load or theme switch.
    refresh_pinned();
    build_phase("wiring");
    BOOST_LOG_TRIVIAL(info) << "Design tab build: total " << build_clock.Time() << " ms";
}

void DesignPanel::set_active_tool_btn(ScalableButton* b)
{
    // Onshape-style: the active tool's button gets the Orca accent (teal); the
    // rest revert to the ribbon surface. nullptr clears the whole strip.
    m_active_tool_btn = b;
    const wxColour bg = dp_ribbon_bg(), teal(0x00, 0x96, 0x88);
    for (auto* btn : m_tool_btns) {
        if (btn == nullptr) continue;
        btn->SetBackgroundColour(btn == b ? teal : bg);
        btn->Refresh();
    }
}

// Paint the DoF line. Split out of the solve callback so entering Constrain can re-apply the
// last known state — see m_dof_last.
void DesignPanel::apply_dof_status(int dof, bool ok, bool has_constraints)
{
    if (!m_dof_status) return;
    if (!has_constraints) {
        m_dof_status->SetLabel(wxString());
    } else if (!ok) {
        m_dof_status->SetForegroundColour(wxColour(235, 80, 80));
        m_dof_status->SetLabel(_L("✗ Conflicting constraints"));
    } else if (dof == 0) {
        m_dof_status->SetForegroundColour(wxColour(80, 200, 110));
        m_dof_status->SetLabel(_L("✓ Fully constrained"));
    } else if (dof > 0) {
        m_dof_status->SetForegroundColour(dp_ctl_text());
        m_dof_status->SetLabel(wxString::Format(_L_PLURAL("%d degree of freedom", "%d degrees of freedom", dof), dof));
    } else {
        m_dof_status->SetLabel(wxString());
    }
    m_dof_status->Show(!m_dof_status->GetLabel().IsEmpty());
    m_dof_status->Refresh();
    update_cards_frame(); m_form->Layout();
}

void DesignPanel::set_ui_mode(UiMode m)
{
    // A session's ✓/✗ and Esc are its own; a Move left open would answer them instead, unseen,
    // since the gizmo is not drawn in a sketch.
    if (m != UiMode::Feature) end_body_move(true);
    m_ui_mode = m;
    // Any mode change ends a plane choice under way; the refreshes below put the planes and the
    // ✓/✗ right for it.
    m_choosing_sketch_plane = false;
    if (m != UiMode::Sketch) m_sketch_on.clear();   // no stale "on the picked face" on the next hint
    // A committed loop picked before the session means nothing to the sketch map, but it would
    // still count as a selection and swallow the first Esc. The double-click that opens a sketch
    // for editing makes one with its first click.
    if (m == UiMode::Sketch && m_viewport != nullptr) m_viewport->clear_loop_pick();
    // Inside a batch the widgets are re-laid-out once, at its end: with the tab on screen each switch costs ~60 ms of layout,
    // the plane rebuild and a repaint, and a sketch macro switches twice.
    // The DoF readout describes a SKETCH's constraint state, so it means nothing back in Feature
    // mode — where it nonetheless stayed on screen after every Confirm, Cancel and Escape
    // (752). Cleared here rather than at those three exits because this is the one place
    // all of them pass through, and a fourth exit added later would otherwise reintroduce it.
    // Constrain mode keeps it: that is where the number is the whole point.
    if (m == UiMode::Feature && m_dof_status != nullptr) {
        m_dof_status->SetLabel(wxString());
        m_dof_status->Show(false);
    }
    // Constrain is where the number is the whole point, and clearing it on the way out of
    // Sketch left it blank on the way in — no solve fires merely because the mode changed.
    if (m == UiMode::Constrain)
        apply_dof_status(m_dof_last, m_dof_last_ok, m_dof_last_has);
    wxSizer* s = m_toolbar->GetSizer();
    const bool wx_groups = !m_imgui_ribbon && m_show_toolbar;
    s->Show(m_tb_feature,   wx_groups && m == UiMode::Feature, true);
    s->Show(m_tb_sketch,    wx_groups && m == UiMode::Sketch,  true);
    // Constraint buttons are live in BOTH Sketch and Constrain (Fase 4.2 live path); the
    // Confirm/Cancel action bar (m_tb_action) is already mode-appropriate and stays untouched.
    s->Show(m_tb_relations, wx_groups && (m == UiMode::Sketch || m == UiMode::Constrain), true);
    m_toolbar->Layout();
    m_toolbar->FitInside();   // refresh the horizontal scroll range for the new group widths
    fit_toolbar_height();
    set_active_tool_btn(nullptr);   // no tool selected right after a mode switch
    // The sketch the session works on: one reopened for editing goes by its own name, a new one by
    // the number its commit will give it (feature_name()).
    const bool     reopened    = m == UiMode::Sketch && m_edit_index >= 0 && m_edit_index < int(m_doc.features.size()) &&
                                 m_doc.features[m_edit_index].type == CadFeatureType::Sketch;
    const wxString sketch_name = reopened ? wxString::FromUTF8(m_doc.features[m_edit_index].name)
                                          : wxString::Format(_L("Sketch %d"), m_feature_counter + 1);
    // Phase 3: the docked Sketch card (plane/orientation) shows for the whole Sketch
    // session and hides on Finish/Constrain.
    if (m_box_sketch_session != nullptr && m_form != nullptr) {
        if (m == UiMode::Sketch && m_hdr_sketch_session != nullptr)
            m_hdr_sketch_session->SetLabel(sketch_name);   // the reopened sketch's own name, or the number its commit will give
    // The hint names a new sketch's plane (start_sketch_on_target, after this); a reopened sketch would otherwise show the plane of whichever new sketch came last.
    if (m == UiMode::Sketch && m_sketch_hint != nullptr)
        m_sketch_hint->SetLabel(_L("Pick a tool, or press Menu for the list."));
    m_box_sketch_session->Show(m == UiMode::Sketch);
        update_cards_frame(); m_form->Layout();
        m_form->FitInside();
    }
    // Constraint-manager card follows Constrain mode; rebuilt from the active feature.
    if (m_box_constraints != nullptr && m_form != nullptr) {
        if (m == UiMode::Constrain || m == UiMode::Sketch)
            rebuild_constraint_list();   // Sketch too: a live session has its own constraints
        else
    m_box_constraints->Show(false);
        update_cards_frame(); m_form->Layout();
        m_form->FitInside();
    }
    update_action_bar();   // Sketch/Constrain modes show the unified ✓/✗; Feature idle hides it
    // The reference planes follow the plane choice the mode change just ended
    // (update_reference_planes); without this they would wait for the next tree rebuild.
    update_reference_planes();

    // Say where you are, in words, across the top of the viewport.
    //
    // THE BED IS NOT MUTED HERE: "a plate grid and a sketch grid are the same visual language" is
    // true and still the wrong call, because there IS no sketch grid to replace it. With the bed
    // muted, picking XY and arming Line would leave the viewport an empty grey field — no bed, no
    // grid, no origin, nothing to judge a length or a direction against. The plate grid carries
    // the ground reference for the whole tab. The banner already says where you are; taking the
    // floor away as well would only make the sketch harder to draw. The Feature tree's Bed row is
    // the one thing that governs the bed, in every mode.
    if (m_sketch_banner != nullptr) {
        const bool sketching = (m == UiMode::Sketch);
        if (sketching && m_sketch_banner_txt != nullptr)
            m_sketch_banner_txt->SetLabelText(reopened
                // TRN %1% is the name of the sketch being edited, as its Feature tree row shows it.
                ? format_wxstr(_L("Editing: %1%   ·   N = look normal to the plane   ·   "
                                  "Confirm or Cancel in the toolbar"),
                               sketch_name)
                : wxString::Format(_L("Editing: Sketch %d   ·   N = look normal to the plane   ·   "
                                      "Confirm or Cancel in the toolbar"),
                                   m_feature_counter + 1));
        m_sketch_banner->Show(sketching);
        m_sketch_banner->GetParent()->Layout();
    }
}

void DesignPanel::on_shape_changed()
{
    bool rect = (m_shape->GetSelection() == 0);
    m_width->Enable(rect);
    m_height->Enable(rect);
    m_radius->Enable(!rect);
}

void DesignPanel::set_status_ok()
{
    if (!m_doc.feature_warnings.empty()) {
        // A combine mode that could not be honoured fell back to a new body (Extrude / Revolve /
        // Sweep / Loft): the model is fine, but the user must hear why it is not what they chose.
        const auto& w = m_doc.feature_warnings.back();
        const std::string fname = (w.first >= 0 && w.first < int(m_doc.features.size()))
                                      ? m_doc.features[w.first].name : std::string();
        set_status(StatusKind::Warning, wxString::FromUTF8(fname) + ": " + wxString::FromUTF8(w.second));
    } else {
        const size_t n_tris = m_doc.display_mesh.its.indices.size();
        set_status(wxString::Format(_L_PLURAL("OK — %zu triangle", "OK — %zu triangles", unsigned(n_tris)), n_tris));
    }
    if (m_viewport != nullptr) {
        // A recompute invalidates the gizmo's body centroid; a Move ends with it, keeping its pose.
        if (body_move_pending()) end_body_move(true);
        else                     m_viewport->clear_move_gizmo();   // the Transform card's, if up
        rebuild_disp_meshes();            // apply per-body Move transforms to the display/pick meshes
        feed_pick(true);
        feed_bodies();
    }
    { PhaseLog t("status.sync_sketch_display"); sync_sketch_display(); }
}

int DesignPanel::sketch_extruded_by(int sketch) const
{
    for (int i = 0; i < int(m_doc.features.size()); ++i) {
        const CadFeature& f = m_doc.features[i];
        if ((f.type == CadFeatureType::Extrude || f.type == CadFeatureType::SmBase || f.type == CadFeatureType::SmContourFlange) && f.enabled && f.sketch_ref == sketch) return i;
    }
    return -1;
}

std::vector<int> DesignPanel::loops_extruded_by(int sketch) const
{
    const std::vector<SketchEntity>& ents = m_doc.features[sketch].entities;
    std::vector<int>                 by(ents.size(), -1);
    std::vector<int>                 per_loop;
    for (int i = 0; i < int(m_doc.features.size()); ++i) {
        const CadFeature& f = m_doc.features[i];
        if ((f.type == CadFeatureType::Extrude || f.type == CadFeatureType::SmBase || f.type == CadFeatureType::SmContourFlange) && f.enabled && f.sketch_ref < 0 && !f.entities.empty()) per_loop.push_back(i);
    }
    if (per_loop.empty() || m_viewport == nullptr) return by;
    // A per-loop extrude keeps the loop it took as region_entity_indices_with_holes() lists it, the region's own
    // entities and then its holes', so a loop inside an extruded region goes with it.
    for (const std::vector<int>& loop : m_viewport->region_entity_indices_with_holes(ents)) {
        std::vector<SketchEntity> es;
        for (int ei : loop)
            if (ei >= 0 && ei < int(ents.size())) es.push_back(ents[ei]);
        for (int e : per_loop)
            if (DesignSketchTool::same_entities(es, m_doc.features[e].entities)) {
                for (int ei : loop)
                    if (ei >= 0 && ei < int(by.size()) && by[ei] < 0) by[ei] = e;
                break;
            }
    }
    return by;
}

// Draw every committed sketch that no enabled Extrude consumes, so a sketch stays
// visible (as a translucent face + outline) when it is not part of the solid — e.g.
// after its Extrude is removed, or right after Finish.
void DesignPanel::sync_sketch_display()
{
    if (m_viewport == nullptr) return;
    const int n = int(m_doc.features.size());
    std::vector<DesignSketchTool::DisplaySketch> ds;
    for (int i = 0; i < n; ++i) {
        const CadFeature& f = m_doc.features[i];
        // A Project / Use feature is sketch geometry too (it derives entities on a plane), so it is
        // drawn and picked like one: a projection nobody can see cannot be used as a loft profile.
        if ((f.type != CadFeatureType::Sketch && f.type != CadFeatureType::Project) || !f.enabled || sketch_extruded_by(i) >= 0)
            continue;
        if (!f.entities.empty()) {
            // Drop the entities of any loop already extruded; keep the rest (other loops and non-loop entities) so
            // they stay visible and selectable.
            const std::vector<int>    taken = loops_extruded_by(i);
            std::vector<SketchEntity> shown;
            for (int ei = 0; ei < int(f.entities.size()); ++ei)
                if (taken[ei] < 0) shown.push_back(f.entities[ei]);
            if (!shown.empty()) ds.push_back({ std::move(shown), m_doc.carried_plane(i), i });
        } else if (!f.imported_regions.empty()) {
            // Imported art (Text/SVG) carries no solver entities; synthesize
            // closed line loops from each region contour so it shows as an
            // outline overlay (display only — never stored on the feature).
            // Apply the feature's placement transform so the overlay tracks
            // moves / scales.
            const auto regions = transform_regions(f.imported_regions, f.import_offset,
                                                    f.import_scale_x, f.import_scale_y);
            std::vector<SketchEntity> lines;
            for (const auto& region : regions)
                for (const auto& contour : region) {
                    const int m = int(contour.size());
                    for (int k = 0; k < m; ++k) {
                        SketchEntity e;
                        e.type = SketchEntity::Type::Line;
                        e.p0   = contour[k];
                        e.p1   = contour[(k + 1) % m];
                        lines.push_back(e);
                    }
                }
            if (!lines.empty())
                ds.push_back({ std::move(lines), f.plane, i });
        }
    }
    m_viewport->set_display_sketches(std::move(ds));
}

void DesignPanel::on_add_text()
{
    open_text_dialog(-1);
}

// Text is a FEATURE, "Text N" in the tree, never loose lines in a sketch: that is what makes it
// visible, and editable afterwards (the feature keeps its string, font and height). While the
// dialog is open the feature is drawn in the canvas where it will be — the dialog is modeless
// so it can be moved off it — and Cancel takes it out again. A new text goes on the plane of
// the sketch that is open (committed first if it holds anything), else on the picked face
// (centred on it, ready to engrave), else on the reference plane.
void DesignPanel::open_text_dialog(int feat)
{
    if (m_text_dlg != nullptr) { m_text_dlg->Raise(); return; }
    end_body_move(true);
    end_sketch_plane_choice();   // the text goes on the plane picked before, not on the next click
    m_text_editing = feat >= 0 && feat < int(m_doc.features.size()) && m_doc.features[feat].is_text();
    m_text_feat    = m_text_editing ? feat : -1;
    m_text_face_body = -1;
    m_text_offset    = Vec2d(0, 0);

    DesignTextDialog::Spec initial;
    if (m_text_editing) {
        const CadFeature& f = m_doc.features[feat];
        initial = { wxString::FromUTF8(f.text_string), f.text_font, f.text_height };
        m_doc.checkpoint();   // undo boundary: Cancel restores the text as it was
    } else {
        if (m_viewport && m_viewport->is_sketching()) {
            m_text_plane = m_viewport->mcp_sketch_tool().plane();
            if (m_viewport->live_sketch_has_work()) {
                m_viewport->sketch_confirm_pending();
                if (!finish_sketch_first()) return;   // keep what was drawn: it is its own feature
            } else {
                m_viewport->cancel_sketch();     // an empty sketch was only a way to pick the plane
            }
            end_edit_rollback();
            m_edit_index = -1;
            set_ui_mode(UiMode::Feature);
            sync_sketch_display();
            refresh_tree();
        } else if (m_sel_solid_face >= 0 && m_sel_solid_body >= 0 && m_sel_solid_body < int(m_doc.bodies.size())) {
            const TopoDS_Face face = GeometryEngine::face_by_index(m_doc.bodies[m_sel_solid_body].shape, m_sel_solid_face);
            if (!face.IsNull()) {
                m_text_plane     = SketchPlane::from_face(face);
                m_text_offset    = m_text_plane.project(GeometryEngine::face_centroid_world(face), m_text_plane.normal);
                m_text_face_body = m_sel_solid_body;
            } else {
                m_text_plane = plane_from_choice(m_ref_plane);
            }
        } else {
            m_text_plane = plane_from_choice(m_ref_plane);
        }
    }

    m_text_dlg = new DesignTextDialog(this, m_text_editing ? &initial : nullptr);
    m_text_dlg->on_change = [this] { text_dialog_changed(); };
    m_text_dlg->on_accept = [this] { text_dialog_done(true); };
    m_text_dlg->on_cancel = [this] { text_dialog_done(false); };
    m_text_dlg->Show();
    set_status(StatusKind::Info, m_text_editing ? _L("Edit the text — Enter applies, Esc keeps it as it was")
                                                : _L("Type the text — it appears in the view as you type; Enter inserts, Esc cancels"));
}

void DesignPanel::text_dialog_changed()
{
    if (m_text_dlg == nullptr) return;
    const DesignTextDialog::Spec sp = m_text_dlg->spec();
    const bool have = m_text_feat >= 0 && m_text_feat < int(m_doc.features.size());
    CadFeature outlined;
    outlined.text_string = std::string(sp.text.ToUTF8().data());
    outlined.text_height = sp.height;
    std::string why;   // the dialog's size line tells the person
    if (!outline_text(outlined, WxFontUtils::load_wxFont(sp.font), why)) {
        // Nothing to draw. An edited text keeps its last outline (OK is disabled until there is
        // text again); a new one that has not been accepted simply goes away again.
        if (!m_text_editing && have) {
            m_doc.undo();
            sync_recipe_to_model();   // even to an empty document: see cancel_insert()
            m_text_feat = -1;
            m_feature_counter--;   // the next keystroke brings the same "Text N" back
            refresh_tree();
            sync_sketch_display();
        }
        return;
    }
    if (!have) {
        m_doc.checkpoint();   // undo boundary: the new text (Cancel removes it)
        m_text_feat = push_text_feature(std::move(outlined), m_text_plane, m_text_face_body, m_text_offset);
        refresh_tree();
        set_tree_selection(m_text_feat);
    } else {
        CadFeature& f = m_doc.features[m_text_feat];
        f.imported_regions = std::move(outlined.imported_regions);
        f.text_string      = std::move(outlined.text_string);
        f.text_font        = std::move(outlined.text_font);
        f.text_height      = outlined.text_height;
    }
    sync_sketch_display();   // the overlay draws the feature's regions: the canvas preview
}

bool DesignPanel::outline_text(CadFeature& f, const wxFont& font, std::string& why) const
{
    const std::string face(font.GetFaceName().ToUTF8().data());
    std::shared_ptr<const Emboss::FontFile> file;
    if (font.IsOk() && WxFontUtils::can_load(font))
        file = WxFontUtils::create_font_file(font);
    if (!file) {
        why = "font " + face + " cannot be loaded for text";
        return false;
    }
    ImportRegions regions = text_to_regions(f.text_string, f.text_height, file);
    if (regions.empty()) {
        why = "the text has no outline in font " + face;
        return false;
    }
    f.imported_regions = std::move(regions);
    f.text_font        = WxFontUtils::store_wxFont(font);
    return true;
}

int DesignPanel::push_text_feature(CadFeature outlined, const SketchPlane& plane, int face_body, const Vec2d& position)
{
    m_feature_counter++;
    outlined.type             = CadFeatureType::Sketch;
    outlined.name             = feature_name(_L("Text"));
    outlined.plane            = plane;
    outlined.import_offset    = position;   // the regions are centred on the origin
    outlined.import_on_face   = face_body >= 0;
    outlined.import_face_body = face_body;
    return m_doc.append_feature(std::move(outlined));
}

bool DesignPanel::mcp_outline_text(CadFeature& f, const std::string& text, const std::string& font, bool bold,
                                   bool italic, double height, std::string& why) const
{
    // With no face given, a text keeps the font it is stored in, its Bold and Italic with it, and a new text starts
    // from what the Text dialog starts one from: the face its Font list shows for the font last used. A new text with
    // no height starts at the height last used.
    const bool keep = font.empty() && !f.text_font.empty();
    wxString   face = wxString::FromUTF8(font);
    if (face.empty() && !keep) {
        face = DesignTextDialog::listed_face(DesignTextDialog::last_font());
    } else if (!keep && !wxFontEnumerator::IsValidFacename(face)) {
        why = "font " + font + " is not installed";
        return false;
    }
    f.text_string = text;
    f.text_height = height > 0.0 ? height : DesignTextDialog::last_height();
    // The font the dialog makes of a face and its Bold and Italic boxes.
    return outline_text(f, keep ? WxFontUtils::load_wxFont(f.text_font) : wxFont(wxFontInfo(12).FaceName(face).Bold(bold).Italic(italic)),
                        why);
}

int DesignPanel::mcp_push_text(const std::string& text, const std::string& font, bool bold, bool italic, double height,
                               const SketchPlane& plane, int face_body, const Vec2d& position, std::string& why)
{
    CadFeature outlined;
    if (!mcp_outline_text(outlined, text, font, bold, italic, height, why))
        return -1;
    return push_text_feature(std::move(outlined), plane, face_body, position);
}

int DesignPanel::mcp_push_art(const ImportRegions& regions, const wxString& base_name, const SketchPlane& plane,
                              int face_body, const Vec2d& position)
{
    m_feature_counter++;
    CadFeature f;
    f.type             = CadFeatureType::Sketch;
    f.name             = feature_name(base_name);
    f.imported_regions = regions;
    f.plane            = plane;
    f.import_offset    = position;
    f.import_on_face   = face_body >= 0;
    f.import_face_body = face_body;
    return m_doc.append_feature(std::move(f));
}

void DesignPanel::text_dialog_done(bool accepted)
{
    DesignTextDialog* dlg = m_text_dlg;
    m_text_dlg = nullptr;
    if (dlg != nullptr) dlg->Destroy();
    const int  feat    = m_text_feat;
    const bool editing = m_text_editing;
    m_text_feat    = -1;
    m_text_editing = false;
    const bool have = feat >= 0 && feat < int(m_doc.features.size());

    if (!accepted) {
        if (have) {
            m_doc.undo();   // a new text leaves, an edited one gets its old outline back
            sync_recipe_to_model();   // even to an empty document: see cancel_insert()
        }
        refresh_tree();
        sync_sketch_display();
        set_status(StatusKind::Info, editing ? _L("Text unchanged") : _L("Text canceled"));
        return;
    }
    if (!have) return;
    // Drop a solid-face pick now that the text sits on it, so the next Extrude acts on the text.
    m_sel_solid_face = m_sel_solid_edge = m_sel_solid_body = -1;
    m_doc.recompute();   // a lone sketch yields an empty body; that is expected
    refresh_tree();
    set_tree_selection(feat);
    sync_sketch_display();
    if (editing) {
        set_status_ok();
        return;
    }
    // A new text still has to be placed: the same move/scale gizmo and Confirm/Cancel card as
    // any inserted art. Its Cancel undoes to the checkpoint taken when the text appeared.
    on_transform_imported(feat);
    m_insert_feat = feat;
    open_insert_card(wxString::FromUTF8(m_doc.features[feat].name));
}

void DesignPanel::on_import_svg()
{
    wxFileDialog dlg(this, _L("Import SVG"), wxEmptyString, wxEmptyString,
                     _L("SVG files (*.svg)|*.svg|All files|*.*"),
                     wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() != wxID_OK)
        return;
    const std::string path(dlg.GetPath().ToUTF8().data());
    // Import at 1:1; resize in-canvas via the bbox handles (Move/Scale).
    add_imported_sketch(svg_to_regions(path, 1.0), _L("SVG"));
}

// Run a long CAD computation off the UI thread. A big STEP costs tens of seconds in OCCT
// (parse + tessellate); running it inline froze the whole window — the compositor marked the
// app unresponsive and nothing repainted. The dialog is app-modal, so the document cannot be
// touched while the worker owns it. Exceptions must not escape the worker: `work` is expected
// to swallow them.
// True while a worker owns the document. wxYield below runs pending events — and a queued MCP
// call is one — so the MCP server's Design commands must check this and refuse rather than read or
// change the document under the worker (DesignPanel::mcp_busy).
static std::atomic<int> s_doc_worker_busy{0};

static void run_off_ui_thread(wxWindow* parent, const wxString& message, const std::function<void()>& work)
{
    struct Busy { Busy() { ++s_doc_worker_busy; } ~Busy() { --s_doc_worker_busy; } } busy;
    std::atomic<bool> done{false};
    std::thread worker([&work, &done]() {
        work();
        done.store(true, std::memory_order_release);
    });

    // Input stays blocked for the whole operation: the worker owns the document, so nothing
    // in the UI may mutate it meanwhile. The dialog only appears if the work is actually slow —
    // a fillet on a small body finishes in milliseconds and must not flash a dialog.
    wxWindowDisabler disabler;
    std::unique_ptr<wxProgressDialog> dlg;
    int elapsed_ms = 0;
    while (!done.load(std::memory_order_acquire)) {
        if (dlg == nullptr && elapsed_ms >= 300)
            dlg = std::make_unique<wxProgressDialog>(_L("Design"), message, 100, parent,
                                                     wxPD_AUTO_HIDE | wxPD_SMOOTH);
        if (dlg != nullptr)
            dlg->Pulse();
        wxYield();               // keep the window painting instead of going unresponsive
        wxMilliSleep(30);
        elapsed_ms += 30;
    }
    worker.join();
}

bool DesignPanel::mcp_busy(bool read_only, bool sketch_method, std::string& why) const
{
    if (s_doc_worker_busy.load() > 0) { why = "the model is being rebuilt; try again when it finishes"; return true; }
    // Reading is safe under the rest: an open card, dialog or sketch only keeps a change from
    // landing under it.
    if (read_only) return false;
    // A GUI editor holds a candidate built from the document as it was when it opened; a
    // feature added or removed underneath it would be overwritten, or overwrite, on Confirm. A
    // re-opened sketch holds its index too, and is a sketch session, which the last rule covers.
    if (m_active != Tool::None || (m_edit_index >= 0 && m_ui_mode != UiMode::Sketch)) {
        why = "a feature card is open in the Design tab";
        return true;
    }
    if (m_text_dlg != nullptr) { why = "the Text dialog is open in the Design tab"; return true; }
    if (m_ui_mode == UiMode::Constrain) { why = "the Design tab is constraining a sketch"; return true; }
    // The Move holds a body index that any change to the document, an undo included, could point
    // at another body; the tree edits and Undo refuse under it too.
    if (body_move_pending()) { why = "a body Move is open in the Design tab"; return true; }
    // The sketch commands drive the live sketch session, which is the point of them; everything else
    // changes the feature list, which a live sketch session is about to commit into.
    if (!sketch_method && m_ui_mode == UiMode::Sketch) { why = "a sketch is open in the Design tab"; return true; }
    return false;
}

int DesignPanel::mcp_feature_row() const { return m_tree != nullptr ? m_tree->selection() : -1; }

int DesignPanel::mcp_picked_plane() const { return m_plane_picked && m_ref_plane >= 0 && m_ref_plane <= 2 ? m_ref_plane : -1; }

bool DesignPanel::mcp_select(const DesignSelection& s, std::string& why)
{
    using Kind = DesignSelection::Kind;
    if (m_viewport == nullptr || m_tree == nullptr || m_parts == nullptr) throw Mcp::no_design_view();
    const int  bodies  = int(m_doc.bodies.size());
    DesignSketchTool& tool = m_viewport->mcp_sketch_tool();
    // Everything the selecting below can refuse is tested here, by the tests it runs itself, so that a request that
    // would fail there changes nothing. What the view cannot take now is the session's state, thrown as
    // Mcp::CadPrecondition; what names nothing, or the wrong kind of thing, is the arguments', returned in `why`.
    const auto body_ok = [&] {
        if (s.body >= 0 && s.body < bodies) return true;
        why = "body " + std::to_string(s.body) + " is not a body of the model, which has " + std::to_string(bodies);
        return false;
    };
    const auto handled = [&](bool set, const char* what) {
        if (set) return true;
        throw Mcp::CadPrecondition(std::string("the Design view takes no ") + what + " now");
    };
    using SolidSel = DesignSketchTool::SolidSel;
    const SolidSel solid = s.kind == Kind::Face ? SolidSel::Face : s.kind == Kind::Edges ? SolidSel::Edge : SolidSel::Vertex;
    Vec3d          vertex_pt  = Vec3d::Zero();
    int            shown_loop = -1;   // the loop's number among the regions the view shows, which a click picks
    switch (s.kind) {
    case Kind::None: break;
    case Kind::Body:
        if (!body_ok()) return false;
        break;
    case Kind::Face:
    case Kind::Edges:
    case Kind::Vertex: {
        if (!body_ok()) return false;
        // A body the view cannot take a pick on now (no shape shown, hidden, another the only one picked) is the
        // session's state; can_select_solid() below checks the ids.
        if (std::string state; !tool.body_takes_pick(s.body, &state))
            throw Mcp::CadPrecondition(state);
        if (s.kind == Kind::Vertex) {
            // Its failures keep their kind (a body with no shape, a kernel error) for the call's error.
            const std::vector<Vec3d> vertices = Mcp::cad_body_vertices(m_doc, s.body);
            if (s.vertex < 0 || s.vertex >= int(vertices.size())) {
                why = "vertex " + std::to_string(s.vertex) + " is not one of body " + std::to_string(s.body) + ", which has " +
                      std::to_string(vertices.size());
                return false;
            }
            vertex_pt = vertices[size_t(s.vertex)];
        }
        if (!tool.can_select_solid(solid, s.body, s.face, s.edges, &why)) return false;
        if (!handled(bool(tool.on_solid_selection_changed), "pick on a body")) return false;
        break;
    }
    case Kind::Plane:
        if (s.plane < 0 || s.plane > 2) { why = "plane is XY, XZ or YZ"; return false; }
        // Where update_reference_planes() puts the planes up for a click (no card is open here).
        if (!m_show_origin && !m_choosing_sketch_plane)
            throw Mcp::CadPrecondition("no click can pick a plane now: one does while the Origin row shows the planes "
                                       "(view_set {\"tab\": \"design\", \"origin\": true}) or while Sketch waits "
                                       "for its plane (sketch_create {})");
        if (!handled(bool(tool.on_datum_base_picked), "pick on a plane")) return false;
        break;
    case Kind::Loop: {
        if (s.sketch < 0 || s.sketch >= int(m_doc.features.size()) || m_doc.features[s.sketch].type != CadFeatureType::Sketch) {
            why = "feature " + std::to_string(s.sketch) + " is not a sketch";
            return false;
        }
        const CadFeature& sketch = m_doc.features[s.sketch];
        const std::string named  = "sketch " + std::to_string(s.sketch);
        // Numbered as sketch_describe's closed_loops and solid_extrude's loop number them.
        const std::vector<std::vector<int>> loops = m_viewport->region_entity_indices(sketch.entities);
        if (s.loop < 0 || s.loop >= int(loops.size())) {
            why = "loop " + std::to_string(s.loop) + " is not one of " + named + ", which has " + std::to_string(loops.size()) +
                  (loops.size() == 1 ? " closed loop" : " closed loops");
            return false;
        }
        if (!sketch.enabled)
            throw Mcp::CadPrecondition(named + " is suppressed, so the view does not show it");
        if (const int by = sketch_extruded_by(s.sketch); by >= 0)
            throw Mcp::CadPrecondition(named + " is not on show: " + m_doc.features[by].name +
                                       " takes it whole, so no click picks a loop of it");
        const std::vector<int>    taken = loops_extruded_by(s.sketch);
        std::vector<SketchEntity> own;
        for (const int ei : loops[s.loop]) {
            if (taken[ei] >= 0)
                throw Mcp::CadPrecondition("loop " + std::to_string(s.loop) + " of " + named + " is not on show: " +
                                           m_doc.features[taken[ei]].name + " took it, so no click picks it");
            own.push_back(sketch.entities[ei]);
        }
        shown_loop = tool.display_region_of(s.sketch, own);
        if (shown_loop < 0)
            throw Mcp::CadPrecondition("loop " + std::to_string(s.loop) + " of " + named + " is not on show, so no click picks it");
        if (!handled(bool(tool.on_display_sketch_selected), "pick on a sketch")) return false;
        break;
    }
    case Kind::Feature:
        if (s.feature < 0 || s.feature >= int(m_doc.features.size())) {
            why = "feature " + std::to_string(s.feature) + " is not one of the " + std::to_string(m_doc.features.size()) +
                  " features";
            return false;
        }
        break;
    }

    // Each list's on_select clears what its row lit.
    deselect_rows();
    drop_selection();
    drop_plane_pick();

    switch (s.kind) {
    case Kind::None: set_status(StatusKind::Info, _L("Nothing selected")); break;
    // Its on_select runs apply_body_row(), as a click on the row does.
    case Kind::Body: m_parts->select(s.body); break;
    // The tool fires the solid pick's handler, which sets this panel's half.
    case Kind::Face:
    case Kind::Edges:
    case Kind::Vertex:
        if (!m_viewport->select_solid(solid, s.body, s.face, s.edges, vertex_pt))
            throw Mcp::CadPrecondition("the Design view did not take the pick");
        break;
    case Kind::Plane: tool.on_datum_base_picked(s.plane); break;
    case Kind::Loop:
        m_viewport->set_loop_pick(s.sketch, shown_loop);
        tool.on_display_sketch_selected(s.sketch, shown_loop, -1);
        break;
    // Its on_select lights what the feature made.
    case Kind::Feature: set_tree_selection(s.feature); break;
    }
    // A row's highlight is found before this returns rather than after, where its busy loop would refuse the next
    // call that came in meanwhile.
    if (m_hl_pending) update_feature_highlight();
    m_viewport->request_repaint();
    return true;
}

bool DesignPanel::mcp_edit_sketch(int feature, std::string& why)
{
    if (m_viewport == nullptr) { why = "no viewport"; return false; }
    if (m_viewport->is_sketching()) { why = "a sketch is already open; finish or cancel it first"; return false; }
    return begin_sketch_edit(feature, &why);
}

void DesignPanel::mcp_cancel_sketch()
{
    if (m_viewport) m_viewport->cancel_sketch();
    end_sketch_edit();
    set_status(StatusKind::Info, wxString());
}

DesignPanel::SketchFinish DesignPanel::mcp_finish_sketch()
{
    m_sketch_finish = SketchFinish{};
    if (m_viewport != nullptr && m_viewport->is_sketching()) {
        m_viewport->sketch_confirm_pending();   // a ready edit-op or chain is kept, as the ✓ keeps it
        m_viewport->finish_sketch();            // the commit handler checkpoints, solves, rebuilds and says what it did
    }
    set_ui_mode(UiMode::Feature);
    return m_sketch_finish;
}

// Keep the Model's copy of the recipe in step with the document.
//
// Written only on Commit to Plate, the recipe would be missing from a project saved with Ctrl+S
// after an hour of modelling: no feature history at all, while the app reports success. The 3MF
// exporter saves the recipe it is handed and nothing else.
//
// Every save path (Ctrl+S, Save As, autosave, crash recovery) reads model.cad_recipe, so
// keeping it current after each document change is what makes all of them correct at once,
// rather than teaching each one to ask the Design tab. Commit to Plate means "send this to the
// slicer"; saving must not depend on it.
//
// Cost is a serialization per recompute — tens of KB against an OCCT rebuild that just ran.
void DesignPanel::sync_recipe_to_model()
{
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr) return;
    // An empty document CLEARS it, so a non-CAD project never carries a stale recipe.
    std::string recipe = m_doc.features.empty() ? std::string() : m_doc.serialize_recipe();
    if (recipe == plater->model().cad_recipe)
        return;   // no change — this is the rehydrate of a project that was just opened
    plater->model().cad_recipe = std::move(recipe);

    // The plater's dirty flag rides its own undo/redo stack, which Design edits never touch, and
    // a design that has not been committed to the plate has no ModelObjects either — so without
    // this the project reads as clean: no autosave, and no "unsaved changes" prompt on quit.
    // Same hooks as other project data outside that stack (the auxiliary files, a plate's bed
    // type): the backup's change mark, and the dirty flag that New/Open and the title read.
    Slic3r::put_other_changes();
    plater->set_plater_dirty(true);
    plater->update_title_dirty_status();
}

// Runs recompute() off the UI thread, because on a heavy imported solid it takes seconds.
bool DesignPanel::recompute_guarded(const wxString& message)
{
    bool ok = false;
    m_doc.attached_follow_moves = wxGetApp().app_config->get_bool("design_attached_follow_move");
    run_off_ui_thread(this, message, [this, &ok]() {
        try {
            ok = m_doc.recompute();
        } catch (const std::exception& e) {
            m_doc.error = *e.what() ? e.what() : "OCCT failure";
            ok = false;
        }
    });
    // Only on success: a failed recompute leaves the document mid-edit, and persisting that
    // would save a model the user never had.
    if (ok) sync_recipe_to_model();
    return ok;
}

void DesignPanel::on_import_step()
{
    wxFileDialog dlg(this, _L("Import CAD file"), wxEmptyString, wxEmptyString,
                     _L("STEP files (*.step;*.stp)|*.step;*.stp|Native CAD, converted with cadmpeg (*.sldprt;*.f3d;*.ipt;*.iam;*.catpart;*.fcstd;*.3dm;*.igs;*.iges;*.sat)|*.sldprt;*.f3d;*.ipt;*.iam;*.catpart;*.fcstd;*.3dm;*.igs;*.iges;*.sat|All files|*.*"),
                     wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() != wxID_OK)
        return;
    const std::string path(dlg.GetPath().ToUTF8().data());
    std::string err;
    // Keep the OCCT B-rep (don't mesh it like the slicer importer): each top-level solid
    // becomes a coexisting CadBody, fully editable by the on-face/edge feature tools.
    std::vector<TopoDS_Shape> solids;
    std::string cad_warnings;   // cadmpeg findings for a native CAD file
    run_off_ui_thread(this, _L("Reading STEP…"), [&]() {
        try {
            solids = read_cad_solids(path, err, &cad_warnings);
        } catch (const std::exception& e) {
            err = *e.what() ? e.what() : "OCCT failure";
        }
    });
    if (solids.empty()) {
        set_status(StatusKind::Error, err.empty() ? _L("No solids found in STEP")
                                       : (wxString::Format(_L("STEP import failed: %s"), kernel_error_text(err))));
        return;
    }
    m_doc.checkpoint();   // undo boundary: importing STEP solids
    m_doc.place_on_bed(solids);
    for (const TopoDS_Shape& s : solids) {
        m_feature_counter++;
        CadFeature f;
        f.type           = CadFeatureType::Import;
        f.name           = feature_name("STEP");
        f.imported_solid = s;
        f.mode           = BooleanMode::New;   // each solid is its own coexisting body
        m_doc.append_feature(f);
    }
    bool rebuilt = false;
    run_off_ui_thread(this, _L("Rebuilding model…"), [&]() {
        try {
            rebuilt = m_doc.recompute();
        } catch (const std::exception& e) {
            m_doc.error = *e.what() ? e.what() : "OCCT failure";
        }
    });
    if (!rebuilt) {
        set_status(StatusKind::Error, wxString::Format(_L("STEP import failed: %s"), kernel_error_text(m_doc.error)));
        return;
    }
    set_ui_mode(UiMode::Feature);   // imported solids live in the feature timeline
    refresh_tree();
    set_tree_selection(m_doc.last_added);
    set_status_ok();                // canonical post-recompute viewport/pick/parts refresh
    set_status(cad_warnings.empty() ? StatusKind::Info : StatusKind::Warning, wxString::Format(
        _L_PLURAL("Imported %d solid — pick a face or edge, then Fillet / Cut / Shell to modify",
                  "Imported %d solids — pick a face or edge, then Fillet / Cut / Shell to modify",
                  unsigned(solids.size())),
        int(solids.size())) + (cad_warnings.empty() ? wxString() : wxString::Format(_L(" — the converter reported %s warnings, so check the result"), cad_warnings)));
}

// Import a triangle mesh as a real B-rep body: the triangles are rebuilt into OCCT faces with
// shared topology, then coplanar neighbours are merged so the result has pickable CAD faces
// rather than one face per triangle. Lands in the same CadFeatureType::Import as a STEP, so
// every downstream feature tool (fillet / cut / shell / face-extrude) works on it unchanged.
// One planar face per triangle before merging, so the cost is driven by the triangle count. A dense organic scan has few
// coplanar neighbours to merge away and stays heavy afterwards: ask before freezing the CAD kernel on every recompute.
bool DesignPanel::confirm_large_mesh(size_t triangles)
{
    if (triangles <= MESH_IMPORT_TRIANGLE_WARN)
        return true;
    const int n_tris = int(triangles);
    const wxString q = wxString::Format(
        _L_PLURAL("This mesh has %d triangle. Every triangle becomes a B-rep face before coplanar "
                  "merging, so importing it may take a long time and leave a body that is slow to "
                  "edit. Decimating the mesh first is usually better.\n\nImport anyway?",
                  "This mesh has %d triangles. Every triangle becomes a B-rep face before coplanar "
                  "merging, so importing it may take a long time and leave a body that is slow to "
                  "edit. Decimating the mesh first is usually better.\n\nImport anyway?", n_tris),
        n_tris);
    MessageDialog dlg(this, q, _L("Large mesh"), wxYES_NO | wxICON_WARNING);
    return dlg.ShowModal() == wxID_YES;
}

void DesignPanel::import_mesh_parts(const std::vector<TriangleMesh>& parts, const wxString& label)
{
    auto fail = [this](const wxString& msg) { set_status(StatusKind::Error, msg); };
    size_t triangles = 0;
    for (const TriangleMesh& m : parts)
        triangles += m.its.indices.size();
    if (!confirm_large_mesh(triangles))
        return;
    std::vector<TopoDS_Shape> shapes;
    GeometryEngine::MeshBrepStats open{};   // the pieces that are not closed solids, added up
    int open_pieces = 0;
    wxBusyCursor busy3;
    try {
        for (const TriangleMesh& m : parts) {
            if (m.its.indices.empty()) continue;
            GeometryEngine::MeshBrepStats st;
            TopoDS_Shape sh = GeometryEngine::mesh_to_brep(m.its, MESH_IMPORT_TOLERANCE, MESH_IMPORT_MERGE_ANGLE_DEG, st);
            if (sh.IsNull())
                continue;
            shapes.push_back(sh);
            if (!st.is_solid) {
                ++open_pieces;
                open.boundary_edges    += st.boundary_edges;
                open.nonmanifold_edges += st.nonmanifold_edges;
                open.kept_tris         += st.kept_tris;
                open.faces_final       += st.faces_final;
            }
        }
    } catch (const std::exception& e) {
        fail(wxString::Format(_L("Mesh conversion failed: %s"), kernel_error_text(e.what())));
        return;
    }
    if (shapes.empty()) { fail(_L("No usable geometry in the mesh")); return; }
    m_doc.place_on_bed(shapes);
    m_doc.checkpoint();
    for (const TopoDS_Shape& sh : shapes) {
        m_feature_counter++;
        CadFeature f;
        f.type = CadFeatureType::Import; f.name = feature_name(label); f.imported_solid = sh; f.mode = BooleanMode::New;
        m_doc.append_feature(f);
    }
    if (!recompute_guarded(_L("Rebuilding model…"))) {
        fail(wxString::Format(_L("Import failed: %s"), kernel_error_text(m_doc.error)));
        return;
    }
    set_ui_mode(UiMode::Feature);
    refresh_tree();
    set_tree_selection(m_doc.last_added);
    set_status_ok();
    if (open_pieces > 0)
        warn_open_shell(open);
    else
        set_status(StatusKind::Info, wxString::Format(_L_PLURAL("Imported %d body, centred on the bed", "Imported %d bodies, centred on the bed", unsigned(shapes.size())), int(shapes.size())));
}

// Never dress an open shell up as a solid: say it is not watertight and why, a defect of the source mesh the user
// needs to know about before cutting features into it.
void DesignPanel::warn_open_shell(const GeometryEngine::MeshBrepStats& stats)
{
    set_status(StatusKind::Warning, wxString::Format(
        _L("Imported as an open shell (not watertight). Boundary edges: %d, non-manifold "
           "edges: %d, triangles: %d → faces: %d. The source mesh has holes or duplicated "
           "geometry; boolean features may fail on it"),
        stats.boundary_edges, stats.nonmanifold_edges, stats.kept_tris, stats.faces_final));
}

void DesignPanel::on_import_mesh()
{
    wxFileDialog dlg(this, _L("Import mesh"), wxEmptyString, wxEmptyString,
                     _L("Mesh files (*.stl;*.obj;*.3mf)|*.stl;*.obj;*.3mf|All files|*.*"),
                     wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() != wxID_OK)
        return;
    const std::string path(dlg.GetPath().ToUTF8().data());

    auto fail = [this](const wxString& msg) {
        set_status(StatusKind::Error, msg);
    };

    // Load the triangles with the slicer's own readers — no new mesh dependency.
    TriangleMesh mesh;
    const std::string ext = boost::algorithm::to_lower_copy(
        boost::filesystem::path(path).extension().string());
    // Several separate pieces (a 3MF assembly, or an STL/OBJ holding more than one shell) are separate bodies:
    // each connected piece becomes its own B-rep body, the whole group is then centred on the bed together so
    // the relative layout survives. Without this, mesh_to_brep fuses them into ONE body and Boolean sees one.
    auto import_parts = [this](const std::vector<TriangleMesh>& parts, const wxString& label) { import_mesh_parts(parts, label); };
    if (ext == ".3mf") {
        std::vector<TriangleMesh> parts;
        try {
            Model model = Model::read_from_file(path);
            for (const ModelObject* o : model.objects) {
                TriangleMesh m = o->mesh();
                if (!o->instances.empty()) m.transform(o->instances.front()->get_transformation().get_matrix());
                for (TriangleMesh& piece : m.split()) parts.push_back(std::move(piece));
            }
        } catch (const std::exception& e) {
            fail(wxString::Format(_L("Could not read the 3MF file: %s"), wxString::FromUTF8(e.what())));
            return;
        }
        import_parts(parts, _L("3MF"));
        return;
    }
    if (ext == ".stl") {
        if (!mesh.ReadSTLFile(path.c_str())) { fail(_L("Could not read the STL file")); return; }
    } else if (ext == ".obj") {
        ObjInfo     obj_info;
        std::string obj_err;
        if (!load_obj(path.c_str(), &mesh, obj_info, obj_err)) {
            fail(wxString::Format(_L("Could not read the OBJ file: %s"), wxString::FromUTF8(obj_err)));
            return;
        }
    } else {
        fail(_L("Unsupported mesh format (STL and OBJ are supported)"));
        return;
    }
    if (mesh.its.indices.empty()) { fail(_L("The mesh contains no triangles")); return; }
    if (std::vector<TriangleMesh> pieces = mesh.split(); pieces.size() > 1) { import_parts(pieces, _L("Mesh")); return; }

    if (!confirm_large_mesh(mesh.its.indices.size()))
        return;

    wxBusyCursor busy;
    GeometryEngine::MeshBrepStats stats;
    TopoDS_Shape shape;
    try {
        shape = GeometryEngine::mesh_to_brep(mesh.its, MESH_IMPORT_TOLERANCE,
                                             MESH_IMPORT_MERGE_ANGLE_DEG, stats);
    } catch (const std::exception& e) {
        fail(wxString::Format(_L("Mesh conversion failed: %s"), kernel_error_text(e.what())));
        return;
    }
    if (shape.IsNull()) { fail(_L("Mesh conversion produced no geometry")); return; }

    { std::vector<TopoDS_Shape> one{shape}; m_doc.place_on_bed(one); shape = one[0]; }
    m_doc.checkpoint();   // undo boundary: importing a mesh as a B-rep body
    m_feature_counter++;
    CadFeature f;
    f.type           = CadFeatureType::Import;
    f.name           = feature_name(_L("Mesh"));
    f.imported_solid = shape;
    f.mode           = BooleanMode::New;   // its own coexisting body, like a STEP solid
    m_doc.append_feature(f);

    if (!recompute_guarded(_L("Rebuilding model…"))) {
        fail(wxString::Format(_L("Mesh import failed: %s"), kernel_error_text(m_doc.error)));
        return;
    }
    set_ui_mode(UiMode::Feature);
    refresh_tree();
    set_tree_selection(m_doc.last_added);
    set_status_ok();

    // Report what the mesh actually was.
    if (stats.is_solid) {
        set_status(StatusKind::Info, wxString::Format(
            _L("Imported solid — triangles: %d → faces: %d, volume %.2f mm³. Pick a face or edge, "
               "then Fillet / Cut / Shell to modify"),
            stats.kept_tris, stats.faces_final, stats.volume));
    } else {
        warn_open_shell(stats);
    }
    m_status->Refresh();
}

void DesignPanel::add_imported_sketch(
    const std::vector<std::vector<std::vector<Vec2d>>>& regions,
    const wxString& base_name)
{
    if (regions.empty()) {
        set_status(StatusKind::Error, _L("No importable geometry found"));
        return;
    }
    // DRAWING, not importing: if a sketch is open, the art belongs IN it. The outlines become
    // ordinary line entities, so they can be constrained, trimmed and extruded with everything
    // else on that plane. Committing a separate Sketch feature while the user is mid-sketch put
    // the art on its own plane-origin feature and left the sketch they were drawing untouched.
    // (Text no longer comes through here: it is its own feature, see open_text_dialog.)
    if (m_viewport && m_viewport->is_sketching() && m_viewport->add_sketch_regions(regions)) {
        set_status(StatusKind::Info, wxString::Format(_L("%s added to the sketch — Confirm to commit it"),
                                            base_name));
        return;
    }
    m_doc.checkpoint();   // undo boundary: importing Text/SVG art

    // #4: when a solid face is selected, drop the art ON that face, centred on it (ready to
    // engrave). Otherwise place it on the draw-plane dropdown at the plane origin (legacy).
    SketchPlane plane;
    Vec2d       offset    = Vec2d::Zero();
    int         face_body = -1;
    if (m_sel_solid_face >= 0 && m_sel_solid_body >= 0 && m_sel_solid_body < int(m_doc.bodies.size())) {
        const TopoDS_Face face =
            GeometryEngine::face_by_index(m_doc.bodies[m_sel_solid_body].shape, m_sel_solid_face);
        if (!face.IsNull()) {
            plane = SketchPlane::from_face(face);
            const Vec3d cw   = GeometryEngine::face_centroid_world(face);
            const Vec2d c_uv = plane.project(cw, plane.normal);   // face centre in plane (u,v)
            Vec2d lo(1e30, 1e30), hi(-1e30, -1e30);               // bbox of the imported art
            for (const auto& reg : regions)
                for (const auto& loop : reg)
                    for (const Vec2d& p : loop) { lo = lo.cwiseMin(p); hi = hi.cwiseMax(p); }
            offset    = c_uv - 0.5 * (lo + hi);                   // centre the art on the face
            face_body = m_sel_solid_body;
        }
    }
    if (face_body < 0)
        plane = plane_from_choice(m_ref_plane);

    // Drop the live face selection (its body is now remembered on import_face_body): otherwise
    // the next Extrude would push/pull that face instead of extruding the placed art.
    m_sel_solid_face = m_sel_solid_edge = m_sel_solid_body = -1;

    const int newidx = mcp_push_art(regions, base_name, plane, face_body, offset);
    SketchPlane fp;   // the art rides the face, whichever way an earlier step moves it
    if (face_body >= 0 && newidx >= 0 && m_doc.plane_of_face(face_body, m_sel_solid_face, fp)) {
        m_doc.features[size_t(newidx)].attach_body = face_body;
        m_doc.features[size_t(newidx)].attach_face = m_sel_solid_face;
    }
    m_doc.recompute();   // a lone sketch yields an empty body; that is expected
    refresh_tree();
    set_tree_selection(newidx);   // select the new art
    sync_sketch_display();
    on_transform_imported(newidx);   // in-canvas place/size gizmo ON
    // The feature is provisional until the user explicitly Confirms (Onshape gate). The
    // Insert card carries Confirm/Cancel; Cancel undoes this insert.
    m_insert_feat = newidx;
    open_insert_card(base_name);
}

// Show the Insert Confirm/Cancel card while the imported art is being placed/sized.
void DesignPanel::open_insert_card(const wxString& base_name)
{
    end_body_move(true);
    m_active = Tool::Insert;
    end_sketch_plane_choice();
    if (m_hdr_insert) m_hdr_insert->SetLabel(base_name);
    m_box_insert->Show(true);
    update_cards_frame(); m_form->Layout();
    m_form->FitInside();
    update_action_bar();   // surface the unified ✓/✗
    // TRN Design tab status; %s is the inserted item, such as "Text" or "SVG".
    set_status(StatusKind::Info, wxString::Format(_L("%s — drag to place/size, then Confirm"), base_name));
}

// Confirm: keep the placed art and leave the placement gizmo. The feature is already in
// the timeline (added provisionally); we just tear down the transient tool/gizmo state.
void DesignPanel::finalize_insert()
{
    const int feat = m_insert_feat;
    m_insert_feat = -1;
    if (m_viewport) m_viewport->cancel_sketch();   // exit the TransformArt gizmo
    close_tool();                                  // hides the Insert card, clears m_active
    set_ui_mode(UiMode::Feature);                  // imported art lives in the feature timeline
    if (feat >= 0 && feat < int(m_doc.features.size())) set_tree_selection(feat);
    sync_sketch_display();
    refresh_tree();
    set_status_ok();
}

// Cancel: discard the provisional insert (undo restores the pre-insert feature list).
void DesignPanel::cancel_insert()
{
    m_insert_feat = -1;
    if (m_viewport) m_viewport->cancel_sketch();   // exit the TransformArt gizmo
    m_doc.undo();                                  // remove the just-added imported feature
    // The model's copy of the recipe follows, also when the undo leaves the document empty, which
    // refresh_tree() does not write: a stale copy would bring the art back the next time the empty
    // document is filled from the model (hydrate_from_model).
    sync_recipe_to_model();
    close_tool();
    set_ui_mode(UiMode::Feature);
    sync_sketch_display();
    refresh_tree();
    set_status(StatusKind::Info, _L("Insert canceled"));
}

void DesignPanel::edit_art_placement(int feat)
{
    m_doc.checkpoint();   // undo boundary: re-placing imported art
    on_transform_imported(feat);
    m_insert_feat = feat;
    open_insert_card(wxString::FromUTF8(m_doc.features[feat].name));
}

void DesignPanel::on_transform_imported(int feat_idx)
{
    if (feat_idx < 0 || feat_idx >= int(m_doc.features.size()) || !m_viewport)
        return;
    const CadFeature& f = m_doc.features[feat_idx];
    if (f.imported_regions.empty())
        return;
    end_body_move(true);   // the art's placement gizmo and ✓/✗ take over from a Move left open
    end_sketch_plane_choice();   // ...and from a plane choice: the gizmo takes the clicks it was waiting for
    // In-canvas bbox handles (replaces the Move/Scale dialog): drag a corner to scale,
    // the centre to move. Values stream back via set_on_imported_transform.
    m_viewport->begin_imported_transform(feat_idx, f.imported_regions, f.plane,
                                         f.import_offset, f.import_scale_x, f.import_scale_y);
    set_status(StatusKind::Info, _L("Drag a corner to scale, the center to move — Enter or ✓ when done, Esc to discard"));
}

void DesignPanel::on_add_sketch()
{
    SketchShape shape = (m_shape->GetSelection() == 1) ? SketchShape::Circle
                                                        : SketchShape::Rectangle;
    wxString where;                                            // named for the status line
    SketchPlane plane = sketch_plane_from_selection(where);    // picked face, else the 3D plane click
    m_feature_counter++;
    const int sk = m_doc.add_sketch(shape, plane, m_width->GetValue(), m_height->GetValue(),
                                    m_radius->GetValue(), feature_name(_L("Sketch")));
    {   // drawn on a picked face: it follows that face through edits upstream, as a sketch drawn with the sketch tool does
        const int fb = (m_sel_solid_face >= 0 && m_sel_solid_body >= 0) ? m_sel_solid_body : m_pick_face_body;
        const int fi = (m_sel_solid_face >= 0 && m_sel_solid_body >= 0) ? m_sel_solid_face : m_pick_face;
        SketchPlane fp;
        if (sk >= 0 && fb >= 0 && fi >= 0 && m_doc.plane_of_face(fb, fi, fp)) {
            m_doc.features[sk].attach_body = fb;
            m_doc.features[sk].attach_face = fi;
        }
    }
    m_doc.recompute();  // a lone sketch yields an empty body; that is expected
    set_status(StatusKind::Info, wxString::Format(_L("Sketch added (plane: %s) — select it, then right-click to Extrude"), where));
    refresh_tree();
}

// Extrude should consume only the clicked loop when a specific region of the resolved
// sketch is selected and that loop actually has entities.
bool DesignPanel::extrude_uses_loop() const
{
    return m_viewport != nullptr
        && m_viewport->loop_pick_region() >= 0
        && m_extrude_sketch_ref >= 0
        && m_extrude_sketch_ref == m_viewport->loop_pick_feature()
        && m_extrude_sketch_ref < int(m_doc.features.size())
        && !m_viewport->selected_loop_entities().empty();
}

// Default name of the feature being added: the card's own header word and number ("Extrude 3"),
// so the tree row and the card title that preceded it read the same, in the user's language.
std::string DesignPanel::feature_name(const wxString& kind) const
{
    return std::string((kind + wxString::Format(" %d", m_feature_counter)).ToUTF8().data());
}

void DesignPanel::on_add_extrude()
{
    BooleanMode mode = static_cast<BooleanMode>(m_mode->GetSelection());  // New/Add/Cut/Intersect
    m_feature_counter++;
    const std::string name = feature_name(_L_CONTEXT("Extrude", "Design"));
    const int n_before = int(m_doc.features.size());
    int idx = -1;
    // The face-profile and loop selections the feature takes are consumed once it is built: when its rebuild fails the
    // card stays open with them (confirm_tool()).
    const bool from_face = m_extrude_face_src >= 0;
    const bool from_loop = !from_face && extrude_uses_loop();
    if (from_face) {
        // Onshape face-extrude: the picked solid face is the profile (no sketch wire).
        idx = m_doc.add_extrude_face(m_extrude_face_src, m_distance->GetValue(), false, mode, name);
    } else if (from_loop) {
        // Extrude just the selected loop (its entity subset), leaving the source sketch's
        // other loops intact and still selectable.
        if (::getenv("ORCA_CAD_PICK_TRACE"))
            std::fprintf(stderr, "[pick] on_add_extrude: feat=%d reg=%d ents=%zu\n",
                         m_extrude_sketch_ref, m_viewport->loop_pick_region(),
                         m_viewport->selected_loop_entities().size());
        // Ctrl multi-profile: the kernel refuses disjoint regions in ONE extrude (on purpose), so each
        // picked region becomes its own feature with the same mode and depth. idx ends on the last,
        // so the end-condition fields below land on it; the earlier ones keep the blind defaults.
        std::vector<std::vector<SketchEntity>> groups = m_viewport->selected_loop_groups();
        if (groups.empty()) groups.push_back(m_viewport->selected_loop_entities());
        for (size_t gi = 0; gi < groups.size(); ++gi) {
            if (gi > 0) m_feature_counter++;
            const std::string gname = gi == 0 ? name : feature_name(_L("Extrude"));
            idx = m_doc.add_extrude_entities(groups[gi], m_doc.features[m_extrude_sketch_ref].plane,
                                             m_distance->GetValue(), false, mode, gname);
        }
    } else {
        idx = m_doc.add_extrude(m_extrude_sketch_ref, m_distance->GetValue(), false, mode, name);
    }
    // Carry the Onshape end-condition / taper / flip / up-to-face onto the new feature so the
    // committed solid matches the preview (build_candidate sets the same fields).
    for (int fi = std::max(n_before, 0); idx >= 0 && fi <= idx && fi < int(m_doc.features.size()); ++fi) {
        CadFeature& f = m_doc.features[fi];
        f.extrude_end = static_cast<ExtrudeEnd>(m_extrude_end->GetSelection());
        f.distance2   = m_distance2->GetValue();
        f.taper_deg   = m_taper->GetValue();
        f.flip        = m_flip->GetValue();
        f.thin_in     = m_thin_in->GetValue();
        f.thin_out    = m_thin_out->GetValue();
        f.up_to_face  = (f.extrude_end == ExtrudeEnd::UpToFace) ? m_sel_solid_face : -1;
        // multi-body: act on the picked body, else the body the profile touches (-1 = last)
        f.target_body = m_sel_solid_body >= 0 ? m_sel_solid_body : m_extrude_auto_body;
        // On-face Text/SVG remembers its host body even after the face pick was cleared by
        // the placement recompute, so the engraving Cut hits the right solid.
        if (m_extrude_sketch_ref >= 0 && m_extrude_sketch_ref < int(m_doc.features.size())
            && m_doc.features[m_extrude_sketch_ref].import_on_face)
            f.target_body = m_doc.features[m_extrude_sketch_ref].import_face_body;
    }
    if (!recompute_guarded(_L("Rebuilding model…"))) {
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    } else {
        if (from_face) m_extrude_face_src = -1;
        if (from_loop) m_viewport->clear_loop_pick();
        set_status_ok();
    }
    refresh_tree();
}

void DesignPanel::on_add_dressup()
{
    if (m_doc.body.IsNull()) {
        set_status(_L("Add a solid (sketch + extrude) first"));
        return;
    }
    FaceGroup fg = static_cast<FaceGroup>(m_face_group->GetSelection()); // Top=0..All=3
    double    sz = m_dressup_size->GetValue();
    bool      fillet = (m_dressup_type->GetSelection() == 0);

    m_feature_counter++;
    // Click-selected solid edges are the target; otherwise dress the whole face-group.
    int didx = -1;
    const std::vector<int> edges = dressup_edges();
    if (!edges.empty()) {
        if (fillet)
            didx = m_doc.add_fillet(sz, edges, feature_name(_L("Fillet")));
        else
            didx = m_doc.add_chamfer(sz, edges, feature_name(_L("Chamfer")));
    } else if (fillet)
        didx = m_doc.add_fillet(sz, fg, feature_name(_L("Fillet")));
    else
        didx = m_doc.add_chamfer(sz, fg, feature_name(_L("Chamfer")));
    if (didx >= 0 && didx < int(m_doc.features.size())) apply_dressup_law(m_doc.features[didx]);
    // Dress the picked body (its face/edge ids are body-local). -1 = last body.
    if (didx >= 0 && didx < int(m_doc.features.size()))
        m_doc.features[didx].target_body = m_sel_solid_body;

    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();

    refresh_tree();
}

// Hole and Thread LATCH the geometry they were opened or picked on; Thicken / Shell / Draft read
// the live selection instead. Both models are right for what they are — a placement tool with its
// own plane state, versus an operation whose operand IS the selected face — and the latch is the
// kinder of the two now that a click on empty canvas clears the selection (od0): a stray
// click costs a Thicken pick, and costs a Hole nothing. What was missing is that nothing in the
// Hole/Thread card NAMED the latched face, so after such a click the only words on screen were
// the viewport's "Nothing selected" — over a ghost still drawn on the face Confirm would drill.
// That reads as a contradiction and was filed as one (200). The card now says what it
// holds, the way the other three cards already do. Pass -1 for "none, using the plane dropdown".
void DesignPanel::set_hole_target_label(int face)
{
    if (m_hole_target_label)
        m_hole_target_label->SetLabel(face >= 0 ? wxString::Format(_L("Face %d"), face)
                                                : _L("(none — uses Hole plane)"));
}

// Thread also latches onto a circular EDGE (a cylinder's rim), so it has two kinds to name.
void DesignPanel::set_thread_target_label(int face, int edge)
{
    if (!m_thread_target_label) return;
    m_thread_target_label->SetLabel(
        face >= 0 ? wxString::Format(_L("Face %d"), face)
      : edge >= 0 ? wxString::Format(_L("Edge %d"), edge)
                  : _L("(none — uses Thread plane)"));
}

SketchPlane DesignPanel::hole_plane() const
{
    if (m_hole_on_face) return m_hole_face_plane;
    SketchPlane p = plane_from_index(m_hole_plane->GetSelection());
    p.origin += m_doc.modeling_origin;
    return p;
}

// A hole or thread picked on a face is told which one, so the rebuild can carry its plane with the face when an earlier
// step is edited. Only if the face is what the plane was made from: a planar face for a hole, a cylinder for a thread.
void DesignPanel::attach_to_face(CadFeature& f, int body, int face, bool cylinder) const
{
    f.attach_body = f.attach_face = -1;
    if (body < 0 || face < 0 || body >= int(m_doc.bodies.size())) return;
    const TopoDS_Face fc = GeometryEngine::face_by_index(m_doc.bodies[size_t(body)].shape, face);
    if (fc.IsNull()) return;
    if (cylinder ? !GeometryEngine::cylinder_of_face(fc).ok : BRepAdaptor_Surface(fc).GetType() != GeomAbs_Plane) return;
    f.attach_body = body;
    f.attach_face = face;
}

void DesignPanel::on_add_hole()
{
    if (m_doc.body.IsNull()) {
        set_status(_L("Add a solid (sketch + extrude) first"));
        return;
    }
    SketchPlane plane   = hole_plane();
    double      dia     = m_hole_diameter->GetValue();
    double      depth   = m_hole_depth->GetValue();
    bool        through = m_hole_through->GetValue();
    double      px      = m_hole_x->GetValue();
    double      py      = m_hole_y->GetValue();

    m_feature_counter++;
    const int hidx = m_doc.add_hole(dia, depth, through, px, py, plane,
                                    feature_name(_L_CONTEXT("Hole", "Design")));
    // On-face holes drill the body the face belongs to (even after the pick was cleared).
    if (m_hole_on_face && hidx >= 0 && hidx < int(m_doc.features.size())) {
        m_doc.features[hidx].target_body = m_hole_face_body;
        attach_to_face(m_doc.features[hidx], m_hole_face_body, m_hole_face, false);
    }

    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();

    refresh_tree();
}

SketchPlane DesignPanel::thread_plane() const
{
    if (m_thread_on_face) return m_thread_face_plane;
    SketchPlane p = plane_from_index(m_thread_plane->GetSelection());
    p.origin += m_doc.modeling_origin;
    return p;
}

void DesignPanel::apply_thread_standard()
{
    if (!m_thread_std) return;
    const int sel = m_thread_std->GetSelection();
    if (sel <= 0) return;   // 0 = "Custom" → leave the manual spins untouched

    const ThreadSpec* s = find_thread_standard(
        m_thread_std->GetString(sel).utf8_string());
    if (!s) return;

    // Pitch and depth are the defining "measures" of the standard — always apply. The field
    // holds the NOMINAL (major) diameter for both roles; the kernel bores an internal thread to
    // major - 2 x depth, so its depth is the tapped one, (major - minor) / 2.
    const bool internal = m_thread_internal && m_thread_internal->GetValue();
    if (m_thread_pitch) m_thread_pitch->SetValue(s->pitch_mm);
    if (m_thread_depth) m_thread_depth->SetValue(internal ? s->internal_depth_mm() : s->thread_depth_mm());
    if (m_thread_radius) m_thread_radius->SetValue(s->major_diameter_mm);

    if (m_status)
        set_status(wxString::Format(_L("Thread standard: %s  (pitch %.3g mm)"),
                                            m_thread_std->GetString(sel), s->pitch_mm));
}

void DesignPanel::infer_thread_spec(double diameter, bool internal)
{
    // Snap to the nearest standard thread (nearest_thread_standard: a Ø9.9 boss gives M10, a
    // Ø4.134 tap-drill hole M5), so the M diameter, pitch AND depth all follow from the cylinder.
    const ThreadSpec* nearest = nearest_thread_standard(diameter, internal);
    if (nearest == nullptr) { if (m_thread_radius) m_thread_radius->SetValue(diameter); return; }
    const ThreadSpec& s = *nearest;
    if (m_thread_std)    m_thread_std->SetSelection(int(nearest - thread_standards().data()) + 1);    // row 0 is "Custom"
    if (m_thread_radius) m_thread_radius->SetValue(s.major_diameter_mm);  // field = NOMINAL diameter
    if (m_thread_pitch)  m_thread_pitch->SetValue(s.pitch_mm);
    if (m_thread_depth)  m_thread_depth->SetValue(internal ? s.internal_depth_mm() : s.thread_depth_mm());
}

void DesignPanel::on_add_thread()
{
    bool internal = m_thread_internal->GetValue();
    if (internal && m_doc.body.IsNull()) {
        set_status(StatusKind::Warning, _L("Thread needs a solid body — add or import one first"));
        return;
    }
    SketchPlane plane = thread_plane();

    m_feature_counter++;
    const int tidx = m_doc.add_thread(m_thread_radius->GetValue() * 0.5, m_thread_pitch->GetValue(),
                     m_thread_height->GetValue(), m_thread_depth->GetValue(),
                     internal, m_thread_x->GetValue(), m_thread_y->GetValue(),
                     plane, feature_name(_L("Thread")));
    // On-surface internal thread taps the body the cylindrical face belongs to.
    if (m_thread_on_face && tidx >= 0 && tidx < int(m_doc.features.size())) {
        m_doc.features[tidx].target_body = m_thread_face_body;
        attach_to_face(m_doc.features[tidx], m_thread_face_body, m_thread_face, true);
    }

    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();

    refresh_tree();
}

void DesignPanel::on_add_revolve()
{
    if (m_revolve_sketch_ref < 0 || m_revolve_sketch_ref >= int(m_doc.features.size())) {
        set_status(_L("Pick a sketch profile to revolve first"));
        return;
    }
    const BooleanMode mode = static_cast<BooleanMode>(m_revolve_mode->GetSelection());
    if (mode != BooleanMode::New && m_doc.body.IsNull()) {
        set_status(StatusKind::Warning, _L("Revolve needs a solid body — add or import one first"));
        return;
    }
    m_feature_counter++;
    int axis = 0, axis_entity = -1;
    read_revolve_axis(m_revolve_axis, m_revolve_axis_ents, axis, axis_entity);
    const int idx = m_doc.add_revolve(m_revolve_sketch_ref, m_revolve_angle->GetValue(), axis,
                                      m_revolve_flip->GetValue(), mode, feature_name(_L("Revolve")));
    m_doc.features[idx].revolve_axis_entity = axis_entity;

    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();

    refresh_tree();
}

void DesignPanel::on_add_sweep()
{
    const bool face_profile = m_sweep_profile_face >= 0;
    if (!face_profile && (m_sweep_profile_ref < 0 || m_sweep_profile_ref >= int(m_doc.features.size()))) {
        set_status(_L("Pick a profile to sweep first: a sketch, or a face of a body"));
        return;
    }
    const int sel = m_sweep_path->GetSelection();
    const int path_ref = (sel != wxNOT_FOUND)
        ? int(reinterpret_cast<intptr_t>(m_sweep_path->GetClientData(sel))) : -1;
    if (path_ref < 0) {
        set_status(_L("Pick a path sketch for the sweep"));
        return;
    }
    const BooleanMode mode = static_cast<BooleanMode>(m_sweep_mode->GetSelection());
    if (mode != BooleanMode::New && m_doc.body.IsNull()) {
        set_status(StatusKind::Warning, _L("Sweep needs a solid body — add or import one first"));
        return;
    }
    m_feature_counter++;
    const int sw = m_doc.add_sweep(face_profile ? -1 : m_sweep_profile_ref, path_ref, mode,
                                   feature_name(_L("Sweep")));
    if (sw >= 0 && sw < int(m_doc.features.size())) {
        if (face_profile) { m_doc.features[sw].loft_profile_faces = { m_sweep_profile_face }; m_doc.features[sw].target_body = m_sweep_profile_face_body; }
        else if (!m_sweep_profile_loop.empty()) m_doc.features[sw].loft_profile_loops = { m_sweep_profile_loop };
    }

    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();

    refresh_tree();
}

void DesignPanel::fill_loft_rows(CheckListField* list, std::vector<int>& idx, std::vector<std::vector<int>>& row_loop,
                                const std::vector<int>& refs, const std::vector<std::vector<int>>& chosen,
                                std::vector<int>* row_face, const LoftFacePick* picks)
{
    list->Clear();
    idx.clear();
    row_loop.clear();
    if (row_face) row_face->clear();
    const auto face_row = [&](int k) {
        if (picks == nullptr || picks[k].face < 0) return;
        const int row = list->Append(wxString::Format(k == 0 ? _L("Face %d of body %d — start") : _L("Face %d of body %d — end"), picks[k].face, picks[k].body + 1));
        idx.push_back(-1);
        row_loop.push_back({});
        if (row_face) row_face->push_back(picks[k].face);
        list->Check(row, picks[k].on);
    };
    face_row(0);
    for (int i = 0; i < int(m_doc.features.size()); ++i) {
        const CadFeature& sf = m_doc.features[i];
        if (sf.type != CadFeatureType::Sketch) continue;
        const auto loops = CadDocument::sketch_closed_loops(sf);
        const size_t rows = loops.size() < 2 ? 1 : loops.size();
        for (size_t k = 0; k < rows; ++k) {
            wxString label = wxString::FromUTF8(sf.name);
            std::vector<int> loop;
            if (loops.size() >= 2) {
                loop = loops[k];
                const SketchEntity& e0 = sf.entities[size_t(loop.front())];
                const wxString what = e0.type == SketchEntity::Type::Circle  ? wxString::Format(_L("circle R%s"), wxString::FromUTF8(format_dim_number(e0.radius)))
                                    : e0.type == SketchEntity::Type::Ellipse ? _L("ellipse")
                                                                             : wxString::Format(_L("path of %d segments"), int(loop.size()));
                label += wxString::Format(" — %s %d (%s)", _L("loop"), int(k + 1), what);
            }
            const int row = list->Append(label);
            idx.push_back(i);
            row_loop.push_back(loop);
            if (row_face) row_face->push_back(-1);
            for (size_t c = 0; c < refs.size(); ++c)
                if (refs[c] == i && (c < chosen.size() ? chosen[c] : std::vector<int>{}) == loop) { list->Check(row, true); break; }
        }
    }
    face_row(1);
}

void DesignPanel::read_loft_rows(CheckListField* list, const std::vector<int>& idx, const std::vector<std::vector<int>>& row_loop,
                                 std::vector<int>& refs, std::vector<std::vector<int>>& loops,
                                 const std::vector<int>* row_face, std::vector<int>* faces) const
{
    refs.clear();
    loops.clear();
    if (faces) faces->clear();
    for (unsigned i = 0; i < list->GetCount(); ++i)
        if (list->IsChecked(i) && i < idx.size()) {
            refs.push_back(idx[i]);
            loops.push_back(i < row_loop.size() ? row_loop[i] : std::vector<int>{});
            if (faces) faces->push_back(row_face && i < row_face->size() ? (*row_face)[i] : -1);
        }
}

int DesignPanel::loft_faces_body(bool& mixed) const
{
    mixed = false;
    int body = -1;
    for (const LoftFacePick& p : m_loft_face_pick) {
        if (p.face < 0 || !p.on) continue;
        if (body >= 0 && body != p.body) mixed = true;
        if (body < 0) body = p.body;
    }
    return body;
}

void DesignPanel::loft_rebuild_rows()
{
    // what is checked now: a face row's tick belongs to its pick
    for (unsigned i = 0; i < m_loft_list->GetCount() && i < m_loft_row_face.size(); ++i)
        if (m_loft_row_face[i] >= 0)
            for (LoftFacePick& p : m_loft_face_pick) if (p.face == m_loft_row_face[i]) p.on = m_loft_list->IsChecked(i);
    std::vector<int> refs;
    std::vector<std::vector<int>> loops;
    read_loft_rows(m_loft_list, m_loft_sketch_idx, m_loft_row_loop, refs, loops);
    fill_loft_rows(m_loft_list, m_loft_sketch_idx, m_loft_row_loop, refs, loops, &m_loft_row_face, m_loft_face_pick);
}

void DesignPanel::loft_pick_face(int body, int face)
{
    loft_rebuild_rows();   // sync the ticks first
    int slot = -1;
    for (int k = 0; k < 2; ++k)
        if (m_loft_face_pick[k].face == face && m_loft_face_pick[k].body == body) {   // the face is already a profile: toggle it
            m_loft_face_pick[k].on = !m_loft_face_pick[k].on;
            loft_rebuild_rows();
            refresh_preview();
            set_status(StatusKind::Info, m_loft_face_pick[k].on ? _L("Face added as a loft profile") : _L("Face removed from the loft profiles"));
            return;
        }
    // the first face is the start of the loft, the second its end; a third replaces the end
    if (m_loft_face_pick[0].face < 0 || !m_loft_face_pick[0].on) slot = 0;
    else slot = 1;
    m_loft_face_pick[slot] = { body, face, true };
    loft_rebuild_rows();
    refresh_preview();
    set_status(StatusKind::Info, slot == 0 ? _L("Face is the start of the loft — click a sketch or another face for the rest, click the face again to drop it")
                                           : _L("Face is the end of the loft — click the face again to drop it"));
}

void DesignPanel::on_add_loft()
{
    // Collect the checked profile sketches in list (recipe) order.
    std::vector<int> refs, faces;
    std::vector<std::vector<int>> loops;
    loft_rebuild_rows();   // sync the face ticks
    read_loft_rows(m_loft_list, m_loft_sketch_idx, m_loft_row_loop, refs, loops, &m_loft_row_face, &faces);
    if (refs.size() < 2) {
        set_status(_L("Check at least two profiles (sketches or faces) to loft"));
        return;
    }
    bool mixed = false;
    const int face_body = loft_faces_body(mixed);
    if (mixed) { set_status(StatusKind::Warning, _L("Both faces must be on the same body")); return; }
    const BooleanMode mode = static_cast<BooleanMode>(m_loft_mode->GetSelection());
    if (mode != BooleanMode::New && m_doc.body.IsNull()) {
        set_status(StatusKind::Warning, _L("Loft needs a solid body — add or import one first"));
        return;
    }
    m_feature_counter++;
    const int loft_idx = m_doc.add_loft(refs, m_loft_ruled->GetValue(), mode,
                                        feature_name(_L("Loft")));
    if (loft_idx >= 0 && loft_idx < int(m_doc.features.size())) {
        m_doc.features[loft_idx].loft_profile_loops = loops;
        if (face_body >= 0) { m_doc.features[loft_idx].loft_profile_faces = faces; m_doc.features[loft_idx].target_body = face_body; }
        m_doc.features[loft_idx].loft_start_cond = m_loft_start_cond->GetSelection();
        m_doc.features[loft_idx].loft_end_cond   = m_loft_end_cond->GetSelection();
    }

    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();

    refresh_tree();
}

void DesignPanel::on_add_surface_extrude()
{
    if (m_surf_extrude_sketch_ref < 0 || m_surf_extrude_sketch_ref >= int(m_doc.features.size())) {
        set_status(_L("Pick a sketch profile to extrude first"));
        return;
    }
    m_feature_counter++;
    m_doc.add_surface_extrude(m_surf_extrude_sketch_ref, m_surf_extrude_distance->GetValue(),
                              feature_name(_L("Surface Extrude")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_surface_revolve()
{
    if (m_surf_revolve_sketch_ref < 0 || m_surf_revolve_sketch_ref >= int(m_doc.features.size())) {
        set_status(_L("Pick a sketch profile to revolve first"));
        return;
    }
    m_feature_counter++;
    int axis = 0, axis_entity = -1;
    read_revolve_axis(m_surf_revolve_axis, m_surf_revolve_axis_ents, axis, axis_entity);
    const int idx = m_doc.add_surface_revolve(m_surf_revolve_sketch_ref, m_surf_revolve_angle->GetValue(),
                                              axis, feature_name(_L("Surface Revolve")));
    m_doc.features[idx].revolve_axis_entity = axis_entity;
    m_doc.features[idx].flip                = m_surf_revolve_flip->GetValue();
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_surface_loft()
{
    std::vector<int> refs;
    std::vector<std::vector<int>> loops;
    read_loft_rows(m_surf_loft_list, m_surf_loft_sketch_idx, m_surf_loft_row_loop, refs, loops);
    if (refs.size() < 2) {
        set_status(_L("Check at least two profile sketches to loft"));
        return;
    }
    m_feature_counter++;
    const int sl_idx = m_doc.add_surface_loft(refs, m_surf_loft_ruled->GetValue(),
                                              feature_name(_L("Surface Loft")));
    if (sl_idx >= 0 && sl_idx < int(m_doc.features.size())) m_doc.features[sl_idx].loft_profile_loops = loops;
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_surface_fill()
{
    if (m_surf_fill_sketch_ref < 0 || m_surf_fill_sketch_ref >= int(m_doc.features.size())) {
        set_status(_L("Pick a sketch to fill first"));
        return;
    }
    m_feature_counter++;
    m_doc.add_surface_fill(m_surf_fill_sketch_ref,
                           feature_name(_L("Surface Fill")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_surface_offset()
{
    const int sel = sheet_choice_body(m_surf_offset_body);
    if (sel < 0 || sel >= int(m_doc.bodies.size())) {
        set_status(_L("Select a sheet body first"));
        return;
    }
    m_feature_counter++;
    m_doc.add_surface_offset(sel, m_surf_offset_distance->GetValue(),
                             feature_name(_L("Surface Offset")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_thicken_surface()
{
    const int sel = sheet_choice_body(m_surf_thicken_body);
    if (sel < 0 || sel >= int(m_doc.bodies.size())) {
        set_status(_L("Select a sheet body first"));
        return;
    }
    m_feature_counter++;
    m_doc.add_thicken_surface(sel, m_surf_thicken_thickness->GetValue(),
                              m_surf_thicken_flip->GetValue(),
                              feature_name(_L("Thicken Surface")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

// Compose the same matrix apply_transform() builds in the kernel: rotate about the pivot first,
// then translate. Kept here so the preview and the committed feature can never disagree.
static Transform3d xf_compose(const Vec3d& t, const Vec3d& axis, const Vec3d& pivot, double deg)
{
    Transform3d r = Transform3d::Identity();
    if (std::abs(deg) > 1e-12 && axis.norm() > 1e-9)
        r = Transform3d(Eigen::Translation3d(pivot))
          * Transform3d(Eigen::AngleAxisd(deg * M_PI / 180.0, axis.normalized()))
          * Transform3d(Eigen::Translation3d(-pivot));
    return Transform3d(Eigen::Translation3d(t)) * r;
}

// Live preview for the Transform card. The gizmo already writes its drag into the body's display
// transform; the typed fields must use the SAME channel or the numbers and the geometry disagree
// until Confirm — which is what makes typing a distance look like it did nothing. In edit mode the
// committed transform is already baked into the kernel geometry, so undo it first: without that,
// typing 80 over a committed 34 would show the body at 114.
void DesignPanel::xf_live_preview()
{
    if (m_active != Tool::Transform || m_xf_dx == nullptr) return;
    if (m_xf_copy && m_xf_copy->GetValue()) return;   // a copy leaves the original where it is
    sync_body_xform();
    const int sel = m_xf_body ? m_xf_body->GetSelection() : wxNOT_FOUND;
    const int b   = (sel != wxNOT_FOUND) ? sel : int(m_body_xform.size()) - 1;
    if (b < 0 || b >= int(m_body_xform.size())) return;

    if (m_xf_prev_body != b) {
        xf_clear_preview();                 // the card retargeted: hand the old body back first
        m_xf_prev_body = b;
        m_xf_prev_base = (b == m_xf_gizmo_body) ? m_xf_gizmo_base : m_body_xform[b];
    }
    const int   ax   = m_xf_axis->GetSelection();
    const Vec3d axis = (ax == 0) ? Vec3d::UnitX() : (ax == 1) ? Vec3d::UnitY() : Vec3d::UnitZ();
    const Vec3d pivot(m_xf_pivot_x->GetValue(), m_xf_pivot_y->GetValue(), m_xf_pivot_z->GetValue());
    const Transform3d want = xf_compose(Vec3d(m_xf_dx->GetValue(), m_xf_dy->GetValue(),
                                              m_xf_dz->GetValue()),
                                        axis, pivot, m_xf_angle->GetValue());
    Transform3d undo = Transform3d::Identity();
    if (m_edit_index >= 0 && m_edit_index < int(m_doc.features.size())) {
        const CadFeature& f = m_doc.features[m_edit_index];
        if (f.type == CadFeatureType::Transform && !f.xf_copy)
            undo = xf_compose(f.xf_translate, f.xf_axis, f.xf_pivot, f.xf_angle_deg).inverse();
    }
    m_body_xform[b] = want * undo * m_xf_prev_base;
    feed_bodies();
}

// Hand a previewed body back to the pose it had before the card touched it. Every exit from the
// Transform card passes through here, so a preview can never survive into the committed document.
void DesignPanel::xf_clear_preview()
{
    if (m_xf_prev_body < 0) return;
    sync_body_xform();
    if (m_xf_prev_body < int(m_body_xform.size()))
        m_body_xform[m_xf_prev_body] = m_xf_prev_base;
    m_xf_prev_body = -1;
    feed_bodies();
}

void DesignPanel::on_add_transform()
{
    sync_body_xform();
    m_xf_shown = XfShown{m_body_xform, m_xf_gizmo_body, m_xf_gizmo_base, m_xf_prev_body, m_xf_prev_base};
    xf_clear_preview();   // the feature performs this motion parametrically; the preview must go
    // The gizmo baked its drag into the display transform so the body followed the cursor.
    // The feature about to be created performs that same motion parametrically, so hand the
    // body back to its pre-drag pose first or it moves twice.
    if (m_xf_gizmo_body >= 0) {
        sync_body_xform();
        if (m_xf_gizmo_body < int(m_body_xform.size()))
            m_body_xform[m_xf_gizmo_body] = m_xf_gizmo_base;
        if (m_viewport) m_viewport->clear_move_gizmo();
        feed_bodies();   // set_status_ok() re-feeds on success, but the recompute-ERROR path
                         // below does not — without this the body would keep showing the
                         // dragged pose after a Transform that failed to build.
        m_xf_gizmo_body = -1;
    }
    if (m_doc.bodies.empty()) {
        set_status(StatusKind::Warning, _L("Transform needs a body — add or import one first"));
        return;
    }
    const int sel = m_xf_body->GetSelection();
    const int target = (sel != wxNOT_FOUND) ? sel : -1;
    const Vec3d trans(m_xf_dx->GetValue(), m_xf_dy->GetValue(), m_xf_dz->GetValue());
    const int ax = m_xf_axis->GetSelection();
    const Vec3d axis = (ax == 0) ? Vec3d(1, 0, 0) : (ax == 1) ? Vec3d(0, 1, 0) : Vec3d(0, 0, 1);
    const Vec3d pivot(m_xf_pivot_x->GetValue(), m_xf_pivot_y->GetValue(), m_xf_pivot_z->GetValue());
    m_feature_counter++;
    m_doc.add_transform(target, trans, axis, pivot, m_xf_angle->GetValue(), m_xf_copy->GetValue(),
                        feature_name(_L("Transform")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::xf_show_again()
{
    if (!m_xf_shown) return;
    const XfShown shown = std::move(*m_xf_shown);
    m_xf_shown.reset();
    // The document is back as it was before the add, so the bodies are those the poses were taken of.
    sync_body_xform();
    if (m_active != Tool::Transform || shown.poses.size() != m_body_xform.size()) return;
    m_body_xform   = shown.poses;
    m_xf_prev_body = shown.prev_body;
    m_xf_prev_base = shown.prev_base;
    const int b = shown.gizmo_body;
    if (b >= 0 && b < int(m_body_xform.size()) && b < int(m_doc.display_body_meshes.size()) && m_viewport) {
        // The gizmo where it stood: on the body's pose, its drags composing onto it as they did, and the card's numbers
        // still measured from the pose the card armed it at.
        const Transform3d&  pose = m_body_xform[size_t(b)];
        const BoundingBoxf3 bb   = m_doc.display_body_meshes[size_t(b)].bounding_box();
        m_viewport->begin_move_body(b, pose * bb.center(), pose, (pose.linear() * (bb.size() * 0.5)).norm());
        m_xf_gizmo_body = b;
        m_xf_gizmo_base = shown.gizmo_base;
    }
    feed_bodies();
}

void DesignPanel::on_add_mirror()
{
    if (m_doc.bodies.empty()) {
        set_status(StatusKind::Warning, _L("Mirror needs a body — add or import one first"));
        return;
    }
    const int sel = m_mirror_body->GetSelection();
    const int target = (sel != wxNOT_FOUND) ? sel : -1;
    const BooleanMode mode = m_mirror_keep->GetValue() ? BooleanMode::New : BooleanMode::Add;
    m_feature_counter++;
    m_doc.add_mirror(plane_from_choice(m_mirror_plane->GetSelection()), target, mode,
                     feature_name(_L_CONTEXT("Mirror", "Design")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_thicken()
{
    if (m_doc.bodies.empty()) {
        set_status(StatusKind::Warning, _L("Thicken needs a solid body — add or import one first"));
        return;
    }
    if (m_sel_solid_face < 0) {
        set_status(StatusKind::Error, _L("Pick a solid face to thicken first"));
        return;
    }
    const int sel = m_thicken_body->GetSelection();
    const int target = (sel != wxNOT_FOUND) ? sel : -1;
    m_feature_counter++;
    m_doc.add_thicken(target, m_sel_solid_face, m_thicken_thickness->GetValue(),
                      m_thicken_flip->GetValue(), feature_name(_L("Thicken")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_rib()
{
    if (m_doc.bodies.empty()) {
        set_status(StatusKind::Warning, _L("Rib needs a solid body — add or import one first"));
        return;
    }
    const int bsel = m_rib_body->GetSelection();
    const int target = (bsel != wxNOT_FOUND) ? bsel : -1;
    const int ssel = m_rib_sketch->GetSelection();
    const int sketch_ref = (ssel != wxNOT_FOUND)
                               ? int(reinterpret_cast<intptr_t>(m_rib_sketch->GetClientData(ssel))) : -1;
    if (sketch_ref < 0) {
        set_status(_L("Pick a sketch with an open line first"));
        return;
    }
    m_feature_counter++;
    m_doc.add_rib(sketch_ref, m_rib_entity->GetValue(), m_rib_thickness->GetValue(),
                  m_rib_depth->GetValue(), target, feature_name(_L_CONTEXT("Rib", "Design")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

static const CadFeatureType kSheetTypes[7] = { CadFeatureType::SmRule, CadFeatureType::SmBase, CadFeatureType::SmEdgeFlange,
                                              CadFeatureType::SmContourFlange, CadFeatureType::SmHem, CadFeatureType::SmUnfold,
                                              CadFeatureType::SmRefold };

void DesignPanel::sheet_sync_edges()
{
    if (m_sheet_edges_label == nullptr) return;
    const size_t n = dressup_edges().size();
    m_sheet_edges_label->SetLabel(n == 0 ? _L("(click the sheet's end edge)")
                                         : wxString::Format(_L_PLURAL("%zu edge picked", "%zu edges picked", unsigned(n)), n));
}

void DesignPanel::sheet_sync_mode()
{
    const int mode = std::clamp(m_sheet_mode->GetSelection(), 0, 6);
    auto show = [&](CardGroup* g, bool on) { g->Show(on); };
    show(m_sheet_g_rule,   mode == 0);
    show(m_sheet_g_sketch, mode == 1 || mode == 3);
    show(m_sheet_g_edges,  mode == 2 || mode == 4);
    show(m_sheet_g_flange, mode == 2);
    show(m_sheet_g_len,    mode == 3 || mode == 4);
    show(m_sheet_g_flip,   mode == 1 || mode == 2 || mode == 3);
    show(m_sheet_g_unfold, mode == 6);
    m_sheet_len_label->SetLabel(mode == 4 ? _L("Hem length") : _L("Width"));
    m_sheet_mode->Enable(m_edit_index < 0);   // a feature keeps its kind while it is edited
    static const wxString hints[7] = {
        _L("Sets the thickness, bend radius, K-factor and hem gap for every sheet-metal feature after it."),
        _L("Pick a closed sketch: the plate grows along the sketch normal by the rule thickness."),
        _L("Click the end edges of the sheet (Shift+click for several). The plate is trimmed back by the bend setback; the height is measured along the outer face."),
        _L("Pick a sketch of lines: the sheet runs along them, thickness to the right of travel, extruded by the width."),
        _L("Click the end edge of a flange, on the face to fold away from. The length is measured to the outside of the fold."),
        _L("Flattens every bend of the sheet. The piece with the largest flat face stays where it is."),
        _L("Folds the flattened sheet back. Cuts made while it was flat follow it."),
    };
    {   // wxStaticText::Wrap() is unreliable on a label rewritten after the card is shown, so break the lines by hand
        wxString out, line;
        for (const wxString& word : wxSplit(hints[mode], ' ')) {
            if (!line.empty() && line.length() + 1 + word.length() > 40) { out += line + "\n"; line.clear(); }
            line += (line.empty() ? wxString() : wxString(" ")) + word;
        }
        m_sheet_hint->SetLabel(out + line);
    }

    // pickers
    if (mode == 1 || mode == 3) {
        int keep = -1;
        if (m_sheet_sketch->GetSelection() != wxNOT_FOUND)
            keep = int(reinterpret_cast<intptr_t>(m_sheet_sketch->GetClientData(m_sheet_sketch->GetSelection())));
        m_sheet_sketch->Clear();
        int pre = wxNOT_FOUND, last = wxNOT_FOUND;
        for (int i = 0; i < int(m_doc.features.size()); ++i)
            if (m_doc.features[i].type == CadFeatureType::Sketch) {
                last = combo_append_index(m_sheet_sketch, wxString::FromUTF8(m_doc.features[i].name), i);
                if (i == keep) pre = last;
            }
        m_sheet_sketch->SetSelection(pre != wxNOT_FOUND ? pre : last);
    }
    if (mode == 6) {
        const int keep = m_sheet_unfold->GetSelection() != wxNOT_FOUND
                       ? int(reinterpret_cast<intptr_t>(m_sheet_unfold->GetClientData(m_sheet_unfold->GetSelection()))) : -1;
        m_sheet_unfold->Clear();
        int pre = wxNOT_FOUND, last = wxNOT_FOUND;
        for (int i = 0; i < int(m_doc.features.size()); ++i)
            if (m_doc.features[i].type == CadFeatureType::SmUnfold) {
                last = combo_append_index(m_sheet_unfold, wxString::FromUTF8(m_doc.features[i].name), i);
                if (i == keep) pre = last;
            }
        m_sheet_unfold->SetSelection(pre != wxNOT_FOUND ? pre : last);
    }
    sheet_sync_edges();
}

void DesignPanel::open_sheet(int mode)
{
    // The card opens in every mode: a tool that was chosen shows its settings, and what it still needs is said above them.
    m_sheet_mode->SetSelection(mode);
    sheet_sync_mode();
    open_tool(Tool::Sheet);
}

void DesignPanel::load_sheet_feature(const CadFeature& f)
{
    int mode = 1;
    for (int i = 0; i < 7; ++i) if (kSheetTypes[i] == f.type) mode = i;
    m_sheet_mode->SetSelection(mode);
    m_sheet_t->SetValue(f.sm_thickness);
    m_sheet_r->SetValue(f.sm_radius > 0 ? f.sm_radius : 0.0);
    m_sheet_k->SetValue(f.sm_k);
    m_sheet_gap->SetValue(f.sm_gap);
    m_sheet_height->SetValue(f.distance > 0 ? f.distance : 20.0);
    m_sheet_len->SetValue(f.distance > 0 ? f.distance : 20.0);
    m_sheet_angle->SetValue(f.sm_angle);
    m_sheet_flip->SetValue(f.flip);
    if (!f.dressup_edges.empty()) {
        m_sel_solid_edge  = f.dressup_edges.back();
        m_sel_solid_edges = f.dressup_edge_ids();
    }
    sheet_sync_mode();
    auto select = [](auto* c, int idx) {
        for (unsigned i = 0; i < c->GetCount(); ++i)
            if (int(reinterpret_cast<intptr_t>(c->GetClientData(i))) == idx) { c->SetSelection(int(i)); return; }
    };
    select(m_sheet_sketch, f.sketch_ref);
    select(m_sheet_unfold, f.sm_ref);
}

void DesignPanel::on_add_sheet()
{
    const CadFeature c = build_candidate(Tool::Sheet);
    const int mode = std::clamp(m_sheet_mode->GetSelection(), 0, 6);
    if ((mode == 1 || mode == 3) && c.sketch_ref < 0) { set_status(StatusKind::Warning, _L("Pick a sketch first")); return; }
    if ((mode == 2 || mode == 4) && c.dressup_edges.empty()) { set_status(StatusKind::Warning, _L("Click the sheet's end edge first")); return; }
    if (mode == 6 && c.sm_ref < 0) { set_status(StatusKind::Warning, _L("Pick the unfold to fold back")); return; }
    m_feature_counter++;
    int idx = -1;
    switch (mode) {
    case 0: idx = m_doc.add_sm_rule(c.sm_thickness, c.sm_radius, c.sm_k, c.sm_gap, feature_name(_L("Sheet rule"))); break;
    case 1: idx = m_doc.add_sm_base(c.sketch_ref, c.flip, feature_name(_L("Base flange"))); break;
    case 2: idx = m_doc.add_sm_edge_flange(c.dressup_edges, c.distance, c.sm_angle, c.flip, feature_name(_L("Edge flange"))); break;
    case 3: idx = m_doc.add_sm_contour_flange(c.sketch_ref, c.distance, c.flip, feature_name(_L("Contour flange"))); break;
    case 4: idx = m_doc.add_sm_hem(c.dressup_edges.front(), c.distance, feature_name(_L("Hem"))); break;
    case 5: idx = m_doc.add_sm_unfold(feature_name(_L("Unfold"))); break;
    default: idx = m_doc.add_sm_refold(c.sm_ref, feature_name(_L("Refold"))); break;
    }
    if (idx >= 0 && (mode == 2 || mode >= 4)) m_doc.features[size_t(idx)].target_body = c.target_body;
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_project()
{
    const int sel = m_proj_source_body->GetSelection();
    const int row = (sel >= 0 && sel < int(m_proj_src_map.size())) ? m_proj_src_map[sel] : -1;
    if (row == -1) {
        set_status(StatusKind::Warning, _L("Project needs a body or a sketch — add or import one first"));
        return;
    }
    m_feature_counter++;
    if (row <= -2) {
        // Use: the sketch (all its entities) onto the target plane, parent-linked.
        m_doc.add_use_sketch(-row - 2, {}, plane_from_choice(m_proj_plane->GetSelection()),
                             feature_name(_L_CONTEXT("Use", "Design")));
    } else {
        const int face = (m_sel_solid_face >= 0) ? m_sel_solid_face : -1;
        m_doc.add_project_edges(row, {}, face,
                                plane_from_choice(m_proj_plane->GetSelection()),
                                feature_name(_L_CONTEXT("Project", "Design")));
    }
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_delete_face()
{
    if (m_doc.bodies.empty()) {
        set_status(StatusKind::Warning, _L("Delete Face needs a body — add or import one first"));
        return;
    }
    if (m_del_faces.empty()) {
        set_status(StatusKind::Error, _L("Add at least one face to delete first"));
        return;
    }
    const int sel = m_del_face_body->GetSelection();
    const int target = (sel != wxNOT_FOUND) ? sel : -1;
    m_feature_counter++;
    m_doc.add_delete_face(target, m_del_faces, feature_name(_L("Delete Face")));
    if (!recompute_guarded(_L("Rebuilding model…"))) {
        // The card stays open with its faces (confirm_tool()).
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    } else {
        m_del_faces.clear();  // consumed; fresh state for the next use
        set_status_ok();
    }
    refresh_tree();
}

void DesignPanel::on_add_helix()
{
    m_feature_counter++;
    m_doc.add_helix(plane_from_choice(m_helix_plane->GetSelection()),
                    m_helix_radius->GetValue(), m_helix_pitch->GetValue(),
                    m_helix_height->GetValue(), m_helix_left_handed->GetValue(),
                    m_helix_taper->GetValue(), feature_name(_L("Helix")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_mate()
{
    const int sel_a = m_mate_cs_a->GetSelection();
    const int sel_b = m_mate_cs_b->GetSelection();
    if (sel_a == wxNOT_FOUND || sel_b == wxNOT_FOUND) {
        set_status(StatusKind::Warning, _L("Mate needs two coordinate systems — create them first"));
        return;
    }
    const int cs_a = int(reinterpret_cast<intptr_t>(m_mate_cs_a->GetClientData(sel_a)));
    const int cs_b = int(reinterpret_cast<intptr_t>(m_mate_cs_b->GetClientData(sel_b)));
    if (cs_a == cs_b) {
        set_status(StatusKind::Error, _L("Mate: A and B must be different coordinate systems"));
        return;
    }
    m_feature_counter++;
    int idx = m_doc.add_mate(m_mate_kind->GetSelection(), cs_a, cs_b,
                             m_mate_offset->GetValue(), m_mate_angle->GetValue(),
                             m_mate_flip->GetValue(),
                             feature_name(_L("Mate")));
    if (idx < 0) {
        set_status(StatusKind::Error, _L("Mate rejected"));
        return;
    }
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_check_interference()
{
    if (m_doc.bodies.size() < 2) {
        set_status(StatusKind::Info, _L("Interference needs at least two bodies"));
        return;
    }
    const auto pairs = m_doc.check_interference();
    if (pairs.empty()) {
        set_status(StatusKind::Ok, _L("No interference found"));
        return;
    }
    // A report, so it goes to the status line like every other report — no modal to dismiss.
    // Worst overlap first; 1-based names, the wording the parts tree uses.
    auto body_name = [this](int b) {
        if (b >= 0 && b < int(m_doc.bodies.size()) && !m_doc.bodies[b].name.empty())
            return wxString::FromUTF8(m_doc.bodies[b].name);
        return wxString::Format(_L("Body %d"), b + 1);
    };
    auto sorted = pairs;
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.volume > b.volume; });
    wxString list;
    const size_t shown = std::min<size_t>(sorted.size(), 3);
    for (size_t k = 0; k < shown; ++k)
        list += (k ? ", " : "") + wxString::Format(_L("%s ↔ %s %.2f mm³"), body_name(sorted[k].body_a),
                                                   body_name(sorted[k].body_b), sorted[k].volume);
    if (sorted.size() > shown)
        list += wxString::FromUTF8(", …");
    set_status(StatusKind::Warning, wxString::Format(_L_PLURAL("%zu overlapping pair: %s", "%zu overlapping pairs: %s",
                                                               unsigned(sorted.size())), sorted.size(), list));
}

void DesignPanel::on_toggle_quotes()
{
    if (!m_viewport) return;
    const bool on = !m_viewport->quotes_on();
    if (on && m_doc.bodies.empty()) {
        set_status(StatusKind::Info, _L("There is no body to dimension yet"));
        return;
    }
    m_viewport->set_quotes_on(on);
    set_status(StatusKind::Info, on ? _L("Dimensions on — click one with a feature behind it to edit it") : _L("Dimensions off"));
}

// Volume and surface area of the selected body. A report, not a feature: it never checkpoints,
// never recomputes and never opens a card, which is why it sits beside the interference check
// rather than in the on_add_* family. It reports geometry only — there is no density, so no mass.
void DesignPanel::on_mass_properties()
{
    // This bounds check is not defensive padding — it is what makes the verb safe to fire from
    // its Design command or Speed Dial action, which have no offer menu to grey the item out.
    if (m_sel_solid_body < 0 || m_sel_solid_body >= int(m_doc.bodies.size())) {
        set_status(StatusKind::Info, _L("Select a body to measure it"));
        return;
    }
    const auto mp = GeometryEngine::mass_properties(m_doc.bodies[m_sel_solid_body].shape);
    if (!mp.valid) {
        set_status(StatusKind::Error, _L("This body could not be measured"));
        return;
    }
    wxString name = wxString::Format(_L("Body %d"), m_sel_solid_body + 1);
    if (!m_doc.bodies[m_sel_solid_body].name.empty())
        name = wxString::FromUTF8(m_doc.bodies[m_sel_solid_body].name);
    // Same units and precision as the interference report: mm³ and mm², two decimals.
    if (!mp.is_solid)
        // Sheet body: quoting a volume here would be inventing material that is not there.
        set_status(StatusKind::Info, wxString::Format(_L("%s: sheet body, area %.2f mm², no volume — thicken it to get one"),
                                                      name, mp.surface_area));
    else
        set_status(StatusKind::Info, wxString::Format(_L("%s: volume %.2f mm³, area %.2f mm²"),
                                                      name, mp.volume, mp.surface_area));
}

// The rows are only the SHEET bodies, so a row index is NOT a body index — with a solid at 0
// and a sheet at 1 the single row is row 0 but body 1. Every caller must therefore read the
// real body index out of the client data (3-arg Append; the 2-arg form takes a bitmap), never
// GetSelection(). Getting this wrong targets a solid and the kernel rejects it with
// "target is not a sheet", which reads as a kernel bug rather than a picker bug.
template<class C> void DesignPanel::populate_sheet_body_choices(C* c) const
{
    if (!c) return;
    const int keep = c->GetSelection();
    c->Clear();
    for (size_t i = 0; i < m_doc.bodies.size(); ++i) {
        if (!CadDocument::is_sheet_shape(m_doc.bodies[i].shape)) continue;
        const std::string& n = m_doc.bodies[i].name;
        combo_append_index(c, n.empty() ? wxString::Format(_L("Body %zu"), i + 1)
                                        : wxString::FromUTF8(n), int(i));
    }
    if (c->GetCount() > 0)
        c->SetSelection(std::min(std::max(keep, 0), int(c->GetCount()) - 1));
}

// Real body index behind the current row of a sheet-filtered picker, or -1.
template<class C> int DesignPanel::sheet_choice_body(C* c)
{
    if (!c) return -1;
    const int sel = c->GetSelection();
    if (sel == wxNOT_FOUND) return -1;
    return int(reinterpret_cast<intptr_t>(c->GetClientData(sel)));
}

// Select the row whose body index is `body`, so a re-edit restores the stored target rather
// than treating it as a row number.
template<class C> void DesignPanel::select_sheet_choice(C* c, int body)
{
    if (!c) return;
    for (unsigned i = 0; i < c->GetCount(); ++i) {
        if (int(reinterpret_cast<intptr_t>(c->GetClientData(i))) == body) { c->SetSelection(int(i)); return; }
    }
    if (c->GetCount() > 0) c->SetSelection(0);
}

void DesignPanel::on_add_pattern()
{
    if (m_doc.bodies.empty()) {
        set_status(StatusKind::Warning, _L("Pattern needs a solid body — add or import one first"));
        return;
    }
    const bool circular = (m_pattern_type->GetSelection() == 1);
    const int  target   = (m_sel_solid_body >= 0 && m_sel_solid_body < int(m_doc.bodies.size()))
                          ? m_sel_solid_body : -1;
    m_feature_counter++;
    const int pidx = m_doc.add_pattern(circular, int(m_pattern_count->GetValue()),
                                       m_pattern_spacing->GetValue(), m_pattern_dir->GetSelection(),
                                       m_pattern_angle->GetValue(), target,
                                       feature_name(_L_CONTEXT("Pattern", "Design")));
    if (pidx >= 0) fill_feature_pattern(m_doc.features[pidx]);

    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();

    refresh_tree();
}

int DesignPanel::selected_body_default() const
{
    const int n = int(m_doc.bodies.size());
    if (n <= 0) return 0;
    return (m_sel_solid_body >= 0 && m_sel_solid_body < n) ? m_sel_solid_body : 0;
}

void DesignPanel::populate_body_choices(int as_of_feature)
{
    // Re-editing a Boolean: list the bodies as they existed just before it ran, so a tool body
    // it consumed still shows and the saved target/tool selections round-trip. Replay a copy of
    // the recipe truncated to [0, as_of_feature). Fall back to the live bodies if the replay is
    // degenerate (e.g. fewer than the saved refs need).
    const std::vector<CadBody>* src = &m_doc.bodies;
    std::vector<CadBody> as_of;
    if (as_of_feature >= 0 && as_of_feature <= int(m_doc.features.size())) {
        CadDocument tmp = m_doc;
        tmp.features.resize(as_of_feature);
        if (tmp.recompute() && !tmp.bodies.empty()) { as_of = tmp.bodies; src = &as_of; }
    }
    auto fill = [&](auto* c, int def) {
        if (!c) return;
        c->Clear();
        for (size_t i = 0; i < src->size(); ++i) {
            const std::string& n = (*src)[i].name;
            c->Append(n.empty() ? wxString::Format(_L("Body %zu"), i + 1) : wxString::FromUTF8(n));
        }
        if (c->GetCount() > 0)
            c->SetSelection(std::min(def, int(c->GetCount()) - 1));   // selection index == body index
    };
    const int picked = selected_body_default();
    fill(m_bool_target, picked);
    // …and the tool body is a DIFFERENT one: defaulting both to the same body is a no-op the
    // user has to notice and undo. Fall back to the neighbour of whatever was picked.
    fill(m_bool_tool, picked == 0 ? 1 : 0);
    fill(m_cut_target, picked);
}

// Source rows for the Project card: every body, then every sketch that precedes the feature being
// edited (a sketch cannot read one that comes after it). `want` is a body index, or a sketch
// feature index when want_sketch.
void DesignPanel::fill_project_sources(int editing_feature, bool want_sketch, int want)
{
    if (!m_proj_source_body) return;
    m_proj_src_map.clear();
    m_proj_source_body->Clear();
    for (size_t i = 0; i < m_doc.bodies.size(); ++i) {
        const std::string& n = m_doc.bodies[i].name;
        m_proj_source_body->Append(n.empty() ? wxString::Format(_L("Body %zu"), i + 1) : wxString::FromUTF8(n));
        m_proj_src_map.push_back(int(i));
    }
    const int limit = editing_feature >= 0 ? editing_feature : int(m_doc.features.size());
    for (int i = 0; i < limit; ++i) {
        const CadFeature& s = m_doc.features[i];
        if ((s.type != CadFeatureType::Sketch && s.type != CadFeatureType::Project) || !s.enabled) continue;
        m_proj_source_body->Append(_L("Sketch") + ": " + wxString::FromUTF8(s.name));
        m_proj_src_map.push_back(-i - 2);
    }
    int pick = m_proj_src_map.empty() ? wxNOT_FOUND : 0;
    if (want_sketch) {
        for (int r = 0; r < int(m_proj_src_map.size()); ++r)
            if (m_proj_src_map[r] == -want - 2) pick = r;
    } else if (want >= 0 && want < int(m_doc.bodies.size())) {
        pick = want;
    } else if (!m_proj_src_map.empty()) {
        pick = std::min(selected_body_default(), int(m_proj_src_map.size()) - 1);
    }
    if (pick != wxNOT_FOUND) m_proj_source_body->SetSelection(pick);
}

template<class C> void DesignPanel::fill_body_choice(C* c, int as_of_feature, int want)
{
    if (!c) return;
    // Same replay as populate_body_choices, for the single-combo tools. A stored target_body
    // indexes the body list AS IT WAS just before that feature ran; listing the final bodies
    // instead makes the saved index select whatever now sits at that position, which is a
    // different body as soon as a later Cut splits one (indices shift up) or a later Boolean
    // consumes its tool body (indices shift down).
    const std::vector<CadBody>* src = &m_doc.bodies;
    std::vector<CadBody> as_of;
    if (as_of_feature >= 0 && as_of_feature <= int(m_doc.features.size())) {
        CadDocument tmp = m_doc;
        tmp.features.resize(as_of_feature);
        if (tmp.recompute() && !tmp.bodies.empty()) { as_of = tmp.bodies; src = &as_of; }
    }
    c->Clear();
    for (size_t i = 0; i < src->size(); ++i) {
        const std::string& n = (*src)[i].name;
        c->Append(n.empty() ? wxString::Format(_L("Body %zu"), i + 1) : wxString::FromUTF8(n));
    }
    if (want >= 0 && want < int(c->GetCount())) c->SetSelection(want);
    else if (c->GetCount() > 0)                 c->SetSelection(0);
}

void DesignPanel::on_add_boolean()
{
    if (m_doc.bodies.size() < 2) {
        set_status(StatusKind::Warning, _L("Boolean needs two bodies — add or import a second one"));
        return;
    }
    const int sel = m_bool_op->GetSelection();
    const BooleanMode op = (sel == 1) ? BooleanMode::Cut
                         : (sel == 2) ? BooleanMode::Intersect
                                      : BooleanMode::Add;   // 0 = Union
    m_feature_counter++;
    m_doc.add_boolean(op, m_bool_target->GetSelection(), m_bool_tool->GetSelection(),
                      m_bool_keep->GetValue(), m_bool_tol->GetValue(), -1, -1,
                      feature_name(_L("Boolean")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

void DesignPanel::on_add_cut()
{
    if (m_doc.bodies.empty()) {
        set_status(StatusKind::Warning, _L("Cut needs a solid body — add or import one first"));
        return;
    }
    m_feature_counter++;
    m_doc.add_cut(plane_from_choice(m_cut_plane->GetSelection()), m_cut_offset->GetValue(),
                  /*flip*/ false, /*keep_upper*/ true, /*keep_lower*/ true,
                  m_cut_target->GetSelection(), feature_name(_L_CONTEXT("Cut", "Design")));
    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();
    refresh_tree();
}

template<class C> void DesignPanel::populate_plane_choices(C* c) const
{
    if (!c) return;
    const int keep = c->GetSelection();
    c->Clear();
    c->Append(_L_CONTEXT("XY", "Axis")); c->Append(_L_CONTEXT("XZ", "Axis")); c->Append(_L_CONTEXT("YZ", "Axis"));
    for (const auto& dp : m_doc.resolve_datum_planes())
        c->Append(wxString::FromUTF8(dp.first));
    c->SetSelection((keep >= 0 && keep < int(c->GetCount())) ? keep : 0);
}

wxString DesignPanel::ref_plane_name(int row) const
{
    if (row == 1) return "XZ";
    if (row == 2) return "YZ";
    if (row >= 3) {
        const auto datums = m_doc.resolve_datum_planes();
        const int di = row - 3;
        if (di < int(datums.size())) return wxString::FromUTF8(datums[di].first);
    }
    return "XY";
}

SketchPlane DesignPanel::plane_from_choice(int row) const
{
    if (row < 3) {                                // 0=XY,1=XZ,2=YZ through the modeling origin
        SketchPlane p = plane_from_index(row);
        p.origin += m_doc.modeling_origin;
        return p;
    }
    // Datums are already in world coords (resolve_datum_planes applied the origin to their base).
    auto datums = m_doc.resolve_datum_planes();
    const int di = row - 3;
    if (di >= 0 && di < int(datums.size())) return datums[di].second;
    SketchPlane p = SketchPlane::XY(); p.origin += m_doc.modeling_origin; return p;
}

// A sketch goes where the user pointed. A planar face picked in the viewport wins outright; only
// when nothing is picked do we fall back to the reference plane, which itself is normally set by
// clicking one of the ghost planes in 3D (on_datum_base_picked) rather than by opening the combo.
// Before this, a picked face was ignored and the only way onto it was to build a Coincident datum
// plane first and then find it in a dropdown — three steps and a junk feature in the tree for the
// most common gesture in solid modelling. 3a2.
SketchPlane DesignPanel::sketch_plane_from_selection(wxString& what) const
{
    SketchPlane p;
    // An explicitly face-level selection first, then the face merely CLICKED ON while the whole
    // body was selected. The second case is the common one: one click on a face is what a user
    // means by "select this face", and requiring the cycle's second click to make it count is the
    // whole reason this looked unfixed.
    const int fb = (m_sel_solid_face >= 0 && m_sel_solid_body >= 0) ? m_sel_solid_body : m_pick_face_body;
    const int fi = (m_sel_solid_face >= 0 && m_sel_solid_body >= 0) ? m_sel_solid_face : m_pick_face;
    if (fb >= 0 && fi >= 0 && m_doc.plane_of_face(fb, fi, p)) {
        what = (m_doc.bodies.size() > 1)
             ? wxString::Format(_L("Picked face (Body %d)"), fb + 1)
             : _L("Picked face");
        return p;
    }
    what = ref_plane_name(m_ref_plane);
    return plane_from_choice(m_ref_plane);
}

// Is there a sketch target the USER chose, and what is it called? Distinct from
// sketch_plane_from_selection, which always answers because it falls back to m_ref_plane —
// a caller that wants to say "sketching on X" needs to know whether there is anything to fall
// back FROM, so it can ask for a plane instead of claiming one the user never picked.
bool DesignPanel::sketch_plane_target(wxString& what) const
{
    const int fb = (m_sel_solid_face >= 0 && m_sel_solid_body >= 0) ? m_sel_solid_body : m_pick_face_body;
    const int fi = (m_sel_solid_face >= 0 && m_sel_solid_body >= 0) ? m_sel_solid_face : m_pick_face;
    SketchPlane p;
    if (fb >= 0 && fi >= 0 && m_doc.plane_of_face(fb, fi, p)) {
        what = (m_doc.bodies.size() > 1)
             ? wxString::Format(_L("Picked face (Body %d)"), fb + 1)
             : _L("Picked face");
        return true;
    }
    if (m_plane_picked) { what = ref_plane_name(m_ref_plane); return true; }
    return false;
}

// ---------------------------------------------------------------------------------------------
// The object-driven offer (charter §4.1). Right-click the geometry and get a vertical list in the
// ratified row order, with the verbs that do not apply DISABLED IN PLACE carrying their reason.
// The items come from DesignOffer.hpp, generated from scripts/CAD/tool_atlas.json — the same file the
// mockups are drawn from, so a drawing and the product cannot drift apart.
// ---------------------------------------------------------------------------------------------

bool DesignPanel::sketch_map_applies() const
{
    return m_ui_mode == UiMode::Sketch || (m_viewport && m_viewport->is_sketching());
}

// Which kind of thing is selected, as an OfferSel. Classified by the level the pick cycle has
// actually REACHED, so the menu describes what is highlighted — a header that names a face while
// the whole body is lit would be lying, and this menu's whole value is that it tells the truth
// about the selection. (Sketching on the face you merely clicked is unaffected: that path is
// sketch_plane_from_selection, which deliberately uses m_pick_face. 3a2.)
int DesignPanel::offer_selection_kind() const
{
    if (sketch_map_applies()) {
        // Classify WHAT is selected in the sketch, rather than collapsing every sketch state to
        // SkNone. The offer table has always described verbs for a selected line, arc, point or
        // pair — Trim, Extend, Fillet, Chamfer, Offset, Mirror, the arrays, Move/Rotate/Scale,
        // Constrain, Delete — but nothing ever RETURNED those kinds, so all thirteen were
        // unreachable from the menu and the sketch-editing vocabulary did not exist in the one
        // place this app tells users to look. A user comparing against Onshape reported exactly
        // that about constraints (OrcaSlicer PR #15238).
        const int n = m_viewport ? m_viewport->sketch_selection_count() : 0;
        if (n >= 2) return int(OfferSel::Sk2Ent);
        if (n == 1) {
            SketchEntity::Type t = SketchEntity::Type::Line;
            if (m_viewport && m_viewport->sketch_first_selected_type(t)) {
                switch (t) {
                case SketchEntity::Type::Line:  return int(OfferSel::SkLine);
                case SketchEntity::Type::Point: return int(OfferSel::SkPoint);
                // Arc, Circle, Ellipse, EllipseArc, BSpline all take the curve vocabulary.
                default:                        return int(OfferSel::SkArc);
                }
            }
        }
        return int(OfferSel::SkNone);
    }

    const int nb = int(m_doc.bodies.size());
    if (m_sel_solid_vertex && m_sel_solid_body >= 0 && m_sel_solid_body < nb)
        return int(OfferSel::Vertex);
    if (m_sel_solid_edge >= 0 && m_sel_solid_body >= 0 && m_sel_solid_body < nb) {
        const TopoDS_Edge e = GeometryEngine::edge_by_index(m_doc.bodies[m_sel_solid_body].shape,
                                                            m_sel_solid_edge);
        return int(GeometryEngine::circle_of_edge(e).ok ? OfferSel::EdgeCirc : OfferSel::EdgeStr);
    }
    if (m_sel_solid_face >= 0 && m_sel_solid_body >= 0 && m_sel_solid_body < nb) {
        SketchPlane p;
        if (m_doc.plane_of_face(m_sel_solid_body, m_sel_solid_face, p))
            return int(OfferSel::FacePlanar);
        const TopoDS_Face f = GeometryEngine::face_by_index(m_doc.bodies[m_sel_solid_body].shape,
                                                            m_sel_solid_face);
        return int(GeometryEngine::cylinder_of_face(f).ok ? OfferSel::FaceCyl : OfferSel::FaceOther);
    }
    // Validated like the body index above: a loop pick that names no sketch, or no closed region
    // of one, must not title the menu "Sketch profile" and grey Create, which is what a stale one
    // did over an empty document.
    if (const int lf = m_viewport ? m_viewport->loop_pick_feature() : -1;
        lf >= 0 && lf < int(m_doc.features.size()) && m_doc.features[lf].type == CadFeatureType::Sketch
        && m_viewport->loop_pick_region() >= 0)
        return int(OfferSel::SkLoop);
    if (m_sel_solid_body >= 0 && m_sel_solid_body < nb)
        return int(CadDocument::is_sheet_shape(m_doc.bodies[m_sel_solid_body].shape)
                   ? OfferSel::BodySheet : OfferSel::BodySolid);
    if (m_plane_picked)   // a reference or datum plane clicked in 3D: say so, not "Nothing selected"
        return int(OfferSel::DatumPlane);
    return int(OfferSel::None);
}

// Route an item to the code that already implements the verb. Nothing here re-implements a tool:
// the offer is a second door onto the same room, which is what keeps the toolbar, the shortcuts
// and the menu from drifting into three behaviours.
void DesignPanel::run_offer_action(const char* action)
{
    if (!action || !*action)
        return;
    const std::string a(action);
    if (a.rfind("key:", 0) == 0) {
        const std::string k = a.substr(4);
        if (k.size() >= 3 && k[0] == 'S' && k[1] == '+') {          // "S+E" -> Shift+E, model mode
            auto it = m_keys_feature.find(int(k[2]) | SC_SHIFT);
            if (it != m_keys_feature.end() && it->second) it->second();
        } else if (!k.empty()) {                                     // "L" -> sketch-mode letter
            auto it = m_keys_sketch.find(int(k[0]));
            if (it != m_keys_sketch.end() && it->second) it->second();
        }
        return;
    }
    if (a.rfind("con:", 0) == 0) {   // a relation applied to what is selected, in one step
        static const std::pair<const char*, SketchConstraintType> kCon[] = {
            {"Horizontal", SketchConstraintType::Horizontal}, {"Vertical", SketchConstraintType::Vertical},
            {"Parallel", SketchConstraintType::Parallel}, {"Perpendicular", SketchConstraintType::Perpendicular},
            {"Coincident", SketchConstraintType::Coincident}, {"EqualLength", SketchConstraintType::EqualLength},
            {"EqualRadius", SketchConstraintType::EqualRadius}, {"Collinear", SketchConstraintType::Collinear},
            {"Concentric", SketchConstraintType::Concentric}, {"Tangent", SketchConstraintType::Tangent},
            {"Midpoint", SketchConstraintType::Midpoint}, {"Symmetric", SketchConstraintType::Symmetric},
            {"SymmetricAboutY", SketchConstraintType::SymmetricAboutY}, {"SymmetricAboutX", SketchConstraintType::SymmetricAboutX},
            {"Angle", SketchConstraintType::Angle}, {"Radius", SketchConstraintType::Radius}, {"Diameter", SketchConstraintType::Diameter},
            {"Fix", SketchConstraintType::Fix}, {"DistanceX", SketchConstraintType::DistanceX}, {"DistanceY", SketchConstraintType::DistanceY}};
        for (const auto& c : kCon)
            if (a.compare(4, std::string::npos, c.first) == 0) { apply_constraint(c.second); return; }
        return;
    }
    auto it = m_verb_actions.find(a);
    if (it != m_verb_actions.end() && it->second)
        it->second();
}

const std::vector<Quotes::Quote>& DesignPanel::quotes_for_view()
{
    if (m_quote_gen != m_doc.topo_generation || m_quote_body != m_sel_solid_body || m_quote_nbodies != m_doc.bodies.size()) {
        m_quote_cache.clear();
        for (size_t b = 0; b < m_doc.bodies.size(); ++b) {
            if (m_sel_solid_body >= 0 && int(b) != m_sel_solid_body) continue;
            try {
                std::vector<Quotes::Quote> q = Quotes::compute(m_doc.bodies[b].shape, int(b));
                Quotes::link_features(q, m_doc);
                for (Quotes::Quote& one : q) m_quote_cache.push_back(std::move(one));
            } catch (...) {   // OCCT's exceptions are not std::exception; a shape it cannot read just has no dimensions
            }
        }
        m_quote_gen     = m_doc.topo_generation;
        m_quote_body    = m_sel_solid_body;
        m_quote_nbodies = m_doc.bodies.size();
    }
    return m_quote_cache;
}

bool DesignPanel::mcp_show_dimensions(bool show, std::string& why, int* count)
{
    why.clear();
    if (!m_viewport) { why = "the Design tab has no view"; return false; }
    if (show && m_doc.bodies.empty()) { why = "there is no body to dimension yet"; return false; }
    m_viewport->set_quotes_on(show);
    if (count != nullptr) *count = show ? int(quotes_for_view().size()) : 0;
    return true;
}

// Look a verb up by its id and dispatch it, as a Design command with no arguments does (a Speed
// Dial action, or an agent's call). Unknown ids and entries whose handler is null (no GUI route)
// return false without touching anything.
bool DesignPanel::mcp_run_verb(const char* verb_id)
{
    if (!verb_id) return false;
    for (int i = 0; i < kDesignToolCount; ++i) {
        const DesignTool& v = kDesignTools[i];
        if (std::string(v.id) == verb_id) {
            if (v.action == nullptr) return false;
            run_offer_action(v.action);
            return true;
        }
    }
    return false;
}

wxPoint DesignPanel::offer_anchor() const
{
    const wxPoint mouse = wxGetMousePosition();
    if (!m_viewport)
        return mouse;
    const wxRect r = m_viewport->GetScreenRect();
    if (r.Contains(mouse))
        return mouse;
    return wxPoint(r.x + r.width / 2, r.y + r.height / 2);
}

// Append a verb item carrying the same glyph its toolbar button shows. The icon name comes from
// the atlas, so a verb and its icon are declared in one place; a null or unknown name leaves
// the item text-only rather than drawing a blank square.
//
// THE BITMAP MUST BE SET BEFORE Append(). wxGTK builds the GtkMenuItem inside Append and reads
// GetBitmap() right there (gtk/menu.cpp) — it makes a gtk_image_menu_item only if a bitmap is
// already present, and a plain one otherwise. Setting it on the item Append() returns is too
// late and silently does nothing, which is exactly how the first attempt failed. This is why
// Orca's own append_menu_item() constructs, sets, then appends.
// One place that writes the status line, so every hint wraps instead of clipping at the panel
// edge. wxStaticText::Wrap() is destructive, which is fine here: the label is replaced whole
// each time, never appended to.
// Kernel and OCCT messages are written for developers ("fuse failed", "BRep_API: command not
// done", an empty string). The status line is for the person modelling, so the recurring ones
// are said in the drawing office's words; anything unrecognised is still shown rather than
// hidden, because a vague sentence that hides the only clue is worse than a terse one.
wxString DesignPanel::kernel_error_text(const std::string& err)
{
    struct Map { const char* needle; const char* sentence; };
    static const Map kMap[] = {
        { "fuse failed",                  L("the new shape could not be joined to the body") },
        { "cut failed",                   L("the new shape could not be cut from the body") },
        { "intersect failed",             L("the shapes could not be intersected") },
        { "no solid-producing features",  L("nothing in the history makes a solid yet") },
        { "sketch profile wire failed",   L("the sketch profile is not a clean closed loop") },
        { "does not intersect",           L("the tool does not touch the body") },
        { "unknown identifier",           L("an expression uses a variable that does not exist") },
        { "division by zero",             L("an expression divides by zero") },
        { "variable cycle",               L("two variables are defined in terms of each other") },
    };
    if (err.empty())
        return _L("a geometry operation failed");
    for (const Map& m : kMap)
        if (err.find(m.needle) != std::string::npos)
            return _(m.sentence);
    if (err.find("OCCT") != std::string::npos || err.find("BRep") != std::string::npos
        || err.find("Standard_") != std::string::npos || err.find("StdFail") != std::string::npos)
        return _L("a geometry operation failed");
    return wxString::FromUTF8(err);
}

wxString DesignPanel::mcp_status() const { return m_status != nullptr ? m_status->GetLabel() : wxString(); }

void DesignPanel::set_status(StatusKind kind, const wxString& body)
{
    if (m_status == nullptr) return;
    wxColour colour;
    const wchar_t* glyph = nullptr;
    switch (kind) {
    case StatusKind::Info:    colour = wxNullColour;              break;
    case StatusKind::Ok:      colour = wxColour(120, 210, 120);   glyph = L"\u2713 "; break;   // ✓
    case StatusKind::Warning: colour = wxColour(220, 160, 60);    glyph = L"\u26A0 "; break;   // ⚠
    case StatusKind::Error:   colour = wxColour(235, 110, 110);   glyph = L"\u2717 "; break;   // ✗
    }
    m_status->SetForegroundColour(colour);
    // Callers that already lead with a glyph (the DOF line) keep theirs.
    wxString text = body;
    if (glyph != nullptr && !text.IsEmpty() && !text.StartsWith(L"\u2713") && !text.StartsWith(L"\u2717")
        && !text.StartsWith(L"\u26A0"))
        text = wxString(glyph) + text;
    m_status->SetLabel(text);   // the ONE place that may call SetLabel directly, so mcp_status() reads it
    // m_status is HIDDEN and kept only as the owner of the text and its colour — every caller
    // sets the colour on it just before calling here, so this stays the one place that knows
    // both. What the user reads is drawn along the BASE OF THE VIEWPORT: in the panel the line
    // was clipped at ~73 characters with no warning and no wrap (Wrap() never took effect —
    // 8cc), which silently length-limited every hint in the tab. The viewport's bottom
    // margin has the whole window width, so a sentence can be a sentence.
    if (m_viewport != nullptr) {
        // Only a colour a caller actually chose (the error red, the plane-pick green) is carried
        // over; a neutral line (wxNullColour above) takes the viewport overlay's own text colour,
        // which follows the theme.
        m_viewport->set_status_text(text, m_status->UseForegroundColour() ? m_status->GetForegroundColour()
                                                                          : wxNullColour);
    }
}


// The sentence for the step the armed sketch tool is on (1c0c). One table, so a tool's
// gesture is described in one place and the description cannot drift from the code that reads the
// clicks: the step counts here are the ones DesignSketchTool::render previews and on_mouse
// consumes. `step` = anchors already placed (edit-ops: 0 none, 1 first pick down, 2 ready to
// apply); `picks` = the size of the set the gesture accumulates.
//
// It is deliberately explicit about the gesture that ENDS each tool, because none of them is
// discoverable: Enter (or ✓) applies an edit-op or a transform, Esc drops it, and a second Esc
// downgrades the armed tool to Select before it ever exits the sketch. Right-click only abandons
// the gesture in progress; with nothing in progress it opens the offer.
static wxString sketch_step_prompt(DesignSketchTool::Mode m, int step, int picks)
{
    using Mode = DesignSketchTool::Mode;
    auto pick_more = [](const wxString& lead, int n) {
        return n <= 0 ? lead
                      // TRN Appended to a sketch tool prompt; %d is the number of picked entities.
                      : lead + wxString::Format(_L_PLURAL("  ·  %d picked", "  ·  %d picked", n), n);
    };
    switch (m) {
    case Mode::Select:
        return picks > 0
            ? wxString::Format(_L_PLURAL("%d selected  ·  Del removes it  ·  Shift-click adds  ·  "
                                         "double-click takes the whole loop",
                                         "%d selected  ·  Del removes them  ·  Shift-click adds  ·  "
                                         "double-click takes the whole loop", picks), picks)
            : _L("Select — click an entity to pick it  ·  drag an endpoint or center to move it  ·  "
                 "Shift-click adds  ·  Del removes");
    case Mode::Constrain:
        return picks > 0
            ? wxString::Format(_L_PLURAL("%d picked  ·  now choose a constraint (each button says what it needs)",
                                         "%d picked  ·  now choose a constraint (each button says what it needs)", picks), picks)
            : _L("Constrain — click one or two entities, then choose a constraint");
    case Mode::Dimension:
        return step == 0 ? _L("Dimension — click a point, a line, a circle or an arc")
                         : _L("Dimension — click the second point or a line; on a line, click a second line for the angle");
    case Mode::Line:
        return step == 0 ? _L("Line — click the start point")
                         : _L("Line — click the end point; its length and angle can then be typed");
    case Mode::Polyline:
        return step == 0 ? _L("Polyline — click the first point")
                         : pick_more(_L("Polyline — click the next point  ·  click the start point "
                                        "to close it  ·  right-click, double-click or Enter ends the chain"), step);
    case Mode::CornerRect:
        return step == 0 ? _L("Rectangle — click one corner")
                         : _L("Rectangle — click the opposite corner");
    case Mode::CenterRect:
        return step == 0 ? _L("Center rectangle — click the center")
                         : _L("Center rectangle — click a corner");
    case Mode::ObliqueRect:
        return step == 0 ? _L("Oblique rectangle — click the start of the base edge")
             : step == 1 ? _L("Oblique rectangle — click the end of the base edge (this sets the angle)")
                         : _L("Oblique rectangle — click to set the width");
    case Mode::RoundedRect:
        return step == 0 ? _L("Rounded rectangle — click one corner")
             : step == 1 ? _L("Rounded rectangle — click the opposite corner")
                         : _L("Rounded rectangle — click to set the corner radius");
    case Mode::CenterCircle:
        return step == 0 ? _L("Circle — click the center")
                         : _L("Circle — click to set the radius; it can then be typed");
    case Mode::TwoPointCircle:
        return step == 0 ? _L("Circle (2 points) — click one end of the diameter")
                         : _L("Circle (2 points) — click the other end of the diameter");
    case Mode::ThreePointCircle:
        return step == 0 ? _L("Circle (3 points) — click the first point on the circle")
             : step == 1 ? _L("Circle (3 points) — click the second point")
                         : _L("Circle (3 points) — click the third point");
    case Mode::ThreePointArc:
        return step == 0 ? _L("Arc — click the start point")
             : step == 1 ? _L("Arc — click the end point")
                         : _L("Arc — click a point the arc passes through");
    case Mode::TangentArc:
        return step == 0 ? _L("Tangent arc — click the endpoint it leaves from")
                         : _L("Tangent arc — click its far end");
    case Mode::CenterArc:
        return step == 0 ? _L("Center arc — click the center")
             : step == 1 ? _L("Center arc — click the start point (this sets the radius)")
                         : _L("Center arc — click the end point");
    case Mode::Slot:
        return step == 0 ? _L("Slot — click one end of the centerline")
             : step == 1 ? _L("Slot — click the other end of the centerline")
                         : _L("Slot — click to set the width");
    case Mode::ArcSlot:
        return step == 0 ? _L("Arc slot — click the center the slot curves about")
             : step == 1 ? _L("Arc slot — click the start of the centerline (this sets the radius)")
             : step == 2 ? _L("Arc slot — click the end of the centerline")
                         : _L("Arc slot — click to set the width");
    case Mode::Polygon:
        return step == 0 ? _L("Polygon — click the center")
                         : _L("Polygon — click a vertex (this sets size and orientation)");
    case Mode::Ellipse:
        return step == 0 ? _L("Ellipse — click the center")
             : step == 1 ? _L("Ellipse — click the end of the major axis")
                         : _L("Ellipse — click a point on the minor axis");
    case Mode::EllipseArc:
        return step == 0 ? _L("Elliptical arc — click the center")
             : step == 1 ? _L("Elliptical arc — click the end of the major axis")
             : step == 2 ? _L("Elliptical arc — click a point on the minor axis")
             : step == 3 ? _L("Elliptical arc — click where the arc starts")
                         : _L("Elliptical arc — click where the arc ends");
    case Mode::BSpline:
        return step == 0 ? _L("Spline — click the first control point")
                         : pick_more(_L("Spline — click the next control point  ·  right-click, "
                                        "double-click or Enter finishes the curve"), step);
    case Mode::Point:
        return _L("Point — click to place one; the tool stays armed for more");
    case Mode::Trim:
        return _L("Trim — click a segment where it crosses another entity  ·  Esc to exit");
    case Mode::Extend:
        return _L("Extend — click a line or arc to grow it out to the nearest entity  ·  "
                  "Esc to exit");
    case Mode::Split:
        return _L("Split — click a line or an arc to cut it in two at that point  ·  Esc to exit");
    case Mode::Fillet:
        return step == 0 ? _L("Fillet — click the first of two lines that meet")
             : step == 1 ? _L("Fillet — click the second line")
                         : _L("Fillet — drag the arrow, or click the number to type the radius  ·  "
                              "Enter applies  ·  Esc cancels");
    case Mode::Chamfer:
        return step == 0 ? _L("Chamfer — click the first of two lines that meet")
             : step == 1 ? _L("Chamfer — click the second line")
                         : _L("Chamfer — drag the arrow, or click the number to type the setback  ·  "
                              "Enter applies  ·  Esc cancels");
    case Mode::Offset:
        return step == 0 ? _L("Offset — click a curve; its whole outline is offset")
                         : _L("Offset — drag the arrow to either side, or click the number to type "
                              "the distance  ·  Enter applies  ·  Esc cancels");
    case Mode::Mirror:
        // The two-phase pick is the one gesture users reported as unguided: nothing said the
        // AXIS comes first, and nothing said how it is applied.
        return step == 0
            ? _L("Mirror — first click the LINE to mirror about (a construction line works)")
            : picks == 0
                ? _L("Mirror — axis set  ·  now click the entities to mirror  ·  Esc cancels")
                : wxString::Format(_L_PLURAL("Mirror — axis set  ·  %d to mirror  ·  click another to add or "
                                             "remove it  ·  Enter applies",
                                             "Mirror — axis set  ·  %d to mirror  ·  click another to add or "
                                             "remove it  ·  Enter applies", picks), picks);
    case Mode::Move:
        return step == 0 ? _L("Move — click the entities to move")
                         : pick_more(_L("Move — drag the handle, or click the number to type the "
                                        "distance  ·  Enter applies"), picks);
    case Mode::Rotate:
        return step == 0 ? _L("Rotate — click the entities to rotate")
                         : pick_more(_L("Rotate — drag the handle, or click the number to type the "
                                        "angle  ·  Enter applies"), picks);
    case Mode::Scale:
        return step == 0 ? _L("Scale — click the entities to scale")
                         : pick_more(_L("Scale — drag the handle, or click the number to type the "
                                        "factor  ·  Enter applies"), picks);
    case Mode::Array:
        return step == 0 ? _L("Array — click the entities to repeat")
                         : pick_more(_L("Array — drag the handle to set the step, click the count to "
                                        "type it  ·  Enter applies"), picks);
    case Mode::PolarArray:
        return step == 0 ? _L("Polar array — click the entities to repeat")
                         : pick_more(_L("Polar array — drag the handle to set the sweep, click the "
                                        "count to type it  ·  Enter applies"), picks);
    case Mode::TransformArt:
        return _L("Drag a corner to scale, the center to move  ·  Enter or ✓ when done, Esc to discard");
    }
    return wxString();
}

void DesignPanel::on_sketch_step(int mode, int step, int picks)
{
    wxString text = sketch_step_prompt(DesignSketchTool::Mode(mode), step, picks);
    // Esc is layered (DesignSketchTool::request_exit): it drops the anchors down, then downgrades
    // the armed tool to Select, and only then leaves the sketch. Nothing in the UI said so, so
    // the route back to selecting existing geometry was invisible. Said once, on the step where
    // the gesture has not started yet, so it does not crowd the instruction that matters.
    if (step == 0 && picks == 0 && DesignSketchTool::Mode(mode) != DesignSketchTool::Mode::Select
        && !text.IsEmpty())
        text += _L("  ·  Esc goes back to Select");
    // Badges are clickable and nothing said so — a glyph reads as decoration until something
    // tells you it is a target. Only in Select mode (the only mode where the click is wired) and
    // only once a constraint exists, so it never advertises a badge that is not on screen.
    if (DesignSketchTool::Mode(mode) == DesignSketchTool::Mode::Select && m_viewport != nullptr &&
        m_viewport->sketch_constraint_count() > 0 && !text.IsEmpty())
        text += _L("  ·  click a constraint badge to select it");
    m_sketch_step = text;
    if (text.IsEmpty() || m_status == nullptr) return;
    set_status(StatusKind::Info, text);
}

wxMenuItem* DesignPanel::append_offer_item(wxMenu* menu, int id, const wxString& text,
                                           const DesignTool& v)
{
    auto* item = new wxMenuItem(menu, id, text);
    if (v.icon != nullptr && *v.icon != '\0') {
        const wxBitmap bmp = create_scaled_bitmap(v.icon, this, 16);
        if (bmp.IsOk())
            item->SetBitmap(bmp);
    }
    menu->Append(item);
    return item;
}

// Diagnostic only: when ORCA_CAD_KEYTRACE is set, what the offer is about to show, a line per item,
// on stderr. It is printed from the loop that builds the items, so it lists the items the menu shows.
// The variable is read once, so the trace costs nothing when off.
static void offer_trace(const char* fmt, ...)
{
    static const bool on = std::getenv("ORCA_CAD_KEYTRACE") != nullptr;
    if (!on) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[OFFER] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    fflush(stderr);
}

// The offer menu's title line for selection `kind` (an OfferSel), or empty for none.
wxString DesignPanel::offer_header(int kind) const
{
    const int nb = int(m_doc.bodies.size());
    auto body = [&]() {
        if (m_sel_solid_body < 0 || m_sel_solid_body >= nb) return wxString();
        const std::string& n = m_doc.bodies[m_sel_solid_body].name;
        return n.empty() ? wxString::Format(_L("Body %d"), m_sel_solid_body + 1) : wxString::FromUTF8(n);
    };
    switch (OfferSel(kind)) {
    case OfferSel::None:       return _L("Nothing selected");
    case OfferSel::DatumPlane: return wxString::Format(_L("Plane %s"), ref_plane_name(m_ref_plane));
    case OfferSel::BodySolid:  return wxString::Format(_L("%s — solid body"), body());
    case OfferSel::BodySheet:  return wxString::Format(_L("%s — surface body"), body());
    case OfferSel::FacePlanar: return wxString::Format(_L("Flat face %d of %s"), m_sel_solid_face, body());
    case OfferSel::FaceCyl:    return wxString::Format(_L("Cylindrical face %d of %s"), m_sel_solid_face, body());
    case OfferSel::FaceOther:  return wxString::Format(_L("Face %d of %s"), m_sel_solid_face, body());
    case OfferSel::EdgeStr:
    case OfferSel::EdgeCirc:
        if (dressup_edges().size() > 1)
            return wxString::Format(_L_PLURAL("%zu edge of %s", "%zu edges of %s", dressup_edges().size()), dressup_edges().size(), body());
        return OfferSel(kind) == OfferSel::EdgeStr
            ? wxString::Format(_L("Straight edge %d of %s"), m_sel_solid_edge, body())
            : wxString::Format(_L("Circular edge %d of %s"), m_sel_solid_edge, body());
    case OfferSel::Vertex:     return wxString::Format(_L("Vertex of %s"), body());
    case OfferSel::SkLoop:     return _L("Sketch profile");
    case OfferSel::SkNone:     return _L("Sketch — nothing selected");
    case OfferSel::SkLine:     return _L("Sketch line");
    case OfferSel::SkArc:      return _L("Sketch curve");
    case OfferSel::SkPoint:    return _L("Sketch point");
    case OfferSel::Sk2Ent: {
        const int n = m_viewport ? m_viewport->sketch_selection_count() : 0;
        return wxString::Format(_L_PLURAL("%d sketch entity", "%d sketch entities", n), n);
    }
    default:                   return wxString();
    }
}

bool DesignPanel::open_imgui_offer(const wxPoint& screen_pos)
{
    if (!m_viewport) return false;
    int connectors = 0;
    for (const auto& f : m_doc.features) if (f.type == CadFeatureType::CoordSys && f.enabled) ++connectors;
    if (connectors >= 2) return false;   // the Mate palette (hover ghosts) is a wx-menu feature

    const int      kind = offer_selection_kind();
    const uint32_t bit  = offer_bit(OfferSel(kind));
    const bool     sketching = sketch_map_applies();
    const int      bodies = int(m_doc.bodies.size());
    int sketches = 0;
    for (const auto& f : m_doc.features) if (f.type == CadFeatureType::Sketch) ++sketches;
    bool sheet = false;
    for (const auto& b : m_doc.bodies) if (CadDocument::is_sheet_shape(b.shape)) { sheet = true; break; }
    auto applies = [&](const DesignTool& v) {
        return (v.accepts & bit) && v.need_bodies <= bodies && v.need_sketches <= sketches && (!v.need_sheet || sheet);
    };
    auto tr = [](const char* s) { return std::string(wxGetTranslation(wxString::FromUTF8(s), SLIC3R_APP_KEY).ToUTF8()); };
    auto name_of = [](const DesignTool& v) { return std::string(I18N::translate(v.name, "Design").ToUTF8()); };
    auto item = [&](const DesignTool& v, bool enabled, const std::string& why) {
        OfferNode n;
        n.label = name_of(v); n.shortcut = v.key ? v.key : ""; n.enabled = enabled; n.why = why; n.verb = &v;
        return n;
    };

    std::vector<int> rows;
    for (const bool flat : {true, false})
        for (int row = 0; row < kOfferRowCount; ++row)
            if (kOfferRowFlat[row] == flat) rows.push_back(row);

    std::vector<OfferNode> top;
    bool flat_items = false;
    for (const int row : rows) {
        std::vector<const DesignTool*> live, family;
        for (int i = 0; i < kDesignToolCount; ++i) {
            const DesignTool& v = kDesignTools[i];
            if (v.row != row || v.sketch_mode != sketching) continue;
            family.push_back(&v);
            if (applies(v)) live.push_back(&v);
        }
        if (family.empty()) continue;
        if (kOfferRowFlat[row]) {
            for (const DesignTool* v : family) {
                if (!(v->accepts & bit)) continue;
                top.push_back(item(*v, applies(*v) && v->action != nullptr, applies(*v) ? std::string() : (v->refusal ? tr(v->refusal) : std::string())));
                flat_items = true;
            }
            continue;
        }
        const std::string fam = tr(kOfferRowNames[row]);
        OfferNode node;
        node.label = fam;
        node.separator_before = flat_items;
        flat_items = false;
        if (live.empty()) {
            // Disabled in place: the row stays, its reason on hover (a prefix would repeat on every row).
            node.enabled = false;
            for (const DesignTool* v : family) if ((v->accepts & bit) && v->refusal) { node.why = tr(v->refusal); break; }
        } else if (live.size() == 1 && std::none_of(family.begin(), family.end(), [&](const DesignTool* v) { return (v->accepts & bit) && !applies(*v); })) {
            OfferNode single = item(*live[0], live[0]->action != nullptr, std::string());
            single.separator_before = node.separator_before;
            top.push_back(std::move(single));
            continue;
        } else {
            std::vector<std::pair<std::string, size_t>> groups;   // family name -> index into node.children
            for (const DesignTool* v : family) {
                const bool ok = applies(*v);
                if (!ok && !(v->accepts & bit)) continue;
                std::vector<OfferNode>* target = &node.children;
                if (v->family && *v->family) {
                    auto it = std::find_if(groups.begin(), groups.end(), [&](const auto& g) { return g.first == v->family; });
                    if (it == groups.end()) {
                        OfferNode g; g.label = tr(v->family);
                        node.children.push_back(std::move(g));
                        groups.emplace_back(v->family, node.children.size() - 1);
                        it = groups.end() - 1;
                    }
                    target = &node.children[it->second].children;
                }
                target->push_back(item(*v, ok && v->action != nullptr, ok ? std::string() : (v->refusal ? tr(v->refusal) : std::string())));
            }
        }
        top.push_back(std::move(node));
    }

    m_viewport->offer_popup().run = [this](const DesignTool& v) {
        const std::string action = v.action ? v.action : "";
        CallAfter([this, action] { run_offer_action(action.c_str()); });
    };
    m_viewport->open_offer_popup(std::string(offer_header(kind).ToUTF8()), std::move(top), screen_pos);
    return true;
}

void DesignPanel::show_offer_menu(const wxPoint& screen_pos)
{
    if (m_imgui_menu && open_imgui_offer(screen_pos)) return;
    const int      kind = offer_selection_kind();
    const uint32_t bit  = offer_bit(OfferSel(kind));
    // Which verb MAP applies is a question about the MODE, not about whether a session is
    // running — the same distinction the keyboard map makes. Gated on is_sketching(), the offer
    // would open on entering a sketch showing the FEATURE items, every one of them refusing the
    // sketch selection: a menu of dead entries.
    const bool     sketching = sketch_map_applies();
    // The trace is printed from the same loop that builds the menu, so it cannot drift from what
    // the user is shown. It is gated on ORCA_CAD_KEYTRACE, so one env var traces the keys and the
    // offer alike.
    offer_trace("open kind=%d sketching=%d bodies=%d", kind, sketching ? 1 : 0,
                int(m_doc.bodies.size()));

    const int bodies = int(m_doc.bodies.size());
    int sketches = 0;
    for (const auto& f : m_doc.features)
        if (f.type == CadFeatureType::Sketch) ++sketches;
    bool sheet = false;
    for (const auto& b : m_doc.bodies)
        if (CadDocument::is_sheet_shape(b.shape)) { sheet = true; break; }

    auto applies = [&](const DesignTool& v) {
        return (v.accepts & bit) && v.need_bodies <= bodies && v.need_sketches <= sketches
               && (!v.need_sheet || sheet);
    };
    // Row names, verb names, refusals, families and hints are L()-marked in the generated table.
    // Scope the lookup to the APPLICATION catalog. A bare wxGetTranslation() searches every
    // loaded catalog, wxWidgets' own wxstd included — so on a non-English system the two row
    // names that happen to be wx standard strings came back translated while the other six,
    // which wx does not know, stayed English. On an Italian desktop the offer read
    // "Create / Add material / Rimuovi / Fillet / chamfer / draft / Repeat / Transform /
    // Reference / Modify": one menu, two languages, and not because anything was mistranslated.
    // The same trap is waiting for any locale — Supprimer, Löschen, Eliminar. Naming the domain
    // means these strings are translated by OUR catalogue or not at all, which is consistent
    // either way.
    auto tr = [](const char* s) {
        return wxGetTranslation(wxString::FromUTF8(s), SLIC3R_APP_KEY);
    };
    // Row and family names share words with other menus ("Modify", "Line"), hence the context.
    auto tr_design = [](const char* s) {
        return wxGetTranslation(wxString::FromUTF8(s), SLIC3R_APP_KEY, "Design");
    };
    auto label = [&](const DesignTool& v) {
        wxString s = I18N::translate(v.name, "Design");
        if (v.key && *v.key) s += "\t" + wxString::FromUTF8(v.key);
        return s;
    };

    wxMenu menu;
    std::vector<const DesignTool*> bound;      // menu id offset -> verb
    const int base = wxID_HIGHEST + 4200;

    // Header: WHAT the items below act on, named the way the tree and the cards name it. The items
    // only make sense against the selection, and the selection is not always visible under the
    // cursor that opened the menu. Greyed, so it reads as a title and cannot be run.
    {
        const wxString head = offer_header(kind);
        if (!head.empty()) {
            menu.Append(wxID_ANY, head)->Enable(false);
            menu.AppendSeparator();
        }
    }

    // Flat rows first, then the families, each group in ratified order. A flat row's verbs sit at
    // the top level, each an item of its own: they are what a selection is opened for most.
    std::vector<int> rows;
    for (const bool flat : {true, false})
        for (int row = 0; row < kOfferRowCount; ++row)
            if (kOfferRowFlat[row] == flat) rows.push_back(row);
    bool flat_items = false;

    for (const int row : rows) {
        std::vector<const DesignTool*> live, family;
        for (int i = 0; i < kDesignToolCount; ++i) {
            const DesignTool& v = kDesignTools[i];
            if (v.row != row || v.sketch_mode != sketching) continue;
            family.push_back(&v);
            if (applies(v)) live.push_back(&v);
        }
        if (family.empty())
            continue;                                   // no verb of this family in this mode

        if (kOfferRowFlat[row]) {
            // Only the verbs about this selection; one blocked by the document stays, greyed,
            // with its reason, as it would inside a family.
            for (const DesignTool* v : family) {
                if (!(v->accepts & bit)) continue;
                const int id = base + int(bound.size());
                if (applies(*v)) {
                    offer_trace("row=%d %s -> %s%s", row, kOfferRowNames[row], v->id,
                                v->action ? "" : " (no GUI route)");
                    append_offer_item(&menu, id, label(*v), *v)->Enable(v->action != nullptr);
                    bound.push_back(v);
                } else {
                    offer_trace("row=%d %s DISABLED (%s)", row, kOfferRowNames[row],
                                v->refusal ? v->refusal : "blocked");
                    wxString s = I18N::translate(v->name, "Design");
                    if (v->refusal) s += wxString::FromUTF8("   —   ") + tr(v->refusal);
                    append_offer_item(&menu, id, s, *v)->Enable(false);
                    bound.push_back(nullptr);
                }
                flat_items = true;
            }
            continue;
        }
        if (flat_items) {
            menu.AppendSeparator();                     // between the flat items and the families
            flat_items = false;
        }
        const wxString fam = tr_design(kOfferRowNames[row]);

        if (live.empty()) {
            // DISABLED IN PLACE, with the reason. This is the row that makes the list worth
            // having: a control that cannot be used still says what it is and what you would
            // have to do first, in the product's own words (L7).
            //
            // The reason must be TRUE for the situation in front of the user. Taking the first
            // refusal in the family printed "Transform needs a body — add or import one first"
            // on a document that has a body, because the real obstacle was that nothing was
            // selected. So: prefer the refusal of a verb that accepts THIS selection and fails
            // only on document state — that message is about the actual blocker. If no verb in
            // the family accepts this selection at all, the honest thing is to say so, or say
            // nothing.
            const char* why = nullptr;
            for (const DesignTool* v : family)
                if ((v->accepts & bit) && v->refusal) { why = v->refusal; break; }
            wxString s = fam;
            // No generic tail on an empty selection: the "Nothing selected"
            // header above already says why, and repeating it on every row was clutter (w4z).
            if (why)
                s += wxString::FromUTF8("   —   ") + tr(why);
            offer_trace("row=%d %s DISABLED (%s)", row, kOfferRowNames[row],
                        why ? why : "no verb accepts this selection");
            menu.Append(base + int(bound.size()), s)->Enable(false);
            bound.push_back(nullptr);
        } else if (live.size() == 1 && std::none_of(family.begin(), family.end(), [&](const DesignTool* v) {
                       return (v->accepts & bit) && !applies(*v); })) {
            offer_trace("row=%d %s -> %s%s", row, kOfferRowNames[row], live[0]->id,
                        live[0]->action ? "" : " (no GUI route)");
            append_offer_item(&menu, base + int(bound.size()), label(*live[0]), *live[0])
                ->Enable(live[0]->action != nullptr);
            bound.push_back(live[0]);
        } else {
            // Two levels, not one. A verb with a `family` joins a nested submenu of that name
            // (Rectangle -> corner / centre / oblique / rounded); one without sits directly in
            // the row. Families keep the order of their first member, so the row's layout is
            // stable across selections — the whole point of a fixed address.
            // A verb that is about THIS selection but blocked by the document (no body yet, no
            // second sketch) stays in its place, greyed, with its reason (charter 4.1: disabled
            // in place, never removed). Verbs that do not accept this selection at all are not
            // about it and stay out.
            auto* sub = new wxMenu();
            std::vector<std::pair<std::string, wxMenu*>> groups;   // insertion-ordered
            for (const DesignTool* v : family) {
                const bool ok = applies(*v);
                if (!ok && !(v->accepts & bit)) continue;
                wxMenu* target = sub;
                if (v->family && *v->family) {
                    auto it = std::find_if(groups.begin(), groups.end(),
                                           [&](const auto& g) { return g.first == v->family; });
                    if (it == groups.end()) {
                        auto* g = new wxMenu();
                        groups.emplace_back(v->family, g);
                        sub->AppendSubMenu(g, tr_design(v->family));
                        target = g;
                    } else {
                        target = it->second;
                    }
                }
                if (!ok) {
                    offer_trace("row=%d %s ~ %s BLOCKED", row, kOfferRowNames[row], v->id);
                    wxString s = I18N::translate(v->name, "Design");
                    if (v->refusal) s += wxString::FromUTF8("   —   ") + tr(v->refusal);
                    append_offer_item(target, base + int(bound.size()), s, *v)->Enable(false);
                    bound.push_back(nullptr);
                    continue;
                }
                offer_trace("row=%d %s > %s%s%s%s", row, kOfferRowNames[row],
                            (v->family && *v->family) ? v->family : "",
                            (v->family && *v->family) ? " > " : "", v->id,
                            v->action ? "" : " (no GUI route)");
                append_offer_item(target, base + int(bound.size()), label(*v), *v)
                    ->Enable(v->action != nullptr);
                bound.push_back(v);
            }
            menu.AppendSubMenu(sub, fam);
        }
    }

    // --- The offer's Mate section (lukg part B) ---
    // Fed by CadDocument::mate_options() so the offer can never disagree with the kernel about
    // which assembly mates a connector pair admits. Shown only when the document holds at least
    // two ENABLED CoordSys features: below that the whole section would be one permanently dead
    // item, which is noise rather than information.
    // Set while a hovered mate item is showing its ghost, so the cleanup after PopupMenu can tell
    // "I put that there" from "some other tool's preview was already on screen".
    bool             mate_ghost = false;
    std::vector<int> cs_features;
    for (int i = 0; i < int(m_doc.features.size()); ++i)
        if (m_doc.features[i].type == CadFeatureType::CoordSys && m_doc.features[i].enabled)
            cs_features.push_back(i);
    if (cs_features.size() >= 2) {
        // Which two connectors the types would apply to. The Mate card's combos when it is open —
        // so the offer and the card can never disagree about the pair — otherwise the first two
        // enabled CoordSys features, which is a defensible default precisely because the header item
        // below NAMES it. An offer that acts on an unnamed pair would be worse than no offer.
        int cs_a = -1, cs_b = -1;
        if (m_active == Tool::Mate && m_mate_cs_a && m_mate_cs_b
            && m_mate_cs_a->GetSelection() != wxNOT_FOUND
            && m_mate_cs_b->GetSelection() != wxNOT_FOUND) {
            cs_a = int(reinterpret_cast<intptr_t>(m_mate_cs_a->GetClientData(m_mate_cs_a->GetSelection())));
            cs_b = int(reinterpret_cast<intptr_t>(m_mate_cs_b->GetClientData(m_mate_cs_b->GetSelection())));
        }
        if (cs_a < 0 || cs_b < 0) { cs_a = cs_features[0]; cs_b = cs_features[1]; }

        // The generated verb items own [base, base + bound.size()); the table has 92 entries with a
        // menu item (kDesignToolCount, 127, counts the commands with none too), so a gap of 500 keeps this
        // section's ids clear of that range and lets its own handler index by a distinct offset.
        const int mate_base = base + 500;

        menu.AppendSeparator();
        // B is the connector on the body that MOVES (CadDocument.hpp:317), so B is the arrow's
        // destination — "A first" invites the opposite guess.
        const wxString name_a = wxString::FromUTF8(m_doc.features[cs_a].name);
        const wxString name_b = wxString::FromUTF8(m_doc.features[cs_b].name);
        menu.Append(mate_base, wxString::Format(_L("Mate: %s  →  %s"), name_a, name_b))->Enable(false);

        // A switch of literal _L() calls, not an array indexed by kind. _L is a gettext macro:
        // the extractor scans the SOURCE for literals, so _L(table[i]) compiles fine and then
        // silently ships five strings that are never in the catalogue and can never be
        // translated. These names appear nowhere else in the tree, so the array version would
        // have been their only occurrence.
        auto mate_kind_name = [](int kind) -> wxString {
            switch (kind) {
            case 0:  return _L("Fastened");
            case 1:  return _L("Planar");
            case 2:  return _L("Revolute");
            case 3:  return _L("Slider");
            default: return _L("Cylindrical");
            }
        };
        // Five items, always, in kind order. Never reordered, never filtered — a menu that changes
        // shape between invocations destroys the motor memory experts rely on.
        const std::vector<CadDocument::MateOption> opts = m_doc.mate_options(cs_a, cs_b);
        for (int i = 0; i < int(opts.size()); ++i) {
            const CadDocument::MateOption& o = opts[i];
            wxString label = mate_kind_name(o.kind);
            if (!o.viable)
                label += wxString::FromUTF8("   —   ") + wxString::FromUTF8(o.reason);
            menu.Append(mate_base + 1 + i, label)->Enable(o.viable);
        }

        // Hovering an item shows the RESULT, not a description of it (epic gap G3). preview() moves
        // the body on a throwaway copy of the document, so nothing is written until the click —
        // the "commit nothing until you choose" behaviour the Mate section was asked for.
        auto drop_ghost = [this, &mate_ghost]() {
            if (!mate_ghost) return;
            m_viewport->clear_preview();
            m_viewport->set_body_hidden(false);
            m_viewport->repaint_now();
            mate_ghost = false;
        };
        menu.Bind(wxEVT_MENU_HIGHLIGHT,
                  [this, cs_a, cs_b, opts, &mate_ghost, drop_ghost](wxMenuEvent& e) {
            const int i = e.GetMenuId() - (mate_base + 1);
            // Off the Mate items (a verb item, the header, or nothing) — a stale ghost from the item
            // you just left is worse than none, so it goes as soon as the cursor does.
            if (i < 0 || i >= int(opts.size()) || !opts[i].viable) { drop_ghost(); return; }
            std::string err;
            mate_ghost = show_mate_ghost(opts[i].kind, cs_a, cs_b, 0.0, 0.0, m_doc.mate_default_flip(cs_a, cs_b), err);
            m_viewport->repaint_now();   // synchronous: the popup owns the loop, a queued repaint is never serviced
        });

        menu.Bind(wxEVT_MENU, [this, cs_a, cs_b, opts, drop_ghost](wxCommandEvent& e) {
            const int i = e.GetId() - (mate_base + 1);
            if (i < 0 || i >= int(opts.size()) || !opts[i].viable) return;
            drop_ghost();         // the real bodies are about to become the ghost's pose
            m_doc.checkpoint();   // undo boundary: committing a mate from the offer
            ++m_feature_counter;
            int idx = m_doc.add_mate(opts[i].kind, cs_a, cs_b, 0.0, 0.0, m_doc.mate_default_flip(cs_a, cs_b), feature_name(_L("Mate")));
            if (idx < 0) {
                set_status(StatusKind::Error, _L("Mate rejected"));
                return;
            }
            if (!recompute_guarded(_L("Rebuilding model…")))
                set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
            else
                set_status_ok();
            refresh_tree();
        });
    }

    // Hovering an item explains it. The offer is the only door to these tools now, so a bare
    // name is not enough — and the hint arrives while you are still choosing.
    // BOUND TO THE VERB ID RANGE, NOT THE WHOLE MENU. wxWidgets pushes dynamic entries to the
    // FRONT of the handler list, so these two, bound LAST, run FIRST; unfiltered, they would run
    // for every id, the mate items at mate_base+1 (base+501) above included. Both fall out of
    // `bound`'s range there and return WITHOUT e.Skip(), which wx reads as "handled", so the mate
    // handlers would never run: hovering a mate kind would show no ghost and leave the previous
    // status message on screen, and clicking one would create nothing at all. Restricting the
    // range keeps each half to its own ids regardless of bind order.
    menu.Bind(wxEVT_MENU_HIGHLIGHT, [this, &bound](wxMenuEvent& e) {
        const int i = e.GetMenuId() - base;
        if (i < 0 || i >= int(bound.size()) || bound[i] == nullptr || bound[i]->hint == nullptr)
            return;
        set_status(StatusKind::Info, wxGetTranslation(wxString::FromUTF8(bound[i]->hint), SLIC3R_APP_KEY));
        m_status->Update();   // the popup owns the loop; without this the line repaints late
    }, base, base + 499);   // 499: the mate section starts at base + 500 (see mate_base)
    menu.Bind(wxEVT_MENU, [this, &bound](wxCommandEvent& e) {
        const int i = e.GetId() - base;
        if (i >= 0 && i < int(bound.size()) && bound[i])
            run_offer_action(bound[i]->action);
    }, base, base + 499);   // 499: the mate section starts at base + 500 (see mate_base)
    popup_menu(*this, menu, ScreenToClient(screen_pos));
    // PopupMenu is modal, so by here the menu is gone and any command it raised has already run.
    // A hover ghost that outlived the menu it belonged to would leave the committed bodies hidden
    // behind a preview nothing can dismiss — bind nothing to the close event, just clean up here.
    if (mate_ghost) {
        m_viewport->clear_preview();
        m_viewport->set_body_hidden(false);
        m_viewport->request_repaint();
    }
}

void DesignPanel::apply_plane_refs(CadFeature& f) const
{
    f.plane_type       = (PlaneType)m_plane_type->GetSelection();
    f.plane_face_body  = m_pl_faceA_body;  f.plane_face  = m_pl_faceA;
    f.plane_face2_body = m_pl_faceB_body;  f.plane_face2 = m_pl_faceB;
    f.plane_edge_body  = m_pl_edgeA_body;  f.plane_edge  = m_pl_edgeA;
    f.plane_edge2_body = m_pl_edgeB_body;  f.plane_edge2 = m_pl_edgeB;
    f.plane_u_size     = m_plane_usize->GetValue();
    f.plane_v_size     = m_plane_vsize->GetValue();
}

void DesignPanel::refresh_plane_labels()
{
    // named as the user knows them (Face 12, Edge 7), not as a bare index
    auto face = [](int idx) { return idx >= 0 ? wxString::Format(_L("Face %d"), idx) : wxString(_L("(none)")); };
    auto edge = [](int idx) { return idx >= 0 ? wxString::Format(_L("Edge %d"), idx) : wxString(_L("(none)")); };
    if (m_plane_faceA_lbl) m_plane_faceA_lbl->SetLabel(face(m_pl_faceA));
    if (m_plane_faceB_lbl) m_plane_faceB_lbl->SetLabel(face(m_pl_faceB));
    if (m_plane_edgeA_lbl) m_plane_edgeA_lbl->SetLabel(edge(m_pl_edgeA));
    if (m_plane_edgeB_lbl) m_plane_edgeB_lbl->SetLabel(edge(m_pl_edgeB));
}

void DesignPanel::reset_plane_refs()
{
    m_pl_faceA_body = m_pl_faceA = -1;  m_pl_faceB_body = m_pl_faceB = -1;
    m_pl_edgeA_body = m_pl_edgeA = -1;  m_pl_edgeB_body = m_pl_edgeB = -1;
    m_plane_pick = PlanePick::None;
    if (m_viewport) m_viewport->set_escalate_on_repick(true);   // pick abandoned
    refresh_plane_labels();
}

void DesignPanel::arm_plane_pick(PlanePick target)
{
    m_plane_pick = target;
    // While a pick is armed, a click must CAPTURE the face under the cursor, never escalate to
    // the whole body. Without this, clicking a face that already happens to be selected reads as
    // a repeat pick, selects the body, and the capture is silently lost — the label stays
    // "(none)" and the user has no idea why. The capture path below already restores the flag,
    // and reset_plane_refs() restores it when the pick is abandoned; only the arm side was missing.
    if (m_viewport) m_viewport->set_escalate_on_repick(false);
    const bool face = (target == PlanePick::FaceA || target == PlanePick::FaceB);
    set_status(StatusKind::Info, face ? _L("Click a solid FACE in the viewport")
                            : _L("Click a solid EDGE in the viewport"));
}

// --- Axis helpers ---

void DesignPanel::apply_axis_refs(CadFeature& f) const
{
    f.axis_type = (AxisType)m_axis_type->GetSelection();
    f.axis_face = m_ax_face;
    f.axis_edge = m_ax_edge;
    f.axis_plane_a = m_axis_plane_a->GetSelection();
    f.axis_plane_b = m_axis_plane_b->GetSelection();
    f.axis_p1 = Vec3d(m_axis_p1x->GetValue(), m_axis_p1y->GetValue(), m_axis_p1z->GetValue());
    f.axis_p2 = Vec3d(m_axis_p2x->GetValue(), m_axis_p2y->GetValue(), m_axis_p2z->GetValue());
    f.axis_body = m_ax_face_body;
}

void DesignPanel::refresh_axis_labels()
{
    if (m_axis_face_lbl) m_axis_face_lbl->SetLabel(m_ax_face >= 0 ? wxString::Format(_L("Face %d"), m_ax_face) : wxString(_L("(none)")));
    if (m_axis_edge_lbl) m_axis_edge_lbl->SetLabel(m_ax_edge >= 0 ? wxString::Format(_L("Edge %d"), m_ax_edge) : wxString(_L("(none)")));
}

void DesignPanel::reset_axis_refs()
{
    m_ax_face_body = m_ax_face = -1;
    m_ax_edge = -1;
    m_axis_pick = AxisPick::None;
    if (m_viewport) m_viewport->set_escalate_on_repick(true);   // pick abandoned
    refresh_axis_labels();
}

void DesignPanel::arm_axis_pick(AxisPick target)
{
    m_axis_pick = target;
    if (m_viewport) m_viewport->set_escalate_on_repick(false);   // same as arm_plane_pick
    set_status(StatusKind::Info, target == AxisPick::Face ? _L("Click a solid FACE in the viewport")
                                                : _L("Click a solid EDGE in the viewport"));
}

// --- CoordSys helpers ---

void DesignPanel::apply_coordsys_refs(CadFeature& f) const
{
    f.coordsys_type  = (CoordSysType)m_coordsys_type->GetSelection();
    f.coordsys_point = Vec3d(m_cs_x->GetValue(), m_cs_y->GetValue(), m_cs_z->GetValue());
    f.coordsys_body  = m_cs_face_body;
    f.coordsys_face  = m_cs_face;
    f.coordsys_edge  = m_cs_edge;
    f.coordsys_snap  = m_cs_snap;
    f.coordsys_x_hint = Vec3d(m_cs_hx->GetValue(), m_cs_hy->GetValue(), m_cs_hz->GetValue());
}

void DesignPanel::refresh_coordsys_labels()
{
    if (m_cs_face_lbl) m_cs_face_lbl->SetLabel(m_cs_face >= 0 ? wxString::Format(_L("Face %d"), m_cs_face) : wxString(_L("(none)")));
    if (m_cs_edge_lbl) m_cs_edge_lbl->SetLabel(m_cs_edge >= 0 ? wxString::Format(_L("Edge %d"), m_cs_edge) : wxString(_L("(none)")));
    update_cs_snap_markers();
}

void DesignPanel::update_cs_snap_markers()
{
    if (!m_viewport) return;
    std::vector<Vec3d> pts;
    if (m_active == Tool::CoordSys && m_cs_face >= 0 && m_cs_face_body >= 0 && m_cs_face_body < int(m_doc.bodies.size())) {
        const TopoDS_Face fc = GeometryEngine::face_by_index(m_doc.bodies[m_cs_face_body].shape, m_cs_face);
        for (const auto& q : GeometryEngine::face_snap_points(fc)) pts.push_back(q.p);
    }
    m_viewport->set_snap_markers(std::move(pts), m_cs_snap < 0 ? 0 : m_cs_snap);
    m_viewport->set_on_snap_marker_picked([this](int i) {
        m_cs_snap = i == 0 ? -1 : i;   // [0] is the centroid, which is what -1 already means
        refresh_coordsys_labels();
        refresh_preview();
    });
}

void DesignPanel::refresh_cs_body_choice()
{
    if (!m_cs_body) return;
    const int keep = m_cs_body->GetSelection();
    m_cs_body->Clear();
    m_cs_body->Append(_L("(all)"));
    for (size_t b = 0; b < m_doc.bodies.size(); ++b)
        m_cs_body->Append(wxString::Format(_L("Body %d"), int(b) + 1));
    const int sel = (keep > 0 && keep < int(m_cs_body->GetCount())) ? keep : 0;
    m_cs_body->SetSelection(sel);
    // The combo and the viewport focus are ONE state, so they must not be written separately.
    // When the body list shrinks, `keep` falls out of range and the selection silently drops to
    // "(all)" — while the viewport stayed focused on the old index, leaving every other body at
    // 25% alpha and picking locked to a body that may no longer exist. That is the exact mirror
    // of the open_tool ordering bug (combo says Body N, viewport opaque); this one says "(all)"
    // and stays dimmed.
    //
    // Guarded on the CoordSys card being the ACTIVE tool because it is the only card that owns
    // this focus. In the edit path this function runs BEFORE open_tool, with the previous tool
    // still active, so the guard is false and the caller's explicit set_xray_focus still wins.
    if (m_viewport != nullptr && m_active == Tool::CoordSys)
        m_viewport->set_xray_focus(sel - 1);
}

void DesignPanel::reset_coordsys_refs()
{
    m_cs_face_body = m_cs_face = -1;
    m_cs_snap = -1;
    m_cs_edge = -1;
    m_coordsys_pick = CoordSysPick::None;
    if (m_viewport) m_viewport->set_escalate_on_repick(true);   // pick abandoned
    refresh_coordsys_labels();
    if (m_cs_body) m_cs_body->SetSelection(0);
    if (m_viewport) m_viewport->set_xray_focus(-1);
    refresh_cs_body_choice();
}

void DesignPanel::arm_coordsys_pick(CoordSysPick target)
{
    m_coordsys_pick = target;
    // While this pick is armed the click the card asked for must reach it, so the whole-body
    // escalation is off: clicking the face the card is pointing at is the ANSWER here, not a
    // request for its body.
    if (m_viewport) m_viewport->set_escalate_on_repick(false);
    set_status(StatusKind::Info, target == CoordSysPick::Face ? _L("Click a solid FACE in the viewport")
                                                    : _L("Click a solid EDGE in the viewport"));
}

bool DesignPanel::on_add_plane()
{
    // Refuse here rather than let the kernel substitute. Every method in CadDocument's plane
    // dispatch falls back to offset_angle_plane() when its references are missing, so picking
    // Tangent and confirming with nothing selected would produce an offset plane reported as
    // a success — the user asks for one construction and silently receives another. The kernel
    // keeps its fallback (it must return SOMETHING), but no user gesture should reach it. The
    // rules are the kernel's, shared with the plane command.
    CadFeature candidate;
    apply_plane_refs(candidate);
    if (const std::string why = m_doc.datum_plane_refusal(candidate); !why.empty()) {
        set_status(StatusKind::Error, _(why));
        return false;
    }

    m_feature_counter++;
    int idx = m_doc.add_plane(m_plane_base->GetSelection(), m_plane_offset->GetValue(),
                    m_plane_tilt->GetValue(), m_plane_tilt_axis->GetSelection(),
                    feature_name(_L_CONTEXT("Plane", "Design")));
    if (idx >= 0 && idx < int(m_doc.features.size())) apply_plane_refs(m_doc.features[idx]);
    m_doc.recompute();   // datum-only docs yield no body; that is expected/benign
    set_status(StatusKind::Info, _L("Plane added — pick it as a sketch plane"));
    refresh_tree();
    return true;
}

void DesignPanel::on_add_axis()
{
    m_feature_counter++;
    int idx = m_doc.add_axis((AxisType)m_axis_type->GetSelection(),
                             feature_name(_L("Axis")));
    if (idx >= 0 && idx < int(m_doc.features.size())) apply_axis_refs(m_doc.features[idx]);
    m_doc.recompute();
    set_status(StatusKind::Info, _L("Axis added"));
    refresh_tree();
}

void DesignPanel::on_add_coordsys()
{
    m_feature_counter++;
    Vec3d pt(m_cs_x->GetValue(), m_cs_y->GetValue(), m_cs_z->GetValue());
    int idx = m_doc.add_coordsys((CoordSysType)m_coordsys_type->GetSelection(), pt,
                                 feature_name(_L("Coordinate system")));
    if (idx >= 0 && idx < int(m_doc.features.size())) apply_coordsys_refs(m_doc.features[idx]);
    m_doc.recompute();
    set_status(StatusKind::Info, _L("Coordinate system added"));
    refresh_tree();
}

void DesignPanel::on_add_shell()
{
    if (m_doc.body.IsNull()) {
        set_status(StatusKind::Warning, _L("Shell needs a solid body — add or import one first"));
        return;
    }
    const int face = (m_sel_solid_face >= 0) ? m_sel_solid_face : -1;

    m_feature_counter++;
    const int sidx = m_doc.add_shell(m_shell_thickness->GetValue(), face, m_sel_solid_body,
                                     feature_name(_L_CONTEXT("Shell", "Design")));
    if (sidx >= 0) m_doc.features[sidx].shell_faces = m_shell_extra;

    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();

    refresh_tree();
}

void DesignPanel::on_add_draft()
{
    if (m_doc.body.IsNull()) {
        set_status(StatusKind::Warning, _L("Draft needs a solid body — add or import one first"));
        return;
    }
    if (m_sel_solid_face < 0 && m_draft_extra.empty()) {
        set_status(StatusKind::Error, _L("Draft needs a picked face — click a side face first"));
        return;
    }

    m_feature_counter++;
    const int didx = m_doc.add_draft(m_draft_angle->GetValue(), m_sel_solid_face, m_sel_solid_body,
                                     feature_name(_L("Draft")));
    if (didx >= 0) m_doc.features[didx].draft_faces = m_draft_extra;

    if (!recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    else
        set_status_ok();

    refresh_tree();
}

// The Feature tree's per-type row icon, by family.
const char* DesignPanel::tree_icon_for(CadFeatureType t)
{
    CAD_EVERY_FEATURE_TYPE_BEGIN
    switch (t) {
    case CadFeatureType::Sketch:
    case CadFeatureType::Plane:
    case CadFeatureType::Axis:
    case CadFeatureType::CoordSys:
    case CadFeatureType::Project:
    case CadFeatureType::Sketch3D:       return "design_sketch";    // sketches, datums, projections
    case CadFeatureType::Fillet:
    case CadFeatureType::Chamfer:
    case CadFeatureType::Mate:           return "design_dressup";
    case CadFeatureType::Hole:           return "design_hole";
    case CadFeatureType::Thread:
    case CadFeatureType::Helix:          return "design_thread";
    case CadFeatureType::Shell:
    case CadFeatureType::Draft:
    case CadFeatureType::DeleteFace:     return "design_shell";
    case CadFeatureType::Extrude:
    case CadFeatureType::Revolve:
    case CadFeatureType::Sweep:
    case CadFeatureType::Loft:
    case CadFeatureType::Pattern:
    case CadFeatureType::Import:
    case CadFeatureType::Boolean:
    case CadFeatureType::Cut:
    case CadFeatureType::Transform:
    case CadFeatureType::Mirror:
    case CadFeatureType::Thicken:
    case CadFeatureType::SmRule:
    case CadFeatureType::SmBase:
    case CadFeatureType::SmEdgeFlange:
    case CadFeatureType::SmContourFlange:
    case CadFeatureType::SmHem:
    case CadFeatureType::SmUnfold:
    case CadFeatureType::SmRefold:       return "design_sheet";
    case CadFeatureType::Rib:
    case CadFeatureType::SurfaceExtrude:
    case CadFeatureType::SurfaceRevolve:
    case CadFeatureType::SurfaceLoft:
    case CadFeatureType::SurfaceFill:
    case CadFeatureType::ThickenSurface:
    case CadFeatureType::SurfaceOffset:  return "design_extrude";   // solids and surfaces
    }
    CAD_EVERY_FEATURE_TYPE_END
    return "design_sketch";
}

// The reason detect_mate_conflicts() recorded for this feature, or nullptr. A linear scan: an
// assembly has a handful of mates and at most that many conflicts, so a map would cost more to
// build than the scans it saves.
const std::string* DesignPanel::mate_conflict_reason(int feature) const
{
    for (const auto& c : m_doc.mate_conflicts)
        if (c.first == feature) return &c.second;
    return nullptr;
}

// What to say when nothing is selected and no tool is open. Lives in one place because it is
// needed from two: after an edit empties the document, and at startup — where after_tree_edit()
// has never run, so a fresh tab would otherwise show a blank line.
wxString DesignPanel::idle_hint() const
{
    return m_doc.features.empty()
        ? _L("Nothing yet — import a STEP or a mesh from the toolbar,\n"
             "or press Sketch and click a reference plane to start a sketch.")
        : _L("No solid yet — select a sketch and right-click it to Extrude.");
}

// The Design tab is no longer the visible page (dlj). The status line is a popup floating
// over the GL canvas, so it does NOT go away when this page does — it stayed up over Prepare and
// over the home screen, still reading like a live Design selection ("selected (whole body) —
// right-click for what applies to it") on a tab that has no such selection and no such menu.
// Nothing else in the panel needs to know: the popup keeps its text and comes straight back.
void DesignPanel::on_tab_hidden()
{
    if (m_viewport)
        m_viewport->leave_viewport();   // hand the shared camera back to the editor tabs
    update_sidebar_pane();
}

void DesignPanel::focus_viewport()
{
    if (m_viewport)
        m_viewport->SetFocus();
}

void DesignPanel::on_tab_shown()
{
    if (m_viewport)
        m_viewport->enter_viewport();        // borrow the shared camera; on_tab_hidden gives it back

    if (m_active == Tool::None && m_doc.display_mesh.its.indices.empty())
        set_status(idle_hint());   // first paint: the tab has never been edited

    wxStopWatch show_clock;
    if (m_viewport) m_viewport->refresh_bed();

    hydrate_from_model();
    update_reference_planes();   // entering the Design tab
    // The persisted tree placement: on the canvas (ImGui) or in the side panel (wx).
    if (wxGetApp().app_config->get_bool("design_imgui_tree") != m_imgui_tree) set_imgui_tree(!m_imgui_tree);
    {   // The ribbon is the default toolbar: a profile with no saved choice gets it, an explicit "off" is kept.
        AppConfig* cfg = wxGetApp().app_config;
        const bool want = cfg->get("design_imgui_ribbon").empty() ? true : cfg->get_bool("design_imgui_ribbon");
        if (want != m_imgui_ribbon) set_imgui_ribbon(want);
        const bool top = cfg->get("design_imgui_topbar").empty() ? true : cfg->get_bool("design_imgui_topbar");   // on unless a profile chose the wx row
        if (top != m_imgui_topbar) set_imgui_topbar(top);
        if (!m_imgui_sidebar) set_imgui_sidebar(true);   // the left panel is always the ImGui one: there is no wx form behind it to fall back to
    }
    m_imgui_menu = wxGetApp().app_config->get_bool("design_imgui_menu");
    if (show_clock.Time() > 100)   // a slow first show is what users report; the usual one is not news
        BOOST_LOG_TRIVIAL(info) << "Design tab shown: bed, project recipe and planes in " << show_clock.Time() << " ms";
    m_laid_out = true;
    update_sidebar_pane();
    if (m_viewport) m_viewport->force_repaint();   // the page was just re-shown: paint it for real
    // The overlays (top bar, left panel) are ImGui: they exist only in a painted frame, and the first show can paint before the
    // canvas has its size or its ImGui context settled. Paint again once the page has laid out, so they are there without a click.
    struct Repaint : wxTimer {   // one-shot, deletes itself when it fires
        wxWeakRef<DesignPanel> panel;
        void Notify() override {
            if (panel && panel->m_viewport) panel->m_viewport->force_repaint();
            wxGetApp().CallAfter([this] { delete this; });
        }
    };
    for (const int ms : {60, 250, 800}) { auto* r = new Repaint; r->panel = this; r->StartOnce(ms); }
}

void DesignPanel::refresh_icons()
{
    // Plain ScalableButtons re-read their icon for the current scale and theme, and the Orca
    // widgets re-measure themselves...
    std::function<void(wxWindow*)> walk = [&walk](wxWindow* w) {
        if (auto* b = dynamic_cast<ScalableButton*>(w))
            b->msw_rescale();
        else if (auto* b = dynamic_cast<::Button*>(w)) {
            b->Rescale();
            if (b->GetName() == "design_icon_btn")
                style_sidebar_icon_btn(b);   // pixel sizes and the panel colour, for the new scale and theme
        } else if (auto* c = dynamic_cast<::CheckBox*>(w))
            c->Rescale();
        else if (auto* c = dynamic_cast<::ComboBox*>(w))
            c->Rescale();
        for (wxWindow* child : w->GetChildren())
            walk(child);
    };
    walk(this);
    // ...then the icons that are not a button face (and the buttons that swap to a "_dark" twin).
    for (auto& refresh : m_icon_refresh)
        refresh();
}

void DesignPanel::msw_rescale()
{
    refresh_icons();
    if (m_viewport) m_viewport->Refresh();
    Layout();
}

void DesignPanel::on_sys_color_changed()
{
    m_aui.apply_color_mode();
    // Every chrome colour here was set from a DpToken in the theme that was current at the time.
    // Move each one, background and text, onto the same token in the new theme; any other colour
    // (the teal accents, the status colours) is the same in both and stays.
    const bool to_dark = dp_dark();
    std::function<void(wxWindow*)> walk = [&walk, to_dark](wxWindow* w) {
        if (w->UseBackgroundColour())
            w->SetBackgroundColour(dp_retheme(w->GetBackgroundColour(), to_dark));
        if (w->UseForegroundColour())
            w->SetForegroundColour(dp_retheme(w->GetForegroundColour(), to_dark));
        for (wxWindow* child : w->GetChildren())
            walk(child);
    };
    walk(this);
    // The native controls (lists, spins) take the app's own dark pass.
    wxGetApp().UpdateDarkUIWin(this);
    refresh_icons();
    refresh_tree();   // the rows carry their own text colours
    refresh_pinned();
    rebuild_constraint_list();
    Refresh();
}

// Rehydrate the parametric model from a freshly loaded project (the 3MF carried the recipe in
// Metadata/orca_cad.bin). Only into an EMPTY document, so an active design is never clobbered
// when the user toggles back to the tab. Called on tab show and by the MCP server's
// Design commands before each runs, which would otherwise work on an empty document and then
// overwrite the project's recipe with just its own features.
void DesignPanel::hydrate_from_model()
{
    if (!m_doc.features.empty()) return;
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr) return;
    // Modeling origin = bed centre, set BEFORE any recompute/datum-resolve so sketches and
    // datums land in the middle of the bed (not the bed corner = world 0) — only for a document
    // that has none yet. A design in progress keeps its origin: its sketches have it baked into
    // their planes, so moving it under them (a printer change between visits) would slide the
    // datum planes off the geometry. A loaded project brings its own (load_recipe).
    // The centre of the Design bed, not the plater's: the plater moves its bed onto the current
    // plate, so on plate 2+ the origin would land one plate stride away from the bed drawn here.
    // Re-synced first because the Design commands call this without on_tab_shown().
    if (!m_doc.origin_from_recipe) {
        m_viewport->refresh_bed();
        const Vec2d bc = m_viewport->bed_center();
        m_doc.modeling_origin = Vec3d(bc.x(), bc.y(), 0.0);
        // A document started here takes the weld rule from the preference; a loaded one
        // brings its own (load_recipe).
        m_doc.auto_close_loops = wxGetApp().is_auto_close_sketch_loops();
        Slic3r::set_sketch_auto_close(m_doc.auto_close_loops);
    }
    const std::string& blob = plater->model().cad_recipe;
    if (!blob.empty()) load_recipe(blob);
}

// Application close / language switch, from the plater's canvas teardown.
void DesignPanel::unbind_canvas_event_handlers()
{
    if (m_viewport) m_viewport->unbind_canvas_event_handlers();
}

void DesignPanel::reset_canvas_volumes()
{
    if (m_viewport) m_viewport->reset_canvas_volumes();
}

void DesignPanel::shutdown()
{
    wxAuiPaneInfo& sidebar = m_aui.GetPane(m_form);
    if (!sidebar.IsOk())   // shut down already, floating: a layout saved now would lack the sidebar
        return;
    // Saved hidden only when collapsed, whichever tab is shown.
    sidebar.Show(!m_sidebar_collapsed);
    wxGetApp().app_config->set("design_window_layout", m_aui.SavePerspective().utf8_string());
    // A floating frame is a child of the managed panel and dereferences its manager when it is
    // deleted, so it must not outlive m_aui, a member. Detaching queues the frame for deletion, which
    // runs before the main frame destroys its children (~wxTopLevelWindowBase deletes pending child
    // frames).
    if (sidebar.IsFloating())
        m_aui.DetachPane(m_form);
}

void DesignPanel::reset_window_layout()
{
    load_default_layout();
    collapse_sidebar(false);
    update_sidebar_pane(true);
}

// The sidebar where the user left it, collapsed if it was.
void DesignPanel::load_window_layout()
{
    const wxString saved = wxString::FromUTF8(wxGetApp().app_config->get("design_window_layout"));
    if (saved.empty() || !m_aui.LoadPerspective(saved, false)) {
        if (!saved.empty())
            BOOST_LOG_TRIVIAL(warning) << "Design tab: failed to restore the saved window layout";
        load_default_layout();
    }
    wxAuiPaneInfo& sidebar = m_aui.GetPane(m_form);
    m_sidebar_collapsed = !sidebar.IsShown();
    if ((m_aui.GetFlags() & wxAUI_MGR_ALLOW_FLOATING) == 0)   // saved where windows can float
        sidebar.Dock().Floatable(false);
    update_sidebar_pane(true);
}

// Docked where Prepare's sidebar is, and as wide, so the canvas edge does not move between the tabs.
void DesignPanel::load_default_layout()
{
    m_aui.LoadPerspective(m_default_layout, false);
    Plater* plater = wxGetApp().plater();
    const Sidebar::DockingState prepare = plater != nullptr ? plater->get_sidebar_docking_state() : Sidebar::None;
    if (prepare == Sidebar::None)
        return;
    wxAuiPaneInfo& sidebar = m_aui.GetPane(m_form);
    if (prepare == Sidebar::Right)
        sidebar.Right();
    const int width = plater->sidebar().GetSize().GetWidth();
    if (width >= sidebar.min_size.GetWidth())   // Prepare's sidebar has been laid out
        sidebar.BestSize(width, sidebar.best_size.GetHeight());
}

// The collapse button on the canvas and Shift+Tab, as in Prepare.
void DesignPanel::collapse_sidebar(bool collapse)
{
    m_sidebar_collapsed = collapse;
    if (m_viewport)
        m_viewport->set_sidebar_collapse_tooltip(wxGetApp().shortcuts().with_key(
            (collapse ? _L("Expand sidebar") : _L("Collapse sidebar")).utf8_string(), Shortcut::CollapseSidebar));
    update_sidebar_pane();
}

// The sidebar shows unless collapsed, and not before the tab is first shown: wxAUI caps a new dock at
// the managed panel's width at that Update() and the dock keeps that size, while the panel is 20 px
// wide until the page lays it out. A floating one also shows only while the tab is shown, since it is
// a top-level window and does not hide with the page.
void DesignPanel::update_sidebar_pane(bool force_update)
{
    wxAuiPaneInfo& sidebar = m_aui.GetPane(m_form);
    const bool     show    = !m_imgui_sidebar && !m_sidebar_collapsed && m_laid_out && (sidebar.IsDocked() || IsShownOnScreen());
    if (m_viewport != nullptr) m_viewport->set_sidebar_overlay(m_imgui_sidebar && !m_sidebar_collapsed && m_laid_out);
    if (sidebar.IsOk() && sidebar.IsShown() != show) {
        sidebar.Show(show);
        force_update = true;
    }
    if (force_update)
        m_aui.Update();
}

void DesignPanel::load_recipe(const std::string& blob)
{
    if (blob.empty()) return;
    if (!m_doc.deserialize_recipe(blob)) {
        // Carry the kernel's reason. deserialize_recipe distinguishes three cases that matter
        // very differently to the person reading this — saved by a NEWER build, saved by an
        // OLDER one, or genuinely unreadable — and one sentence for all three would leave the
        // user unable to tell "update OrcaSlicer" from "your file is damaged". The generic
        // sentence is only for a failure that set no reason.
        set_status(StatusKind::Error, m_doc.error.empty()
                   ? _L("Could not restore the CAD model from this project")
                   : wxString::Format(_L("Could not restore the CAD model: %s"), wxString::FromUTF8(m_doc.error)));
        return;
    }
    m_feature_counter = int(m_doc.features.size());
    drop_selection();
    feed_bodies();    // push the restored bodies into the viewport
    refresh_tree();   // rebuild the feature tree from the restored recipe
    set_status_ok();
}

void DesignPanel::refresh_tree()
{
    m_tree_multi.clear();
    // The recipe mirrors the FEATURE LIST, and this is the moment the feature list changed —
    // every add, delete, reorder, rename and suppression ends here to redraw the tree. Putting
    // the sync in recompute_guarded instead tied it to "a solid was built", and CadDocument::
    // recompute() returns FALSE for a document that has no solid ("no solid-producing features",
    // CadDocumentRecompute.cpp) — which is precisely a document the user has only drawn sketches in. So
    // drawing a profile, pressing Confirm and saving wrote a 3MF with no orca_cad.bin in it
    // at all, and the app reported success: the whole design was gone on reopen (mtav).
    // The three sites that say "a lone sketch yields an empty body; that is expected" call
    // m_doc.recompute() directly and so never reached the sync either. One hook here covers all
    // of them, including the live sketch tool's own commit path.
    //
    // ONLY when the document has something in it. sync_recipe_to_model() CLEARS the blob for an
    // empty document, and the tree is also refreshed while the Design tab is still empty — before
    // the deferred load at on_show() has had the chance to read the blob the project arrived
    // with. Clearing there would destroy the recipe of every project being opened. Deleting the
    // last feature still clears it, through the tree-edit call site that always did.
    if (!m_doc.features.empty()) { PhaseLog t("tree.sync_recipe"); sync_recipe_to_model(); }

    // Preserve the selected row across the rebuild — set_rows() drops the selection, which made
    // every edit/add feel like it "lost" the selection (and broke Edit/Move/Delete on the
    // just-touched feature).
    const int keep = m_tree->selection();

    // Datum/reference planes carry no solid; feed them to the viewport so they render as
    // translucent rectangles (otherwise a Plane feature is invisible in the canvas).
    { PhaseLog t("tree.planes"); refresh_datum_planes(); { PhaseLog t2("planes.reference"); update_reference_planes(); } }
    std::optional<PhaseLog> rows_t; rows_t.emplace("tree.rows");
    std::vector<DesignRowList::Row> rows;
    rows.reserve(m_doc.features.size());
    for (size_t fi = 0; fi < m_doc.features.size(); ++fi) {
        const CadFeature& f = m_doc.features[fi];
        DesignRowList::Row row;
        row.icon  = tree_icon_for(f.type);
        row.label = wxString::FromUTF8(f.name);
        // Three states, in this order of precedence:
        //   disabled  -> dim. A SUPPRESSED mate is the user's answer to a conflict, so it must
        //                read as suppressed rather than keep shouting about the conflict.
        //   conflict  -> warn. detect_mate_conflicts() refills m_doc.mate_conflicts on every
        //                recompute; the mark goes on the row that carries it, because the tree
        //                is where the user is already looking for which feature to change.
        //   otherwise -> normal.
        // A conflict is NOT a document error — the document still evaluates — so the row is
        // marked and never hidden, and the reason goes to the status line on selection rather
        // than into a modal that interrupts without offering an action.
        row.colour = !f.enabled                            ? dp_item_dim()
                   : mate_conflict_reason(int(fi)) != nullptr ? wxColour(235, 110, 110)
                                                              : dp_item_text();
        // A row with nothing to frame keeps a blank cell, so the icons stay in their columns.
        row.actions = {
            { RowZoom, can_zoom_to_feature(int(fi)) ? "design_zoom" : "", _L("Zoom to selection") },
            { RowEdit, "design_edit", _L("Edit") },
            eye_action(f.enabled),
            { RowDelete, "design_delete", _L("Delete") },
        };
        rows.push_back(std::move(row));
    }
    rows_t.reset();
    { PhaseLog t("tree.set_rows"); m_tree->set_rows(std::move(rows)); }
    { PhaseLog t("tree.parts"); refresh_parts(); }   // bodies live in their own list below the tree, never clipped by history
    m_tree->select(keep);
    request_feature_highlight();   // set_rows and select() say nothing when `keep` is gone
    if (m_form && m_form->GetSizer()) { PhaseLog t("tree.layout"); update_cards_frame(); m_form->Layout(); m_form->FitInside(); }
}

// Rebuild the Parts list from the document's bodies, preserving the selected row so a
// recompute (fillet, hole, ...) doesn't drop the user's body selection under them.
void DesignPanel::refresh_parts()
{
    if (m_parts == nullptr) return;
    const int keep = tree_body_selection();

    sync_body_visible();   // keep flags parallel before reading them for the row colour
    std::vector<DesignRowList::Row> rows;
    rows.reserve(m_doc.bodies.size());
    for (size_t b = 0; b < m_doc.bodies.size(); ++b) {
        // "Body N" keeps the positional identity every status line and message uses ("Body 2
        // selected", the interference report), and the NAME follows it because that is the part
        // a rename can change: a body's name is derived from the feature that produced it, so
        // renaming through this row and seeing the label sit unchanged at "Body 1" would read as
        // a rename that did nothing.
        const bool vis = b >= m_body_visible.size() || m_body_visible[b];
        // The user's name wins over the derived one (the maker's name, restamped every
        // recompute); "Body N" still leads, because every status line, the interference report
        // and the mate errors identify a body by its number.
        const wxString bname = m_doc.bodies[b].has_user_name
                             ? wxString::FromUTF8(m_doc.bodies[b].user_name)
                             : wxString::FromUTF8(m_doc.bodies[b].name);
        DesignRowList::Row row;
        row.label = bname.IsEmpty() ? wxString::Format(_L("Body %zu"), b + 1)
                                    : wxString::Format(_L("Body %zu — %s"), b + 1, bname);
        row.edit_text = bname;   // the name is the body's to edit, not its number
        // Hidden bodies are greyed and their eye is closed, so the state reads at a glance.
        row.colour  = vis ? dp_item_text() : dp_item_dim();
        row.actions = {
            { RowZoom, "design_zoom", _L("Zoom to selection") },
            { RowMove, "design_move", _L("Move") },
            eye_action(vis),
            { RowDelete, "design_delete", _L("Delete") },
        };
        rows.push_back(std::move(row));
    }
    m_parts->set_rows(std::move(rows));

    // Hide the whole block until there is something to list, so an empty document doesn't
    // show a stray empty box.
    const bool any = m_parts->GetItemCount() > 0;
    if (m_parts_box) m_parts_box->Show(any);

    if (any)
        m_parts->select(keep);
    if (m_form && m_form->GetSizer()) { update_cards_frame(); m_form->Layout(); m_form->FitInside(); }
}

int DesignPanel::tree_body_selection() const
{
    return m_parts == nullptr ? -1 : m_parts->selection();
}

// Unselect the Feature tree and Bodies rows; each list's on_select clears what its row lit. True
// if a row was selected.
bool DesignPanel::deselect_rows()
{
    const bool any = (m_tree && m_tree->selection() != wxNOT_FOUND) || tree_body_selection() >= 0;
    if (m_tree) m_tree->unselect();
    if (m_parts) m_parts->unselect();
    return any;
}

// A picked reference plane is a selection like a face: the next Sketch opens on it, so letting go
// of everything has to let go of it too. The viewport asks for it every frame (set_selected_base).
bool DesignPanel::drop_plane_pick()
{
    if (!m_plane_picked) return false;
    m_plane_picked = false;
    if (m_viewport) m_viewport->request_repaint();
    return true;
}

void DesignPanel::update_section_flip_btn()
{
    if (m_section_flip_btn) m_section_flip_btn->Enable(m_section_on);
}

void DesignPanel::set_section_view(bool on, std::optional<double> z, bool keep_upper)
{
    if (!m_viewport) return;
    m_section_on = on;
    if (on) {
        m_section_cut_z = z ? *z : m_viewport->model_mid_z();
        m_section_upper = keep_upper;
        m_viewport->set_section_plane(true, m_section_cut_z, m_section_upper);
    } else {
        m_viewport->set_section_plane(false, 0.0);
    }
    update_section_flip_btn();
}

void DesignPanel::toggle_section_view()
{
    if (!m_viewport) return;
    // On, it starts at the model's mid-height and keeps the lower half.
    set_section_view(!m_section_on, std::nullopt, false);
    if (m_section_on)
        set_status(_L("Section view on — hides half the model to see inside; "
                              "PageUp / PageDown move the plane, Flip shows the other half"));
    else
        set_status(_L("Section view off"));
    m_status->Refresh();
}

void DesignPanel::flip_section_view()
{
    if (!m_viewport || !m_section_on) return;
    set_section_view(true, m_section_cut_z, !m_section_upper);
    set_status(StatusKind::Info, m_section_upper ? _L("Section view — showing the upper half")
                                                 : _L("Section view — showing the lower half"));
}

void DesignPanel::sync_body_visible()
{
    // Keep the visibility vector parallel to bodies; newly-created bodies default visible.
    // Bodies are appended in feature order, so existing indices keep their flag on resize.
    m_body_visible.resize(m_doc.bodies.size(), true);
}

DesignPanel::BodyKey DesignPanel::body_key(int b) const
{
    const CadFeature::BodyId id    = m_doc.body_id(b);
    const bool               known = id.src >= 0 && id.src < int(m_doc.features.size());
    return {known ? m_doc.features[size_t(id.src)].uid : 0, id.ord};
}

void DesignPanel::sync_body_xform()
{
    std::vector<BodyKey> keys(m_doc.bodies.size());
    for (size_t b = 0; b < keys.size(); ++b) keys[b] = body_key(int(b));
    if (keys == m_body_xform_keys && m_body_xform.size() == keys.size()) return;
    // The placements held so far go under the identities they were held for, then each body takes its own.
    for (size_t b = 0; b < m_body_xform_keys.size() && b < m_body_xform.size(); ++b) {
        if (m_body_xform[b].isApprox(Transform3d::Identity()))
            m_body_place.erase(m_body_xform_keys[b]);
        else
            m_body_place[m_body_xform_keys[b]] = m_body_xform[b];
    }
    m_body_xform.assign(keys.size(), Transform3d::Identity());
    for (size_t b = 0; b < keys.size(); ++b)
        if (const auto it = m_body_place.find(keys[b]); it != m_body_place.end()) m_body_xform[b] = it->second;
    m_body_xform_keys = std::move(keys);
}

// Build the display + pick meshes with each body's Move transform applied. The pick mesh is
// re-merged from the transformed per-body meshes IN THE SAME body order as tessellate_bodies,
// so display_tri_face/display_tri_body stay aligned. m_disp_pick_mesh keeps a stable address —
// the tool holds a pointer to it, so an in-place rebuild updates picking without re-pointing.
void DesignPanel::rebuild_disp_meshes()
{
    sync_body_visible();
    sync_body_xform();
    const std::vector<TriangleMesh>& src = m_doc.display_body_meshes;

    bool any = false;
    for (const Transform3d& t : m_body_xform)
        if (!t.isApprox(Transform3d::Identity())) { any = true; break; }

    if (!any) {                          // no body moved: identical to the untransformed meshes
        m_disp_body_meshes = src;
        m_disp_pick_mesh   = m_doc.display_mesh;
        return;
    }

    m_disp_body_meshes.clear();
    m_disp_body_meshes.reserve(src.size());
    m_disp_pick_mesh = TriangleMesh{};
    for (size_t b = 0; b < src.size(); ++b) {
        TriangleMesh m = src[b];
        if (b < m_body_xform.size()) m.transform(m_body_xform[b]);
        m_disp_pick_mesh.merge(m);       // same order as tessellate_bodies -> tri_* stay aligned
        m_disp_body_meshes.push_back(std::move(m));
    }
}

void DesignPanel::feed_bodies()
{
    // The body count just changed, so the tools that consume a body may have become reachable or
    // unreachable. Before the early return below: the gating is about the toolbar, not the canvas.
    update_body_gates();
    // Rebuild the transformed meshes first so every display-refresh path (recompute, tint,
    // visibility, live move) shows the bodies at their current Move offsets. The solid-pick
    // keeps a STABLE pointer to m_disp_pick_mesh / m_body_visible / m_body_xform (rebuilt in
    // place), so it needs no re-call here — the whole/face/edge selection survives a move drag.
    if (m_viewport == nullptr) return;
    rebuild_disp_meshes();
    m_viewport->set_bodies(&m_disp_body_meshes, m_body_visible);
    // A new topology may renumber faces, so the feature's faces are found again; until then the
    // viewport drops those on a body whose shape has changed.
    if (m_hl_generation != m_doc.topo_generation)
        request_feature_highlight();
}

void DesignPanel::request_feature_highlight()
{
    if (m_hl_pending) return;
    m_hl_pending = true;
    // Not on the stack of the click or the rebuild that asked: finding the faces may put up the
    // busy dialog, and the document must have settled.
    CallAfter([this] { update_feature_highlight(); });
}

void DesignPanel::update_feature_highlight()
{
    m_hl_pending = false;
    if (m_viewport == nullptr) return;
    // A rebuild's busy loop runs queued events while its worker owns the document. Skipped, not
    // re-queued (the loop would run it again at once and spin): the rebuild's own refresh
    // (feed_bodies, refresh_tree) asks again when it is done.
    if (s_doc_worker_busy.load() > 0) return;
    const int  sel    = tree_selection();
    // Hidden while a feature card is open: the card's ghost and picks are what the view is about.
    const bool wanted = sel >= 0 && sel < int(m_doc.features.size()) && m_active == Tool::None;
    // Re-sending the same faces is cheap: the viewport reuses what it has.
    m_viewport->set_highlight_faces(wanted ? feature_faces(sel) : std::vector<std::pair<int, int>>{});
}

// Which feature made the face picked in the viewport: the latest body-making feature whose faces_made_by holds it. Walks back from the end
// (a fillet or chamfer is usually near it); each step replays the history, so it runs off the UI thread.
// ponytail: O(features^2) replay in the worst case; a single forward pass in CadDocument would fix it if long histories feel slow.
void DesignPanel::find_pick_owner()
{
    const int body = m_sel_solid_body, face = m_sel_solid_face;
    if (body < 0 || face < 0 || s_doc_worker_busy.load() > 0) return;
    int owner = -1;
    run_off_ui_thread(this, _L("Finding the feature of the face…"), [this, body, face, &owner] {
        try {
            for (int f = int(m_doc.features.size()) - 1; f >= 0 && owner < 0; --f) {
                const CadFeature& feat = m_doc.features[size_t(f)];
                // A Mate or Transform places a body whole; the feature that made the face is an earlier one.
                if (!feat.enabled || !CadDocument::produces_body(feat.type) || feat.type == CadFeatureType::Mate || feat.type == CadFeatureType::Transform) continue;
                for (const auto& bf : m_doc.faces_made_by(f))
                    if (bf.first == body && bf.second == face) { owner = f; break; }
            }
        } catch (...) { owner = -1; }
    });
    if (m_sel_solid_body != body || m_sel_solid_face != face) return;   // the pick moved on meanwhile
    if (m_tree) m_tree->owner = owner;
    if (m_viewport) m_viewport->Refresh();
}

const std::vector<std::pair<int, int>>& DesignPanel::feature_faces(int f)
{
    if (f < 0 || f >= int(m_doc.features.size())) {
        static const std::vector<std::pair<int, int>> none;
        return none;
    }
    if (f != m_hl_feature || m_hl_generation != m_doc.topo_generation) {
        std::vector<std::pair<int, int>> faces;
        const CadFeature& feat = m_doc.features[f];
        if (feat.enabled && CadDocument::produces_body(feat.type))   // the rest make no faces
            run_off_ui_thread(this, _L("Finding the feature's faces…"), [this, f, &faces] {
                try {
                    faces = m_doc.faces_made_by(f);
                } catch (...) {
                    faces.clear();   // a highlight is not worth an escaped exception
                }
            });
        m_hl_faces      = std::move(faces);
        m_hl_feature    = f;
        m_hl_generation = m_doc.topo_generation;
    }
    return m_hl_faces;
}

bool DesignPanel::can_zoom_to_feature(int f) const
{
    if (f < 0 || f >= int(m_doc.features.size()))
        return false;
    const CadFeature& feat = m_doc.features[f];
    return feat.type == CadFeatureType::Sketch || (feat.enabled && CadDocument::produces_body(feat.type));
}

void DesignPanel::zoom_to_feature(int f)
{
    // A rebuild's busy loop runs queued clicks while its worker owns the document.
    if (s_doc_worker_busy.load() > 0) {
        set_status(StatusKind::Info, _L("The model is being rebuilt — zoom again when it finishes"));
        return;
    }
    if (m_viewport == nullptr || !can_zoom_to_feature(f))
        return;
    const CadFeature& feat = m_doc.features[f];
    const wxString    name = wxString::FromUTF8(feat.name);   // before finding faces runs the event loop
    BoundingBoxf3     box;
    if (feat.type == CadFeatureType::Sketch) {
        // Whichever geometry the sketch keeps, drawn or not: a sketch an Extrude consumed is
        // still where the Extrude starts.
        const auto add = [&box, &feat](const Vec2d& p) { box.merge(feat.plane.to_world(p)); };
        if (!feat.entities.empty()) {
            box = DesignSketchTool::sketch_box(feat.entities, feat.plane);
        } else if (!feat.imported_regions.empty()) {
            for (const auto& region : transform_regions(feat.imported_regions, feat.import_offset,
                                                        feat.import_scale_x, feat.import_scale_y))
                for (const auto& contour : region)
                    for (const Vec2d& p : contour)
                        add(p);
        } else if (!feat.profile.points.empty()) {
            for (const Vec2d& p : feat.profile.points)
                add(p);
        } else {
            // The legacy shape, centred on the plane origin (CadDocument::build_sketch_wire).
            const Vec2d h = feat.shape == SketchShape::Circle ? Vec2d(feat.radius, feat.radius)
                                                              : Vec2d(feat.width, feat.height) * 0.5;
            for (const Vec2d& p : { Vec2d(-h.x(), -h.y()), Vec2d(h.x(), -h.y()), Vec2d(h.x(), h.y()), Vec2d(-h.x(), h.y()) })
                add(p);
        }
    } else {
        box = m_viewport->faces_box(feature_faces(f));
    }
    if (!m_viewport->zoom_to_box(box))
        set_status(StatusKind::Info, wxString::Format(_L("%s has nothing on show to zoom to"), name));
}

void DesignPanel::zoom_to_body(int b)
{
    if (m_viewport == nullptr)
        return;
    // From the body's display mesh, Move applied, rather than the selection: the viewport selects
    // no hidden body (DesignSketchTool::select_body). An empty mesh's box still reads defined.
    BoundingBoxf3 box;
    if (b >= 0 && b < int(m_disp_body_meshes.size()) && !m_disp_body_meshes[b].empty())
        box = m_disp_body_meshes[b].bounding_box();
    if (!m_viewport->zoom_to_box(box))
        set_status(StatusKind::Error, _L("That body has no display mesh yet — recompute first"));
}

void DesignPanel::zoom_to_selection()
{
    if (m_viewport == nullptr)
        return;
    // A body, as its row frames it; the kind has checked the index.
    const OfferSel kind = OfferSel(offer_selection_kind());
    if (kind == OfferSel::BodySolid || kind == OfferSel::BodySheet) {
        zoom_to_body(m_sel_solid_body);
        return;
    }
    if (!m_viewport->zoom_to_box(m_viewport->selection_box()))
        set_status(StatusKind::Info, _L("Select something to zoom to"));
}

// Boolean (combine bodies) — one gate for every door onto the tool. A body-body operation
// needs two solids, and saying so in one place means the toolbar button, its Shift+B binding
// and the Bodies card cannot drift apart on what "available" means.
void DesignPanel::on_boolean_tool()
{
    // the card opens even with fewer than two bodies; it says what is missing above its settings
    if (m_doc.bodies.size() < 2)
        set_status(StatusKind::Warning, _L("Boolean needs two bodies — add or import a second one"));
    populate_body_choices();
    open_tool(Tool::Boolean);
}

void DesignPanel::on_move_body()
{
    const int b = m_sel_solid_body;
    if (m_viewport == nullptr) return;
    // Whatever is open owns the canvas and the ✓/✗, so a Move armed under it could not be left.
    // The Bodies list stays clickable meanwhile, hence the check here.
    if (m_active != Tool::None || m_ui_mode != UiMode::Feature || m_text_dlg != nullptr) {
        set_status(StatusKind::Info, _L("Finish or cancel what is open first"));
        return;
    }
    if (b < 0 || b >= int(m_doc.display_body_meshes.size())) {
        // Never fail silently here: the caller gates on bodies.size() while this needs a
        // tessellated per-body mesh, and when those disagreed the click did nothing at all.
        set_status(StatusKind::Error, b < 0 ? _L("Select a body first — click it in the viewport or the Bodies list")
                                 : _L("That body has no display mesh yet — recompute first"));
        return;
    }
    const wxString hint = _L("Drag the arrows to move, the rings to rotate — then Confirm (Esc cancels)");
    // Already moving it: Cancel still goes back to where it began. Another body re-arms below,
    // and the one being moved keeps its placement.
    if (body_move_pending() && b == m_move_body) {
        set_status(StatusKind::Info, hint);
        return;
    }
    end_sketch_plane_choice();   // the gizmo takes the clicks a plane choice was waiting for
    sync_body_xform();
    // Delta gizmo: pivot at the body's CURRENT world centroid; the tool composes the drag deltas
    // onto its current pose, so move + rotate both work (incl. on an already place-on-face'd body).
    const Transform3d base = m_body_xform[b];
    const BoundingBoxf3 bb = m_doc.display_body_meshes[b].bounding_box();
    const Vec3d pivot = base * bb.center();
    // Bounding-sphere radius (world): the gizmo scales with it so the rotation rings sit clear of
    // the body instead of collapsing into a tangle inside it — same sizing rule as Orca's Prepare
    // gizmos. The scale part of `base` is applied so a scaled body still gets a correct radius.
    const double radius = (base.linear() * (bb.size() * 0.5)).norm();
    m_viewport->begin_move_body(b, pivot, base, radius);
    m_move_body = b;          // for the action bar: Cancel reverts to this pose
    m_move_prev = base;
    // Reset the numeric fields to "no change" and show the card beside the drag gizmo.
    if (m_move_dx) m_move_dx->SetValue(0.0);
    if (m_move_dy) m_move_dy->SetValue(0.0);
    if (m_move_dz) m_move_dz->SetValue(0.0);
    if (m_move_angle) m_move_angle->SetValue(0.0);
    show_move_card(true);
    update_action_bar();      // surface the unified ✓/✗ while moving
    set_status(StatusKind::Info, hint);
}

// The one way out of the Move button's session, so the gizmo, the Move / Rotate card and the ✓/✗
// go together. keep = true leaves the pose on screen, as starting another edit does; only Esc and
// Cancel put the body back. A no-op when no Move is up.
void DesignPanel::end_body_move(bool keep)
{
    if (!body_move_pending()) return;
    if (!keep) {
        sync_body_xform();
        if (m_move_body < int(m_body_xform.size()))
            m_body_xform[m_move_body] = m_move_prev;
        feed_bodies();           // re-render the reverted placement
    }
    m_viewport->clear_move_gizmo();
    m_move_body = -1;
    show_move_card(false);
    update_action_bar();
}

// Transform card (add mode): arm the same move gizmo on the card's body so the geometry-first
// control is what the user drags, while the card's numeric fields mirror the result. The card
// stays visible as the typed half — the gizmo owns the drag, the fields own the numbers.
void DesignPanel::arm_transform_gizmo()
{
    int b = tree_body_selection();
    if (b < 0) b = m_sel_solid_body;
    if (b < 0 && m_xf_body) b = m_xf_body->GetSelection();
    if (b < 0 || b >= int(m_doc.display_body_meshes.size())) return;   // card alone still works
    if (m_xf_body && b < int(m_xf_body->GetCount())) m_xf_body->SetSelection(b);   // feature must be created against the gizmo's body
    sync_body_xform();
    const Transform3d base = m_body_xform[b];
    const BoundingBoxf3 bb = m_doc.display_body_meshes[b].bounding_box();
    const Vec3d pivot = base * bb.center();
    const double radius = (base.linear() * (bb.size() * 0.5)).norm();
    if (m_viewport) m_viewport->begin_move_body(b, pivot, base, radius);
    m_xf_gizmo_body = b;
    m_xf_gizmo_base = base;
    // Write the pivot into the card so the parametric feature reproduces what was dragged;
    // dx/dy/dz and angle start at zero (the gizmo reports deltas from this pose).
    if (m_xf_pivot_x) m_xf_pivot_x->SetValue(pivot.x());
    if (m_xf_pivot_y) m_xf_pivot_y->SetValue(pivot.y());
    if (m_xf_pivot_z) m_xf_pivot_z->SetValue(pivot.z());
    if (m_xf_dx) m_xf_dx->SetValue(0.0);
    if (m_xf_dy) m_xf_dy->SetValue(0.0);
    if (m_xf_dz) m_xf_dz->SetValue(0.0);
    if (m_xf_angle) m_xf_angle->SetValue(0.0);
    set_status(StatusKind::Info, _L("Drag the arrows to move, the rings to rotate — the numbers follow"));
}

// Color tool: open a colour picker on the selected body and store a per-body display-colour
// override on its CadBody. The override is carried across recompute() by body index and is
// read back by DesignCanvas::body_color()/reload(), so the body keeps its colour through edits.
void DesignPanel::on_set_body_color()
{
    // Same body-selection source Move / visibility use: the Parts-list row first, falling
    // back to the in-canvas picked solid so either selection path works.
    int b = tree_body_selection();
    if (b < 0) b = m_sel_solid_body;
    if (b < 0 || b >= int(m_doc.bodies.size())) {
        set_status(StatusKind::Error, _L("Select a body first"));
        return;
    }

    // Seed the picker with the body's current effective colour (override or auto palette).
    const ColorRGBA cur = (m_viewport != nullptr) ? m_viewport->body_color(b)
                                                  : m_doc.bodies[b].color;
    wxColourData data;
    data.SetColour(wxColour(cur.r_uchar(), cur.g_uchar(), cur.b_uchar()));
    wxColourDialog dlg(this, &data);
    if (dlg.ShowModal() != wxID_OK) return;

    const wxColour picked = dlg.GetColourData().GetColour();
    set_body_color(b, ColorRGBA((unsigned char)picked.Red(), (unsigned char)picked.Green(),
                                (unsigned char)picked.Blue(), (unsigned char)255));
}

void DesignPanel::set_body_color(int b, const ColorRGBA& color)
{
    if (b < 0 || b >= int(m_doc.bodies.size())) return;
    m_doc.bodies[b].has_color = true;
    m_doc.bodies[b].color     = color;
    feed_bodies();   // same refresh path the visibility toggle uses → viewport updates immediately
    sync_recipe_to_model();   // the colour is saved with the recipe
    set_status(StatusKind::Info, wxString::Format(_L("Body %d color set"), b + 1));
}

void DesignPanel::rename_body(int b, const std::string& name)
{
    if (b < 0 || b >= int(m_doc.bodies.size())) return;
    m_doc.bodies[b].has_user_name = true;
    m_doc.bodies[b].user_name     = name;
    sync_recipe_to_model();   // the name is part of what gets saved
    refresh_parts();
}

// Prepare's "Place on Face" (F), ported to Design. Pick a body face, then this rotates the
// body so that face's outward normal points straight down (-Z) and drops it onto the bed —
// Orca's exact math (Selection::flattening_rotate). Writes the per-body display transform
// m_body_xform (baked into the mesh at Commit), like the Move gizmo; no shape mutation.
// The F key's form lays the selected face, and returns false (with a hint) when no body face is
// selected, so the key can fall through; body_place names the body and face.
bool DesignPanel::place_on_face()
{
    const int b = m_sel_solid_body;
    if (b < 0 || b >= int(m_doc.bodies.size()) || m_sel_solid_face < 0
        || b >= int(m_doc.display_body_meshes.size())) {
        set_status(StatusKind::Error, _L("Click a face on the solid, then press F"));
        return false;
    }
    return place_on_face(b, m_sel_solid_face);
}

bool DesignPanel::place_on_face(int b, int face_id)
{
    if (b < 0 || b >= int(m_doc.bodies.size()) || b >= int(m_doc.display_body_meshes.size())) return false;
    const TopoDS_Face face = GeometryEngine::face_by_index(m_doc.bodies[b].shape, face_id);
    if (face.IsNull()) return false;
    sync_body_xform();
    const Transform3d old_x = m_body_xform[b];
    // Outward face normal in the body's CURRENT displayed orientation.
    const Vec3d n = (old_x.linear() * GeometryEngine::face_normal_world(face)).normalized();
    if (!n.allFinite() || n.norm() < 0.5) return false;
    end_sketch_plane_choice();   // the body moves; a sketch was not started
    // Align that normal with the down vector (-Z): the face ends up on the bed.
    const Transform3d R(Eigen::Quaterniond().setFromTwoVectors(n, -Vec3d::UnitZ()));
    // Rotate about the body's current world centroid so it spins in place, not about the origin.
    const Vec3d c = old_x * m_doc.display_body_meshes[b].bounding_box().center();
    Transform3d x = Eigen::Translation3d(c) * R * Eigen::Translation3d(-c) * old_x;
    // Drop the re-oriented body so its lowest point sits on the bed (min Z -> 0).
    TriangleMesh probe = m_doc.display_body_meshes[b];
    probe.transform(x);
    x = Transform3d(Eigen::Translation3d(0.0, 0.0, -probe.bounding_box().min.z())) * x;
    m_body_xform[b] = x;
    set_status_ok();   // rebuild display/pick meshes, re-point picking; resets face selection
    set_status(StatusKind::Info, _L("Placed on face — body laid flat on the bed"));
    return true;
}

int DesignPanel::tree_selection() const
{
    return m_tree->selection();
}

void DesignPanel::set_tree_selection(int row)
{
    if (row >= 0 && row < int(m_tree->GetItemCount()))
        m_tree->select(row);
}

// The selection (the solid pick, the hit face and the committed-loop pick) names bodies, faces and
// features by index, so replacing or renumbering the feature list (undo/redo, New Design, load,
// delete, reorder) drops it, the viewport's highlights with it. The callers repaint.
void DesignPanel::drop_selection()
{
    if (m_viewport != nullptr)
        m_viewport->clear_loop_pick();
    drop_solid_pick();
}

void DesignPanel::drop_solid_pick()
{
    m_sel_solid_body = m_sel_solid_face = m_sel_solid_edge = -1;
    if (m_tree) m_tree->owner = -1;
    m_sel_solid_edges.clear();
    m_sel_solid_vertex = false;
    m_pick_face = m_pick_face_body = -1;
    if (m_viewport != nullptr)
        m_viewport->clear_solid_pick();
}

// The shared front of delete and reorder, which renumber the feature list. A sketch or constrain
// session, the Text dialog, an Insert placement and the standalone move gizmo can each hold a
// feature or body index (m_edit_index, m_constrain_feat, m_text_feat, m_insert_feat, m_move_body)
// that a renumber would point at something else, so they are refused until Finish or Cancel; Undo
// and mcp_busy() refuse most of the same states. An open feature card is closed instead,
// discarding its candidate, rather than linger out of step with the tree.
bool DesignPanel::begin_renumber()
{
    if (m_ui_mode != UiMode::Feature || m_text_dlg != nullptr || m_active == Tool::Insert
        || body_move_pending()) {
        set_status(StatusKind::Info, _L("Finish or cancel what is open first"));
        return false;
    }
    if (m_active != Tool::None || m_edit_index >= 0) cancel_tool();
    m_doc.checkpoint();   // undo boundary
    drop_selection();
    return true;
}

PhaseLog::PhaseLog(const char* name) : m_name(name), m_t0(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()) {}
PhaseLog::~PhaseLog()
{
    const long long us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() - m_t0;
    static const long long min_us = [] { const char* e = std::getenv("ORCA_CAD_PHASE_MS"); return e ? std::atoll(e) * 1000 : 5000LL; }();   // knob: log phases down to this many ms
    if (us >= min_us) BOOST_LOG_TRIVIAL(info) << "Design: " << m_name << " " << us / 1000.0 << " ms";
}

void DesignPanel::after_tree_edit(bool ok)
{
    // Any edit of the history (undo, delete, show/hide, a Design command's call...) writes the status line
    // over the plane prompt, so it ends the choice rather than leave it waiting unannounced.
    end_sketch_plane_choice();
    { PhaseLog t("undo_redo_buttons"); update_undo_redo_buttons(); }
    { PhaseLog t("refresh_tree"); refresh_tree(); }
    { PhaseLog t("refresh_variables"); refresh_variables(); }
    if (!ok) {
        // The edit was refused or rolled back; the body is unchanged. Repaint anyway: picks the
        // caller dropped before trying it are still drawn, and set_status() repaints only when
        // its text changes.
        set_status(StatusKind::Error, wxString::Format(_L("Edit rejected: %s"), kernel_error_text(m_doc.error)));
        if (m_viewport != nullptr) m_viewport->request_repaint();
        return;
    }
    { PhaseLog t("sync_recipe_to_model"); sync_recipe_to_model(); }   // deletes, reorders and suppressions change the document too
    if (m_doc.display_mesh.its.indices.empty()) {
        if (m_viewport != nullptr) m_viewport->clear_mesh();
        sync_sketch_display();   // empty body: show any un-consumed committed sketch
        // An empty document must not blank this line, which would leave no guidance at the one
        // moment a newcomer has none. Name the three real ways in, in the order they are
        // reachable on screen.
        set_status(idle_hint());
    } else {
        // nde #19/20: a delete/reorder that leaves bodies behind must re-feed the per-body
        // GLVolumes — otherwise the viewport keeps showing the pre-edit solid (the deleted
        // feature's artifact lingered). feed_bodies() is idempotent for the edit/replace path.
        if (m_viewport != nullptr) { PhaseLog t("feed_bodies"); feed_bodies(); }
        { PhaseLog t("set_status_ok"); set_status_ok(); }
    }
    // Force a frame: under software GL (llvmpipe) reload()'s scheduled Refresh() is dropped,
    // which would leave a deleted solid on screen until the next orbit.
    if (m_viewport != nullptr) m_viewport->request_repaint();
    m_status->Refresh();
}

// Erase the whole document (every feature + body) and start fresh. The single "wipe" the
// feature tree's per-row Delete can't give you — also the way out when a body has no
// removable owning feature.
void DesignPanel::on_new_design()
{
    if (m_doc.features.empty() && m_doc.bodies.empty()) { set_status_ok(); return; }
    MessageDialog dlg(this,
        _L("Erase all features and bodies and start a new design? This cannot be undone."),
        _L("New Design"), wxYES_NO | wxICON_EXCLAMATION);
    if (dlg.ShowModal() != wxID_YES) return;
    clear_document();
}

// The teardown behind New Design, without the confirmation. Also what New Project / Open
// Project run through Plater::priv::reset: the document lives here rather than in the Model,
// so without this it survives the project that produced it and the next Design edit writes
// the previous project's feature tree into the new one.
void DesignPanel::clear_document()
{
    tool_cancel();                 // leave any active tool / sketch / constrain cleanly
    end_body_move(true);           // ...and a Move, which tool_cancel leaves while a value is pending
    m_doc.clear();                 // features + bodies + meshes + history
    m_doc.auto_close_loops = wxGetApp().is_auto_close_sketch_loops();   // a new design: today's preference
    Slic3r::set_sketch_auto_close(m_doc.auto_close_loops);
    drop_selection();
    m_edit_index = -1;
    m_body_xform.clear();
    m_body_xform_keys.clear();
    m_body_place.clear();
    if (m_viewport) { m_viewport->clear_move_gizmo(); m_viewport->clear_mesh(); }
    after_tree_edit(true);         // rebuild the (now empty) tree + clear the viewport
    update_action_bar();
    set_status_ok();
}

// The verb the offer names when you point at a body, or at any face/edge/vertex of one. A body
// is a recomputed RESULT, so what actually gets deleted is the feature that created it
// (CadBody::source_feature). That is an edit to the recipe and can take other features with it,
// so the status line NAMES the feature that went: a body disappearing from the viewport is not by
// itself evidence of which feature it was. No confirmation — it is one Ctrl+Z away, like every
// other delete here, and a modal in the modelling loop is the thing charter 4.2 removes.
void DesignPanel::on_delete_body()
{
    if (m_sel_solid_body < 0 || m_sel_solid_body >= int(m_doc.bodies.size())) {
        set_status(StatusKind::Error, _L("Select a body first"));
        return;
    }
    delete_body(m_sel_solid_body);
}

bool DesignPanel::delete_body(int b)
{
    if (b < 0 || b >= int(m_doc.bodies.size())) return false;
    const int src = m_doc.bodies[b].source_feature;
    if (src < 0 || src >= int(m_doc.features.size())) {
        // Only reachable for a body no feature claims — a stale recipe, or a feature type that
        // broke the "never replace a whole CadBody" invariant recompute() relies on.
        set_status(StatusKind::Error, _L("This body has no feature to delete — use New Design to start over"));
        return false;
    }
    const std::string& raw = m_doc.features[src].name;
    const wxString fname = raw.empty() ? wxString::Format(_L("feature %d"), src + 1)
                                       : wxString::FromUTF8(raw);
    if (!delete_feature(src)) return false;
    set_status(StatusKind::Ok, wxString::Format(_L("Deleted %s, the feature this body was made from — Ctrl+Z restores it"), fname));
    return true;
}

void DesignPanel::on_delete_feature()
{
    // A Body row has no directly-removable feature (bodies are recomputed results); guide the
    // user to delete the feature that created it, or use New Design to wipe everything.
    if (tree_body_selection() >= 0) {
        set_status(StatusKind::Error, _L("Select the FEATURE that created this body (or use New Design)"));
        return;
    }
    int sel = tree_selection();
    if (sel == wxNOT_FOUND) {
        set_status(StatusKind::Info, _L("Select a feature in the tree first"));
        return;
    }
    delete_feature(sel);
}

bool DesignPanel::delete_feature(int f)
{
    if (f < 0 || f >= int(m_doc.features.size()) || !begin_renumber()) return false;
    const bool ok = m_doc.remove_feature(f);
    if (!ok) m_doc.abandon_checkpoint();   // the kernel put the features back: no undo step
    after_tree_edit(ok);
    return ok;
}

void DesignPanel::on_toggle_visibility()
{
    // A selected Body row toggles that body's visibility (per-body show/hide). Falls through to
    // the feature-level toggle below when a feature row (not a body row) is selected.
    const int bsel = tree_body_selection();
    if (bsel >= 0) {
        sync_body_visible();
        if (bsel < int(m_body_visible.size())) {
            show_body(bsel, !m_body_visible[bsel]);
            // Keep the row selected for repeat toggles. m_parts, NOT m_tree: the row is a body,
            // and selecting it in the feature tree left the body row unselected — so the second
            // press of the eye found tree_body_selection() == -1 and fell through to the
            // FEATURE-level branch below instead of un-hiding the body.
            if (m_parts != nullptr) m_parts->select(bsel);
        }
        return;
    }

    // Hiding or showing a feature can renumber the bodies, and the Move holds a body index.
    if (body_move_pending()) {
        set_status(StatusKind::Info, _L("Finish or cancel what is open first"));
        return;
    }
    int sel = tree_selection();
    if (sel == wxNOT_FOUND || sel >= int(m_doc.features.size())) {
        set_status(StatusKind::Error, _L("Select a feature in the tree first"));
        return;
    }
    if (show_feature(sel, !m_doc.features[sel].enabled))
        set_tree_selection(sel);   // keep the toggled feature selected
}

// The solid stays in the document; only its GLVolume + pickability flip.
void DesignPanel::show_body(int b, bool shown)
{
    sync_body_visible();
    if (b < 0 || b >= int(m_body_visible.size())) return;
    m_body_visible[b] = shown;
    if (m_viewport != nullptr) {
        feed_bodies();   // flips is_active; m_solid_visible is a stable pointer (live)
        feed_pick(false);
    }
    refresh_tree();
    set_status(StatusKind::Info, wxString::Format(shown ? _L("Body %d shown") : _L("Body %d hidden"), b + 1));
}

bool DesignPanel::show_feature(int f, bool shown)
{
    if (f < 0 || f >= int(m_doc.features.size())) return false;
    if (m_doc.features[f].enabled == shown) return true;
    // Through the document, not a bare flag flip: hiding a feature that makes a body shifts
    // every later body index, and set_feature_enabled keeps those references on their bodies
    // (and datum-plane references on their planes). It accepts an all-hidden / sketch-only
    // result as the valid empty state it is, and rolls back — saying why — when a later
    // feature cannot do without what was hidden.
    m_doc.checkpoint();
    if (!m_doc.set_feature_enabled(f, shown)) {
        m_doc.abandon_checkpoint();   // rolled back: no undo step
        after_tree_edit(false);
        return false;
    }
    refresh_tree();                       // greys the row
    if (m_viewport != nullptr) {
        if (m_doc.display_mesh.its.indices.empty()) {
            m_viewport->clear_mesh();
        } else {
            // Not set_status_ok(), which would take the gizmo from an open Transform card.
            feed_bodies();
            // Hiding or showing a feature rebuilds the bodies and can renumber them, so the pick is
            // re-pointed and its selection dropped. That also brings picking back for a body shown
            // after everything was hidden (clear_mesh() dropped it).
            feed_pick(true);
        }
    }
    sync_sketch_display();                // skips the hidden sketch + direct-renders
    set_status(StatusKind::Info, shown ? _L("Feature shown") : _L("Feature hidden"));
    return true;
}

void DesignPanel::on_move_feature(int delta)
{
    int sel = tree_selection();
    if (sel == wxNOT_FOUND) {
        set_status(StatusKind::Info, _L("Select a feature in the tree first"));
        return;
    }
    if (move_feature(sel, delta))
        set_tree_selection(sel + delta);   // keep the moved feature selected
}

bool DesignPanel::move_feature(int f, int delta)
{
    const int target = f + delta;
    if (f < 0 || target < 0 || target >= int(m_doc.features.size()))
        return false; // already at the end
    if (!begin_renumber()) return false;
    const bool ok = m_doc.move_feature(f, delta);
    if (!ok) m_doc.abandon_checkpoint();   // the kernel put the features back: no undo step
    after_tree_edit(ok);
    return ok;
}

// The Feature tree's edits of several rows, each batch one undo step. The kernel puts a refused row back by itself; the
// others go through, and a batch in which none did leaves no step.
void DesignPanel::delete_features(std::vector<int> rows)
{
    if (rows.empty() || !begin_renumber()) return;
    std::sort(rows.rbegin(), rows.rend());   // last first: a deletion never moves a row still to come
    bool        any = false;
    std::string why;
    for (int r : rows) {
        if (r < 0 || r >= int(m_doc.features.size())) continue;
        if (m_doc.remove_feature(r)) any = true;
        else why = m_doc.error;
    }
    finish_batch_edit(any, why);
}

void DesignPanel::toggle_features(const std::vector<int>& rows)
{
    if (rows.size() < 2) {   // one row, or a body row: the Show/Hide button's route
        if (!rows.empty()) m_tree->select(rows.front());
        on_toggle_visibility();
        return;
    }
    if (!begin_renumber()) return;
    bool        any = false;
    std::string why;
    for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
        if (*it < 0 || *it >= int(m_doc.features.size())) continue;
        if (m_doc.set_feature_enabled(*it, !m_doc.features[size_t(*it)].enabled)) any = true;
        else why = m_doc.error;
    }
    finish_batch_edit(any, why);
}

void DesignPanel::reorder_feature(int f, int dst)
{
    if (f == dst || !begin_renumber()) return;
    int cur = f;
    // one step at a time: each is checked against the references, so it stops where the next is illegal
    while (cur != dst && m_doc.move_feature(cur, dst > cur ? +1 : -1))
        cur += dst > cur ? 1 : -1;
    finish_batch_edit(cur != f, cur == dst ? std::string() : m_doc.error);
    if (cur >= 0 && cur < int(m_doc.features.size())) set_tree_selection(cur);
}

void DesignPanel::finish_batch_edit(bool any, const std::string& why)
{
    if (!any) m_doc.abandon_checkpoint();
    m_doc.error = any ? std::string() : why;
    after_tree_edit(any);
    if (any && !why.empty()) set_status(StatusKind::Error, wxString::Format(_L("Edit rejected: %s"), kernel_error_text(why)));
}

// A feature's name is part of the recipe, so a rename is its own undo step: Undo takes back the
// rename and nothing before it.
void DesignPanel::rename_feature(int f, const std::string& name)
{
    if (f < 0 || f >= int(m_doc.features.size()) || m_doc.features[f].name == name) return;
    m_doc.checkpoint();
    m_doc.features[f].name = name;
    refresh_tree();   // which syncs the recipe, so the save path persists the name
    update_undo_redo_buttons();
}

// Commit the live sketch in place, then enter Constrain mode on the just-committed sketch.
// One-click bridge from the SKETCH toolbar: removes the "Finish -> find in tree -> select ->
// Constrain" friction, so the CONSTRAIN group's tools and Trim/Extend are reachable mid-sketch.
bool DesignPanel::enter_constrain_inline()
{
    // Synchronous: packages the live entities and constraints into a Sketch feature.
    if (m_viewport && m_viewport->is_sketching() && !finish_sketch_first())
        return false;
    const int sk = resolve_extrude_sketch();   // last/selected Sketch feature
    if (sk < 0) {
        set_status(StatusKind::Error, _L("Draw a sketch first, then Constrain"));
        return false;
    }
    set_tree_selection(sk);            // tree drives on_begin_constrain / the constraint manager
    on_begin_constrain(sk);
    const bool entered = m_viewport &&
        (m_viewport->is_constraining() || m_viewport->is_constraining_entities());
    if (entered) set_ui_mode(UiMode::Constrain);
    return entered;
}

void DesignPanel::on_begin_constrain(int sel_override)
{
    int sel = (sel_override >= 0) ? sel_override : tree_selection();
    // Fall back to the sketch owning the region picked in the viewport. The offer menu reaches
    // this verb from a SkLoop selection (a region clicked on screen), which carries no tree
    // selection — without this, choosing "Constrain sketch" from the offer would answer
    // "Select a sketch in the tree first" about a sketch the user has visibly selected.
    if (sel == wxNOT_FOUND || sel >= int(m_doc.features.size())) {
        sel = m_viewport ? m_viewport->loop_pick_feature() : wxNOT_FOUND;   // range-checked below
        set_tree_selection(sel);       // keep the tree in step with what the viewport says
    }
    if (sel == wxNOT_FOUND || sel >= int(m_doc.features.size())) {
        set_status(StatusKind::Error, _L("Select a sketch in the tree first"));
        return;
    }
    CadFeature& f = m_doc.features[sel];
    if (f.type != CadFeatureType::Sketch) {
        set_status(StatusKind::Error, _L("Selected feature is not a sketch"));
        return;
    }

    // Entity sketches (Fase 4.2): pick Line entities; constraints solve against
    // entity endpoints in the kernel.
    if (!f.entities.empty()) {
        m_constrain_feat = sel;
        if (m_viewport) m_viewport->begin_constrain_entities(f.entities, f.plane);
        set_status(StatusKind::Info, _L("Pick 1-2 lines, then a constraint; right-click exits"));
        return;
    }

    // Legacy profile path (Fase 3).
    if (f.profile.points.size() < 3) {
        set_status(StatusKind::Error, _L("Selected feature is not a sketch"));
        return;
    }
    m_constrain_feat = sel;
    // Anchor the first profile point so H/V constraints don't let the sketch
    // float freely; fix_point captures the point's current position in the solver.
    if (f.constraints.empty())
        f.constraints.push_back(SketchConstraintDef{SketchConstraintType::Fix, 0, -1, -1, -1, 0.0});
    if (m_viewport) m_viewport->begin_constrain(f.profile, f.plane);
    set_status(StatusKind::Info, _L("Pick 1-2 entities, then a constraint or dimension; right-click exits"));
}

// Why an entity-constraint pick was refused, as a localized string. The kernel's
// ConstraintReject is coarse on purpose (one reason covers several constraint types whose
// BUTTONS wear different words), so `type` disambiguates the wording without touching the
// kernel. Reuses today's exact strings so nothing regresses for a user or the ladder.
static wxString constraint_reject_text(ConstraintReject reason, SketchConstraintType type)
{
    using T = SketchConstraintType;
    switch (reason) {
    case ConstraintReject::NeedOneEntity:        return _L("Pick an entity first");
    case ConstraintReject::NeedTwoEntities:      return _L("Pick two entities first");
    case ConstraintReject::NeedALine:            return _L("Horizontal and Vertical apply to a line");
    case ConstraintReject::NeedTwoLines:
        if (type == T::Angle)     return _L("Angle applies between two lines");
        if (type == T::Collinear) return _L("Collinear needs two lines");
        return _L("Parallel, perpendicular and equal length apply to two lines");
    case ConstraintReject::NeedTwoRounds:
        if (type == T::EqualRadius) return _L("Equal radius needs two circles or arcs");
        return _L("Concentric needs two circles or arcs");
    case ConstraintReject::NeedTangentPair:      return _L("Tangent needs a line and a circle/arc, or two circles/arcs");
    case ConstraintReject::NeedJoinablePoints:   return _L("This constraint needs two entities with a point to join");
    case ConstraintReject::NeedMeasurablePoints: return _L("This dimension needs two entities with a point to measure between");
    case ConstraintReject::NeedPointAndLine:     return _L("Midpoint needs a point and a line");
    case ConstraintReject::NeedTwoPointsOrLines:
        if (type == T::Symmetric) return _L("Symmetric needs two points or two lines + an axis");
        return _L("Symmetric needs two points or two lines");
    case ConstraintReject::NeedAxisLine:         return _L("Symmetric: pick two entities, then an axis line");
    case ConstraintReject::NeedRound:            return _L("Radius/Diameter needs a circle or arc");
    case ConstraintReject::Unsupported:          return _L("Unsupported constraint");
    case ConstraintReject::None:
    default:                                     return wxString();
    }
}

void DesignPanel::apply_entity_constraint(SketchConstraintType type)
{
    int e0 = -1, e1 = -1;
    m_viewport->selected_constrain_entities(e0, e1);
    const int e2 = m_viewport->selected_constrain_axis();   // Symmetric axis pick, -1 otherwise

    CadFeature& feat = m_doc.features[m_constrain_feat];
    const ConstraintPlan plan = plan_entity_constraint(feat.entities, e0, e1, e2, type);

    auto fail = [this](const wxString& msg) {
        set_status(StatusKind::Error, msg);
    };

    switch (plan.kind) {
    case ConstraintPlan::Kind::Reject:
        fail(constraint_reject_text(plan.reason, type));
        return;
    case ConstraintPlan::Kind::AskValue:
        m_viewport->open_inline_value(plan.prefill, [this, plan](double v) {
            std::vector<SketchEntityConstraintDef> defs = plan.defs;
            write_plan_value(defs, v);
            commit_entity_constraints(defs);
        });
        return;   // deferred: commit runs on the typed value
    case ConstraintPlan::Kind::Apply:
        commit_entity_constraints(plan.defs);
        return;
    }
}

void DesignPanel::apply_live_constraint(SketchConstraintType type)
{
    // The in-session selection is the pick: first three indices, e2 being the axis Symmetric
    // needs. Fewer than the type needs are left at -1 so plan_entity_constraint — the ONE
    // place that knows how many picks a type takes — rejects them rather than this site
    // guessing. Known limitation (comment, not solved): a constraint added to a LIVE sketch
    // is not on the document undo stack — that stack holds committed features — so Ctrl+Z
    // will not take it back until the sketch is committed.
    const std::vector<int>& sel  = m_viewport->sketch_selection();
    const int e0 = sel.size() > 0 ? sel[0] : -1;
    const int e1 = sel.size() > 1 ? sel[1] : -1;
    const int e2 = sel.size() > 2 ? sel[2] : -1;

    const ConstraintPlan plan = plan_entity_constraint(
        m_viewport->sketch_entities(), e0, e1, e2, type);

    auto fail = [this](const wxString& msg) {
        set_status(StatusKind::Error, msg);
    };
    // Shared commit: try_add_constraints appends→solves→keeps-or-rolls-back and leaves the
    // geometry untouched on failure, so the same over-constrained message the committed path
    // uses is the correct failure report here too.
    auto commit = [this, fail](std::vector<SketchEntityConstraintDef> defs, double v) {
        write_plan_value(defs, v);
        if (!m_viewport->try_add_sketch_constraints(defs)) {
            fail(_L("Constraint rejected (over-constrained)"));
            return;
        }
        m_viewport->request_repaint();
        // Say where it went and how to undo it, here at the moment of applying: the hint line
        // only refreshes when the step tuple changes, which applying a constraint does not.
        set_status(_L("Applied constraint  ·  its badge is on the sketch — click the badge to remove it"));
        m_status->Refresh();
    };

    switch (plan.kind) {
    case ConstraintPlan::Kind::Reject:
        // "I applied Parallel and NOTHING HAPPENS" is this branch. The text named the
        // REQUIREMENT ("applies to two lines") but never the CURRENT PICK, and a creation
        // tool auto-selects only the entity it just drew — so after drawing two lines exactly
        // one is selected and the button correctly refuses. Say how many are picked, or the
        // refusal is indistinguishable from a dead button.
        fail(wxString::Format(_L_PLURAL("%s  —  %d selected. Press Esc for the Select tool, click one "
                                        "line, then Shift- or Ctrl-click the other.",
                                        "%s  —  %d selected. Press Esc for the Select tool, click one "
                                        "line, then Shift- or Ctrl-click the other.", unsigned(sel.size())),
                              constraint_reject_text(plan.reason, type), int(sel.size())));
        return;
    case ConstraintPlan::Kind::AskValue:
        m_viewport->open_inline_value(plan.prefill, [plan, commit](double v) {
            commit(plan.defs, v);
        });
        return;
    case ConstraintPlan::Kind::Apply:
        commit(plan.defs, 0.0);
        return;
    }
}

void DesignPanel::commit_entity_constraints(const std::vector<SketchEntityConstraintDef>& defs)
{
    if (m_constrain_feat < 0 || m_constrain_feat >= int(m_doc.features.size()) ||
        !m_viewport || defs.empty())
        return;
    CadFeature& feat = m_doc.features[m_constrain_feat];
    // solve_sketch_feature rewrites entity coords even on failure, so snapshot
    // to roll back a rejected (over-constrained) addition cleanly. Multiple defs
    // (Symmetric on two lines) must solve together, so push all then resize back.
    const std::vector<SketchEntity> saved = feat.entities;
    const size_t before = feat.entity_constraints.size();
    // Undo boundary: adding a constraint. Without it Ctrl+Z reached PAST this edit to the
    // previous boundary and threw away whatever happened in between — a constraint was the
    // one document mutation the user could not take back on its own.
    m_doc.checkpoint();
    for (const auto& d : defs) feat.entity_constraints.push_back(d);
    if (!m_doc.solve_sketch_feature(m_constrain_feat)) {
        feat.entity_constraints.resize(before);
        feat.entities = saved;
        m_doc.abandon_checkpoint();   // fully restored above: nothing happened, so nothing to undo
        set_status(StatusKind::Error, _L("Constraint rejected (over-constrained)"));
        return;
    }
    m_doc.recompute();
    // The constraint lives in the recipe, so the save path has to be told the recipe moved;
    // otherwise saving after a constraint edit wrote the blob from before it.
    sync_recipe_to_model();
    update_undo_redo_buttons();
    m_viewport->update_constrain_entities(m_doc.features[m_constrain_feat].entities);
    if (!m_doc.display_mesh.its.indices.empty())
        feed_bodies();
    set_status(StatusKind::Info, _L("Applied constraint"));

    refresh_constrain_dof();      // P3 DoF readout for the Constrain path
    rebuild_constraint_list();    // C3.4 manager: a row appeared
}

// Re-derive the solve state of the constrained feature and mirror it into the same
// DoF readout the in-session path uses, so "✓ Fully constrained" is reachable here.
void DesignPanel::refresh_constrain_dof()
{
    if (!m_dof_status || m_constrain_feat < 0 || m_constrain_feat >= int(m_doc.features.size()))
        return;
    const CadFeature& feat = m_doc.features[m_constrain_feat];
    std::vector<SketchEntity> ents = feat.entities;   // already solved; re-solve is a cheap no-op
    const SketchSolveResult r = sketch_solve(ents, feat.entity_constraints);
    if (!r.ok) {
        m_dof_status->SetForegroundColour(wxColour(235, 80, 80));
        m_dof_status->SetLabel(_L("✗ Conflicting constraints")); m_dof_status->Show(!m_dof_status->GetLabel().IsEmpty());
    } else if (r.dof == 0) {
        m_dof_status->SetForegroundColour(wxColour(80, 200, 110));
        m_dof_status->SetLabel(_L("✓ Fully constrained")); m_dof_status->Show(!m_dof_status->GetLabel().IsEmpty());
    } else if (r.dof > 0) {
        m_dof_status->SetForegroundColour(dp_ctl_text());
        m_dof_status->SetLabel(wxString::Format(_L_PLURAL("%d degree of freedom", "%d degrees of freedom", r.dof), r.dof)); m_dof_status->Show(!m_dof_status->GetLabel().IsEmpty());
    } else {
        m_dof_status->SetLabel(wxString()); m_dof_status->Show(!m_dof_status->GetLabel().IsEmpty());
    }
    m_dof_status->Refresh();
    update_cards_frame(); m_form->Layout();
}

// Human-readable label for a constraint row, e.g. "Coincident L0·P1 — L1·P0",
// "Horizontal L2", "Radius C3 = 7.00". Entities are tagged by type letter + index.
wxString DesignPanel::constraint_label(const SketchEntityConstraintDef& d) const
{
    using T = SketchConstraintType;
    const CadFeature* feat = (m_constrain_feat >= 0 && m_constrain_feat < int(m_doc.features.size()))
                                 ? &m_doc.features[m_constrain_feat] : nullptr;
    auto tag = [&](int ei, SketchPointRole r) -> wxString {
        if (ei < 0) return wxString();
        char c = 'E';
        if (feat && ei < int(feat->entities.size())) {
            switch (feat->entities[ei].type) {
            case SketchEntity::Type::Line:       c = 'L'; break;
            case SketchEntity::Type::Circle:     c = 'C'; break;
            case SketchEntity::Type::Arc:        c = 'A'; break;
            case SketchEntity::Type::Point:      c = 'P'; break;
            case SketchEntity::Type::Ellipse:
            case SketchEntity::Type::EllipseArc: c = 'E'; break;
            case SketchEntity::Type::BSpline:    c = 'B'; break;
            }
        }
        // Non-ASCII narrow literals go through FromUTF8: wx converts a bare char* with the
        // current locale, and under LC_ALL=C (the AppImage sets it) "—"/"·"/"°" fail to convert —
        // an empty string, or a NULL format string that crashes wxString::Format.
        wxString s; s << wxUniChar(c) << ei;   // avoid %c assert in Unicode build
        if (r == SketchPointRole::P1)     s += wxString::FromUTF8("·P1");
        // TRN Design sketch: abbreviation of "center", appended to a point tag such as "L3·Ctr"
        else if (r == SketchPointRole::Center) s += _L("·Ctr");
        else if (r == SketchPointRole::P0)     s += wxString::FromUTF8("·P0");
        return s;
    };
    auto two = [&](const wxString& name) {
        return d.eb >= 0 ? wxString::Format(wxString::FromUTF8("%s %s — %s"), name, tag(d.ea, d.ra), tag(d.eb, d.rb))
                         : wxString::Format("%s %s", name, tag(d.ea, d.ra));
    };
    switch (d.type) {
    case T::Fix:           return wxString::Format(_L("Fix %s"), tag(d.ea, d.ra));
    case T::Coincident:    return two(_L_CONTEXT("Coincident", "Sketch Constraint"));
    case T::Horizontal:    return two(_L_CONTEXT("Horizontal", "Sketch Constraint"));
    case T::Vertical:      return two(_L_CONTEXT("Vertical", "Sketch Constraint"));
    case T::Distance:      return wxString::Format("%s = %s", two(_L("Distance")), en_format(d.value));
    case T::LockX:         return wxString::Format(_L("Lock X %s"), tag(d.ea, d.ra));
    case T::LockY:         return wxString::Format(_L("Lock Y %s"), tag(d.ea, d.ra));
    case T::EqualLength:   return two(_L_CONTEXT("Equal", "Sketch Constraint"));
    case T::Parallel:      return two(_L_CONTEXT("Parallel", "Sketch Constraint"));
    case T::Perpendicular: return two(_L_CONTEXT("Perpendicular", "Sketch Constraint"));
    case T::Concentric:    return two(_L_CONTEXT("Concentric", "Sketch Constraint"));
    case T::Tangent:       return two(_L_CONTEXT("Tangent", "Sketch Constraint"));
    case T::Midpoint:      return two(_L_CONTEXT("Midpoint", "Sketch Constraint"));
    case T::Symmetric:     return wxString::Format(_L("Symmetric %s — %s / %s"),
                                                   tag(d.ea, d.ra), tag(d.eb, d.rb), tag(d.ec, d.rc));
    case T::SymmetricAboutY: return wxString::Format(_L("Symmetric about Y axis %s — %s"),
                                                     tag(d.ea, d.ra), tag(d.eb, d.rb));
    case T::SymmetricAboutX: return wxString::Format(_L("Symmetric about X axis %s — %s"),
                                                     tag(d.ea, d.ra), tag(d.eb, d.rb));
    case T::Angle:         return wxString::Format(wxString::FromUTF8("%s = %s°"), two(_L_CONTEXT("Angle", "Sketch Constraint")), en_format(d.value * 180.0 / M_PI, 1));
    case T::Radius:        return wxString::Format("%s %s = %s", _L_CONTEXT("Radius", "Sketch Constraint"),   tag(d.ea, d.ra), en_format(d.value));
    case T::Diameter:      return wxString::Format("%s %s = %s", _L_CONTEXT("Diameter", "Sketch Constraint"), tag(d.ea, d.ra), en_format(d.value));
    case T::PointOnLine:   return two(_L("On line"));
    case T::PointOnObject: return two(_L("On edge"));
    }
    return _L("Constraint");
}

bool DesignPanel::live_constraint_scope() const
{
    return m_viewport != nullptr && m_viewport->is_sketching() &&
           !m_viewport->is_constraining() && !m_viewport->is_constraining_entities();
}

// ---- collapsible side-panel sections --------------------------------------------------------
// An arrow at the left of a card header folds the card's rows. The state persists per section in design_fold_<key>.
// The card draws its own arrow and skips its rows while the state says folded.
void DesignPanel::add_fold_key(const char* key)
{
    FoldSection f;
    f.key       = key;
    f.collapsed = wxGetApp().app_config->get_bool(std::string("design_fold_") + key);
    m_folds.push_back(std::move(f));
}

bool DesignPanel::is_folded(const char* key) const
{
    for (const FoldSection& f : m_folds)
        if (f.key == key) return f.collapsed;
    return false;
}

void DesignPanel::toggle_fold(const std::string& key)
{
    for (FoldSection& f : m_folds) {
        if (f.key != key) continue;
        f.collapsed = !f.collapsed;
        wxGetApp().app_config->set_bool("design_fold_" + key, f.collapsed);
    }
    CallAfter([this] { if (m_viewport) m_viewport->force_repaint(); });   // the card reads the state when it is drawn
}

// The icon the Constrain toolbar shows for a constraint of type `t`.
static const char* constraint_icon(SketchConstraintType t)
{
    using T = SketchConstraintType;
    switch (t) {
    case T::Fix:             return "design_c_fix";
    case T::Coincident:
    case T::PointOnLine:
    case T::PointOnObject:   return "design_c_coincident";
    case T::Horizontal:      return "design_c_horizontal";
    case T::Vertical:        return "design_c_vertical";
    case T::Distance:        return "design_dimension";
    case T::LockX:
    case T::DistanceX:       return "design_c_dist_x";
    case T::LockY:
    case T::DistanceY:       return "design_c_dist_y";
    case T::EqualLength:     return "design_c_equal";
    case T::EqualRadius:     return "design_c_equal_radius";
    case T::Parallel:        return "design_c_parallel";
    case T::Perpendicular:   return "design_c_perpendicular";
    case T::Collinear:       return "design_c_collinear";
    case T::Concentric:      return "design_c_concentric";
    case T::Tangent:         return "design_c_tangent";
    case T::Midpoint:        return "design_c_midpoint";
    case T::Symmetric:       return "design_c_symmetric";
    case T::SymmetricAboutY: return "design_c_sym_v";
    case T::SymmetricAboutX: return "design_c_sym_h";
    case T::Angle:           return "design_c_angle";
    case T::Radius:          return "design_c_radius";
    case T::Diameter:        return "design_c_diameter";
    }
    return "design_constrain";
}

const std::vector<SketchEntityConstraintDef>& DesignPanel::shown_constraints() const
{
    static const std::vector<SketchEntityConstraintDef> none;
    if (live_constraint_scope())
        return m_viewport->sketch_constraints();
    if (m_constrain_feat >= 0 && m_constrain_feat < int(m_doc.features.size()))
        return m_doc.features[m_constrain_feat].entity_constraints;
    return none;
}

// Refill the constraint rows. Source depends on scope: a LIVE sketch session owns its
// constraints inside the sketch tool and has no committed feature yet, so the list read only
// the feature's and stayed empty for the whole session — constraints applied while drawing had
// no row, no ✗, and no name anywhere in the UI.
void DesignPanel::rebuild_constraint_list()
{
    if (m_constraint_list == nullptr || m_form == nullptr)
        return;
    const bool live = live_constraint_scope();
    const std::vector<SketchEntityConstraintDef>& cons = shown_constraints();

    if (m_hdr_constraints)
        m_hdr_constraints->SetLabel(wxString::Format(_L("Constraints (%d)"), int(cons.size())));
    std::vector<DesignRowList::Row> rows;
    rows.reserve(cons.size());
    for (const SketchEntityConstraintDef& d : cons) {
        DesignRowList::Row row;
        row.icon    = constraint_icon(d.type);
        row.label   = constraint_label(d);
        row.colour  = dp_item_text();
        row.actions = { { RowZoom, "design_zoom", _L("Zoom to selection") },
                        { RowDelete, "design_delete", _L("Delete constraint") } };
        rows.push_back(std::move(row));
    }
    m_constraint_list->set_rows(std::move(rows));

    // Feed the same list to the viewport for the on-sketch glyph badges (C3.4b), then put the
    // list back on the constraint the canvas still has selected.
    if (m_viewport) {
        m_viewport->set_constraint_glyphs(cons);
        m_constraint_list->select(m_viewport->selected_sketch_constraint());
    }

    m_box_constraints->Show(m_ui_mode == UiMode::Constrain || live);
    update_cards_frame(); m_form->Layout();
    m_form->FitInside();
}

// The canvas's selected constraint changed, from a badge click, the list, or the selection
// dropped: move the list's selection with it and name the constraint on the status line.
void DesignPanel::on_constraint_selected(int con)
{
    if (m_constraint_list == nullptr)
        return;
    m_constraint_list->select(con);
    const std::vector<SketchEntityConstraintDef>& cons = shown_constraints();
    if (con >= 0 && con < int(cons.size()))
        // TRN Design tab status line. %1% names the selected sketch constraint, e.g. "Horizontal E0·P0 — E0·P1".
        set_status(StatusKind::Info, format_wxstr(_L("%1% selected — Delete removes it"), constraint_label(cons[con])));
}

void DesignPanel::zoom_to_constraint(int con)
{
    const std::vector<SketchEntityConstraintDef>& cons = shown_constraints();
    if (m_viewport == nullptr || con < 0 || con >= int(cons.size()))
        return;
    if (!m_viewport->zoom_to_box(m_viewport->sketch_constraint_box(con)))
        set_status(StatusKind::Info, wxString::Format(_L("%s has nothing on show to zoom to"), constraint_label(cons[con])));
}

// Delete what the open sketch has selected: the picked geometry, or the selected constraint.
bool DesignPanel::delete_sketch_selection()
{
    if (m_viewport == nullptr)
        return false;
    const int con = m_viewport->selected_sketch_constraint();
    if (con >= 0) {
        delete_constraint(con);
        return true;
    }
    return m_viewport->delete_selected_sketch_entities();
}

// Drop constraint `idx`, re-solve the feature, and refresh viewport + list + DoF.
void DesignPanel::delete_constraint(int idx)
{
    // Live session: the constraint lives in the sketch tool, not in any feature. Removing it
    // re-solves and fires on_constraints_changed, which rebuilds these rows — so this branch
    // deliberately does NOT call rebuild_constraint_list() itself (it would run twice). A row's ✗
    // calls this after its click has finished, so either rebuild may destroy that button.
    if (live_constraint_scope()) {
        if (!m_viewport->remove_sketch_constraint(idx))
            return;
        set_status(StatusKind::Info, _L("Constraint deleted"));
        return;
    }
    if (m_constrain_feat < 0 || m_constrain_feat >= int(m_doc.features.size()) || !m_viewport)
        return;
    CadFeature& feat = m_doc.features[m_constrain_feat];
    if (idx < 0 || idx >= int(feat.entity_constraints.size()))
        return;
    m_doc.checkpoint();   // undo boundary: deleting a constraint
    CadFeature next = feat;
    for (int i = 0; i < int(next.entity_constraints.size()); ++i) next.entity_constraints[i].origin = i;
    next.entity_constraints.erase(next.entity_constraints.begin() + idx);
    CadDocument::carry_dimensions(feat, next);
    feat = std::move(next);
    // Re-solve the remaining system (deleting a constraint can only free DoF, so it
    // cannot fail for over-constraint; ignore the bool and refresh either way).
    m_doc.solve_sketch_feature(m_constrain_feat);
    m_doc.recompute();
    sync_recipe_to_model();       // the removal is part of the recipe
    update_undo_redo_buttons();
    m_viewport->update_constrain_entities(m_doc.features[m_constrain_feat].entities);
    if (!m_doc.display_mesh.its.indices.empty())
        feed_bodies();
    set_status(StatusKind::Info, _L("Constraint deleted"));
    refresh_constrain_dof();
    rebuild_constraint_list();
}

void DesignPanel::apply_edit_op(EditOp op)
{
    if (m_constrain_feat < 0 || m_constrain_feat >= int(m_doc.features.size()) || !m_viewport ||
        !m_viewport->is_constraining_entities()) {
        set_status(StatusKind::Error, _L("Press Constrain on a sketch first"));
        return;
    }
    auto fail = [this](const wxString& msg) {
        set_status(StatusKind::Error, msg);
    };

    int e0 = -1, e1 = -1;
    m_viewport->selected_constrain_entities(e0, e1);
    CadFeature& feat = m_doc.features[m_constrain_feat];
    const int n = int(feat.entities.size());
    if (e0 < 0 || e0 >= n) { fail(_L("Pick an entity first")); return; }
    using Type = SketchEntity::Type;

    switch (op) {
    case EditOp::Mirror: {
        if (e1 < 0 || e1 >= n) { fail(_L("Pick the entity, then a mirror-axis line")); return; }
        const SketchEntity& axis = feat.entities[e1];
        if (axis.type != Type::Line) { fail(_L("Mirror axis must be a line")); return; }
        auto out = SketchEngine::mirror_entities({ feat.entities[e0] }, axis.p0, axis.p1);
        if (out.empty()) { fail(_L("Mirror produced nothing")); return; }
        const int mi = n;   // index the single mirrored copy lands at (n entities before push)
        for (auto& m : out) feat.entities.push_back(m);

        // C4a: bind the mirror to its source with Symmetric constraints about the
        // axis, so the pair stays mirror-symmetric under later solves and drags.
        // mirror_entities preserves P0/P1/Center ordering, so the constraints are
        // satisfied by construction; if the solver still rejects them (degenerate
        // axis, redundancy) keep the geometry and drop only the binding.
        {
            using R  = SketchPointRole;
            using CT = SketchConstraintType;
            const std::vector<SketchEntity> saved_ents = feat.entities;
            const size_t cons_before = feat.entity_constraints.size();
            SketchEntityConstraintDef d; d.type = CT::Symmetric; d.ea = e0; d.eb = mi; d.ec = e1;
            const Type st = feat.entities[e0].type;
            if (st == Type::Line) {
                d.ra = R::P0; d.rb = R::P0; feat.entity_constraints.push_back(d);
                d.ra = R::P1; d.rb = R::P1; feat.entity_constraints.push_back(d);
            } else if (st == Type::Arc || st == Type::Circle) {
                d.ra = R::Center; d.rb = R::Center; feat.entity_constraints.push_back(d);
            } else if (st == Type::Point) {
                d.ra = R::P0; d.rb = R::P0; feat.entity_constraints.push_back(d);
            }
            if (feat.entity_constraints.size() != cons_before &&
                !m_doc.solve_sketch_feature(m_constrain_feat)) {
                feat.entity_constraints.resize(cons_before);
                feat.entities = saved_ents;
            }
        }
        break;
    }
    case EditOp::Offset: {
        const int a = e0;
        request_value(_L("Offset distance (+left / -right of direction)"), 1.0, -100000.0, 100000.0,
            [this, a](double d) {
                CadFeature& f = m_doc.features[m_constrain_feat];
                if (a >= int(f.entities.size())) return;
                auto out = SketchEngine::offset_entities({ f.entities[a] }, d);
                if (out.empty()) {
                    set_status(StatusKind::Error, _L("Offset collapsed the entity")); return;
                }
                const int ni = int(f.entities.size());   // offset copy lands here
                for (auto& o : out) f.entities.push_back(o);

                // C4c: bind the offset copy to its source. Offset only ADDS geometry
                // (the source is untouched), so unlike trim/fillet there are no stale
                // constraints to drop — just glue the pair. A line offset stays
                // Parallel to its source; an arc/circle offset stays Concentric (same
                // centre). Single constraint, so no degradation ladder; solve and roll
                // the binding back if the solver rejects it (keep the geometry).
                {
                    using CT = SketchConstraintType;
                    const Type st = f.entities[a].type;
                    SketchEntityConstraintDef d2; d2.ea = a; d2.eb = ni;
                    bool emit = true;
                    if (st == Type::Line)                              d2.type = CT::Parallel;
                    else if (st == Type::Arc || st == Type::Circle)    d2.type = CT::Concentric;
                    else                                               emit = false;
                    if (emit) {
                        const size_t cbefore = f.entity_constraints.size();
                        f.entity_constraints.push_back(d2);
                        if (!m_doc.solve_sketch_feature(m_constrain_feat))
                            f.entity_constraints.resize(cbefore);
                    }
                }
                after_edit_op();
            });
        return;   // deferred: edit runs on Confirm
    }
    case EditOp::Fillet: {
        if (e1 < 0 || e1 >= n) { fail(_L("Pick two lines to fillet")); return; }
        if (feat.entities[e0].type != Type::Line || feat.entities[e1].type != Type::Line) {
            fail(_L("Fillet needs two lines")); return;
        }
        const int a = e0, b = e1;
        request_value(_L("Fillet radius"), 1.0, 0.001, 100000.0, [this, a, b](double r) {
            CadFeature& f = m_doc.features[m_constrain_feat];
            if (a >= int(f.entities.size()) || b >= int(f.entities.size())) return;
            SketchEntity a_out, b_out, arc_out;
            if (!SketchEngine::fillet_lines(f.entities[a], f.entities[b], r, a_out, b_out, arc_out)) {
                set_status(StatusKind::Error, _L("Fillet failed (parallel lines or radius too large)")); return;
            }
            f.entities[a] = a_out;
            f.entities[b] = b_out;
            const int arc = int(f.entities.size());
            f.entities.push_back(arc_out);

            // C4b: glue the fillet arc to the two trimmed lines so it survives a
            // re-solve instead of floating free. arc.p0 sits on line a's moved
            // endpoint, arc.p1 on line b's; recover the exact endpoint roles by
            // nearest match, then emit Coincident (essential — keeps the corner
            // joined) + Tangent (smoothness). The full set can be redundant for the
            // arc, so try it first and drop tangents progressively until the solver
            // accepts it; the Coincident pins survive even if tangency is rejected.
            {
                using R  = SketchPointRole;
                using CT = SketchConstraintType;
                auto role_near = [](const SketchEntity& ln, const Vec2d& p) -> R {
                    return ((ln.p0 - p).squaredNorm() <= (ln.p1 - p).squaredNorm()) ? R::P0 : R::P1;
                };
                const R ra = role_near(f.entities[a], arc_out.p0);
                const R rb = role_near(f.entities[b], arc_out.p1);

                // Fillet trims both lines back from the shared corner, so any
                // constraint anchored to a trimmed endpoint is now stale: the corner
                // Coincident that joined (a,ra)·(b,rb), and each line's own length
                // Distance (its length just changed). Drop them before re-binding —
                // leaving them would fight the new arc geometry and reject every
                // binding below.
                auto refs = [](const SketchEntityConstraintDef& d, int e, R r) {
                    return (d.ea == e && d.ra == r) || (d.eb == e && d.rb == r);
                };
                auto self_len = [](const SketchEntityConstraintDef& d, int e) {
                    return d.type == CT::Distance && d.ea == e && d.eb == e;
                };
                auto& cs = f.entity_constraints;
                cs.erase(std::remove_if(cs.begin(), cs.end(),
                    [&](const SketchEntityConstraintDef& d) {
                        return (d.type == CT::Coincident && refs(d, a, ra) && refs(d, b, rb))
                            || self_len(d, a) || self_len(d, b);
                    }), cs.end());

                auto coin = [&](R arc_role, int ln, R ln_role) {
                    SketchEntityConstraintDef d; d.type = CT::Coincident;
                    d.ea = arc; d.ra = arc_role; d.eb = ln; d.rb = ln_role; return d;
                };
                auto tang = [&](int ln) {
                    SketchEntityConstraintDef d; d.type = CT::Tangent; d.ea = arc; d.eb = ln; return d;
                };
                const std::vector<std::vector<SketchEntityConstraintDef>> ladder = {
                    { coin(R::P0, a, ra), coin(R::P1, b, rb), tang(a), tang(b) },
                    { coin(R::P0, a, ra), coin(R::P1, b, rb), tang(a) },
                    { coin(R::P0, a, ra), coin(R::P1, b, rb) },
                };
                const std::vector<SketchEntity> saved = f.entities;
                const size_t cbefore = f.entity_constraints.size();
                for (const auto& set : ladder) {
                    for (const auto& d : set) f.entity_constraints.push_back(d);
                    if (m_doc.solve_sketch_feature(m_constrain_feat)) break;   // accepted
                    f.entity_constraints.resize(cbefore);
                    f.entities = saved;
                }
            }
            after_edit_op();
        });
        return;   // deferred: edit runs on Confirm
    }

    case EditOp::Chamfer: {
        if (e1 < 0 || e1 >= n) { fail(_L("Pick two lines to chamfer")); return; }
        if (feat.entities[e0].type != Type::Line || feat.entities[e1].type != Type::Line) {
            fail(_L("Chamfer needs two lines")); return;
        }
        const int a = e0, b = e1;
        request_value(_L("Chamfer distance"), 1.0, 0.001, 100000.0, [this, a, b](double d) {
            CadFeature& f = m_doc.features[m_constrain_feat];
            if (a >= int(f.entities.size()) || b >= int(f.entities.size())) return;
            SketchEntity a_out, b_out, seg_out;
            if (!SketchEngine::chamfer_lines(f.entities[a], f.entities[b], d, a_out, b_out, seg_out)) {
                set_status(StatusKind::Error, _L("Chamfer failed (parallel lines or distance too large)")); return;
            }
            f.entities[a] = a_out;
            f.entities[b] = b_out;
            const int seg = int(f.entities.size());
            f.entities.push_back(seg_out);

            // C4.6: like fillet, chamfer trims both lines back from the shared corner
            // and inserts a connecting segment. MUTATING op: drop the stale corner
            // Coincident that joined the two trimmed endpoints and each line's own
            // length Distance (lengths just changed), then pin the new segment's ends
            // onto the trimmed line endpoints with Coincident so it survives re-solve.
            {
                using R  = SketchPointRole;
                using CT = SketchConstraintType;
                auto role_near = [](const SketchEntity& ln, const Vec2d& p) -> R {
                    return ((ln.p0 - p).squaredNorm() <= (ln.p1 - p).squaredNorm()) ? R::P0 : R::P1;
                };
                const R ra = role_near(f.entities[a], seg_out.p0);
                const R rb = role_near(f.entities[b], seg_out.p1);

                auto refs = [](const SketchEntityConstraintDef& dd, int e, R r) {
                    return (dd.ea == e && dd.ra == r) || (dd.eb == e && dd.rb == r);
                };
                auto self_len = [](const SketchEntityConstraintDef& dd, int e) {
                    return dd.type == CT::Distance && dd.ea == e && dd.eb == e;
                };
                auto& cs = f.entity_constraints;
                cs.erase(std::remove_if(cs.begin(), cs.end(),
                    [&](const SketchEntityConstraintDef& dd) {
                        return (dd.type == CT::Coincident && refs(dd, a, ra) && refs(dd, b, rb))
                            || self_len(dd, a) || self_len(dd, b);
                    }), cs.end());

                auto coin = [&](R seg_role, int ln, R ln_role) {
                    SketchEntityConstraintDef dd; dd.type = CT::Coincident;
                    dd.ea = seg; dd.ra = seg_role; dd.eb = ln; dd.rb = ln_role; return dd;
                };
                const std::vector<SketchEntity> saved = f.entities;
                const size_t cbefore = f.entity_constraints.size();
                f.entity_constraints.push_back(coin(R::P0, a, ra));
                f.entity_constraints.push_back(coin(R::P1, b, rb));
                if (!m_doc.solve_sketch_feature(m_constrain_feat)) {
                    f.entity_constraints.resize(cbefore);   // keep geometry, drop pins
                    f.entities = saved;
                }
            }
            after_edit_op();
        });
        return;   // deferred: edit runs on Confirm
    }

    case EditOp::Trim:
    case EditOp::Extend: {
        // Trim accepts Line/Arc/Circle subjects; Extend accepts Line/Arc (a Circle
        // is already closed, so there is nothing to extend).
        const Type st = feat.entities[e0].type;
        const bool subject_ok = (op == EditOp::Trim)
            ? (st == Type::Line || st == Type::Arc || st == Type::Circle)
            : (st == Type::Line || st == Type::Arc);
        if (!subject_ok) {
            fail(op == EditOp::Trim ? _L("Trim works on lines, arcs and circles")
                                    : _L("Extend works on lines and arcs"));
            return;
        }
        Vec2d pick;
        if (!m_viewport->pick0_point(pick)) { fail(_L("Pick the edge to trim/extend")); return; }
        std::vector<SketchEntity> others;
        others.reserve(n > 0 ? n - 1 : 0);
        for (int i = 0; i < n; ++i)
            if (i != e0) others.push_back(feat.entities[i]);
        const SketchEntity before = feat.entities[e0];   // C4.1: detect the moved endpoint
        const bool ok = (op == EditOp::Trim)
            ? SketchEngine::trim_entity(feat.entities[e0], others, pick)
            : SketchEngine::extend_entity(feat.entities[e0], others, pick);
        if (!ok) { fail(op == EditOp::Trim ? _L("Nothing to trim at the pick")
                                           : _L("No edge to extend to")); return; }

        // C4.1: trim/extend slides ONE endpoint of the subject along its own
        // direction (line) or sweep (arc). That (a) kills the subject's
        // self-length Distance dim and (b) detaches the moved endpoint from any
        // corner Coincident/PointOn* it used to hold. Drop both stale classes,
        // then re-anchor the moved endpoint onto the entity it now lands on with a
        // PointOnObject (the bridge picks PT_ON_LINE / PT_ON_CIRCLE). A Circle
        // subject restructures into an Arc (both endpoints new) — skip the
        // re-anchor there; its self constraints (Radius/Concentric) survive, so
        // there is nothing stale to drop either.
        if (st == Type::Line || st == Type::Arc) {
            using R  = SketchPointRole;
            using CT = SketchConstraintType;
            const SketchEntity& aft = feat.entities[e0];
            R     moved = R::P0;
            Vec2d P;
            if (st == Type::Line) {
                const bool p0_moved = (before.p0 - aft.p0).squaredNorm()
                                    > (before.p1 - aft.p1).squaredNorm();
                moved = p0_moved ? R::P0 : R::P1;
                P     = p0_moved ? aft.p0 : aft.p1;
            } else {
                const bool start_moved = std::abs(before.start_angle - aft.start_angle)
                                       > std::abs(before.end_angle - aft.end_angle);
                moved = start_moved ? R::P0 : R::P1;
                const double ang = start_moved ? aft.start_angle : aft.end_angle;
                P = aft.center + aft.radius * Vec2d(std::cos(ang), std::sin(ang));
            }

            // Drop stale: subject self-length Distance + any Coincident/PointOn*
            // pinning the moved endpoint to its old corner.
            auto refs = [&](const SketchEntityConstraintDef& d, R r) {
                return (d.ea == e0 && d.ra == r) || (d.eb == e0 && d.rb == r);
            };
            auto& cs = feat.entity_constraints;
            cs.erase(std::remove_if(cs.begin(), cs.end(),
                [&](const SketchEntityConstraintDef& d) {
                    if (d.type == CT::Distance && d.ea == e0 && d.eb == e0) return true;
                    return (d.type == CT::Coincident || d.type == CT::PointOnLine
                         || d.type == CT::PointOnObject) && refs(d, moved);
                }), cs.end());

            // Find which other entity the moved endpoint now lies on (Line/Circle
            // cutters only — PT_ON_* needs a line or circle primitive).
            int cutter = -1;
            const double tol = 1e-5;
            for (int i = 0; i < int(feat.entities.size()); ++i) {
                if (i == e0) continue;
                const SketchEntity& o = feat.entities[i];
                if (o.type == Type::Line) {
                    Vec2d dv = o.p1 - o.p0;
                    const double L2 = dv.dot(dv);
                    if (L2 < 1e-18) continue;
                    const double t = (P - o.p0).dot(dv) / L2;
                    if (t < -1e-6 || t > 1.0 + 1e-6) continue;
                    if ((o.p0 + t * dv - P).norm() < tol) { cutter = i; break; }
                } else if (o.type == Type::Circle) {
                    if (std::abs((P - o.center).norm() - o.radius) < tol) { cutter = i; break; }
                }
            }

            // Re-anchor with PointOnObject; keep geometry + the stale-drop even if
            // the solver rejects the new (possibly redundant) binding.
            if (cutter >= 0) {
                const size_t cbefore = feat.entity_constraints.size();
                SketchEntityConstraintDef d; d.type = CT::PointOnObject;
                d.ea = e0; d.ra = moved; d.eb = cutter;
                feat.entity_constraints.push_back(d);
                if (!m_doc.solve_sketch_feature(m_constrain_feat))
                    feat.entity_constraints.resize(cbefore);
            }
        }
        break;
    }
    case EditOp::Array: {
        // C4.4 linear array. Additive op (originals untouched, copies appended) ->
        // no stale constraints to drop. Collect count, then spacing; the array runs
        // along the subject line's own direction (or +X for non-lines). Copies are
        // pure translates, so for lines they are Parallel + EqualLength to the
        // source by construction -> bind each copy to the source in a star web; for
        // arc/circle subjects the translate preserves radius (but not the centre),
        // so the web is a per-copy Radius dimension instead (see below).
        const int a = e0;
        request_value(_L("Array count (incl. original)"), 3.0, 2.0, 200.0,
            [this, a](double cnt_d) {
                const int count = std::max(2, int(cnt_d + 0.5));
                request_value(_L("Spacing (mm)"), 20.0, -100000.0, 100000.0,
                    [this, a, count](double sp) {
                        CadFeature& f = m_doc.features[m_constrain_feat];
                        if (a >= int(f.entities.size())) return;
                        using Type = SketchEntity::Type;
                        // Snapshot everything we need from the source BEFORE pushing the
                        // copies: push_back can reallocate f.entities and dangle any
                        // reference into it. Copy the subject by value.
                        const SketchEntity src = f.entities[a];
                        const Type src_type = src.type;
                        // Default direction: perpendicular to a line (so copies stack
                        // into a visible, non-overlapping parallel pattern rather than
                        // extending collinearly); +X for non-line subjects.
                        Vec2d dir(1.0, 0.0);
                        if (src_type == Type::Line) {
                            const Vec2d t = src.p1 - src.p0;
                            if (t.norm() > 1e-9) {
                                const Vec2d u = t.normalized();
                                dir = Vec2d(-u.y(), u.x());
                            }
                        }
                        auto copies = SketchEngine::array_entities(
                            { src }, count, sp * dir, 0.0, Vec2d(0, 0));
                        if (copies.empty()) {
                            set_status(StatusKind::Error, _L("Array produced nothing")); return;
                        }
                        const int base = int(f.entities.size());   // first copy index
                        for (auto& c : copies) f.entities.push_back(c);

                        if (src_type == Type::Line) {
                            using CT = SketchConstraintType;
                            // Bind every copy to the source in a star web. Emit the
                            // WHOLE web before solving (a per-constraint solve would run
                            // while later copies are still unconstrained, which the
                            // solver rejects), then degrade as a set: try Parallel +
                            // EqualLength, fall back to Parallel only (EqualLength can be
                            // rank-deficient on exact congruent copies), then to bare
                            // geometry. Keep the geometry regardless.
                            const size_t cb = f.entity_constraints.size();
                            auto build_web = [&](bool with_equal) {
                                f.entity_constraints.resize(cb);
                                for (int k = 0; k < int(copies.size()); ++k) {
                                    SketchEntityConstraintDef dp; dp.type = CT::Parallel;
                                    dp.ea = a; dp.eb = base + k;
                                    f.entity_constraints.push_back(dp);
                                    if (with_equal) {
                                        SketchEntityConstraintDef de; de.type = CT::EqualLength;
                                        de.ea = a; de.eb = base + k;
                                        f.entity_constraints.push_back(de);
                                    }
                                }
                            };
                            build_web(true);
                            if (!m_doc.solve_sketch_feature(m_constrain_feat)) {
                                build_web(false);
                                if (!m_doc.solve_sketch_feature(m_constrain_feat))
                                    f.entity_constraints.resize(cb);
                            }
                        } else if (src_type == Type::Arc || src_type == Type::Circle) {
                            // Curved subject: translation preserves the radius but
                            // marches the centres apart, so the copies are NOT
                            // concentric. There is no EQUAL_RADIUS in the constraint
                            // enum, so pin each copy's radius to the source value with
                            // a per-copy Radius dimension (keeps the array equal-radius
                            // and documents intent, mirroring the line web). Solve and
                            // roll the whole web back if the solver rejects it.
                            using CT = SketchConstraintType;
                            const size_t cb = f.entity_constraints.size();
                            for (int k = 0; k < int(copies.size()); ++k) {
                                SketchEntityConstraintDef dr; dr.type = CT::Radius;
                                dr.ea = base + k; dr.value = src.radius;
                                f.entity_constraints.push_back(dr);
                            }
                            if (!m_doc.solve_sketch_feature(m_constrain_feat))
                                f.entity_constraints.resize(cb);
                        }
                        after_edit_op();
                    });
            });
        return;   // deferred: edit runs on the two Confirms
    }
    case EditOp::Move: {
        // C4.5 Transform (move). MUTATING op: the subject is translated in place
        // (kernel transform_entities with angle=0, scale=1). Pure translation
        // PRESERVES orientation and length, so intrinsic + orientation constraints
        // survive (Horizontal/Vertical/Parallel/Perpendicular/EqualLength/Angle,
        // self-length Distance, Radius/Diameter); it BREAKS position-coupling ones
        // (Coincident/PointOn*/Concentric/Symmetric/Midpoint/Fix/LockX/LockY, and
        // any Distance tying the subject to a *different* entity). Per the governing
        // P4 insight, drop those before re-solving — otherwise the solver drags the
        // subject straight back to satisfy them and the move never sticks.
        const int a = e0;
        request_value(_L("Move dX (mm)"), 20.0, -100000.0, 100000.0,
            [this, a](double dx) {
                request_value(_L("Move dY (mm)"), 0.0, -100000.0, 100000.0,
                    [this, a, dx](double dy) {
                        CadFeature& f = m_doc.features[m_constrain_feat];
                        if (a >= int(f.entities.size())) return;
                        auto out = SketchEngine::transform_entities(
                            { f.entities[a] }, Vec2d(dx, dy), 0.0, 1.0, Vec2d(0, 0));
                        if (out.empty()) {
                            set_status(StatusKind::Error, _L("Move produced nothing")); return;
                        }
                        f.entities[a] = out[0];

                        using CT = SketchConstraintType;
                        auto refs_a = [&](const SketchEntityConstraintDef& d) {
                            return d.ea == a || d.eb == a || d.ec == a;
                        };
                        auto& cs = f.entity_constraints;
                        cs.erase(std::remove_if(cs.begin(), cs.end(),
                            [&](const SketchEntityConstraintDef& d) {
                                if (!refs_a(d)) return false;
                                switch (d.type) {
                                case CT::Coincident: case CT::PointOnLine: case CT::PointOnObject:
                                case CT::Concentric: case CT::Symmetric:   case CT::Midpoint:
                                case CT::Fix:        case CT::LockX:        case CT::LockY:
                                    return true;   // position-coupling: broken by translation
                                case CT::Distance:
                                    // self-length (ea==eb==a) survives translation; a
                                    // distance to a *different* entity does not.
                                    return !(d.ea == a && d.eb == a);
                                default:
                                    return false;  // orientation/length: preserved
                                }
                            }), cs.end());

                        // The surviving constraints are satisfied by construction
                        // (translation preserves them); re-solve to fold the new
                        // position in, keep the geometry even if the solver balks.
                        m_doc.solve_sketch_feature(m_constrain_feat);
                        after_edit_op();
                    });
            });
        return;   // deferred: edit runs on the two Confirms
    }
    case EditOp::Rotate: {
        // C4.5b Transform (rotate-in-place about the subject centroid). MUTATING op.
        // Rotation PRESERVES intrinsic size (length/radius) but changes the subject's
        // ORIENTATION and the POSITION of its points. So only the size constraints
        // survive (EqualLength/Radius/Diameter + self-length Distance); every
        // position- or orientation-coupling constraint is broken and must be dropped
        // before re-solving, otherwise the solver spins the subject back to satisfy
        // them and the rotation never sticks (governing P4 insight).
        const int a = e0;
        request_value(_L("Rotate angle (deg)"), 45.0, -360.0, 360.0,
            [this, a](double deg) {
                CadFeature& f = m_doc.features[m_constrain_feat];
                if (a >= int(f.entities.size())) return;
                auto centroid_of = [](const SketchEntity& e) -> Vec2d {
                    using T = SketchEntity::Type;
                    switch (e.type) {
                    case T::Line:    return 0.5 * (e.p0 + e.p1);
                    case T::Arc: case T::Circle: case T::Ellipse: case T::EllipseArc:
                                     return e.center;
                    case T::BSpline:
                        if (!e.ctrl.empty()) {
                            Vec2d s(0, 0); for (auto& p : e.ctrl) s += p;
                            return s / double(e.ctrl.size());
                        }
                        return 0.5 * (e.p0 + e.p1);
                    default:         return e.p0;   // Point
                    }
                };
                const Vec2d piv = centroid_of(f.entities[a]);
                auto out = SketchEngine::transform_entities(
                    { f.entities[a] }, Vec2d(0, 0), deg * M_PI / 180.0, 1.0, piv);
                if (out.empty()) {
                    set_status(StatusKind::Error, _L("Rotate produced nothing")); return;
                }
                f.entities[a] = out[0];

                using CT = SketchConstraintType;
                auto refs_a = [&](const SketchEntityConstraintDef& d) {
                    return d.ea == a || d.eb == a || d.ec == a;
                };
                auto& cs = f.entity_constraints;
                cs.erase(std::remove_if(cs.begin(), cs.end(),
                    [&](const SketchEntityConstraintDef& d) {
                        if (!refs_a(d)) return false;
                        switch (d.type) {
                        case CT::EqualLength: case CT::Radius: case CT::Diameter:
                            return false;   // intrinsic size: preserved by rotation
                        case CT::Distance:
                            return !(d.ea == a && d.eb == a);   // self-length survives
                        default:
                            return true;    // position/orientation-coupling: broken
                        }
                    }), cs.end());

                m_doc.solve_sketch_feature(m_constrain_feat);
                after_edit_op();
            });
        return;   // deferred: edit runs on Confirm
    }
    case EditOp::Scale: {
        // C4.5c Transform (uniform scale-in-place about the subject centroid). MUTATING
        // op. Uniform scaling PRESERVES orientation and angles (Horizontal/Vertical/
        // Parallel/Perpendicular/Angle survive) but changes SIZE and point POSITIONS:
        // drop every size constraint (Radius/Diameter/EqualLength/any Distance) and
        // every position-coupling constraint before re-solving, else the solver
        // rescales the subject back to satisfy them.
        const int a = e0;
        request_value(_L("Scale factor"), 2.0, 0.01, 1000.0,
            [this, a](double sf) {
                CadFeature& f = m_doc.features[m_constrain_feat];
                if (a >= int(f.entities.size())) return;
                auto centroid_of = [](const SketchEntity& e) -> Vec2d {
                    using T = SketchEntity::Type;
                    switch (e.type) {
                    case T::Line:    return 0.5 * (e.p0 + e.p1);
                    case T::Arc: case T::Circle: case T::Ellipse: case T::EllipseArc:
                                     return e.center;
                    case T::BSpline:
                        if (!e.ctrl.empty()) {
                            Vec2d s(0, 0); for (auto& p : e.ctrl) s += p;
                            return s / double(e.ctrl.size());
                        }
                        return 0.5 * (e.p0 + e.p1);
                    default:         return e.p0;   // Point
                    }
                };
                const Vec2d piv = centroid_of(f.entities[a]);
                auto out = SketchEngine::transform_entities(
                    { f.entities[a] }, Vec2d(0, 0), 0.0, sf, piv);
                if (out.empty()) {
                    set_status(StatusKind::Error, _L("Scale produced nothing")); return;
                }
                f.entities[a] = out[0];

                using CT = SketchConstraintType;
                auto refs_a = [&](const SketchEntityConstraintDef& d) {
                    return d.ea == a || d.eb == a || d.ec == a;
                };
                auto& cs = f.entity_constraints;
                cs.erase(std::remove_if(cs.begin(), cs.end(),
                    [&](const SketchEntityConstraintDef& d) {
                        if (!refs_a(d)) return false;
                        switch (d.type) {
                        case CT::Horizontal: case CT::Vertical: case CT::Parallel:
                        case CT::Perpendicular: case CT::Angle:
                            return false;   // orientation/angle: preserved by uniform scale
                        default:
                            return true;    // size + position-coupling: broken
                        }
                    }), cs.end());

                m_doc.solve_sketch_feature(m_constrain_feat);
                after_edit_op();
            });
        return;   // deferred: edit runs on Confirm
    }
    case EditOp::PolarArray: {
        // Polar array about the subject centroid. ADDITIVE op (originals untouched,
        // count-1 rotated copies appended) -> no stale constraints to drop. Copies
        // are rigid rotations of the source, so they preserve LENGTH but NOT
        // orientation: bind each copy to the source with EqualLength only (Parallel
        // does NOT hold under rotation, unlike the linear-array web). Arc/circle
        // subjects rotate about their own centre, so their copies stay Concentric +
        // equal-radius instead (see below). Dialogs: count
        // then total sweep; angle_step = sweep/count spreads them evenly (last copy
        // lands just shy of the original on a full 360).
        const int a = e0;
        request_value(_L("Polar count (incl. original)"), 6.0, 2.0, 200.0,
            [this, a](double cnt_d) {
                const int count = std::max(2, int(cnt_d + 0.5));
                request_value(_L("Total sweep (deg)"), 360.0, -360.0, 360.0,
                    [this, a, count](double sweep_deg) {
                        CadFeature& f = m_doc.features[m_constrain_feat];
                        if (a >= int(f.entities.size())) return;
                        using Type = SketchEntity::Type;
                        // Snapshot the subject by value BEFORE pushing copies: push_back
                        // can reallocate f.entities and dangle a reference into it.
                        const SketchEntity src = f.entities[a];
                        const Type src_type = src.type;
                        auto centroid_of = [](const SketchEntity& e) -> Vec2d {
                            using T = SketchEntity::Type;
                            switch (e.type) {
                            case T::Line:    return 0.5 * (e.p0 + e.p1);
                            case T::Arc: case T::Circle: case T::Ellipse: case T::EllipseArc:
                                             return e.center;
                            case T::BSpline:
                                if (!e.ctrl.empty()) {
                                    Vec2d s(0, 0); for (auto& p : e.ctrl) s += p;
                                    return s / double(e.ctrl.size());
                                }
                                return 0.5 * (e.p0 + e.p1);
                            default:         return e.p0;   // Point
                            }
                        };
                        const Vec2d  piv        = centroid_of(src);
                        const double angle_step = (sweep_deg * M_PI / 180.0) / double(count);
                        auto copies = SketchEngine::array_entities(
                            { src }, count, Vec2d(0, 0), angle_step, piv);
                        if (copies.empty()) {
                            set_status(StatusKind::Error, _L("Polar array produced nothing")); return;
                        }
                        const int base = int(f.entities.size());   // first copy index
                        for (auto& c : copies) f.entities.push_back(c);

                        if (src_type == Type::Line) {
                            using CT = SketchConstraintType;
                            // Rotational web: each copy is EqualLength to the source
                            // (rotation preserves length; orientation differs so NO
                            // Parallel). Emit the whole web before solving, then fall
                            // back to bare geometry if it is rank-deficient.
                            const size_t cb = f.entity_constraints.size();
                            for (int k = 0; k < int(copies.size()); ++k) {
                                SketchEntityConstraintDef de; de.type = CT::EqualLength;
                                de.ea = a; de.eb = base + k;
                                f.entity_constraints.push_back(de);
                            }
                            if (!m_doc.solve_sketch_feature(m_constrain_feat))
                                f.entity_constraints.resize(cb);
                        } else if (src_type == Type::Arc || src_type == Type::Circle) {
                            // Curved subject: the polar pivot is the subject centroid,
                            // which for an arc/circle IS its own centre. Rotating about
                            // that centre keeps every copy CONCENTRIC with the source and
                            // at the same radius (only the angular position shifts). Bind
                            // each copy with Concentric + a per-copy Radius dimension;
                            // degrade to Radius-only, then to bare geometry, keeping the
                            // geometry regardless.
                            using CT = SketchConstraintType;
                            const size_t cb = f.entity_constraints.size();
                            auto build_web = [&](bool with_concentric) {
                                f.entity_constraints.resize(cb);
                                for (int k = 0; k < int(copies.size()); ++k) {
                                    if (with_concentric) {
                                        SketchEntityConstraintDef dc; dc.type = CT::Concentric;
                                        dc.ea = a; dc.eb = base + k;
                                        f.entity_constraints.push_back(dc);
                                    }
                                    SketchEntityConstraintDef dr; dr.type = CT::Radius;
                                    dr.ea = base + k; dr.value = src.radius;
                                    f.entity_constraints.push_back(dr);
                                }
                            };
                            build_web(true);
                            if (!m_doc.solve_sketch_feature(m_constrain_feat)) {
                                build_web(false);
                                if (!m_doc.solve_sketch_feature(m_constrain_feat))
                                    f.entity_constraints.resize(cb);
                            }
                        }
                        after_edit_op();
                    });
            });
        return;   // deferred: edit runs on the two Confirms
    }
    }

    after_edit_op();
}

void DesignPanel::after_edit_op()
{
    if (m_constrain_feat < 0 || m_constrain_feat >= int(m_doc.features.size()) || !m_viewport)
        return;
    m_doc.recompute();
    m_viewport->select_sketch_constraint(-1);   // entity indices may have shifted
    m_viewport->update_constrain_entities(m_doc.features[m_constrain_feat].entities);
    // Refresh the committed-sketch overlay too: it caches the entity list at
    // constrain-entry, so a relocating edit (Move/Trim/Extend) would otherwise
    // leave a stale ghost of the pre-edit geometry beside the new position.
    sync_sketch_display();
    if (!m_doc.display_mesh.its.indices.empty())
        feed_bodies();
    set_status(StatusKind::Info, _L("Applied edit"));
    refresh_constrain_dof();
    rebuild_constraint_list();
}

void DesignPanel::request_value(const wxString& label, double def, double mn, double mx,
                                std::function<void(double)> cont,
                                std::function<void()> on_cancel)
{
    m_value_cont = std::move(cont);
    m_value_cancel = std::move(on_cancel);
    m_value_min = mn;
    m_value_max = mx;
    m_value_label->SetLabel(label);
    m_value_input->ChangeValue(en_format(def));   // '.' decimals, no EVT_TEXT feedback
    m_box_value->Show(true);
    update_cards_frame(); m_form->Layout();
    m_form->FitInside();
    m_value_input->SetFocus();
    m_value_input->SetSelection(-1, -1);   // select all so typing replaces the value
    // TRN Design tab status; %s is the value being asked for, such as "Fillet radius".
    set_status(StatusKind::Info, wxString::Format(_L("%s — type a value, press Enter (or Confirm)"), label));
}

bool DesignPanel::confirm_value()
{
    if (!m_value_cont) { cancel_value(); return false; }
    double v = 0.0;
    if (!en_parse(m_value_input->GetValue(), v)) { m_value_input->SetFocus(); return false; }
    v = std::min(std::max(v, m_value_min), m_value_max);   // clamp to range
    auto cont = m_value_cont;            // copy, then clear before running so a
    m_value_cont = nullptr;              // re-entrant request_value can re-arm cleanly
    m_value_cancel = nullptr;            // confirmed: drop the cancel action
    m_box_value->Show(false);
    update_cards_frame(); m_form->Layout();
    m_form->FitInside();
    cont(v);                            // run the deferred constraint / edit-op apply
    return true;
}

void DesignPanel::cancel_value()
{
    const bool was_open = (m_value_cont != nullptr);
    m_value_cont = nullptr;
    auto on_cancel = m_value_cancel;     // copy, clear, then run (re-entrancy safe)
    m_value_cancel = nullptr;
    if (m_box_value)
    m_box_value->Show(false);
    update_cards_frame(); m_form->Layout();
    m_form->FitInside();
    if (was_open) {
        set_status(StatusKind::Info, wxString());
    }
    if (on_cancel)
        on_cancel();                     // e.g. keep a pending line segment as drawn
}

void DesignPanel::apply_constraint(SketchConstraintType type)
{
    // 1. LIVE sketch session: constrain the in-session selection while drawing. The
    // discriminator must exclude BOTH constrain modes — begin_constrain_entities AND
    // begin_constrain both set m_active, so is_sketching() alone is true during a committed
    // Constrain session; without the guards this new path hijacks those and breaks every
    // existing constraint rung. !is_constraining() also covers is_constraining_entities()
    // (both require Mode::Constrain); it is spelled out for the two reasons a reader expects.
    if (m_viewport && m_viewport->is_sketching() &&
        !m_viewport->is_constraining() && !m_viewport->is_constraining_entities()) {
        apply_live_constraint(type);
        return;
    }

    if (m_constrain_feat < 0 || m_constrain_feat >= int(m_doc.features.size()) ||
        m_viewport == nullptr) {
        set_status(StatusKind::Error, _L("Press Constrain on a sketch first"));
        return;
    }

    // 2. Entity sketches (Fase 4.2) route through the entity-constraint path.
    if (m_viewport->is_constraining_entities()) {
        apply_entity_constraint(type);
        return;
    }

    // 3. Legacy profile path.
    if (!m_viewport->is_constraining()) {
        set_status(StatusKind::Error, _L("Press Constrain on a sketch first"));
        return;
    }
    int a = -1, b = -1;
    if (!m_viewport->selected_segment(a, b)) {
        set_status(StatusKind::Error, _L("Pick a segment in the viewport first"));
        return;
    }
    CadFeature& feat = m_doc.features[m_constrain_feat];
    // solve_sketch_feature rewrites profile.points even on failure, so snapshot
    // the geometry to roll back a rejected constraint cleanly.
    const std::vector<Vec2d> saved_pts = feat.profile.points;
    m_doc.checkpoint();   // undo boundary: adding a constraint (profile sketches)
    feat.constraints.push_back(SketchConstraintDef{type, a, b, -1, -1, 0.0});
    if (!m_doc.solve_sketch_feature(m_constrain_feat)) {
        feat.constraints.pop_back();        // reject the non-converging addition
        feat.profile.points = saved_pts;    // and restore the pre-solve geometry
        m_doc.abandon_checkpoint();         // restored: no state change, so no undo step
        set_status(StatusKind::Error, _L("Constraint rejected (over-constrained)"));
        return;
    }
    m_doc.recompute();
    sync_recipe_to_model();
    update_undo_redo_buttons();
    m_viewport->update_constrain_profile(m_doc.features[m_constrain_feat].profile.points);
    if (!m_doc.display_mesh.its.indices.empty())
        feed_bodies();
    set_status(StatusKind::Info, type == SketchConstraintType::Horizontal ? _L("Applied Horizontal")
                                                                : _L("Applied Vertical"));
}

void DesignPanel::reset_edit_state()
{
    m_edit_index = -1;
}

void DesignPanel::end_edit_rollback(bool commit)
{
    if (!m_edit_rolled) return;
    m_edit_rolled = false;
    if (m_doc.rollback_index < 0) return;
    m_doc.rollback_index = -1;
    if (!commit && !recompute_guarded(_L("Rebuilding model…")))
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    if (m_viewport) m_viewport->request_repaint();
}

int DesignPanel::resolve_extrude_sketch() const
{
    int sel = tree_selection();
    if (sel != wxNOT_FOUND && sel < int(m_doc.features.size()) &&
        m_doc.features[sel].type == CadFeatureType::Sketch)
        return sel;
    for (int i = int(m_doc.features.size()) - 1; i >= 0; --i)
        if (m_doc.features[i].type == CadFeatureType::Sketch) return i;
    return -1;
}

void DesignPanel::load_feature_into_dialog(const CadFeature& f)
{
    CAD_EVERY_FEATURE_TYPE_BEGIN
    switch (f.type) {
    case CadFeatureType::Sketch:
        m_shape->SetSelection(f.shape == SketchShape::Circle ? 1 : 0);
        m_width->SetValue(f.width);
        m_height->SetValue(f.height);
        m_radius->SetValue(f.radius);
        break;
    case CadFeatureType::Extrude:
        m_distance->SetValue(f.distance);
        m_mode->SetSelection(static_cast<int>(f.mode)); // New=0,Add=1,Cut=2,Intersect=3
        m_extrude_end->SetSelection(static_cast<int>(f.extrude_end));
        m_distance2->SetValue(f.distance2);
        m_taper->SetValue(f.taper_deg);
        m_flip->SetValue(f.flip);
        m_thin_in->SetValue(f.thin_in);
        m_thin_out->SetValue(f.thin_out);
        m_extrude_sketch_ref = f.sketch_ref;
        m_sel_solid_body = f.target_body;    // preserve which body on re-edit
        if (m_extrude_sketch_ref >= 0 && m_extrude_sketch_ref < int(m_doc.features.size()))
            m_extrude_sketch_label->SetLabel(wxString::Format(_L("Sketch: %s"), wxString::FromUTF8(m_doc.features[m_extrude_sketch_ref].name)));
        break;
    case CadFeatureType::Fillet:
    case CadFeatureType::Chamfer:
        m_dressup_type->SetSelection(f.type == CadFeatureType::Fillet ? 0 : 1);
        m_dressup_size->SetValue(f.dressup_size);
        m_dressup_law->SetSelection(f.dressup_chord ? 2 : f.dressup_size2 >= 0 ? 1 : 0);
        if (f.dressup_size2 >= 0) m_dressup_size2->SetValue(f.dressup_size2);
        m_dressup_law->Enable(f.type == CadFeatureType::Fillet);
        m_dressup_size2->Enable(f.type == CadFeatureType::Fillet && f.dressup_size2 >= 0);
        m_face_group->SetSelection(static_cast<int>(f.face_group));
        m_sel_solid_edges = f.dressup_edge_ids();   // preserve edge-targeting on re-edit
        m_sel_solid_edge  = m_sel_solid_edges.empty() ? -1 : m_sel_solid_edges.back();
        m_sel_solid_body = f.target_body;    // preserve which body on re-edit
        sync_dressup_target();               // and say which of the two the re-edit is targeting
        break;
    case CadFeatureType::Hole:
        m_hole_plane->SetSelection(index_from_plane(f.plane));
        m_hole_diameter->SetValue(f.hole_diameter);
        m_hole_depth->SetValue(f.hole_depth);
        m_hole_through->SetValue(f.hole_through);
        m_hole_x->SetValue(f.hole_x);
        m_hole_y->SetValue(f.hole_y);
        // Re-latch the on-face state FROM THE STORED FEATURE (uif9). m_hole_on_face is
        // only ever cleared by the Hole flyout and by the plane combo, so after any on-face hole
        // it stays true — and a re-edit then drilled on whatever face was latched last, which may
        // be a different face, a different body, or a body since rebuilt. f is the only source
        // guaranteed to describe THIS hole. Not the dropdown row just set above: index_from_plane
        // snaps an arbitrary face plane to the nearest XY/XZ/YZ, so driving the re-edit from the
        // row would MOVE a hole drilled on a slanted or offset face.
        m_hole_on_face    = !is_base_plane(f.plane, m_doc.modeling_origin);
        m_hole_face_plane = f.plane;
        m_hole_face_body  = m_hole_on_face ? f.target_body : -1;
        m_hole_face       = m_hole_on_face ? f.attach_face : -1;
        // The face's (u,v) extent is not serialized, so the gizmo's footprint clamp has nothing
        // to stand on. Unbounded is the honest state; the stale bounds of another face are not.
        m_hole_has_bounds = false;
        if (m_hole_target_label)
            m_hole_target_label->SetLabel(m_hole_on_face
                // No face index survives in the feature, and inventing one would be worse than
                // saying so. "(none — uses Hole plane)" is the one thing that is definitely false.
                ? (f.target_body >= 0 ? wxString::Format(_L("On a face of Body %d"), f.target_body + 1)
                                      : _L("On a stored face"))
                : _L("(none — uses Hole plane)"));
        break;
    case CadFeatureType::Thread:
        m_thread_plane->SetSelection(index_from_plane(f.plane));
        m_thread_radius->SetValue(f.thread_radius * 2.0);   // field = diameter
        m_thread_pitch->SetValue(f.thread_pitch);
        m_thread_height->SetValue(f.thread_height);
        m_thread_depth->SetValue(f.thread_depth);
        m_thread_internal->SetValue(f.thread_internal);
        m_thread_x->SetValue(f.thread_x);
        m_thread_y->SetValue(f.thread_y);
        if (m_thread_std) m_thread_std->SetSelection(0);   // Custom: spins reflect the stored feature
        // Same latch, same failure, same fix as Hole above (uif9).
        m_thread_on_face    = !is_base_plane(f.plane, m_doc.modeling_origin);
        m_thread_face_plane = f.plane;
        m_thread_face_body  = m_thread_on_face ? f.target_body : -1;
        m_thread_face       = m_thread_on_face ? f.attach_face : -1;
        if (m_thread_target_label)
            m_thread_target_label->SetLabel(m_thread_on_face
                ? (f.target_body >= 0 ? wxString::Format(_L("On a face of Body %d"), f.target_body + 1)
                                      : _L("On a stored face"))
                : _L("(none — uses Thread plane)"));
        break;
    case CadFeatureType::Shell:
        m_shell_thickness->SetValue(f.shell_thickness);
        m_sel_solid_face = f.shell_face;
        m_shell_extra = f.shell_faces;
        sync_face_list_labels();
        break;
    case CadFeatureType::Revolve:
        m_revolve_angle->SetValue(f.revolve_angle);
        m_revolve_mode->SetSelection(static_cast<int>(f.mode));
        m_revolve_flip->SetValue(f.flip);
        m_revolve_sketch_ref = f.sketch_ref;
        fill_revolve_axes(m_revolve_axis, m_revolve_axis_ents, f.sketch_ref, f.revolve_axis, f.revolve_axis_entity);
        break;
    case CadFeatureType::Sweep:
        m_sweep_profile_ref = f.sketch_ref;
        m_sweep_profile_loop = f.loft_profile_loops.empty() ? std::vector<int>() : f.loft_profile_loops[0];
        m_sweep_profile_face = (!f.loft_profile_faces.empty() && f.loft_profile_faces[0] >= 0) ? f.loft_profile_faces[0] : -1;
        m_sweep_profile_face_body = m_sweep_profile_face >= 0 ? f.target_body : -1;
        m_sweep_path_ref    = f.sweep_path_ref;   // show_tool pre-selects this in the picker
        m_sweep_mode->SetSelection(static_cast<int>(f.mode));
        break;
    case CadFeatureType::Pattern:
        m_pattern_type->SetSelection(f.pattern_circular ? 1 : 0);
        m_pattern_count->SetValue(f.pattern_count);
        m_pattern_spacing->SetValue(f.pattern_spacing);
        m_pattern_dir->SetSelection(f.pattern_dir);
        m_pattern_angle->SetValue(f.pattern_angle);
        // a feature pattern: restore the mode, the axes and the checked features (the list itself is filled when the card opens)
        m_pattern_what->SetSelection(f.pattern_features.empty() ? 0 : 1);
        if (!f.pattern_features.empty()) {
            m_pattern_type->SetSelection(f.pattern_mirror ? 2 : f.pattern_circular ? 1 : 0);
            auto axis_of = [](const Vec3d& v) { return std::abs(v.y()) > 0.5 ? 1 : std::abs(v.z()) > 0.5 ? 2 : 0; };
            m_pattern_axis->SetSelection(axis_of(f.pattern_axis));
            m_pattern_axis2->SetSelection(axis_of(f.pattern_axis2));
            m_pattern_count2->SetValue(f.pattern_count2);
            m_pattern_spacing2->SetValue(f.pattern_spacing2);
            const Vec3d off = f.pattern_origin - m_doc.modeling_origin;
            m_pattern_mirror_off->SetValue(off.dot(f.pattern_axis.normalized()));
        }
        m_pattern_edit_features = f.pattern_features;
        break;
    case CadFeatureType::Plane:
        populate_plane_choices(m_plane_base);
        m_plane_base->SetSelection(f.plane_base);
        m_plane_offset->SetValue(f.plane_offset);
        m_plane_tilt->SetValue(f.plane_angle_tilt);
        m_plane_tilt_axis->SetSelection(f.plane_axis);
        m_plane_type->SetSelection((int)f.plane_type);
        m_pl_faceA_body = f.plane_face_body;  m_pl_faceA = f.plane_face;
        m_pl_faceB_body = f.plane_face2_body; m_pl_faceB = f.plane_face2;
        m_pl_edgeA_body = f.plane_edge_body;  m_pl_edgeA = f.plane_edge;
        m_pl_edgeB_body = f.plane_edge2_body; m_pl_edgeB = f.plane_edge2;
        m_plane_usize->SetValue(f.plane_u_size);
        m_plane_vsize->SetValue(f.plane_v_size);
        m_plane_pick = PlanePick::None;
        if (m_viewport) m_viewport->set_escalate_on_repick(true);   // pick abandoned
    if (m_viewport) m_viewport->set_escalate_on_repick(true);   // pick abandoned
        refresh_plane_labels();
        break;
    case CadFeatureType::Loft:
        m_loft_refs = f.loft_profile_refs;   // show_tool re-checks these in the list
        m_loft_loops = f.loft_profile_loops;
        m_loft_faces = f.loft_profile_faces;
        m_loft_face_body = f.target_body >= 0 ? f.target_body : int(m_doc.bodies.size()) - 1;
        m_loft_ruled->SetValue(f.loft_ruled);
        m_loft_mode->SetSelection(static_cast<int>(f.mode));
        m_loft_start_cond->SetSelection(f.loft_start_cond == 1 ? 1 : 0);
        m_loft_end_cond->SetSelection(f.loft_end_cond == 1 ? 1 : 0);
        break;
    case CadFeatureType::Draft:
        m_draft_angle->SetValue(f.draft_angle);
        m_sel_solid_face = f.draft_face;
        m_draft_extra = f.draft_faces;
        sync_face_list_labels();
        break;
    case CadFeatureType::Axis:
        m_axis_type->SetSelection((int)f.axis_type);
        m_ax_face_body = f.axis_body; m_ax_face = f.axis_face;
        m_ax_edge = f.axis_edge;
        populate_plane_choices(m_axis_plane_a);
        populate_plane_choices(m_axis_plane_b);
        m_axis_plane_a->SetSelection(f.axis_plane_a >= 0 ? f.axis_plane_a : 0);
        m_axis_plane_b->SetSelection(f.axis_plane_b >= 0 ? f.axis_plane_b : 0);
        m_axis_p1x->SetValue(f.axis_p1.x()); m_axis_p1y->SetValue(f.axis_p1.y()); m_axis_p1z->SetValue(f.axis_p1.z());
        m_axis_p2x->SetValue(f.axis_p2.x()); m_axis_p2y->SetValue(f.axis_p2.y()); m_axis_p2z->SetValue(f.axis_p2.z());
        m_axis_pick = AxisPick::None;
        if (m_viewport) m_viewport->set_escalate_on_repick(true);   // pick abandoned
    if (m_viewport) m_viewport->set_escalate_on_repick(true);   // pick abandoned
        refresh_axis_labels();
        break;
    case CadFeatureType::CoordSys:
        m_coordsys_type->SetSelection((int)f.coordsys_type);
        m_cs_x->SetValue(f.coordsys_point.x());
        m_cs_y->SetValue(f.coordsys_point.y());
        m_cs_z->SetValue(f.coordsys_point.z());
        m_cs_face_body = f.coordsys_body; m_cs_face = f.coordsys_face; m_cs_snap = f.coordsys_snap;
        m_cs_edge = f.coordsys_edge;
        m_cs_hx->SetValue(f.coordsys_x_hint.x());
        m_cs_hy->SetValue(f.coordsys_x_hint.y());
        m_cs_hz->SetValue(f.coordsys_x_hint.z());
        m_coordsys_pick = CoordSysPick::None;
        if (m_viewport) m_viewport->set_escalate_on_repick(true);   // pick abandoned
    if (m_viewport) m_viewport->set_escalate_on_repick(true);   // pick abandoned
        refresh_coordsys_labels();
        refresh_cs_body_choice();
        if (m_cs_body && f.coordsys_body >= 0) {
            m_cs_body->SetSelection(f.coordsys_body + 1);
            if (m_viewport) m_viewport->set_xray_focus(f.coordsys_body);
        }
        break;
    case CadFeatureType::Boolean:
        // List the bodies available to the boolean (as-of its timeline slot), so the consumed
        // tool body still appears and the saved selections below land on the right entries.
        populate_body_choices(m_edit_index);
        m_bool_op->SetSelection(f.mode == BooleanMode::Cut       ? 1
                              : f.mode == BooleanMode::Intersect ? 2 : 0);  // 0 = Union/Add
        if (f.target_body >= 0 && f.target_body < int(m_bool_target->GetCount()))
            m_bool_target->SetSelection(f.target_body);
        if (f.bool_tool_body >= 0 && f.bool_tool_body < int(m_bool_tool->GetCount()))
            m_bool_tool->SetSelection(f.bool_tool_body);
        m_bool_keep->SetValue(f.bool_keep_tool);
        m_bool_tol->SetValue(f.bool_tolerance);
        break;
    case CadFeatureType::Cut:
        // Same as-of-timeline reasoning as Boolean: a Cut splits one body into two, so the
        // live body list does not match the one this feature's target index was recorded
        // against. Replay to just before it and the stored index lands on the right entry.
        populate_body_choices(m_edit_index);
        if (f.target_body >= 0 && f.target_body < int(m_cut_target->GetCount()))
            m_cut_target->SetSelection(f.target_body);
        else if (m_cut_target->GetCount() > 0)
            m_cut_target->SetSelection(0);
        populate_plane_choices(m_cut_plane);
        m_cut_plane->SetSelection(index_from_plane(f.plane));
        m_cut_offset->SetValue(f.cut_offset);
        break;
    case CadFeatureType::SurfaceExtrude:
        m_surf_extrude_distance->SetValue(f.distance);
        m_surf_extrude_sketch_ref = f.sketch_ref;
        if (m_surf_extrude_sketch_ref >= 0 && m_surf_extrude_sketch_ref < int(m_doc.features.size()))
            m_surf_extrude_sketch_label->SetLabel(wxString::Format(_L("Sketch: %s"), wxString::FromUTF8(m_doc.features[m_surf_extrude_sketch_ref].name)));
        break;
    case CadFeatureType::SurfaceRevolve:
        m_surf_revolve_angle->SetValue(f.revolve_angle);
        m_surf_revolve_flip->SetValue(f.flip);
        m_surf_revolve_sketch_ref = f.sketch_ref;
        fill_revolve_axes(m_surf_revolve_axis, m_surf_revolve_axis_ents, f.sketch_ref, f.revolve_axis, f.revolve_axis_entity);
        break;
    case CadFeatureType::SurfaceLoft:
        m_surf_loft_refs = f.loft_profile_refs;
        m_surf_loft_loops = f.loft_profile_loops;
        m_surf_loft_ruled->SetValue(f.loft_ruled);
        break;
    case CadFeatureType::SurfaceFill:
        m_surf_fill_sketch_ref = f.sketch_ref;
        if (m_surf_fill_sketch_ref >= 0 && m_surf_fill_sketch_ref < int(m_doc.features.size()))
            m_surf_fill_sketch_label->SetLabel(wxString::Format(_L("Sketch: %s"), wxString::FromUTF8(m_doc.features[m_surf_fill_sketch_ref].name)));
        break;
    case CadFeatureType::SurfaceOffset:
        populate_sheet_body_choices(m_surf_offset_body);
        m_surf_offset_distance->SetValue(f.plane_offset);
        // target_body is a BODY index; the rows are sheets only, so match, don't index.
        select_sheet_choice(m_surf_offset_body, f.target_body);
        break;
    case CadFeatureType::ThickenSurface:
        populate_sheet_body_choices(m_surf_thicken_body);
        m_surf_thicken_thickness->SetValue(f.thicken_thickness);
        m_surf_thicken_flip->SetValue(f.thicken_flip);
        select_sheet_choice(m_surf_thicken_body, f.target_body);
        break;
    case CadFeatureType::Transform: {
        fill_body_choice(m_xf_body, m_edit_index, f.target_body);
        m_xf_dx->SetValue(f.xf_translate.x());
        m_xf_dy->SetValue(f.xf_translate.y());
        m_xf_dz->SetValue(f.xf_translate.z());
        const int ax = (std::abs(f.xf_axis.x()) > 0.5) ? 0 : (std::abs(f.xf_axis.y()) > 0.5) ? 1 : 2;
        m_xf_axis->SetSelection(ax);
        m_xf_angle->SetValue(f.xf_angle_deg);
        m_xf_pivot_x->SetValue(f.xf_pivot.x());
        m_xf_pivot_y->SetValue(f.xf_pivot.y());
        m_xf_pivot_z->SetValue(f.xf_pivot.z());
        m_xf_copy->SetValue(f.xf_copy);
        break;
    }
    case CadFeatureType::Mirror: {
        fill_body_choice(m_mirror_body, m_edit_index, f.target_body);
        populate_plane_choices(m_mirror_plane);
        m_mirror_plane->SetSelection(index_from_plane(f.plane));
        m_mirror_keep->SetValue(f.mirror_keep_original);
        break;
    }
    case CadFeatureType::Thicken: {
        fill_body_choice(m_thicken_body, m_edit_index, f.target_body);
        m_sel_solid_face = f.thicken_face;
        m_thicken_face_label->SetLabel(f.thicken_face >= 0
            ? wxString::Format(_L("Face %d"), f.thicken_face)
            : _L("(pick a solid face)"));
        m_thicken_thickness->SetValue(f.thicken_thickness);
        m_thicken_flip->SetValue(f.thicken_flip);
        break;
    }
    case CadFeatureType::Rib: {
        fill_body_choice(m_rib_body, m_edit_index, f.target_body);
        {
            m_rib_sketch->Clear();
            int pre_sel = wxNOT_FOUND;
            for (int i = 0; i < int(m_doc.features.size()); ++i) {
                if (m_doc.features[i].type == CadFeatureType::Sketch) {
                    const int pos = combo_append_index(m_rib_sketch,
                                                       wxString::FromUTF8(m_doc.features[i].name), i);
                    if (i == f.rib_sketch_ref) pre_sel = pos;
                }
            }
            if (pre_sel != wxNOT_FOUND) m_rib_sketch->SetSelection(pre_sel);
            else if (m_rib_sketch->GetCount() > 0) m_rib_sketch->SetSelection(0);
        }
        m_rib_entity->SetValue(f.rib_entity);
        m_rib_thickness->SetValue(f.rib_thickness);
        m_rib_depth->SetValue(f.rib_depth);
        break;
    }
    case CadFeatureType::SmRule:
    case CadFeatureType::SmBase:
    case CadFeatureType::SmEdgeFlange:
    case CadFeatureType::SmContourFlange:
    case CadFeatureType::SmHem:
    case CadFeatureType::SmUnfold:
    case CadFeatureType::SmRefold:
        load_sheet_feature(f);
        break;
    case CadFeatureType::Project: {
        fill_project_sources(m_edit_index, f.project_from_sketch,
                             f.project_from_sketch ? f.project_source_sketch : f.project_source_body);
        populate_plane_choices(m_proj_plane);
        m_proj_plane->SetSelection(index_from_plane(f.plane));
        m_sel_solid_face = f.project_face;
        m_proj_face_label->SetLabel(f.project_face >= 0
            ? wxString::Format(_L("Face %d"), f.project_face)
            : _L("(all edges)"));
        break;
    }
    case CadFeatureType::DeleteFace: {
        fill_body_choice(m_del_face_body, m_edit_index, f.target_body);
        m_del_faces = f.delete_faces;
        {
            wxString s;
            for (size_t i = 0; i < m_del_faces.size(); ++i) {
                if (i > 0) s += ", ";
                s += wxString::Format(_L("Face %d"), m_del_faces[i]);
            }
            m_del_face_list->SetLabel(s.empty() ? _L("(none)") : s);
        }
        break;
    }
    case CadFeatureType::Helix:
        populate_plane_choices(m_helix_plane);
        m_helix_plane->SetSelection(index_from_plane(f.plane));
        m_helix_radius->SetValue(f.helix_radius);
        m_helix_pitch->SetValue(f.helix_pitch);
        m_helix_height->SetValue(f.helix_height);
        m_helix_left_handed->SetValue(f.helix_left_handed);
        m_helix_taper->SetValue(f.helix_taper_deg);
        break;
    case CadFeatureType::Mate:
        m_mate_kind->SetSelection(f.mate_kind);
        // CoordSys pickers are repopulated by open_tool(Mate); pre-selection
        // is done there too via the stored feature index.
        m_mate_offset->SetValue(f.mate_offset);
        m_mate_angle->SetValue(f.mate_angle);
        m_mate_flip->SetValue(f.mate_flip);
        break;
    case CadFeatureType::Import: case CadFeatureType::Sketch3D:
    default: break;
    }
    CAD_EVERY_FEATURE_TYPE_END
}

void DesignPanel::on_edit_feature()
{
    const int sel = tree_selection();
    if (sel == wxNOT_FOUND) {
        set_status(StatusKind::Info, _L("Select a feature in the tree first"));
        return;
    }
    edit_feature_at(sel);
}

void DesignPanel::edit_feature_at(int sel)
{
    if (sel < 0 || sel >= int(m_doc.features.size())) return;
    const CadFeature& f = m_doc.features[sel];
    if (m_active != Tool::None) cancel_tool(); else reset_edit_state();   // open_tool() keeps an edit only when no card is open

    CAD_EVERY_FEATURE_TYPE_BEGIN
    switch (f.type) {
    case CadFeatureType::Sketch:
        // Text reopens its dialog: change the words, the font or the height in place.
        if (f.is_text()) {
            open_text_dialog(sel);
            break;
        }
        // Imported SVG art has no editable sketch dialog — edit means
        // move / scale its placement instead, behind the same Confirm/Cancel gate as
        // the initial insert (Cancel = undo restores the prior placement).
        if (!f.imported_regions.empty()) {
            edit_art_placement(sel);
            break;
        }
        if (!f.entities.empty()) {
            begin_sketch_edit(sel);
        } else {
            m_edit_index = sel;
            load_feature_into_dialog(f);
            open_tool(Tool::Sketch);
        }
        break;
    case CadFeatureType::Extrude:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Extrude);
        break;
    case CadFeatureType::Fillet:
    case CadFeatureType::Chamfer:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Dressup);
        break;
    case CadFeatureType::Hole:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Hole);
        break;
    case CadFeatureType::Thread:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Thread);
        break;
    case CadFeatureType::Shell:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Shell);
        break;
    case CadFeatureType::Revolve:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Revolve);
        break;
    case CadFeatureType::Sweep:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Sweep);
        break;
    case CadFeatureType::Pattern:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Pattern);
        break;
    case CadFeatureType::Plane:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Plane);
        break;
    case CadFeatureType::Axis:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Axis);
        break;
    case CadFeatureType::CoordSys:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::CoordSys);
        break;
    case CadFeatureType::Loft:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Loft);
        break;
    case CadFeatureType::Draft:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Draft);
        break;
    case CadFeatureType::Boolean:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Boolean);
        break;
    case CadFeatureType::SurfaceExtrude:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::SurfaceExtrude);
        break;
    case CadFeatureType::SurfaceRevolve:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::SurfaceRevolve);
        break;
    case CadFeatureType::SurfaceLoft:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::SurfaceLoft);
        break;
    case CadFeatureType::SurfaceFill:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::SurfaceFill);
        break;
    case CadFeatureType::SurfaceOffset:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::SurfaceOffset);
        break;
    case CadFeatureType::ThickenSurface:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::ThickenSurface);
        break;
    case CadFeatureType::Transform:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Transform);
        break;
    case CadFeatureType::Mirror:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Mirror);
        break;
    case CadFeatureType::Thicken:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Thicken);
        break;
    case CadFeatureType::Rib:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Rib);
        break;
    case CadFeatureType::SmRule:
    case CadFeatureType::SmBase:
    case CadFeatureType::SmEdgeFlange:
    case CadFeatureType::SmContourFlange:
    case CadFeatureType::SmHem:
    case CadFeatureType::SmUnfold:
    case CadFeatureType::SmRefold:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Sheet);
        break;
    case CadFeatureType::Project:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Project);
        break;
    case CadFeatureType::DeleteFace:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::DeleteFace);
        break;
    case CadFeatureType::Helix:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Helix);
        break;
    case CadFeatureType::Mate:
        m_edit_index = sel;
        m_mate_kind->SetSelection(f.mate_kind);
        m_mate_offset->SetValue(f.mate_offset);
        m_mate_angle->SetValue(f.mate_angle);
        m_mate_flip->SetValue(f.mate_flip);
        open_tool(Tool::Mate);   // populates CS pickers; pre-selects from current selection
        // Now set the re-edit cs_a/cs_b after populating (override the open_tool default)
        {
            int pre_a = wxNOT_FOUND, pre_b = wxNOT_FOUND;
            for (unsigned i = 0; i < m_mate_cs_a->GetCount(); ++i) {
                const auto* cd = m_mate_cs_a->GetClientData(i);
                if (cd && int(reinterpret_cast<intptr_t>(cd)) == f.mate_cs_a) pre_a = int(i);
            }
            for (unsigned i = 0; i < m_mate_cs_b->GetCount(); ++i) {
                const auto* cd = m_mate_cs_b->GetClientData(i);
                if (cd && int(reinterpret_cast<intptr_t>(cd)) == f.mate_cs_b) pre_b = int(i);
            }
            if (pre_a != wxNOT_FOUND) m_mate_cs_a->SetSelection(pre_a);
            if (pre_b != wxNOT_FOUND) m_mate_cs_b->SetSelection(pre_b);
        }
        break;
    case CadFeatureType::Cut:
        m_edit_index = sel;
        load_feature_into_dialog(f);
        open_tool(Tool::Cut);
        break;
    case CadFeatureType::Import:
        // An imported solid has no parameters to re-edit: its geometry is rigid data read
        // from the file, not something rebuilt from numbers. Repositioning it is Transform's
        // job, and that feature already exists — so point there rather than invent a dialog
        // that would only duplicate it. (Imported 2D Text/SVG art is different and IS
        // re-editable; it arrives as a Sketch feature with imported_regions, handled above.)
        set_status(StatusKind::Info, _L("An imported solid has no parameters — use Transform to move or rotate it"));
        break;
    case CadFeatureType::Sketch3D:
    default:
        // The types with no card to reopen, and any value this build does not know.
        set_status(StatusKind::Info, _L("This feature type can't be edited yet"));
        break;
    }
    CAD_EVERY_FEATURE_TYPE_END
    // A card that edits a feature picks faces, edges and bodies in the model before it, where the feature reads
    // them. A Plane's, an Axis's and a Coordinate system's card picks in the finished model, where theirs are read.
    if (m_edit_index == sel && m_active != Tool::None && m_active != Tool::Sketch && m_active != Tool::Insert &&
        m_active != Tool::Plane && m_active != Tool::Axis && m_active != Tool::CoordSys)
        pick_before(sel);
}

void DesignPanel::pick_before(int f)
{
    pick_shown();   // the pick never reads a model that is being replaced
    if (m_viewport == nullptr || f < 0 || f > int(m_doc.features.size())) return;
    auto before = std::make_unique<CadDocument>(m_doc.history_before(f));
    if (!before->recompute()) return;
    m_pick_before = std::move(before);
    pick_in_before();
}

void DesignPanel::pick_in_before()
{
    // A body is matched to the one it became in the model shown by its identity, as recompute() carries a body's
    // colour and name; one a later feature consumed has none there, so the person cannot have hidden or placed it.
    sync_body_visible();
    sync_body_xform();
    const size_t n = m_pick_before->bodies.size();
    m_pick_before_visible.assign(n, true);
    m_pick_before_xform.assign(n, Transform3d::Identity());
    bool placed = false;
    for (size_t b = 0; b < n; ++b) {
        const int shown = m_doc.body_index(m_pick_before->body_id(int(b)));
        if (shown < 0) continue;
        m_pick_before_visible[b] = m_body_visible[size_t(shown)];
        m_pick_before_xform[b]   = m_body_xform[size_t(shown)];
        placed                   = placed || !m_pick_before_xform[b].isApprox(Transform3d::Identity());
    }
    // The tessellation moved body by body in the order display_tri_face and display_tri_body follow, as
    // rebuild_disp_meshes() moves the model shown's.
    const std::vector<TriangleMesh>& meshes = m_pick_before->display_body_meshes;
    if (!placed || meshes.size() != n) {
        m_pick_before_mesh = m_pick_before->display_mesh;
    } else {
        m_pick_before_mesh = TriangleMesh{};
        for (size_t b = 0; b < n; ++b) {
            TriangleMesh m = meshes[b];
            m.transform(m_pick_before_xform[b]);
            m_pick_before_mesh.merge(m);
        }
    }
    // The sketch tool's pick alone: the bodies' colours and lit faces stay those of the model shown.
    m_viewport->mcp_sketch_tool().set_solid_pick(&m_pick_before->bodies, &m_pick_before_mesh, &m_pick_before->display_tri_face,
                                                 &m_pick_before->display_tri_body, &m_pick_before_visible, &m_pick_before_xform);
}

void DesignPanel::feed_pick(bool rebuilt)
{
    if (m_viewport == nullptr) return;
    // Point the solid-pick at the fresh body + TRANSFORMED pick mesh (stable address) + the per-body xform vector
    // (for edge sampling). Resets the whole/face/edge selection, whose ids invalidate on every recompute. Null body is
    // handled inside.
    m_viewport->set_solid_pick(&m_doc.bodies, &m_disp_pick_mesh, &m_doc.display_tri_face, &m_doc.display_tri_body,
                               &m_body_visible, &m_body_xform);
    if (!m_pick_before) return;
    if (!rebuilt) {
        pick_in_before();
        return;
    }
    m_pick_before.reset();   // the pick was just pointed at the model shown
    pick_before(m_edit_index);
}

void DesignPanel::pick_shown()
{
    if (!m_pick_before) return;
    m_pick_before.reset();
    feed_pick(false);
}

bool DesignPanel::begin_sketch_edit(int feature, std::string* why)
{
    const auto refuse = [why](std::string reason) {
        if (why != nullptr) *why = std::move(reason);
        return false;
    };
    const int n = int(m_doc.features.size());
    if (feature < 0 || feature >= n)
        return refuse("feature " + std::to_string(feature) + " is out of range; the design has " + std::to_string(n) + " features");
    const CadFeature& f    = m_doc.features[feature];
    const std::string name = "feature " + std::to_string(feature) + " (" + f.name + ")";
    // Edit on the row of each of these opens something else: the Project card, the Text dialog, the art's
    // placement, the Sketch card.
    if (f.type == CadFeatureType::Project)
        return refuse(name + " is a Project sketch, whose entities follow the body it projects");
    if (f.type != CadFeatureType::Sketch)
        return refuse(name + " is not a sketch");
    if (f.is_text())
        return refuse(name + " is text, whose outlines are not sketch entities");
    if (!f.imported_regions.empty())
        return refuse(name + " is imported art, whose outlines are not sketch entities");
    if (f.entities.empty())
        return refuse(name + " is not drawn from entities: the Sketch card's rectangle, circle or profile");

    // The entity sketch UI (the sketch toolbar and session card) with the geometry open for in-canvas editing:
    // handles, live quotes, a regular polygon's drag. Its overlay is hidden so the live tool is the only copy drawn.
    m_edit_index = feature;
    if (feature < n - 1) {   // hide what is built on this sketch while it is edited
        m_doc.rollback_index = feature;
        m_edit_rolled = true;
        if (!recompute_guarded(_L("Rebuilding model…"))) end_edit_rollback();
    }
    if (m_viewport) {
        m_viewport->set_display_sketches({});
        m_viewport->edit_sketch(f.entities, f.entity_constraints, f.plane);
        // What a dimension is called, or bound to, shows in its place while "show dimension names" is on.
        std::map<int, std::pair<std::string, double>> labels;
        for (int k = 0; k < int(f.entity_constraints.size()); ++k) {
            const auto named = f.dim_names.find(k);
            const auto bound = f.expr.find("dim:" + std::to_string(k));
            if (named != f.dim_names.end()) labels[k] = {named->second, f.entity_constraints[k].value};
            else if (bound != f.expr.end() && !bound->second.empty()) labels[k] = {bound->second, f.entity_constraints[k].value};
        }
        m_viewport->mcp_sketch_tool().set_dim_labels(std::move(labels));
        std::map<int, std::pair<std::string, double>> bound;   // the dimensions that are driven by a variable or an expression
        for (const auto& kv : f.expr) {
            if (kv.first.rfind("dim:", 0) != 0 || kv.second.empty()) continue;
            const int k = std::atoi(kv.first.c_str() + 4);
            if (k >= 0 && k < int(f.entity_constraints.size())) bound[k] = {kv.second, f.entity_constraints[k].value};
        }
        m_viewport->mcp_sketch_tool().set_dim_exprs(std::move(bound));
        m_viewport->mcp_sketch_tool().set_dim_named(f.dim_names);
    }
    // After the session opens, as a new sketch does (start_sketch_on_target): the mode change fills the sidebar's
    // Constraints card from the live session.
    set_ui_mode(UiMode::Sketch);
    set_status(StatusKind::Info, _L("Editing sketch — drag a handle or double-click a dimension to edit it"));
    return true;
}

void DesignPanel::end_sketch_edit()
{
    end_edit_rollback();
    m_edit_index = -1;
    set_ui_mode(UiMode::Feature);
    sync_sketch_display();
    refresh_tree();
}

bool DesignPanel::finish_sketch_first()
{
    const bool reopened = m_edit_index >= 0;
    m_sketch_finish     = SketchFinish{};   // the commit handler says what it did with the session
    m_viewport->finish_sketch();
    return m_sketch_finish.committed || !reopened;
}

void DesignPanel::on_export_step()
{
    // An open card's feature is in the file only once its Confirm adds it, as commit_to_plate() has it on the plate.
    if (!confirm_card_first())
        return;
    if (m_doc.bodies.empty()) {
        set_status(StatusKind::Info, _L("Nothing to export — add a feature first"));
        return;
    }
    wxFileDialog dlg(this, _L("Export STEP"), wxEmptyString, "model.step",
                     _L("STEP files (*.step;*.stp)|*.step;*.stp"),
                     wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dlg.ShowModal() != wxID_OK)
        return;
    std::string err;
    export_step_to(dlg.GetPath().ToUTF8().data(), err);
}

bool DesignPanel::export_step_to(const std::string& path_utf8, std::string& err)
{
    sync_body_xform();   // export bodies at their displayed Move-gizmo positions
    const bool ok = m_doc.export_step(path_utf8, m_body_xform, err);
    set_status(ok ? StatusKind::Ok : StatusKind::Error,
               ok ? _L("Exported STEP")
                  : wxString::Format(_L("STEP export failed: %s"), wxString::FromUTF8(err)));
    m_status->Refresh();
    return ok;
}

void DesignPanel::set_commit_mode(CommitMode mode)
{
    m_commit_mode = mode;
    if (m_viewport != nullptr) m_viewport->request_repaint();   // the ImGui bar's Commit face follows
    const bool bodies = mode == CommitMode::Bodies;
    if (m_commit_btn) {
        m_commit_btn->SetBitmap_(commit_icon(bodies));
        m_commit_btn->SetToolTip(bodies ? _L("Commit to Plate (as bodies) — send each body to Prepare as its own object")
                                        : _L("Commit to Plate — send the solid to Prepare"));
    }
    if (m_commit_drop)
        m_commit_drop->SetSelection(int(mode));   // the check on the current row
}

void DesignPanel::on_commit()
{
    commit_to_plate(m_commit_mode);
}

bool DesignPanel::confirm_card_first()
{
    if (m_active == Tool::None || m_active == Tool::Insert) return true;
    return confirm_tool();
}

std::vector<size_t> DesignPanel::commit_to_plate(CommitMode mode, std::vector<int>* bodies_sent)
{
    // A card open with its preview (a fillet being previewed) is not yet part of the bodies: its Confirm adds it first,
    // so that what is shown goes to the plate.
    if (!confirm_card_first())
        return {};
    end_sketch_plane_choice();   // the bodies leave for the plate; a sketch was not started

    if (m_doc.display_mesh.its.indices.empty()) {
        set_status(_L("Nothing to commit — add a feature first"));
        return {};
    }
    Plater*     plater   = wxGetApp().plater();
    ObjectList* obj_list = wxGetApp().obj_list();
    if (plater == nullptr || obj_list == nullptr)
        return {};

    // A body the user named in the Bodies list gives its name to what it becomes on the plate;
    // an unnamed one keeps the design's label.
    auto body_label = [this](size_t b, const wxString& unnamed) {
        const bool named = b < m_doc.bodies.size() && m_doc.bodies[b].has_user_name && !m_doc.bodies[b].user_name.empty();
        return named ? wxString::FromUTF8(m_doc.bodies[b].user_name) : unnamed;
    };

    // Multi-body: ship the (visible) bodies as the parts of one assembly object that keeps
    // their placement (the default), or each as its own plate object so they arrive as
    // independent, separately-arrangeable parts (Onshape "Commit all parts").
    // Hidden bodies are skipped — what you see on the Design plate is what gets committed.
    sync_body_visible();
    rebuild_disp_meshes();   // ship moved bodies at their Move-gizmo positions
    std::vector<std::pair<const TriangleMesh*, wxString>> parts;
    std::vector<int>                                      sent;
    if (m_disp_body_meshes.size() > 1) {
        for (size_t b = 0; b < m_disp_body_meshes.size(); ++b) {
            if (b < m_body_visible.size() && !m_body_visible[b]) continue;   // skip hidden
            if (m_disp_body_meshes[b].its.indices.empty()) continue;
            parts.emplace_back(&m_disp_body_meshes[b], body_label(b, wxString::Format(_L("Design Body %d"), int(b + 1))));
            sent.push_back(int(b));
        }
        if (parts.empty()) {   // every body hidden — nothing to ship
            set_status(_L("All bodies hidden — show one before committing"));
            return {};
        }
    } else {
        parts.emplace_back(&m_disp_pick_mesh, body_label(0, _L("Design Body")));
        sent.push_back(0);
    }

    const size_t first = plater->model().objects.size();
    {
        // One Prepare undo step, as Add Primitive takes around the same load, so Undo there
        // takes back the commit and nothing before it.
        Plater::TakeSnapshot snapshot(plater, _u8L("Commit to Plate"));
        if (mode == CommitMode::Assembly && parts.size() > 1)
            obj_list->load_mesh_object(parts, _L("Design Assembly"));
        else
            for (const auto& [mesh, name] : parts)
                obj_list->load_mesh_object(*mesh, name);
    }

    // Persist the editable parametric recipe alongside the committed meshes so the
    // saved 3MF reopens with the full feature tree, not just the baked solid. An empty
    // doc clears it, keeping non-CAD projects clean.
    sync_recipe_to_model();

    if (wxGetApp().mainframe != nullptr)
        wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);

    std::vector<size_t> made;
    for (size_t i = first; i < plater->model().objects.size(); ++i)
        made.push_back(i);
    if (bodies_sent != nullptr)
        *bodies_sent = std::move(sent);
    return made;
}

CadFeature DesignPanel::build_candidate(Tool t) const
{
    CadFeature f;
    // EDIT MODE: a feature card edits only scalar parameters. The feature's structural
    // identity — profile source (sketch_ref / entities / picked face), its plane, the
    // up-to-face target and the target body — must be preserved from the feature being
    // edited, NOT re-derived from the live tool state (which still reflects the last *add*
    // flow). GUI extrudes carry their profile as `entities` with sketch_ref = -1, which the
    // card never restores, so a fresh rebuild produced an empty profile -> a misplaced new
    // box. Seed from the original; the cases below overlay card scalars and skip the
    // structural assignments while editing.
    const bool editing = (m_edit_index >= 0 && m_edit_index < int(m_doc.features.size()));
    if (editing)
        f = m_doc.features[m_edit_index];
    switch (t) {
    case Tool::Sketch:
        f.type   = CadFeatureType::Sketch;
        f.shape  = (m_shape->GetSelection() == 0) ? SketchShape::Rectangle : SketchShape::Circle;
        // The plane is STRUCTURAL, like Extrude's profile source. While EDITING it is preserved
        // from the seeded original — the card carries no plane control and the old combo silently
        // collapsed a face plane to a base plane through the modeling origin. While ADDING it
        // comes from what is picked in the viewport. e1p.
        if (!editing) { wxString where; f.plane = sketch_plane_from_selection(where); }
        f.width  = m_width->GetValue();
        f.height = m_height->GetValue();
        f.radius = m_radius->GetValue();
        break;
    case Tool::Extrude:
        f.type        = CadFeatureType::Extrude;
        f.distance    = m_distance->GetValue();
        f.symmetric   = false;
        f.extrude_end = static_cast<ExtrudeEnd>(m_extrude_end->GetSelection());
        f.distance2   = m_distance2->GetValue();
        f.taper_deg   = m_taper->GetValue();
        f.flip        = m_flip->GetValue();
        f.thin_in     = m_thin_in->GetValue();
        f.thin_out    = m_thin_out->GetValue();
        f.mode       = (m_mode->GetSelection() == 0) ? BooleanMode::New
                     : (m_mode->GetSelection() == 1) ? BooleanMode::Add
                     : (m_mode->GetSelection() == 2) ? BooleanMode::Cut
                                                     : BooleanMode::Intersect;
        // Profile source + up-to-face target are structural: re-derive them from the live
        // tool state only when ADDING. While editing they are preserved from the seeded
        // original (the card changed only depth/taper/flip/mode).
        if (!editing) {
            f.up_to_face = (f.extrude_end == ExtrudeEnd::UpToFace) ? m_sel_solid_face : -1;
            if (m_extrude_face_src >= 0) {
                // Face-as-profile extrude: the kernel grabs the body face by id.
                f.extrude_src_face = m_extrude_face_src;
                f.sketch_ref       = -1;
            } else if (extrude_uses_loop()) {
                // Just the click-selected loop: carry its entity subset on the feature
                // (sketch_ref = -1 -> build_sketch_wire uses f.entities).
                f.sketch_ref = -1;
                f.entities   = m_viewport->selected_loop_entities();
                f.plane      = m_doc.features[m_extrude_sketch_ref].plane;
            } else {
                f.sketch_ref = m_extrude_sketch_ref;
                // On-face engraving Cut against the host body (matches the commit).
                if (m_extrude_sketch_ref >= 0 && m_extrude_sketch_ref < int(m_doc.features.size())
                    && m_doc.features[m_extrude_sketch_ref].import_on_face)
                    f.target_body = m_doc.features[m_extrude_sketch_ref].import_face_body;
            }
        }
        break;
    case Tool::Dressup:
        f.type         = (m_dressup_type->GetSelection() == 0) ? CadFeatureType::Fillet
                                                               : CadFeatureType::Chamfer;
        f.dressup_size = m_dressup_size->GetValue();
        apply_dressup_law(f);
        f.face_group   = static_cast<FaceGroup>(m_face_group->GetSelection());
        // Click-selected solid edges override the face-group: dress THOSE edges.
        {
            const std::vector<int> edges = dressup_edges();
            f.dressup_edge  = edges.empty() ? -1 : edges.front();   // -1 when no edge picked
            f.dressup_edges = edges.size() > 1 ? edges : std::vector<int>();
        }
        break;
    case Tool::Hole:
        f.type          = CadFeatureType::Hole;
        f.plane         = hole_plane();
        f.hole_diameter = m_hole_diameter->GetValue();
        f.hole_depth    = m_hole_depth->GetValue();
        f.hole_through  = m_hole_through->GetValue();
        f.hole_x        = m_hole_x->GetValue();
        f.hole_y        = m_hole_y->GetValue();
        if (m_hole_on_face) { f.target_body = m_hole_face_body; attach_to_face(f, m_hole_face_body, m_hole_face, false); }   // preview the right body
        else                { f.attach_body = f.attach_face = -1; }
        break;
    case Tool::Thread:
        f.type            = CadFeatureType::Thread;
        f.plane           = thread_plane();
        f.thread_radius   = m_thread_radius->GetValue() * 0.5;   // field = diameter -> kernel radius
        f.thread_pitch    = m_thread_pitch->GetValue();
        f.thread_height   = m_thread_height->GetValue();
        f.thread_depth    = m_thread_depth->GetValue();
        f.thread_internal = m_thread_internal->GetValue();
        f.thread_x        = m_thread_x->GetValue();
        f.thread_y        = m_thread_y->GetValue();
        // The field is the nominal (major) diameter. A thread from an older project being
        // re-edited keeps the reading it was made with (f was seeded from it), so editing its
        // pitch does not also silently change its diameter.
        if (!editing) f.thread_major_nominal = true;
        if (m_thread_on_face) { f.target_body = m_thread_face_body; attach_to_face(f, m_thread_face_body, m_thread_face, true); }   // tap the right body
        else                  { f.attach_body = f.attach_face = -1; }
        break;
    case Tool::Shell:
        f.type            = CadFeatureType::Shell;
        f.shell_thickness = m_shell_thickness->GetValue();
        // A picked solid face opens the shell there; -1 = closed hollow.
        f.shell_face      = (m_sel_solid_face >= 0) ? m_sel_solid_face : -1;
        f.shell_faces     = m_shell_extra;
        break;
    case Tool::Draft:
        f.type        = CadFeatureType::Draft;
        f.draft_angle = m_draft_angle->GetValue();
        f.draft_face  = (m_sel_solid_face >= 0) ? m_sel_solid_face : -1;
        f.draft_faces = m_draft_extra;
        break;
    case Tool::Revolve:
        f.type          = CadFeatureType::Revolve;
        f.sketch_ref    = m_revolve_sketch_ref;
        f.revolve_angle = m_revolve_angle->GetValue();
        read_revolve_axis(m_revolve_axis, m_revolve_axis_ents, f.revolve_axis, f.revolve_axis_entity);
        f.flip          = m_revolve_flip->GetValue();
        f.mode          = static_cast<BooleanMode>(m_revolve_mode->GetSelection());
        break;
    case Tool::Sweep: {
        f.type           = CadFeatureType::Sweep;
        f.sketch_ref     = m_sweep_profile_face >= 0 ? -1 : m_sweep_profile_ref;
        if (m_sweep_profile_face >= 0) { f.loft_profile_faces = { m_sweep_profile_face }; f.target_body = m_sweep_profile_face_body; }
        else if (!m_sweep_profile_loop.empty())  f.loft_profile_loops = { m_sweep_profile_loop };
        const int sel    = m_sweep_path ? m_sweep_path->GetSelection() : wxNOT_FOUND;
        f.sweep_path_ref = (sel != wxNOT_FOUND)
            ? int(reinterpret_cast<intptr_t>(m_sweep_path->GetClientData(sel))) : -1;
        f.mode           = static_cast<BooleanMode>(m_sweep_mode->GetSelection());
        break;
    }
    case Tool::Pattern:
        f.type             = CadFeatureType::Pattern;
        f.pattern_circular = (m_pattern_type->GetSelection() == 1);
        f.pattern_count    = int(m_pattern_count->GetValue());
        f.pattern_spacing  = m_pattern_spacing->GetValue();
        f.pattern_dir      = m_pattern_dir->GetSelection();
        f.pattern_angle    = m_pattern_angle->GetValue();
        fill_feature_pattern(f);
        if (!editing) {
            // What add_pattern commits, so the preview is the pattern that will be made: the
            // bed-centred XY plane, and copies spanning the whole angle.
            f.pattern_inclusive = true;
            f.plane             = SketchPlane::XY();
            f.plane.origin     += m_doc.modeling_origin;
        }
        break;
    case Tool::Plane:
        f.type             = CadFeatureType::Plane;
        f.plane_base       = m_plane_base->GetSelection();
        f.plane_offset     = m_plane_offset->GetValue();
        f.plane_angle_tilt = m_plane_tilt->GetValue();
        f.plane_axis       = m_plane_tilt_axis->GetSelection();
        apply_plane_refs(f);   // plane_type + face/edge refs + u/v size from the card
        break;
    case Tool::Axis:
        f.type = CadFeatureType::Axis;
        apply_axis_refs(f);
        break;
    case Tool::CoordSys:
        f.type = CadFeatureType::CoordSys;
        apply_coordsys_refs(f);
        break;
    case Tool::Loft: {
        f.type      = CadFeatureType::Loft;
        f.loft_ruled = m_loft_ruled->GetValue();
        f.loft_start_cond = m_loft_start_cond->GetSelection();
        f.loft_end_cond   = m_loft_end_cond->GetSelection();
        f.mode      = static_cast<BooleanMode>(m_loft_mode->GetSelection());
        read_loft_rows(m_loft_list, m_loft_sketch_idx, m_loft_row_loop, f.loft_profile_refs, f.loft_profile_loops, &m_loft_row_face, &f.loft_profile_faces);
        {
            bool mixed = false;
            const int fb = loft_faces_body(mixed);
            if (fb >= 0) f.target_body = fb;
            else f.loft_profile_faces.clear();
        }
        break;
    }
    case Tool::Boolean: {
        f.type           = CadFeatureType::Boolean;
        const int sel    = m_bool_op->GetSelection();
        f.mode           = (sel == 1) ? BooleanMode::Cut
                         : (sel == 2) ? BooleanMode::Intersect
                                      : BooleanMode::Add;   // 0 = Union
        f.target_body    = m_bool_target->GetSelection();
        f.bool_tool_body = m_bool_tool->GetSelection();
        f.bool_keep_tool = m_bool_keep->GetValue();
        f.bool_tolerance = m_bool_tol->GetValue();   // OCCT fuzzy: robust cut on near-coincident faces
        break;
    }
    case Tool::Cut:
        f.type           = CadFeatureType::Cut;
        f.plane          = plane_from_choice(m_cut_plane->GetSelection());
        f.cut_offset     = m_cut_offset->GetValue();
        f.cut_flip       = false;
        f.cut_keep_upper = true;   // always split: keep both pieces as separate bodies
        f.cut_keep_lower = true;
        f.target_body    = m_cut_target->GetSelection();
        break;
    case Tool::SurfaceExtrude:
        f.type      = CadFeatureType::SurfaceExtrude;
        f.sketch_ref = m_surf_extrude_sketch_ref;
        f.distance   = m_surf_extrude_distance->GetValue();
        break;
    case Tool::SurfaceRevolve:
        f.type         = CadFeatureType::SurfaceRevolve;
        f.sketch_ref   = m_surf_revolve_sketch_ref;
        f.revolve_angle = m_surf_revolve_angle->GetValue();
        read_revolve_axis(m_surf_revolve_axis, m_surf_revolve_axis_ents, f.revolve_axis, f.revolve_axis_entity);
        f.flip         = m_surf_revolve_flip->GetValue();
        break;
    case Tool::SurfaceLoft: {
        f.type      = CadFeatureType::SurfaceLoft;
        f.loft_ruled = m_surf_loft_ruled->GetValue();
        read_loft_rows(m_surf_loft_list, m_surf_loft_sketch_idx, m_surf_loft_row_loop, f.loft_profile_refs, f.loft_profile_loops);
        break;
    }
    case Tool::SurfaceFill:
        f.type      = CadFeatureType::SurfaceFill;
        f.sketch_ref = m_surf_fill_sketch_ref;
        break;
    case Tool::SurfaceOffset: {
        f.type = CadFeatureType::SurfaceOffset;
        f.target_body = sheet_choice_body(m_surf_offset_body);
        f.plane_offset = m_surf_offset_distance->GetValue();
        break;
    }
    case Tool::ThickenSurface: {
        f.type = CadFeatureType::ThickenSurface;
        f.target_body       = sheet_choice_body(m_surf_thicken_body);
        f.thicken_thickness = m_surf_thicken_thickness->GetValue();
        f.thicken_flip      = m_surf_thicken_flip->GetValue();
        break;
    }
    case Tool::Transform: {
        f.type = CadFeatureType::Transform;
        const int sel = m_xf_body->GetSelection();
        f.target_body   = (sel != wxNOT_FOUND) ? sel : -1;
        f.xf_translate  = Vec3d(m_xf_dx->GetValue(), m_xf_dy->GetValue(), m_xf_dz->GetValue());
        const int ax = m_xf_axis->GetSelection();
        f.xf_axis   = (ax == 0) ? Vec3d(1, 0, 0) : (ax == 1) ? Vec3d(0, 1, 0) : Vec3d(0, 0, 1);
        f.xf_pivot  = Vec3d(m_xf_pivot_x->GetValue(), m_xf_pivot_y->GetValue(), m_xf_pivot_z->GetValue());
        f.xf_angle_deg = m_xf_angle->GetValue();
        f.xf_copy      = m_xf_copy->GetValue();
        break;
    }
    case Tool::Mirror: {
        f.type = CadFeatureType::Mirror;
        const int sel = m_mirror_body->GetSelection();
        f.target_body          = (sel != wxNOT_FOUND) ? sel : -1;
        f.plane                = plane_from_choice(m_mirror_plane->GetSelection());
        f.mirror_keep_original = m_mirror_keep->GetValue();
        f.mode                 = f.mirror_keep_original ? BooleanMode::New : BooleanMode::Add;
        break;
    }
    case Tool::Thicken: {
        f.type = CadFeatureType::Thicken;
        const int sel = m_thicken_body->GetSelection();
        f.target_body       = (sel != wxNOT_FOUND) ? sel : -1;
        f.thicken_face      = (m_sel_solid_face >= 0) ? m_sel_solid_face : -1;
        f.thicken_thickness = m_thicken_thickness->GetValue();
        f.thicken_flip      = m_thicken_flip->GetValue();
        break;
    }
    case Tool::Rib: {
        f.type = CadFeatureType::Rib;
        const int bsel = m_rib_body->GetSelection();
        f.target_body      = (bsel != wxNOT_FOUND) ? bsel : -1;
        const int ssel = m_rib_sketch->GetSelection();
        f.rib_sketch_ref = (ssel != wxNOT_FOUND)
                               ? int(reinterpret_cast<intptr_t>(m_rib_sketch->GetClientData(ssel))) : -1;
        f.rib_entity     = m_rib_entity->GetValue();
        f.rib_thickness  = m_rib_thickness->GetValue();
        f.rib_depth      = m_rib_depth->GetValue();
        break;
    }
    case Tool::Sheet: {
        static const CadFeatureType kTypes[] = { CadFeatureType::SmRule, CadFeatureType::SmBase, CadFeatureType::SmEdgeFlange,
                                                 CadFeatureType::SmContourFlange, CadFeatureType::SmHem, CadFeatureType::SmUnfold,
                                                 CadFeatureType::SmRefold };
        const int mode = std::clamp(m_sheet_mode->GetSelection(), 0, 6);
        f.type = kTypes[mode];
        auto picked = [](auto* c) {
            const int sel = c->GetSelection();
            return sel != wxNOT_FOUND ? int(reinterpret_cast<intptr_t>(c->GetClientData(sel))) : -1;
        };
        switch (mode) {
        case 0:
            f.sm_thickness = m_sheet_t->GetValue();
            f.sm_radius    = m_sheet_r->GetValue() > 1e-9 ? m_sheet_r->GetValue() : -1.0;
            f.sm_k         = m_sheet_k->GetValue();
            f.sm_gap       = m_sheet_gap->GetValue();
            break;
        case 1: f.sketch_ref = picked(m_sheet_sketch); f.flip = m_sheet_flip->GetValue(); f.mode = BooleanMode::New; break;
        case 2: f.dressup_edges = dressup_edges(); f.distance = m_sheet_height->GetValue(); f.sm_angle = m_sheet_angle->GetValue(); f.flip = m_sheet_flip->GetValue(); break;
        case 3: f.sketch_ref = picked(m_sheet_sketch); f.distance = m_sheet_len->GetValue(); f.flip = m_sheet_flip->GetValue(); f.mode = BooleanMode::New; break;
        case 4: { const std::vector<int> e = dressup_edges(); if (!e.empty()) f.dressup_edges = { e.front() }; f.distance = m_sheet_len->GetValue(); break; }
        case 6: f.sm_ref = picked(m_sheet_unfold); break;
        default: break;
        }
        break;
    }
    case Tool::Project: {
        f.type = CadFeatureType::Project;
        const int sel = m_proj_source_body->GetSelection();
        const int row = (sel >= 0 && sel < int(m_proj_src_map.size())) ? m_proj_src_map[sel] : -1;
        f.project_from_sketch   = row <= -2;
        f.project_source_sketch = row <= -2 ? -row - 2 : -1;
        f.project_source_body   = row >= 0 ? row : -1;
        f.plane               = plane_from_choice(m_proj_plane->GetSelection());
        if (m_sel_solid_face >= 0) {
            f.project_face = m_sel_solid_face;
        } else {
            f.project_face = -1;
        }
        f.project_edges.clear();  // empty => use project_face
        break;
    }
    case Tool::DeleteFace: {
        f.type = CadFeatureType::DeleteFace;
        const int sel = m_del_face_body->GetSelection();
        f.target_body  = (sel != wxNOT_FOUND) ? sel : -1;
        f.delete_faces = m_del_faces;
        break;
    }
    case Tool::Helix: {
        f.type = CadFeatureType::Helix;
        f.plane              = plane_from_choice(m_helix_plane->GetSelection());
        f.helix_radius       = m_helix_radius->GetValue();
        f.helix_pitch        = m_helix_pitch->GetValue();
        f.helix_height       = m_helix_height->GetValue();
        f.helix_left_handed  = m_helix_left_handed->GetValue();
        f.helix_taper_deg    = m_helix_taper->GetValue();
        break;
    }
    case Tool::Mate: {
        f.type       = CadFeatureType::Mate;
        f.mate_kind  = m_mate_kind->GetSelection();
        f.mate_cs_a  = m_mate_cs_a->GetSelection() != wxNOT_FOUND
                           ? int(reinterpret_cast<intptr_t>(m_mate_cs_a->GetClientData(m_mate_cs_a->GetSelection()))) : -1;
        f.mate_cs_b  = m_mate_cs_b->GetSelection() != wxNOT_FOUND
                           ? int(reinterpret_cast<intptr_t>(m_mate_cs_b->GetClientData(m_mate_cs_b->GetSelection()))) : -1;
        f.mate_offset = m_mate_offset->GetValue();
        f.mate_angle  = m_mate_angle->GetValue();
        f.mate_flip   = m_mate_flip->GetValue();
        break;
    }
    case Tool::Insert:   // imported art is committed by add_imported_sketch, not build_candidate
    case Tool::None:
        break;
    }
    // Boolean drives its own target/tool body from the card; every other tool targets the
    // picked body (face-extrude reads its source face there, dress-up / hole / boolean-mode
    // extrude mutate it). -1 when nothing is picked => auto (last body).
    // Targeting the picked body is an ADD-time concern; while editing, the original feature's
    // target_body is preserved from the seed (the card did not re-pick a body).
    // HAZARD: this is a negative list, so a tool that picks its own body is broken by OMISSION —
    // the card computes target_body and this line then throws it away. SurfaceOffset and
    // ThickenSurface were missing: both read a SHEET body from their own combo and both had it
    // overwritten with the picked SOLID's index. Any new card that picks a body belongs here.
    if (!editing && m_active != Tool::Boolean && m_active != Tool::Cut
        && m_active != Tool::Transform && m_active != Tool::Mirror && m_active != Tool::Thicken
        && m_active != Tool::DeleteFace && m_active != Tool::Rib && m_active != Tool::Project
        && m_active != Tool::Helix && m_active != Tool::SurfaceOffset
        && m_active != Tool::ThickenSurface)
        f.target_body = (m_active == Tool::Extrude && m_sel_solid_body < 0) ? m_extrude_auto_body
                                                                           : m_sel_solid_body;
    if (m_active == Tool::Sweep && m_sweep_profile_face >= 0) f.target_body = m_sweep_profile_face_body;   // the body the profile face is on
    return f;
}

// Resolve the active Extrude's profile plane + a representative 2D centroid (arrow anchor)
// and push them to the viewport gizmo. Self-gates: clears the gizmo unless Extrude is open.
// Keep the Dress-up card honest about what Confirm will actually round: the single edge the
// user picked in the viewport, or the face-group. build_dressup reads m_sel_solid_edge first and
// only falls back to the group, so when an edge is picked the group combo is inert — grey it out
// rather than leave it showing a value it will not use.
std::vector<int> DesignPanel::dressup_edges() const
{
    if (m_sel_solid_edge < 0) return {};
    if (!m_sel_solid_edges.empty() && m_sel_solid_edges.back() == m_sel_solid_edge)
        return m_sel_solid_edges;
    return { m_sel_solid_edge };
}

// The fillet's size law from the card (constant radius, variable radius to an end radius, or a chord width). A chamfer has none.
void DesignPanel::apply_dressup_law(CadFeature& f) const
{
    f.dressup_size2 = -1.0;
    f.dressup_chord = false;
    if (f.type != CadFeatureType::Fillet || !m_dressup_law) return;
    const int law = m_dressup_law->GetSelection();
    if (law == 1) f.dressup_size2 = m_dressup_size2->GetValue();
    else if (law == 2) f.dressup_chord = true;
}

// "Face 3, Face 5": the faces added to the list plus the live pick, or the card's no-face wording.
void DesignPanel::sync_face_list_labels()
{
    auto text = [&](const std::vector<int>& extra, const wxString& none) {
        std::vector<int> all = extra;
        if (m_sel_solid_face >= 0 && std::find(all.begin(), all.end(), m_sel_solid_face) == all.end()) all.push_back(m_sel_solid_face);
        if (all.empty()) return none;
        wxString s;
        for (size_t i = 0; i < all.size(); ++i) s += (i ? ", " : "") + wxString::Format(_L("Face %d"), all[i]);
        return s;
    };
    if (m_shell_face_label) {
        m_shell_face_label->SetLabel(text(m_shell_extra, _L("(all faces — closed hollow)")));
    }
    if (m_draft_face_label) {
        m_draft_face_label->SetLabel(text(m_draft_extra, _L("(pick a side face)")));
    }
}

// Every feature a pattern could repeat: the solid-changing ones (not sketches, datums or other patterns).
void DesignPanel::populate_pattern_features()
{
    if (!m_pattern_feat_list) return;
    std::vector<int> keep = m_edit_index >= 0 ? m_pattern_edit_features : std::vector<int>();
    if (m_edit_index < 0)
        for (size_t i = 0; i < m_pattern_feat_idx.size() && i < m_pattern_feat_list->GetCount(); ++i)
            if (m_pattern_feat_list->IsChecked(unsigned(i))) keep.push_back(m_pattern_feat_idx[i]);
    m_pattern_feat_list->Clear();
    m_pattern_feat_idx.clear();
    const int limit = m_edit_index >= 0 ? m_edit_index : int(m_doc.features.size());
    for (int i = 0; i < limit; ++i) {
        const CadFeatureType ty = m_doc.features[size_t(i)].type;
        if (ty == CadFeatureType::Sketch || ty == CadFeatureType::Sketch3D || ty == CadFeatureType::Plane || ty == CadFeatureType::Axis
            || ty == CadFeatureType::CoordSys || ty == CadFeatureType::Helix || ty == CadFeatureType::Pattern || ty == CadFeatureType::Project)
            continue;
        const int row = m_pattern_feat_list->Append(wxString::FromUTF8(m_doc.features[size_t(i)].name));
        m_pattern_feat_idx.push_back(i);
        if (std::find(keep.begin(), keep.end(), i) != keep.end()) m_pattern_feat_list->Check(unsigned(row), true);
    }
}

// Selected-features mode shows its own box and turns off what only the whole-body pattern uses.
void DesignPanel::sync_pattern_mode()
{
    if (!m_pattern_what) return;
    const bool feats = m_pattern_what->GetSelection() == 1;
    const int  type  = m_pattern_type->GetSelection();
    if (!feats && type == 2) m_pattern_type->SetSelection(0);   // mirror needs features
    m_pattern_feat_group->Show(feats);
    m_pattern_dir->Enable(!feats);
    const bool mirror = feats && m_pattern_type->GetSelection() == 2;
    const bool linear = feats && m_pattern_type->GetSelection() == 0;
    m_pattern_count->Enable(!mirror);
    m_pattern_spacing->Enable(!mirror && m_pattern_type->GetSelection() != 1);
    m_pattern_angle->Enable(!mirror && m_pattern_type->GetSelection() == 1);
    m_pattern_count2->Enable(linear);
    m_pattern_spacing2->Enable(linear);
    m_pattern_axis2->Enable(linear);
    m_pattern_mirror_off->Enable(mirror);
}

// Feature-pattern fields of a pattern feature from the card (no-op in whole-body mode). Model coordinates -> world via the origin.
void DesignPanel::fill_feature_pattern(CadFeature& f) const
{
    f.pattern_features.clear();
    f.pattern_mirror = false;
    if (!m_pattern_what || m_pattern_what->GetSelection() != 1) return;
    for (size_t i = 0; i < m_pattern_feat_idx.size() && i < m_pattern_feat_list->GetCount(); ++i)
        if (m_pattern_feat_list->IsChecked(unsigned(i))) f.pattern_features.push_back(m_pattern_feat_idx[i]);
    auto axis = [](int sel) { return sel == 1 ? Vec3d(0, 1, 0) : sel == 2 ? Vec3d(0, 0, 1) : Vec3d(1, 0, 0); };
    const int type = m_pattern_type->GetSelection();
    f.pattern_axis      = axis(m_pattern_axis->GetSelection());
    f.pattern_axis2     = axis(m_pattern_axis2->GetSelection());
    f.pattern_origin    = m_doc.modeling_origin;
    f.pattern_circular  = type == 1;
    f.pattern_mirror    = type == 2;
    f.pattern_count2    = int(m_pattern_count2->GetValue());
    f.pattern_spacing2  = m_pattern_spacing2->GetValue();
    if (f.pattern_mirror) { f.pattern_count = 1; f.pattern_origin += f.pattern_axis * m_pattern_mirror_off->GetValue(); }
    if (type != 0) f.pattern_count2 = 1;
}

void DesignPanel::sync_dressup_target()
{
    if (m_dressup_edge_label == nullptr) return;
    const size_t n = dressup_edges().size();
    const bool have_edge = n > 0;
    m_dressup_edge_label->SetLabel(n > 1 ? wxString::Format(_L_PLURAL("%zu edge", "%zu edges", n), n)
        : have_edge ? wxString::Format(_L("Edge %d"), m_sel_solid_edge)
        : _L("(no edge picked — group below)"));
    if (m_face_group != nullptr) m_face_group->Enable(!have_edge);
    m_dressup_edge_label->Refresh();
}

void DesignPanel::update_fillet_gizmo()
{
    if (!m_viewport) return;
    // Only while the Fillet/Chamfer card is open AND a solid EDGE is the target. Face-group
    // dress-up (no picked edge) keeps the docked card with no in-canvas handle. The body centroid
    // comes from the transformed display mesh so it matches the (transformed) edge sample points.
    const bool ok = (m_active == Tool::Dressup) && m_sel_solid_edge >= 0
                    && m_sel_solid_body >= 0 && m_sel_solid_body < int(m_disp_body_meshes.size());
    if (!ok) { m_viewport->clear_fillet_gizmo(); return; }
    const Vec3d centroid = m_disp_body_meshes[m_sel_solid_body].bounding_box().center();
    m_viewport->begin_fillet_gizmo(centroid, m_dressup_size->GetValue());
}

// Push the active Hole card's plane + position + diameter/depth to the viewport gizmo.
// Grey the FEATURE buttons whose tool cannot run yet, and say why in the tooltip (o9j).
// A user reported the array controls as MISSING; they were not, but Pattern with no body
// accepted the click, opened nothing, and wrote its refusal somewhere other than where the click
// happened — from the user's seat that is indistinguishable from a dead button. A control that
// cannot act should look like it cannot act, before it is pressed.
//
// Only the three top-level buttons that carry a body-count guard are gated. The same guard also
// appears on rows INSIDE the flyouts, and those stay live: a drawer holds sketch-only entries too,
// so disabling the drawer would hide tools that are perfectly usable. Their refusal message is
// still written, and now next to the geometry.
//
// The keyboard shortcuts (Shift+N / Shift+X / Shift+B) deliberately keep running the guarded
// action rather than being gated: a key press has no greyed-out state to see, so the sentence is
// the only feedback there is.
// The FreeCAD icon of a verb when the app ships one (the ribbon draws the same), else the verb's own design_* glyph.
static std::string toolbox_icon(const DesignTool* v)
{
    const std::string fc = std::string("fc_") + v->id;
    if (boost::filesystem::exists(Slic3r::var(fc + ".svg")) || v->icon == nullptr) return fc;
    return v->icon;
}

// One button per group of the Solid / Surface / Sketch ribbon tabs. The button runs the group's last-used variant (the key
// the ribbon saves under), the small arrow lists the others. The ribbon is only the table's second view: same verbs, same
// router (run_offer_action), same enable rule (verb_state).
void DesignPanel::build_toolbox()
{
    m_tb_tools = new wxBoxSizer(wxHORIZONTAL);
    AppConfig* cfg = wxGetApp().app_config;
    const auto icon_of = [](const DesignTool* v) { return toolbox_icon(v); };
    const std::vector<RibbonTab> tabs = build_ribbon_table();
    for (size_t ti : {size_t(0), size_t(1), size_t(2)}) {
        if (ti >= tabs.size() || tabs[ti].groups.empty()) continue;
        if (ti > 0) {
            m_tb_tools->AddSpacer(5);
            m_tb_tools->Add(new wxStaticLine(m_toolbar, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(1, 22)), wxLI_VERTICAL), 0, wxALIGN_CENTER_VERTICAL);
            m_tb_tools->AddSpacer(5);
        }
        for (const RibbonGroup& g : tabs[ti].groups) {
            m_toolbox.emplace_back();
            ToolboxBtn& tb = m_toolbox.back();
            tb.group = g.name;
            tb.verbs = g.verbs;
            tb.cur   = g.verbs.front();
            const std::string last = cfg->get("design_ribbon_last_" + g.name);
            for (const DesignTool* v : g.verbs) if (last == v->id) tb.cur = v;
            tb.btn = new ScalableButton(m_toolbar, wxID_ANY, icon_of(tb.cur), "", FromDIP(wxSize(33, 40)), wxDefaultPosition,
                                        wxBU_EXACTFIT | wxBORDER_NONE, false, 26);
            tb.btn->SetBackgroundColour(dp_ribbon_bg());
            tb.btn->Bind(wxEVT_ENTER_WINDOW, [b = tb.btn](wxMouseEvent& e) { if (b->IsEnabled()) { b->SetBackgroundColour(dp_ribbon_hover()); b->Refresh(); } e.Skip(); });
            tb.btn->Bind(wxEVT_LEAVE_WINDOW, [b = tb.btn](wxMouseEvent& e) { b->SetBackgroundColour(dp_ribbon_bg()); b->Refresh(); e.Skip(); });
            const size_t idx = m_toolbox.size() - 1;
            auto run = [this, cfg, idx](const DesignTool* v) {
                ToolboxBtn& t = m_toolbox[idx];
                t.cur = v;
                if (t.verbs.size() > 1) cfg->set("design_ribbon_last_" + t.group, v->id);
                t.btn->SetBitmap_(toolbox_icon(v));
                const std::string action = v->action ? v->action : "";
                CallAfter([this, action] { run_offer_action(action.c_str()); });
            };
            tb.btn->Bind(wxEVT_BUTTON, [this, idx, run](wxCommandEvent&) { run(m_toolbox[idx].cur); });
            m_tb_tools->Add(tb.btn, 0, wxALIGN_CENTER_VERTICAL, 0);
            if (g.verbs.size() > 1) {
                tb.arrow = new ScalableButton(m_toolbar, wxID_ANY, "drop_down", "", FromDIP(wxSize(12, 40)), wxDefaultPosition,
                                              wxBU_EXACTFIT | wxBORDER_NONE, false, 10);
                tb.arrow->SetBackgroundColour(dp_ribbon_bg());
                tb.arrow->SetToolTip(wxString::FromUTF8(g.name.c_str()));
                tb.arrow->Bind(wxEVT_BUTTON, [this, idx, run](wxCommandEvent&) {
                    wxMenu menu;
                    const ToolboxBtn& t = m_toolbox[idx];
                    for (size_t i = 0; i < t.verbs.size(); ++i) {
                        wxMenuItem* it = menu.Append(int(i) + 1, wxString::FromUTF8(t.verbs[i]->name));
                        const auto st = verb_state(*t.verbs[i]);
                        it->Enable(st.enabled && t.verbs[i]->action != nullptr);
                    }
                    menu.Bind(wxEVT_MENU, [this, idx, run](wxCommandEvent& e) { run(m_toolbox[idx].verbs[size_t(e.GetId() - 1)]); });
                    m_toolbar->PopupMenu(&menu);
                });
                m_tb_tools->Add(tb.arrow, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 2);
            } else {
                m_tb_tools->AddSpacer(FromDIP(2));
            }
        }
    }
    // The enable state follows the selection, the mode and the document; those change in too many places to hook each,
    // and the rule is cheap (a counter walk), so it is polled while the tab is on screen.
    m_toolbox_timer.SetOwner(this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { if (IsShownOnScreen()) update_toolbox(); }, m_toolbox_timer.GetId());
    m_toolbox_timer.Start(250);
    update_toolbox();
}

void DesignPanel::update_toolbox()
{
    for (ToolboxBtn& t : m_toolbox) {
        bool any = false;
        const DesignTool* shown = t.cur;
        const auto st = verb_state(*t.cur);
        any = st.enabled && t.cur->action != nullptr;
        if (!any) for (const DesignTool* v : t.verbs) { const auto s = verb_state(*v); if (s.enabled && v->action != nullptr) { any = true; break; } }
        if (t.btn->IsEnabled() != any) t.btn->Enable(any);
        if (t.arrow != nullptr && t.arrow->IsEnabled() != any) t.arrow->Enable(any);
        const std::string why = !st.why.empty() ? st.why : (shown->refusal ? std::string(shown->refusal) : std::string());
        const wxString tip = wxString::FromUTF8(shown->name) + (any || why.empty() ? wxString() : wxString(" — ") + wxString::FromUTF8(why.c_str()));
        if (t.btn->GetToolTipText() != tip) t.btn->SetToolTip(tip);
    }
}

void DesignPanel::update_body_gates()
{
    const int n = int(m_doc.bodies.size());
    for (const BodyGate& g : m_body_gates) {
        if (g.btn == nullptr) continue;
        const bool live = n >= g.min_bodies;
        g.btn->Enable(live);
        g.btn->SetToolTip(live ? g.tip_live : g.tip_gated);
    }
}

// Self-gates: clears the gizmo unless the Hole card is open.
void DesignPanel::update_hole_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Hole) { m_viewport->clear_hole_gizmo(); return; }
    const SketchPlane plane = hole_plane();
    m_viewport->set_hole_face_bounds(m_hole_has_bounds, m_hole_umin, m_hole_umax,
                                     m_hole_vmin, m_hole_vmax);
    m_viewport->begin_hole_gizmo(plane,
                                 m_hole_x->GetValue(), m_hole_y->GetValue(),
                                 m_hole_diameter->GetValue(), m_hole_depth->GetValue(),
                                 m_hole_through->GetValue());
}

// Push the active Thread card's plane + position + radius/length to the viewport gizmo.
// Self-gates: clears the gizmo unless the Thread card is open.
void DesignPanel::update_thread_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Thread) { m_viewport->clear_thread_gizmo(); return; }
    const SketchPlane plane = thread_plane();
    m_viewport->begin_thread_gizmo(plane,
                                   m_thread_x->GetValue(), m_thread_y->GetValue(),
                                   m_thread_radius->GetValue() * 0.5, m_thread_height->GetValue());
}

// Anchor an inward thickness arrow at the picked open face's centroid (along -outward-normal).
// Self-gates: clears unless the Shell card is open AND a face is picked. The face centroid/normal
// come from the kernel shape, then carry the body's display-only Move transform.
void DesignPanel::update_shell_gizmo()
{
    if (!m_viewport) return;
    const int b = m_sel_solid_body;
    const bool ok = (m_active == Tool::Shell) && m_sel_solid_face >= 0
                    && b >= 0 && b < int(m_doc.bodies.size());
    if (!ok) { m_viewport->clear_shell_gizmo(); return; }
    const TopoDS_Face fc = GeometryEngine::face_by_index(m_doc.bodies[b].shape, m_sel_solid_face);
    if (fc.IsNull()) { m_viewport->clear_shell_gizmo(); return; }
    Vec3d c = GeometryEngine::face_centroid_world(fc);
    Vec3d n = GeometryEngine::face_normal_world(fc);
    sync_body_xform();
    if (b < int(m_body_xform.size())) {
        c = m_body_xform[b] * c;
        n = m_body_xform[b].linear() * n;
    }
    if (n.norm() < 1e-9) { m_viewport->clear_shell_gizmo(); return; }
    // Arrow points inward (into the wall): -outward normal.
    m_viewport->begin_shell_gizmo(c, (-n).normalized(), m_shell_thickness->GetValue());
}

int DesignPanel::default_revolve_axis_entity(const std::vector<SketchEntity>& ents)
{
    int centerline = -1, centerlines = 0;
    for (int i = 0; i < int(ents.size()); ++i)
        if (ents[i].type == SketchEntity::Type::Line && ents[i].construction) { centerline = i; ++centerlines; }
    return centerlines == 1 ? centerline : -1;
}

template<class C> void DesignPanel::fill_revolve_axes(C* combo, std::vector<int>& ents, int sketch_ref, int axis, int entity)
{
    combo->Clear();
    ents.clear();
    combo->Append(_L("Plane X"));
    combo->Append(_L("Plane Y"));
    const bool has_sketch = sketch_ref >= 0 && sketch_ref < int(m_doc.features.size());
    if (has_sketch) {
        const std::vector<SketchEntity>& es = m_doc.features[sketch_ref].entities;
        for (int i = 0; i < int(es.size()); ++i) {
            if (es[i].type != SketchEntity::Type::Line)
                continue;
            // Named as the constraint list names entities (E0, E1, …), so the two agree.
            combo->Append(es[i].construction ? wxString::Format(_L("Centerline E%d"), i)
                                             : wxString::Format(_L("Line E%d"), i));
            ents.push_back(i);
        }
    }
    const bool fresh = entity == -2;
    if (fresh)
        entity = has_sketch ? default_revolve_axis_entity(m_doc.features[sketch_ref].entities) : -1;
    int sel = fresh ? wxNOT_FOUND : axis == 1 ? 1 : 0;   // a fresh list shows no axis until one is chosen
    for (int k = 0; k < int(ents.size()); ++k)
        if (ents[k] == entity) sel = 2 + k;
    combo->SetSelection(sel);
}

template<class C> void DesignPanel::read_revolve_axis(C* combo, const std::vector<int>& ents, int& axis, int& entity)
{
    const int sel = combo->GetSelection();
    axis   = sel == 1 ? 1 : 0;
    entity = sel >= 2 && sel - 2 < int(ents.size()) ? ents[sel - 2] : -1;
}


void DesignPanel::init_sweep_picks(int sk)
{
    m_sweep_profile_ref = sk;
    m_sweep_path_ref    = -1;   // fresh sweep: default the picker to the first sketch
    m_sweep_profile_loop.clear(); m_sweep_profile_face = m_sweep_profile_face_body = -1;
    // The selected sketch is an open curve: it cannot be a profile, it is the PATH (the path list leaves out the profile, so left as
    // the profile it could never be chosen). The profile is then the latest closed sketch, or a face clicked later.
    if (sk >= 0 && CadDocument::sketch_closed_loops(m_doc.features[sk]).empty()) {
        m_sweep_path_ref    = sk;
        m_sweep_profile_ref = -1;
        for (int i = int(m_doc.features.size()) - 1; i >= 0; --i)
            if (i != sk && m_doc.features[i].type == CadFeatureType::Sketch && !CadDocument::sketch_closed_loops(m_doc.features[i]).empty()) {
                m_sweep_profile_ref = i;
                break;
            }
    }
}

void DesignPanel::fill_sweep_paths()
{
    // Every Sketch feature except the profile itself; the feature index rides in the entry's client data. Pre-select the stored
    // path (re-edit), else the first available sketch.
    m_sweep_path->Clear();
    int sel_idx = wxNOT_FOUND;
    for (int i = 0; i < int(m_doc.features.size()); ++i) {
        const CadFeature& sf = m_doc.features[i];
        // A 3D sketch or a helix is a path too (the curve is what a Sweep follows); neither has a profile role.
        if ((sf.type != CadFeatureType::Sketch && sf.type != CadFeatureType::Sketch3D && sf.type != CadFeatureType::Helix) || i == m_sweep_profile_ref) continue;
        const int pos = combo_append_index(m_sweep_path, wxString::FromUTF8(sf.name), i);
        if (i == m_sweep_path_ref) sel_idx = pos;
    }
    if (sel_idx != wxNOT_FOUND) m_sweep_path->SetSelection(sel_idx);
    else if (m_sweep_path->GetCount() > 0) m_sweep_path->SetSelection(0);
}

void DesignPanel::arm_slot(SlotField* s)
{
    m_armed_slot = s;
    sync_slots();
    if (m_viewport) m_viewport->request_repaint();
}

// Names the sketch lines the way the axis list does, so the slot and the list say the same thing.
void DesignPanel::sync_slots()
{
    struct Rev { SlotField* prof; SlotField* axis; CardText* hint; ChoiceField* combo; int sketch; bool chosen; };
    const Rev rv = m_active == Tool::Revolve
        ? Rev{m_revolve_profile_slot, m_revolve_axis_slot, m_revolve_hint, m_revolve_axis, m_revolve_sketch_ref, m_revolve_axis_chosen}
        : m_active == Tool::SurfaceRevolve
        ? Rev{m_surf_revolve_profile_slot, m_surf_revolve_axis_slot, m_surf_revolve_hint, m_surf_revolve_axis, m_surf_revolve_sketch_ref, m_surf_revolve_axis_chosen}
        : Rev{nullptr, nullptr, nullptr, nullptr, -1, false};
    // the references the one-sketch tools show follow what is chosen, not what was chosen when the card opened
    const auto sketch_name = [this](int ref) {
        return ref >= 0 && ref < int(m_doc.features.size()) ? wxString::FromUTF8(m_doc.features[ref].name) : wxString();
    };
    const auto sketch_label = [&](int ref) { const wxString n = sketch_name(ref); return n.IsEmpty() ? _L("Sketch: —") : wxString::Format(_L("Sketch: %s"), n); };
    if (m_active == Tool::Extrude && m_extrude_sketch_label != nullptr)
        m_extrude_sketch_label->SetLabel(m_extrude_face_src >= 0 ? wxString::Format(_L("Face %d (push/pull)"), m_extrude_face_src)
                                                                 : sketch_label(m_extrude_sketch_ref));
    if (m_active == Tool::SurfaceExtrude && m_surf_extrude_sketch_label != nullptr) m_surf_extrude_sketch_label->SetLabel(sketch_label(m_surf_extrude_sketch_ref));
    if (m_active == Tool::SurfaceFill && m_surf_fill_sketch_label != nullptr)       m_surf_fill_sketch_label->SetLabel(sketch_label(m_surf_fill_sketch_ref));
    if (m_active == Tool::Sweep && m_sweep_profile_slot != nullptr) {
        m_sweep_profile_slot->SetLabel(m_sweep_profile_face >= 0 ? wxString::Format(_L("Face %d"), m_sweep_profile_face)
                                       : m_sweep_profile_loop.empty() ? sketch_name(m_sweep_profile_ref)
                                       : sketch_name(m_sweep_profile_ref) + _L(" (one shape)"));
        m_sweep_profile_slot->SetActive(m_armed_slot == m_sweep_profile_slot);
    }
    if (rv.prof == nullptr) { if (m_active != Tool::Sweep) m_armed_slot = nullptr; return; }
    const bool have = rv.sketch >= 0 && rv.sketch < int(m_doc.features.size());
    rv.prof->SetLabel(have ? wxString::FromUTF8(m_doc.features[rv.sketch].name) : wxString());
    const int sel = rv.combo != nullptr ? rv.combo->GetSelection() : -1;
    rv.axis->SetLabel(sel >= 0 && rv.chosen ? rv.combo->GetString(unsigned(sel)) : wxString());
    rv.prof->SetActive(m_armed_slot == rv.prof);
    rv.axis->SetActive(m_armed_slot == rv.axis);
    wxString h;
    if (m_armed_slot == rv.prof)      h = _L("Click the sketch to revolve in the viewport.");
    else if (m_armed_slot == rv.axis) h = _L("Click a line of the sketch to turn about, or choose Plane X / Plane Y in the list.");
    else if (!have)                   h = _L("Pick the profile: click the Profile box, then a sketch.");
    rv.hint->SetLabel(h);
    rv.hint->Show(!h.IsEmpty());
}

// A click on a committed sketch while a revolve card is open. A line of the profile sketch goes to the axis when the axis slot
// is armed; any other click on a sketch makes it the profile (and re-reads the lines it offers as axes).
bool DesignPanel::sketch_take_pick(int feat, int entity)
{
    const bool surf = m_active == Tool::SurfaceRevolve;
    if (feat < 0 || feat >= int(m_doc.features.size()) || m_doc.features[feat].type != CadFeatureType::Sketch) return false;
    if (m_active == Tool::SurfaceExtrude || m_active == Tool::SurfaceFill) {   // one sketch is all they take: the click names it
        (m_active == Tool::SurfaceExtrude ? m_surf_extrude_sketch_ref : m_surf_fill_sketch_ref) = feat;
        return true;
    }
    if (m_active == Tool::Sweep) {
        if (m_armed_slot != m_sweep_profile_slot) return false;   // otherwise the click names the path (the handler below)
        // A sketch with several closed shapes: the click names ONE (the stroke it hit, or the region it landed in), as in a loft.
        std::vector<int> loop;
        const auto loops = CadDocument::sketch_closed_loops(m_doc.features[feat]);
        if (loops.size() > 1) {
            const std::vector<SketchEntity> inside = entity < 0 ? m_viewport->selected_loop_entities() : std::vector<SketchEntity>{};
            const auto& ents = m_doc.features[feat].entities;
            const auto same = [](const SketchEntity& a, const SketchEntity& b) {
                return a.type == b.type && a.p0 == b.p0 && a.p1 == b.p1 && a.center == b.center && a.radius == b.radius;
            };
            for (const auto& l : loops) {
                for (int id : l)
                    if (id == entity || (!inside.empty() && id >= 0 && id < int(ents.size()) && same(ents[size_t(id)], inside.front()))) { loop = l; break; }
                if (!loop.empty()) break;
            }
            if (loop.empty()) {
                set_status(StatusKind::Warning, _L("This sketch has several closed shapes: click the outline or the inside of the one to sweep"));
                return true;
            }
        }
        m_sweep_profile_ref = feat;
        m_sweep_profile_loop = loop;
        m_sweep_profile_face = m_sweep_profile_face_body = -1;
        m_sweep_path_ref    = -1;
        fill_sweep_paths();
        m_armed_slot = nullptr;
        return true;
    }
    if (m_active != Tool::Revolve && !surf) return false;
    int&         ref  = surf ? m_surf_revolve_sketch_ref : m_revolve_sketch_ref;
    ChoiceField* ax   = surf ? m_surf_revolve_axis : m_revolve_axis;
    auto&        ents = surf ? m_surf_revolve_axis_ents : m_revolve_axis_ents;
    SlotField*   as   = surf ? m_surf_revolve_axis_slot : m_revolve_axis_slot;
    if (m_armed_slot == as) {
        if (feat != ref || entity < 0) {
            set_status(StatusKind::Warning, _L("The axis is a line of the profile sketch — click one of its lines"));
            return true;
        }
        for (int k = 0; k < int(ents.size()); ++k)
            if (ents[k] == entity) {
                ax->SetSelection(2 + k);
                (surf ? m_surf_revolve_axis_chosen : m_revolve_axis_chosen) = true;
                m_armed_slot = nullptr;
                return true;
            }
        set_status(StatusKind::Warning, _L("That is not a straight line — click a line of the sketch"));
        return true;
    }
    ref = feat;
    fill_revolve_axes(ax, ents, ref, 0, -2);
    const bool chosen = ax->GetSelection() >= 2;   // the sketch's lone centerline
    (surf ? m_surf_revolve_axis_chosen : m_revolve_axis_chosen) = chosen;
    m_armed_slot = chosen ? nullptr : as;   // else the axis is the next reference to give
    return true;
}

void DesignPanel::update_revolve_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Revolve
        || m_revolve_sketch_ref < 0 || m_revolve_sketch_ref >= int(m_doc.features.size())) {
        m_viewport->clear_revolve_gizmo();
        return;
    }
    const CadFeature& sk = m_doc.features[m_revolve_sketch_ref];
    // Profile centroid in sketch coords (same rule as the Extrude gizmo: average entity centres,
    // else profile points, else the plane origin for primitive shapes).
    Vec2d centroid(0, 0);
    if (!sk.entities.empty()) {
        Vec2d acc(0, 0); int n = 0;
        for (const SketchEntity& e : sk.entities) {
            if (e.construction) continue;   // a centerline is the axis, not part of the profile
            switch (e.type) {
            case SketchEntity::Type::Line:    acc += 0.5 * (e.p0 + e.p1); ++n; break;
            case SketchEntity::Type::Arc:
            case SketchEntity::Type::EllipseArc:
            case SketchEntity::Type::Circle:
            case SketchEntity::Type::Ellipse: acc += e.center; ++n; break;
            case SketchEntity::Type::Point:   acc += e.p0; ++n; break;
            case SketchEntity::Type::BSpline:
                if (!e.ctrl.empty()) {
                    Vec2d s(0, 0); for (const Vec2d& q : e.ctrl) s += q;
                    acc += s / double(e.ctrl.size()); ++n;
                }
                break;
            }
        }
        if (n > 0) centroid = acc / double(n);
    } else if (!sk.profile.points.empty()) {
        for (const Vec2d& p : sk.profile.points) centroid += p;
        centroid /= double(sk.profile.points.size());
    }
    // The axis as the kernel resolves it (revolve_axis_of): the picked line, else plane X / Y.
    int axis = 0, axis_entity = -1;
    read_revolve_axis(m_revolve_axis, m_revolve_axis_ents, axis, axis_entity);
    Vec3d ax_o = sk.plane.origin, ax_d = axis == 1 ? sk.plane.y_axis : sk.plane.x_axis;
    if (axis_entity >= 0 && axis_entity < int(sk.entities.size())
        && (sk.entities[axis_entity].p1 - sk.entities[axis_entity].p0).norm() > 1e-9) {
        ax_o = sk.plane.to_world(sk.entities[axis_entity].p0);
        ax_d = sk.plane.to_world(sk.entities[axis_entity].p1) - ax_o;
    }
    m_viewport->begin_revolve_gizmo(sk.plane, centroid, ax_o, ax_d.normalized(),
                                    m_revolve_angle->GetValue(), m_revolve_flip->GetValue());
}

void DesignPanel::update_draft_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Draft || m_sel_solid_face < 0 || m_sel_solid_body < 0
        || m_sel_solid_body >= int(m_doc.bodies.size())) {
    m_viewport->clear_draft_gizmo();
        return;
    }
    // A face picked in the model before the feature a card edits can be one the model shown does not have.
    const TopoDS_Face f = GeometryEngine::face_by_index(m_doc.bodies[m_sel_solid_body].shape, m_sel_solid_face);
    if (f.IsNull()) {
        m_viewport->clear_draft_gizmo();
        return;
    }
    const Vec3d c = GeometryEngine::face_centroid_world(f);
    const Vec3d n = GeometryEngine::face_normal_world(f);
    m_viewport->set_draft_gizmo(c, n, m_draft_angle->GetValue());
}

void DesignPanel::update_cut_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Cut) { m_viewport->clear_cut_gizmo(); return; }
    const int bi = m_cut_target ? m_cut_target->GetSelection() : -1;
    if (bi < 0 || bi >= int(m_doc.bodies.size()) || bi >= int(m_doc.display_body_meshes.size())) {
        m_viewport->clear_cut_gizmo();
        return;
    }
    const SketchPlane plane = plane_from_choice(m_cut_plane->GetSelection());
    const BoundingBoxf3 bb = m_doc.display_body_meshes[bi].bounding_box();
    const Vec3d center = bb.center();
    const double half = std::max(0.5 * (bb.max - bb.min).norm(), 10.0);
    m_viewport->set_cut_gizmo(plane, m_cut_offset->GetValue(), center, half);
}

void DesignPanel::update_operand_highlight()
{
    if (!m_viewport) return;
    // default: nothing highlighted
    int bt = -1, bl = -1;
    std::vector<std::pair<int, ColorRGBA>> sk;
    if (m_active == Tool::Boolean) {
        if (m_bool_target) bt = m_bool_target->GetSelection();
        if (m_bool_tool)   bl = m_bool_tool->GetSelection();
    } else if (m_active == Tool::Sweep) {
        if (m_sweep_profile_ref >= 0) sk.emplace_back(m_sweep_profile_ref, ColorRGBA(0.30f, 0.85f, 1.0f, 1.0f)); // profile = cyan
        if (m_sweep_path_ref    >= 0) sk.emplace_back(m_sweep_path_ref,    ColorRGBA(1.00f, 0.40f, 0.90f, 1.0f)); // path = magenta
    } else if (m_active == Tool::Loft) {
        // checked rows of m_loft_list map to feature indices via m_loft_sketch_idx
        // (exactly as build_candidate(Tool::Loft) reads them).
        if (m_loft_list)
            for (unsigned i = 0; i < m_loft_list->GetCount(); ++i)
                if (m_loft_list->IsChecked(i) && i < m_loft_sketch_idx.size() && m_loft_sketch_idx[i] >= 0)
                    sk.emplace_back(m_loft_sketch_idx[i], ColorRGBA(0.40f, 0.90f, 0.50f, 1.0f)); // profiles = green
    }
    m_viewport->set_operand_bodies(bt, bl);
    m_viewport->set_highlight_sketches(std::move(sk));
}

void DesignPanel::update_pattern_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Pattern || m_doc.display_body_meshes.empty()) {
        m_viewport->clear_pattern_gizmo();
        return;
    }
    // Pattern operates in the default world XY plane (matches the kernel: linear along world X/Y,
    // circular about world Z through the origin). Anchor on the target body's bbox centre; if that
    // body carries a display-only Move transform, shift the plane origin + anchor by it so the
    // gizmo sits on the body where the ghost copies actually appear.
    const int b = (m_sel_solid_body >= 0 && m_sel_solid_body < int(m_doc.display_body_meshes.size()))
                  ? m_sel_solid_body : int(m_doc.display_body_meshes.size()) - 1;
    SketchPlane plane;   // world XY axes by default
    Vec3d base = m_doc.display_body_meshes[b].bounding_box().center();
    if (b < int(m_body_xform.size())) {
        plane.origin = m_body_xform[b].translation();
        base = m_body_xform[b] * base;
    }
    m_viewport->begin_pattern_gizmo(plane, base, m_pattern_type->GetSelection() == 1,
                                    int(m_pattern_count->GetValue()), m_pattern_dir->GetSelection(),
                                    m_pattern_spacing->GetValue(), m_pattern_angle->GetValue());
}

void DesignPanel::update_extrude_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Extrude && m_active != Tool::SurfaceExtrude
        && m_active != Tool::Thicken && m_active != Tool::Rib
        && m_active != Tool::SurfaceOffset && m_active != Tool::ThickenSurface) {
        m_viewport->clear_extrude_gizmo(); return;
    }

    // SurfaceOffset and ThickenSurface: one distance each, applied to a whole SHEET body chosen
    // from a combo. A sheet has no single normal, so there is no frame to anchor an arrow on —
    // which is why these were the two tools left with no handle at all.
    //
    // The way out is not to change what the tool operates on. Both still offset or thicken the
    // ENTIRE sheet named in the combo; the picked face only says WHERE TO STAND THE ARROW. So
    // the arrow appears whenever the user has a face of that sheet under selection, and its
    // absence costs nothing — the card alone still works exactly as before. Purely additive, so
    // no existing flow changes and there is no new precondition to learn.
    if (m_active == Tool::SurfaceOffset || m_active == Tool::ThickenSurface) {
        const bool off = (m_active == Tool::SurfaceOffset);
        const int sheet = sheet_choice_body(off ? m_surf_offset_body : m_surf_thicken_body);
        // Only when the picked face belongs to the sheet the tool will actually act on:
        // an arrow standing on a different body would name the wrong thing.
        if (sheet < 0 || sheet >= int(m_doc.bodies.size())
            || m_sel_solid_body != sheet || m_sel_solid_face < 0) {
            m_viewport->clear_extrude_gizmo(); return;
        }
        TopoDS_Face f = GeometryEngine::face_by_index(m_doc.bodies[sheet].shape, m_sel_solid_face);
        if (f.IsNull()) { m_viewport->clear_extrude_gizmo(); return; }
        SketchPlane plane = SketchPlane::from_face(f);
        Vec3d c = GeometryEngine::face_centroid_world(f);
        Vec3d n = GeometryEngine::face_normal_world(f);
        if (f.Orientation() == TopAbs_REVERSED) n = -n;
        sync_body_xform();
        if (sheet < int(m_body_xform.size())) {
            c = m_body_xform[sheet] * c;
            n = m_body_xform[sheet].linear() * n;
        }
        plane.origin = c;
        if (n.norm() > 1e-9) plane.normal = n.normalized();
        NumField* spin = off ? m_surf_offset_distance : m_surf_thicken_thickness;
        m_viewport->set_extrude_gizmo(plane, Vec2d(0, 0), spin ? spin->GetValue() : 0.0,
                                      0.0, false,
                                      !off && m_surf_thicken_flip && m_surf_thicken_flip->GetValue());
        return;
    }

    if (m_active == Tool::Rib) {
        // Rib's DEPTH is a distance along the sketch plane normal — the same arrow again,
        // anchored at the midpoint of the line the rib is built on rather than at a profile
        // centroid, because a rib's line is the whole profile.
        //
        // This covers only half of L2 for Rib: the THICKNESS is an in-plane offset either side
        // of that line and has no handle, which needs an affordance that does not exist yet.
        // Half a tool made draggable is still strictly better than none — the remaining half is
        // filed separately rather than left implied.
        const int ssel = m_rib_sketch ? m_rib_sketch->GetSelection() : wxNOT_FOUND;
        const int ref  = (ssel != wxNOT_FOUND)
                             ? int(reinterpret_cast<intptr_t>(m_rib_sketch->GetClientData(ssel))) : -1;
        if (ref < 0 || ref >= int(m_doc.features.size())) { m_viewport->clear_extrude_gizmo(); return; }
        const CadFeature& sk = m_doc.features[ref];
        const int ei = m_rib_entity ? m_rib_entity->GetValue() : 0;
        if (ei < 0 || ei >= int(sk.entities.size())) { m_viewport->clear_extrude_gizmo(); return; }
        const SketchEntity& e = sk.entities[ei];
        const Vec2d mid = (e.type == SketchEntity::Type::Line) ? Vec2d(0.5 * (e.p0 + e.p1))
                                                               : Vec2d(e.center);
        m_viewport->set_extrude_gizmo(sk.plane, mid,
                                      m_rib_depth ? m_rib_depth->GetValue() : 0.0,
                                      0.0, false, false);
        return;
    }

    if (m_active == Tool::SurfaceExtrude) {
        const int ref = m_surf_extrude_sketch_ref;
        if (ref < 0 || ref >= int(m_doc.features.size())) { m_viewport->clear_extrude_gizmo(); return; }
        const CadFeature& sk = m_doc.features[ref];
        Vec2d c(0, 0);
        if (!sk.profile.points.empty()) {
            for (const Vec2d& p : sk.profile.points) c += p;
            c /= double(sk.profile.points.size());
        }
        m_viewport->set_extrude_gizmo(sk.plane, c,
                                      m_surf_extrude_distance ? m_surf_extrude_distance->GetValue() : 0.0,
                                      0.0, false, false);
        return;
    }

    if (m_active == Tool::Thicken) {
        const int b = m_sel_solid_body;
        if (b < 0 || b >= int(m_doc.bodies.size()) || m_sel_solid_face < 0) {
            m_viewport->clear_extrude_gizmo(); return;
        }
        TopoDS_Face f = GeometryEngine::face_by_index(m_doc.bodies[b].shape, m_sel_solid_face);
        if (f.IsNull()) { m_viewport->clear_extrude_gizmo(); return; }
        SketchPlane plane = SketchPlane::from_face(f);
        Vec3d c = GeometryEngine::face_centroid_world(f);
        Vec3d n = GeometryEngine::face_normal_world(f);
        if (f.Orientation() == TopAbs_REVERSED) n = -n;   // outward
        sync_body_xform();
        if (b < int(m_body_xform.size())) { c = m_body_xform[b] * c; n = m_body_xform[b].linear() * n; }
        plane.origin = c;
        if (n.norm() > 1e-9) plane.normal = n.normalized();
        m_viewport->set_extrude_gizmo(plane, Vec2d(0, 0),
                                      m_thicken_thickness ? m_thicken_thickness->GetValue() : 0.0,
                                      0.0, false,
                                      m_thicken_flip && m_thicken_flip->GetValue());
        return;
    }

    SketchPlane plane;
    std::vector<SketchEntity> ents;
    Vec2d centroid(0, 0);
    bool  have = false, have_centroid = false;
    m_viewport->set_extrude_signed(false);   // only a picked FACE may be pulled both ways
    if (extrude_uses_loop()) {
        plane = m_doc.features[m_extrude_sketch_ref].plane;
        ents  = m_viewport->selected_loop_entities();
        have  = true;
    } else if (m_extrude_sketch_ref >= 0 && m_extrude_sketch_ref < int(m_doc.features.size())) {
        const CadFeature& sk = m_doc.features[m_extrude_sketch_ref];
        plane = sk.plane;
        ents  = sk.entities;
        have  = true;
        if (ents.empty() && !sk.profile.points.empty()) {
            for (const Vec2d& p : sk.profile.points) centroid += p;
            centroid /= double(sk.profile.points.size());
            have_centroid = true;
        }
        // Primitive shape sketches (no entities/profile) are centred at the plane origin -> (0,0).
    } else if (m_extrude_face_src >= 0 && !m_doc.bodies.empty()) {
        // Face-as-profile (push/pull): anchor the arrow at the picked face's CENTROID, pointing
        // along its outward normal. The face id is LOCAL to the owner body — route_feature reads
        // it from `context` (the target, else the last body) — so look it up on that SAME body,
        // never the whole-document compound (m_doc.body). from_face's plane origin sits at the
        // plane's canonical point near the world origin, NOT on the face, so an arrow placed there
        // would land on the bed. Carry the body's display Move transform so the arrow sits where
        // the body is actually shown.
        const int b = int(m_doc.bodies.size()) - 1;   // matches route_feature's default context
        TopoDS_Face srcf = GeometryEngine::face_by_index(m_doc.bodies[b].shape, m_extrude_face_src);
        if (!srcf.IsNull()) {
            plane = SketchPlane::from_face(srcf);
            Vec3d c = GeometryEngine::face_centroid_world(srcf);
            Vec3d n = GeometryEngine::face_normal_world(srcf);
            if (srcf.Orientation() == TopAbs_REVERSED) n = -n;   // outward, matches the kernel push
            sync_body_xform();
            if (b < int(m_body_xform.size())) { c = m_body_xform[b] * c; n = m_body_xform[b].linear() * n; }
            plane.origin = c;
            if (n.norm() > 1e-9) plane.normal = n.normalized();
            have = true;
            // Push/pull: the arrow may go past the face into the body. The sign picks the operation
            // (out = Join, in = Cut) in the kernel, so the drag needs no mode switch.
            m_viewport->set_extrude_signed(true);
        }
    }
    if (!have) { m_viewport->clear_extrude_gizmo(); return; }

    if (!ents.empty()) {
        Vec2d acc(0, 0); int n = 0;
        for (const SketchEntity& e : ents) {
            switch (e.type) {
            case SketchEntity::Type::Line:    acc += 0.5 * (e.p0 + e.p1); ++n; break;
            case SketchEntity::Type::Arc:
            case SketchEntity::Type::EllipseArc:
            case SketchEntity::Type::Circle:
            case SketchEntity::Type::Ellipse: acc += e.center; ++n; break;
            case SketchEntity::Type::Point:   acc += e.p0; ++n; break;
            case SketchEntity::Type::BSpline:
                if (!e.ctrl.empty()) {
                    Vec2d s(0, 0); for (const Vec2d& q : e.ctrl) s += q;
                    acc += s / double(e.ctrl.size()); ++n;
                }
                break;
            }
        }
        if (n > 0) { centroid = acc / double(n); have_centroid = true; }
    }
    (void)have_centroid;   // centroid defaults to (0,0) for primitive sketches

    const ExtrudeEnd end = static_cast<ExtrudeEnd>(m_extrude_end->GetSelection());
    m_viewport->set_extrude_gizmo(plane, centroid,
                                  m_distance->GetValue(), m_distance2->GetValue(),
                                  end == ExtrudeEnd::TwoSided, m_flip->GetValue());
}

void DesignPanel::refresh_datum_planes()
{
    if (!m_viewport) return;
    std::vector<SketchPlane> dplanes;
    { PhaseLog t("planes.resolve_datum"); for (const auto& dp : m_doc.resolve_datum_planes()) dplanes.push_back(dp.second); }
    // Parallel per-plane extents, in the SAME order resolve_datum_planes emits
    // (enabled Plane features, document order), so each datum draws at its u/v size.
    std::vector<Vec2d> dsizes;
    for (const auto& f : m_doc.features)
        if (f.type == CadFeatureType::Plane && f.enabled)
            dsizes.emplace_back(f.plane_u_size, f.plane_v_size);
    { PhaseLog t("planes.set_datum"); m_viewport->set_datum_planes(std::move(dplanes), std::move(dsizes)); }
    { PhaseLog t("planes.mate_connectors"); refresh_mate_connectors(); }
}

// Feed the connector frames to the viewport. resolve_datum_coordsys() emits them in document order
// over enabled CoordSys features, so the feature index can be recovered by walking the same filter —
// which is what tells us whether a given frame is the one the open Mate card will DRIVE.
void DesignPanel::refresh_mate_connectors()
{
    if (!m_viewport) return;
    // Polarity is a property of the MATE, not of an open dialog: a connector that some committed
    // mate drives must read as driven whenever it is on screen, or the glyph only tells the truth
    // while a card happens to be open. The card, when open, wins — it is the live intent.
    std::map<int, int> role_by_feature;                       // feature index -> 1 fixed, 2 driven
    for (const CadFeature& mf : m_doc.features) {
        if (mf.type != CadFeatureType::Mate || !mf.enabled) continue;
        if (mf.mate_cs_a >= 0) role_by_feature[mf.mate_cs_a] = 1;
        if (mf.mate_cs_b >= 0) role_by_feature[mf.mate_cs_b] = 2;
    }
    const int cs_a = (m_active == Tool::Mate && m_mate_cs_a) ? m_mate_cs_a->GetSelection() : -1;
    const int cs_b = (m_active == Tool::Mate && m_mate_cs_b) ? m_mate_cs_b->GetSelection() : -1;

    std::vector<DesignSketchTool::MateConnectorGlyph> out;
    // Origins, keyed both ways: a committed mate names its connectors by FEATURE index, the open
    // card's combos by ordinal. Only resolved frames land here, so an unresolved end simply draws
    // no pair line rather than a line to the origin of the world.
    std::map<int, Vec3d> origin_by_feature, origin_by_ordinal;
    const auto frames = m_doc.resolve_datum_coordsys();
    size_t k = 0;
    for (size_t i = 0; i < m_doc.features.size() && k < frames.size(); ++i) {
        const CadFeature& f = m_doc.features[i];
        if (f.type != CadFeatureType::CoordSys || !f.enabled) continue;
        const auto& fr = frames[k];
        const int ordinal = int(k);
        ++k;
        if (!fr.error.empty()) continue;               // unresolved: draw nothing, never a guess
        DesignSketchTool::MateConnectorGlyph g;
        g.origin = fr.origin;
        g.x      = fr.x;
        g.y      = fr.y;
        const auto it = role_by_feature.find(int(i));
        g.role   = (ordinal == cs_b) ? 2 : (ordinal == cs_a ? 1
                 : (it != role_by_feature.end() ? it->second : 0));
        // A face-only connector whose face gave no usable in-plane edge fell back to the hint; that
        // is the case the glyph has to confess rather than absorb.
        g.roll_undefined = (f.coordsys_type == CoordSysType::FaceAndDirection
                            && f.coordsys_edge < 0);
        origin_by_feature[int(i)] = g.origin;
        origin_by_ordinal[ordinal] = g.origin;
        out.push_back(g);
    }

    std::vector<std::pair<Vec3d, Vec3d>> links;
    auto add_link = [&links](const std::map<int, Vec3d>& m, int a, int b) {
        const auto ia = m.find(a), ib = m.find(b);
        if (ia != m.end() && ib != m.end()) links.emplace_back(ia->second, ib->second);
    };
    for (const CadFeature& mf : m_doc.features)
        if (mf.type == CadFeatureType::Mate && mf.enabled)
            add_link(origin_by_feature, mf.mate_cs_a, mf.mate_cs_b);
    if (cs_a >= 0 && cs_b >= 0 && cs_a != cs_b)
        add_link(origin_by_ordinal, cs_a, cs_b);           // the live pick, not yet committed

    m_viewport->set_mate_connectors(std::move(out));
    m_viewport->set_mate_links(std::move(links));
}

void DesignPanel::update_datum_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Plane) { m_viewport->clear_datum_gizmo(); update_reference_planes(); return; }

    // Resolve the candidate plane's FRAME against the doc. resolve_datum_planes() is const and
    // doesn't rebuild bodies, so transiently swap/append the candidate to read its resolved frame,
    // then restore — works for both a fresh (uncommitted) plane and an edit of a committed one.
    CadFeature f = build_candidate(Tool::Plane);
    const bool editing = (m_edit_index >= 0 && m_edit_index < int(m_doc.features.size()) &&
                          m_doc.features[m_edit_index].type == CadFeatureType::Plane);
    CadFeature saved;
    int slot;
    if (editing) { saved = m_doc.features[m_edit_index]; m_doc.features[m_edit_index] = f; slot = m_edit_index; }
    else         { m_doc.features.push_back(f); slot = int(m_doc.features.size()) - 1; }

    auto datums = m_doc.resolve_datum_planes();
    // Ordinal of `slot` among enabled Plane features = its index in the resolved list.
    int ord = -1;
    for (int i = 0; i <= slot; ++i)
        if (m_doc.features[i].type == CadFeatureType::Plane && m_doc.features[i].enabled) ++ord;
    const bool ok = (ord >= 0 && ord < int(datums.size()));
    SketchPlane frame; if (ok) frame = datums[ord].second;

    if (editing) m_doc.features[m_edit_index] = saved; else m_doc.features.pop_back();

    if (!ok) { m_viewport->clear_datum_gizmo(); update_reference_planes(); return; }

    // Offset arrow anchor = the base/face origin (datum origin walked back along its normal by the
    // offset). Works for both Offset-from-base (no tilt) and Offset-from-face exactly.
    const Vec3d anchor   = frame.origin - frame.normal * f.plane_offset;
    const bool  offset_on = (f.plane_type == PlaneType::Offset);
    m_viewport->set_datum_gizmo(frame, f.plane_u_size, f.plane_v_size,
                                anchor, frame.normal, f.plane_offset, offset_on);
    update_reference_planes();   // base ghosts (origins + datums) follow the tool/model state
}

void DesignPanel::update_helix_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Helix) { m_viewport->clear_helix_gizmo(); return; }
    m_viewport->set_helix_gizmo(plane_from_choice(m_helix_plane->GetSelection()),
                                m_helix_radius ? m_helix_radius->GetValue() : 0.0,
                                m_helix_pitch  ? m_helix_pitch->GetValue()  : 1.0,
                                m_helix_height ? m_helix_height->GetValue() : 0.0,
                                m_helix_taper  ? m_helix_taper->GetValue()  : 0.0,
                                m_helix_left_handed && m_helix_left_handed->GetValue());
}

void DesignPanel::update_rib_gizmo()
{
    if (!m_viewport) return;
    if (m_active != Tool::Rib) { m_viewport->clear_rib_gizmo(); return; }
    // Same resolution the Tool::Rib branch of update_extrude_gizmo() uses — the depth arrow and
    // this share one sketch and one entity, and must never disagree about which line that is.
    const int ssel = m_rib_sketch ? m_rib_sketch->GetSelection() : wxNOT_FOUND;
    const int ref  = (ssel != wxNOT_FOUND)
                         ? int(reinterpret_cast<intptr_t>(m_rib_sketch->GetClientData(ssel))) : -1;
    if (ref < 0 || ref >= int(m_doc.features.size())) { m_viewport->clear_rib_gizmo(); return; }
    const CadFeature& sk = m_doc.features[ref];
    const int ei = m_rib_entity ? m_rib_entity->GetValue() : 0;
    if (ei < 0 || ei >= int(sk.entities.size())) { m_viewport->clear_rib_gizmo(); return; }
    const SketchEntity& e = sk.entities[ei];
    if (e.type != SketchEntity::Type::Line) { m_viewport->clear_rib_gizmo(); return; }   // rib is line-only
    m_viewport->set_rib_gizmo(sk.plane, e.p0, e.p1,
                              m_rib_thickness ? m_rib_thickness->GetValue() : 0.0);
}

// The XY/XZ/YZ reference planes and their axes. Single authority for the overlay
// (set/clear_base_pick): the Plane tool offers them with the datums as Offset bases; otherwise they
// are up while the Feature tree's Origin row shows them, and while a sketch plane is being chosen.
void DesignPanel::update_reference_planes()
{
    if (!m_viewport) return;
    // Default planes pass through the modeling origin (bed centre) — same point the kernel uses to
    // resolve XY/XZ/YZ datum bases, so the ghosts, the datums and new sketches all coincide.
    const Vec3d o = m_doc.modeling_origin;
    SketchPlane xy = SketchPlane::XY(); xy.origin += o;
    SketchPlane xz = SketchPlane::XZ(); xz.origin += o;
    SketchPlane yz = SketchPlane::YZ(); yz.origin += o;
    std::vector<SketchPlane> bp = { xy, xz, yz };
    std::vector<int>         bi = { 0, 1, 2 };
    std::vector<std::string> bl = { "XY", "XZ", "YZ" };

    if (m_active == Tool::Plane) {
        // Base picking only makes sense for the Offset method (others reference faces/edges).
        if (m_plane_type && (PlaneType)m_plane_type->GetSelection() == PlaneType::Offset) {
            auto datums = m_doc.resolve_datum_planes();   // already in world coords (origin applied)
            for (int i = 0; i < int(datums.size()); ++i) {
                bp.push_back(datums[i].second); bi.push_back(3 + i); bl.push_back(datums[i].first);
            }
            m_viewport->set_base_pick(std::move(bp), std::move(bi), std::move(bl));
        } else {
            m_viewport->clear_base_pick();
        }
        return;
    }
    // Up while Sketch waits for a plane to be picked (start_sketch), which the session it opens
    // takes away; a live session would draw none anyway (DesignSketchTool::draws_reference_axes).
    // They never block selection: clicking existing geometry wins, and a base-plane pick only
    // fires on a click that hit nothing else (see on_mouse fall-through).
    if (m_show_origin || m_choosing_sketch_plane) {
        // Datum planes are sketch planes too (RF47: loft between profiles on parallel planes). Row
        // 3+i is what ref_plane_name / plane_from_choice read back, so a pick lands on the same
        // datum the Plane card's base combo would name.
        const auto datums = m_doc.resolve_datum_planes();
        for (int i = 0; i < int(datums.size()); ++i) {
            bp.push_back(datums[i].second); bi.push_back(3 + i); bl.push_back(datums[i].first);
        }
        m_viewport->set_base_pick(std::move(bp), std::move(bi), std::move(bl));
    } else
        m_viewport->clear_base_pick();
}

void DesignPanel::set_origin_shown(bool on)
{
    m_show_origin = on;
    wxGetApp().app_config->set_bool("design_show_origin", m_show_origin);
    // A plane picked while they were up is not a selection once nobody can see it.
    if (!m_show_origin) drop_plane_pick();
    // Not an edit: a plane choice under way stays, and keeps its planes up.
    update_reference_planes();   // repaints
    refresh_pinned();   // the Origin row's eye
}

void DesignPanel::toggle_toolbar()
{
    m_show_toolbar = !m_show_toolbar;
    wxGetApp().app_config->set("design_show_toolbar", m_show_toolbar ? "1" : "0");
    apply_toolbar_visibility();
    refresh_pinned();   // the Toolbar row's eye
}

// The ribbon follows `m_show_toolbar` on top of its own on/off (design_imgui_ribbon): the same
// re-show the mode switch and set_imgui_ribbon do, without re-wiring the ribbon's callbacks.
void DesignPanel::apply_toolbar_visibility()
{
    if (m_viewport) m_viewport->set_ribbon_overlay(false);
    if (m_toolbar && m_toolbar->GetSizer()) {
        wxSizer* s = m_toolbar->GetSizer();
        const bool wx_groups = !m_imgui_ribbon && m_show_toolbar;
        s->Show(m_tb_feature,   wx_groups && m_ui_mode == UiMode::Feature, true);
        s->Show(m_tb_sketch,    wx_groups && m_ui_mode == UiMode::Sketch,  true);
        s->Show(m_tb_relations, wx_groups && (m_ui_mode == UiMode::Sketch || m_ui_mode == UiMode::Constrain), true);
        m_toolbar->Layout();
        m_toolbar->FitInside();
    }
    if (m_viewport) m_viewport->Refresh();
}

void DesignPanel::toggle_origin() { set_origin_shown(!m_show_origin); }

void DesignPanel::set_bed_shown(bool on)
{
    m_show_bed = on;
    wxGetApp().app_config->set_bool("design_show_bed", m_show_bed);
    if (m_viewport) m_viewport->set_show_bed(m_show_bed);   // repaints
    refresh_pinned();   // the Bed row's eye
}

void DesignPanel::toggle_bed() { set_bed_shown(!m_show_bed); }

// View switches, not history: a view toggle rebuilds these two rows and leaves the features
// alone. The label dims while its thing is hidden, as a hidden body's does.
void DesignPanel::refresh_pinned()
{
    std::vector<DesignRowList::Row> rows;
    auto add = [&rows](const char* icon, const wxString& label, bool shown, const wxString& tip) {
        DesignRowList::Action eye = eye_action(shown);
        eye.tip = tip;
        // A blank cell under the features' Delete, so the eye sits in the features' eye column.
        rows.push_back({ icon, label, {}, shown ? dp_item_text() : dp_item_dim(), { eye, {} } });
    };
    // In kOriginRow / kBedRow order.
    add("design_plane", _L("Origin"), m_show_origin, origin_toggle_text(m_show_origin));
    add("design_bed",   _L("Bed"),    m_show_bed,    bed_toggle_text(m_show_bed));
    add("design_edit",  _L("Toolbar"), m_show_toolbar, toolbar_toggle_text(m_show_toolbar));
    m_pinned->set_rows(std::move(rows));
}

void DesignPanel::start_sketch()
{
    if (m_ui_mode != UiMode::Feature) return;   // already sketching or constraining
    if (m_active != Tool::None || m_text_dlg != nullptr || body_move_pending()) {
        set_status(StatusKind::Info, _L("Finish or cancel what is open first"));
        return;
    }
    wxString where;
    if (sketch_plane_target(where)) {
        start_sketch_on_target(true);
        return;
    }
    // Nothing to sketch on yet: offer the planes and stay in Feature mode until one is picked
    // (set_on_datum_base_picked, set_on_solid_selection_changed).
    m_choosing_sketch_plane = true;
    update_reference_planes();
    update_action_bar();   // ✗ leaves the choice
    set_status(StatusKind::Info, sketch_plane_prompt());
}

// Snap targets for the 3D sketch: every body vertex, edge midpoint and circle centre, in world
// coordinates with the display move applied (what the user sees is what the cursor snaps to).
void DesignPanel::start_sketch3d()
{
    if (!m_viewport) return;
    if (m_ui_mode != UiMode::Feature || m_active != Tool::None || m_viewport->is_sketching()) {
        set_status(StatusKind::Info, _L("Finish or cancel what is open first"));
        return;
    }
    std::vector<Vec3d> targets;
    for (size_t b = 0; b < m_doc.bodies.size(); ++b) {
        const TopoDS_Shape& sh = m_doc.bodies[b].shape;
        if (sh.IsNull()) continue;
        const Transform3d xf = b < m_body_xform.size() ? m_body_xform[b] : Transform3d::Identity();
        auto add = [&](const gp_Pnt& p) { targets.push_back(xf * Vec3d(p.X(), p.Y(), p.Z())); };
        for (TopExp_Explorer ex(sh, TopAbs_VERTEX); ex.More(); ex.Next()) add(BRep_Tool::Pnt(TopoDS::Vertex(ex.Current())));
        for (const TopoDS_Edge& e : GeometryEngine::edges_of(sh)) {
            BRepAdaptor_Curve c(e);
            add(c.Value(0.5 * (c.FirstParameter() + c.LastParameter())));
            const GeometryEngine::CylinderFace circ = GeometryEngine::circle_of_edge(e);
            if (circ.ok) targets.push_back(xf * circ.base);
        }
        if (targets.size() > 20000) break;   // ponytail: cap, a huge mesh-derived body would stall every mouse move
    }
    m_viewport->set_on_sketch3d(
        [this](const std::vector<Vec3d>& pts, bool smooth) {
            m_doc.checkpoint();
            m_feature_counter++;
            m_doc.add_sketch3d(pts, smooth, false, feature_name(_L("3D Sketch")));
            if (!recompute_guarded(_L("Rebuilding model…")))
                set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
            else
                set_status(StatusKind::Ok, _L("3D sketch added — use it as a Sweep path"));
            refresh_tree();
        },
        [this] { set_status(StatusKind::Info, _L("3D sketch cancelled")); },
        [this](int axis, int n, bool smooth) {
            static const char* kAx[3] = { "X", "Y", "Z" };
            set_status(StatusKind::Info, wxString::Format(
                smooth ? _L_PLURAL("3D sketch: %d point · plane normal to %s (Tab) · S: smooth ON · Enter or right-click: finish · Backspace: undo point · Esc: cancel",
                                   "3D sketch: %d points · plane normal to %s (Tab) · S: smooth ON · Enter or right-click: finish · Backspace: undo point · Esc: cancel", unsigned(n))
                       : _L_PLURAL("3D sketch: %d point · plane normal to %s (Tab) · S: smooth off · Enter or right-click: finish · Backspace: undo point · Esc: cancel",
                                   "3D sketch: %d points · plane normal to %s (Tab) · S: smooth off · Enter or right-click: finish · Backspace: undo point · Esc: cancel", unsigned(n)),
                n, kAx[axis]));
        });
    m_viewport->begin_sketch3d(m_doc.modeling_origin, std::move(targets));
}

std::vector<int> DesignPanel::tree_selected_rows() const
{
    std::vector<int> out(m_tree_multi.begin(), m_tree_multi.end());
    const int sel = m_tree ? m_tree->selection() : -1;
    if (out.empty() && sel >= 0 && sel != wxNOT_FOUND) out.push_back(sel);
    return out;
}

void DesignPanel::copy_selected_features()
{
    m_feature_clip = m_doc.copy_features(tree_selected_rows());
    const size_t copied = m_feature_clip.items.size();
    set_status(StatusKind::Info, wxString::Format(_L_PLURAL("%zu feature copied", "%zu features copied", unsigned(copied)), copied));
}

void DesignPanel::paste_features()
{
    if (m_feature_clip.items.empty()) { set_status(StatusKind::Info, _L("Nothing copied yet")); return; }
    m_doc.checkpoint();
    const int first = m_doc.paste_features(m_feature_clip);
    if (first < 0) {   // what a copy reads is gone: nothing was added
        const std::string why = m_doc.error;
        m_doc.abandon_checkpoint();
        set_status(StatusKind::Error, kernel_error_text(why));
        return;
    }
    const bool ok = recompute_guarded(_L("Rebuilding model…"));
    if (!ok) {   // rollback(), not undo(): the refused paste is not something to redo, and the redo branch stays
        const std::string why = m_doc.error;
        m_doc.rollback();
        m_doc.error = why;
        sync_recipe_to_model();
    }
    refresh_tree();
    if (ok && first >= 0) {
        set_tree_selection(first);
        m_tree_multi.clear();
        for (size_t k = 0; k < m_feature_clip.items.size(); ++k) m_tree_multi.insert(first + int(k));
        set_status_ok();
    } else if (!ok) {
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(m_doc.error)));
    }
}

TreeView DesignPanel::build_tree_view() const
{
    TreeView v;
    v.selected    = m_tree ? m_tree->selection() : -1;
    if (v.selected == wxNOT_FOUND) v.selected = -1;
    v.selected_set.assign(m_tree_multi.begin(), m_tree_multi.end());
    if (m_tree && m_tree->owner < int(m_doc.features.size())) v.owner = m_tree->owner;
    v.can_paste   = !m_feature_clip.items.empty();
    v.rollback    = m_doc.rollback_index;
    v.show_origin = m_show_origin;
    v.show_bed    = m_show_bed;
    v.rows.reserve(m_doc.features.size());
    for (size_t fi = 0; fi < m_doc.features.size(); ++fi) {
        const CadFeature& f = m_doc.features[fi];
        TreeRowView r;
        r.label      = f.name;
        r.suppressed = !f.enabled;
        r.failed     = (m_doc.error_feature == int(fi));
        if (r.failed) r.note = m_doc.error;
        else if (const std::string* why = mate_conflict_reason(int(fi))) { r.conflict = true; r.note = *why; }
        v.rows.push_back(std::move(r));
    }
    return v;
}

void DesignPanel::apply_tree_events(const std::vector<TreeEvent>& evs)
{
    const int n = int(m_doc.features.size());
    auto ok = [n](int r) { return r >= 0 && r < n; };
    for (const TreeEvent& e : evs) {
        switch (e.kind) {
        case TreeEvent::Select:
            if (ok(e.row)) {
                if (m_parts) m_parts->unselect();
                const int anchor = tree_selection();
                if (e.text == "ctrl") {          // toggle this row in the selection
                    if (m_tree_multi.empty() && anchor >= 0 && anchor != wxNOT_FOUND) m_tree_multi.insert(anchor);
                    if (!m_tree_multi.erase(e.row)) m_tree_multi.insert(e.row);
                } else if (e.text == "shift" && anchor >= 0 && anchor != wxNOT_FOUND) {   // the range from the primary row
                    m_tree_multi.clear();
                    for (int r = std::min(anchor, e.row); r <= std::max(anchor, e.row); ++r) m_tree_multi.insert(r);
                } else {
                    m_tree_multi.clear();
                }
                m_tree->select(e.row);
            }
            break;
        case TreeEvent::Deselect:      m_tree_multi.clear(); m_tree->unselect(); break;
        case TreeEvent::Copy:
            if (ok(e.row) && !m_tree_multi.count(e.row)) { m_tree_multi.clear(); m_tree->select(e.row); }
            copy_selected_features();
            break;
        case TreeEvent::Paste:         paste_features(); break;
        case TreeEvent::Edit:          if (ok(e.row)) { m_tree->select(e.row); on_edit_feature(); } break;
        case TreeEvent::ToggleEnabled:
            if (ok(e.row)) {
                toggle_features(m_tree_multi.count(e.row) ? tree_selected_rows() : std::vector<int>{ e.row });
            }
            break;
        case TreeEvent::Delete:
            if (ok(e.row)) {
                const std::vector<int> rows = m_tree_multi.count(e.row) ? tree_selected_rows() : std::vector<int>{ e.row };
                m_tree_multi.clear();
                delete_features(rows);
            }
            break;
        case TreeEvent::Zoom:          if (ok(e.row)) zoom_to_feature(e.row); break;
        case TreeEvent::MoveUp:        if (ok(e.row)) { m_tree->select(e.row); on_move_feature(-1); } break;
        case TreeEvent::MoveDown:      if (ok(e.row)) { m_tree->select(e.row); on_move_feature(+1); } break;
        case TreeEvent::Reorder:
            if (ok(e.row)) reorder_feature(e.row, std::clamp(std::atoi(e.text.c_str()), 0, n - 1));
            break;
        case TreeEvent::Rename:
            if (ok(e.row) && m_tree->on_rename) m_tree->on_rename(e.row, wxString::FromUTF8(e.text));
            break;
        case TreeEvent::SetRollback: {
            if (!m_doc.set_rollback(e.row >= 0 && e.row < n - 1 ? e.row : -1)) break;   // already there: no step
            const bool        built = recompute_guarded(_L("Rebuilding model…"));
            const std::string why   = m_doc.error;
            if (!built) {
                m_doc.rollback();
                sync_recipe_to_model();
            }
            after_tree_edit(true);
            if (!built)
                set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(why)));
            break;
        }
        case TreeEvent::ToggleOrigin:  toggle_origin(); break;
        case TreeEvent::ToggleBed:     toggle_bed(); break;
        case TreeEvent::DockBack:      set_imgui_tree(false); break;
        }
    }
}

bool DesignPanel::offer_verb_opens_card(const DesignTool& v)
{
    if (v.sketch_mode || v.action == nullptr) return false;
    const std::string act = v.action;
    return act.rfind("key:S+", 0) == 0 || act.rfind("btn:dress", 0) == 0 || act.rfind("btn:bool", 0) == 0
        || act.rfind("btn:pat", 0) == 0 || act.rfind("fly:", 0) == 0;
}

DesignRibbonOverlay::VerbState DesignPanel::verb_state(const DesignTool& v) const
{
    // Same rule the right-click offer uses (show_offer_menu): the selection kind, the document
    // counts, and the mode; the reason shown is the verb's own refusal text.
    const uint32_t bit = offer_bit(OfferSel(offer_selection_kind()));
    const bool sketching = sketch_map_applies();
    int sketches = 0;
    for (const auto& f : m_doc.features) if (f.type == CadFeatureType::Sketch) ++sketches;
    bool sheet = false;
    for (const auto& b : m_doc.bodies) if (CadDocument::is_sheet_shape(b.shape)) { sheet = true; break; }
    DesignRibbonOverlay::VerbState st;
    // A verb that works from a sketch profile opens on the last sketch when nothing is selected (its opener does that), so with
    // a sketch in the document it must not be greyed with "create a sketch first".
    const bool last_sketch = bit == offer_bit(OfferSel::None) && v.need_sketches > 0 && (v.accepts & offer_bit(OfferSel::SkLoop));
    // A verb that opens a tool card is always available (outside the sketch): choosing a tool must show its card, and the card
    // says what is still to be selected. Greying it for the selection it happens to have hid every setting.
    st.enabled = v.sketch_mode == sketching && (offer_verb_opens_card(v) || (((v.accepts & bit) || last_sketch) && v.need_bodies <= int(m_doc.bodies.size())
                 && v.need_sketches <= sketches && (!v.need_sheet || sheet)));
    if (!st.enabled && v.sketch_mode != sketching)
        st.why = std::string(sketching ? _u8L("Finish the sketch first") : _u8L("Open a sketch first"));
    return st;
}

void DesignPanel::wire_palette()
{
    if (!m_viewport) return;
    DesignPalette& p = m_viewport->palette();
    p.items = [this] {
        std::vector<PaletteItem> out;
        for (int i = 0; i < kDesignToolCount; ++i) {
            const DesignTool& v = kDesignTools[i];
            if (v.action == nullptr || *v.action == '\0') continue;   // no GUI path: nothing to run
            const DesignRibbonOverlay::VerbState st = verb_state(v);
            PaletteItem it;
            it.id       = v.id;
            it.label    = std::string(I18N::translate(v.name, "Design").ToUTF8());
            it.shortcut = v.key ? v.key : "";
            it.enabled  = st.enabled;
            it.why      = !st.why.empty() ? st.why
                          : (v.refusal ? std::string(wxGetTranslation(wxString::FromUTF8(v.refusal), SLIC3R_APP_KEY).ToUTF8()) : std::string());
            it.verb     = &v;
            out.push_back(std::move(it));
        }
        return out;
    };
    p.run = [this](const DesignTool& v) {
        const std::string action = v.action ? v.action : "";
        CallAfter([this, action] { run_offer_action(action.c_str()); });   // the router the ribbon and the offer use
    };
    p.load_recents = [] {
        std::vector<std::string> r;
        const std::string s = wxGetApp().app_config->get("design_palette_recents");
        for (size_t a = 0; a < s.size();) { size_t b = s.find(',', a); if (b == std::string::npos) b = s.size(); if (b > a) r.push_back(s.substr(a, b - a)); a = b + 1; }
        return r;
    };
    p.save_recents = [](const std::vector<std::string>& r) {
        std::string s;
        for (const std::string& id : r) s += (s.empty() ? "" : ",") + id;
        wxGetApp().app_config->set("design_palette_recents", s);
    };
}

void DesignPanel::set_imgui_ribbon(bool on)
{
    m_imgui_ribbon = on;
    AppConfig* cfg = wxGetApp().app_config;
    cfg->set_bool("design_imgui_ribbon", on);
    if (!m_viewport) return;
    DesignRibbonOverlay& r = m_viewport->ribbon_overlay();
    r.state = [this](const DesignTool& v) { return verb_state(v); };
    r.run = [this](const DesignTool& v) {
        const std::string action = v.action ? v.action : "";
        CallAfter([this, action] { run_offer_action(action.c_str()); });   // the same router the offer menu uses
    };
    r.sketching = [this] { return sketch_map_applies(); };
    r.load_last = [cfg](const std::string& group) { return cfg->get("design_ribbon_last_" + group); };
    r.save_last = [cfg](const std::string& group, const std::string& id) { cfg->set("design_ribbon_last_" + group, id); };
    m_viewport->set_ribbon_overlay(false);
    if (m_toolbar && m_toolbar->GetSizer()) {
        wxSizer* s = m_toolbar->GetSizer();
        const bool wx_groups = !on && m_show_toolbar;
        s->Show(m_tb_feature,   wx_groups && m_ui_mode == UiMode::Feature, true);
        s->Show(m_tb_sketch,    wx_groups && m_ui_mode == UiMode::Sketch,  true);
        s->Show(m_tb_relations, wx_groups && (m_ui_mode == UiMode::Sketch || m_ui_mode == UiMode::Constrain), true);
        m_toolbar->Layout();
        m_toolbar->FitInside();
    }
}

void DesignPanel::set_imgui_topbar(bool on)
{
    m_imgui_topbar = on;
    AppConfig* cfg = wxGetApp().app_config;
    cfg->set_bool("design_imgui_topbar", on);
    if (!m_viewport) return;
    DesignTopBar& b = m_viewport->topbar_overlay();
    // ImGui only EMITS: every action runs on the next turn of the event loop, outside the frame, through the handlers the wx
    // buttons call.
    auto later = [this](std::function<void()> f) { return [this, f = std::move(f)] { CallAfter(f); }; };
    b.docs = m_doc_actions;
    for (DesignTopBar::Doc& d : b.docs)
        d.run = later(d.run);
    // Undo / Redo (the same route as Ctrl+Z) and the grid snap toggle: the wx row that held the checkbox is hidden while this bar is
    // drawn, and the tab has no undo of its own.
    b.docs.push_back({"design_undo", _u8L("Undo (Ctrl+Z)"), later([this] { do_undo_redo(false); }), [this] { return menu_can_undo_redo(false); }});
    b.docs.push_back({"design_redo", _u8L("Redo (Ctrl+Y)"), later([this] { do_undo_redo(true); }),  [this] { return menu_can_undo_redo(true); }});
    b.docs.push_back({"fc_sk_grid_magnet", _u8L("Snap to grid — points land on the grid (I; Shift bypasses it for one click)"),
                      later([this] {
                          m_grid_magnet = !m_grid_magnet;
                          if (m_grid_magnet && m_grid_snap) m_grid_snap->SetValue(true);   // show the grid it snaps to
                          push_grid_snap();
                          set_status(StatusKind::Info, m_grid_magnet ? _L("Snap to grid: on (Shift bypasses it for one click)") : _L("Snap to grid: off"));
                      }),
                      nullptr, [this] { return m_grid_magnet; }});
    b.commit_modes = {
        {_u8L("Commit to Plate"),            _u8L("All bodies become one object with a part per body, keeping their relative positions")},
        {_u8L("Commit to Plate (as bodies)"), _u8L("Each body becomes its own object, placed on its own")},
    };
    b.commit_icon    = [](int mode) { return commit_icon(mode == int(CommitMode::Bodies)); };
    b.commit_current = [this] { return int(m_commit_mode); };
    b.commit_choose  = [this](int i) {
        const bool bodies = i == int(CommitMode::Bodies);
        set_commit_mode(bodies ? CommitMode::Bodies : CommitMode::Assembly);
        wxGetApp().app_config->set("design_commit_mode", bodies ? "bodies" : "assembly");
    };
    b.commit_run = later([this] { on_commit(); });
    b.state = [this](const DesignTool& v) { return verb_state(v); };
    b.run = [this](const DesignTool& v) {
        const std::string action = v.action ? v.action : "";
        CallAfter([this, action] { run_offer_action(action.c_str()); });   // the same router the offer menu uses
    };
    b.load_last = [cfg](const std::string& group) { return cfg->get("design_ribbon_last_" + group); };
    b.save_last = [cfg](const std::string& group, const std::string& id) { cfg->set("design_ribbon_last_" + group, id); };
    b.action_active   = [this] { return action_bar_active(); };
    b.confirm_enabled = [this] { return confirm_enabled(); };
    b.confirm = later([this] { tool_confirm(); });
    b.cancel  = later([this] { tool_cancel(); });
    m_viewport->set_topbar_overlay(on);
    if (m_toolbar) {   // the wx row is the same actions: hidden while the bar is drawn on the canvas
        m_toolbar->Show(!on);
        if (wxWindow* p = m_toolbar->GetParent()) p->Layout();
    }
}

void DesignPanel::set_imgui_sidebar(bool on)
{
    m_imgui_sidebar = on;
    if (on) m_sidebar_collapsed = false;   // a layout saved with the (hidden) wx pane reads back as collapsed: the panel opens shown
    AppConfig* cfg = wxGetApp().app_config;
    if (m_viewport) {
        DesignSidebarOverlay& sb = m_viewport->sidebar_overlay();
        sb.draw = [this] { draw_sidebar_imgui(); };
        const std::string w = cfg->get("design_sidebar_width");
        if (!w.empty()) sb.width_px = float(std::clamp(std::atof(w.c_str()), 240.0, 900.0));
        sb.on_width = [cfg](float px) { cfg->set("design_sidebar_width", wxString::Format("%.0f", px).ToStdString()); };
        if (on && m_imgui_tree) set_imgui_tree(false);   // the floating tree is this panel's tree: one of them
        for (DesignRowList* l : {m_tree, m_parts}) {     // a rename opens in ImGui, not in the hidden wx list
            if (l == nullptr) continue;
            l->on_begin_rename = [this, l](int row, const wxString& text) {
                if (!m_imgui_sidebar) return false;
                m_sb_rename_list = l; m_sb_rename_row = row; m_sb_rename_text = text.utf8_string(); m_sb_rename_focus = true;
                if (m_viewport) m_viewport->request_repaint();
                return true;
            };
        }
    }
    update_sidebar_pane(true);   // hides the wx pane (or shows it again) and shows the overlay
}

void DesignPanel::set_imgui_tree(bool on)
{
    m_imgui_tree = on;
    wxGetApp().app_config->set_bool("design_imgui_tree", on);
    if (!m_viewport) return;
    DesignTreeOverlay& o = m_viewport->tree_overlay();
    o.get_view = [this] { return build_tree_view(); };
    o.can_zoom = [this](int row) { return can_zoom_to_feature(row); };
    o.emit     = [this](std::vector<TreeEvent> evs) {
        // ImGui only EMITS; the model changes on the next turn of the loop, outside the frame.
        CallAfter([this, evs = std::move(evs)] { apply_tree_events(evs); });
    };
    m_viewport->set_tree_overlay(on);
    if (m_tree_box) m_tree_box->Show(!on);
}

void DesignPanel::push_grid_snap()
{
    if (!m_grid_snap || !m_grid_step) return;
    AppConfig* cfg = wxGetApp().app_config;
    cfg->set_bool("design_grid_snap", m_grid_snap->GetValue());
    cfg->set("design_grid_step", wxString::Format("%g", m_grid_step->GetValue()).ToStdString());
    cfg->set_bool("design_grid_magnet", m_grid_magnet);
    if (m_viewport) { m_viewport->set_sketch_grid_snap(m_grid_snap->GetValue(), m_grid_step->GetValue()); m_viewport->set_sketch_grid_magnet(m_grid_magnet); }
}

void DesignPanel::start_sketch_on_target(bool offer_tools)
{
    if (!m_viewport) return;
    wxString on;
    const SketchPlane plane = sketch_plane_from_selection(on);
    {   // remember the face when the plane came from one
        const int fb = (m_sel_solid_face >= 0 && m_sel_solid_body >= 0) ? m_sel_solid_body : m_pick_face_body;
        const int fi = (m_sel_solid_face >= 0 && m_sel_solid_body >= 0) ? m_sel_solid_face : m_pick_face;
        SketchPlane fp;
        const bool from_face = fb >= 0 && fi >= 0 && m_doc.plane_of_face(fb, fi, fp);
        m_attach_body = from_face ? fb : -1;
        m_attach_face = from_face ? fi : -1;
    }
    begin_sketch_session(plane, on, offer_tools);
    // A person's sketch only: the sketch's own origin, there to pick for Fix / Coincident. A Design command's sketch holds
    // what the caller drew and nothing else, so entity indices start at its first entity.
    if (m_viewport) m_viewport->mcp_sketch_tool().add_origin_reference();
}

void DesignPanel::begin_sketch_session(const SketchPlane& plane, const wxString& on, bool offer_tools)
{
    if (!m_viewport) return;
    m_viewport->begin_sketch(plane, DesignSketchTool::Mode::Select);
    // The face or plane has been CONSUMED as the sketch plane, so drop the pick. A face left live
    // meant the next Extrude saw a selected face and push/pulled it instead of extruding the
    // sketch just drawn — the same trap the imported-art path already guards against — and a
    // plane left picked would open the next sketch on it, unseen once the planes are hidden.
    // The canvas's half goes too: left lit there, the next click on that face read as a second
    // click on it and took the whole body, which has no plane to sketch on.
    drop_solid_pick();
    m_plane_picked = false;
    m_construction->SetValue(false);   // a fresh session starts non-construction
    push_grid_snap();                  // the snap mode carries over (and is persisted)
    set_ui_mode(UiMode::Sketch);       // ends the plane choice, so the planes go
    m_sketch_on = on;                  // shown with the tool hint, so the target is visible
    set_status(StatusKind::Info, wxString::Format(_L("Sketch plane: %s — pick a tool"), on));
    if (m_sketch_hint) {   // the card must agree with the status line, not argue with it
        m_sketch_hint->SetLabel(wxString::Format(_L("Sketch plane: %s.\nPick a tool, or press Menu for the list."), on));
        m_sketch_hint->Refresh();
    }
    // Hand over the tools rather than naming them in a status line: the sketch bar carries none.
    // CallAfter so the mode change has settled, and the pick that got here has returned, before a
    // modal menu takes the loop; the menu carries each tool's shortcut, so pressing the key
    // instead of picking an item costs nothing.
    if (offer_tools)
        CallAfter([this] { show_offer_menu(offer_anchor()); });
}

void DesignPanel::end_sketch_plane_choice()
{
    if (!m_choosing_sketch_plane) return;
    m_choosing_sketch_plane = false;
    update_reference_planes();
    update_action_bar();
}

bool DesignPanel::sketch_plane_pick_live() const
{
    return m_choosing_sketch_plane && m_ui_mode == UiMode::Feature && m_active == Tool::None
        && m_text_dlg == nullptr && !body_move_pending();
}

TriangleMesh DesignPanel::ghost_from_bodies(const std::vector<TriangleMesh>& per_body) const
{
    TriangleMesh out;
    for (size_t b = 0; b < per_body.size(); ++b) {
        TriangleMesh m = per_body[b];
        if (b < m_body_xform.size()) m.transform(m_body_xform[b]);
        out.merge(m);
    }
    return out;
}

bool DesignPanel::show_mate_ghost(int kind, int cs_a, int cs_b,
                                  double offset, double angle_deg, bool flip, std::string& err)
{
    CadFeature cand;
    cand.type        = CadFeatureType::Mate;
    cand.mate_kind   = kind;
    cand.mate_cs_a   = cs_a;
    cand.mate_cs_b   = cs_b;
    cand.mate_offset = offset;
    cand.mate_angle  = angle_deg;
    cand.mate_flip   = flip;

    TriangleMesh              mesh;
    std::vector<TriangleMesh> pbm;
    if (!m_doc.preview(cand, mesh, pbm, err)) {
        m_viewport->clear_preview();
        m_viewport->set_body_hidden(false);
        return false;
    }
    m_viewport->set_preview_mesh(ghost_from_bodies(pbm));
    // The ghost is the WHOLE assembly in its post-mate pose, not an added lump, so the committed
    // bodies have to go: left visible they would draw the mated body in both places at once and
    // z-fight everything else against its own copy. Same reason Dressup and Draft hide them.
    m_viewport->set_body_hidden(true);
    return true;
}

void DesignPanel::refresh_preview()
{
    if (m_active == Tool::None) { m_viewport->clear_preview(); return; }
    sync_slots();
    {
        const wxString why = missing_reference_text(m_active);
        if (!why.IsEmpty()) {
            m_viewport->clear_preview();
            m_viewport->set_body_hidden(false);
            set_status(StatusKind::Warning, why);
            update_confirm_button();
            return;
        }
    }

    // Transform has no ghost: it moves an existing body rather than building a new one, so its
    // preview IS the body, shown through the display transform the gizmo already drives.
    if (m_active == Tool::Transform) { xf_live_preview(); return; }

    // Features that produce NO solid: a sketch, the three datums, a helix curve, and Project
    // (which emits sketch entities). They have no ghost to build, so they must not go through
    // the solid-preview path below — it finds nothing and reports "invalid: preview produced
    // no geometry", which is what Axis / CoordSys / Helix / Project did on an empty document.
    // route_feature() skips these for the same reason, so the two agree on what is not a solid.
    if (m_active == Tool::Sketch  || m_active == Tool::Plane   || m_active == Tool::Axis ||
        m_active == Tool::CoordSys || m_active == Tool::Helix   || m_active == Tool::Project ||
        (m_active == Tool::Sheet && m_sheet_mode && m_sheet_mode->GetSelection() == 0)) {   // a sheet rule has no geometry either
        m_viewport->clear_preview();
        wxString ready;
        switch (m_active) {
        case Tool::Plane:    ready = _L("Plane ready");     break;
        case Tool::Axis:     ready = _L("Axis ready");      break;
        case Tool::CoordSys: ready = _L("Coordinate system ready"); break;
        case Tool::Helix:    ready = _L("Helix ready");     break;
        case Tool::Project:  ready = _L("Project ready");   break;
        case Tool::Sheet:    ready = _L("Sheet rule ready"); break;
        default:             ready = _L("Sketch ready");    break;
        }
        set_status(StatusKind::Ok, ready);
        m_candidate_ok = true;
        update_confirm_button();
        m_status->Refresh();
        update_datum_gizmo();   // Plane card: show/refresh the in-canvas resize handles
        update_helix_gizmo();   // Helix card: draw the live curve + drag handles (no solid ghost)
        return;
    }

    if (m_active == Tool::Mate) {
        // A mate produces no NEW geometry, but it MOVES a body — and the moved assembly is
        // exactly the ghost worth showing: preview() routes a Mate candidate through apply_mate
        // on a throwaway copy, so this branch shows it rather than clearing the preview. The
        // card's own gate stays: Confirm is disabled when <2 CoordSys exist or when A == B,
        // because neither of those is a kernel error, only an unfinished form, and the kernel's
        // message for them would be worse than these.
        const bool has_two = m_mate_cs_a && m_mate_cs_a->GetCount() >= 2;
        const int sel_a = has_two ? m_mate_cs_a->GetSelection() : wxNOT_FOUND;
        const int sel_b = has_two ? m_mate_cs_b->GetSelection() : wxNOT_FOUND;
        const bool same = has_two && sel_a != wxNOT_FOUND && sel_b != wxNOT_FOUND && sel_a == sel_b;
        bool ok = has_two && !same;
        if (!has_two) {
            m_viewport->clear_preview();
            m_viewport->set_body_hidden(false);   // the ghost replaced them; give them back
            set_status(StatusKind::Warning, _L("Mate needs two coordinate systems — create them first"));
        } else if (same) {
            m_viewport->clear_preview();
            m_viewport->set_body_hidden(false);
            set_status(StatusKind::Error, _L("Mate: A and B must be different coordinate systems"));
        } else {
            sync_body_xform();   // same reason as the solid path below: drop stale per-body poses
            const int cs_a = int(reinterpret_cast<intptr_t>(m_mate_cs_a->GetClientData(sel_a)));
            const int cs_b = int(reinterpret_cast<intptr_t>(m_mate_cs_b->GetClientData(sel_b)));
            std::string err;
            ok = show_mate_ghost(m_mate_kind ? m_mate_kind->GetSelection() : 0, cs_a, cs_b,
                                 m_mate_offset ? m_mate_offset->GetValue() : 0.0,
                                 m_mate_angle  ? m_mate_angle->GetValue()  : 0.0,
                                 m_mate_flip   && m_mate_flip->GetValue(), err);
            if (ok) {
                set_status(StatusKind::Ok, _L("Mate ready"));
            } else {
                set_status(StatusKind::Error, wxString::Format(_L("Invalid: %s"), kernel_error_text(err)));
            }
        }
        m_candidate_ok = ok;
        update_confirm_button();
        m_status->Refresh();
        return;
    }

    // Fit m_body_xform to the LIVE committed bodies before building the ghost. A move's
    // transform belongs to the body it moved, not to its index: when that body is deleted or
    // consumed it must not be re-applied to whatever new body lands at that index, which would
    // paint a fresh extrude as a moved+rotated ghost far from the sketch.
    sync_body_xform();

    CadFeature   cand = build_candidate(m_active);
    TriangleMesh mesh;
    std::string  err;
    bool         ok = false;

    // The body is displayed through its per-body Move transform (m_body_xform); the ghost is
    // built from the untransformed kernel, so without this it floats back at the origin once a
    // body has been moved. Re-merge the per-body ghost meshes with the same transforms applied.
    auto ghost_from = [this](const std::vector<TriangleMesh>& pbm) { return ghost_from_bodies(pbm); };

    const bool editing_single = (m_edit_index >= 0);
    if (editing_single) {
        // Edit-mode preview: stacking the candidate on top of the live body would
        // re-apply the feature being edited (fillet-on-fillet) — wrong, and a
        // source of OCCT failures. Instead evaluate the *replace* on a throwaway
        // copy so the ghost is the true post-edit body.
        CadDocument tmp = m_doc;
        ok = tmp.replace_feature(m_edit_index, cand);
        if (ok) mesh = ghost_from(tmp.display_body_meshes); else err = tmp.error;
    } else {
        std::vector<TriangleMesh> pbm;
        ok = m_doc.preview(cand, mesh, pbm, err);
        if (ok) mesh = ghost_from(pbm);
    }

    if (ok) {
        m_viewport->set_preview_mesh(mesh);
        const size_t n_tris = mesh.its.indices.size();
        set_status(StatusKind::Ok, wxString::Format(_L_PLURAL("Preview — %zu triangle", "Preview — %zu triangles", unsigned(n_tris)), n_tris));
    } else {
        m_viewport->clear_preview();
        set_status(StatusKind::Error, wxString::Format(_L("Invalid: %s"), kernel_error_text(err)));
    }
    // Onshape parity: a broken candidate cannot be committed. Grey the active dialog's
    // Confirm so the user sees the gate before clicking; the red status says why.
    m_candidate_ok = ok;
    update_confirm_button();
    // Fillet/Chamfer/Draft/Hole: once the target edge/face yields a valid result, show ONLY the
    // preview (hide the base bodies) so the user sees the finished shape, not the old solid
    // doubled with the ghost. A hole's cut lies inside the old solid, so without this the body
    // would hide it entirely. Before a valid pick the body stays visible so it can be picked.
    m_viewport->set_body_hidden((m_active == Tool::Dressup || m_active == Tool::Draft ||
                                 m_active == Tool::Hole) && ok);
    m_status->Refresh();

    // Refresh the in-canvas Extrude depth arrow (self-gates: only while the Extrude card is open).
    update_extrude_gizmo();
    // Same for the Fillet/Chamfer radius arrow (self-gates: Dressup card + a picked edge).
    update_fillet_gizmo();
    // Same for the Hole footprint circle + diameter/depth arrows (self-gates: Hole card).
    update_hole_gizmo();
    // Same for the Thread footprint circle + radius/length arrows (self-gates: Thread card).
    update_thread_gizmo();
    // Same for the Shell thickness arrow on the picked face (self-gates: Shell card + a face).
    update_shell_gizmo();
    // Same for the Revolve angle-arc around the axis (self-gates: only while the Revolve card is open).
    update_revolve_gizmo();
    // Same for the Draft angle-arc around the face centroid (self-gates: only while the Draft card is open).
    update_draft_gizmo();
    // Same for the Cut plane-rectangle + offset arrow (self-gates: only while the Cut card is open).
    update_cut_gizmo();
    // Same for the Pattern spacing arrow / angle-arc (self-gates: only while the Pattern card is open).
    update_pattern_gizmo();
    // Datum-plane resize handles (self-gates: only while the Plane card is open).
    update_datum_gizmo();
    // Helix curve + handles (self-gates: only while the Helix card is open).
    update_helix_gizmo();
    // Rib slab footprint + thickness handles (self-gates: only while the Rib card is open).
    update_rib_gizmo();
    update_operand_highlight();
}

// The tool-card frame is only worth drawing when a card is actually inside it —
// otherwise an empty bordered box floats above the feature tree.
void DesignPanel::update_cards_frame()
{
}

// The pose `base` moved by `d` (world mm) and turned by `angle` radians about world axis `axis` (0 x, 1 y, 2 z; -1 for
// no turn) through the body's centre, `centre` in the body's own frame. A rotation about the body's own centre, not the
// world origin: what the Move / Rotate card and body_place add to where a body stands.
static Transform3d placed_by(const Transform3d& base, const Vec3d& centre, const Vec3d& d, int axis, double angle)
{
    const Vec3d pivot = base * centre;
    Transform3d x     = Transform3d::Identity();
    x.translate(d + pivot);
    if (axis >= 0 && axis <= 2) x.rotate(Eigen::AngleAxisd(angle, Vec3d::Unit(axis)));
    x.translate(-pivot);
    return x * base;
}

// Move/Rotate card: numeric entry that composes the same transform the drag gizmo builds —
// translation in world mm plus a rotation about the body's centroid, applied onto the pose the
// body had when Move opened (m_move_prev), so typing and dragging cannot fight each other.
void DesignPanel::apply_move_card()
{
    const int b = m_move_body;
    if (b < 0 || b >= int(m_body_xform.size()) || b >= int(m_doc.display_body_meshes.size())) return;

    const double ang = m_move_angle ? m_move_angle->GetValue() * M_PI / 180.0 : 0.0;
    const int    ax  = m_move_axis ? m_move_axis->GetSelection() : 2;
    const Vec3d  d(m_move_dx ? m_move_dx->GetValue() : 0.0,
                   m_move_dy ? m_move_dy->GetValue() : 0.0,
                   m_move_dz ? m_move_dz->GetValue() : 0.0);

    m_body_xform[b] = placed_by(m_move_prev, m_doc.display_body_meshes[b].bounding_box().center(), d,
                                (ax == 0 || ax == 1) ? ax : 2, ang);
    feed_bodies();
    if (m_viewport) m_viewport->request_repaint();
    set_status(StatusKind::Info, wxString::Format(_L("Body %d — moved (%.1f, %.1f, %.1f) mm, rotated %.1f°"),
                                        b + 1, d.x(), d.y(), d.z(),
                                        m_move_angle ? m_move_angle->GetValue() : 0.0));
}

void DesignPanel::show_move_card(bool show)
{
    if (m_box_move == nullptr) return;
    m_box_move->Show(show);
    update_cards_frame();
    if (m_form) { m_form->Layout(); m_form->FitInside(); }
}

// Push the tool's current parameters into the live sketch tool before Polygon starts. They
// come from the offer's Polygon submenu (or from the last choice made there), never from a card.
void DesignPanel::push_polygon_params()
{
    if (m_viewport == nullptr) return;
    m_viewport->set_sketch_polygon_sides(m_poly_sides);
    m_viewport->set_sketch_polygon_circumscribed(m_poly_circumscribed);
}

void DesignPanel::open_tool(Tool t)
{
    end_body_move(true);   // first: arm_transform_gizmo below takes over the same gizmo
    // A card verb (ribbon, key, menu) while another card edits a feature: that edit is cancelled, so Confirm adds with the
    // new card instead of writing its parameters into the edited feature.
    if (m_edit_index >= 0 && m_active != Tool::None) {
        reset_edit_state();
        close_tool();
    }
    pick_shown();          // a card opened in place of one that edited a feature picks in the model shown
    m_active = t;
    m_armed_slot = nullptr;      // a slot waits only inside the card that was open when it was armed
    end_sketch_plane_choice();   // after m_active: the Plane card keeps its planes
    m_candidate_ok = true;   // a fresh card is confirmable until its preview says otherwise
    // Fillet/Chamfer/Draft no longer fade the body see-through; instead, once a valid target
    // is picked, refresh_preview hides the base bodies entirely (preview-only). Keep it opaque
    // here so the body is fully visible for picking the edge/face.
    // Body focus follows the CoordSys card: entering any other tool drops it. Read it back
    // from the combo rather than clearing outright — editing a CoordSys feature loads the
    // card (and its body) BEFORE open_tool runs, and a blind clear would strand the viewport
    // showing "Body N" while picking stayed unrestricted.
    if (m_viewport) { m_viewport->set_body_translucent(false); m_viewport->set_body_hidden(false);
                      m_viewport->set_xray_focus(t == Tool::CoordSys && m_cs_body ? m_cs_body->GetSelection() - 1 : -1); }
    m_box_sketch->Show(t == Tool::Sketch);
    m_box_extrude->Show(t == Tool::Extrude);
    m_box_dressup->Show(t == Tool::Dressup);
    m_box_hole->Show(t == Tool::Hole);
    m_box_thread->Show(t == Tool::Thread);
    m_box_shell->Show(t == Tool::Shell);
    m_box_revolve->Show(t == Tool::Revolve);
    m_box_sweep->Show(t == Tool::Sweep);
    m_box_pattern->Show(t == Tool::Pattern);
    m_box_plane->Show(t == Tool::Plane);
    m_box_axis->Show(t == Tool::Axis);
    m_box_coordsys->Show(t == Tool::CoordSys);
    m_box_loft->Show(t == Tool::Loft);
    m_box_boolean->Show(t == Tool::Boolean);
    m_box_cut->Show(t == Tool::Cut);
    m_box_draft->Show(t == Tool::Draft);
    m_box_surf_extrude->Show(t == Tool::SurfaceExtrude);
    m_box_surf_revolve->Show(t == Tool::SurfaceRevolve);
    m_box_surf_loft->Show(t == Tool::SurfaceLoft);
    m_box_surf_fill->Show(t == Tool::SurfaceFill);
    m_box_surf_offset->Show(t == Tool::SurfaceOffset);
    m_box_surf_thicken->Show(t == Tool::ThickenSurface);
    m_box_transform->Show(t == Tool::Transform);
    m_box_mirror->Show(t == Tool::Mirror);
    m_box_thicken->Show(t == Tool::Thicken);
    m_box_rib->Show(t == Tool::Rib);
    m_box_sheet->Show(t == Tool::Sheet);
    m_box_project->Show(t == Tool::Project);
    m_box_delete_face->Show(t == Tool::DeleteFace);
    m_box_helix->Show(t == Tool::Helix);
    m_box_mate->Show(t == Tool::Mate);
    m_box_insert->Show(t == Tool::Insert);
    m_box_expr->Show(m_edit_index >= 0);   // expression binding available during edit only

    if (t == Tool::Mate) {
        // Populate both CoordSys pickers with every CoordSys feature; store the real
        // feature index in client data. Keep prior selection when re-editing.
        int keep_a = -1, keep_b = -1;
        if (m_mate_cs_a->GetCount() > 0 && m_mate_cs_a->GetSelection() != wxNOT_FOUND) {
            const auto* cl = m_mate_cs_a->GetClientData(m_mate_cs_a->GetSelection());
            if (cl) keep_a = int(reinterpret_cast<intptr_t>(cl));
        }
        if (m_mate_cs_b->GetCount() > 0 && m_mate_cs_b->GetSelection() != wxNOT_FOUND) {
            const auto* cl = m_mate_cs_b->GetClientData(m_mate_cs_b->GetSelection());
            if (cl) keep_b = int(reinterpret_cast<intptr_t>(cl));
        }
        m_mate_cs_a->Clear();
        m_mate_cs_b->Clear();
        for (int i = 0; i < int(m_doc.features.size()); ++i) {
            if (m_doc.features[i].type != CadFeatureType::CoordSys) continue;
            const wxString nm = wxString::FromUTF8(m_doc.features[i].name);
            const int pos_a = combo_append_index(m_mate_cs_a, nm, i);
            const int pos_b = combo_append_index(m_mate_cs_b, nm, i);
            if (i == keep_a) m_mate_cs_a->SetSelection(pos_a);
            if (i == keep_b) m_mate_cs_b->SetSelection(pos_b);
        }
        if (keep_a < 0 && m_mate_cs_a->GetCount() > 0) m_mate_cs_a->SetSelection(0);
        if (keep_b < 0 && m_mate_cs_b->GetCount() > 0) m_mate_cs_b->SetSelection(0);
    }

    // a fresh Revolve starts on the one reference still open: the axis, when the sketch holds no lone centerline to take
    if (t == Tool::Revolve || t == Tool::SurfaceRevolve) {
        const bool sketch = (t == Tool::Revolve ? m_revolve_sketch_ref : m_surf_revolve_sketch_ref) >= 0;
        const bool chosen = m_edit_index >= 0 || (sketch && (t == Tool::Revolve ? m_revolve_axis : m_surf_revolve_axis)->GetSelection() >= 2);
        (t == Tool::Revolve ? m_revolve_axis_chosen : m_surf_revolve_axis_chosen) = chosen;
        m_armed_slot = nullptr;
        if (!chosen) arm_slot(t == Tool::Revolve ? m_revolve_axis_slot : m_surf_revolve_axis_slot);
    }
    sync_slots();

    if (t == Tool::Sweep) {
        fill_sweep_paths();
    }

    if (t == Tool::Loft) {
        // List every Sketch feature; the feature index for each row rides in
        // m_loft_sketch_idx. Re-check the stored profile refs (re-edit).
        m_loft_face_pick[0] = m_loft_face_pick[1] = {};
        for (size_t ri = 0; ri < m_loft_faces.size(); ++ri)
            if (m_loft_faces[ri] >= 0) m_loft_face_pick[ri == 0 ? 0 : 1] = { m_loft_face_body, m_loft_faces[ri], true };
        fill_loft_rows(m_loft_list, m_loft_sketch_idx, m_loft_row_loop, m_loft_refs, m_loft_loops, &m_loft_row_face, m_loft_face_pick);
    }

    if (t == Tool::SurfaceExtrude) {
        if (m_surf_extrude_sketch_ref >= 0 && m_surf_extrude_sketch_ref < int(m_doc.features.size()))
            m_surf_extrude_sketch_label->SetLabel(wxString::Format(_L("Sketch: %s"), wxString::FromUTF8(m_doc.features[m_surf_extrude_sketch_ref].name)));
    }


    if (t == Tool::SurfaceLoft) {
        fill_loft_rows(m_surf_loft_list, m_surf_loft_sketch_idx, m_surf_loft_row_loop, m_surf_loft_refs, m_surf_loft_loops);
    }

    if (t == Tool::SurfaceFill) {
        if (m_surf_fill_sketch_ref >= 0 && m_surf_fill_sketch_ref < int(m_doc.features.size()))
            m_surf_fill_sketch_label->SetLabel(wxString::Format(_L("Sketch: %s"), wxString::FromUTF8(m_doc.features[m_surf_fill_sketch_ref].name)));
    }

    // Shell and Draft both take their face from the live pick at Confirm time, but until now
    // only the PICK handler wrote their labels. So the natural order — pick the face, then open
    // the card — left Shell reading "(all faces — closed hollow)" and Draft "(pick a side face)"
    // while Confirm went on to use m_sel_solid_face regardless: the card described one operation
    // and performed another. Initialise from the current selection here, exactly as Extrude does
    // with m_extrude_face_src below. Skipped while re-editing, because load_feature_into_dialog
    // has already written the label from the feature's own stored face and runs before this.
    // Same reasoning for Dress-up, whose target is the picked EDGE (falling back to the group).
    if (t == Tool::Dressup && m_edit_index < 0)
        sync_dressup_target();

    if (t == Tool::Shell && m_edit_index < 0) { m_shell_extra.clear(); sync_face_list_labels(); }
    if (t == Tool::Draft && m_edit_index < 0) { m_draft_extra.clear(); sync_face_list_labels(); }
    if (t == Tool::Pattern) { populate_pattern_features(); sync_pattern_mode(); }
    if (t == Tool::Sheet) sheet_sync_mode();   // the box was just shown recursively: hide the rows of the other operations again
    if (t == Tool::Dressup && m_edit_index < 0) {   // a fresh fillet starts as a plain constant-radius one
        m_dressup_law->SetSelection(0);
        m_dressup_law->Enable(m_dressup_type->GetSelection() == 0);
        m_dressup_size2->Enable(false);
    }

    if (t == Tool::Extrude) {
        if (m_extrude_face_src >= 0)
            m_extrude_sketch_label->SetLabel(
                wxString::Format(_L("Face %d (push/pull)"), m_extrude_face_src));
        else if (m_extrude_sketch_ref >= 0 && m_extrude_sketch_ref < int(m_doc.features.size()))
            m_extrude_sketch_label->SetLabel(wxString::Format(_L("Sketch: %s"), wxString::FromUTF8(m_doc.features[m_extrude_sketch_ref].name)));
        // The default is inferred from where the profile is (charter L6: most extrudes join).
        // A profile drawn on or touching a solid joins THAT body; a pushed/pulled face joins
        // its own body; a profile in free space is a New body, so overlapping extrudes are
        // never silently fused into something they do not touch. Engraving art onto a face
        // still defaults to Cut. (Edit-mode keeps the feature's stored mode, set below.)
        m_extrude_auto_body = -1;
        if (m_edit_index < 0) {
            const bool on_face_import =
                m_extrude_sketch_ref >= 0 && m_extrude_sketch_ref < int(m_doc.features.size())
                && m_doc.features[m_extrude_sketch_ref].import_on_face;
            if (on_face_import) {
                m_mode->SetSelection(2);     // Cut — engrave into the face
                m_flip->SetValue(true);      // extrude inward (the face normal points out)
            } else if (m_extrude_face_src >= 0) {
                m_mode->SetSelection(1);     // Join — push/pull grows the face's own body
            } else {
                m_extrude_auto_body = m_doc.body_touching_sketch(m_extrude_sketch_ref);
                m_mode->SetSelection(m_extrude_auto_body >= 0 ? 1 : 0);   // Join : New body
            }
        }
    }

    // Retitle the active card's header: edit-mode shows the feature's real name,
    // add-mode previews the type + next feature number (Onshape "Extrude 1").
    const bool editing = (m_edit_index >= 0 && m_edit_index < int(m_doc.features.size()));
    auto title = [&](const wxString& base) -> wxString {
        return editing ? wxString::FromUTF8(m_doc.features[m_edit_index].name)
                       : base + wxString::Format(" %d", m_feature_counter + 1);
    };
    switch (t) {
    case Tool::Sketch:  m_hdr_sketch->SetLabel(title(_L("Sketch")));   break;
    case Tool::Extrude: m_hdr_extrude->SetLabel(title(_L_CONTEXT("Extrude", "Design"))); break;
    case Tool::Dressup: m_hdr_dressup->SetLabel(title(
                            m_dressup_type->GetSelection() == 0 ? _L("Fillet") : _L("Chamfer"))); break;
    case Tool::Hole:    m_hdr_hole->SetLabel(title(_L_CONTEXT("Hole", "Design")));       break;
    case Tool::Thread:  m_hdr_thread->SetLabel(title(_L("Thread")));   break;
    case Tool::Shell:   m_hdr_shell->SetLabel(title(_L_CONTEXT("Shell", "Design")));     break;
    case Tool::Revolve: m_hdr_revolve->SetLabel(title(_L("Revolve"))); break;
    case Tool::Sweep:   m_hdr_sweep->SetLabel(title(_L("Sweep")));     break;
    case Tool::Pattern: m_hdr_pattern->SetLabel(title(_L_CONTEXT("Pattern", "Design"))); break;
    case Tool::Plane:   m_hdr_plane->SetLabel(title(_L_CONTEXT("Plane", "Design")));     break;
    case Tool::Loft:    m_hdr_loft->SetLabel(title(_L("Loft")));       break;
    case Tool::Draft:   m_hdr_draft->SetLabel(title(_L("Draft")));     break;
    case Tool::Boolean: m_hdr_boolean->SetLabel(title(_L("Boolean"))); break;
    case Tool::Cut:     m_hdr_cut->SetLabel(title(_L_CONTEXT("Cut", "Design")));         break;
    case Tool::Axis:    m_hdr_axis->SetLabel(title(_L("Axis")));       break;
    case Tool::CoordSys: m_hdr_coordsys->SetLabel(title(_L("Coordinate system"))); break;
    case Tool::SurfaceExtrude:  m_hdr_surf_extrude->SetLabel(title(_L("Surface Extrude")));  break;
    case Tool::SurfaceRevolve:  m_hdr_surf_revolve->SetLabel(title(_L("Surface Revolve")));  break;
    case Tool::SurfaceLoft:     m_hdr_surf_loft->SetLabel(title(_L("Surface Loft")));      break;
    case Tool::SurfaceFill:     m_hdr_surf_fill->SetLabel(title(_L("Surface Fill")));      break;
    case Tool::SurfaceOffset:   m_hdr_surf_offset->SetLabel(title(_L("Surface Offset")));   break;
    case Tool::ThickenSurface:  m_hdr_surf_thicken->SetLabel(title(_L("Thicken Surface")));   break;
    case Tool::Transform:   m_hdr_transform->SetLabel(title(_L("Transform")));   break;
    case Tool::Mirror:      m_hdr_mirror->SetLabel(title(_L_CONTEXT("Mirror", "Design")));         break;
    case Tool::Thicken:     m_hdr_thicken->SetLabel(title(_L("Thicken")));       break;
    case Tool::Rib:         m_hdr_rib->SetLabel(title(_L_CONTEXT("Rib", "Design")));               break;
    case Tool::Sheet:       m_hdr_sheet->SetLabel(title(_L("Sheet metal")));                       break;
    case Tool::Project:     m_hdr_project->SetLabel(title(_L_CONTEXT("Project", "Design")));       break;
    case Tool::DeleteFace:  m_hdr_delete_face->SetLabel(title(_L("Delete Face"))); break;
    case Tool::Helix:       m_hdr_helix->SetLabel(title(_L("Helix")));           break;
    case Tool::Mate:        m_hdr_mate->SetLabel(title(_L("Mate")));             break;
    case Tool::Insert:  break;   // header set by open_insert_card()
    case Tool::None:    break;
    }

    // A card that consumes a face must say WHICH face the moment it appears. The pick handler,
    // which runs while a card is already open, cannot be these labels' only writer: a card opened
    // FROM a selection (the offer's whole premise) would show the previous pick, or the "(pick
    // one)" placeholder over a face it is in fact about to use. Same law as the Construction
    // toggle: a control that carries state has to show it. One writer, on open, for all three.
    {
        const bool have = m_sel_solid_face >= 0;
        const wxString face_name = have ? wxString::Format(_L("Face %d"), m_sel_solid_face) : wxString();
        if (t == Tool::Thicken && m_thicken_face_label)
            m_thicken_face_label->SetLabel(have ? face_name : _L("(pick a solid face)"));
        if (t == Tool::Shell || t == Tool::Draft) sync_face_list_labels();
    }

    if (editing) {
        populate_expr_fields(t);   // field-name combo for this feature type
        // Display current expression bindings on the edited feature
        const CadFeature& ef = m_doc.features[m_edit_index];
        if (ef.expr.empty()) {
            m_expr_status->SetLabel(_L("(no bindings)"));
            m_expr_status->SetForegroundColour(dp_sec_text());
        } else {
            wxString s;
            for (const auto& [field, e] : ef.expr) {
                if (!s.IsEmpty()) s += "; ";
                s += wxString::FromUTF8(field) + " = " + wxString::FromUTF8(e);
            }
            m_expr_status->SetLabel(s);
            m_expr_status->SetForegroundColour(dp_ctl_text());
        }
    }

    update_cards_frame(); m_form->Layout();
    m_form->FitInside();
    update_action_bar();   // a tool is now active -> show the unified ✓/✗
    refresh_preview();

    // Add-mode Transform arms the move gizmo on the card's body so the prominent verb is the
    // geometry-first control; the card mirrors the drag. Edit mode keeps today's card-only path.
    if (t == Tool::Transform && m_edit_index < 0)
        arm_transform_gizmo();
    // Opening Boolean re-aims the viewport picks at the target slot, so the first click after
    // the card appears always means "keep this one" regardless of what the last session did.
    if (t == Tool::Boolean)
        m_bool_next_slot = 0;
    request_feature_highlight();   // the card's ghost and picks take the view over
}

void DesignPanel::close_tool()
{
    m_active = Tool::None;
    update_cs_snap_markers();
    set_active_tool_btn(nullptr);   // clear the active-tool teal highlight
    // Single revert point for the Transform gizmo: Esc, switching tools, and Cancel all pass
    // through here, so the body is never left displaced by a Transform that wasn't committed.
    xf_clear_preview();
    if (m_xf_gizmo_body >= 0) {
        sync_body_xform();
        if (m_xf_gizmo_body < int(m_body_xform.size()))
            m_body_xform[m_xf_gizmo_body] = m_xf_gizmo_base;
        if (m_viewport) m_viewport->clear_move_gizmo();
        feed_bodies();
        m_xf_gizmo_body = -1;
    }
    if (m_viewport) { m_viewport->set_body_translucent(false); m_viewport->set_body_hidden(false); m_viewport->set_xray_focus(-1); }   // restore the opaque solid
    pick_shown();
    m_box_sketch->Show(false);
    m_box_extrude->Show(false);
    m_box_dressup->Show(false);
    m_box_hole->Show(false);
    m_box_thread->Show(false);
    m_box_shell->Show(false);
    m_box_revolve->Show(false);
    m_box_sweep->Show(false);
    m_box_pattern->Show(false);
    m_box_plane->Show(false);
    m_box_axis->Show(false);
    m_box_coordsys->Show(false);
    m_box_loft->Show(false);
    m_box_boolean->Show(false);
    m_box_cut->Show(false);
    m_box_draft->Show(false);
    m_box_surf_extrude->Show(false);
    m_box_surf_revolve->Show(false);
    m_box_surf_loft->Show(false);
    m_box_surf_fill->Show(false);
    m_box_surf_offset->Show(false);
    m_box_surf_thicken->Show(false);
    m_box_transform->Show(false);
    m_box_mirror->Show(false);
    m_box_thicken->Show(false);
    m_box_rib->Show(false);
    m_box_sheet->Show(false);
    m_box_project->Show(false);
    m_box_delete_face->Show(false);
    m_box_helix->Show(false);
    m_box_mate->Show(false);
    m_box_insert->Show(false);
    m_box_expr->Show(false);
    m_viewport->clear_preview();
    m_viewport->clear_extrude_gizmo();
    m_viewport->clear_fillet_gizmo();
    m_viewport->clear_hole_gizmo();
    m_viewport->clear_thread_gizmo();
    m_viewport->clear_shell_gizmo();
    m_viewport->clear_revolve_gizmo();
    m_viewport->clear_draft_gizmo();
    m_viewport->clear_cut_gizmo();
    m_viewport->clear_pattern_gizmo();
    m_viewport->clear_datum_gizmo();
    m_viewport->set_operand_bodies(-1, -1);
    m_viewport->set_highlight_sketches({});
    update_reference_planes();   // back to no-tool
    update_cards_frame(); m_form->Layout();
    m_form->FitInside();
    update_action_bar();   // no feature tool active -> hide the bar (unless a mode keeps it)
    request_feature_highlight();   // the selected row's faces come back with the card gone
}

bool DesignPanel::confirm_tool()
{
    // The Insert placement commits through finalize_insert(), and with no card open there is nothing to commit: neither
    // takes an undo step.
    if (m_active == Tool::Insert || m_active == Tool::None) return false;
    // A refused Confirm leaves the card as it is, with its inputs.
    if (const wxString why = missing_reference_text(m_active); !why.IsEmpty()) { set_status(StatusKind::Warning, why); return false; }
    // One undo boundary per committed feature (Extrude/Dressup/Hole/Thread/Shell, the
    // legacy Sketch card via on_add_sketch, and edit-mode replace all funnel here).
    m_doc.checkpoint();
    const bool editing_single = (m_edit_index >= 0);

    if (editing_single) {
        // Edit mode: overwrite the existing feature instead of appending.
        CadFeature cand = build_candidate(m_active);
        bool ok = m_doc.replace_feature(m_edit_index, cand);
        reset_edit_state();
        close_tool();          // clears the preview ghost
        after_tree_edit(ok);   // refresh tree/viewport/status (or "Edit rejected")
        return ok;
    }

    // Each on_add_ function adds the card's feature and rebuilds, or refuses with its reason on the status line. What
    // it did is read from the document: whether a feature was added, and the error its rebuild left.
    const size_t features_before = m_doc.features.size();
    const int    counter_before  = m_feature_counter;
    switch (m_active) {
    case Tool::Sketch:  on_add_sketch();  break;
    case Tool::Extrude: on_add_extrude(); break;
    case Tool::Dressup: on_add_dressup(); break;
    case Tool::Hole:    on_add_hole();    break;
    case Tool::Thread:  on_add_thread();  break;
    case Tool::Shell:   on_add_shell();   break;
    case Tool::Revolve: on_add_revolve(); break;
    case Tool::Sweep:   on_add_sweep();   break;
    case Tool::Pattern: on_add_pattern(); break;
    case Tool::Plane:   on_add_plane();   break;
    case Tool::Loft:    on_add_loft();    break;
    case Tool::Draft:   on_add_draft();   break;
    case Tool::Boolean: on_add_boolean(); break;
    case Tool::Cut:     on_add_cut();     break;
    case Tool::Axis:    on_add_axis();    break;
    case Tool::CoordSys: on_add_coordsys(); break;
    case Tool::Mate:   on_add_mate();   break;
    case Tool::SurfaceExtrude:  on_add_surface_extrude();  break;
    case Tool::SurfaceRevolve:  on_add_surface_revolve();  break;
    case Tool::SurfaceLoft:     on_add_surface_loft();     break;
    case Tool::SurfaceFill:     on_add_surface_fill();     break;
    case Tool::SurfaceOffset:   on_add_surface_offset();   break;
    case Tool::ThickenSurface:  on_add_thicken_surface();  break;
    case Tool::Transform:    on_add_transform();    break;
    case Tool::Mirror:       on_add_mirror();       break;
    case Tool::Thicken:      on_add_thicken();      break;
    case Tool::Rib:          on_add_rib();          break;
    case Tool::Sheet:        on_add_sheet();        break;
    case Tool::Project:      on_add_project();      break;
    case Tool::DeleteFace:   on_add_delete_face();  break;
    case Tool::Helix:        on_add_helix();        break;
    case Tool::Insert:
    case Tool::None:    break;   // returned above
    }
    if (m_doc.features.size() == features_before) {
        // Refused, with the reason on the status line: no undo step is left, and the card stays open with its picks and
        // with what it showed.
        m_doc.abandon_checkpoint();
        xf_show_again();
        return false;
    }
    if (!m_doc.error.empty()) {
        // The rebuild failed: the feature is taken back as if it had never been added, and the card stays open with
        // its picks and with what it showed, to be changed or cancelled.
        const std::string why = m_doc.error;
        m_doc.rollback();
        m_feature_counter = counter_before;
        // The model's copy of the recipe follows, also when the document is left empty, which refresh_tree() does not
        // write.
        sync_recipe_to_model();
        refresh_tree();
        set_status(StatusKind::Error, wxString::Format(_L("The model could not be rebuilt: %s"), kernel_error_text(why)));
        xf_show_again();
        return false;
    }
    m_xf_shown.reset();
    close_tool(); // also clears the preview ghost; the committed body is now shown
    return true;
}

void DesignPanel::cancel_tool()
{
    reset_edit_state(); // abort an in-progress edit: back to add-mode
    close_tool();
    // Cancel discards the candidate: clear the stale "Preview …"/"Invalid …"
    // label and restore the neutral idle colour (Confirm keeps its "OK" status).
    set_status(StatusKind::Info, wxString());
}

// One Confirm surface for the whole tab. Routes to the right commit by current context:
// a feature card, the Insert placement, the Sketch session, or the Constrain session.
bool DesignPanel::tool_confirm()
{
    if (m_value_cont) return confirm_value();   // value card owns ribbon ✓ while a value is pending
    if (body_move_pending()) {   // keep the placement, drop the gizmo
        end_body_move(true);
        set_status_ok();
        return true;
    }
    if (m_active == Tool::Insert) { finalize_insert(); return true; }
    if (m_active != Tool::None)   return confirm_tool();
    if (m_ui_mode == UiMode::Sketch) {
        m_sketch_finish = SketchFinish{};   // the commit handler says what it did with the session
        if (m_viewport && m_viewport->is_sketching()) {
            m_viewport->sketch_confirm_pending();   // a ready edit-op/transform/chain is kept, not dropped
            m_viewport->finish_sketch();
        }
        set_ui_mode(UiMode::Feature);
        return m_sketch_finish.committed;
    }
    if (m_ui_mode == UiMode::Constrain) {
        cancel_value();
        if (m_viewport) m_viewport->end_constrain();
        m_constrain_feat = -1;
        set_ui_mode(UiMode::Feature);
        set_status(StatusKind::Info, wxString());
        return true;
    }
    return false;
}

// One Cancel/exit surface (also bound to Esc). Discards the active feature/insert, or a
// drawn-but-uncommitted Sketch, or exits Constrain.
void DesignPanel::tool_cancel()
{
    if (m_value_cont) { cancel_value(); return; }     // value card owns ribbon ✗ while a value is pending
    if (body_move_pending()) {   // revert to the pose at move-start
        end_body_move(false);
        set_status(StatusKind::Info, _L("Move canceled"));
        return;
    }
    if (m_active == Tool::Insert) { cancel_insert(); return; }
    if (m_active != Tool::None)   { cancel_tool();   return; }
    if (m_choosing_sketch_plane) {   // Sketch was waiting for a plane: no sketch, planes away
        end_sketch_plane_choice();
        set_status(StatusKind::Info, wxString());
        return;
    }
    if (m_ui_mode == UiMode::Sketch) {
        // THE explicit discard. Esc never arrives here (it routes through escape(), which cannot
        // destroy anything), so this button is the only way a drawn sketch is thrown away — and
        // being the only way, it has to ask rather than refuse, or a sketch could be kept but
        // never discarded.
        if (m_viewport && m_viewport->live_sketch_has_work()) {
            RichMessageDialog dlg(this,
                                _L("Discard this sketch and everything drawn in it?"),
                                _L("Discard sketch"),
                                wxYES_NO | wxNO_DEFAULT | wxICON_EXCLAMATION);
            dlg.SetYesNoLabels(_L("Discard"), _L("Keep drawing"));
            if (dlg.ShowModal() != wxID_YES) return;
        }
        if (m_viewport) m_viewport->cancel_sketch();   // drop the live session (committed art stays)
        end_sketch_edit();
        set_status(StatusKind::Info, wxString());
        return;
    }
    if (m_ui_mode == UiMode::Constrain) {
        cancel_value();
        if (m_viewport) m_viewport->end_constrain();
        m_constrain_feat = -1;
        set_ui_mode(UiMode::Feature);
        set_status(StatusKind::Info, wxString());
    }
}


// What each tool needs before Confirm, said on its card: the control that shows a reference is drawn as missing while it is
// empty, and confirm_enabled() asks the open card. A tool that needs something new says so here, beside nothing else.
void DesignPanel::require_references()
{
    const auto editing   = [this] { return m_edit_index >= 0; };   // an edited feature brings its references with it
    const auto sketch_ok = [this](int ref) { return ref >= 0 && ref < int(m_doc.features.size()); };
    const auto chosen    = [](const ChoiceField* c) {
        return c != nullptr && c->GetSelection() != wxNOT_FOUND && reinterpret_cast<intptr_t>(c->GetClientData(unsigned(c->GetSelection()))) >= 0;
    };
    const auto checked = [](const CheckListField* l) {
        int n = 0;
        if (l != nullptr) for (unsigned i = 0; i < l->GetCount(); ++i) if (l->IsChecked(i)) ++n;
        return n;
    };
    const auto     has_body    = [this] { return !m_doc.bodies.empty(); };
    const auto     body_or_edit = [this, editing] { return editing() || !m_doc.bodies.empty(); };
    const wxString need_body   = _L("Add a solid body first — there is nothing to act on");
    const wxString need_sketch = _L("Select a sketch profile: click it in the viewport");
    const wxString need_axis   = _L("Select the axis: click a line of the sketch, or choose Plane X / Plane Y in the list");

    m_box_extrude->require(m_extrude_sketch_label,
                           [this, editing, sketch_ok] { return editing() || m_extrude_face_src >= 0 || sketch_ok(m_extrude_sketch_ref); },
                           _L("Select what to extrude: click a sketch profile, or a solid face"));
    m_box_revolve->require(m_revolve_profile_slot, [this, sketch_ok] { return sketch_ok(m_revolve_sketch_ref); }, need_sketch);
    m_box_revolve->require(m_revolve_axis_slot, [this] { return m_revolve_axis_chosen; }, need_axis);
    m_box_revolve->require(nullptr,
                           [this] { return m_revolve_mode == nullptr || m_revolve_mode->GetSelection() <= 0 || !m_doc.body.IsNull(); },
                           _L("Join, Cut and Intersect need a solid body — add one, or choose New body"));
    m_box_surf_revolve->require(m_surf_revolve_profile_slot, [this, sketch_ok] { return sketch_ok(m_surf_revolve_sketch_ref); }, need_sketch);
    m_box_surf_revolve->require(m_surf_revolve_axis_slot, [this] { return m_surf_revolve_axis_chosen; }, need_axis);
    m_box_surf_extrude->require(m_surf_extrude_sketch_label, [this, sketch_ok] { return sketch_ok(m_surf_extrude_sketch_ref); }, need_sketch);
    m_box_surf_fill->require(m_surf_fill_sketch_label, [this, sketch_ok] { return sketch_ok(m_surf_fill_sketch_ref); }, need_sketch);
    m_box_sweep->require(m_sweep_profile_slot,
                         [this, sketch_ok] { return m_sweep_profile_face >= 0 || sketch_ok(m_sweep_profile_ref); },
                         _L("Select the profile to sweep: a sketch, or a face of a body"));
    m_box_sweep->require(m_sweep_path, [this, chosen] { return chosen(m_sweep_path); },
                         _L("Select the path: click a second sketch in the viewport, or choose it in the list"));
    const wxString need_profiles = _L("Select at least two closed profiles: click each closed shape in the viewport, in order");
    m_box_loft->require(m_loft_list, [this, checked] { return checked(m_loft_list) >= 2; }, need_profiles);
    m_box_surf_loft->require(m_surf_loft_list, [this, checked] { return checked(m_surf_loft_list) >= 2; }, need_profiles);
    m_box_surf_offset->require(m_surf_offset_body, [this, chosen] { return chosen(m_surf_offset_body); }, _L("Select the sheet body to offset"));
    m_box_surf_thicken->require(m_surf_thicken_body, [this, chosen] { return chosen(m_surf_thicken_body); },
                                _L("Select the sheet body to thicken"));
    m_box_boolean->require(nullptr, [this] { return m_doc.bodies.size() >= 2; }, _L("A boolean needs two bodies — create a second one first"));
    m_box_boolean->require(m_bool_tool,
                           [this] { return m_bool_target == nullptr || m_bool_tool == nullptr || m_bool_target->GetSelection() != m_bool_tool->GetSelection(); },
                           _L("Select two different bodies: the target and the tool"));
    for (CardModel* card : {m_box_transform, m_box_mirror, m_box_cut, m_box_hole, m_box_shell, m_box_dressup, m_box_pattern})
        card->require(nullptr, body_or_edit, need_body);
    m_box_pattern->require(m_pattern_feat_list,
                           [this, checked] { return m_pattern_what == nullptr || m_pattern_what->GetSelection() != 1 || checked(m_pattern_feat_list) > 0; },
                           _L("Check the features to repeat in the list"));
    m_box_thicken->require(nullptr, has_body, need_body);
    m_box_thicken->require(m_thicken_face_label, [this, editing] { return editing() || m_sel_solid_face >= 0; },
                           _L("Pick a solid face to thicken first: click it in the viewport"));
    m_box_draft->require(nullptr, has_body, need_body);
    m_box_draft->require(m_draft_face_label, [this, editing] { return editing() || m_sel_solid_face >= 0 || !m_draft_extra.empty(); },
                         _L("Select the side face to draft: click it in the viewport"));
    m_box_delete_face->require(nullptr, has_body, need_body);
    m_box_delete_face->require(nullptr, [this] { return !m_del_faces.empty(); },
                               _L("Select the faces to delete: click one, then press Add picked face"));
    m_box_rib->require(nullptr, has_body, need_body);
    m_box_rib->require(m_rib_sketch, [this, chosen] { return chosen(m_rib_sketch); },
                       _L("Select the sketch line to make the rib from: click it in the viewport"));
    m_box_project->require(m_proj_source_body,
                           [this] {
                               const int sel = m_proj_source_body != nullptr ? m_proj_source_body->GetSelection() : -1;
                               return sel >= 0 && sel < int(m_proj_src_map.size()) && m_proj_src_map[size_t(sel)] != -1;
                           },
                           _L("Select what to project: a body or a sketch"));

    // A datum's card needs what its type is built from.
    const auto plane = [this](PlaneType t) { return m_plane_type != nullptr && (PlaneType) m_plane_type->GetSelection() == t; };
    m_box_plane->require(nullptr, [this, plane] { return !plane(PlaneType::Angle) || m_pl_edgeA >= 0; },
                         _L("Pick Edge A: the edge the plane tilts about"));
    m_box_plane->require(nullptr, [this, plane] { return !plane(PlaneType::Midplane) || (m_pl_faceA >= 0 && m_pl_faceB >= 0); },
                         _L("Pick Face A and Face B: the plane goes midway between them"));
    m_box_plane->require(nullptr,
                         [this, plane] { return !plane(PlaneType::Midplane) || m_pl_faceA != m_pl_faceB || m_pl_faceA_body != m_pl_faceB_body; },
                         _L("Face A and Face B are the same face — pick two different ones"));
    m_box_plane->require(nullptr, [this, plane] { return !plane(PlaneType::Tangent) || m_pl_faceA >= 0; },
                         _L("Pick Face A: the cylindrical face the plane touches"));
    m_box_plane->require(nullptr, [this, plane] { return !plane(PlaneType::TwoEdges) || (m_pl_edgeA >= 0 && m_pl_edgeB >= 0); },
                         _L("Pick Edge A and Edge B"));
    const auto axis = [this](AxisType t) { return m_axis_type != nullptr && (AxisType) m_axis_type->GetSelection() == t; };
    m_box_axis->require(nullptr,
                        [this, axis] { return !(axis(AxisType::FaceNormal) || axis(AxisType::CylinderCenterline)) || m_ax_face >= 0; },
                        _L("Pick the face the axis comes from"));
    m_box_axis->require(nullptr, [this, axis] { return !axis(AxisType::AlongEdge) || m_ax_edge >= 0; }, _L("Pick the edge the axis runs along"));
    m_box_coordsys->require(nullptr,
                            [this] {
                                return m_coordsys_type == nullptr || (CoordSysType) m_coordsys_type->GetSelection() != CoordSysType::FaceAndDirection ||
                                       m_cs_face >= 0;
                            },
                            _L("Pick the face the coordinate system sits on"));
    m_box_mate->require(nullptr, [this] { return m_mate_cs_a != nullptr && m_mate_cs_a->GetCount() >= 2; },
                        _L("A mate needs two coordinate systems — create them first"));
    m_box_mate->require(m_mate_cs_b, [this] { return m_mate_cs_a->GetSelection() != m_mate_cs_b->GetSelection(); },
                        _L("Select two different coordinate systems for A and B"));

    const auto mode = [this] { return m_sheet_mode != nullptr ? m_sheet_mode->GetSelection() : 0; };
    m_box_sheet->require(m_sheet_sketch, [this, mode, chosen] { return (mode() != 1 && mode() != 3) || chosen(m_sheet_sketch); },
                         _L("Select the sketch the sheet is made from"));
    m_box_sheet->require(nullptr, [this, mode] { return (mode() != 2 && mode() < 4) || !m_doc.bodies.empty(); },
                         _L("Sheet metal needs a sheet body — make a base flange first"));
    m_box_sheet->require(m_sheet_edges_label, [this, mode] { return (mode() != 2 && mode() != 4) || !dressup_edges().empty(); },
                         _L("Select the sheet's end edge: click it in the viewport"));
    m_box_sheet->require(m_sheet_unfold, [this, mode, chosen] { return mode() != 6 || chosen(m_sheet_unfold); },
                         _L("Select the unfold to fold back"));
}

const CardModel* DesignPanel::card_of(Tool t) const
{
    switch (t) {
    case Tool::Sketch:         return m_box_sketch;
    case Tool::Extrude:        return m_box_extrude;
    case Tool::Dressup:        return m_box_dressup;
    case Tool::Hole:           return m_box_hole;
    case Tool::Thread:         return m_box_thread;
    case Tool::Shell:          return m_box_shell;
    case Tool::Revolve:        return m_box_revolve;
    case Tool::Sweep:          return m_box_sweep;
    case Tool::Pattern:        return m_box_pattern;
    case Tool::Plane:          return m_box_plane;
    case Tool::Loft:           return m_box_loft;
    case Tool::Draft:          return m_box_draft;
    case Tool::Boolean:        return m_box_boolean;
    case Tool::Cut:            return m_box_cut;
    case Tool::Insert:         return m_box_insert;
    case Tool::Axis:           return m_box_axis;
    case Tool::CoordSys:       return m_box_coordsys;
    case Tool::SurfaceExtrude: return m_box_surf_extrude;
    case Tool::SurfaceRevolve: return m_box_surf_revolve;
    case Tool::SurfaceLoft:    return m_box_surf_loft;
    case Tool::SurfaceFill:    return m_box_surf_fill;
    case Tool::SurfaceOffset:  return m_box_surf_offset;
    case Tool::ThickenSurface: return m_box_surf_thicken;
    case Tool::Transform:      return m_box_transform;
    case Tool::Mirror:         return m_box_mirror;
    case Tool::Thicken:        return m_box_thicken;
    case Tool::Rib:            return m_box_rib;
    case Tool::Project:        return m_box_project;
    case Tool::DeleteFace:     return m_box_delete_face;
    case Tool::Helix:          return m_box_helix;
    case Tool::Mate:           return m_box_mate;
    case Tool::Sheet:          return m_box_sheet;
    case Tool::None:           break;
    }
    return nullptr;
}

wxString DesignPanel::missing_reference_text(Tool t) const
{
    const CardModel* card = card_of(t);
    return card != nullptr ? card->missing() : wxString();
}

bool DesignPanel::confirm_enabled() const
{
    if (m_value_cont) return true;
    if (m_active == Tool::None)
        return body_move_pending() || m_ui_mode == UiMode::Sketch || m_ui_mode == UiMode::Constrain;
    if (m_active == Tool::Insert) return true;
    return m_candidate_ok && missing_reference_text(m_active).IsEmpty();
}

const char* DesignPanel::mcp_open_tool() const
{
    if (m_text_dlg != nullptr) return "text";
    if (m_value_cont) return "value";
    if (body_move_pending()) return "move";
    if (m_active == Tool::Insert) return "insert";
    if (m_active != Tool::None) return "card";
    if (m_choosing_sketch_plane) return "plane_pick";
    if (m_ui_mode == UiMode::Sketch) return "sketch";
    if (m_ui_mode == UiMode::Constrain) return "constrain";
    return nullptr;
}

bool DesignPanel::mcp_confirm_tool(ConfirmOutcome& out, std::string& why)
{
    const char* open = mcp_open_tool();
    if (open == nullptr) { why = "nothing is open in the Design tab"; return false; }
    const std::string was = open;
    if (was == "plane_pick") { why = "a plane is being picked: select one with design_select, or cancel"; return false; }
    if (was == "text") {
        // The dialog's OK, which puts a new text in the design and opens its placement, or keeps an edited one.
        if (!m_text_dlg->ok_enabled()) {
            why = "the Text dialog's OK is off: " + std::string(m_text_dlg->size_line().ToUTF8().data());
            return false;
        }
        out         = ConfirmOutcome{};
        out.was     = was;
        out.feature = m_text_feat;
        m_text_dlg->accept();
        out.ok = m_text_dlg == nullptr;
        if (const char* still = mcp_open_tool()) out.open = still;
        return true;
    }
    if (!confirm_enabled()) {
        why = std::string(mcp_status().ToUTF8().data());
        if (why.empty()) why = "the Design tab's Confirm is off";
        return false;
    }
    // The feature an edit, a placement or Constrain mode works on is known before the Confirm closes what holds it;
    // the one a card or a sketch adds, after.
    const size_t before = m_doc.features.size();
    const int    edited = was == "card"      ? m_edit_index
                        : was == "insert"    ? m_insert_feat
                        : was == "constrain" ? m_constrain_feat
                                             : -1;
    out         = ConfirmOutcome{};
    out.was     = was;
    out.ok      = tool_confirm();
    if (was == "sketch")
        out.feature = m_sketch_finish.committed ? m_sketch_finish.index : -1;
    else if (edited >= 0)
        out.feature = edited;
    else if (out.ok && m_doc.features.size() > before)
        out.feature = int(m_doc.features.size()) - 1;
    if (const char* still = mcp_open_tool()) out.open = still;
    return true;
}

bool DesignPanel::mcp_cancel_tool(std::string& was, std::string& why)
{
    const char* open = mcp_open_tool();
    if (open == nullptr) { why = "nothing is open in the Design tab"; return false; }
    was = open;
    if (was == "text")
        m_text_dlg->cancel();   // the dialog's Cancel: a new text goes, an edited one is as it was
    else if (was == "sketch")
        mcp_cancel_sketch();   // tool_cancel()'s sketch branch, without its Discard dialog
    else
        tool_cancel();
    return true;
}

bool DesignPanel::mcp_place_body(int body, const Vec3d& move, int axis, double angle_deg, std::string& why)
{
    if (body < 0 || body >= int(m_doc.bodies.size())) {
        why = "body " + std::to_string(body) + " is not a body of the model, which has " + std::to_string(m_doc.bodies.size());
        return false;
    }
    if (body >= int(m_doc.display_body_meshes.size()) || m_doc.display_body_meshes[body].empty())
        throw Mcp::CadPrecondition("body " + std::to_string(body) + " has no shape shown to place");
    end_sketch_plane_choice();   // the body moves, as with Move; a sketch was not started
    sync_body_xform();
    m_body_xform[body] = placed_by(m_body_xform[body], m_doc.display_body_meshes[body].bounding_box().center(), move, axis,
                                   angle_deg * M_PI / 180.0);
    feed_bodies();
    if (m_viewport) m_viewport->request_repaint();
    return true;
}

bool DesignPanel::mcp_place_body_on_face(int body, int face, std::string& why)
{
    if (body < 0 || body >= int(m_doc.bodies.size())) {
        why = "body " + std::to_string(body) + " is not a body of the model, which has " + std::to_string(m_doc.bodies.size());
        return false;
    }
    if (body >= int(m_doc.display_body_meshes.size()) || m_doc.display_body_meshes[body].empty())
        throw Mcp::CadPrecondition("body " + std::to_string(body) + " has no shape shown to place");
    if (GeometryEngine::face_by_index(m_doc.bodies[body].shape, face).IsNull()) {
        why = "face " + std::to_string(face) + " is not one of body " + std::to_string(body) + "'s " +
              std::to_string(GeometryEngine::face_count(m_doc.bodies[body].shape)) + " faces";
        return false;
    }
    // face_normal_world() gives every face a normal, so only the body's current placement can turn it into no
    // direction to lay the face down by.
    if (!place_on_face(body, face))
        throw Mcp::CadPrecondition("body " + std::to_string(body) + "'s placement cannot be read; body_place {body: " +
                                   std::to_string(body) + ", reset: true} restores it");
    return true;
}

void DesignPanel::mcp_reset_body_placement(int body)
{
    sync_body_xform();
    if (body < 0 || body >= int(m_body_xform.size())) return;
    end_sketch_plane_choice();
    m_body_xform[body] = Transform3d::Identity();
    feed_bodies();
    if (m_viewport) m_viewport->request_repaint();
}

Transform3d DesignPanel::mcp_body_placement(int body) const
{
    return body >= 0 && body < int(m_body_xform.size()) ? m_body_xform[body] : Transform3d::Identity();
}

void DesignPanel::update_confirm_button()
{
    const bool ok = confirm_enabled();
    for (::Button* b : m_confirm_btns)
        if (b != nullptr) b->Enable(ok);
    if (m_viewport != nullptr) m_viewport->request_repaint();   // the ImGui bar greys its Confirm to the same rule
}

// Which level of the interaction stack one Esc press belongs to. The rule itself lives in
// DesignInteraction.hpp, decidable without a window; this only answers the four questions it
// asks about THIS panel.
CadLevel DesignPanel::escape_level() const
{
    CadInteractionState st;
    // A value being typed is the deepest thing on screen, whether it is the in-canvas floating
    // field or the panel's value card: both are "a number you are in the middle of entering".
    st.value_field_open = (m_value_cont != nullptr)
                          || (m_viewport && m_viewport->inline_busy());
    // An uncommitted delta: clicks are down on an entity that does not exist yet, or a body is
    // being moved by a gizmo that has not been confirmed.
    st.gesture_active   = body_move_pending()
                          || (m_viewport && m_viewport->drawing_in_progress());
    // Something is armed and waiting for input: a feature card, Sketch waiting for its plane, a
    // sketch draw tool, Constrain. A sketch SESSION is deliberately not in this list — see escape().
    st.tool_armed       = (m_active != Tool::None)
                          || m_choosing_sketch_plane
                          || m_ui_mode == UiMode::Constrain
                          || (m_ui_mode == UiMode::Sketch && m_viewport && !m_viewport->sketch_is_selecting());
    st.has_selection    = m_viewport && m_viewport->has_any_selection();
    return cad_escape_level(st);
}

// Esc: unwind exactly one level. Nothing here deletes a feature, discards geometry or touches
// history — those need Delete/Backspace on a selection, the sketch banner's Cancel, or Ctrl+Z.
void DesignPanel::escape()
{
    switch (escape_level()) {
    case CadLevel::Transient:
        // Close just the field. The tool stays armed and the geometry is untouched, which is the
        // whole reason this level exists: dismissing a number, which people press Esc for
        // reflexively, must not cascade down the stack and take the sketch with it.
        if (m_value_cont)                      { cancel_value(); return; }
        if (m_viewport)                        { m_viewport->inline_cancel(); return; }
        return;

    case CadLevel::Gesture:
        // Restore the state from before the uncommitted delta. Drawing: drop the clicks, keep the
        // tool armed so the next click starts a fresh entity. Moving: tool_cancel's move branch
        // puts the body back at the pose it had when the gizmo appeared.
        if (m_viewport && m_viewport->drawing_in_progress()) {
            m_viewport->sketch_abort_gesture();
            set_status(StatusKind::Info, wxString());
            return;
        }
        tool_cancel();
        return;

    case CadLevel::Tool:
        // Back to the idle state of whatever environment we are in. A feature card discards its
        // CANDIDATE (never a committed feature — in edit mode reset_edit_state only forgets which
        // feature was being edited, the feature itself is untouched); an armed sketch tool falls
        // back to Select, leaving every entity already drawn exactly where it is.
        if (m_active != Tool::None || m_choosing_sketch_plane || m_ui_mode == UiMode::Constrain) {
            tool_cancel();
            return;
        }
        if (m_viewport && m_viewport->sketch_disarm_tool()) {
            set_status(StatusKind::Info, _L("Select"));
        }
        return;

    case CadLevel::Idle: {
        // Deselect. In a sketch this is the floor: the session is left through Finish or Cancel,
        // both of which say which one they are, and never through a key pressed on the way out of
        // something else. The Feature tree and Bodies rows count as selections too.
        const bool row = deselect_rows();
        const bool plane = drop_plane_pick();
        if ((m_viewport && m_viewport->clear_any_selection()) || row || plane) {
            set_status(StatusKind::Info, wxString());
            return;
        }
        // Nothing selected and nothing to unwind. An EMPTY sketch session may as well close —
        // there is no work to lose, so this cannot be the destructive case, and being unable to
        // leave a sketch you have not drawn in yet is its own small trap.
        if (m_ui_mode == UiMode::Sketch && m_viewport && !m_viewport->live_sketch_has_work()) {
            m_viewport->request_sketch_exit();
            return;
        }
        if (m_ui_mode == UiMode::Sketch) {
            set_status(StatusKind::Info, _L("Sketch kept — Confirm to commit it, Cancel to discard"));
        }
        return;
    }
    }
}

bool DesignPanel::menu_can_undo_redo(bool redo) const
{
    if (m_ui_mode == UiMode::Sketch && m_viewport && m_viewport->is_sketching())
        return redo ? m_viewport->can_redo_sketch_entity() : m_viewport->can_undo_sketch_entity();
    if (m_ui_mode != UiMode::Feature || m_active != Tool::None || body_move_pending()) return false;
    return redo ? m_doc.can_redo() : m_doc.can_undo();
}

void DesignPanel::update_undo_redo_buttons()
{
    // The tab has no Undo/Redo of its own: the app's (the top bar, Ctrl+Z, Edit) drive this
    // history while the tab is shown, greyed to exactly what do_undo_redo will do.
    if (MainFrame* frame = wxGetApp().mainframe; frame != nullptr && IsShownOnScreen())
        frame->set_undo_redo_enabled(menu_can_undo_redo(false), menu_can_undo_redo(true));
}

bool DesignPanel::action_bar_active() const
{
    return (m_active != Tool::None)
        || m_choosing_sketch_plane          // ✗ only: ✓ has nothing to confirm
        || m_ui_mode == UiMode::Sketch
        || m_ui_mode == UiMode::Constrain
        || body_move_pending();
}

void DesignPanel::update_action_bar()
{
    update_undo_redo_buttons();   // mode/tool changes flip the do_undo_redo gate -> refresh greying
    update_confirm_button();      // ...and the ✓'s greying
    if (m_viewport != nullptr) m_viewport->request_repaint();   // the ImGui bar draws the same state
    if (m_tb_action == nullptr || m_toolbar == nullptr) return;
    wxSizer* s = m_toolbar->GetSizer();
    if (s == nullptr) return;
    const bool active = action_bar_active();
    s->Show(m_tb_action, active, true);
    // HIDING THE BAR ORPHANS THE KEYBOARD. The ✓/✗ live in this bar, so the click that confirms
    // a feature leaves focus on a button that this very call then hides. wx does not hand that
    // focus anywhere useful, and wxEVT_CHAR_HOOK is bound on THIS PANEL — it is delivered to the
    // focused window and propagates up the parent chain, so with focus outside the panel every
    // Design shortcut stops arriving: without the hand-back below, shift+S after Confirm raises
    // no CHAR_HOOK at all (not even the modifier) although the main window keeps focus, so it is
    // not a window-manager problem, and one bare canvas click restores it.
    // The canvas is the right owner of the keyboard in this tab, so give it back explicitly.
    if (!active && m_viewport != nullptr) {
        wxWindow* f = wxWindow::FindFocus();
        bool in_bar = (f == nullptr);
        for (wxWindow* w = f; w != nullptr && !in_bar; w = w->GetParent())
            if (w == m_toolbar) in_bar = true;   // the bar is a sizer; its buttons parent to m_toolbar
        if (in_bar) m_viewport->SetFocus();
    }
    m_toolbar->Layout();
    m_toolbar->FitInside();   // refresh scroll range when the action bar shows/hides
    fit_toolbar_height();
}

// A window's best size counts the room its scrollbars take from the client area, so the toolbar asks
// for its scrollbar's height on top of its buttons' while the scrollbar shows (where scrollbars are not
// overlaid: macOS with a mouse, Windows). Whether it shows follows the bar's width and its groups'
// widths, and those change after the panel's layout has read the height: the first layout reads it
// while the bar still has its default width, with the scrollbar up. Laid out again, the panel gives
// the bar the height it asks for now, and the canvas below it moves to where a later layout puts it.
// The layout resizes the bar, which brings this check back: until the bar has the height it asks for,
// the panel is laid out once for each height asked, so a height the layout cannot give ends there
// instead of laying out again and again. A hidden panel is left alone: it is laid out when it is
// shown, and the resize that brings comes back here.
void DesignPanel::fit_toolbar_height()
{
    if (m_toolbar == nullptr || !IsShownOnScreen())
        return;
    const int want = m_toolbar->GetEffectiveMinSize().y;
    if (m_toolbar->GetSize().y == want) {
        m_toolbar_fitted_y = -1;
        return;
    }
    if (want == m_toolbar_fitted_y)
        return;
    m_toolbar_fitted_y = want;
    Layout();
}

void DesignPanel::do_undo_redo(bool redo)
{
    // Inside a live sketch, history is the sketch's own: the last drawn shape comes off, and
    // comes back. Keys and buttons both land here, so they cannot disagree.
    if (m_ui_mode == UiMode::Sketch && m_viewport && m_viewport->is_sketching()) {
        const bool ok = redo ? m_viewport->redo_last_sketch_entity() : m_viewport->undo_last_sketch_entity();
        if (!ok) set_status(redo ? _L("Nothing to redo") : _L("Nothing to undo"));
        update_undo_redo_buttons();
        return;
    }
    // v1: act only in Feature mode. While authoring/constraining a sketch (m_ui_mode) or
    // with a feature dialog open (m_active), Esc/Cancel is the way out — popping committed
    // history mid-tool would be ambiguous (and could orphan the tool's referenced feature).
    // A Move is not in the history at all, so an undo under it would keep it without asking.
    if (m_ui_mode != UiMode::Feature || m_active != Tool::None || body_move_pending()) {
        set_status(StatusKind::Info, _L("Finish or cancel the current tool first (Esc)"));
        return;
    }
    const bool ok = redo ? m_doc.redo() : m_doc.undo();
    if (!ok) {
        set_status(StatusKind::Info, redo ? _L("Nothing to redo") : _L("Nothing to undo"));
        return;
    }
    // The picks and any in-place edit reference ids that recompute() invalidates — drop them
    // before refreshing from the restored document.
    drop_selection();
    reset_edit_state();
    after_tree_edit(true);   // refresh tree + viewport meshes + status from the restored doc
    const size_t depth = redo ? m_doc.redo_depth() : m_doc.undo_depth();
    set_status(StatusKind::Info, wxString::Format(redo ? _L_PLURAL("Redo  (%zu more step)", "Redo  (%zu more steps)", unsigned(depth))
                                                       : _L_PLURAL("Undo  (%zu more step)", "Undo  (%zu more steps)", unsigned(depth)),
                                                  depth));
}

// --- Document variables panel ---------------------------------------------------------

void DesignPanel::refresh_variables()
{
    if (!m_var_list) return;
    m_var_list->DeleteAllItems();
    int row = 0;
    for (const auto& [name, expr] : m_doc.variables) {
        m_var_list->InsertItem(row, wxString::FromUTF8(name));
        m_var_list->SetItem(row, 1, wxString::FromUTF8(expr));
        ++row;
    }
}

// A design variable's name and expression, in Orca's dialog style: one dialog for both fields
// rather than two bare text prompts. Editing an existing variable keeps its name fixed.
class DesignVariableDialog : public DPIDialog
{
public:
    DesignVariableDialog(wxWindow* parent, const wxString& title, const wxString& name,
                         const wxString& expr, bool name_editable)
        : DPIDialog(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    {
        SetBackgroundColour(*wxWHITE);
        SetFont(Label::Body_14);
        auto* grid = new wxFlexGridSizer(2, FromDIP(8), FromDIP(12));
        grid->AddGrowableCol(1);
        auto field = [this, grid](const wxString& label, const wxString& value) {
            grid->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
            auto* in = new ::TextInput(this, value, "", "", wxDefaultPosition, wxSize(FromDIP(240), -1),
                                       wxTE_PROCESS_ENTER);
            in->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { EndModal(wxID_OK); });
            grid->Add(in, 1, wxEXPAND);
            return in;
        };
        m_name = field(_L("Name"), name);
        m_expr = field(_L("Expression"), expr);
        m_name->Enable(name_editable);

        m_buttons = new DialogButtons(this, {"OK", "Cancel"});
        m_buttons->GetOK()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_OK); });
        m_buttons->GetCANCEL()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });

        auto* sizer = new wxBoxSizer(wxVERTICAL);
        sizer->Add(grid, 1, wxEXPAND | wxALL, FromDIP(16));
        sizer->Add(m_buttons, 0, wxEXPAND);
        SetSizerAndFit(sizer);
        CenterOnParent();
        (name_editable ? m_name : m_expr)->GetTextCtrl()->SetFocus();
        wxGetApp().UpdateDlgDarkUI(this);
    }

    wxString name() const { return trimmed(m_name); }
    wxString expression() const { return trimmed(m_expr); }

protected:
    void on_dpi_changed(const wxRect&) override
    {
        m_name->Rescale();
        m_expr->Rescale();
        GetSizer()->SetSizeHints(this);
        Refresh();
    }

private:
    static wxString trimmed(const ::TextInput* in)
    {
        wxString v = in->GetTextCtrl()->GetValue();
        return v.Trim(true).Trim(false);
    }
    ::TextInput*   m_name{nullptr};
    ::TextInput*   m_expr{nullptr};
    DialogButtons* m_buttons{nullptr};
};

void DesignPanel::on_add_variable()
{
    DesignVariableDialog dlg(this, _L("Add Variable"), "", "0", true);
    if (dlg.ShowModal() != wxID_OK) return;
    const wxString name = dlg.name();
    const wxString expr = dlg.expression();
    if (name.IsEmpty() || expr.IsEmpty()) return;
    if (name.Contains(' ')) {
        set_status(StatusKind::Error, _L("Variable name must not contain spaces"));
        return;
    }

    const std::string name_str = name.ToUTF8().data();
    const std::string expr_str = expr.ToUTF8().data();

    m_doc.checkpoint();
    m_doc.variables[name_str] = expr_str;
    bool ok = m_doc.recompute();
    // undo() recomputes, which SUCCEEDS and clears doc.error — so the reason the edit was
    // rejected is gone before anything can display it. Carry it across the rollback.
    if (!ok) { const std::string why = m_doc.error; m_doc.undo(); m_doc.error = why; }
    after_tree_edit(ok);
    refresh_variables();
}

void DesignPanel::on_edit_variable()
{
    if (!m_var_list) return;
    const long sel = m_var_list->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
    if (sel < 0) {
        set_status(_L("Select a variable first"));
        m_status->Refresh();
        return;
    }
    const std::string name_str = m_var_list->GetItemText(sel, 0).ToUTF8().data();
    const std::string old_expr  = m_var_list->GetItemText(sel, 1).ToUTF8().data();
    DesignVariableDialog dlg(this, _L("Edit Variable"), m_var_list->GetItemText(sel, 0),
                             wxString::FromUTF8(old_expr), false);
    if (dlg.ShowModal() != wxID_OK) return;
    const wxString expr = dlg.expression();
    if (expr.IsEmpty()) return;

    const std::string expr_str = expr.ToUTF8().data();
    m_doc.checkpoint();
    m_doc.variables[name_str] = expr_str;
    bool ok = m_doc.recompute();
    // undo() recomputes, which SUCCEEDS and clears doc.error — so the reason the edit was
    // rejected is gone before anything can display it. Carry it across the rollback.
    if (!ok) { const std::string why = m_doc.error; m_doc.undo(); m_doc.error = why; }
    after_tree_edit(ok);
    refresh_variables();
}

void DesignPanel::on_remove_variable()
{
    if (!m_var_list) return;
    const long sel = m_var_list->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
    if (sel < 0) {
        set_status(_L("Select a variable first"));
        m_status->Refresh();
        return;
    }
    const std::string name_str = m_var_list->GetItemText(sel, 0).ToUTF8().data();

    m_doc.checkpoint();
    m_doc.variables.erase(name_str);
    bool ok = m_doc.recompute();
    if (!ok) {
        // Capture before undo(): its recompute succeeds and clears doc.error.
        const std::string why = m_doc.error;
        m_doc.undo();
        // Almost always a feature expr still referencing the variable — but say so as the
        // likely cause and keep the real message, rather than asserting a diagnosis that
        // would be wrong for any other failure.
        m_doc.error = wxString::Format(
            _L("Variable '%s' could not be removed (likely still referenced by a feature "
               "expression): %s"),
            m_var_list->GetItemText(sel, 0), wxString::FromUTF8(why)).ToUTF8().data();
    }
    after_tree_edit(ok);
    refresh_variables();
}

// --- Expression binding ---------------------------------------------------------------

// Field-name lists per feature type. The combo is editable so a power user can type any
// valid field name; these lists pre-populate the picker for the common operations.
std::vector<std::string> DesignPanel::fields_for_tool(Tool t)
{
    using T = DesignPanel::Tool;
    switch (t) {
    case T::Sketch:           return {"width", "height", "radius"};
    case T::Extrude:          return {"distance", "distance2", "taper_deg"};
    case T::Dressup:          return {"dressup_size"};
    case T::Hole:             return {"hole_diameter", "hole_depth", "hole_x", "hole_y"};
    case T::Thread:           return {"thread_diameter", "thread_pitch", "thread_height", "thread_depth", "thread_x", "thread_y"};
    case T::Shell:            return {"shell_thickness"};
    case T::Revolve:          return {"revolve_angle"};
    case T::Sweep:            return {};
    case T::Pattern:          return {"pattern_count", "pattern_spacing", "pattern_angle"};
    case T::Plane:            return {"plane_offset", "plane_angle_tilt"};
    case T::Loft:             return {};
    case T::Draft:            return {"draft_angle"};
    case T::Boolean:          return {};
    case T::Cut:              return {};
    case T::SurfaceExtrude:   return {"distance"};
    case T::SurfaceRevolve:   return {"revolve_angle"};
    case T::SurfaceLoft:      return {};
    case T::SurfaceFill:      return {};
    case T::SurfaceOffset:    return {"plane_offset"};
    case T::ThickenSurface:   return {"thicken_thickness"};
    case T::Transform:        return {};
    case T::Mirror:           return {};
    case T::Thicken:          return {"thicken_thickness"};
    case T::Rib:              return {"rib_thickness", "rib_depth"};
    case T::Project:          return {};
    case T::DeleteFace:       return {};
    case T::Helix:            return {"helix_radius", "helix_pitch", "helix_height", "helix_taper_deg"};
    case T::Axis:             return {};
    case T::CoordSys:         return {};
    case T::Mate:             return {};
    case T::Insert:           return {};
    case T::None:             return {};
    }
    return {};
}

void DesignPanel::populate_expr_fields(Tool t)
{
    if (!m_expr_field) return;
    m_expr_field->Clear();
    for (const std::string& f : fields_for_tool(t))
        m_expr_field->Append(wxString::FromUTF8(f));
    if (m_expr_field->GetCount() > 0)
        m_expr_field->SetSelection(0);
}

void DesignPanel::on_set_expr()
{
    if (m_edit_index < 0 || m_edit_index >= int(m_doc.features.size())) return;
    if (!m_expr_field || !m_expr_text) return;

    const wxString fwx = m_expr_field->GetValue();
    const wxString ewx = m_expr_text->GetValue();
    if (fwx.IsEmpty()) return;

    const std::string field = fwx.ToUTF8().data();
    const std::string expr  = ewx.ToUTF8().data();
    // The picker is editable; a name the evaluator does not know would make every later
    // recompute fail, so it is refused here with the reason.
    if (!CadDocument::is_bindable_field(field)) {
        set_status(StatusKind::Error, wxString::Format(_L("\"%s\" is not a value an expression can drive"), fwx));
        return;
    }

    m_doc.checkpoint();
    m_doc.features[m_edit_index].expr[field] = expr;
    bool ok = m_doc.recompute();
    // undo() recomputes, which SUCCEEDS and clears doc.error — so the reason the edit was
    // rejected is gone before anything can display it. Carry it across the rollback.
    if (!ok) { const std::string why = m_doc.error; m_doc.undo(); m_doc.error = why; }
    after_tree_edit(ok);
    if (ok) m_expr_text->Clear();

    // Refresh the status line showing current bindings
    if (m_edit_index >= 0 && m_edit_index < int(m_doc.features.size())) {
        const CadFeature& ef = m_doc.features[m_edit_index];
        if (ef.expr.empty()) {
            m_expr_status->SetLabel(_L("(no bindings)"));
            m_expr_status->SetForegroundColour(dp_sec_text());
        } else {
            wxString s;
            for (const auto& [f, e] : ef.expr) {
                if (!s.IsEmpty()) s += "; ";
                s += wxString::FromUTF8(f) + " = " + wxString::FromUTF8(e);
            }
            m_expr_status->SetLabel(s);
            m_expr_status->SetForegroundColour(dp_ctl_text());
        }
    }
}

void DesignPanel::on_clear_expr()
{
    if (m_edit_index < 0 || m_edit_index >= int(m_doc.features.size())) return;
    if (!m_expr_field) return;

    const wxString fwx = m_expr_field->GetValue();
    if (fwx.IsEmpty()) return;

    const std::string field = fwx.ToUTF8().data();
    auto& feat_expr = m_doc.features[m_edit_index].expr;
    if (feat_expr.find(field) == feat_expr.end()) {
        set_status(StatusKind::Error, _L("No binding for that field"));
        return;
    }

    m_doc.checkpoint();
    feat_expr.erase(field);
    bool ok = m_doc.recompute();
    // undo() recomputes, which SUCCEEDS and clears doc.error — so the reason the edit was
    // rejected is gone before anything can display it. Carry it across the rollback.
    if (!ok) { const std::string why = m_doc.error; m_doc.undo(); m_doc.error = why; }
    after_tree_edit(ok);

    if (m_edit_index >= 0 && m_edit_index < int(m_doc.features.size())) {
        const CadFeature& ef = m_doc.features[m_edit_index];
        if (ef.expr.empty()) {
            m_expr_status->SetLabel(_L("(no bindings)"));
            m_expr_status->SetForegroundColour(dp_sec_text());
        } else {
            wxString s;
            for (const auto& [f, e] : ef.expr) {
                if (!s.IsEmpty()) s += "; ";
                s += wxString::FromUTF8(f) + " = " + wxString::FromUTF8(e);
            }
            m_expr_status->SetLabel(s);
            m_expr_status->SetForegroundColour(dp_ctl_text());
        }
    }
}

// the helpers above serve both the wx combos and the card tables
template void DesignPanel::fill_body_choice<ComboBox>(ComboBox* c, int as_of_feature, int want);
template void DesignPanel::fill_body_choice<ChoiceField>(ChoiceField* c, int as_of_feature, int want);
template void DesignPanel::populate_sheet_body_choices<ComboBox>(ComboBox* c) const;
template void DesignPanel::populate_sheet_body_choices<ChoiceField>(ChoiceField* c) const;
template int DesignPanel::sheet_choice_body<ComboBox>(ComboBox* c);
template int DesignPanel::sheet_choice_body<ChoiceField>(ChoiceField* c);
template void DesignPanel::select_sheet_choice<ComboBox>(ComboBox* c, int body);
template void DesignPanel::select_sheet_choice<ChoiceField>(ChoiceField* c, int body);
template void DesignPanel::populate_plane_choices<ComboBox>(ComboBox* c) const;
template void DesignPanel::populate_plane_choices<ChoiceField>(ChoiceField* c) const;
template void DesignPanel::fill_revolve_axes<ComboBox>(ComboBox* combo, std::vector<int>& ents, int sketch_ref, int axis, int entity);
template void DesignPanel::fill_revolve_axes<ChoiceField>(ChoiceField* combo, std::vector<int>& ents, int sketch_ref, int axis, int entity);
template void DesignPanel::read_revolve_axis<ComboBox>(ComboBox* combo, const std::vector<int>& ents, int& axis, int& entity);
template void DesignPanel::read_revolve_axis<ChoiceField>(ChoiceField* combo, const std::vector<int>& ents, int& axis, int& entity);

}} // namespace Slic3r::GUI
