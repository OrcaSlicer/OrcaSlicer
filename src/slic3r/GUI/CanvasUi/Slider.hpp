#pragma once

#include <string>

#include "Availability.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

struct Metrics;

struct SliderOptions
{
    // Zero for the default width.
    float        width{0.f};
    Availability availability;
    std::string  tooltip;
};

// A value between min and max picked on a track: dragging the thumb or pressing anywhere on the track moves it.
// Returns whether the value changed in this frame.
bool slider(const char* id, float& value, float min, float max, const SliderOptions& options = {});

float slider_height(const Metrics& metrics);

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
