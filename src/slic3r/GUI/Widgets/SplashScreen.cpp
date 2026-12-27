#include "slic3r/GUI/Widgets/SplashScreen.hpp"

#include <algorithm>
#include <vector>

#include <wx/dc.h>
#include <wx/dcclient.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/frame.h>
#include <wx/image.h>
#include <wx/string.h>
#include <wx/panel.h>
#include <wx/tokenzr.h>

#if defined(__WXGTK__)
#include "slic3r/GUI/LinuxDisplayBackend.hpp"
#endif

namespace Slic3r {
namespace GUI {

namespace {

// wxSplashScreen only takes the size of its bitmap: every pixel is painted by on_paint.
wxBitmap blank_canvas(const wxSize& size)
{
    return wxBitmap(size.GetWidth() > 0 && size.GetHeight() > 0 ? size : wxSize(480, 480));
}

// The action line is a whole sentence and the window is one splash wide, so it may take two
// lines; the rest is cut, because the same message is in the log and in the failure box.
std::vector<wxString> wrap_action_text(wxDC& dc, const wxString& text, int max_width)
{
    std::vector<wxString> lines;
    wxString              current;
    wxStringTokenizer     tokens(text, " ");
    while (tokens.HasMoreTokens()) {
        const wxString word      = tokens.GetNextToken();
        const wxString candidate = current.empty() ? word : current + " " + word;
        if (!current.empty() && max_width > 0 && dc.GetTextExtent(candidate).GetWidth() > max_width) {
            lines.push_back(current);
            current = word;
        } else {
            current = candidate;
        }
    }
    if (!current.empty())
        lines.push_back(current);

    if (lines.size() > 2) {
        lines.resize(2);
        lines.back() += "...";
    }
    // One word can be wider than the window: a path, a URL, a message without spaces.
    for (wxString& line : lines) {
        if (max_width <= 0 || dc.GetTextExtent(line).GetWidth() <= max_width)
            continue;
        while (line.length() > 1 && dc.GetTextExtent(line + "...").GetWidth() > max_width)
            line.RemoveLast();
        line += "...";
    }
    return lines;
}

void scale_font(wxFont& font, float scale, const wxWindow* window, SplashArt::FontScaler scaler)
{
    if (scaler != nullptr) {
        scaler(font, scale, window);
        return;
    }
    font.Scale(scale);
}

// Scales the version font for `window`, once, before the window paints.
void prepare_splash_art(SplashArt& art, const wxWindow* window)
{
    // Only the version line is scaled: it is the one piece of larger type.
    scale_font(art.version_font, 1.65f, window, art.scaler);
}

// Paints `art` into `dc`, which covers `target`. `action_text` sits under the version line,
// and `progress` (0 to 100) fills the bar along the bottom edge.
void paint_splash(wxWindow& target, wxDC& dc, const SplashArt& art, const wxString& action_text, int progress)
{
    const wxSize c_sz = target.GetClientSize();

    dc.SetBackground(wxBrush(art.palette.background));
    dc.Clear();
    if (art.logo.IsOk())
        dc.DrawBitmap(art.logo, 0, 0, true);

    wxRect rc = wxRect(0, 0, c_sz.GetWidth(), 0);
    dc.SetTextForeground(art.palette.text);

    dc.SetFont(art.version_font);
    rc.y      = c_sz.GetHeight() * 0.72;
    rc.height = dc.GetTextExtent(art.version_text).GetHeight();
    dc.DrawLabel(art.version_text, rc, wxALIGN_CENTER);

    dc.SetFont(art.action_font);
    const std::vector<wxString> action_lines =
        wrap_action_text(dc, action_text, c_sz.GetWidth() - 2 * target.FromDIP(16));
    const int line_h      = dc.GetTextExtent("X").GetHeight();
    const int band_bottom = c_sz.GetHeight() - art.progress_h - art.action_reserved_bottom;
    // The usual place, unless the lines would reach into the reserved strip below it.
    rc.y = std::max<int>(0, std::min<int>(c_sz.GetHeight() * 0.85,
                                          band_bottom - static_cast<int>(action_lines.size()) * line_h));
    for (const wxString& line : action_lines) {
        rc.height = line_h;
        dc.DrawLabel(line, rc, wxALIGN_CENTER);
        rc.y += line_h;
    }

    const wxRect progress_rc(0, c_sz.GetHeight() - art.progress_h, c_sz.GetWidth(), art.progress_h);

    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(art.palette.progress_background));
    dc.DrawRectangle(progress_rc);

    const int fill_width = progress_rc.GetWidth() * std::clamp(progress, 0, 100) * 0.01;
    if (fill_width > 0) {
        dc.SetBrush(wxBrush(art.palette.progress));
        dc.DrawRectangle(0, progress_rc.GetTop(), fill_width, art.progress_h);
    }
}

} // namespace

// ---------------------------------------------------------------------------
// SplashPanel
// ---------------------------------------------------------------------------

SplashPanel::SplashPanel(wxWindow* parent, const SplashArt& art)
    : wxPanel(parent, wxID_ANY), m_art(art), m_text(art.action_text)
{
    // Painted by on_paint, so the background must not be erased first.
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetBackgroundColour(m_art.palette.background);
    prepare_splash_art(m_art, this);
    Bind(wxEVT_PAINT, &SplashPanel::on_paint, this);
}

void SplashPanel::SetText(const wxString& text, int progress)
{
    const int new_progress = progress < 0 ? m_progress : std::clamp(progress, 0, 100);
    if (m_text == text && m_progress == new_progress)
        return;
    m_text     = text;
    m_progress = new_progress;
    Refresh();
    Update();
}

void SplashPanel::on_paint(wxPaintEvent&)
{
    wxPaintDC dc(this);

    // The art comes from another process, which may run at another DPI, and this panel can be
    // resized. The fitted copy is kept until the size changes, because the window repaints on
    // every progress step.
    const wxSize area = GetClientSize();
    if (m_fitted_size != area) {
        m_fitted_size = area;
        m_fitted_logo = m_art.logo;
        if (m_fitted_logo.IsOk() && area.GetWidth() > 0 && area.GetHeight() > 0 && m_fitted_logo.GetSize() != area)
            m_fitted_logo = wxBitmap(
                m_fitted_logo.ConvertToImage().Scale(area.GetWidth(), area.GetHeight(), wxIMAGE_QUALITY_HIGH));
    }

    SplashArt art = m_art;
    art.logo      = m_fitted_logo;
    paint_splash(*this, dc, art, m_text, m_progress);
}

// ---------------------------------------------------------------------------
// SplashScreen
// ---------------------------------------------------------------------------

SplashScreen::SplashScreen(const wxSize& size, const SplashArt& art, wxPoint pos)
    // No wxSPLASH_TIMEOUT: the splash is closed explicitly once MainFrame is shown. The
    // former 1500 ms auto-timeout closed it long before init finished, leaving a blank
    // window on screen during the slow load_presets and main-window phases.
    : wxSplashScreen(blank_canvas(size), wxSPLASH_CENTRE_ON_SCREEN, 0, nullptr, wxID_ANY, wxDefaultPosition,
                     wxDefaultSize,
#ifdef __APPLE__
                     wxBORDER_NONE | wxFRAME_NO_TASKBAR | wxSTAY_ON_TOP
#else
                     wxBORDER_NONE | wxFRAME_NO_TASKBAR
#endif // __APPLE__
                     )
    , m_art(art)
    , m_text(art.action_text)
{
    SetPosition(pos);
    CenterOnScreen();

#if defined(__WXGTK__)
    // Wayland keeps a decoration of its own unless the window says otherwise. This runs in
    // the constructor, before the first paint, as it always has.
    remove_wayland_titlebar(this);
#endif

    m_art.progress_h = FromDIP(m_art.progress_h);
    prepare_splash_art(m_art, this);

    m_window->Bind(wxEVT_PAINT, &SplashScreen::on_paint, this);
    m_window->Refresh();
    m_window->Update();
}

void SplashScreen::SetText(const wxString& text, int progress)
{
    const int new_progress = std::max(m_progress, std::clamp(progress, 0, 100));
    if (m_text == text && m_progress == new_progress)
        return;
    m_text     = text;
    m_progress = new_progress;
    m_window->Refresh();
    m_window->Update();
#ifdef __WXOSX__
    // Without this the splash is not updated under macOS.
    wxYield();
#endif
}

void SplashScreen::on_paint(wxPaintEvent&)
{
    wxPaintDC dc(m_window);
    paint_splash(*m_window, dc, m_art, m_text, m_progress);
}

} // namespace GUI
} // namespace Slic3r
