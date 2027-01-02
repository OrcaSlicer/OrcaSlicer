#ifndef slic3r_GUI_Colors_hpp_
#define slic3r_GUI_Colors_hpp_

#include "imgui/imgui.h"
#include "libslic3r/Color.hpp"
#include "libvgcode/include/Types.hpp"
#include <array>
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

// ORCA: color ranges of the sliced preview (the scales of speed, flow, temperature...), picked by the
// "preview_color_range" preference and stored by name
enum class PreviewColorRange : unsigned char { Default, Spectral, Thermal, Gauge, Analysis, Colorblind, Count };

// ORCA: colors that depend on the color set, defined by make_ui_colors() in GUI_Colors.cpp
struct UIColors
{
    std::array<ColorRGBA, 3> axes;         // X, Y, Z
    ColorRGBA                enforcer;     // positive brush
    ColorRGBA                blocker;      // negative brush
    ColorRGBA                eraser;       // painting cursor while erasing
    ColorRGB                 overhang;     // overhang highlight
    std::array<ColorRGBA, 2> measure_pair; // 1st and 2nd selection of measure and assembly
    std::array<ColorRGBA, 2> cut_pair;     // upper and lower part of cut
};

// ORCA: the color set in use and its colors
UIColorSet      ui_color_set();
const UIColors& ui_colors();
// ORCA: makes the set stored as `name` by the preference the one in use
void            set_ui_color_set(const std::string& name);
// ORCA: picks the colors of the light or dark mode
void            set_ui_dark_mode(bool is_dark);
// ORCA: the preview color range in use and its palette, for every color scale of the sliced preview
PreviewColorRange         preview_color_range();
const libvgcode::Palette& preview_range_palette();
// ORCA: makes the color range stored as `name` by the preference the one in use
void                      set_preview_color_range(const std::string& name);

} // namespace GUI

}

#endif
