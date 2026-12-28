// Two-finger gestures of a Precision Touchpad on Windows (see TouchpadInput.hpp).

#include "TouchpadInput.hpp"

#include <cmath>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>

#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/timer.h>
#include <wx/utils.h>
#include <wx/window.h>
#include <wx/msw/wrapwin.h>

#include <commctrl.h>
#include <directmanipulation.h>
#include <wrl/client.h>
#include <wrl/implements.h>

namespace Slic3r::GUI {
namespace {

using Microsoft::WRL::ComPtr;

// Direct Manipulation moves and scales a content of its own, which is never drawn: only its transform is read.
constexpr int VIEWPORT_SIZE = 1000;
// A step of the wheel zooms the 3D view by about a tenth.
constexpr double WHEEL_STEPS_PER_ZOOM = 10.0;
constexpr int UPDATE_INTERVAL_MS = 10;
// The updates that carry out the reset of the content after a gesture.
constexpr int SETTLING_UPDATES = 10;

const TouchpadGestures::Sending* current_sending = nullptr;

} // namespace

class TouchpadGestures::Impl : public wxTimer
{
public:
    explicit Impl(wxWindow& window) : m_window(&window), m_hwnd(static_cast<HWND>(window.GetHWND()))
    {
        if (!start()) stop();
    }
    ~Impl() override
    {
        *m_alive = false;
        stop();
    }

    bool available() const { return m_viewport != nullptr; }

    void Notify() override
    {
        if (!available()) return;
        // Calls on_status() and on_transform().
        m_updates->Update(nullptr);
        m_settling = is_moving() ? 0 : m_settling + 1;
        if (m_settling > SETTLING_UPDATES) Stop();
        // Last, because a handler may delete this object.
        send_pending();
    }

private:
    using HandlerBase = Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                                     Microsoft::WRL::FtmBase, IDirectManipulationViewportEventHandler>;
    class Handler : public HandlerBase
    {
    public:
        explicit Handler(Impl* owner) : m_owner(owner) {}
        void detach() { m_owner = nullptr; }

        HRESULT STDMETHODCALLTYPE OnViewportStatusChanged(IDirectManipulationViewport*, DIRECTMANIPULATION_STATUS current,
                                                          DIRECTMANIPULATION_STATUS previous) override
        {
            if (m_owner != nullptr && current != previous) m_owner->on_status(current, previous);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE OnViewportUpdated(IDirectManipulationViewport*) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnContentUpdated(IDirectManipulationViewport*, IDirectManipulationContent* content) override
        {
            float transform[6]{};
            if (m_owner != nullptr && SUCCEEDED(content->GetContentTransform(transform, DWORD(std::size(transform)))))
                m_owner->on_transform({transform[4], transform[5], transform[0]});
            return S_OK;
        }

    private:
        Impl* m_owner;
    };

    struct Transform { double x{0.0}, y{0.0}, scale{1.0}; };

    bool start()
    {
        if (FAILED(::CoCreateInstance(__uuidof(DirectManipulationManager), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_manager))) ||
            FAILED(m_manager->GetUpdateManager(IID_PPV_ARGS(&m_updates))) ||
            FAILED(m_manager->CreateViewport(nullptr, m_hwnd, IID_PPV_ARGS(&m_viewport))))
            return false;
        // Without the rails, which hold a slide to the axis it starts along.
        const auto configuration = static_cast<DIRECTMANIPULATION_CONFIGURATION>(
            DIRECTMANIPULATION_CONFIGURATION_INTERACTION | DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_X |
            DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_Y | DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_INERTIA |
            DIRECTMANIPULATION_CONFIGURATION_SCALING);
        const RECT rect{0, 0, VIEWPORT_SIZE, VIEWPORT_SIZE};
        m_handler = Microsoft::WRL::Make<Handler>(this);
        if (m_handler == nullptr || FAILED(m_viewport->ActivateConfiguration(configuration)) ||
            FAILED(m_viewport->SetViewportOptions(DIRECTMANIPULATION_VIEWPORT_OPTIONS_MANUALUPDATE)) ||
            FAILED(m_viewport->SetViewportRect(&rect)) ||
            FAILED(m_viewport->AddEventHandler(m_hwnd, m_handler.Get(), &m_handler_cookie)) ||
            FAILED(m_manager->Activate(m_hwnd)) || FAILED(m_viewport->Enable()))
            return false;
        return ::SetWindowSubclass(m_hwnd, &Impl::window_proc, reinterpret_cast<UINT_PTR>(this), reinterpret_cast<DWORD_PTR>(this));
    }

    void stop()
    {
        Stop();
        ::RemoveWindowSubclass(m_hwnd, &Impl::window_proc, reinterpret_cast<UINT_PTR>(this));
        if (m_handler != nullptr) m_handler->detach();
        if (m_viewport != nullptr) {
            m_viewport->Stop();
            if (m_handler_cookie != 0) m_viewport->RemoveEventHandler(m_handler_cookie);
            m_viewport->Abandon();
        }
        if (m_manager != nullptr) m_manager->Deactivate(m_hwnd);
        m_handler_cookie = 0;
        m_handler.Reset();
        m_viewport.Reset();
        m_updates.Reset();
        m_manager.Reset();
        m_status = DIRECTMANIPULATION_BUILDING;
    }

    static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data)
    {
        auto* self = reinterpret_cast<Impl*>(data);
        switch (message) {
        case DM_POINTERHITTEST: {
            // The only message that comes before a touchpad's gesture is turned into wheel messages.
            const UINT32       pointer = GET_POINTERID_WPARAM(wparam);
            POINTER_INPUT_TYPE type    = PT_POINTER;
            // PT_TOUCHPAD is gated by the SDK target version.
            if (self->available() && ::GetPointerType(pointer, &type) && type == static_cast<POINTER_INPUT_TYPE>(5))
                self->m_viewport->SetContact(pointer);
            break;
        }
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            // The gesture is being followed already.
            if (self->is_moving() && is_touchpad_message()) return 0;
            break;
        case WM_NCDESTROY:
            self->stop();
            break;
        default: break;
        }
        return ::DefSubclassProc(hwnd, message, wparam, lparam);
    }

    bool is_moving() const { return m_status == DIRECTMANIPULATION_RUNNING || m_status == DIRECTMANIPULATION_INERTIA; }

    void on_status(DIRECTMANIPULATION_STATUS current, DIRECTMANIPULATION_STATUS previous)
    {
        const bool was_moving = is_moving();
        m_status              = current;
        if (current == DIRECTMANIPULATION_RUNNING) {
            // Also when the fingers come down on a view that still glides.
            m_began    = true;
            m_gliding  = false;
            m_pinching = false;
            m_pending  = {};
            m_settling = 0;
            if (!IsRunning()) Start(UPDATE_INTERVAL_MS);
        } else if (current == DIRECTMANIPULATION_INERTIA)
            m_gliding = true;
        else if (was_moving || previous == DIRECTMANIPULATION_ENABLED) {
            // The next gesture starts from an unmoved content.
            const Transform last = std::exchange(m_last, {});
            if (last.x != 0.0 || last.y != 0.0 || last.scale != 1.0)
                m_viewport->ZoomToRect(0.0f, 0.0f, float(VIEWPORT_SIZE), float(VIEWPORT_SIZE), FALSE);
        }
    }

    void on_transform(const Transform& transform)
    {
        if (!is_moving() || transform.scale <= 0.0) return;
        const Transform last = std::exchange(m_last, transform);
        // A pinch may start as a slide. The position means nothing during a pinch.
        m_pinching |= std::abs(transform.scale - last.scale) > 1e-5;
        if (m_pinching)
            m_pending.zoom += std::log(transform.scale / last.scale);
        else {
            m_pending.x += transform.x - last.x;
            m_pending.y += transform.y - last.y;
        }
    }

    // Sends what has added up to at least one unit of the wheel's rotation, and keeps the rest.
    void send_pending()
    {
        const std::shared_ptr<bool> alive = m_alive;
        // The distance that touchpad_scroll() takes a step of the wheel for.
        const double units_per_pixel = WHEEL_DELTA / double(touchpad_pixels_per_wheel_step(*m_window));
        const auto   take = [](double& pending, double units) {
            const int rotation = int(pending * units);
            pending -= rotation / units;
            return rotation;
        };
        if (const int rotation = take(m_pending.zoom, WHEEL_STEPS_PER_ZOOM * WHEEL_DELTA); rotation != 0) {
            send(wxMOUSE_WHEEL_VERTICAL, rotation, true);
            if (!*alive) return;
        }
        if (const int rotation = take(m_pending.y, units_per_pixel); rotation != 0) {
            send(wxMOUSE_WHEEL_VERTICAL, rotation, false);
            if (!*alive) return;
        }
        // A horizontal wheel is positive to the right, which moves the content left.
        if (const int rotation = -take(m_pending.x, units_per_pixel); rotation != 0)
            send(wxMOUSE_WHEEL_HORIZONTAL, rotation, false);
    }

    void send(wxMouseWheelAxis axis, int rotation, bool pinch)
    {
        const wxMouseState mouse = wxGetMouseState();
        const wxPoint      position = m_window->ScreenToClient(mouse.GetPosition());
        wxMouseEvent       event(wxEVT_MOUSEWHEEL);
        event.SetState(mouse);
        event.SetX(position.x);
        event.SetY(position.y);
        // As Windows sends a pinch.
        if (pinch) event.SetControlDown(true);
        event.m_wheelAxis        = axis;
        event.m_wheelRotation    = rotation;
        event.m_wheelDelta       = WHEEL_DELTA;
        event.m_linesPerAction   = 3;
        event.m_columnsPerAction = 3;
        event.SetId(m_window->GetId());
        event.SetEventObject(m_window);
        event.SetTimestamp(::GetMessageTime());

        const bool    began = std::exchange(m_began, false);
        Sending       sending{std::nullopt, began, m_gliding && !began};
        if (!pinch) sending.pixels = double(rotation) / WHEEL_DELTA * touchpad_pixels_per_wheel_step(*m_window);
        // Restored without this object, which the handler may delete.
        const Sending* previous = std::exchange(current_sending, &sending);
        m_window->HandleWindowEvent(event);
        current_sending = previous;
    }

    wxWindow*                                m_window;
    HWND                                     m_hwnd;
    ComPtr<IDirectManipulationManager>       m_manager;
    ComPtr<IDirectManipulationUpdateManager> m_updates;
    ComPtr<IDirectManipulationViewport>      m_viewport;
    ComPtr<Handler>                          m_handler;
    DWORD                                    m_handler_cookie{0};
    DIRECTMANIPULATION_STATUS                m_status{DIRECTMANIPULATION_BUILDING};
    Transform                                m_last;
    struct { double x{0.0}, y{0.0}, zoom{0.0}; } m_pending;
    bool                                     m_began{false};
    bool                                     m_gliding{false};
    bool                                     m_pinching{false};
    int                                      m_settling{0};
    std::shared_ptr<bool>                    m_alive{std::make_shared<bool>(true)};
};

TouchpadGestures::TouchpadGestures(wxWindow& window) : m_impl(std::make_unique<Impl>(window)) {}
TouchpadGestures::~TouchpadGestures() = default;
const TouchpadGestures::Sending* TouchpadGestures::sending() { return current_sending; }

} // namespace Slic3r::GUI
