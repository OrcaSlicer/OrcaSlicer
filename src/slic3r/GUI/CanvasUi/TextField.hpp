#pragma once

#include <string>

#include "Availability.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

struct TextFieldOptions
{
    float        width{0.f};
    // Takes the keyboard in the frame it is first drawn.
    bool         focus{false};
    Availability availability;
};

// One line of text, edited in place; the text follows every key and is selected whole when the field takes the keyboard.
// Returns whether Enter, of the main keys or the keypad, confirmed it in this frame.
bool text_field(const char* id, std::string& text, const TextFieldOptions& options);

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
