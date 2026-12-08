#include "ChromaColorPickDialog.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <libslic3r/Color.hpp>
#include <libslic3r/ChromaStack.hpp>
#include <memory>
#include <optional>

#include <slic3r/GUI/GUI_Utils.hpp>
#include <wx/bitmap.h>
#include <wx/brush.h>
#include <wx/colour.h>
#include <wx/cursor.h>
#include <wx/dcbuffer.h>
#include <wx/event.h>
#include <wx/filedlg.h>
#include <wx/gdicmn.h>
#include <wx/geometry.h>
#include <wx/graphics.h>
#include <wx/image.h>
#include <wx/log.h>
#include <wx/panel.h>
#include <wx/pen.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/toplevel.h>
#include <wx/window.h>

#include "libslic3r/ChromaCalibration.hpp"
#include "libslic3r/Point.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/DialogButtons.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/LabeledCheckBox.hpp"

namespace Slic3r { namespace GUI {

namespace {

// The photo against a neutral dark surround, as the wedge's photo dialog shows it.
const wxColour PHOTO_BACKGROUND(28, 28, 30);
const wxColour ACCENT(0, 150, 136);

// A display copy no larger than this on its longer side; the colour is read from the full photo.
constexpr int DISPLAY_MAX_PX = 2048;

// How much of the photo a mark reads, as a fraction of its diagonal: a few hundred pixels in any usable
// photo, enough to average out the layer lines, and still small enough to stay on a test tile.
constexpr double MARK_RADIUS_OF_DIAGONAL = 0.015;

// Above this the patch is uneven enough to say so; see ChromaPatchSample::spread.
constexpr float UNEVEN_SPREAD = 0.04f;

wxColour to_wx(const ColorRGB &c)
{
    const auto byte = [](float v) { return (unsigned char) std::lround(std::clamp(v, 0.f, 1.f) * 255.f); };
    return wxColour(byte(c.r()), byte(c.g()), byte(c.b()));
}

} // namespace

// The photo, with the two marks: the plastic, in the accent colour, and the white, in white. A click
// puts the next mark down, or moves the nearer one once both are there.
class ChromaColorPickDialog::PhotoPanel : public wxPanel
{
public:
    explicit PhotoPanel(wxWindow *parent) : wxPanel(parent, wxID_ANY)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &PhotoPanel::on_paint, this);
        Bind(wxEVT_LEFT_DOWN, &PhotoPanel::on_left_down, this);
        Bind(wxEVT_MOTION, [this](wxMouseEvent &evt) {
            evt.Skip();
            SetCursor(has_photo() && image_rect().Contains(evt.GetPosition()) ? wxCursor(wxCURSOR_CROSS) : wxNullCursor);
        });
        Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) {
            evt.Skip();
            Refresh();
        });
    }

    std::function<void()> on_change;

    void set_photo(const wxImage &photo)
    {
        m_photo_size = photo.GetSize();
        const int longest = std::max(photo.GetWidth(), photo.GetHeight());
        if (longest > DISPLAY_MAX_PX) {
            const double k = double(DISPLAY_MAX_PX) / double(longest);
            m_display      = photo.Scale(std::max(1, int(std::lround(photo.GetWidth() * k))),
                                         std::max(1, int(std::lround(photo.GetHeight() * k))), wxIMAGE_QUALITY_HIGH);
        } else
            m_display = photo.Copy();
        m_scaled_for = wxSize();
        m_plastic.reset();
        m_white.reset();
        Refresh();
    }

    void set_white_enabled(bool enabled)
    {
        m_white_enabled = enabled;
        if (!enabled)
            m_white.reset();
        Refresh();
    }

    bool                        has_photo() const { return m_photo_size.x > 0 && m_photo_size.y > 0; }
    const std::optional<Vec2d> &plastic() const { return m_plastic; }
    const std::optional<Vec2d> &white() const { return m_white; }
    bool                        white_pending() const { return m_white_enabled && m_plastic.has_value() && !m_white.has_value(); }
    double                      radius() const
    {
        return std::max(3., MARK_RADIUS_OF_DIAGONAL * std::hypot(double(m_photo_size.x), double(m_photo_size.y)));
    }

    void rescale()
    {
        m_scaled_for = wxSize();
        Refresh();
    }

private:
    wxImage              m_display;
    wxBitmap             m_bitmap;
    wxSize               m_scaled_for;
    wxSize               m_photo_size;
    std::optional<Vec2d> m_plastic;
    std::optional<Vec2d> m_white;
    bool                 m_white_enabled = false;

    wxRect image_rect() const
    {
        const wxSize area = GetClientSize();
        const int    pad  = FromDIP(8);
        if (!has_photo() || area.x <= 2 * pad || area.y <= 2 * pad)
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

    void on_left_down(wxMouseEvent &evt)
    {
        evt.Skip();
        if (!has_photo() || !image_rect().Contains(evt.GetPosition()))
            return;
        const Vec2d p = to_photo(evt.GetPosition());
        if (!m_plastic.has_value() || !m_white_enabled)
            m_plastic = p;
        else if (!m_white.has_value())
            m_white = p;
        else if ((p - *m_plastic).squaredNorm() <= (p - *m_white).squaredNorm())
            m_plastic = p;
        else
            m_white = p;
        Refresh();
        if (on_change)
            on_change();
    }

    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(PHOTO_BACKGROUND));
        dc.Clear();
        const wxRect r = image_rect();
        if (r.IsEmpty())
            return;
        if (m_scaled_for != r.GetSize()) {
            const double k  = GetDPIScaleFactor();
            const int    pw = std::max(1, int(std::lround(r.width * k)));
            const int    ph = std::max(1, int(std::lround(r.height * k)));
            m_bitmap        = wxBitmap(m_display.Scale(pw, ph, wxIMAGE_QUALITY_HIGH), -1, k);
            m_scaled_for    = r.GetSize();
        }
        dc.DrawBitmap(m_bitmap, r.x, r.y, false);

        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc)
            return;
        // The circle is the area that is read, so a mark that straddles an edge shows it.
        const double rad  = std::max(4., radius() * scale());
        const auto   mark = [&](const Vec2d &at, const wxColour &colour) {
            const wxPoint2DDouble c = to_window(at);
            gc->SetBrush(*wxTRANSPARENT_BRUSH);
            gc->SetPen(wxPen(wxColour(0, 0, 0, 160), std::max(3, FromDIP(4))));
            gc->DrawEllipse(c.m_x - rad, c.m_y - rad, 2. * rad, 2. * rad);
            gc->SetPen(wxPen(colour, std::max(2, FromDIP(2))));
            gc->DrawEllipse(c.m_x - rad, c.m_y - rad, 2. * rad, 2. * rad);
        };
        if (m_plastic.has_value())
            mark(*m_plastic, ACCENT);
        if (m_white.has_value())
            mark(*m_white, *wxWHITE);
    }
};

class ChromaColorPickDialog::Swatch : public wxPanel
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
        gc->SetPen(wxPen(wxGetApp().dark_mode() ? wxColour(90, 90, 96) : wxColour(200, 200, 200), 1));
        gc->SetBrush(m_color.has_value() ? wxBrush(to_wx(*m_color)) : *wxTRANSPARENT_BRUSH);
        gc->DrawRoundedRectangle(0.5, 0.5, area.x - 1., area.y - 1., FromDIP(4));
    }
};

ChromaColorPickDialog::ChromaColorPickDialog(wxWindow *parent, const ChromaFilament &filament)
    : DPIDialog(parent ? parent : static_cast<wxWindow *>(wxGetApp().mainframe), wxID_ANY, _L("Filament color from a photo"),
                wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX | wxRESIZE_BORDER)
    , m_result(filament.color)
{
    SetBackgroundColour(*wxWHITE);
    SetFont(Label::Body_14);

    auto *top = new wxBoxSizer(wxVERTICAL);
    m_hint    = new Label(this, wxEmptyString);
    top->Add(m_hint, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));

    auto *body    = new wxBoxSizer(wxHORIZONTAL);
    m_photo_panel = new PhotoPanel(this);
    m_photo_panel->SetMinSize(FromDIP(wxSize(560, 420)));
    body->Add(m_photo_panel, 1, wxEXPAND);

    auto *side     = new wxBoxSizer(wxVERTICAL);
    auto *swatches = new wxBoxSizer(wxHORIZONTAL);
    const auto swatch_column = [&](Swatch *&swatch, const wxString &caption) {
        auto *col = new wxBoxSizer(wxVERTICAL);
        swatch    = new Swatch(this);
        swatch->SetMinSize(FromDIP(wxSize(72, 56)));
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
    m_notes = new Label(this, Label::Body_12, wxEmptyString);
    m_notes->SetMinSize(wxSize(side_width(), -1));
    side->Add(m_notes, 0);
    body->Add(side, 0, wxEXPAND | wxLEFT, FromDIP(12));
    top->Add(body, 1, wxEXPAND | wxALL, FromDIP(12));

    m_white = new LabeledCheckBox(this, _L("Balance the colors on something white in the photo"));
    m_white->SetToolTip(_L("Mark a sheet of white paper lit like the print. It takes out the color of the lamp and of "
                           "the camera's white balance, so the measured color is the plastic's own."));
    m_white->SetValue(true);
    top->Add(m_white, 0, wxLEFT | wxRIGHT, FromDIP(12));

    m_buttons = new DialogButtons(this, { L("Load photo"), L("Use it"), "Cancel" }, _L("Use it"), 1);
    top->Add(m_buttons, 0, wxEXPAND | wxTOP, FromDIP(8));

    m_buttons->GetButtonFromIndex(0)->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { CallAfter([this]() { load_photo(); }); });
    m_buttons->GetButtonFromIndex(1)->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) {
        if (m_photo_panel->plastic().has_value() && !m_photo_panel->white_pending())
            EndModal(wxID_OK);
    });
    m_white->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &) {
        m_photo_panel->set_white_enabled(m_white->GetValue());
        analyse();
    });
    m_photo_panel->set_white_enabled(true);
    m_photo_panel->on_change = [this]() { analyse(); };

    analyse();
    SetSizerAndFit(top);
    CenterOnParent();
    wxGetApp().UpdateDlgDarkUI(this);
}

ChromaColorPickDialog::~ChromaColorPickDialog() = default;

int ChromaColorPickDialog::side_width() const { return FromDIP(200); }

void ChromaColorPickDialog::load_photo()
{
    const wxString wildcard = _L("Images") + " (*.jpg;*.jpeg;*.png;*.bmp)|*.jpg;*.JPG;*.jpeg;*.JPEG;*.png;*.PNG;*.bmp;*.BMP";
    wxFileDialog   dialog(this, _L("Choose a photo of the print"), wxEmptyString, wxEmptyString, wildcard,
                          wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK)
        return;
    wxImage image;
    {
        // The image handlers report a bad file through wxLog, which would put up a second message box.
        wxLogNull quiet;
        image.LoadFile(dialog.GetPath());
    }
    if (!image.IsOk() || image.GetWidth() <= 0 || image.GetHeight() <= 0) {
        MessageDialog(this, _L("This picture could not be read."), _L("Filament color from a photo"), wxOK | wxICON_ERROR).ShowModal();
        return;
    }
    m_photo = image;
    m_photo_panel->set_photo(m_photo);
    analyse();
}

void ChromaColorPickDialog::analyse()
{
    std::optional<ColorRGB> measured;
    wxString                notes;
    if (m_photo.IsOk() && m_photo_panel->plastic().has_value()) {
        const uint8_t          *rgb = m_photo.GetData();
        const int               w = m_photo.GetWidth(), h = m_photo.GetHeight();
        const ChromaPatchSample plastic = chroma_sample_disc(rgb, w, h, *m_photo_panel->plastic(), m_photo_panel->radius());
        std::optional<ColorRGB> white;
        if (m_photo_panel->white().has_value()) {
            const ChromaPatchSample s = chroma_sample_disc(rgb, w, h, *m_photo_panel->white(), m_photo_panel->radius());
            if (s.samples > 0)
                white = s.color;
        }
        if (plastic.samples > 0) {
            measured = chroma_color_from_photo(plastic.color, white ? &*white : nullptr);
            m_result = *measured;
            notes    = wxString::FromUTF8(encode_color(*measured));
            if (plastic.spread > UNEVEN_SPREAD)
                notes += "\n\n" + _L("The marked area is uneven: a reflection, a shadow or an edge. Mark a flat, evenly lit "
                                     "part of the print.");
            if (!white && !m_white->GetValue())
                notes += "\n\n" + _L("Not balanced on a white: the color is as the camera saw it, lamp and all.");
        }
    }
    m_measured->set_color(measured);
    m_notes->SetLabel(notes);
    m_notes->Wrap(side_width());

    wxString hint;
    if (!m_photo_panel->has_photo())
        hint = _L("Load a photo of something printed in this filament, taken in daylight or even white light, without flash.");
    else if (!m_photo_panel->plastic().has_value())
        hint = _L("Click on a flat part of the print, at least a few layers thick so nothing shows through.");
    else if (m_photo_panel->white_pending())
        hint = _L("Click on something white in the photo, such as a sheet of paper, to balance the colors.");
    else
        hint = _L("Click again to move the nearer mark.");
    m_hint->SetLabel(hint);
    if (Button *use = m_buttons->GetButtonFromIndex(1); use != nullptr)
        use->Enable(measured.has_value() && !m_photo_panel->white_pending());
    Layout();
}

void ChromaColorPickDialog::on_dpi_changed(const wxRect &)
{
    m_photo_panel->SetMinSize(FromDIP(wxSize(560, 420)));
    m_photo_panel->rescale();
    m_was->SetMinSize(FromDIP(wxSize(72, 56)));
    m_measured->SetMinSize(FromDIP(wxSize(72, 56)));
    m_notes->SetMinSize(wxSize(side_width(), -1));
    m_white->Rescale();
    analyse();
    GetSizer()->SetSizeHints(this);
    Refresh();
}

std::optional<ColorRGB> pick_filament_color_from_photo(wxWindow *parent, const ChromaFilament &filament)
{
    ChromaColorPickDialog dialog(parent, filament);
    if (dialog.ShowModal() != wxID_OK)
        return std::nullopt;
    return dialog.result();
}

}} // namespace Slic3r::GUI
