#include "StateColor.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <wx/colour.h>
#include <map>
#include <string>
#include <tuple>
#include <vector>
#include <wx/string.h>

static bool gDarkMode = false;

static bool operator<(wxColour const &l, wxColour const &r) { return l.GetRGBA() < r.GetRGBA(); }

static std::map<wxColour, wxColour> gDarkColors{
    {"#009688", "#00675b"}, // rgb(0, 150, 136)    ORCA color
    {"#1F8EEA", "#2778D2"}, // rgb(31, 142, 234)   ???
    {"#FF6F00", "#D15B00"}, // rgb(255, 111, 0)    Secondary color
    {"#D01B1B", "#BB2A3A"}, // rgb(208, 27, 27)    ???
    {"#262E30", "#EFEFF0"}, // rgb(38, 46, 48)     Button text color | Input Text Color
    {"#DFDFDF", "#3E3E45"}, // rgb(223, 223, 223)  Button Background color
    {"#D4D4D4", "#4D4D54"}, // rgb(212, 212, 212)  Button Background color on Hover
    {"#6B6A6A", "#909090"}, // rgb(107, 107, 106)  Button Dimmed text
    {"#26A69A", "#008172"}, // rgb(0, 150, 136)    Button Confirm Color hover | ORCA Color Hover
    {"#6B6B6A", "#B3B3B5"}, // rgb(107, 107, 106)  Input box side text
    {"#2C2C2E", "#B3B3B4"}, // rgb(44, 44, 46)     ???
    {"#6B6B6B", "#818183"}, // rgb(107, 107, 107)  Disabled Text
    {"#ACACAC", "#65656A"}, // rgb(172, 172, 172)  Disabled Text on boxes | Dimmed Elements
    {"#EEEEEE", "#4C4C55"}, // rgb(238, 238, 238)  Separator Line | Title Line Color
    {"#E8E8E8", "#3E3E45"}, // rgb(232, 232, 232)  ???
    {"#323A3D", "#E5E5E4"}, // rgb(50, 58, 61)     Softer text color
    {"#FFFFFF", "#2D2D31"}, // rgb(255, 255, 255)  Window background
    {"#F8F8F8", "#36363C"}, // rgb(248, 248, 248)  Sidebar > Titlebar > Gradient Top | BBL monitor page titlebar bg
    {"#F1F1F1", "#36363B"}, // rgb(241, 241, 241)  Sidebar > Titlebar > Gradient Bottom
    {"#3B4446", "#2D2D30"}, // rgb(59, 68, 78)     Top Bar / Main tab bar bg color
    {"#CECECE", "#54545B"}, // rgb(206, 206, 206)  Sidebar wxPanel bg | 
    {"#DBFDD5", "#3B3B40"}, // rgb(219, 253, 213)  Not Used anymore // Was used for BBS combo boxes etc
    {"#000000", "#FFFFFE"}, // rgb(0, 0, 0)        Mostly Text color wxBlack
    {"#F4F4F4", "#36363D"}, // rgb(244, 244, 244)  ???
    {"#DBDBDB", "#4A4A51"}, // rgb(219, 219, 219)  Input/Combo Box Border Color
    {"#EDFAF2", "#283232"}, // rgb(229, 240, 238)  Not Used anymore // Was used for BBS Combo / Dropdown focused background color
    {"#323A3C", "#E5E5E6"}, // rgb(50, 58, 60)     Text color used on search list | 
    {"#303A3C", "#E5E5E5"}, // rgb(48, 58, 60)     Object Table > Column header text color | StaticBox Border Color
    {"#FEFFFF", "#242428"}, // rgb(254, 255, 255)  Side Tabbar bg | 
    {"#A6A9AA", "#2D2D29"}, // rgb(166, 169, 170)  Seperator color
    {"#363636", "#B2B3B5"}, // rgb(54, 54, 54)     Sidebar > Parameter Label/Title color | Sidebar tab text | Create Filament window text
    {"#F0F0F1", "#333337"}, // rgb(240, 240, 241)  Disabled element background // ORCA Used better background color for dark mode
    {"#9E9E9E", "#53545A"}, // rgb(158, 158, 158)  ???
    {"#D7E8DE", "#1F2B27"}, // rgb(215, 232, 222)  Not Used anymore // Leftover from BBS
    {"#2B3436", "#808080"}, // rgb(43, 52, 54)     Not Used anymore // Leftover from BBS. Was used as main fill color of icons
    {"#ABABAB", "#ABABAB"},
    {"#D9D9D9", "#27272A"}, // rgb(217, 217, 217)  Sidebar > Toggle button track color
    {"#FFFEFE", "#D8D9D9"}, // rgb(255, 254, 254)  Sidebar > Toggle button thumb color
    {"#EBF9F0", "#293F34"},
    //{"#F0F0F0", "#4C4C54"},
    // ORCA
    {"#BFE1DE", "#223C3C"}, // rgb(191, 225, 222)  Dropdown checked item background color > ORCA color with %25 opacity
    {"#E5F0EE", "#283232"}, // rgb(229, 240, 238)  Combo / Dropdown focused background color > ORCA color with %10 opacity
};

// ORCA: the accent family of the palette in both modes
struct AccentShade
{
    wxColour key;       // the color code names
    wxColour key_dark;  // its dark color in the default palette
    double   opacity;   // 1: a shade as much lighter or darker than the accent as `key` is; below 1: the accent over the window background
    wxColour light;     // the colors in use
    wxColour dark;
};

static constexpr size_t link_shade = 1; // the index of "#009687" below

static std::vector<AccentShade> default_accent_shades()
{
    std::vector<AccentShade> shades{
        {"#009688", "#00675b", 1.},   // accent, always the first
        {"#009687", "#009687", 1.},   // links, which keep the brighter accent in dark mode
        {"#26A69A", "#008172", 1.},   // hover
        {"#00897B", "#00897B", 1.},   // pressed
        {"#22BFB0", "#22BFB0", 1.},   // focus border of confirm buttons
        {"#00FFD4", "#00FFD4", 1.},   // focus border of confirm buttons, hovered
        {"#BFE1DE", "#223C3C", 0.25}, // checked item background
        {"#E5F0EE", "#283232", 0.1},  // focused background
    };
    for (AccentShade &shade : shades) {
        shade.light = shade.key;
        shade.dark  = shade.key_dark;
    }
    return shades;
}

static std::vector<AccentShade> &accent_shades()
{
    static std::vector<AccentShade> shades = default_accent_shades();
    return shades;
}

// Shades of the accents set before, which open windows may still hold, and the teal family color each stands for
static std::map<wxColour, wxColour> &former_accent_shades()
{
    static std::map<wxColour, wxColour> shades;
    return shades;
}

static const AccentShade *find_accent_shade(wxColour const &key)
{
    for (const AccentShade &shade : accent_shades())
        if (key == shade.key)
            return &shade;
    return nullptr;
}

std::tuple<double, double, double> StateColor::GetLAB(const wxColour& color) {
    // Convert color to RGB color space
    double r = color.Red() / 255.0;
    double g = color.Green() / 255.0;
    double b = color.Blue() / 255.0;

    // Convert to XYZ color space
    double x = 0.412453*r + 0.357580*g + 0.180423*b;
    double y = 0.212671*r + 0.715160*g + 0.072169*b;
    double z = 0.019334*r + 0.119193*g + 0.950227*b;

    // Normalize XYZ values
    double x_n = x / 0.950456;
    double y_n = y / 1.0;
    double z_n = z / 1.088754;

    // Convert to LAB color space
    double epsilon = 0.008856;
    double kappa = 903.3;
    double fx = (x_n > epsilon) ? cbrt(x_n) : (kappa*x_n + 16.0) / 116.0;
    double fy = (y_n > epsilon) ? cbrt(y_n) : (kappa*y_n + 16.0) / 116.0;
    double fz = (z_n > epsilon) ? cbrt(z_n) : (kappa*z_n + 16.0) / 116.0;

    double l = 116.0 * fy - 16.0;
    double a = 500.0 * (fx - fy);
    double b_lab = 200.0 * (fy - fz);

    return std::tuple<double, double, double>(l, a, b_lab);
}

double StateColor::LAB_Delta_E(const wxColour& color1, const wxColour& color2) {
    auto [l1, a1, b1] = GetLAB(color1);
    auto [l2, a2, b2] = GetLAB(color2);
    return sqrt((l1 - l2) * (l1 - l2) + (a1 - a2) * (a1 - a2) + (b1 - b2) * (b1 - b2));
}

double StateColor::GetColorDifference(const wxColour& color1, const wxColour& color2) {
    return LAB_Delta_E(color1, color2);
}

double StateColor::GetLightness(const wxColour& color) {
    auto [l, a, b_lab] = GetLAB(color);
    return l;
}

// Function to lighten or darken a wxColour using LAB color space
wxColour StateColor::SetLightness(const wxColour& color, double lightness) {
    auto [l, a, b_lab] = GetLAB(color);

    // Clamp lightness value
    l = std::max(0.0, std::min(100.0, lightness));

    // Convert back to XYZ color space
    double fy_3 = (l + 16.0) / 116.0;
    double fx_3 = a / 500.0 + fy_3;
    double fz_3 = fy_3 - b_lab / 200.0;

    double epsilon = 0.008856;
    double kappa = 903.3;
    double x_3 = (fx_3 > epsilon) ? fx_3 * fx_3 * fx_3 : (116.0 * fx_3 - 16.0) / kappa;
    double y_3 = (l > kappa*epsilon) ? fy_3 * fy_3 * fy_3 : l / kappa;
    double z_3 = (fz_3 > epsilon) ? fz_3 * fz_3 * fz_3 : (116.0 * fz_3 - 16.0) / kappa;

    // Denormalize XYZ values
    double x = x_3 * 0.950456;
    double y = y_3 * 1.0;
    double z = z_3 * 1.088754;

    // Convert XYZ to RGB
    double r_new = 3.240479*x - 1.537150*y - 0.498535*z;
    double g_new = -0.969256*x + 1.875992*y + 0.041556*z;
    double b_new = 0.055648*x - 0.204043*y + 1.057311*z;

    // Clamp RGB values
    r_new = std::max(0.0, std::min(1.0, r_new));
    g_new = std::max(0.0, std::min(1.0, g_new));
    b_new = std::max(0.0, std::min(1.0, b_new));

    // Convert back to wxColour
    int r_int = static_cast<int>(r_new * 255);
    int g_int = static_cast<int>(g_new * 255);
    int b_int = static_cast<int>(b_new * 255);

    return wxColour(r_int, g_int, b_int);
}

wxColour StateColor::LightenDarkenColor(const wxColour& color, int amount) {
    auto [l, a, b_lab] = GetLAB(color);

    // Modify lightness
    l += amount;

    // Clamp lightness value
    l = std::max(0.0, std::min(100.0, l));

    // Convert back to XYZ color space
    double fy_3 = (l + 16.0) / 116.0;
    double fx_3 = a / 500.0 + fy_3;
    double fz_3 = fy_3 - b_lab / 200.0;

    double epsilon = 0.008856;
    double kappa = 903.3;
    double x_3 = (fx_3 > epsilon) ? fx_3 * fx_3 * fx_3 : (116.0 * fx_3 - 16.0) / kappa;
    double y_3 = (l > kappa*epsilon) ? fy_3 * fy_3 * fy_3 : l / kappa;
    double z_3 = (fz_3 > epsilon) ? fz_3 * fz_3 * fz_3 : (116.0 * fz_3 - 16.0) / kappa;

    // Denormalize XYZ values
    double x = x_3 * 0.950456;
    double y = y_3 * 1.0;
    double z = z_3 * 1.088754;

    // Convert XYZ to RGB
    double r_new = 3.240479*x - 1.537150*y - 0.498535*z;
    double g_new = -0.969256*x + 1.875992*y + 0.041556*z;
    double b_new = 0.055648*x - 0.204043*y + 1.057311*z;

    // Clamp RGB values
    r_new = std::max(0.0, std::min(1.0, r_new));
    g_new = std::max(0.0, std::min(1.0, g_new));
    b_new = std::max(0.0, std::min(1.0, b_new));

    // Convert back to wxColour
    int r_int = static_cast<int>(r_new * 255);
    int g_int = static_cast<int>(g_new * 255);
    int b_int = static_cast<int>(b_new * 255);

    return wxColour(r_int, g_int, b_int);
}

std::map<wxColour, wxColour> const & StateColor::GetDarkMap()
{
    return gDarkColors;
}

void StateColor::SetDarkMode(bool dark) { gDarkMode = dark; }

static wxColour blend(wxColour const &color, wxColour const &background, double opacity)
{
    auto mix = [opacity](unsigned char c, unsigned char b) { return (unsigned char) std::lround(c * opacity + b * (1. - opacity)); };
    return wxColour(mix(color.Red(), background.Red()), mix(color.Green(), background.Green()), mix(color.Blue(), background.Blue()));
}

// The WCAG contrast ratio of `light` on `dark`
static double contrast(wxColour const &light, wxColour const &dark)
{
    auto luminance = [](wxColour const &color) {
        auto linear = [](unsigned char channel) {
            const double c = channel / 255.;
            return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * linear(color.Red()) + 0.7152 * linear(color.Green()) + 0.0722 * linear(color.Blue());
    };
    return (luminance(light) + 0.05) / (luminance(dark) + 0.05);
}

void StateColor::SetAccentColor(wxColour const &accent)
{
    std::vector<AccentShade> &shades = accent_shades();
    // A shade of a gray accent can equal a neutral color of the palette, which keeps its meaning.
    auto in_palette = [](wxColour const &color) {
        return std::any_of(gDarkColors.begin(), gDarkColors.end(), [&color](auto &pair) { return color == pair.first || color == pair.second; });
    };
    for (const AccentShade &shade : shades)
        for (const wxColour &color : {shade.light, shade.dark})
            if (!HasCustomAccent() || !in_palette(color))
                former_accent_shades().emplace(color, shade.key);

    shades = default_accent_shades();
    const wxColour teal = shades.front().key, white("#FFFFFF"), dark_background("#2D2D31");
    if (!accent.IsOk() || accent == teal)
        return;

    // The accent keeps its color unless it is too dark to stand out from the dark window background, which is at 49 on
    // GetLightness()'s scale, or too light for the white text drawn on it. The teal's contrast with white is 3.7.
    constexpr double min_lightness = 57., min_contrast = 3.;
    wxColour         light(accent.Red(), accent.Green(), accent.Blue());
    if (GetLightness(light) < min_lightness)
        light = SetLightness(light, min_lightness);
    for (double lightness = GetLightness(light); contrast(white, light) < min_contrast && lightness > min_lightness;)
        light = SetLightness(accent, lightness -= 0.5);

    const double light_base = GetLightness(light), teal_base = GetLightness(teal);
    auto         shade_like = [&](wxColour const &key) {
        return SetLightness(light, std::max(min_lightness, light_base + GetLightness(key) - teal_base));
    };
    const wxColour dark = shade_like(shades.front().key_dark);
    for (AccentShade &shade : shades) {
        if (shade.opacity < 1.) {
            shade.light = blend(light, white, shade.opacity);
            shade.dark  = blend(dark, dark_background, shade.opacity);
        } else {
            shade.light = shade_like(shade.key);
            shade.dark  = shade_like(shade.key_dark);
        }
    }
    shades.front().light = light; // without the rounding of the conversion

    wxColour on_dark = light;
    for (double lightness = light_base; contrast(on_dark, dark_background) < min_contrast && lightness < 100.;)
        on_dark = SetLightness(light, lightness += 0.5);
    // One step beside the accent, as the key is: the lookups would take the accent itself to its dark shade.
    auto beside = [&light](wxColour const &color) {
        return color == light ? wxColour(color.Red(), color.Green(), color.Blue() > 0 ? color.Blue() - 1 : 1) : color;
    };
    shades[link_shade].light = beside(light);
    shades[link_shade].dark  = beside(on_dark);
}

wxColour StateColor::AccentColor() { return AccentColor(gDarkMode); }

wxColour StateColor::AccentColor(bool dark)
{
    if (!HasCustomAccent())
        return accent_shades().front().key;
    const AccentShade &link = accent_shades()[link_shade];
    return dark ? link.dark : link.light;
}

wxColour StateColor::AccentHoverColor(bool dark)
{
    const wxColour teal("#009688"), teal_hover("#26A69A");
    if (!HasCustomAccent())
        return teal_hover;
    const wxColour accent = AccentColor(dark);
    return SetLightness(accent, GetLightness(accent) + GetLightness(teal_hover) - GetLightness(teal));
}

wxColour StateColor::AccentShadeOf(wxColour const &color, bool dark)
{
    const AccentShade *shade = find_accent_shade(color);
    return shade == nullptr ? color : dark ? shade->dark : shade->light;
}

bool StateColor::HasCustomAccent()
{
    const AccentShade &accent = accent_shades().front();
    return accent.light != accent.key;
}

std::string StateColor::AccentCacheKey(bool dark)
{
    return HasCustomAccent() ? "-ac" + AccentColor(dark).GetAsString(wxC2S_HTML_SYNTAX).ToStdString() : std::string();
}

inline wxColour darkModeColorFor2(wxColour const &color)
{
    if (const AccentShade *shade = find_accent_shade(color))
        return gDarkMode ? shade->dark : shade->light;
    if (gDarkMode) {
        auto iter = gDarkColors.find(color);
        if (iter != gDarkColors.end()) return iter->second;
    }
    // A window that already shows a shade, when the theme or the accent changes
    for (const AccentShade &shade : accent_shades())
        if (color == shade.light || color == shade.dark)
            return color == shade.light && gDarkMode ? shade.dark : color;
    auto former = former_accent_shades().find(color);
    return former == former_accent_shades().end() ? color : StateColor::AccentShadeOf(former->second, gDarkMode);
}

std::map<wxColour, wxColour> revert(std::map<wxColour, wxColour> const & map)
{
    std::map<wxColour, wxColour> map2;
    for (auto &p : map) map2.emplace(p.second, p.first);
    return map2;
}

wxColour StateColor::lightModeColorFor(wxColour const &color)
{
    for (const AccentShade &shade : accent_shades())
        if (color == shade.key || color == shade.key_dark)
            return shade.light;
    static std::map<wxColour, wxColour> gLightColors = revert(gDarkColors);
    auto iter = gLightColors.find(color);
    if (iter != gLightColors.end()) return iter->second;
    for (const AccentShade &shade : accent_shades())
        if (color == shade.dark)
            return shade.light;
    auto former = former_accent_shades().find(color);
    return former == former_accent_shades().end() ? color : AccentShadeOf(former->second, false);
}

wxColour StateColor::darkModeColorFor(wxColour const &color) { return darkModeColorFor2(color); }

StateColor::StateColor(wxColour const &color) { append(color, 0); }

StateColor::StateColor(wxString const &color) { append(color, 0); }

StateColor::StateColor(unsigned long color) { append(color, 0); }

void StateColor::append(wxColour const & color, int states)
{
    statesList_.push_back(states);
    colors_.push_back(color);
}

void StateColor::append(wxString const & color, int states)
{
    wxColour c1(color);
    append(c1, states);
}

void StateColor::append(unsigned long color, int states)
{
    if ((color & 0xff000000) == 0)
        color |= 0xff000000;
    wxColour cl; cl.SetRGBA((color & 0xff00ff00) | ((color & 0xff) << 16) | ((color >> 16) & 0xff));
    append(cl, states);
}

void StateColor::clear()
{
    statesList_.clear();
    colors_.clear();
}

int StateColor::states() const
{
    int states = 0;
    for (auto s : statesList_) states |= s;
    states = (states & 0xffff) | (states >> 16);
    if (takeFocusedAsHovered_ && (states & Hovered))
        states |= Focused;
    return states;
}

wxColour StateColor::defaultColor() {
    return colorForStates(0);
}

wxColour StateColor::colorForStates(int states)
{
    bool focused = takeFocusedAsHovered_ && (states & Focused);
    for (int i = 0; i < statesList_.size(); ++i) {
        int s = statesList_[i];
        int on = s & 0xffff;
        int off = s >> 16;
        if ((on & states) == on && (off & ~states) == off) {
            return darkModeColorFor2(colors_[i]);
        }
        if (focused && (on & Hovered)) {
            on |= Focused;
            on &= ~Hovered;
            if ((on & states) == on && (off & ~states) == off) {
                return darkModeColorFor2(colors_[i]);
            }
        }
    }
    return wxColour(0, 0, 0, 0);
}

wxColour StateColor::colorForStatesNoDark(int states)
{
    bool focused = takeFocusedAsHovered_ && (states & Focused);
    for (int i = 0; i < statesList_.size(); ++i) {
        int s = statesList_[i];
        int on = s & 0xffff;
        int off = s >> 16;
        if ((on & states) == on && (off & ~states) == off) {
            return colors_[i];
        }
        if (focused && (on & Hovered)) {
            on |= Focused;
            on &= ~Hovered;
            if ((on & states) == on && (off & ~states) == off) {
                return colors_[i];
            }
        }
    }
    return wxColour(0, 0, 0, 0);
}

int StateColor::colorIndexForStates(int states)
{
    for (int i = 0; i < statesList_.size(); ++i) {
        int s   = statesList_[i];
        int on  = s & 0xffff;
        int off = s >> 16;
        if ((on & states) == on && (off & ~states) == off) { return i; }
    }
    return -1;
}

bool StateColor::setColorForStates(wxColour const &color, int states)
{
    for (int i = 0; i < statesList_.size(); ++i) {
        if (statesList_[i] == states) {
            colors_[i] = color;
            return true;
        }
    }
    return false;
}

void StateColor::setTakeFocusedAsHovered(bool set) { takeFocusedAsHovered_ = set; }
