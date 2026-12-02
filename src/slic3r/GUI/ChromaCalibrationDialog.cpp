#include "ChromaCalibrationDialog.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <wx/bitmap.h>
#include <wx/brush.h>
#include <wx/colour.h>
#include <wx/cursor.h>
#include <wx/dcbuffer.h>
#include <wx/dialog.h>
#include <wx/filedlg.h>
#include <wx/font.h>
#include <wx/geometry.h>
#include <wx/graphics.h>
#include <wx/log.h>
#include <wx/panel.h>
#include <wx/pen.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/window.h>

#include "libslic3r/ChromaCalibration.hpp"
#include "libslic3r/ChromaStack.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/Point.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/DialogButtons.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/LabeledCheckBox.hpp"
#include "slic3r/GUI/format.hpp"

namespace Slic3r { namespace GUI {

namespace {

// The photo is judged against a neutral dark surround whatever the theme, as ChromaCompareFrame shows
// its pictures: a white page around a photo changes how its colours read.
const wxColour PHOTO_BACKGROUND(28, 28, 30);
// Orca's accent, for the edge that says which end is the thin one.
const wxColour ACCENT(0, 150, 136);

// A display copy no larger than this on its longer side. The analysis reads the photo at full
// resolution; the screen never needs more than this, and rescaling a 12 megapixel photo on every
// resize is what made the window crawl.
constexpr int DISPLAY_MAX_PX = 2048;

// How big a white reference disc is, as a fraction of the wedge's width in the photo: a patch about a
// quarter of the wedge across is several hundred pixels in any usable photo and still small enough to
// fit on a sheet of paper beside the print.
constexpr double WHITE_RADIUS_OF_WEDGE = 0.25;

// Under these the fit is good, or only fair; see ChromaCalibration::mean_delta_e.
constexpr float GOOD_FIT_DE = 3.f;
constexpr float FAIR_FIT_DE = 8.f;

wxColour to_wx(const ColorRGB &c)
{
    const auto byte = [](float v) { return (unsigned char) std::lround(std::clamp(v, 0.f, 1.f) * 255.f); };
    return wxColour(byte(c.r()), byte(c.g()), byte(c.b()));
}

} // namespace

// The photo with the marks over it: four corners clicked in order, then dragged, and an optional white
// reference disc. It knows nothing about the fit; it reports a change and the dialog re-analyses.
class ChromaCalibrationDialog::PhotoPanel : public wxPanel
{
public:
    explicit PhotoPanel(wxWindow *parent) : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxFULL_REPAINT_ON_RESIZE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetBackgroundColour(PHOTO_BACKGROUND);
        Bind(wxEVT_PAINT, &PhotoPanel::on_paint, this);
        Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) {
            Refresh();
            evt.Skip();
        });
        Bind(wxEVT_LEFT_DOWN, &PhotoPanel::on_left_down, this);
        // The second press of a double click is a DCLICK, and a fast second corner should still land.
        Bind(wxEVT_LEFT_DCLICK, &PhotoPanel::on_left_down, this);
        Bind(wxEVT_LEFT_UP, &PhotoPanel::on_left_up, this);
        Bind(wxEVT_MOTION, &PhotoPanel::on_motion, this);
        Bind(wxEVT_MOUSE_CAPTURE_LOST, &PhotoPanel::on_capture_lost, this);
    }

    ~PhotoPanel() override
    {
        if (HasCapture())
            ReleaseMouse();
    }

    std::function<void()> on_change;

    void set_photo(const wxImage &photo)
    {
        cancel_drag();
        m_photo_size = photo.GetSize();
        const int longest = std::max(photo.GetWidth(), photo.GetHeight());
        if (longest > DISPLAY_MAX_PX) {
            const double k = double(DISPLAY_MAX_PX) / double(longest);
            m_display      = photo.Scale(std::max(1, int(std::lround(photo.GetWidth() * k))),
                                         std::max(1, int(std::lround(photo.GetHeight() * k))), wxIMAGE_QUALITY_HIGH);
        } else
            m_display = photo.Copy();
        m_scaled_for = wxSize();
        clear_marks();
    }

    void clear_marks()
    {
        cancel_drag();
        m_corners.clear();
        m_white.reset();
        Refresh();
        notify();
    }

    void set_white_enabled(bool enabled)
    {
        m_white_enabled = enabled;
        if (!enabled)
            m_white.reset();
        Refresh();
        notify();
    }

    void set_steps(int steps)
    {
        m_steps = std::max(1, steps);
        Refresh();
    }

    void rescale()
    {
        m_scaled_for = wxSize(); // the bitmap is rasterised for the scale it was drawn at
        Refresh();
    }

    // The gesture stops where it is and the mark goes back to where it was before it. Called on every
    // path that ends the dialog, since ESC and the close box run no button handler.
    void cancel_drag()
    {
        if (m_drag >= 0)
            set_point(m_drag, m_drag_from);
        m_drag = -1;
        if (HasCapture())
            ReleaseMouse();
    }

    bool has_photo() const { return m_display.IsOk(); }
    int  corners_placed() const { return int(m_corners.size()); }
    bool complete() const { return m_corners.size() == 4; }
    bool white_pending() const { return m_white_enabled && !m_white.has_value(); }

    ChromaWedgeMarks marks() const
    {
        ChromaWedgeMarks marks;
        for (size_t i = 0; i < 4 && i < m_corners.size(); ++i)
            marks.corners[i] = m_corners[i];
        if (m_white.has_value()) {
            marks.has_white       = true;
            marks.white_center    = *m_white;
            marks.white_radius_px = white_radius();
        }
        return marks;
    }

private:
    wxSize             m_photo_size;
    wxImage            m_display;
    wxBitmap           m_bitmap;
    wxSize             m_scaled_for;
    std::vector<Vec2d> m_corners; // photo pixels, in the order ChromaWedgeMarks documents
    std::optional<Vec2d> m_white;
    bool               m_white_enabled = false;
    int                m_steps         = 16;
    // Which mark is being dragged: a corner 0..3, WHITE_MARK for the white disc, -1 for none.
    int                m_drag = -1;
    Vec2d              m_drag_from = Vec2d::Zero();

    static constexpr int WHITE_MARK = 4;

    void notify()
    {
        if (on_change)
            on_change();
    }

    double white_radius() const
    {
        if (m_corners.size() >= 2)
            return std::max(3., WHITE_RADIUS_OF_WEDGE * (m_corners[1] - m_corners[0]).norm());
        return std::max(3., 0.02 * std::hypot(double(m_photo_size.x), double(m_photo_size.y)));
    }

    wxRect image_rect() const
    {
        const wxSize area = GetClientSize();
        const int    pad  = FromDIP(8);
        if (m_photo_size.x <= 0 || m_photo_size.y <= 0 || area.x <= 2 * pad || area.y <= 2 * pad)
            return wxRect();
        const double aspect = double(m_photo_size.x) / double(m_photo_size.y);
        int          w      = area.x - 2 * pad;
        int          h      = int(std::lround(double(w) / aspect));
        if (h > area.y - 2 * pad) {
            h = area.y - 2 * pad;
            w = int(std::lround(double(h) * aspect));
        }
        return wxRect((area.x - w) / 2, (area.y - h) / 2, std::max(1, w), std::max(1, h));
    }

    // Window coordinates and photo pixels, through the rectangle the photo is drawn in.
    double scale() const
    {
        const wxRect r = image_rect();
        return r.IsEmpty() ? 1. : double(r.width) / double(m_photo_size.x);
    }
    Vec2d to_photo(const wxPoint &p) const
    {
        const wxRect r = image_rect();
        const double k = scale();
        return Vec2d(std::clamp((p.x - r.x) / k, 0., double(m_photo_size.x)), std::clamp((p.y - r.y) / k, 0., double(m_photo_size.y)));
    }
    wxPoint2DDouble to_window(const Vec2d &p) const
    {
        const wxRect r = image_rect();
        const double k = scale();
        return wxPoint2DDouble(r.x + p.x() * k, r.y + p.y() * k);
    }

    Vec2d point(int mark) const { return mark == WHITE_MARK ? m_white.value_or(Vec2d::Zero()) : m_corners[size_t(mark)]; }
    void  set_point(int mark, const Vec2d &p)
    {
        if (mark == WHITE_MARK)
            m_white = p;
        else if (mark >= 0 && size_t(mark) < m_corners.size())
            m_corners[size_t(mark)] = p;
    }

    // The mark under the cursor, nearest first, or -1.
    int hit(const wxPoint &pos) const
    {
        const double reach = FromDIP(10);
        int          best  = -1;
        double       best_d = reach * reach;
        const auto   test   = [&](int mark) {
            const wxPoint2DDouble w  = to_window(point(mark));
            const double          dx = w.m_x - pos.x, dy = w.m_y - pos.y;
            if (dx * dx + dy * dy <= best_d) {
                best_d = dx * dx + dy * dy;
                best   = mark;
            }
        };
        for (int i = 0; i < int(m_corners.size()); ++i)
            test(i);
        if (m_white.has_value())
            test(WHITE_MARK);
        return best;
    }

    void begin_drag(int mark)
    {
        m_drag      = mark;
        m_drag_from = point(mark);
        if (!HasCapture())
            CaptureMouse();
    }

    void on_left_down(wxMouseEvent &evt)
    {
        evt.Skip();
        if (!has_photo() || m_drag >= 0)
            return;
        if (const int mark = hit(evt.GetPosition()); mark >= 0) {
            begin_drag(mark);
            return;
        }
        if (!image_rect().Contains(evt.GetPosition()))
            return;
        // A new mark is placed and picked up at once, so a press that lands a little off can be pulled
        // straight to where it belongs without letting go.
        if (m_corners.size() < 4) {
            m_corners.push_back(to_photo(evt.GetPosition()));
            begin_drag(int(m_corners.size()) - 1);
        } else if (white_pending()) {
            m_white = to_photo(evt.GetPosition());
            begin_drag(WHITE_MARK);
        } else
            return;
        Refresh();
        notify();
    }

    void on_motion(wxMouseEvent &evt)
    {
        evt.Skip();
        // Not gated on the event's button state, which macOS does not fill in on motion: the drag is
        // whatever the capture says it is, and it ends on the button-up or the capture being lost.
        if (m_drag >= 0) {
            set_point(m_drag, to_photo(evt.GetPosition()));
            Refresh();
            // The fit is a few milliseconds, so the readout follows the corner rather than jumping to a
            // new value when it is let go.
            notify();
        }
        SetCursor(m_drag >= 0 || hit(evt.GetPosition()) >= 0 ? wxCursor(wxCURSOR_HAND) :
                  (has_photo() && (m_corners.size() < 4 || white_pending()) && image_rect().Contains(evt.GetPosition())) ?
                                                                 wxCursor(wxCURSOR_CROSS) :
                                                                 wxNullCursor);
    }

    void on_left_up(wxMouseEvent &evt)
    {
        evt.Skip();
        const bool dragging = m_drag >= 0;
        if (HasCapture())
            ReleaseMouse();
        if (dragging) {
            m_drag = -1;
            Refresh();
            notify();
        }
    }

    void on_capture_lost(wxMouseCaptureLostEvent &)
    {
        // Cancel, never commit: the mark returns to where the drag picked it up.
        if (m_drag >= 0)
            set_point(m_drag, m_drag_from);
        m_drag = -1;
        Refresh();
        notify();
    }

    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(PHOTO_BACKGROUND));
        dc.Clear();

        std::unique_ptr<wxGraphicsContext> gc;
        const wxRect                       r = image_rect();
        if (!has_photo() || r.IsEmpty()) {
            gc.reset(wxGraphicsContext::Create(dc));
            if (!gc)
                return;
            gc->SetFont(Label::Body_14, wxColour(170, 170, 170));
            const wxString text = _L("No photo loaded");
            double         tw = 0., th = 0.;
            gc->GetTextExtent(text, &tw, &th);
            const wxSize area = GetClientSize();
            gc->DrawText(text, 0.5 * (area.x - tw), 0.5 * (area.y - th));
            return;
        }

        if (m_scaled_for != r.GetSize()) {
            // At the screen's own density, so a photo on a 4K monitor is drawn with the pixels it has.
            const double k  = GetDPIScaleFactor();
            const int    pw = std::max(1, int(std::lround(r.width * k)));
            const int    ph = std::max(1, int(std::lround(r.height * k)));
            m_bitmap        = wxBitmap(m_display.Scale(pw, ph, wxIMAGE_QUALITY_HIGH), -1, k);
            m_scaled_for    = r.GetSize();
        }
        dc.DrawBitmap(m_bitmap, r.x, r.y, false);

        gc.reset(wxGraphicsContext::Create(dc));
        if (!gc)
            return;
        const double line = std::max(1, FromDIP(2));

        // The patches that are measured, so a corner placed a step off is visible as patches straddling
        // two steps rather than as a strange number.
        ChromaHomography h;
        if (complete() && chroma_homography_unit_square({ m_corners[0], m_corners[1], m_corners[2], m_corners[3] }, h)) {
            gc->SetPen(wxPen(wxColour(255, 255, 255, 150), 1));
            gc->SetBrush(*wxTRANSPARENT_BRUSH);
            for (int i = 0; i < m_steps; ++i) {
                // The same margins chroma_sample_wedge() samples inside.
                const double   v0 = (double(i) + 0.25) / double(m_steps), v1 = (double(i) + 0.75) / double(m_steps);
                const Vec2d    q[4] = { chroma_homography_apply(h, Vec2d(0.2, v0)), chroma_homography_apply(h, Vec2d(0.8, v0)),
                                        chroma_homography_apply(h, Vec2d(0.8, v1)), chroma_homography_apply(h, Vec2d(0.2, v1)) };
                wxGraphicsPath path = gc->CreatePath();
                for (int k = 0; k < 4; ++k) {
                    const wxPoint2DDouble w = to_window(q[k]);
                    if (k == 0)
                        path.MoveToPoint(w);
                    else
                        path.AddLineToPoint(w);
                }
                path.CloseSubpath();
                gc->StrokePath(path);
            }
        }

        // The outline: the thin end in the accent colour, the rest in white.
        if (m_corners.size() >= 2) {
            gc->SetPen(wxPen(*wxWHITE, line));
            for (size_t i = 1; i < m_corners.size(); ++i)
                if (i != 1)
                    gc->StrokeLine(to_window(m_corners[i - 1]).m_x, to_window(m_corners[i - 1]).m_y,
                                   to_window(m_corners[i]).m_x, to_window(m_corners[i]).m_y);
            if (complete())
                gc->StrokeLine(to_window(m_corners[3]).m_x, to_window(m_corners[3]).m_y, to_window(m_corners[0]).m_x,
                               to_window(m_corners[0]).m_y);
            gc->SetPen(wxPen(ACCENT, 2. * line));
            gc->StrokeLine(to_window(m_corners[0]).m_x, to_window(m_corners[0]).m_y, to_window(m_corners[1]).m_x,
                           to_window(m_corners[1]).m_y);
        }

        if (m_white.has_value()) {
            const wxPoint2DDouble c   = to_window(*m_white);
            const double          rad = white_radius() * scale();
            gc->SetBrush(*wxTRANSPARENT_BRUSH);
            gc->SetPen(wxPen(wxColour(0, 0, 0, 160), line + 2.));
            gc->DrawEllipse(c.m_x - rad, c.m_y - rad, 2. * rad, 2. * rad);
            gc->SetPen(wxPen(*wxWHITE, line));
            gc->DrawEllipse(c.m_x - rad, c.m_y - rad, 2. * rad, 2. * rad);
        }

        // The corner handles, numbered in the order they were asked for.
        const double grip = FromDIP(9);
        gc->SetFont(Label::Body_12, wxColour(30, 30, 30));
        for (size_t i = 0; i < m_corners.size(); ++i) {
            const wxPoint2DDouble c = to_window(m_corners[i]);
            gc->SetPen(wxPen(wxColour(0, 0, 0, 160), 1));
            gc->SetBrush(wxBrush(i < 2 ? ACCENT : *wxWHITE));
            gc->DrawEllipse(c.m_x - grip, c.m_y - grip, 2. * grip, 2. * grip);
            const wxString n = wxString::Format("%d", int(i) + 1);
            double         tw = 0., th = 0.;
            gc->GetTextExtent(n, &tw, &th);
            gc->DrawText(n, c.m_x - 0.5 * tw, c.m_y - 0.5 * th);
        }
    }
};

// Each step as two stacked blocks: what the photo shows above, what the model predicts below. A step
// whose two halves differ is where the fit and the print disagree.
class ChromaCalibrationDialog::StepsPanel : public wxPanel
{
public:
    explicit StepsPanel(wxWindow *parent) : wxPanel(parent, wxID_ANY)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &StepsPanel::on_paint, this);
        Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) {
            Refresh();
            evt.Skip();
        });
    }

    void set_steps(std::vector<ChromaCalibrationStep> steps)
    {
        m_steps = std::move(steps);
        Refresh();
    }

private:
    std::vector<ChromaCalibrationStep> m_steps;

    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
        dc.Clear();
        if (m_steps.empty())
            return;
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc)
            return;
        const wxSize area = GetClientSize();
        const double gap  = FromDIP(2);
        const double w    = (area.x - gap * double(m_steps.size() - 1)) / double(m_steps.size());
        const double half = 0.5 * area.y;
        gc->SetPen(*wxTRANSPARENT_PEN);
        for (size_t i = 0; i < m_steps.size(); ++i) {
            const double x = double(i) * (w + gap);
            gc->SetBrush(wxBrush(to_wx(m_steps[i].measured)));
            gc->DrawRectangle(x, 0., w, half);
            gc->SetBrush(wxBrush(to_wx(m_steps[i].predicted)));
            gc->DrawRectangle(x, half, w, area.y - half);
        }
    }
};

// One colour as a rounded swatch, or an empty outline when there is none yet.
class ChromaCalibrationDialog::Swatch : public wxPanel
{
public:
    explicit Swatch(wxWindow *parent) : wxPanel(parent, wxID_ANY)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &Swatch::on_paint, this);
    }

    void set_color(std::optional<ColorRGB> color)
    {
        m_color = color;
        Refresh();
    }

private:
    std::optional<ColorRGB> m_color;

    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc)
            return;
        const wxSize area = GetClientSize();
        const bool   dark = wxGetApp().dark_mode();
        gc->SetPen(wxPen(dark ? wxColour(90, 90, 96) : wxColour(200, 200, 200), 1));
        gc->SetBrush(m_color.has_value() ? wxBrush(to_wx(*m_color)) : *wxTRANSPARENT_BRUSH);
        gc->DrawRoundedRectangle(0.5, 0.5, area.x - 1., area.y - 1., FromDIP(4));
    }
};

ChromaCalibrationDialog::ChromaCalibrationDialog(wxWindow *parent, const ChromaWedge &wedge, const ChromaFilament &filament,
                                                 const ChromaFilament &base)
    : DPIDialog(parent ? parent : static_cast<wxWindow *>(wxGetApp().mainframe), wxID_ANY, _L("Measure a filament from a photo"),
                wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX | wxRESIZE_BORDER)
{
    m_setup.wedge    = wedge;
    m_setup.filament = filament;
    m_setup.base     = base;

    SetBackgroundColour(*wxWHITE);
    SetFont(Label::Body_14);

    auto *top = new wxBoxSizer(wxVERTICAL);

    m_hint = new Label(this, wxEmptyString);
    top->Add(m_hint, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));

    auto *body    = new wxBoxSizer(wxHORIZONTAL);
    m_photo_panel = new PhotoPanel(this);
    m_photo_panel->SetMinSize(FromDIP(wxSize(560, 420)));
    m_photo_panel->set_steps(wedge.steps);
    body->Add(m_photo_panel, 1, wxEXPAND);

    auto *side     = new wxBoxSizer(wxVERTICAL);
    auto *swatches = new wxBoxSizer(wxHORIZONTAL);
    const auto swatch_column = [&](Swatch *&swatch, const wxString &caption) {
        auto *col = new wxBoxSizer(wxVERTICAL);
        swatch    = new Swatch(this);
        swatch->SetMinSize(FromDIP(wxSize(56, 40)));
        col->Add(swatch, 0, wxBOTTOM, FromDIP(4));
        col->Add(new Label(this, Label::Body_12, caption), 0);
        swatches->Add(col, 0, wxRIGHT, FromDIP(12));
    };
    // TRN The filament's color as the stack has it now, beside the one measured from the photo.
    swatch_column(m_was, _L("Current"));
    // TRN The filament's color as measured from the photo.
    swatch_column(m_measured, _L("Measured"));
    m_was->set_color(filament.color);
    side->Add(swatches, 0, wxBOTTOM, FromDIP(12));

    m_td      = new Label(this, Label::Head_14, wxEmptyString);
    m_quality = new Label(this, wxEmptyString);
    m_notes   = new Label(this, Label::Body_12, wxEmptyString);
    for (Label *label : { m_td, m_quality, m_notes }) {
        label->SetMinSize(wxSize(side_width(), -1));
        side->Add(label, 0, wxBOTTOM, FromDIP(8));
    }
    body->Add(side, 0, wxEXPAND | wxLEFT, FromDIP(12));
    top->Add(body, 1, wxEXPAND | wxALL, FromDIP(12));

    m_steps_caption = new Label(this, Label::Body_12, _L("Each step as photographed (top) and as the model predicts it (bottom)."));
    top->Add(m_steps_caption, 0, wxLEFT | wxRIGHT, FromDIP(12));
    m_steps = new StepsPanel(this);
    m_steps->SetMinSize(wxSize(-1, FromDIP(44)));
    top->Add(m_steps, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));

    m_white = new LabeledCheckBox(this, _L("Balance the colors on something white in the photo"));
    m_white->SetToolTip(_L("Mark a sheet of white paper lit like the print. Without it, the colors can only be balanced on the "
                           "base filament, which says nothing when the base is dark."));
    top->Add(m_white, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(12));

    // Two actions on the left, the answer on the right. The custom labels are marked for extraction
    // here; DialogButtons translates them itself.
    m_buttons = new DialogButtons(this, { L("Load photo"), L("Clear corners"), L("Use it"), "Cancel" }, _L("Use it"), 2);
    top->Add(m_buttons, 0, wxEXPAND | wxTOP, FromDIP(8));

    m_buttons->GetButtonFromIndex(0)->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) {
        // After the click, not inside it: the file dialog is modal and the button is still on the stack.
        CallAfter([this]() { load_photo(); });
    });
    m_buttons->GetButtonFromIndex(1)->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { m_photo_panel->clear_marks(); });
    m_buttons->GetButtonFromIndex(2)->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) {
        if (m_result.ok())
            EndModal(wxID_OK);
    });
    m_white->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &) { m_photo_panel->set_white_enabled(m_white->GetValue()); });
    m_photo_panel->on_change = [this]() { analyse(); };
    // ESC and the close box end the dialog without any button handler: a drag still in progress is
    // cancelled here so the capture cannot outlive it.
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &evt) {
        m_photo_panel->cancel_drag();
        evt.Skip();
    });

    analyse();

    SetSizerAndFit(top);
    CenterOnParent();
    wxGetApp().UpdateDlgDarkUI(this);
}

ChromaCalibrationDialog::~ChromaCalibrationDialog() = default;

int ChromaCalibrationDialog::side_width() const { return FromDIP(240); }

void ChromaCalibrationDialog::set_text(Label *label, const wxString &text)
{
    label->SetLabel(text);
    label->Wrap(side_width());
}

void ChromaCalibrationDialog::load_photo()
{
    const wxString wildcard = _L("Images") + " (*.jpg;*.jpeg;*.png;*.bmp)|*.jpg;*.JPG;*.jpeg;*.JPEG;*.png;*.PNG;*.bmp;*.BMP";
    wxFileDialog   dialog(this, _L("Choose a photo of the wedge"), wxEmptyString, wxEmptyString, wildcard,
                          wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK)
        return;

    wxImage image;
    {
        // The image handlers report a bad file through wxLog, which would put up a second, unstyled
        // message box over the one below.
        wxLogNull quiet;
        image.LoadFile(dialog.GetPath());
    }
    if (!image.IsOk() || image.GetWidth() <= 0 || image.GetHeight() <= 0) {
        MessageDialog(this, _L("This picture could not be read."), _L("Measure a filament from a photo"), wxOK | wxICON_ERROR)
            .ShowModal();
        return;
    }
    m_photo = image;
    m_photo_panel->set_photo(m_photo);
    analyse();
}

void ChromaCalibrationDialog::update_hint()
{
    wxString hint;
    if (!m_photo_panel->has_photo())
        hint = _L("Load a photo of the printed wedge, taken from straight above in even light and without flash.");
    else if (m_photo_panel->corners_placed() == 0)
        hint = _L("Click a corner of the thin end of the wedge, where the staircase is a single layer tall.");
    else if (m_photo_panel->corners_placed() == 1)
        hint = _L("Click the other corner of the thin end.");
    else if (m_photo_panel->corners_placed() == 2)
        hint = _L("Click the corner of the thick end on the same side as the last corner.");
    else if (m_photo_panel->corners_placed() == 3)
        hint = _L("Click the last corner of the thick end.");
    else if (m_photo_panel->white_pending())
        hint = _L("Click on something white in the photo, such as a sheet of paper, to balance the colors.");
    else
        hint = _L("Drag a corner to adjust it. The outlined patches are what is measured.");
    m_hint->SetLabel(hint);
}

void ChromaCalibrationDialog::analyse()
{
    update_hint();
    m_result = ChromaCalibration{};
    m_result.error = ChromaCalibrationError::NoPhoto;

    wxString td, quality, notes;
    if (m_photo.IsOk() && m_photo_panel->complete()) {
        m_result = chroma_calibrate_from_photo(m_photo.GetData(), m_photo.GetWidth(), m_photo.GetHeight(),
                                               m_photo_panel->marks(), m_setup);
        switch (m_result.error) {
        case ChromaCalibrationError::None: break;
        case ChromaCalibrationError::NoPhoto: notes = _L("This picture could not be read."); break;
        case ChromaCalibrationError::BadCorners:
            notes = _L("These corners do not outline the wedge. Place them on the four corners of its top face, in order around it.");
            break;
        case ChromaCalibrationError::TooFewSteps: notes = _L("A wedge needs at least three steps to be measured."); break;
        case ChromaCalibrationError::NoContrast:
            notes = _L("The steps all look the same, so there is nothing to measure. Print the wedge over a base of a contrasting color.");
            break;
        }
    }

    if (m_result.ok()) {
        // TRN %1% is the measured transmission distance in millimetres, %2% the one the stack has now.
        td = format_wxstr(_L("Transmission distance: %1$.1f mm (now %2$.1f mm)"), m_result.td_mm, m_setup.filament.td_mm);

        // TRN dE is the colour difference unit; under 3 two colours look alike.
        if (m_result.mean_delta_e < GOOD_FIT_DE)
            quality = format_wxstr(_L("Good fit: the steps are %1$.1f dE from the model on average."), m_result.mean_delta_e);
        else if (m_result.mean_delta_e < FAIR_FIT_DE)
            quality = format_wxstr(_L("Fair fit: the steps are %1$.1f dE from the model on average. Check the corners and the lighting."),
                                   m_result.mean_delta_e);
        else
            quality = format_wxstr(_L("Poor fit: the steps are %1$.1f dE from the model on average. Check the corners, glare and "
                                      "lighting before using this."),
                                   m_result.mean_delta_e);

        std::vector<wxString> lines;
        if (m_result.covered_step == 1)
            lines.push_back(_L("The filament covered the base in a single layer, so its TD is at most this. Print the wedge at a "
                               "thinner layer height to measure it."));
        else if (m_result.covered_step == 0)
            lines.push_back(_L("The base still shows through the thickest step, so the TD is read from the start of the curve. A "
                               "wedge with more steps would measure it better."));
        switch (m_result.reference) {
        case ChromaCalibrationReference::Base: lines.push_back(_L("The colors are balanced on the base filament.")); break;
        case ChromaCalibrationReference::White: lines.push_back(_L("The colors are balanced on the white reference.")); break;
        case ChromaCalibrationReference::Preset:
            lines.push_back(_L("The base is too dark to balance the colors on, so the color is kept from the preset. Mark something "
                               "white in the photo to measure it."));
            break;
        }
        if (m_result.reversed)
            lines.push_back(_L("The corners were marked from the thick end, so the steps were read the other way round."));
        for (const wxString &line : lines)
            notes += (notes.empty() ? wxString() : wxString("\n\n")) + line;
    }

    set_text(m_td, td);
    set_text(m_quality, quality);
    set_text(m_notes, notes);
    m_measured->set_color(m_result.ok() ? std::optional<ColorRGB>(m_result.color) : std::nullopt);
    m_steps->set_steps(m_result.ok() ? m_result.steps : std::vector<ChromaCalibrationStep>{});
    if (Button *use = m_buttons->GetButtonFromIndex(2); use != nullptr)
        use->Enable(m_result.ok());
    // The width the dialog is built at: the photo's minimum, the gap and the side column.
    m_hint->Wrap(FromDIP(560 + 12) + side_width());
    Layout();
}

void ChromaCalibrationDialog::on_dpi_changed(const wxRect &)
{
    m_photo_panel->SetMinSize(FromDIP(wxSize(560, 420)));
    m_photo_panel->rescale();
    m_steps->SetMinSize(wxSize(-1, FromDIP(44)));
    m_was->SetMinSize(FromDIP(wxSize(56, 40)));
    m_measured->SetMinSize(FromDIP(wxSize(56, 40)));
    for (Label *label : { m_td, m_quality, m_notes })
        label->SetMinSize(wxSize(side_width(), -1));
    m_white->Rescale();
    analyse();
    GetSizer()->SetSizeHints(this);
    Refresh();
}

std::optional<ChromaCalibration> calibrate_filament_from_photo(wxWindow *parent, const ChromaWedge &wedge,
                                                               const ChromaFilament &filament, const ChromaFilament &base)
{
    ChromaCalibrationDialog dialog(parent, wedge, filament, base);
    if (dialog.ShowModal() != wxID_OK || !dialog.result().ok())
        return std::nullopt;
    return dialog.result();
}

}} // namespace Slic3r::GUI
