#include <catch2/catch_message.hpp>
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
    CHECK(StateColor::AccentColor() == wxColour("#009688"));
}

TEST_CASE("A window keeps the accent when the theme switches back and forth", "[StateColor]")
{
    PaletteGuard   guard;
    const wxColour accent("#AA3377");
    StateColor::SetAccentColor(accent);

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
        CHECK(StateColor::AccentShadeOf(wxColour("#009688"), false) == wxColour(accent));
    }
}

TEST_CASE("Any accent keeps white button text and accent lines readable", "[StateColor]")
{
    PaletteGuard guard;
    const wxColour dark_background("#2D2D31"), teal("#009688");
    for (const char *accent : {"#FFFFFF", "#FFEE00", "#00FF00", "#FD33FB", "#0000FF", "#000000", "#00525A"}) {
        CAPTURE(accent);
        StateColor::SetAccentColor(wxColour(accent));
        CHECK(contrast(*wxWHITE, StateColor::AccentShadeOf(teal, false)) >= 3.);
        CHECK(contrast(*wxWHITE, StateColor::AccentShadeOf(teal, true)) >= 3.);
        CHECK(contrast(*wxWHITE, StateColor::AccentColor(false)) >= 2.9);
        CHECK(contrast(dark_background, StateColor::AccentColor(true)) >= 2.9);
    }
}

TEST_CASE("An open window takes the new accent when the desktop switches accent and theme together", "[StateColor]")
{
    PaletteGuard   guard;
    const wxColour teal("#009688"), day("#00525A"), night("#3584E4");
    // the way a theme switch recolors a window: from the color it holds
    auto switch_to = [](const wxColour &accent, bool dark, wxColour &held) {
        StateColor::SetAccentColor(accent);
        StateColor::SetDarkMode(dark);
        held = dark ? StateColor::darkModeColorFor(held) : StateColor::lightModeColorFor(held);
    };
    StateColor::SetAccentColor(day);
    for (const char *key : {"#009688", "#009687", "#26A69A", "#BFE1DE"}) {
        CAPTURE(key);
        wxColour held = StateColor::darkModeColorFor(wxColour(key));
        switch_to(night, true, held);
        CHECK(held == StateColor::AccentShadeOf(wxColour(key), true));
        switch_to(day, false, held);
        CHECK(held == StateColor::AccentShadeOf(wxColour(key), false));
    }

    // text drawn with the accent stays text, which needs a lighter shade than a fill
    StateColor::SetDarkMode(false);
    wxColour text = StateColor::AccentColor();
    switch_to(night, true, text);
    CHECK(text == StateColor::AccentColor());
}

TEST_CASE("The neutral colors of the palette stay neutral after a gray or white accent", "[StateColor]")
{
    PaletteGuard guard;
    for (const char *former : {"#FFFFFF", "#7E7E7E", "#747474", "#545454", "#8C8C8C"}) {
        CAPTURE(former);
        StateColor::SetAccentColor(wxColour(former));
        StateColor::SetAccentColor(wxColour("#3584E4"));
        for (const char *neutral : {"#EEEEEE", "#F4F4F4", "#DFDFDF", "#F1F1F1", "#D4D4D4", "#808080", "#E5E5E5"}) {
            CAPTURE(neutral);
            CHECK(StateColor::darkModeColorFor(wxColour(neutral)) == wxColour(neutral));
        }
    }
}
