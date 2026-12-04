#include "ChromaFrameDesigner.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <wx/bitmap.h>
#include <wx/brush.h>
#include <wx/colour.h>
#include <wx/control.h>
#include <wx/dcclient.h>
#include <wx/dcgraph.h>
#include <wx/dcmemory.h>
#include <wx/toplevel.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/pen.h>
#include <wx/sizer.h>
#include <wx/slider.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/window.h>

#include "libslic3r/ChromaFrameDesign.hpp"
#include "libslic3r/Point.hpp"

#include "ChromaLibraries.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/LabeledCheckBox.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/TextInput.hpp"
#include "format.hpp"

namespace Slic3r::GUI {

namespace {

using Outline = ChromaFrameDesign::Outline;
using Section = ChromaFrameDesign::Section;

// The picture the previews frame. Only its proportions matter, the same 4:3 the gallery's tiles use.
constexpr float PICTURE_W_MM = 100.f;
constexpr float PICTURE_H_MM = 75.f;
// What the width and rise sliders cover, in tenths of a millimetre.
constexpr int WIDTH_MIN = 10, WIDTH_MAX = 400, RISE_MAX = 200;

// The frame on the plate is drawn in a colour of its own rather than a theme colour: it is an object
// being looked at, lit from one side, and reads the same on either background.
const wxColour MOULDING_COLOUR = wxColour("#D9CFC0");
const wxColour PICTURE_COLOUR  = wxColour("#BCD7E4");

const std::vector<Outline> &outlines()
{
    static const std::vector<Outline> list{ Outline::Rectangle, Outline::Oval,    Outline::Circle,
                                            Outline::Arch,      Outline::PointedArch, Outline::Octagon,
                                            Outline::Hexagon,   Outline::Heart };
    return list;
}

const std::vector<Section> &sections()
{
    static const std::vector<Section> list{ Section::Flat, Section::Bevel, Section::Cove,  Section::QuarterRound,
                                            Section::Ogee, Section::Step,  Section::Bead, Section::Scoop };
    return list;
}

wxString outline_name(Outline outline)
{
    switch (outline) {
    case Outline::Rectangle: return _L_CONTEXT("Rectangle", "ChromaStack frame shape");
    case Outline::Oval: return _L_CONTEXT("Oval", "ChromaStack frame shape");
    case Outline::Circle: return _L_CONTEXT("Circle", "ChromaStack frame shape");
    case Outline::Arch: return _L_CONTEXT("Arch", "ChromaStack frame shape");
    case Outline::PointedArch: return _L_CONTEXT("Pointed arch", "ChromaStack frame shape");
    case Outline::Octagon: return _L_CONTEXT("Octagon", "ChromaStack frame shape");
    case Outline::Hexagon: return _L_CONTEXT("Hexagon", "ChromaStack frame shape");
    case Outline::Heart: return _L_CONTEXT("Heart", "ChromaStack frame shape");
    // TRN A ChromaStack frame shape or moulding kept exactly as the frame it was copied from had it.
    case Outline::Custom: return _L("As drawn");
    }
    return {};
}

wxString section_name(Section section)
{
    switch (section) {
    case Section::Flat: return _L_CONTEXT("Flat", "ChromaStack frame moulding");
    case Section::Bevel: return _L_CONTEXT("Bevel", "ChromaStack frame moulding");
    case Section::Cove: return _L_CONTEXT("Cove", "ChromaStack frame moulding");
    case Section::QuarterRound: return _L_CONTEXT("Quarter round", "ChromaStack frame moulding");
    case Section::Ogee: return _L_CONTEXT("Ogee", "ChromaStack frame moulding");
    case Section::Step: return _L_CONTEXT("Steps", "ChromaStack frame moulding");
    case Section::Bead: return _L_CONTEXT("Beads", "ChromaStack frame moulding");
    case Section::Scoop: return _L_CONTEXT("Scoop", "ChromaStack frame moulding");
    case Section::Custom: return _L("As drawn");
    }
    return {};
}

ChromaFrameDef def_of(const ChromaFrameDesign &design, float width_mm, float rise_mm)
{
    ChromaFrameDef def;
    def.width_mm = width_mm;
    def.rise_mm  = rise_mm;
    chroma_frame_apply_design(def, design);
    return def;
}

// A drawing surface that paints through a callback into an anti-aliased back buffer: the previews
// and the choice tiles are all this, with different pictures.
class Canvas : public wxWindow
{
public:
    using Painter = std::function<void(wxGCDC &gdc, const wxSize &size)>;

    Canvas(wxWindow *parent, Painter painter) : wxWindow(parent, wxID_ANY), m_painter(std::move(painter))
    {
        // on_paint covers every pixel with the buffer, so the erase step would only flicker.
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &Canvas::on_paint, this);
    }

private:
    void on_paint(wxPaintEvent &)
    {
        wxPaintDC    dc(this);
        const wxSize size = GetClientSize();
        wxBitmap     buffer;
        if (size.x <= 0 || size.y <= 0 || !buffer.CreateWithLogicalSize(size, GetDPIScaleFactor()))
            return;
        wxMemoryDC mdc(buffer);
        mdc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
        mdc.Clear();
        {
            wxGCDC gdc(mdc);
            m_painter(gdc, size);
        }
        mdc.SelectObject(wxNullBitmap);
        dc.DrawBitmap(buffer, 0, 0);
    }

    Painter m_painter;
};

// A grid of drawn examples to choose one of, with the name under each. What the designer offers in
// place of a list of names: a frame's shape is seen, not read.
class ChoiceGrid : public wxWindow
{
public:
    using DrawTile = std::function<void(wxGCDC &gdc, size_t index, const wxRect &into)>;

    ChoiceGrid(wxWindow *parent, std::vector<wxString> names, DrawTile draw)
        : wxWindow(parent, wxID_ANY), m_names(std::move(names)), m_draw(std::move(draw))
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        rescale();
        Bind(wxEVT_PAINT, &ChoiceGrid::on_paint, this);
        Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent &event) {
            const int index = hit(event.GetPosition());
            if (index >= 0 && index != m_selection) {
                m_selection = index;
                Refresh();
                if (on_pick)
                    on_pick(size_t(index));
            }
            event.Skip();
        });
        Bind(wxEVT_MOTION, [this](wxMouseEvent &event) {
            const int index = hit(event.GetPosition());
            if (index != m_hover) {
                m_hover = index;
                SetToolTip(index >= 0 ? m_names[size_t(index)] : wxString());
                Refresh();
            }
            event.Skip();
        });
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent &event) {
            m_hover = -1;
            Refresh();
            event.Skip();
        });
    }

    void set_selection(int index)
    {
        m_selection = index;
        Refresh();
    }

    void rescale()
    {
        const int rows = int((m_names.size() + COLUMNS - 1) / COLUMNS);
        SetMinSize(wxSize(COLUMNS * pitch().x - gap(), rows * pitch().y - gap()));
    }

    std::function<void(size_t index)> on_pick;

private:
    static constexpr size_t COLUMNS = 5;

    int    tile() const { return FromDIP(56); }
    int    caption() const { return FromDIP(18); }
    int    gap() const { return FromDIP(6); }
    wxSize pitch() const { return wxSize(tile() + gap(), tile() + caption() + gap()); }

    wxRect cell(size_t index) const
    {
        return wxRect(int(index % COLUMNS) * pitch().x, int(index / COLUMNS) * pitch().y, tile(), tile() + caption());
    }

    int hit(const wxPoint &at) const
    {
        for (size_t i = 0; i < m_names.size(); ++i)
            if (cell(i).Contains(at))
                return int(i);
        return -1;
    }

    void on_paint(wxPaintEvent &)
    {
        wxPaintDC    dc(this);
        const wxSize size = GetClientSize();
        wxBitmap     buffer;
        if (size.x <= 0 || size.y <= 0 || !buffer.CreateWithLogicalSize(size, GetDPIScaleFactor()))
            return;
        wxMemoryDC mdc(buffer);
        mdc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
        mdc.Clear();
        {
            wxGCDC         gdc(mdc);
            const wxColour accent = chroma_frame_ink(ChromaFrameInk::Accent);
            gdc.SetFont(Label::Body_12);
            for (size_t i = 0; i < m_names.size(); ++i) {
                const wxRect rect     = cell(i);
                const bool   selected = int(i) == m_selection;
                gdc.SetBrush(wxBrush(chroma_frame_ink(ChromaFrameInk::Card)));
                gdc.SetPen(selected ? wxPen(accent, FromDIP(2)) :
                                      wxPen(chroma_frame_ink(int(i) == m_hover ? ChromaFrameInk::Dim : ChromaFrameInk::Band), 1));
                gdc.DrawRoundedRectangle(wxRect(rect.x + 1, rect.y + 1, rect.width - 2, tile() - 2), FromDIP(4));
                m_draw(gdc, i, wxRect(rect.x, rect.y, rect.width, tile()));

                const wxString text = wxControl::Ellipsize(m_names[i], gdc, wxELLIPSIZE_END, rect.width);
                const wxSize   ext  = gdc.GetTextExtent(text);
                gdc.SetTextForeground(selected ? accent : chroma_frame_ink(ChromaFrameInk::Dim));
                gdc.DrawText(text, rect.x + (rect.width - ext.x) / 2, rect.y + tile() + (caption() - ext.y) / 2);
            }
        }
        mdc.SelectObject(wxNullBitmap);
        dc.DrawBitmap(buffer, 0, 0);
    }

    std::vector<wxString> m_names;
    DrawTile              m_draw;
    int                   m_selection = -1;
    int                   m_hover     = -1;
};

// Every ring of `loop`'s edges cut into the same number of pieces, so the long sides of a rectangle
// become strips short enough to be drawn back to front one by one.
std::vector<Vec2f> subdivide(const std::vector<Vec2f> &loop, size_t target)
{
    if (loop.size() < 3 || loop.size() >= target)
        return loop;
    const size_t       pieces = (target + loop.size() - 1) / loop.size();
    std::vector<Vec2f> out;
    out.reserve(loop.size() * pieces);
    for (size_t i = 0; i < loop.size(); ++i)
        for (size_t k = 0; k < pieces; ++k)
            out.push_back(loop[i] + (loop[(i + 1) % loop.size()] - loop[i]) * (float(k) / float(pieces)));
    return out;
}

// The frame on its plate in perspective-free 3D: the picture, then every facet of the sweep from the
// farthest to the nearest, each lit by how it faces the light. The sweep's own rings are the ones the
// mesh is built from, so what is drawn here is the shape that will be printed.
void draw_plate(wxGCDC &gdc, const ChromaFrameDef &def, float width_mm, float rise_mm, const wxRect &into,
                float azimuth, float elevation)
{
    const std::vector<Vec2f> profile = chroma_frame_profile_points(def, width_mm, rise_mm, 0.f);
    constexpr size_t         RING    = 64;
    const std::vector<Vec2f> hole    = subdivide(chroma_frame_ring(def, PICTURE_W_MM, PICTURE_H_MM, width_mm, 0.f), RING);
    if (hole.size() < 3)
        return;

    const float ca = std::cos(azimuth), sa = std::sin(azimuth);
    const float ce = std::cos(elevation), se = std::sin(elevation);
    // (x, y, z) on the plate to (screen x, screen y up, depth away from the eye).
    const auto view = [&](const Vec2f &p, float z) {
        const float x = p.x() * ca - p.y() * sa, y = p.x() * sa + p.y() * ca;
        return Vec3f(x, y * se + z * ce, y * ce - z * se);
    };
    const auto rotated = [&](const Vec2f &p, float z) {
        return Vec3f(p.x() * ca - p.y() * sa, p.x() * sa + p.y() * ca, z);
    };

    struct Facet
    {
        std::array<Vec3f, 4> corners; // in view space
        float                depth = 0.f;
        float                shade = 1.f;
    };
    std::vector<Facet> facets;
    const Vec3f        eye   = Vec3f(0.f, -ce, se);
    const Vec3f        light = Vec3f(-0.45f, -0.4f, 0.8f).normalized();
    const auto         add   = [&](const Vec2f &a, float za, const Vec2f &b, float zb, const Vec2f &c, float zc,
                         const Vec2f &d, float zd) {
        Vec3f n = (rotated(b, zb) - rotated(a, za)).cross(rotated(d, zd) - rotated(a, za));
        if (n.squaredNorm() < 1e-12f)
            n = (rotated(c, zc) - rotated(b, zb)).cross(rotated(a, za) - rotated(b, zb));
        if (n.squaredNorm() < 1e-12f)
            return;
        n.normalize();
        if (n.dot(eye) < 0.f)
            n = -n;
        Facet f;
        f.corners = { view(a, za), view(b, zb), view(c, zc), view(d, zd) };
        for (const Vec3f &p : f.corners)
            f.depth += 0.25f * p.z();
        f.shade = 0.5f + 0.5f * std::max(0.f, n.dot(light));
        facets.push_back(f);
    };

    if (profile.size() >= 2) {
        std::vector<std::vector<Vec2f>> rings;
        for (const Vec2f &sample : profile)
            rings.push_back(subdivide(chroma_frame_ring(def, PICTURE_W_MM, PICTURE_H_MM, width_mm, width_mm - sample.x()), RING));
        // The backing under the frame, so the plate reads as a slab rather than a moulding in the air.
        const float base = -std::max(2.f, 0.3f * width_mm);
        for (size_t j = 0; j < rings.front().size(); ++j) {
            const size_t k = (j + 1) % rings.front().size();
            add(rings.front()[j], base, rings.front()[k], base, rings.front()[k], profile.front().y(), rings.front()[j],
                profile.front().y());
        }
        for (size_t i = 0; i + 1 < rings.size(); ++i) {
            const std::vector<Vec2f> &r0 = rings[i], &r1 = rings[i + 1];
            if (r0.size() != r1.size())
                continue;
            for (size_t j = 0; j < r0.size(); ++j) {
                const size_t k = (j + 1) % r0.size();
                add(r0[j], profile[i].y(), r0[k], profile[i].y(), r1[k], profile[i + 1].y(), r1[j], profile[i + 1].y());
            }
        }
    }

    // One fit for everything, so the picture and the frame stay in proportion.
    std::vector<Vec2f> extent;
    for (const Facet &f : facets)
        for (const Vec3f &p : f.corners)
            extent.emplace_back(p.x(), p.y());
    for (const Vec2f &p : hole) {
        const Vec3f v = view(p, 0.f);
        extent.emplace_back(v.x(), v.y());
    }
    Vec2f lo = extent.front(), hi = extent.front();
    for (const Vec2f &p : extent) {
        lo = lo.cwiseMin(p);
        hi = hi.cwiseMax(p);
    }
    const int   pad   = std::max(4, into.height / 14);
    const float scale = std::min(float(into.width - 2 * pad) / std::max(1e-3f, hi.x() - lo.x()),
                                 float(into.height - 2 * pad) / std::max(1e-3f, hi.y() - lo.y()));
    const Vec2f mid   = 0.5f * (lo + hi);
    const auto  to_px = [&](const Vec3f &p) {
        return wxPoint(into.x + into.width / 2 + int(std::lround((p.x() - mid.x()) * scale)),
                       into.y + into.height / 2 - int(std::lround((p.y() - mid.y()) * scale)));
    };

    // The picture first: it is the lowest surface inside the frame, so whatever overlaps it on the
    // screen is in front of it.
    std::vector<wxPoint> picture;
    for (const Vec2f &p : hole)
        picture.push_back(to_px(view(p, 0.f)));
    gdc.SetBrush(wxBrush(PICTURE_COLOUR));
    gdc.SetPen(wxPen(PICTURE_COLOUR, 1));
    gdc.DrawPolygon(int(picture.size()), picture.data());

    std::sort(facets.begin(), facets.end(), [](const Facet &a, const Facet &b) { return a.depth > b.depth; });
    for (const Facet &f : facets) {
        const wxColour colour(static_cast<unsigned char>(MOULDING_COLOUR.Red() * f.shade),
                              static_cast<unsigned char>(MOULDING_COLOUR.Green() * f.shade),
                              static_cast<unsigned char>(MOULDING_COLOUR.Blue() * f.shade));
        const wxPoint points[4] = { to_px(f.corners[0]), to_px(f.corners[1]), to_px(f.corners[2]), to_px(f.corners[3]) };
        gdc.SetBrush(wxBrush(colour));
        gdc.SetPen(wxPen(colour, 1)); // the same colour, so the seams between facets close up
        gdc.DrawPolygon(4, points);
    }
}

class ChromaFrameDesigner : public DPIDialog
{
public:
    ChromaFrameDesigner(wxWindow *parent, const ChromaFrameDef *start, bool replace)
        : DPIDialog(parent != nullptr ? parent : static_cast<wxWindow *>(wxGetApp().mainframe), wxID_ANY,
                    _L("Design a frame"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    {
        SetBackgroundColour(*wxWHITE);
        SetFont(Label::Body_14);

        wxString name = _L("My frame");
        if (start != nullptr) {
            m_design   = chroma_frame_design_of(*start);
            m_width_mm = start->width_mm;
            m_rise_mm  = start->rise_mm;
            // TRN The name a copied ChromaStack frame starts with. %1% is the name of the frame copied.
            name = replace ? start->name : format_wxstr(_L("%1% copy"), start->name);
        } else {
            m_design.section = Section::QuarterRound;
            m_design.curve   = chroma_frame_section_default_curve(m_design.section);
            m_design.flip    = true;
        }
        m_width_mm = std::clamp(m_width_mm, WIDTH_MIN / 10.f, WIDTH_MAX / 10.f);
        m_rise_mm  = std::clamp(m_rise_mm, 0.f, RISE_MAX / 10.f);
        // A frame drawn before the designer existed offers its own shape and moulding as one more
        // tile, so a copy can change one of the two and keep the other exactly.
        m_outlines = outlines();
        if (m_design.outline == Outline::Custom)
            m_outlines.push_back(Outline::Custom);
        m_sections = sections();
        if (m_design.section == Section::Custom)
            m_sections.push_back(Section::Custom);

        auto *sizer = new wxBoxSizer(wxVERTICAL);
        auto *body  = new wxBoxSizer(wxHORIZONTAL);

        // ---- Left: the frame on a plate, and its cross-section ----
        auto *left = new wxBoxSizer(wxVERTICAL);
        m_plate    = new Canvas(this, [this](wxGCDC &gdc, const wxSize &size) {
            gdc.SetBrush(wxBrush(chroma_frame_ink(ChromaFrameInk::Card)));
            gdc.SetPen(*wxTRANSPARENT_PEN);
            gdc.DrawRectangle(wxRect(size));
            draw_plate(gdc, m_def, m_width_mm, m_rise_mm, wxRect(size), m_azimuth, m_elevation);
        });
        left->Add(m_plate, 1, wxEXPAND);
        left->Add(caption(_L("Drag the plate to turn it.")), 0, wxTOP, FromDIP(4));
        m_section = new Canvas(this, [this](wxGCDC &gdc, const wxSize &size) {
            gdc.SetBrush(wxBrush(chroma_frame_ink(ChromaFrameInk::Card)));
            gdc.SetPen(*wxTRANSPARENT_PEN);
            gdc.DrawRectangle(wxRect(size));
            chroma_draw_frame_section(gdc, m_def, m_width_mm, m_rise_mm, wxRect(size), FromDIP(12));
        });
        left->Add(m_section, 0, wxEXPAND | wxTOP, FromDIP(10));
        body->Add(left, 1, wxEXPAND);

        // ---- Right: the choices, examples first and their settings under them ----
        auto *right = new wxBoxSizer(wxVERTICAL);
        right->Add(heading(_L("Shape")), 0, wxBOTTOM, FromDIP(6));
        std::vector<wxString> names;
        for (Outline o : m_outlines)
            names.push_back(outline_name(o));
        m_outline_grid = new ChoiceGrid(this, names, [this](wxGCDC &gdc, size_t i, const wxRect &into) {
            ChromaFrameDesign example = m_design;
            example.outline           = m_outlines[i];
            example.corner            = 0.f;
            example.aspect            = 1.f;
            chroma_draw_frame_plan(gdc, def_of(example, 12.f, 3.f), 12.f, into, FromDIP(7));
        });
        m_outline_grid->on_pick = [this](size_t i) {
            m_design.outline = m_outlines[i];
            update();
        };
        right->Add(m_outline_grid, 0);

        auto *shape_fields = new wxFlexGridSizer(2, FromDIP(4), FromDIP(10));
        shape_fields->AddGrowableCol(1);
        m_corner = add_slider(shape_fields, _L("Rounding"), 0, int(CHROMA_FRAME_CORNER_MAX * 100.f), 0);
        m_aspect = add_slider(shape_fields, _L("Proportions"), int(CHROMA_FRAME_ASPECT_MIN * 100.f),
                              int(CHROMA_FRAME_ASPECT_MAX * 100.f), 100);
        right->Add(shape_fields, 0, wxEXPAND | wxTOP, FromDIP(8));

        right->Add(heading(_L("Moulding")), 0, wxTOP | wxBOTTOM, FromDIP(6));
        names.clear();
        for (Section s : m_sections)
            names.push_back(section_name(s));
        m_section_grid = new ChoiceGrid(this, names, [this](wxGCDC &gdc, size_t i, const wxRect &into) {
            ChromaFrameDesign example = m_design;
            example.section           = m_sections[i];
            example.curve             = chroma_frame_section_default_curve(example.section);
            example.count             = 2;
            example.flip              = false;
            example.lip               = 0.f;
            example.inner_step        = 0.f;
            chroma_draw_frame_section(gdc, def_of(example, 10.f, 4.f), 10.f, 4.f, into, FromDIP(6));
        });
        m_section_grid->on_pick = [this](size_t i) {
            m_design.section = m_sections[i];
            // Each moulding starts from the setting it looks most like itself at.
            m_design.curve = chroma_frame_section_default_curve(m_design.section);
            m_curve->SetValue(int(std::lround(m_design.curve * 100.f)));
            update();
        };
        right->Add(m_section_grid, 0);

        auto *section_fields = new wxFlexGridSizer(2, FromDIP(4), FromDIP(10));
        section_fields->AddGrowableCol(1);
        m_curve       = add_slider(section_fields, wxString(), 0, 100, 0);
        m_curve_label = m_last_label;
        m_count       = add_slider(section_fields, wxString(), 1, CHROMA_FRAME_COUNT_MAX, 1);
        m_count_label = m_last_label;
        m_lip         = add_slider(section_fields, _L("Outer lip"), 0, int(CHROMA_FRAME_LIP_MAX * 100.f), 0);
        m_inner       = add_slider(section_fields, _L("Inner step"), 0, int(CHROMA_FRAME_INNER_STEP_MAX * 100.f), 0);
        right->Add(section_fields, 0, wxEXPAND | wxTOP, FromDIP(8));
        m_flip = new LabeledCheckBox(this, _L("Highest at the outer edge"));
        m_flip->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
            m_design.flip = m_flip->GetValue();
            update();
            event.Skip();
        });
        right->Add(m_flip, 0, wxTOP, FromDIP(6));

        right->Add(heading(_L("Size")), 0, wxTOP | wxBOTTOM, FromDIP(6));
        auto *size_fields = new wxFlexGridSizer(2, FromDIP(4), FromDIP(10));
        size_fields->AddGrowableCol(1);
        m_width       = add_slider(size_fields, wxString(), WIDTH_MIN, WIDTH_MAX, int(std::lround(m_width_mm * 10.f)));
        m_width_label = m_last_label;
        m_rise        = add_slider(size_fields, wxString(), 0, RISE_MAX, int(std::lround(m_rise_mm * 10.f)));
        m_rise_label  = m_last_label;
        right->Add(size_fields, 0, wxEXPAND);

        auto *name_row = new wxBoxSizer(wxHORIZONTAL);
        name_row->Add(new wxStaticText(this, wxID_ANY, _L("Name")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
        m_name = new ::TextInput(this, name);
        name_row->Add(m_name, 1, wxALIGN_CENTER_VERTICAL);
        right->Add(name_row, 0, wxEXPAND | wxTOP, FromDIP(12));

        body->Add(right, 0, wxEXPAND | wxLEFT, FromDIP(16));
        sizer->Add(body, 1, wxEXPAND | wxALL, FromDIP(14));

        auto *buttons = new DialogButtons(this, { "Save", "Cancel" }, "Save");
        buttons->GetButtonFromID(wxID_SAVE)->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { save(); });
        buttons->GetCANCEL()->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(wxID_CANCEL); });
        sizer->Add(buttons, 0, wxEXPAND);

        bind_turning();
        apply_sizes();
        write_controls();
        update();

        SetSizerAndFit(sizer);
        CenterOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }

    // The frame as designed, named; valid once ShowModal() returned wxID_OK.
    const ChromaFrameDef &frame() const { return m_def; }

protected:
    void on_dpi_changed(const wxRect &) override
    {
        apply_sizes();
        m_outline_grid->rescale();
        m_section_grid->rescale();
        m_name->Rescale();
        m_flip->Rescale();
        GetSizer()->SetSizeHints(this);
        Refresh();
    }

    void on_sys_color_changed() override
    {
        for (wxStaticText *label : m_captions)
            label->SetForegroundColour(chroma_frame_ink(ChromaFrameInk::Dim));
        Refresh();
    }

private:
    void apply_sizes()
    {
        m_plate->SetMinSize(wxSize(FromDIP(440), FromDIP(300)));
        m_section->SetMinSize(wxSize(FromDIP(440), FromDIP(120)));
    }

    wxStaticText *heading(const wxString &text)
    {
        auto *label = new wxStaticText(this, wxID_ANY, text);
        label->SetFont(Label::Head_14);
        return label;
    }

    wxStaticText *caption(const wxString &text)
    {
        auto *label = new wxStaticText(this, wxID_ANY, text);
        label->SetFont(Label::Body_12);
        label->SetForegroundColour(chroma_frame_ink(ChromaFrameInk::Dim));
        m_captions.push_back(label);
        return label;
    }

    wxSlider *add_slider(wxFlexGridSizer *into, const wxString &label, int lo, int hi, int value)
    {
        m_last_label = new wxStaticText(this, wxID_ANY, label);
        into->Add(m_last_label, 0, wxALIGN_CENTER_VERTICAL);
        auto *slider = new wxSlider(this, wxID_ANY, value, lo, hi, wxDefaultPosition, wxSize(FromDIP(190), -1));
        // Every step of the drag, not only its end: the drawing is the answer to the setting.
        slider->Bind(wxEVT_SLIDER, [this](wxCommandEvent &event) {
            read_controls();
            event.Skip();
        });
        into->Add(slider, 1, wxEXPAND | wxALIGN_CENTER_VERTICAL);
        return slider;
    }

    // Dragging on the plate turns it about its centre and tips it towards or away from the eye.
    void bind_turning()
    {
        m_plate->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent &event) {
            m_drag_from  = event.GetPosition();
            m_drag_start = { m_azimuth, m_elevation };
            m_dragging   = true;
            if (!m_plate->HasCapture())
                m_plate->CaptureMouse();
            event.Skip();
        });
        m_plate->Bind(wxEVT_MOTION, [this](wxMouseEvent &event) {
            if (m_dragging && event.LeftIsDown()) {
                const wxPoint d = event.GetPosition() - m_drag_from;
                m_azimuth       = m_drag_start.first - 0.01f * float(d.x);
                m_elevation     = std::clamp(m_drag_start.second + 0.01f * float(d.y), 0.2f, 1.5f);
                m_plate->Refresh();
            }
            event.Skip();
        });
        m_plate->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent &event) {
            m_dragging = false;
            if (m_plate->HasCapture())
                m_plate->ReleaseMouse();
            event.Skip();
        });
        // Lost mid-drag: the turn is abandoned, not kept half done.
        m_plate->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent &) {
            if (m_dragging) {
                m_azimuth   = m_drag_start.first;
                m_elevation = m_drag_start.second;
                m_dragging  = false;
                m_plate->Refresh();
            }
        });
    }

    // The design into the controls, silently: SetValue on a slider sends no event.
    void write_controls()
    {
        m_corner->SetValue(int(std::lround(m_design.corner * 100.f)));
        m_aspect->SetValue(int(std::lround(m_design.aspect * 100.f)));
        m_curve->SetValue(int(std::lround(m_design.curve * 100.f)));
        m_count->SetValue(m_design.count);
        m_lip->SetValue(int(std::lround(m_design.lip * 100.f)));
        m_inner->SetValue(int(std::lround(m_design.inner_step * 100.f)));
        m_flip->SetValue(m_design.flip);
    }

    void read_controls()
    {
        m_design.corner     = float(m_corner->GetValue()) / 100.f;
        m_design.aspect     = float(m_aspect->GetValue()) / 100.f;
        m_design.curve      = float(m_curve->GetValue()) / 100.f;
        m_design.count      = m_count->GetValue();
        m_design.lip        = float(m_lip->GetValue()) / 100.f;
        m_design.inner_step = float(m_inner->GetValue()) / 100.f;
        m_width_mm          = float(m_width->GetValue()) / 10.f;
        m_rise_mm           = float(m_rise->GetValue()) / 10.f;
        update();
    }

    // Everything that follows from the design: the frame both drawings show, which settings apply to
    // the shape and the moulding chosen, and what the settings that apply are called for them.
    void update()
    {
        m_def = def_of(m_design, m_width_mm, m_rise_mm);

        const auto at = [](const auto &list, auto value) {
            return int(std::find(list.begin(), list.end(), value) - list.begin());
        };
        m_outline_grid->set_selection(at(m_outlines, m_design.outline));
        m_section_grid->set_selection(at(m_sections, m_design.section));

        const Outline o = m_design.outline;
        m_corner->Enable(o != Outline::Oval && o != Outline::Circle && o != Outline::Custom);
        m_aspect->Enable(chroma_frame_design_has_loop(m_design) && o != Outline::Custom);

        const Section s = m_design.section;
        wxString      curve_label;
        switch (s) {
        // TRN A ChromaStack frame designer setting: how high a bevel starts at its low side.
        case Section::Bevel: curve_label = _L("Low side"); break;
        case Section::Cove:
        case Section::Scoop: curve_label = _L("Depth"); break;
        // TRN A ChromaStack frame designer setting: how full a rounded moulding is, from a straight slope to a square-shouldered round.
        case Section::QuarterRound: curve_label = _L("Fullness"); break;
        // TRN A ChromaStack frame designer setting: where an S-shaped moulding turns from hollow to round.
        case Section::Ogee: curve_label = _L("Turn"); break;
        default: curve_label = _L("Shape"); break;
        }
        m_curve_label->SetLabel(curve_label);
        m_curve->Enable(s == Section::Bevel || s == Section::Cove || s == Section::Scoop ||
                        s == Section::QuarterRound || s == Section::Ogee);
        // TRN A ChromaStack frame designer setting: how many steps or beads the moulding has.
        m_count_label->SetLabel(s == Section::Bead ? _L("Beads") : _L("Steps"));
        m_count->Enable(s == Section::Step || s == Section::Bead);

        // TRN The ChromaStack frame designer's width setting. %1% is the width in millimetres.
        m_width_label->SetLabel(format_wxstr(_L("Width %1% mm"), wxString::Format("%.1f", m_width_mm)));
        // TRN The ChromaStack frame designer's setting for how far the frame stands above the picture. %1% is millimetres.
        m_rise_label->SetLabel(format_wxstr(_L("Rise %1% mm"), wxString::Format("%.1f", m_rise_mm)));

        m_plate->Refresh();
        m_section->Refresh();
        m_section_grid->Refresh(); // its tiles carry the current shape's settings
        Layout();
    }

    void save()
    {
        wxString name = m_name->GetTextCtrl()->GetValue();
        name.Trim(true).Trim(false);
        if (name.empty()) {
            show_error(this, _L("Give the frame a name."));
            return;
        }
        m_def.name = name;
        EndModal(wxID_OK);
    }

    ChromaFrameDesign    m_design;
    ChromaFrameDef       m_def;
    std::vector<Outline> m_outlines;
    std::vector<Section> m_sections;
    float                m_width_mm = 10.f;
    float                m_rise_mm  = 3.f;

    float                  m_azimuth   = -0.45f;
    float                  m_elevation = 0.75f;
    bool                   m_dragging  = false;
    wxPoint                m_drag_from;
    std::pair<float, float> m_drag_start;

    Canvas          *m_plate        = nullptr;
    Canvas          *m_section      = nullptr;
    ChoiceGrid      *m_outline_grid = nullptr;
    ChoiceGrid      *m_section_grid = nullptr;
    wxSlider        *m_corner = nullptr, *m_aspect = nullptr, *m_curve = nullptr, *m_count = nullptr;
    wxSlider        *m_lip = nullptr, *m_inner = nullptr, *m_width = nullptr, *m_rise = nullptr;
    wxStaticText    *m_curve_label = nullptr, *m_count_label = nullptr, *m_width_label = nullptr,
                 *m_rise_label = nullptr, *m_last_label = nullptr;
    LabeledCheckBox *m_flip = nullptr;
    ::TextInput     *m_name = nullptr;
    std::vector<wxStaticText *> m_captions;
};

} // namespace

std::optional<ChromaFrameDef> design_chroma_frame(wxWindow *parent, const ChromaFrameDef *start, bool replace)
{
    ChromaFrameDesigner designer(parent, start, replace);
    if (designer.ShowModal() != wxID_OK)
        return std::nullopt;
    return designer.frame();
}

} // namespace Slic3r::GUI
