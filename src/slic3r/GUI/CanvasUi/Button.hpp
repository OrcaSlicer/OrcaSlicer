#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "Availability.hpp"
#include "Icons.hpp"
#include "Measure.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

// Every component takes its id, its value when it has one, and its options, and returns whether the user
// changed or pressed it in this frame. Measure.hpp gives the sizes of all of them.

// An icon button of the default variant is a filled circle, the one main action of a bar; the other variants of an icon
// button look alike.
enum class ButtonVariant : unsigned char { Default, Secondary, Ghost };

struct ButtonOptions
{
    ButtonVariant variant{ButtonVariant::Secondary};
    ButtonSize    size{ButtonSize::Default};
    // A labelled button's width, zero to fit the label; an icon button's side, zero for the default.
    float         width{0.f};
    Availability  availability;
    // Left of the label in the label's colour, or alone on an icon button.
    std::optional<Icon> icon;
    // Its popup is open: pressed in, with its tooltip kept back.
    bool          open{false};
    // A toggle that is on: pressed in as well.
    bool          on{false};
    // It opens a popup: a chevron after the label, or a small triangle in the corner of an icon button.
    bool          opens_popup{false};
    std::string   tooltip;
    std::string   key;
};

bool button(const char* id, const std::string& label, const ButtonOptions& options = {});
// The width button() gives the label with these options.
float button_width(const Metrics& metrics, const TextMeasure& measure, std::string_view label, const ButtonOptions& options);

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
