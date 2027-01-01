#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>

#include <wx/colour.h>
#include <wx/gdicmn.h>

#include "slic3r/GUI/Widgets/StateColor.hpp"

namespace {

// The palette is global: every test leaves it teal and light.
struct PaletteGuard
{
    ~PaletteGuard()
    {
        StateColor::SetAccentColor(wxColour());
        StateColor::SetDarkMode(false);
    }
};

// The WCAG contrast ratio of two colors
double contrast(const wxColour &a, const wxColour &b)
{
    auto luminance = [](const wxColour &color) {
        auto linear = [](unsigned char channel) {
            const double c = channel / 255.;
            return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * linear(color.Red()) + 0.7152 * linear(color.Green()) + 0.0722 * linear(color.Blue());
    };
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

} // namespace

TEST_CASE("The default palette keeps the Orca teal", "[StateColor]")
{
    PaletteGuard guard;
    StateColor::SetAccentColor(wxColour("#AA3377"));
    StateColor::SetAccentColor(wxColour());

    CHECK(StateColor::AccentColor() == wxColour("#009688"));
    CHECK(StateColor::darkModeColorFor(wxColour("#26A69A")) == wxColour("#26A69A"));
    StateColor::SetDarkMode(true);
    CHECK(StateColor::darkModeColorFor(wxColour("#009688")) == wxColour("#00675B"));
    CHECK(StateColor::darkModeColorFor(wxColour("#26A69A")) == wxColour("#008172"));
    CHECK(StateColor::darkModeColorFor(wxColour("#E5F0EE")) == wxColour("#283232"));
    CHECK(StateColor::lightModeColorFor(wxColour("#00675B")) == wxColour("#009688"));
}

TEST_CASE("A window keeps the accent when the theme switches back and forth", "[StateColor]")
{
    PaletteGuard   guard;
    const wxColour accent("#AA3377");
    StateColor::SetAccentColor(accent);
    REQUIRE(StateColor::AccentColor() == accent);

    const wxColour light = StateColor::darkModeColorFor(wxColour("#009688"));
    CHECK(light == accent);

    StateColor::SetDarkMode(true);
    const wxColour dark = StateColor::darkModeColorFor(light);
    CHECK(dark != light);
    CHECK(dark == StateColor::darkModeColorFor(wxColour("#009688")));

    StateColor::SetDarkMode(false);
    CHECK(StateColor::lightModeColorFor(dark) == light);
    // the rest of the palette is not touched
    CHECK(StateColor::darkModeColorFor(wxColour("#FF6F00")) == wxColour("#FF6F00"));
}

TEST_CASE("Desktop accents that white text reads on are used as they are", "[StateColor]")
{
    PaletteGuard guard;
    for (const char *accent : {"#3584E4", "#2190A4", "#D56199", "#6F8396", "#9141AC"}) { // GNOME's
        CAPTURE(accent);
        StateColor::SetAccentColor(wxColour(accent));
        CHECK(StateColor::AccentColor() == wxColour(accent));
    }
}

TEST_CASE("Any accent keeps white button text readable", "[StateColor]")
{
    PaletteGuard guard;
    const wxColour dark_background("#2D2D31");
    for (const char *accent : {"#FFFFFF", "#FFEE00", "#00FF00", "#FD33FB", "#0000FF", "#000000", "#00525A"}) {
        CAPTURE(accent);
        StateColor::SetAccentColor(wxColour(accent));
        for (bool dark : {false, true}) {
            CAPTURE(dark);
            CHECK(contrast(*wxWHITE, StateColor::AccentColor(dark)) >= 3.);
        }
        CHECK(contrast(StateColor::AccentColor(true), dark_background) >= 1.2);
    }
}
