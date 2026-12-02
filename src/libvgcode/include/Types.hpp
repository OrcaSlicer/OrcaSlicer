///|/ Copyright (c) Prusa Research 2023 Enrico Turri @enricoturri1966, Pavel Mikuš @Godrak
///|/
///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#ifndef VGCODE_TYPES_HPP
#define VGCODE_TYPES_HPP

#include <cstddef>
#define VGCODE_ENABLE_COG_AND_TOOL_MARKERS 0

#include <array>
#include <limits>
#include <vector>
#include <cstdint>

namespace libvgcode {

static constexpr float PI = 3.141592f;

//
// Predefined values for the radius, in mm, of the cylinders used to render the travel moves.
//
static constexpr float DEFAULT_TRAVELS_RADIUS_MM = 0.1f;
static constexpr float MIN_TRAVELS_RADIUS_MM = 0.05f;
static constexpr float MAX_TRAVELS_RADIUS_MM = 1.0f;

//
// Predefined values for the radius, in mm, of the cylinders used to render the wipe moves.
//
static constexpr float DEFAULT_WIPES_RADIUS_MM = 0.1f;
static constexpr float MIN_WIPES_RADIUS_MM = 0.05f;
static constexpr float MAX_WIPES_RADIUS_MM = 1.0f;

//
// Vector in 3 dimensions
// [0] -> x
// [1] -> y
// [2] -> z
// Used for positions, displacements and so on.
//
using Vec3 = std::array<float, 3>;

// A rectangle of the XY plane, by its corners; the default takes in everything.
struct XYBox
{
    std::array<float, 2> min{ std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest() };
    std::array<float, 2> max{ std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };

    bool contains(const Vec3& p) const { return min[0] <= p[0] && p[0] <= max[0] && min[1] <= p[1] && p[1] <= max[1]; }
};
// ORCA: the per vertex data uploaded as GL_RGBA32F, see extract_pos_and_or_hwa().
using Vec4 = std::array<float, 4>;

//
// 4x4 square matrix with elements in column-major order:
// | a[0] a[4] a[8]  a[12] |
// | a[1] a[5] a[9]  a[13] |
// | a[2] a[6] a[10] a[14] |
// | a[3] a[7] a[11] a[15] |
//
using Mat4x4 = std::array<float, 16>;

//
// RGB color
// [0] -> red
// [1] -> green
// [2] -> blue
//
using Color = std::array<uint8_t, 3>;

//
// Color palette
//
using Palette = std::vector<Color>;

//
// ORCA: RGB color and opacity, 255 is opaque. Filament colors can be translucent.
// [3] -> alpha
//
using ColorWithAlpha = std::array<uint8_t, 4>;
using PaletteWithAlpha = std::vector<ColorWithAlpha>;

//
// ORCA: one ChromaStack picture as EViewType::ChromaStack draws it. A picture is printed as filament
// swaps at fixed heights, so the colour a point of it shows depends only on how tall the stack is
// there: an extrusion inside `outline` takes layer_colors[k - 1], k being the printed layer its height
// falls in, counted up from `z_bottom` in steps of `layer_height` and clamped to the colours there
// are. `outline` is a convex polygon in the toolpaths' XY, either winding.
//
// The surface the picture is seen on is coloured from a grid instead, once the caller has set one
// (Viewer::set_chroma_field()): `grid_cells[0]` x `grid_cells[1]` square cells `grid_cell` wide from
// `grid_origin`, row-major. Per cell it holds the printed layer whose surface is seen there and the
// colour that surface shows, which can depend on more than that layer - on how far the print has got,
// and on its neighbours. An extrusion at or above that layer (at or below it, `from_below`) takes the
// cell's colour; one under the surface keeps its own layer's.
//
struct ChromaRegion
{
    std::vector<std::array<float, 2>> outline;
    float z_bottom{ 0.0f };
    float layer_height{ 0.0f };
    Palette layer_colors;

    std::array<float, 2> grid_origin{ 0.0f, 0.0f };
    float grid_cell{ 0.0f };
    std::array<uint32_t, 2> grid_cells{ 0, 0 };
    // The picture faces the bed, so it is seen from below and its surface is the lowest layer.
    bool from_below{ false };
    std::vector<uint16_t> field_layers;
    Palette field_colors;
};

//
// Axis aligned box in 3 dimensions
// [0] -> { min_x, min_y, min_z }
// [1] -> { max_x, max_y, max_z }
//
using AABox = std::array<Vec3, 2>;

//
// One dimensional natural numbers interval
// [0] -> min
// [1] -> max
//
using Interval = std::array<std::size_t, 2>;

//
// View types
//
enum class EViewType : uint8_t
{
    Summary, // ORCA
    FeatureType,
    ColorPrint,
    Speed,
    ActualSpeed,
    Height,
    Width,
    VolumetricFlowRate,
    ActualVolumetricFlowRate,
    LayerTimeLinear,
    LayerTimeLogarithmic,
    FanSpeed,
    Temperature,
// ORCA: Add Pressure Advance visualization support
    PressureAdvance,
    // ORCA: Add Acceleration visualization support
    Acceleration,
    // ORCA: Add Jerk visualization support
    Jerk,
    Tool,
    // ORCA: the colours a ChromaStack picture prints in, see ChromaRegion
    ChromaStack,
    COUNT
};

static constexpr std::size_t VIEW_TYPES_COUNT = static_cast<std::size_t>(EViewType::COUNT);

//
// Move types
//
enum class EMoveType : uint8_t
{
    Noop,
    Retract,
    Unretract,
    Seam,
    ToolChange,
    ColorChange,
    PausePrint,
    CustomGCode,
    Travel,
    Wipe,
    Extrude,
    COUNT
};

static constexpr std::size_t MOVE_TYPES_COUNT = static_cast<std::size_t>(EMoveType::COUNT);

//
// Extrusion roles
//
enum class EGCodeExtrusionRole : uint8_t
{
      // This enum is used as in index into extrusion_roles_visibility.
      // Better only add things to the end.
	  None,
	  Perimeter,
	  ExternalPerimeter,
	  OverhangPerimeter,
	  InternalInfill,
	  SolidInfill,
	  TopSolidInfill,
	  Ironing,
	  BridgeInfill,
	  GapFill,
	  Skirt,
	  SupportMaterial,
	  SupportMaterialInterface,
	  WipeTower,
	  Custom,
      // ORCA
      BottomSurface,
      InternalBridgeInfill,
      Brim,
      SupportTransition,
      Mixed,
    COUNT
};

static constexpr std::size_t GCODE_EXTRUSION_ROLES_COUNT = static_cast<std::size_t>(EGCodeExtrusionRole::COUNT);

//
// What the reduced set, drawn while the user is dragging, holds in place of the full toolpaths
//
enum class EReducedDetailMode : uint8_t
{
    // nothing: no reduced set is built
    Off,
    // only the bottom and top layers of the visible range, and the supports, for a caller that
    // draws the print itself some other way
    EndLayersOnly,
    // every role but the infill under the skins and the gap fill: what can be seen from outside
    ShellOnly,
    COUNT
};

//
// Option types
//
enum class EOptionType : uint8_t
{
    // This enum is used as in index into options_visibility.
    // Better only add things to the end.
    Travels,
    Wipes,
    Retractions,
    Unretractions,
    Seams,
    ToolChanges,
    ColorChanges,
    PausePrints,
    CustomGCodes,
#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    CenterOfGravity,
    ToolMarker,
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    COUNT
};

static constexpr std::size_t OPTION_TYPES_COUNT = static_cast<std::size_t>(EOptionType::COUNT);

//
// Time modes
//
enum class ETimeMode : uint8_t
{
    Normal,
    Stealth,
    COUNT
};

static constexpr std::size_t TIME_MODES_COUNT = static_cast<std::size_t>(ETimeMode::COUNT);

//
// Color range types
//
enum class EColorRangeType : uint8_t
{
    Linear,
    Logarithmic,
    COUNT
};

static constexpr std::size_t COLOR_RANGE_TYPES_COUNT = static_cast<std::size_t>(EColorRangeType::COUNT);

//
// Predefined colors
//
static const Color DUMMY_COLOR{ 64, 64, 64 };

//
// Mapping from EMoveType to EOptionType
// Returns EOptionType::COUNT if the given move type does not correspond
// to any option type.
//
extern EOptionType move_type_to_option(EMoveType type);

//
// Returns the linear interpolation between the two given colors
// at the given t.
// t is clamped in the range [0..1]
//
extern Color lerp(const Color& c1, const Color& c2, float t);

} // namespace libvgcode

#endif // VGCODE_TYPES_HPP
