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
static ImVec4    imvec4(const ColorRGBA& color) { return { color.r(), color.g(), color.b(), color.a() }; }
static ImVec4    imvec4(const char* hex) { return imvec4(rgba(hex)); }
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
    // Scene: colors of 3D items
    def.main         = rgba("#009688");                         // selected cut connectors, selected brim ears
    def.main_hover   = rgba("#26A69A");                         // hovered cut connectors, hovered brim ears
    def.alternate    = rgba(is_dark ? "#D9DE5D" : "#D5DA4F");   // plug and dowel connectors and plane grabber of cut, brim ears,
                                                                // gravity arrow on the bed, active handles of texture displacement; also canvas.alternate
    def.orange       = rgba(is_dark ? "#EE8248" : "#EB8143");   // handles of texture displacement while not active; also canvas.orange
    def.alert        = rgba("#FF4D4D");                         // invalid cut plane and connectors, brim ears in error, with the opacity set where used
    def.axes         = {{ // as ColorRGB::X(), Y() and Z() of libslic3r/Color.hpp. Axes of the bed, gizmo grabbers, axis labels of object manipulation
        rgba("#FF3C5B"),                         // X
        rgba(is_dark ? "#64C818" : "#52A611"),   // Y
        rgba("#2F88E9")                          // Z
    }};
    def.enforcer     = rgba("#22DB22");                         // painting gizmos: support / seam enforcers, enforcer brush
    def.blocker      = rgba("#E33737");                         // painting gizmos: support / seam blockers, blocker brush
    def.eraser       = rgba("#00009940");                       // painting cursor while erasing
    def.overhang     = rgb("#232D80");                          // overhang highlight of support painting
    def.measure_pair = {{                                       // 1st and 2nd selection of measure and assembly
        rgba(is_dark ? "#00FFFF" : "#00D5D5"), // selected_1st_color
        rgba(is_dark ? "#FF00FF" : "#BF40BF")  // selected_2nd_color
    }};
    def.cut_pair     = def.measure_pair;                        // upper and lower part of cut
    def.boolean_pair = {{                                       // mesh boolean: parts to subtract from, parts to subtract
        def.main,           // Selection A
        def.measure_pair[1] // Selection B
    }};

    UICanvasColors& c = def.canvas;
    // Main colors
    c.main            = imvec4(is_dark ? "#00675B" : "#009688"); // checkboxes, radio buttons, switches, confirm buttons, combo border on hover, plate toolbar
    c.main_hover      = imvec4(is_dark ? "#008172" : "#26A69A"); // main on hover
    c.main_fixed      = imvec4("#009688");                       // accents that stay readable on dark: links, active toolbar items, slider ranges,
                                                                 // scrollbar thumbs on hover, legend and G-code viewer highlights, measure values, progress bars
    c.main_fixed_hover= imvec4("#26A69A");                       // main_fixed on hover: links, scrollbar thumbs while dragged
    c.white           = imvec4("#FFFFFF");                       // text on accent backgrounds (selected items, tags, badges), surface cursor of emboss
    c.black           = imvec4("#000000");                       // shadows and dimming with the opacity set where used (slider labels, plate tiles, links of errors)
    c.transparent     = imvec4("#00000000");                     // hidden parts of the styles built from the palette
    c.alert           = imvec4("#E14747");                       // error notifications, failed plate tiles, remove buttons, emboss / SVG errors
    c.alert_hover     = imvec4("#EF5858");                       // alert on hover
    c.warn            = imvec4("#F59B16");                       // warning notifications
    c.orange          = imvec4(def.orange);                      // line numbers and selection of the G-code window, custom G-code tags of the layer slider,
                                                                 // selected object labels, debug windows
    c.alternate       = imvec4(def.alternate);                   // commands of the G-code window
    c.plate_text      = c.orange;                                // plate names and numbers drawn on the bed
    // Items
    c.bg              = imvec4(is_dark ? "#2D2D31" : "#FFFFFF"); // windows of the common style, menus and popups of the canvas, notifications, combo popups
    c.bg_sec          = imvec4(is_dark ? "#36363B" : "#F4F4F4"); // title bars, cards and dialogs that stand apart from bg
    c.bg_alt          = imvec4(is_dark ? "#242428" : "#FEFFFF"); // plate toolbar, where bg_sec does not stand apart enough
    c.bg_track        = imvec4(is_dark ? "#27272A" : "#D9D9D9"); // tracks of switches, sliders and progress bars
    c.text            = imvec4(is_dark ? "#EFEFF0" : "#262E30"); // text of windows, toolbars, notifications and plate tiles
    c.text_disabled   = imvec4(is_dark ? "#909090" : "#6B6A6A"); // text of disabled controls, empty plate numbers
    c.text_dimmed     = imvec4(is_dark ? "#B2B3B5" : "#575757"); // secondary text, such as file paths and hints
    c.text_warning    = imvec4("#FD6F28");                       // warning labels of gizmos and the G-code viewer
    c.text_modified   = c.text_warning;                          // labels of modified parameters of emboss and SVG
    c.focus_bg        = imvec4(is_dark ? "#283232" : "#E5F0EE"); // accent at 10%: hovered items, focused controls, slider ticks on hover
    c.checked_bg      = imvec4(is_dark ? "#223C3C" : "#BFE1DE"); // accent at 25%: checked and selected items, selected text
    c.border          = imvec4(is_dark ? "#4A4A51" : "#DBDBDB"); // borders of controls and frames, slider thumbs, hovered plate tiles
    c.separator       = imvec4(is_dark ? "#404046" : "#E8E8E8"); // separators of windows, toolbars and notifications
    c.icon            = imvec4(is_dark ? "#949494" : "#7C8282"); // matches the icons: group dots of toolbars, for when the border is not visible enough
    c.toolbar_bg      = imvec4(is_dark ? "#393C42" : "#FAFAFA"); // toolbars of the canvas, layer and horizontal sliders
    c.toolbar_bg_hover= imvec4(is_dark ? "#41444A" : "#F5F5F5"); // toolbar items on hover
    c.gray_pair_light = imvec4(is_dark ? "#5A5A61" : "#FFFFFF"); // checkerboard behind see-through swatches: lighter squares
    c.gray_pair_dark  = imvec4(is_dark ? "#45454B" : "#D9D9D9"); // checkerboard behind see-through swatches: darker squares
    // Overlays: dark in both modes
    c.overlay_bg_opaque      = imvec4("#141414F0");               // tooltips, popups of the preview combos
    c.overlay_bg_transparent = imvec4("#1A1A1ACC");               // see-through windows of the base style over the scene (legend, tool position, labels)
    c.overlay_separator      = imvec4("#FFFFFF99");               // separators and sub titles of the legend, line of the speed graph
    c.overlay_border         = imvec4("#4A4A51");                 // grid of the speed graph
    c.overlay_text           = imvec4("#FFFFFF");                 // text of tooltips, object labels and the G-code window
    c.overlay_text_dimmed    = imvec4("#ACACAC");                 // labels of tooltips and the legend, comments of the G-code window
    c.overlay_button         = imvec4("#424248");                 // buttons, scrollbar thumbs and rows of the preview windows
    c.overlay_button_hover   = imvec4("#54545A");                 // overlay_button on hover
    // Buttons: background, background on hover, text, text when disabled
    c.button_regular  = { imvec4(is_dark ? "#3E3E45" : "#DFDFDF"), imvec4(is_dark ? "#4D4D54" : "#D4D4D4"), c.text           , c.text_disabled }; // buttons, scrollbar thumbs, toolbar headers
    c.button_confirm  = { c.main                                 , c.main_hover                           , imvec4("#FEFEFE"), c.text_disabled }; // apply / confirm buttons of gizmos and notifications
    c.button_disabled = { c.button_regular.bg                    , c.button_regular.bg                    , c.text_disabled  , c.text_disabled }; // disabled buttons
    c.button_alert    = { c.button_regular.bg                    , c.alert                                , c.text_disabled  , c.text_disabled }; // delete / remove buttons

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
    deutan.boolean_pair = {{
        deutan.main,           // Selection A
        deutan.measure_pair[1] // Selection B
    }};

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
const UICanvasColors& ui_canvas_colors(bool is_dark) { return (is_dark ? UI_COLORS_DARK : UI_COLORS_LIGHT)[size_t(s_ui_color_set)].canvas; }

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

// ORCA: colors of every preview color scheme, in the order of PreviewColorScheme. The same in both modes.
// To add a scheme: PreviewColorScheme, the "preview_color_scheme" choices in PreferenceOps.cpp, and here.
// Each scheme gives its color scale, and can give line type colors with `roles`, such as
//     scheme.roles[size_t(libvgcode::EGCodeExtrusionRole::ExternalPerimeter)] = libvgcode::Color{ 255, 125, 56 };
// The stored names of the preference stay the same, so adding colors to a scheme keeps the configs working
static std::array<PreviewColors, size_t(PreviewColorScheme::Count)> make_preview_colors()
{
    std::array<PreviewColors, size_t(PreviewColorScheme::Count)> schemes;

    // DEFAULT: as libvgcode has them
    schemes[size_t(PreviewColorScheme::Default)].ranges = libvgcode::DEFAULT_RANGES_COLORS;

    // SPECTRAL: blue to red through pale colors, with even steps and both ends equally dark
    schemes[size_t(PreviewColorScheme::Spectral)].ranges = palette({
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
    });

    // HEAT: from dark to light, so the brightness alone orders the values
    schemes[size_t(PreviewColorScheme::Heat)].ranges = palette({
        "#4F3189", // purplish
        "#763393",
        "#A03391",
        "#C13B84",
        "#DC4671",
        "#EF595B", // center
        "#FA7543",
        "#FF943B",
        "#FFB452",
        "#FED167",
        "#FFEA6B"  // yellowish
    });

    // COLORBLIND: blue to red, apart for deuteranopia, protanopia and tritanopia
    schemes[size_t(PreviewColorScheme::Colorblind)].ranges = palette({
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
    });

    return schemes;
}

static const std::array<PreviewColors, size_t(PreviewColorScheme::Count)> PREVIEW_COLORS = make_preview_colors();

// ORCA: the names the preference stores the schemes with, in the order of PreviewColorScheme
static const std::array<const char*, size_t(PreviewColorScheme::Count)> PREVIEW_COLOR_SCHEME_NAMES = {{ "default", "spectral", "heat", "colorblind" }};

static PreviewColorScheme s_preview_color_scheme = PreviewColorScheme::Default;

PreviewColorScheme   preview_color_scheme() { return s_preview_color_scheme; }
const PreviewColors& preview_colors()       { return PREVIEW_COLORS[size_t(s_preview_color_scheme)]; }

void set_preview_color_scheme(const std::string& name)
{
    // unknown names, and nothing stored, mean the default scheme
    s_preview_color_scheme = PreviewColorScheme::Default;
    for (size_t i = 0; i < PREVIEW_COLOR_SCHEME_NAMES.size(); ++i) {
        if (name == PREVIEW_COLOR_SCHEME_NAMES[i])
            s_preview_color_scheme = PreviewColorScheme(i);
    }
}

} // namespace GUI

}
