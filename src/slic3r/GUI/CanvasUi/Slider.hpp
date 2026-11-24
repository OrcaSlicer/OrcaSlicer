#pragma once

#include <string>

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

struct Metrics;

struct SliderOptions
{
    std::string tooltip;
};

// A value between min and max picked on a track: dragging the thumb or pressing anywhere on the track moves it.
// Returns whether the value changed in this frame.
bool slider(const char* id, float& value, float min, float max, const SliderOptions& options = {});

float slider_height(const Metrics& metrics);

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
