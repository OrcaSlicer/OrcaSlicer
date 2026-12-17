#pragma once

#include <string>

#include "Availability.hpp"
#include "Types.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

struct TextAreaOptions
{
    Size         size;
    // Code, as G-code, in the monospaced face.
    bool         code{false};
    // Takes the keyboard in the frame it is first drawn.
    bool         focus{false};
    Availability availability;
};

// Several lines of text, edited in place. Returns whether the text changed in this frame.
bool text_area(const char* id, std::string& text, const TextAreaOptions& options);

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
