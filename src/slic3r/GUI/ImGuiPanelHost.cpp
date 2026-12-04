#include "ImGuiPanelHost.hpp"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>

#include <functional>
#include <glad/gl.h>
#include <imgui/imgui.h>

#include <wx/panel.h>
#include <wx/event.h>
#include <utility>
#include <iterator>
#include <wx/timer.h>
#include <slic3r/GUI/GUI_Utils.hpp>
#include <wx/gdicmn.h>
#include <wx/frame.h>
#include <wx/toplevel.h>
#include <wx/dcclient.h>
#include <wx/glcanvas.h>
#include <wx/sizer.h>
#include <wx/utils.h>
#include <wx/window.h>

#include "3DScene.hpp"
#include "GUI_App.hpp"
#include "ImGuiWrapper.hpp"
#include "OpenGLManager.hpp"

namespace Slic3r { namespace GUI {

namespace {
// The fastest the owner's requests are honoured. The 3D view can redraw continuously, and a panel
// redrawn at every one of those frames would double the work for nothing a reader could see.
constexpr int MIN_FRAME_MS = 33;

// Makes `ctx` current for the lifetime of the object, and puts back whatever was current before.
class ScopedImGuiContext
{
public:
    explicit ScopedImGuiContext(ImGuiContext *ctx) : m_prev(ImGui::GetCurrentContext()) { ImGui::SetCurrentContext(ctx); }
    ~ScopedImGuiContext() { ImGui::SetCurrentContext(m_prev); }
    ScopedImGuiContext(const ScopedImGuiContext &)            = delete;
    ScopedImGuiContext &operator=(const ScopedImGuiContext &) = delete;

private:
    ImGuiContext *m_prev;
};
} // namespace

ImGuiPanelHost::ImGuiPanelHost(wxWindow *parent, Draw draw) : wxPanel(parent, wxID_ANY), m_draw(std::move(draw))
{
    m_canvas    = OpenGLManager::create_wxglcanvas(*this);
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    if (m_canvas != nullptr)
        sizer->Add(m_canvas, 1, wxEXPAND);
    SetSizer(sizer);
    // Never narrower than the panel's rows; fit_width() raises it to what they turn out to need.
    SetMinSize(FromDIP(wxSize(240, 240)));

    // A second ImGui context on the main one's font atlas: the fonts, and the icons drawn from them, are
    // the same objects in both, so the panel code needs no idea which context it is drawing into.
    if (ImGui::GetCurrentContext() != nullptr) {
        ImGuiIO     &main_io = ImGui::GetIO();
        ImFontAtlas *atlas   = main_io.Fonts;
        int          key_map[ImGuiKey_COUNT];
        std::copy(std::begin(main_io.KeyMap), std::end(main_io.KeyMap), std::begin(key_map));
        const auto get_clip  = main_io.GetClipboardTextFn;
        const auto set_clip  = main_io.SetClipboardTextFn;
        void      *clip_data = main_io.ClipboardUserData;
        m_ctx                = ImGui::CreateContext(atlas);
        ScopedImGuiContext scoped(m_ctx);
        ImGuiIO           &io = ImGui::GetIO();
        io.IniFilename        = nullptr;
        std::copy(std::begin(key_map), std::end(key_map), std::begin(io.KeyMap));
        io.GetClipboardTextFn = get_clip;
        io.SetClipboardTextFn = set_clip;
        io.ClipboardUserData  = clip_data;
    }

    if (m_canvas != nullptr) {
        m_canvas->Bind(wxEVT_PAINT, [this](wxPaintEvent &) {
            wxPaintDC dc(m_canvas); // a paint handler has to make one, or MSW asks again for ever
            render();
        });
        m_canvas->Bind(wxEVT_ERASE_BACKGROUND, [](wxEraseEvent &) {});
        m_canvas->Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) {
            request_render();
            evt.Skip();
        });
        m_canvas->Bind(wxEVT_LEFT_DOWN, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_LEFT_UP, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_LEFT_DCLICK, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_RIGHT_DOWN, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_RIGHT_UP, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_MIDDLE_DOWN, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_MIDDLE_UP, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_MOTION, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_MOUSEWHEEL, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_LEAVE_WINDOW, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_ENTER_WINDOW, &ImGuiPanelHost::on_mouse, this);
        m_canvas->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent &) {
            // A drag ends where it was, as if the button had been let go.
            if (m_ctx != nullptr) {
                ScopedImGuiContext scoped(m_ctx);
                std::fill(std::begin(ImGui::GetIO().MouseDown), std::end(ImGui::GetIO().MouseDown), false);
            }
            request_render();
        });
        m_canvas->Bind(wxEVT_KEY_DOWN, &ImGuiPanelHost::on_key, this);
        m_canvas->Bind(wxEVT_KEY_UP, &ImGuiPanelHost::on_key, this);
        m_canvas->Bind(wxEVT_CHAR, &ImGuiPanelHost::on_key, this);
    }

    m_timer.SetOwner(this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent &) {
        if (m_pending && m_canvas != nullptr && m_canvas->IsShownOnScreen())
            m_canvas->Refresh(false);
    });
}

ImGuiPanelHost::~ImGuiPanelHost()
{
    m_timer.Stop();
    if (m_canvas != nullptr && m_canvas->HasCapture())
        m_canvas->ReleaseMouse();
    if (m_ctx != nullptr) {
        ImGuiContext *current = ImGui::GetCurrentContext();
        ImGui::DestroyContext(m_ctx); // leaves the shared font atlas to its owner
        ImGui::SetCurrentContext(current == m_ctx ? nullptr : current);
    }
}

void ImGuiPanelHost::fit_width(float panel_px)
{
    const int want = int(std::ceil(panel_px / scale()));
    if (want < FromDIP(120) || std::abs(want - m_fitted_width) <= 1)
        return;
    m_fitted_width = want;
    // Not from inside the frame being drawn: resizing the window sends size and paint events at once,
    // into a GL context that is in the middle of drawing it.
    CallAfter([this, want]() {
        SetMinSize(wxSize(want, FromDIP(240)));
        if (wxWindow *top = wxGetTopLevelParent(this); top != nullptr && top != this) {
            top->SetMinClientSize(wxSize(want, FromDIP(240)));
            top->SetClientSize(want, top->GetClientSize().y);
        }
    });
}

float ImGuiPanelHost::scale() const
{
    // The units the main canvas gives ImGui: framebuffer pixels where the window system scales the GL
    // surface (macOS, and GTK3 on a HiDPI screen, the same platforms ENABLE_RETINA_GL covers), window
    // pixels everywhere else. Left at 1 on a scaled GTK screen, ImGui lays out a viewport half the
    // framebuffer's size and GL draws it into the bottom-left quarter of the window.
#if defined(__APPLE__) || defined(__WXGTK3__)
    return m_canvas != nullptr ? float(m_canvas->GetContentScaleFactor()) : 1.f;
#else
    return 1.f;
#endif
}

void ImGuiPanelHost::request_render()
{
    m_pending = true;
    if (m_timer.IsRunning())
        return;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_last_render)
                             .count();
    m_timer.StartOnce(int(std::clamp<long long>(MIN_FRAME_MS - elapsed, 1, MIN_FRAME_MS)));
}

void ImGuiPanelHost::render()
{
    m_pending = false;
    if (m_rendering || m_ctx == nullptr || m_canvas == nullptr || !m_canvas->IsShownOnScreen())
        return;
    wxGLContext *gl = wxGetApp().init_glcontext(*m_canvas);
    if (gl == nullptr || !m_canvas->SetCurrent(*gl))
        return;

    ImGuiContext *main_ctx = ImGui::GetCurrentContext();
    if (main_ctx == nullptr || main_ctx == m_ctx)
        return;
    // Until the main context has built the fonts it shares - and again for a moment after a scale or
    // language change has thrown them away - there is nothing to draw text with.
    if (!ImGui::GetIO().Fonts->IsBuilt() || ImGui::GetIO().Fonts->TexID == nullptr) {
        request_render();
        return;
    }
    const ImGuiStyle style = ImGui::GetStyle();

    const wxSize client = m_canvas->GetClientSize();
    const float  w      = float(client.x) * scale();
    const float  h      = float(client.y) * scale();
    if (w < 1.f || h < 1.f)
        return;

    m_rendering = true;
    {
        ScopedImGuiContext scoped(m_ctx);
        ImGui::GetStyle()          = style;
        ImGuiIO &io                = ImGui::GetIO();
        io.DisplaySize             = ImVec2(w, h);
        io.DisplayFramebufferScale = ImVec2(1.f, 1.f);
        const auto now             = std::chrono::steady_clock::now();
        if (m_last_frame != std::chrono::steady_clock::time_point{})
            io.DeltaTime = std::clamp(std::chrono::duration<float>(now - m_last_frame).count(), 1e-4f, 1.f / 30.f);
        m_last_frame = now;

        ImGui::NewFrame();
        if (m_draw)
            m_draw(w, h);
        ImGui::Render();

        const ImVec4 bg = style.Colors[ImGuiCol_WindowBg];
        glsafe(::glViewport(0, 0, GLsizei(w), GLsizei(h)));
        glsafe(::glClearColor(bg.x, bg.y, bg.z, 1.f));
        glsafe(::glClear(GL_COLOR_BUFFER_BIT));
        wxGetApp().imgui()->render(ImGui::GetDrawData());
        m_canvas->SwapBuffers();
        // The panel lays itself out from what the previous frame measured, so a change takes a few frames
        // to settle. Another frame for as long as this one differs from the last, which needs nobody to ask.
        const ImGuiID signature = ImGuiWrapper::draw_data_signature(ImGui::GetDrawData());
        if (signature != m_signature)
            m_extra_frames = std::max(m_extra_frames, 1);
        m_signature = signature;
    }
    m_rendering  = false;
    m_last_render = std::chrono::steady_clock::now();

    // A click or a hover settles over a couple of frames in ImGui - a popup opens on the frame after the
    // click that asked for it - so input buys two more.
    if (m_extra_frames > 0) {
        --m_extra_frames;
        request_render();
    }
}

void ImGuiPanelHost::on_mouse(wxMouseEvent &evt)
{
    if (m_ctx == nullptr)
        return;
    {
        ScopedImGuiContext scoped(m_ctx);
        ImGuiIO           &io = ImGui::GetIO();
        if (evt.Leaving() && !evt.LeftIsDown())
            io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX); // nothing stays hovered once the mouse has gone
        else
            io.MousePos = ImVec2(float(evt.GetX()) * scale(), float(evt.GetY()) * scale());
        io.MouseDown[0] = evt.LeftIsDown();
        io.MouseDown[1] = evt.RightIsDown();
        io.MouseDown[2] = evt.MiddleIsDown();
        io.KeyCtrl      = evt.ControlDown();
        io.KeyShift     = evt.ShiftDown();
        io.KeyAlt       = evt.AltDown();
        io.KeySuper     = evt.MetaDown();
        if (evt.GetEventType() == wxEVT_MOUSEWHEEL && evt.GetWheelAxis() == wxMOUSE_WHEEL_VERTICAL && evt.GetWheelRotation() != 0)
            io.MouseWheel += evt.GetWheelRotation() > 0 ? 1.f : -1.f;
    }
    // A drag that leaves the window keeps going, as one over the 3D view does.
    if (evt.ButtonDown()) {
        m_canvas->SetFocus();
        if (!m_canvas->HasCapture())
            m_canvas->CaptureMouse();
    } else if (evt.ButtonUp() && !evt.LeftIsDown() && !evt.RightIsDown() && !evt.MiddleIsDown()) {
        if (m_canvas->HasCapture())
            m_canvas->ReleaseMouse();
    }
    // Drawn now rather than on the next paint: a press and its release can both arrive before a paint,
    // and ImGui only sees a click if it has drawn a frame with the button held.
    m_extra_frames = 2;
    render();
    evt.Skip();
}

void ImGuiPanelHost::on_key(wxKeyEvent &evt)
{
    if (m_ctx == nullptr)
        return;
    {
        ScopedImGuiContext scoped(m_ctx);
        ImGuiIO           &io = ImGui::GetIO();
        if (evt.GetEventType() == wxEVT_CHAR) {
            if (const auto key = evt.GetUnicodeKey(); key != 0 && key != WXK_NONE)
                io.AddInputCharacter(key);
        } else {
            const int key = evt.GetKeyCode();
            if (key >= 0 && key < IM_ARRAYSIZE(io.KeysDown))
                io.KeysDown[key] = evt.GetEventType() == wxEVT_KEY_DOWN;
            io.KeyShift = evt.ShiftDown();
            io.KeyCtrl  = evt.ControlDown();
            io.KeyAlt   = evt.AltDown();
            io.KeySuper = evt.MetaDown();
        }
    }
    m_extra_frames = 2;
    render();
    // Down events go on, so wx turns them into the character events typed text arrives as.
    evt.Skip(evt.GetEventType() == wxEVT_KEY_DOWN);
}

ImGuiPanelFrame::ImGuiPanelFrame(wxWindow *parent, const wxString &title, ImGuiPanelHost::Draw draw,
                                 std::function<void()> on_close)
    // Floating on the main window: a tool window that drops behind it - as it did after any modal dialog
    // the panel opened, the picture gallery among them - looks to the user like the tool closed.
    : DPIFrame(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxDEFAULT_FRAME_STYLE | wxFRAME_FLOAT_ON_PARENT)
    , m_on_close(std::move(on_close))
{
    m_host      = new ImGuiPanelHost(this, std::move(draw));
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(m_host, 1, wxEXPAND);
    SetSizer(sizer);
    // The size is set below rather than fitted to the host, which has no natural size of its own; the
    // hints still have to come from the sizer, as AGENTS.md asks of a top-level window built this way.
    sizer->SetSizeHints(this);
    // The panel's width comes from the host once it has drawn (ImGuiPanelHost::fit_width()); most of a
    // screen tall, since the panel scrolls its own body.
    SetClientSize(FromDIP(wxSize(400, 800)));
    SetMinClientSize(FromDIP(wxSize(240, 240)));
    if (parent != nullptr) {
        const wxRect p = parent->GetScreenRect();
        SetPosition(wxPoint(p.GetRight() - GetSize().x - FromDIP(24), p.y + FromDIP(80)));
    }
    // Hidden rather than destroyed: it is kept, and comes back where it was left.
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &evt) {
        if (evt.CanVeto()) {
            evt.Veto();
            Hide();
            if (m_on_close)
                m_on_close();
        } else
            evt.Skip();
    });
}

void ImGuiPanelFrame::on_dpi_changed(const wxRect &)
{
    SetMinClientSize(FromDIP(wxSize(240, 240)));
    if (m_host != nullptr)
        m_host->request_render();
}

}} // namespace Slic3r::GUI
