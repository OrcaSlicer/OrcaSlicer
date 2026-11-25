#pragma once

#include <string>

#include "Availability.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

struct TextFieldOptions
{
    float        width{0.f};
    // Shown in the empty field.
    std::string  hint;
    // Takes the keyboard in the frame it is first drawn.
    bool         focus{false};
    Availability availability;
};

// One line of text, edited in place; the text follows every key. Returns whether Enter confirmed it in this frame.
bool text_field(const char* id, std::string& text, const TextFieldOptions& options);

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
