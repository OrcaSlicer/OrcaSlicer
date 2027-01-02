#pragma once

#include <memory>
#include <optional>
#include <wx/event.h>
#include <wx/kbdstate.h>
#include <wx/window.h>

namespace Slic3r::GUI {

// What a wheel event reports of a two-finger slide on a touchpad, along the event's axis.
struct TouchpadScroll
{
    // In wx pixels: positive moves the content right and down.
    double delta_x{0.0};
    double delta_y{0.0};
    bool   began{false};
    // The fingers may have left the touchpad, with the view still gliding: the slide goes on with what it was doing.
    bool   keeps_action{false};
};

// What a two-finger slide on a touchpad does to the view.
enum class ETouchpadSlide : unsigned char { None, Zoom, Pan, Rotate };

// What the slide does at this event: `action`, or `shift_action` with Shift. Ctrl (Cmd on macOS) always zooms.
// `current` is what it did so far.
ETouchpadSlide touchpad_slide(const TouchpadScroll& scroll, const wxKeyboardState& keys,
                              ETouchpadSlide action, ETouchpadSlide shift_action, ETouchpadSlide current);

// Whether this build can tell a touchpad from a mouse.
bool can_detect_touchpad();

// Windows names the device of an input event only to a thread registered for it. Each successful acquire needs a
// release, both on the GUI thread. False where there is nothing to register or no Precision Touchpad.
bool acquire_touchpad_input();
void release_touchpad_input();

// Nothing if the wheel event being handled comes from a mouse, or from a device that cannot be told.
std::optional<TouchpadScroll> touchpad_scroll(const wxWindow& window, const wxMouseEvent& event);

#ifdef __WXMSW__
// Whether Windows says that the input message being handled comes from a touchpad.
bool is_touchpad_message();

// The distance in pixels that a step of the wheel stands for when it comes from a touchpad.
int touchpad_pixels_per_wheel_step(const wxWindow& window);

// The wheel messages that Windows makes of a two-finger slide hold it to one axis at first. This follows the gestures
// over a window by Direct Manipulation instead, and sends them to it as wheel events, a pinch with Ctrl.
// Where that is not available the window keeps getting the wheel messages.
class TouchpadGestures
{
public:
    // What the wheel event being sent does not say.
    struct Sending
    {
        // Of a slide, with the sign of the wheel's rotation. Nothing for a pinch.
        std::optional<double> pixels;
        bool                  began;
        bool                  gliding;
    };

    explicit TouchpadGestures(wxWindow& window);
    ~TouchpadGestures();
    TouchpadGestures(const TouchpadGestures&) = delete;
    TouchpadGestures& operator=(const TouchpadGestures&) = delete;

    // Null if the wheel event being handled is not sent from here.
    static const Sending* sending();

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
#endif

// Whether the mouse drag being handled is made on a touchpad.
bool is_touchpad_drag(const wxWindow& window);

} // namespace Slic3r::GUI
