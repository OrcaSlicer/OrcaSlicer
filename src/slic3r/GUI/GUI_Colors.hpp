#ifndef slic3r_GUI_Colors_hpp_
#define slic3r_GUI_Colors_hpp_

#include "imgui/imgui.h"
#include "libslic3r/Color.hpp"
#include "libvgcode/include/Types.hpp"
#include <array>
#include <optional>
#include <string>

enum RenderCol_ {
    RenderCol_3D_Background = 0,
    RenderCol_Plate_Unselected,
    RenderCol_Plate_Selected,
    RenderCol_Plate_Default,
    RenderCol_Plate_Line_Top,
    RenderCol_Plate_Line_Bottom,
    RenderCol_Model_Disable,
    RenderCol_Model_Unprintable,
    RenderCol_Model_Neutral,
    RenderCol_Part,
    RenderCol_Modifier,
    RenderCol_Negtive_Volume,
    RenderCol_Support_Enforcer,
    RenderCol_Support_Blocker,
    RenderCol_Axis_X,
    RenderCol_Axis_Y,
    RenderCol_Axis_Z,
    RenderCol_Grabber_X,
    RenderCol_Grabber_Y,
    RenderCol_Grabber_Z,
    RenderCol_Flatten_Plane,
    RenderCol_Flatten_Plane_Hover,
    RenderCol_Count,
};

typedef int RenderCol;

namespace Slic3r {

class RenderColor {
public:
    static ImVec4      colors[RenderCol_Count];
};
const char* GetRenderColName(RenderCol idx);

namespace GUI {

// ORCA: color sets of the "ui_color_set" preference, stored by name. Deutan covers deuteranopia and protanopia,
// Tritan covers tritanopia
enum class UIColorSet : unsigned char { Default, Deutan, Protan, Tritan, Count };

// ORCA: color scales of the sliced preview, picked by the "preview_color_scheme" preference and stored by name
enum class PreviewColorScheme : unsigned char { Default, Spectral, Heat, Colorblind, Count };

// ORCA: colors of a canvas button style
struct UIButtonColors
{
    ImVec4    bg;
    ImVec4    bg_hover;
    ImVec4    fg;
    ImVec4    fg_disabled;
};

// ORCA: colors of the UI drawn on the canvas (windows, toolbars, menus and controls), they follow the dark mode.
// ImVec4, as ImGui draws them
struct UICanvasColors
{
    ImVec4         main;          // main accent color
    ImVec4         main_hover;    // main accent color on hover
    ImVec4         main_fixed;    // main accent color, for controls that need it more readable in dark mode
    ImVec4         main_fixed_hover; // main_fixed on hover
    ImVec4         white;
    ImVec4         black;
    ImVec4         transparent;
    ImVec4         alert;
    ImVec4         alert_hover;   // alert on hover
    ImVec4         warn;          // warning level of notifications
    ImVec4         orange;
    ImVec4         alternate;     // UIColors::alternate: commands in the G-code window
    ImVec4         plate_text;    // plate names and numbers on the bed, same as orange
    ImVec4         bg;            // window background
    ImVec4         bg_sec;        // background that stands apart from bg, such as title bars
    ImVec4         bg_alt;        // background for when bg_sec does not stand apart enough
    ImVec4         bg_track;      // track of switches and sliders
    ImVec4         text;
    ImVec4         text_disabled; // text of disabled controls
    ImVec4         text_dimmed;   // secondary text, such as file paths and hints
    ImVec4         text_warning;  // text of warning labels
    ImVec4         text_modified; // text of labels of modified parameters
    ImVec4         focus_bg;      // accent color at 10%, background of focused controls
    ImVec4         checked_bg;    // accent color at 25%, background of checked items and selected text
    ImVec4         border;        // border of controls
    ImVec4         separator;
    ImVec4         icon;          // matches the icons, for when the border is not visible enough
    ImVec4         toolbar_bg;
    ImVec4         toolbar_bg_hover;
    // checkerboard drawn behind see-through color swatches, so their opacity shows
    // (legend and plate statistics of the preview, add_swatch() in GCodeViewer.cpp)
    ImVec4         gray_pair_light; // lighter squares
    ImVec4         gray_pair_dark;  // darker squares
    // windows and popups that are dark in both modes (tooltips, legend, notifications of the base style, labels)
    ImVec4         overlay_bg_opaque;      // tooltips
    ImVec4         overlay_bg_transparent; // see-through windows over the scene (legend, tool position, labels)
    ImVec4         overlay_separator;
    ImVec4         overlay_border;         // grid of the speed graph
    ImVec4         overlay_text;
    ImVec4         overlay_text_dimmed;    // labels, such as the keys of shortcuts
    ImVec4         overlay_button;         // buttons and scrollbar thumbs
    ImVec4         overlay_button_hover;
    UIButtonColors button_regular;
    UIButtonColors button_confirm;
    UIButtonColors button_disabled;
    UIButtonColors button_alert;
};

// ORCA: colors that depend on the color set, defined by make_ui_colors() in GUI_Colors.cpp
struct UIColors
{
    ColorRGBA                main;         // main accent of the scene: selected cut connectors and brim ears
    ColorRGBA                main_hover;   // main on hover: hovered cut connectors and brim ears
    ColorRGBA                alternate;    // second accent of the scene: cut connectors and plane grabber, brim ears, gravity arrow, active texture displacement handles
    ColorRGBA                orange;       // texture displacement handles while not active, also canvas.orange
    ColorRGBA                alert;        // invalid cut plane and connectors, brim ears in error
    std::array<ColorRGBA, 3> axes;         // X, Y, Z
    ColorRGBA                enforcer;     // positive brush
    ColorRGBA                blocker;      // negative brush
    ColorRGBA                eraser;       // painting cursor while erasing
    ColorRGB                 overhang;     // overhang highlight
    std::array<ColorRGBA, 2> measure_pair; // 1st and 2nd selection of measure and assembly
    std::array<ColorRGBA, 2> cut_pair;     // upper and lower part of cut
    std::array<ColorRGBA, 2> boolean_pair; // parts to subtract from and parts to subtract of mesh boolean
    UICanvasColors           canvas;       // UI drawn on the canvas
};

// ORCA: the color set in use and its colors
UIColorSet      ui_color_set();
const UIColors& ui_colors();
// ORCA: makes the set stored as `name` by the preference the one in use
void            set_ui_color_set(const std::string& name);
// ORCA: picks the colors of the light or dark mode
void            set_ui_dark_mode(bool is_dark);
// ORCA: canvas colors of the light or dark mode, whichever mode is in use
const UICanvasColors& ui_canvas_colors(bool is_dark);
// ORCA: colors of a preview color scheme, defined in PREVIEW_COLORS of GUI_Colors.cpp
struct PreviewColors
{
    libvgcode::Palette ranges; // color scales of the sliced preview (height, width, speed, temperature...)
    // line types, by libvgcode::EGCodeExtrusionRole. Empty ones keep the colors of libvgcode
    std::array<std::optional<libvgcode::Color>, libvgcode::GCODE_EXTRUSION_ROLES_COUNT> roles{};
};

// ORCA: the preview color scheme in use and its colors
PreviewColorScheme   preview_color_scheme();
const PreviewColors& preview_colors();
// ORCA: makes the scheme stored as `name` by the preference the one in use
void                      set_preview_color_scheme(const std::string& name);
// ORCA: a color with another opacity, such as ui_colors().alert at 50%
inline ColorRGBA with_alpha(ColorRGBA color, float alpha) { color.a(alpha); return color; }

} // namespace GUI

}

#endif
