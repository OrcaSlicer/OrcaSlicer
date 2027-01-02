#include "slic3r/GUI/TouchpadInput.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <wx/kbdstate.h>

using namespace Slic3r::GUI;

namespace {

const wxKeyboardState KEYS_NONE;
const wxKeyboardState KEYS_SHIFT(false, true);
// Cmd on macOS.
const wxKeyboardState KEYS_CTRL(true, false);
const wxKeyboardState KEYS_CTRL_SHIFT(true, true);

// Fingers on the touchpad, and the glide after they left it.
constexpr TouchpadScroll FINGERS{0.0, 1.0, false, false};
constexpr TouchpadScroll GLIDE{0.0, 1.0, false, true};

} // namespace

TEST_CASE("A two-finger slide does what is set for it, with and without Shift", "[TouchpadInput]")
{
    const auto action       = GENERATE(ETouchpadSlide::None, ETouchpadSlide::Zoom, ETouchpadSlide::Pan, ETouchpadSlide::Rotate);
    const auto shift_action = GENERATE(ETouchpadSlide::None, ETouchpadSlide::Zoom, ETouchpadSlide::Pan, ETouchpadSlide::Rotate);

    CHECK(touchpad_slide(FINGERS, KEYS_NONE, action, shift_action, ETouchpadSlide::Zoom) == action);
    CHECK(touchpad_slide(FINGERS, KEYS_SHIFT, action, shift_action, ETouchpadSlide::Zoom) == shift_action);
}

TEST_CASE("A two-finger slide with Ctrl zooms whatever is set for it", "[TouchpadInput]")
{
    const auto keys = GENERATE(KEYS_CTRL, KEYS_CTRL_SHIFT);

    CHECK(touchpad_slide(FINGERS, keys, ETouchpadSlide::Pan, ETouchpadSlide::Rotate, ETouchpadSlide::Pan) == ETouchpadSlide::Zoom);
    CHECK(touchpad_slide(FINGERS, keys, ETouchpadSlide::None, ETouchpadSlide::None, ETouchpadSlide::None) == ETouchpadSlide::Zoom);
}

TEST_CASE("The glide after a two-finger slide goes on with what the slide did", "[TouchpadInput]")
{
    const auto current = GENERATE(ETouchpadSlide::None, ETouchpadSlide::Zoom, ETouchpadSlide::Pan, ETouchpadSlide::Rotate);
    const auto keys    = GENERATE(KEYS_NONE, KEYS_SHIFT, KEYS_CTRL);

    CHECK(touchpad_slide(GLIDE, keys, ETouchpadSlide::Pan, ETouchpadSlide::Rotate, current) == current);
}
