#pragma once

#include <optional>
#include <string>

#include "Types.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

struct Pointer
{
    Point pos;
    Point delta;
    // The left button went down in this frame, and is down.
    bool   pressed{false};
    bool   held{false};
    // The right button went down in this frame.
    bool   context_pressed{false};
    // Over a panel or any other overlay, not over the bare scene.
    bool   over_panel{false};
    bool   alt{false};
    bool   shift{false};
    bool   double_clicked{false};
    bool   released{false};
};

Pointer pointer();

// The steps of the wheel the canvas gathered since the last frame, faster with Shift, zooming with Ctrl.
struct WheelSteps
{
    int  steps{0};
    bool faster{false};
    bool zoom{false};
};
// The steps of the wheel for an area of the window being drawn, when the pointer is over it and no other window, a menu or
// a popover, is over that; the first area to take them gets them all.
std::optional<WheelSteps> take_wheel(const Rect& rect);
// Keeps the mouse with the panels in this frame, so that the scene under them does not act on it.
void capture_mouse();
bool escape_pressed();
// Whether a field or another item of any panel holds the keyboard, in this frame or the last, so that a key
// it took is not taken again.
bool input_active();
void copy_to_clipboard(const std::string& text);

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
