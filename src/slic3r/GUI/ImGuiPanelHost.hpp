#ifndef slic3r_ImGuiPanelHost_hpp_
#define slic3r_ImGuiPanelHost_hpp_

// An ImGui panel drawn outside the 3D view, in a window of its own (ImGuiPanelFrame) that can go
// anywhere, a second screen included, so the panel never covers the model.
//
// The panel code is the gizmo's own and does not change. What changes is where it is drawn: this host
// has its own GL canvas, sharing the application's one GL context the way the 3D view, the preview and
// the UV editor already do, and its own ImGui context, sharing the main one's font atlas so every font
// and every icon the panel uses is the same object in both. The style is copied from the main context
// on every frame, so a scale or theme change reaches the panel here too. Input arrives on this host's
// canvas and goes into this context only; the 3D view never sees it.
//
// It draws on demand, as the 3D view does: on its own input, at once, and when the owner asks, which
// the owner does whenever the 3D view redraws, so a change made from the 3D view shows up here as well.

#include <chrono>
#include <functional>

#include <wx/panel.h>
#include <wx/string.h>
#include <wx/timer.h>

#include "GUI_Utils.hpp"

class wxGLCanvas;
class wxKeyEvent;
class wxMouseEvent;
class wxWindow;
struct ImGuiContext;

namespace Slic3r { namespace GUI {

class ImGuiPanelHost : public wxPanel
{
public:
    // `draw` lays out the panel in the current ImGui frame, filling a viewport `width` by `height`
    // (framebuffer pixels, the units ImGui works in here).
    using Draw = std::function<void(float width, float height)>;
    ImGuiPanelHost(wxWindow *parent, Draw draw);
    ~ImGuiPanelHost() override;

    // Asks for a redraw. Coalesced and held to a modest rate, since the owner asks on every redraw of
    // the 3D view, which can run continuously.
    void request_render();
    // The width the panel laid itself out at, in framebuffer pixels: the window follows it, so the panel
    // is never cut off.
    void fit_width(float panel_px);

private:
    wxGLCanvas  *m_canvas = nullptr;
    ImGuiContext *m_ctx   = nullptr;
    Draw         m_draw;
    wxTimer      m_timer;
    bool         m_pending      = false;
    int          m_extra_frames = 0;
    bool         m_rendering    = false;
    int          m_fitted_width = 0;
    unsigned int m_signature    = 0; // the last frame's draw data, to tell a frame that changed anything
    std::chrono::steady_clock::time_point m_last_frame;
    std::chrono::steady_clock::time_point m_last_render;

    float scale() const;
    void  render();
    void  on_mouse(wxMouseEvent &evt);
    void  on_key(wxKeyEvent &evt);
};

// The same panel popped out of the main window: an ordinary top-level window, with a taskbar entry,
// that can be put anywhere, a second screen included. It holds an ImGuiPanelHost of its own, follows
// the panel's width, and only hides when closed, so it comes back where it was left; `on_close` is the
// owner's to decide what the panel does instead, which is to go back to its pane.
class ImGuiPanelFrame : public DPIFrame
{
public:
    ImGuiPanelFrame(wxWindow *parent, const wxString &title, ImGuiPanelHost::Draw draw, std::function<void()> on_close);
    ImGuiPanelHost *host() const { return m_host; }

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    ImGuiPanelHost       *m_host = nullptr;
    std::function<void()> m_on_close;
};

}} // namespace Slic3r::GUI

#endif // slic3r_ImGuiPanelHost_hpp_
