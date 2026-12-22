#ifndef slic3r_FillConcentric_hpp_
#define slic3r_FillConcentric_hpp_

#include "libslic3r/AABBTreeLines.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Point.hpp"
#include "FillBase.hpp"
#include <utility>
#include <vector>
#include "libslic3r/Arachne/utils/ExtrusionLine.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r {

class FillConcentric : public Fill
{
public:
    ~FillConcentric() override = default;
    bool is_self_crossing() override { return false; }

protected:
    Fill* clone() const override { return new FillConcentric(*this); };
	void _fill_surface_single(
	    const FillParams                &params, 
	    unsigned int                     thickness_layers,
	    const std::pair<float, Point>   &direction, 
	    ExPolygon     		             expolygon,
	    Polylines                       &polylines_out) override;

	void _fill_surface_single(const FillParams& params,
		unsigned int                   thickness_layers,
		const std::pair<float, Point>& direction,
		ExPolygon                      expolygon,
		ThickPolylines& thick_polylines_out) override;

    bool no_sort() const override { return true; }
};

// Orca: concentric loops of the outer contour alone, interrupted by the holes.
class FillContourConcentric : public FillConcentric
{
public:
    ~FillContourConcentric() override = default;
    Polylines      fill_surface(const Surface *surface, const FillParams &params) override;
    ThickPolylines fill_surface_arachne(const Surface *surface, const FillParams &params) override;

protected:
    Fill* clone() const override { return new FillContourConcentric(*this); };

private:
    ThickPolylines cut_at_holes(ThickPolylines &&loops, const ExPolygon &region, SurfaceFillOrder fill_order) const;
};

// Orca: the outline concentric loops step in from, squared and without notches, and their spacing fitted to it (docs/HLSD/concentric-fill.md).
ExPolygons concentric_outline(const ExPolygons &surface, coord_t width);
coord_t    concentric_spacing(const ExPolygons &outline, coord_t spacing);
// Orca: the loops of a solid surface by inset, Arachne's where no others fit it better. The density sets how far apart they
// are, not how wide.
std::vector<Arachne::VariableWidthLines> concentric_walls(const ExPolygon &surface, coord_t spacing, const PrintConfig &config, double layer_height, double density = 1.);

// Orca: where to start the loops of an external bridge, so that none starts in the air beside its open side.
class BridgeLoopStart
{
public:
    BridgeLoopStart(const ExPolygon &surface, const FillParams &params, coord_t spacing);
    // Index of the point nearest to the given one among those closest to the support, or of the nearest point of all.
    int operator()(const Points &loop, const Point &nearest_to) const;

private:
    AABBTreeLines::LinesDistancer<Line> m_support;
    double                              m_tolerance;
};

} // namespace Slic3r

#endif // slic3r_FillConcentric_hpp_
