#ifndef slic3r_ChromaRender_hpp_
#define slic3r_ChromaRender_hpp_

// A ChromaStack picture as it will look printed and lit, rather than as the flat colours the solve
// predicts.
//
// The prediction is a colour per column: what light coming straight down sees through the stack. A
// print is also a relief - every swap is a step a layer high - and a raking light picks those steps
// out, a glossy filament throws a highlight off the edges facing it, and a face-up print has the
// extrusion lines of its top layer on it. None of that changes which colour a column is, so it is
// rendered over the prediction rather than solved into it: the prediction stays the thing the solve is
// judged by, and this is the thing the user's eye is.

#include <array>
#include <cstdint>
#include <vector>

namespace Slic3r {
struct ChromaStack;

struct ChromaLitOptions
{
    // The picture's width on the print, in millimetres, which is what turns a step of one layer into a
    // slope: the same step is a cliff on a postcard and a gentle rise on a poster.
    float picture_mm = 100.f;
    // The width of an extrusion line on the top surface, for the lines a face-up print shows.
    float line_width_mm = 0.42f;
    // Where the light comes from, as an angle round the picture (0 from the right, 90 from the top) and
    // a height above it (90 straight down). The default is a lamp up and to the left of a wall.
    float light_azimuth_deg   = 135.f;
    float light_elevation_deg = 40.f;
};

// `prediction` is the solve's colour image (sRGB, width * height * 3), `relief` the solved height map
// on the same grid (one byte a texel, 0 at the base and 255 at the top of the stack, as
// ChromaSolve::grey). Returns the lit image, sRGB, the same size. Where the relief is flat, and the grid
// is too coarse to show the top layer's extrusion lines, it is the prediction, so the two can be
// compared texel for texel. The stack gives the layer height, the depth, each band's finish and how the
// plate is lit and laid on the bed.
std::vector<uint8_t> chroma_render_lit(const uint8_t *prediction, const uint8_t *relief, int width, int height,
                                       const ChromaStack &stack, const ChromaLitOptions &options = {});

// Lateral scattering: how far, in millimetres, light that goes into the print at one point spreads
// before it comes back out, for the stack printed `layers` layers up (0, or anything at or past the
// top, is the finished print). It is the depth at which the filament on top stops hiding what is under
// it, CHROMA_TD_OPAQUE_FRACTION of its TD, because a medium that absorbs over a distance scatters
// sideways over about the same one. Back lit the light crosses the whole column instead, so it is at
// least the depth printed so far. 0 for a stack with no bands.
float chroma_scatter_radius_mm(const ChromaStack &stack, int layers = 0);

// How much of the light scatters sideways rather than coming straight back, 0..1, for the same stack:
// it follows the translucency of the filament on top, since an opaque filament sends almost none.
float chroma_scatter_strength(const ChromaStack &stack, int layers = 0);

// The colour a ChromaStack print shows, seen face on, over a grid of `width` x `height` square cells
// `cell_mm` wide: `visible` holds, per cell, the printed layer (1-based) whose surface is seen there,
// 0 where nothing of the print is, and `layer_colors[k - 1]` is the colour of a column whose visible
// surface is layer k (sRGB, as chroma_palette() gives it). Returns three sRGB bytes a cell, 0 where
// nothing is.
//
// The colour of a cell is first its own column's, then mixed by `strength` towards a gaussian
// average of its neighbours over `radius_mm`, the second moment of the Texture tool's scattering
// kernel, so the sliced preview softens a picture as much as the Texture tool's view does. The
// average only counts cells with something in them, so the edge of a print does not darken into the
// empty bed around it.
std::vector<uint8_t> chroma_scatter_field(const uint16_t *visible, int width, int height, float cell_mm,
                                          const std::vector<std::array<uint8_t, 3>> &layer_colors, float radius_mm,
                                          float strength);

} // namespace Slic3r

#endif // slic3r_ChromaRender_hpp_
