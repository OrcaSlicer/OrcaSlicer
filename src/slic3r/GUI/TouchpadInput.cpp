#include "TouchpadInput.hpp"

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <vector>
#include <wx/event.h>
#include <wx/kbdstate.h>
#include <wx/window.h>
#ifdef __WXMSW__
#include <wx/msw/wrapwin.h>
#endif
#ifdef __WXGTK__
#include <gdk/gdk.h>
#include <gtk/gtk.h>
#endif
#ifdef __APPLE__
#include "slic3r/Utils/MacDarkMode.hpp"
#endif

// GTK names the device of an input event from 3.20 on.
#ifdef __WXGTK__
#if GTK_CHECK_VERSION(3, 20, 0)
#define SLIC3R_GTK_TOUCHPAD
#endif
#endif

namespace Slic3r::GUI {
namespace {

#ifdef __WXMSW__
bool register_touchpad_input(bool enabled)
{
    // Thread registration is required for GetCurrentInputMessageSource to
    // distinguish a Precision Touchpad from a mouse. It is one switch for the
    // whole GUI thread, not per window. Older Windows versions lack the API.
    using RegisterTouchpad = BOOL (WINAPI*)(BOOL);
    static const auto register_thread = reinterpret_cast<RegisterTouchpad>(
        ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "RegisterTouchpadCapableThread"));
    return register_thread && register_thread(enabled ? TRUE : FALSE);
}

bool has_precision_touchpad()
{
    UINT32 count = 0;
    if (!::GetPointerDevices(&count, nullptr) || count == 0) return false;
    std::vector<POINTER_DEVICE_INFO> devices(count);
    if (!::GetPointerDevices(&count, devices.data())) return false;
    devices.resize(count);
    return std::any_of(devices.begin(), devices.end(), [](const auto& device) {
        // POINTER_DEVICE_TYPE_TOUCH_PAD is gated by the SDK target version.
        return device.pointerDeviceType == static_cast<POINTER_DEVICE_TYPE>(4);
    });
}

// Users of the thread's registration. All of them live on the GUI thread.
int touchpad_input_users = 0;
#endif

#ifdef SLIC3R_GTK_TOUCHPAD
using GdkEventPtr = std::unique_ptr<GdkEvent, decltype(&gdk_event_free)>;

// The event GTK is dispatching, if it has this type and comes from a touchpad.
GdkEventPtr current_touchpad_event(GdkEventType type)
{
    GdkEventPtr event(gtk_get_current_event(), gdk_event_free);
    GdkDevice*  device = event && event->type == type ? gdk_event_get_source_device(event.get()) : nullptr;
    if (device == nullptr || gdk_device_get_source(device) != GDK_SOURCE_TOUCHPAD)
        event.reset();
    return event;
}
#endif

#if defined(__WXMSW__) || defined(SLIC3R_GTK_TOUCHPAD)
// For a platform that does not report the phases of a slide: a pause starts a new one.
bool starts_new_slide()
{
    using clock = std::chrono::steady_clock;
    static clock::time_point last_event;
    const clock::time_point  now   = clock::now();
    const bool               began = now - last_event > std::chrono::milliseconds(50);
    last_event                     = now;
    return began;
}
#endif

} // namespace

ETouchpadSlide touchpad_slide(const TouchpadScroll& scroll, const wxKeyboardState& keys,
                              ETouchpadSlide action, ETouchpadSlide shift_action, ETouchpadSlide current)
{
    if (scroll.keeps_action) return current;
    if (keys.ControlDown()) return ETouchpadSlide::Zoom;
    return keys.ShiftDown() ? shift_action : action;
}

#ifdef __WXMSW__
bool is_touchpad_message()
{
    // IMDT_TOUCHPAD is absent from headers targeting Windows 7.
    INPUT_MESSAGE_SOURCE source{};
    return ::GetCurrentInputMessageSource(&source) && source.deviceType == static_cast<INPUT_MESSAGE_DEVICE_TYPE>(0x10);
}

int touchpad_pixels_per_wheel_step(const wxWindow& window)
{
    // As browsers scroll by.
    return window.FromDIP(100);
}
#endif

bool can_detect_touchpad()
{
#if defined(__APPLE__) || defined(__WXMSW__) || defined(SLIC3R_GTK_TOUCHPAD)
    return true;
#else
    return false;
#endif
}

bool acquire_touchpad_input()
{
#ifdef __WXMSW__
    if (touchpad_input_users == 0) {
        if (!register_touchpad_input(true)) return false;
        // A legacy driver can still report a touchpad as a mouse. Leave the
        // thread alone unless Windows exposes an actual Precision Touchpad.
        if (!has_precision_touchpad()) {
            register_touchpad_input(false);
            return false;
        }
    }
    ++touchpad_input_users;
    return true;
#else
    return false;
#endif
}

void release_touchpad_input()
{
#ifdef __WXMSW__
    // Only the last user switches the thread back: the others still read the input source.
    if (--touchpad_input_users == 0) register_touchpad_input(false);
#endif
}

std::optional<TouchpadScroll> touchpad_scroll([[maybe_unused]] const wxWindow& window, [[maybe_unused]] const wxMouseEvent& event)
{
    [[maybe_unused]] const bool horizontal = event.GetWheelAxis() == wxMOUSE_WHEEL_HORIZONTAL;
#if defined(__APPLE__)
    const std::optional<MacTrackpadScroll> scroll = mac_trackpad_scroll(window.GetHandle());
    if (!scroll.has_value()) return std::nullopt;
    // wx sends a diagonal scroll as one event per axis, and both come from the same native event.
    return TouchpadScroll{horizontal ? scroll->delta_x : 0.0, horizontal ? 0.0 : scroll->delta_y, scroll->began, scroll->momentum};
#elif defined(__WXMSW__)
    const TouchpadGestures::Sending* gesture = TouchpadGestures::sending();
    if (event.GetWheelDelta() <= 0 || (gesture == nullptr && !is_touchpad_message())) return std::nullopt;
    const double distance = double(event.GetWheelRotation()) / event.GetWheelDelta() * touchpad_pixels_per_wheel_step(window);
    // A horizontal wheel is positive to the right, which moves the content left.
    TouchpadScroll scroll{horizontal ? -distance : 0.0, horizontal ? 0.0 : distance};
    if (gesture != nullptr) {
        scroll.began        = gesture->began;
        scroll.keeps_action = gesture->gliding;
    } else {
        // In the messages of Windows the glide after a slide looks like the slide itself, so letting go of a key
        // takes effect with the next slide.
        scroll.began        = starts_new_slide();
        scroll.keeps_action = !scroll.began && !event.ShiftDown() && !event.ControlDown();
    }
    return scroll;
#elif defined(SLIC3R_GTK_TOUCHPAD)
    const GdkEventPtr scroll = current_touchpad_event(GDK_SCROLL);
    double            dx = 0.0, dy = 0.0;
    // A scroll by whole steps has no distance to follow.
    if (!scroll || !gdk_event_get_scroll_deltas(scroll.get(), &dx, &dy)) return std::nullopt;
    // wx sends a diagonal scroll as one event per axis. GTK's deltas follow the scroll bars, opposite to the content.
    const double distance = window.FromDIP(30);
    return TouchpadScroll{horizontal ? -dx * distance : 0.0, horizontal ? 0.0 : -dy * distance, starts_new_slide(), false};
#else
    return std::nullopt;
#endif
}

bool is_touchpad_drag([[maybe_unused]] const wxWindow& window)
{
#if defined(__APPLE__)
    return mac_is_trackpad_drag(window.GetHandle());
#elif defined(__WXMSW__)
    return is_touchpad_message();
#elif defined(SLIC3R_GTK_TOUCHPAD)
    // Wayland reports one pointer for all devices, so there a drag counts as a mouse's.
    return current_touchpad_event(GDK_MOTION_NOTIFY) != nullptr;
#else
    return false;
#endif
}

} // namespace Slic3r::GUI
