#ifndef slic3r_SplashScreen_hpp_
#define slic3r_SplashScreen_hpp_

// The window OrcaSlicer shows while it loads, and the same look for the updater helper's
// progress window. The drawing lives here, outside GUI_App.cpp, and touches wxWidgets only,
// apart from the GTK call that drops the Wayland title bar: the helper is a separate small
// binary that cannot link libslic3r_gui, and it is built on Windows only, so that branch
// never reaches it.
//
// The two shells differ on purpose. The application's splash is a wxSplashScreen: borderless,
// no taskbar entry, shown as it is built. The helper draws the same art inside an ordinary
// frame, because a window that cannot be raised or reached from the taskbar is unusable once
// the application it was started for has closed.

#include <wx/bitmap.h>
#include <wx/colour.h>
#include <wx/dc.h>
#include <wx/event.h>
#include <wx/eventfilter.h>
#include <wx/font.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/splash.h>
#include <wx/string.h>

namespace Slic3r {
namespace GUI {

// The colours the window is drawn with. The caller picks them: only the application knows
// its own theme palette.
struct SplashPalette
{
    wxColour background;
    wxColour text;
    wxColour progress_background;
    wxColour progress;
};

// Everything the splash draws. It holds no window: both shells paint it.
struct SplashArt
{
    // Scales a base font for the display the window is on. The application passes its own,
    // which reads the per-display DPI; left out, the font is scaled on its own.
    using FontScaler = void (*)(wxFont& font, float scale, const wxWindow* window);

    wxBitmap      logo;
    SplashPalette palette;
    wxString      version_text;
    wxString      action_text;   // the line under the version, until a step replaces it
    wxFont        version_font;
    wxFont        action_font;
    FontScaler    scaler     = nullptr;
    int           progress_h = 6;
    // Space kept clear above the bar, for a shell that draws a control there. The updater
    // helper's Cancel button sits in it; the application's splash leaves it at zero.
    int           action_reserved_bottom = 0;
};

// Scales the version font for `window`, once, before the window paints.
void prepare_splash_art(SplashArt& art, const wxWindow* window);

// Paints `art` into `dc`, which covers `target`. `action_text` sits under the version line,
// and `progress` (0 to 100) fills the bar along the bottom edge.
void paint_splash(wxWindow& target, wxDC& dc, const SplashArt& art, const wxString& action_text, int progress);

// A painted child window, for a window that supplies its own shell. The updater helper draws
// this inside an ordinary frame. The logo is fitted to the panel when it paints, so the panel
// may be created at any size and resized later.
class SplashPanel : public wxPanel
{
public:
    SplashPanel(wxWindow* parent, const SplashArt& art);

    // A progress below zero keeps the bar where it is, for a step with nothing to report.
    void SetText(const wxString& text, int progress);

private:
    void on_paint(wxPaintEvent& event);

    SplashArt m_art;
    // The logo fitted to this panel's last painted size, so a repaint does not rescale it.
    wxBitmap  m_fitted_logo;
    wxSize    m_fitted_size;
    wxString  m_text;
    int       m_progress = 0;
};

// The application's own splash. wxSplashScreen forces a borderless tool window with no
// taskbar entry, ignores a click and shows itself as it is built, which is what a splash
// wants and what the helper must not have.
class SplashScreen : public wxSplashScreen
{
public:
    SplashScreen(const wxSize& size, const SplashArt& art, wxPoint pos = wxDefaultPosition);

    // Replaces the line under the version text and sets the bar. The bar never goes back:
    // startup reports the furthest step it has reached.
    void SetText(const wxString& text, int progress);

    // wxSplashScreen closes itself on any key press or mouse click. The splash must outlive
    // a stray click during the slow part of startup, so it is closed by its owner only.
    int FilterEvent(wxEvent&) override { return wxEventFilter::Event_Skip; }

private:
    void on_paint(wxPaintEvent& event);

    SplashArt m_art;
    wxString  m_text;
    int       m_progress = 0;
};

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_SplashScreen_hpp_
