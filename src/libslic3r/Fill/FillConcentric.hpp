#ifndef slic3r_FillConcentric_hpp_
#define slic3r_FillConcentric_hpp_

#include "libslic3r/ExPolygon.hpp"
#include "FillBase.hpp"
#include <utility>
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r { class Point; }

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
ExPolygons concentric_outline(const ExPolygons &surface, coord_t width, coord_t &spacing);
// Orca: the loops of a solid surface with one hole, all the way round it and as wide as they are apart, or none.
ThickPolylines ring_loops(const ExPolygon &surface, coord_t spacing, coord_t nozzle);
// Orca: the loops of a solid surface, their spacing fitted to it, and the lines filling what they leave.
std::pair<Polygons, ThickPolylines> concentric_loops(const ExPolygon &surface, coord_t &spacing, coord_t nozzle);

} // namespace Slic3r

#endif // slic3r_FillConcentric_hpp_
