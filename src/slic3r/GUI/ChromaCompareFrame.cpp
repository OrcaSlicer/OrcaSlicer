#include "ChromaCompareFrame.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <slic3r/GUI/GUI_Utils.hpp>
#include <utility>
#include <vector>

#include <wx/brush.h>
#include <wx/colour.h>
#include <wx/cursor.h>
#include <wx/dc.h>
#include <wx/dcbuffer.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/font.h>
#include <wx/frame.h>
#include <wx/gdicmn.h>
#include <wx/graphics.h>
#include <wx/image.h>
#include <wx/pen.h>
#include <wx/string.h>
#include <wx/toplevel.h>
#include <wx/window.h>

#include "libslic3r/TextureDisplacement.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"

namespace Slic3r { namespace GUI {

namespace {

// The window is an image viewer: the pictures are judged against a neutral dark surround whatever
// the theme, as they are in the card, rather than against a white page that changes how they read.
const wxColour BACKGROUND(28, 28, 30);

wxImage to_image(const DecodedHeightTexture &tex)
{
    if (tex.width <= 0 || tex.height <= 0)
        return wxImage();
    const size_t count = size_t(tex.width) * size_t(tex.height);
    const bool   color = tex.rgb.size() >= count * 3;
    if (!color && tex.pixels.size() < count)
        return wxImage();
    wxImage        img(tex.width, tex.height);
    unsigned char *dst = img.GetData();
    for (size_t i = 0; i < count; ++i)
        for (size_t c = 0; c < 3; ++c)
            dst[i * 3 + c] = color ? tex.rgb[i * 3 + c] : tex.pixels[i];
    return img;
}

} // namespace

ChromaCompareFrame::ChromaCompareFrame(wxWindow *parent)
    : DPIFrame(parent, wxID_ANY, _L("ChromaStack: your picture and what prints"), wxDefaultPosition, wxDefaultSize,
               // An ordinary window, with a taskbar entry and a maximise box: it is meant to be moved to
               // another screen and kept there, which a window floating on its parent is not.
               wxDEFAULT_FRAME_STYLE)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    // The font the view tabs are measured and drawn in.
    SetFont(Label::Body_14);
    SetMinSize(FromDIP(wxSize(360, 280)));
    SetSize(FromDIP(wxSize(960, 720)));
    if (parent != nullptr)
        CenterOnParent();

    Bind(wxEVT_PAINT, &ChromaCompareFrame::on_paint, this);
    Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) {
        Refresh();
        evt.Skip();
    });
    Bind(wxEVT_LEFT_DOWN, &ChromaCompareFrame::on_left_down, this);
    // The second press of a double click arrives as a DCLICK, and a split being dragged should not
    // skip a beat over it.
    Bind(wxEVT_LEFT_DCLICK, &ChromaCompareFrame::on_left_down, this);
    Bind(wxEVT_LEFT_UP, &ChromaCompareFrame::on_left_up, this);
    Bind(wxEVT_MOTION, &ChromaCompareFrame::on_motion, this);
    Bind(wxEVT_MOUSE_CAPTURE_LOST, &ChromaCompareFrame::on_capture_lost, this);
    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent &evt) {
        if (evt.GetKeyCode() == WXK_ESCAPE && evt.GetModifiers() == wxMOD_NONE)
            Close();
        else
            evt.Skip();
    });

    // Hidden rather than destroyed: the gizmo owns the window, and reopening it should find it where
    // it was left - on the second screen it was moved to, at the size it was given.
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &evt) {
        end_drag();
        if (evt.CanVeto()) {
            evt.Veto();
            Hide();
        } else
            evt.Skip();
    });
}

ChromaCompareFrame::~ChromaCompareFrame()
{
    if (HasCapture())
        ReleaseMouse();
}

void ChromaCompareFrame::set_images(const DecodedHeightTexture &picture, const DecodedHeightTexture &print,
                                    const DecodedHeightTexture &lit, const DecodedHeightTexture &wrong)
{
    m_picture          = to_image(picture);
    m_views[ViewPrints] = to_image(print);
    m_views[ViewLit]    = to_image(lit);
    m_views[ViewWrong]  = to_image(wrong);
    m_scaled_for       = wxSize();
    Refresh();
}

void ChromaCompareFrame::set_view(View view)
{
    if (view < 0 || view >= ViewCount || view == m_view)
        return;
    m_view       = view;
    m_scaled_for = wxSize();
    Refresh();
}

ChromaCompareFrame::View ChromaCompareFrame::shown_view() const
{
    if (m_views[m_view].IsOk())
        return m_view;
    for (int v = 0; v < ViewCount; ++v)
        if (m_views[v].IsOk())
            return View(v);
    return m_view;
}

wxString ChromaCompareFrame::view_caption(View view) const
{
    switch (view) {
    case ViewLit: return _L("As printed, lit");
    case ViewWrong: return _L("Where it is wrong");
    case ViewPrints:
    default: return _L("What prints");
    }
}

int ChromaCompareFrame::tabs_height() const { return FromDIP(34); }

std::vector<std::pair<ChromaCompareFrame::View, wxRect>> ChromaCompareFrame::tab_rects() const
{
    std::vector<std::pair<View, wxRect>> out;
    const int pad = FromDIP(14), gap = FromDIP(4), h = FromDIP(26);
    int       total = 0;
    std::vector<std::pair<View, int>> widths;
    for (int v = 0; v < ViewCount; ++v)
        if (m_views[v].IsOk()) {
            const int w = GetTextExtent(view_caption(View(v))).x + 2 * pad;
            widths.emplace_back(View(v), w);
            total += w + (widths.size() > 1 ? gap : 0);
        }
    int x = (GetClientSize().x - total) / 2;
    for (const auto &[view, w] : widths) {
        out.emplace_back(view, wxRect(x, (tabs_height() - h) / 2 + FromDIP(4), w, h));
        x += w + gap;
    }
    return out;
}
void ChromaCompareFrame::on_dpi_changed(const wxRect &)
{
    m_scaled_for = wxSize(); // the bitmaps are rasterised for the scale they were drawn at
    SetMinSize(FromDIP(wxSize(360, 280)));
    Refresh();
}

wxRect ChromaCompareFrame::image_rect() const
{
    // The picture's own shape, as large as the window allows: a portrait stays a portrait. The print
    // is the same picture solved, so it shares the shape; when there is no picture, the print's is used.
    const wxImage &shape = m_picture.IsOk() ? m_picture : m_views[shown_view()];
    wxSize         area  = GetClientSize();
    const int      top   = tabs_height();
    area.y -= top;
    const int      pad   = FromDIP(12);
    if (!shape.IsOk() || area.x <= 2 * pad || area.y <= 2 * pad)
        return wxRect();
    const double aspect = double(shape.GetWidth()) / double(shape.GetHeight());
    int          w      = area.x - 2 * pad;
    int          h      = int(std::lround(double(w) / aspect));
    if (h > area.y - 2 * pad) {
        h = area.y - 2 * pad;
        w = int(std::lround(double(h) * aspect));
    }
    return wxRect((area.x - w) / 2, top + (area.y - h) / 2, std::max(1, w), std::max(1, h));
}

void ChromaCompareFrame::set_split_from(int x)
{
    const wxRect r = image_rect();
    if (r.IsEmpty())
        return;
    m_split = std::clamp(float(x - r.x) / float(r.width), 0.f, 1.f);
    Refresh();
}

void ChromaCompareFrame::end_drag()
{
    m_dragging = false;
    if (HasCapture())
        ReleaseMouse();
}

void ChromaCompareFrame::on_left_down(wxMouseEvent &evt)
{
    for (const auto &[view, rect] : tab_rects())
        if (rect.Contains(evt.GetPosition())) {
            set_view(view);
            evt.Skip();
            return;
        }
    if (image_rect().Contains(evt.GetPosition())) {
        m_dragging = true;
        if (!HasCapture())
            CaptureMouse();
        set_split_from(evt.GetX());
    }
    evt.Skip();
}

void ChromaCompareFrame::on_left_up(wxMouseEvent &evt)
{
    end_drag();
    evt.Skip();
}

void ChromaCompareFrame::on_motion(wxMouseEvent &evt)
{
    if (m_dragging && evt.LeftIsDown())
        set_split_from(evt.GetX());
    SetCursor(m_dragging || image_rect().Contains(evt.GetPosition()) ? wxCursor(wxCURSOR_SIZEWE) : wxNullCursor);
    evt.Skip();
}

void ChromaCompareFrame::on_capture_lost(wxMouseCaptureLostEvent &)
{
    // The split is not committed anywhere, so there is nothing to undo: the drag just stops where it was.
    m_dragging = false;
    Refresh();
}

void ChromaCompareFrame::on_paint(wxPaintEvent &)
{
    wxAutoBufferedPaintDC dc(this);
    dc.SetBackground(wxBrush(BACKGROUND));
    dc.Clear();

    const wxRect r = image_rect();
    if (r.IsEmpty())
        return;

    if (m_scaled_for != r.GetSize()) {
        // Rasterised at the screen's own density, so a 1024 px solve on a 4K monitor is drawn with
        // every pixel it has rather than at the logical size and stretched.
        const double scale = GetDPIScaleFactor();
        const int    pw    = std::max(1, int(std::lround(r.width * scale)));
        const int    ph    = std::max(1, int(std::lround(r.height * scale)));
        const auto   fit   = [&](const wxImage &img) {
            return img.IsOk() ? wxBitmap(img.Scale(pw, ph, wxIMAGE_QUALITY_HIGH), -1, scale) : wxBitmap();
        };
        m_picture_bmp = fit(m_picture);
        m_print_bmp   = fit(m_views[shown_view()]);
        m_scaled_for  = r.GetSize();
    }

    const int split_x = r.x + int(std::lround(m_split * float(r.width)));
    if (m_picture_bmp.IsOk() && split_x > r.x) {
        wxDCClipper clip(dc, wxRect(r.x, r.y, split_x - r.x, r.height));
        dc.DrawBitmap(m_picture_bmp, r.x, r.y, false);
    }
    if (m_print_bmp.IsOk() && split_x < r.GetRight() + 1) {
        wxDCClipper clip(dc, wxRect(split_x, r.y, r.GetRight() + 1 - split_x, r.height));
        dc.DrawBitmap(m_print_bmp, r.x, r.y, false);
    }

    // The handle and the two captions, which need alpha and anti-aliasing: a graphics context over
    // the buffer, destroyed before the buffer blits.
    std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (!gc)
        return;

    gc->SetPen(wxPen(*wxWHITE, std::max(1, FromDIP(2))));
    gc->StrokeLine(split_x, r.y, split_x, r.GetBottom() + 1);
    const double grip = FromDIP(14);
    const double cy   = r.y + 0.5 * r.height;
    gc->SetBrush(wxBrush(*wxWHITE));
    gc->SetPen(wxPen(wxColour(0, 0, 0, 90), 1));
    gc->DrawEllipse(split_x - grip, cy - grip, 2. * grip, 2. * grip);
    // The two arrowheads of a left-right control, which is what the circle is.
    gc->SetBrush(wxBrush(wxColour(40, 40, 40)));
    gc->SetPen(*wxTRANSPARENT_PEN);
    const double a = grip * 0.42, g = grip * 0.18;
    for (const double dir : { -1., 1. }) {
        wxGraphicsPath tri = gc->CreatePath();
        tri.MoveToPoint(split_x + dir * (g + a), cy);
        tri.AddLineToPoint(split_x + dir * g, cy - a);
        tri.AddLineToPoint(split_x + dir * g, cy + a);
        tri.CloseSubpath();
        gc->FillPath(tri);
    }

    gc->SetFont(Label::Body_14, *wxWHITE);
    const auto caption = [&](const wxString &text, bool right) {
        if (text.empty())
            return;
        double tw = 0., th = 0.;
        gc->GetTextExtent(text, &tw, &th);
        const double pad = FromDIP(6);
        const double x   = right ? r.GetRight() + 1 - FromDIP(8) - tw - 2. * pad : r.x + FromDIP(8);
        const double y   = r.y + FromDIP(8);
        gc->SetBrush(wxBrush(wxColour(0, 0, 0, 150)));
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->DrawRoundedRectangle(x, y, tw + 2. * pad, th + pad, FromDIP(4));
        gc->DrawText(text, x + pad, y + 0.5 * pad);
    };
    if (m_picture_bmp.IsOk())
        caption(_L("Your picture"), false);
    if (m_print_bmp.IsOk())
        caption(view_caption(shown_view()), true);

    // The tabs that choose what the right side shows, along the top, only when there is a choice.
    const auto tabs = tab_rects();
    if (tabs.size() > 1)
        for (const auto &[view, rect] : tabs) {
            const bool on = view == shown_view();
            gc->SetBrush(wxBrush(on ? wxColour(0, 150, 136) : wxColour(255, 255, 255, 28)));
            gc->SetPen(*wxTRANSPARENT_PEN);
            gc->DrawRoundedRectangle(rect.x, rect.y, rect.width, rect.height, FromDIP(4));
            double tw = 0., th = 0.;
            const wxString text = view_caption(view);
            gc->GetTextExtent(text, &tw, &th);
            gc->SetFont(Label::Body_14, on ? *wxWHITE : wxColour(220, 220, 220));
            gc->DrawText(text, rect.x + 0.5 * (rect.width - tw), rect.y + 0.5 * (rect.height - th));
        }
}

}} // namespace Slic3r::GUI
