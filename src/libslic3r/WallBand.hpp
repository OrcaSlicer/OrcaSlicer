#pragma once

// Wall Taper: the walls of the Taper wall thickness transition. The object's thickness field
// (WallThicknessField.hpp) gives the wall thickness along each island's contour, the band
// (build_wall_band() below) is the region within that thickness of the contour, and Arachne fills the band
// with walls instead of filling the island with a fixed wall count. The rest of the island is infill.
//
// PerimeterGenerator::process_arachne() only swaps the band in, see wall_band_paths(), so that the
// stock wall path is untouched wherever no Taper modifier changes the wall count.

#include "Arachne/WallToolPaths.hpp"
#include "Arachne/utils/ExtrusionLine.hpp"
#include "ExPolygon.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace Slic3r {

class PerimeterGenerator;
class PrintObject;
class WallThicknessField;
class ModelVolume;

// The shape of the band. On one layer, the band of an island is the region within the local wall
// thickness t of the island's boundary, measured inward along the contour normals. Its inner edge is
// the wall/infill boundary: Arachne fills the band with walls, and the rest of the island is infill.
//
// Terms: the zone is the part surface inside the Taper modifier, where t is the modifier's wall count
// times w. The taper is only the stretch around the zone where t goes linearly from the
// zone's thickness to the base thickness of the part. The zone may be thicker than the base
// (reinforcement) or thinner, down to t = 0 for a modifier with wall_loops = 0. Where t = 0 the band
// has zero width: there are no walls there, the outer wall ends, and infill reaches the contour, as
// with a stock modifier that has no walls.
//
// The band is built from the island alone and a thickness lookup, so it does not depend on how the
// thickness is computed. The thickness field on the object mesh supplies the lookup.

// Thicknesses in mm at one contour sample.
struct WallThicknessSample
{
    // Wall thickness t there. Negative values are treated as 0.
    double thickness { 0. };
    // Base thickness N0 * w: the thickness the walls would have at the sample without the zone that decided its thickness, or
    // the thickness of the walls outside every zone and taper. It can differ between the samples of an island where zones nest,
    // so the builder compares each sample with its own base.
    double base { 0. };
};

// Called once per polygon of the island, the contour first and then each hole, with its resampled
// vertices in scaled layer coordinates and the unit normals at them, pointing out of the material
// (away from the island on the contour, into the hole on a hole). The normals let the lookup pick
// the right face of a thin wall, or find the surface after XY or elephant foot compensation. Returns
// one sample per point, in order.
//
// The caller maps each point to the part surface at the layer's slice_z, looks up the distance d
// from the zone there and evaluates t(d). The brick-bond shift belongs to the caller as well: it
// shifts d by +delta on even layers and by -delta on odd layers (delta = rho * w / 4) before
// evaluating t, which moves the whole taper, and with it the drop stations, by delta along the surface.
using WallThicknessSampler = std::function<std::vector<WallThicknessSample>(const Points &points, const std::vector<Vec2d> &normals)>;

struct WallBandParams
{
    // Largest distance between two contour samples in mm. Use at most w / 4, so the band's inner
    // edge follows the thickness closely enough for Arachne to place the drops where t says.
    double sample_spacing { 0.1 };
    // Thinnest wall in mm the band may have, set from the region's min_bead_width and
    // min_feature_size. Where t is below it, t is taken as 0: no walls there, which is where a taper
    // to no walls ends.
    double min_band_width { 0. };
    // A thickness within this many mm of its sample's base counts as the base.
    double thickness_tolerance { 0.001 };
    // Where the region inside the band is narrower than this (mm), it goes to the band; 0 for nowhere.
    double narrow_width { 0. };
    // Such a region that narrows to a tip at this angle (degrees) or more keeps the tip, as Arachne only fits beads into
    // wedges narrower than its transition angle.
    double transition_angle { 10. };

    // Samples every w / 4 for bead width w (mm). Arachne widens its walls or adds one, rather than leave infill inside
    // them, until the gap holds a bead but for 0.01mm, see LimitedBeadingStrategy.
    static WallBandParams for_bead_width(double bead_width, double min_band_width)
    {
        WallBandParams out;
        out.sample_spacing = bead_width / 4.;
        out.min_band_width = min_band_width;
        out.narrow_width   = std::max(0., bead_width - 0.01);
        return out;
    }
};

struct WallBand
{
    // The band. Where the island is narrower than 2t, or wider by too little to be filled with infill, it is
    // the whole island there, as with today's thin features. It is empty where t = 0, and may be empty
    // altogether. Its outer edge is the island's contour, simplified by SCALED_EPSILON.
    ExPolygons band;
    // The island minus the band, before the infill/wall overlap is applied. Where t = 0 it reaches
    // the island's contour.
    ExPolygons inner;
};

// Builds the wall band of one island. The island is simplified by SCALED_EPSILON, its contour and
// holes are resampled so that consecutive vertices are at most params.sample_spacing apart, and t
// is looked up at every vertex. `inner` is the island offset inward by t per vertex with
// variable_offset_inner_ex(), as elephant foot compensation does, without pieces too small or too narrow
// to fill, except beside a contour without walls; the band is the island minus `inner`. Returns no band
// when t is its sample's base at every sample, so the caller can take the stock wall path unchanged.
std::optional<WallBand> build_wall_band(const ExPolygon &island, const WallThicknessSampler &thickness, const WallBandParams &params);

// A case of volumes that cut the walls a modifier tapers, around which the walls are not tapered: negative volumes, or else
// modifiers with walls of their own.
struct WallTaperCut
{
    const ModelVolume *modifier;
    bool               negative;

    bool operator<(const WallTaperCut &rhs) const { return std::tie(modifier, negative) < std::tie(rhs.modifier, rhs.negative); }
};

// The thickness field of the object, fed by every modifier whose region shares the walls of the region it modifies over a
// taper. nullptr if there is none, or none changes the wall count on the surface of a part. Adds the cuts within reach of the
// tapers to `cuts` if given.
std::shared_ptr<const WallThicknessField> build_wall_thickness_field(const PrintObject &object, std::set<WallTaperCut> *cuts = nullptr);

// The Arachne transition angle for a band whose taper is at most atan(1 / min_taper_ratio) steep: the configured
// angle, raised 5 degrees above the taper's, and capped at the option's maximum.
float wall_band_transition_angle(float configured_angle, double min_taper_ratio);

// What process_arachne() runs Arachne::WallToolPaths with for an island that has a band.
struct WallBandPaths
{
    // The band, in place of the island.
    Polygons                     outline;
    // 0-based wall count: the band's thickest walls plus one, so the count never cuts the band short; 0 with `one_wall`.
    int                          loop_number { 0 };
    // The island's parameters with the transition angle raised above the taper's and the distribution count
    // at 1, so that walls drop one at a time along the taper and only the middle bead flexes.
    Arachne::WallToolPathsParams params;
    // The island minus the band, in place of the inner contour of the walls.
    ExPolygons                   infill_contour;
};

// The band of one island of the generator's layer, `island` being the island as offset for the outer wall. None
// if the generator has no thickness field, the field leaves the island at its base thickness, or Only one wall on
// first layer applies. With `one_wall`, for only one wall on the topmost layer, the band is at most one wall thick, so
// that there is one only where the taper takes away the last wall or brings it back.
std::optional<WallBandPaths> wall_band_paths(const PerimeterGenerator &generator, const ExPolygons &island,
                                             const Arachne::WallToolPathsParams &params, bool one_wall);

// Renumbers the walls Arachne laid in a band by their depth from the outer wall, as stock walls are numbered, and
// groups `perimeters` by the new insets, so that its size is the wall count. Arachne numbers the band's walls from
// both of its edges: the bead along its inner edge comes out as a second outer wall, and the count as about half.
// A wall's depth is the number of walls between it and the outline of `island`, the island the band was built on;
// `spacing` is the inner wall spacing. A wall whose depth changes along it, as on the taper, is split where it does.
// A closed wall runs as the contour or the hole it follows, which the band's inner edge turns around.
void number_wall_band_insets(std::vector<Arachne::VariableWidthLines> &perimeters, const ExPolygons &island, coord_t spacing);

} // namespace Slic3r
