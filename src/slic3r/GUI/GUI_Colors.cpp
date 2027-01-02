#include "GUI_Colors.hpp"
#include "imgui/imgui.h"
#include "libvgcode/include/ColorRange.hpp"
#include <libvgcode/include/Types.hpp>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <libslic3r/Color.hpp>

namespace Slic3r{

ImVec4 RenderColor::colors[RenderCol_Count] = { };

const char* GetRenderColName(RenderCol idx)
{
    switch (idx)
    {
    case RenderCol_3D_Background: return "3D Background";
    case RenderCol_Plate_Unselected: return "Plate Unselected";
    case RenderCol_Plate_Selected: return "Plate Selected";
    case RenderCol_Plate_Default: return "Plate Default";
    case RenderCol_Plate_Line_Top: return "Plate Line Top";
    case RenderCol_Plate_Line_Bottom: return "Plate Line Bottom";
    case RenderCol_Model_Disable: return "Model Disable";
    case RenderCol_Model_Unprintable: return "Model Unprintable";
    case RenderCol_Model_Neutral: return "Model Neutral";
    case RenderCol_Part: return "Part";
    case RenderCol_Modifier: return "Modifier";
    case RenderCol_Negtive_Volume: return "Negtive Volume";
    case RenderCol_Support_Enforcer: return "Support Enforcer";
    case RenderCol_Support_Blocker: return "Support Blocker";
    case RenderCol_Axis_X: return "Axis X";
    case RenderCol_Axis_Y: return "Axis Y";
    case RenderCol_Axis_Z: return "Axis Z";
    case RenderCol_Grabber_X: return "Grabber X";
    case RenderCol_Grabber_Y: return "Grabber Y";
    case RenderCol_Grabber_Z: return "Grabber Z";
    case RenderCol_Flatten_Plane: return "Flatten Plane";
    case RenderCol_Flatten_Plane_Hover: return "Flatten Plane Hover";
    }
    return "Unknown";
}

namespace GUI {

// ORCA: colors from "#RRGGBB"
static ColorRGBA rgba(const char* hex) { ColorRGBA color; decode_color(hex, color); return color; }
static ColorRGB  rgb(const char* hex)  { ColorRGB  color; decode_color(hex, color); return color; }
static libvgcode::Palette palette(std::initializer_list<const char*> hexes)
{
    libvgcode::Palette colors;
    for (const char* hex : hexes) {
        const ColorRGB color = rgb(hex);
        colors.push_back({ uint8_t(std::lround(color.r() * 255.f)), uint8_t(std::lround(color.g() * 255.f)), uint8_t(std::lround(color.b() * 255.f)) });
    }
    return colors;
}

// ORCA: colors of every set. To add a set: UIColorSet, the "ui_color_set" choices in PreferenceOps.cpp, and here
// `is_dark`: for the dark mode, which needs lighter colors for text on its dark panels
static std::array<UIColors, size_t(UIColorSet::Count)> make_ui_colors(bool is_dark)
{
    std::array<UIColors, size_t(UIColorSet::Count)> sets;

    // DEFAULT: the colors as they are without the preference
    /////////////////////////////////////////////////////////
    UIColors& def = sets[size_t(UIColorSet::Default)];
    def.axes         = {{ // as ColorRGB::X(), Y() and Z() of libslic3r/Color.hpp
        rgba("#FF3C5B"),                         // X
        rgba(is_dark ? "#64C818" : "#52A611"),   // Y
        rgba("#2F88E9")                          // Z
    }};
    def.enforcer     = rgba("#22DB22");
    def.blocker      = rgba("#E33737");
    def.eraser       = rgba("#00009940");
    def.overhang     = rgb("#232D80");
    def.measure_pair = {{
        rgba(is_dark ? "#00FFFF" : "#00D5D5"), // selected_1st_color
        rgba(is_dark ? "#FF00FF" : "#BF40BF")  // selected_2nd_color
    }};
    def.cut_pair     = def.measure_pair;

    // DEUTAN: Green weakness
    /////////////////////////////////////////////////////////
    UIColors& deutan = sets[size_t(UIColorSet::Deutan)];
    deutan              = def;
    deutan.axes         = {{
        rgba(is_dark ? "#FA7DA2" : "#FF5A87"),   // X
        rgba(is_dark ? "#B6FF00" : "#5EA600"),   // Y
        rgba("#0075FF")                          // Z
    }};
    deutan.enforcer     = rgba("#78FF00");
    deutan.blocker      = rgba("#A9000A");
    deutan.overhang     = rgb("#00729B");
    deutan.measure_pair = {{
        rgba("#0070D2"), // selected_1st_color
        rgba("#0FAD4E")  // selected_2nd_color
    }};
    deutan.cut_pair     = deutan.measure_pair;

    // PROTAN: Red weakness
    /////////////////////////////////////////////////////////
    UIColors& protan = sets[size_t(UIColorSet::Protan)];
    protan              = deutan;
    protan.enforcer     = rgba("#00FF00");   // green
    protan.blocker      = rgba("#D93A15");   // red-orange
    protan.overhang     = rgb("#004BBC");    // blue

    // TRITAN: Blue weakness
    /////////////////////////////////////////////////////////
    UIColors& tritan = sets[size_t(UIColorSet::Tritan)];
    tritan              = def;
    tritan.axes         = {{
        rgba(is_dark ? "#F67271" : "#FF0200"),   // X
        rgba(is_dark ? "#37FC5E" : "#06AD1D"),   // Y
        rgba(is_dark ? "#934FFF" : "#9F00F8")    // Z
    }};
    tritan.enforcer     = rgba("#009AE6");
    tritan.blocker      = rgba("#FF003F");
    tritan.overhang     = rgb("#AC00FF");

    return sets;
}

static const std::array<UIColors, size_t(UIColorSet::Count)> UI_COLORS_LIGHT = make_ui_colors(false);
static const std::array<UIColors, size_t(UIColorSet::Count)> UI_COLORS_DARK  = make_ui_colors(true);

static UIColorSet s_ui_color_set = UIColorSet::Default;
static bool       s_ui_dark_mode = false;

UIColorSet      ui_color_set() { return s_ui_color_set; }
const UIColors& ui_colors()    { return (s_ui_dark_mode ? UI_COLORS_DARK : UI_COLORS_LIGHT)[size_t(s_ui_color_set)]; }
void            set_ui_dark_mode(bool is_dark) { s_ui_dark_mode = is_dark; }

// ORCA: the names the preference stores the sets with, in the order of UIColorSet
static const std::array<const char*, size_t(UIColorSet::Count)> UI_COLOR_SET_NAMES = {{ "default", "deutan", "protan", "tritan" }};

void set_ui_color_set(const std::string& name)
{
    // unknown names, and nothing stored, mean the default set
    s_ui_color_set = UIColorSet::Default;
    for (size_t i = 0; i < UI_COLOR_SET_NAMES.size(); ++i) {
        if (name == UI_COLOR_SET_NAMES[i])
            s_ui_color_set = UIColorSet(i);
    }
}

// ORCA: a color range of the sliced preview
struct PreviewColorRangeDef
{
    const char*        name;    // as the "preview_color_range" preference stores it
    libvgcode::Palette palette; // color scale (height, width, speed, temperature...), the same in both modes
};

// ORCA: the color ranges, in the order of PreviewColorRange.
// To add a range: PreviewColorRange, the "preview_color_range" choices in PreferenceOps.cpp, and here
static const PreviewColorRangeDef PREVIEW_COLOR_RANGES[] = {
    // DEFAULT: as libvgcode has it
    { "default", libvgcode::DEFAULT_RANGES_COLORS },
    // SPECTRAL: blue to red through pale colors, with even steps and both ends equally dark
    { "spectral", palette({
        "#264BA4", // bluish
        "#2775BE",
        "#419DD3",
        "#6FC3E3",
        "#ACE3E9",
        "#D5F2BC", // center
        "#FADB85",
        "#FEB247",
        "#ED8222",
        "#CD541D",
        "#A52B1E"  // reddish
    }) },
    // THERMAL: from dark to light, so the brightness alone orders the values
    { "thermal", palette({
        "#3E1778", // purplish
        "#621983",
        "#871983",
        "#AA207B",
        "#C82D6A",
        "#E14454", // center
        "#EF633C",
        "#F8852F",
        "#FBA845",
        "#FCCA60",
        "#FFEA6B"  // yellowish
    }) },
    // GAUGE: dark teal to red through bright green, yellow and orange, as the dial of a gauge, with even steps
    { "gauge", palette({
        "#123E54", // dark teal
        "#055C6F",
        "#047C85",
        "#059D95",
        "#1DBD95",
        "#74D27A", // center
        "#CAD250",
        "#FFB534",
        "#FE8C3C",
        "#F85C26",
        "#DE280C"  // reddish
    }) },
    // ANALYSIS: blue to red through cyan, green and yellow in vivid colors, as the contour plots of FEA tools.
    // Even steps and every color bright: the shading of the toolpaths makes darker greens look alike
    { "analysis", palette({
        "#0000E0", // bluish
        "#0056EA",
        "#0085F0",
        "#00B6F7",
        "#00E1E0",
        "#0BF09B", // center
        "#A2F500",
        "#F1D900",
        "#FF9D00",
        "#F76100",
        "#E60000"  // reddish
    }) },
    // COLORBLIND: blue to red, apart for deuteranopia, protanopia and tritanopia
    { "colorblind", palette({
        "#1A0684", // bluish
        "#4126CA",
        "#1281D5",
        "#0DB7D8",
        "#19E8FE",
        "#E7FFC9", // center
        "#FEF000",
        "#D9BE20",
        "#CC8600",
        "#DA4C5F",
        "#AA2E37"  // reddish
    }) }
};
static_assert(std::size(PREVIEW_COLOR_RANGES) == size_t(PreviewColorRange::Count), "a range of PreviewColorRange has no entry in PREVIEW_COLOR_RANGES");

static PreviewColorRange s_preview_color_range = PreviewColorRange::Default;

PreviewColorRange         preview_color_range()   { return s_preview_color_range; }
const libvgcode::Palette& preview_range_palette() { return PREVIEW_COLOR_RANGES[size_t(s_preview_color_range)].palette; }

void set_preview_color_range(const std::string& name)
{
    // unknown names, and nothing stored, mean the default range
    s_preview_color_range = PreviewColorRange::Default;
    for (size_t i = 0; i < std::size(PREVIEW_COLOR_RANGES); ++i) {
        if (name == PREVIEW_COLOR_RANGES[i].name)
            s_preview_color_range = PreviewColorRange(i);
    }
}

} // namespace GUI

}
