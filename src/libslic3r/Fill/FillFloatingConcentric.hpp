#ifndef slic3r_FillFloatingConcentric_hpp_
#define slic3r_FillFloatingConcentric_hpp_

#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "FillBase.hpp"
#include <vector>

namespace Slic3r { class Surface; }

namespace Slic3r {

// Ported from Bambu Studio 2.9.2 (Fill/FillFloatingConcentric), used for rack printers only.
// A variable width polyline with a "floating" mark per point: the point hangs over the sparse infill
// of the layer below without resting on one of its lines.
struct FloatingThickPolyline : public ThickPolyline
{
    std::vector<bool> is_floating;
};
using FloatingThickPolylines = std::vector<FloatingThickPolyline>;

// Concentric fill of a narrow internal solid area that lies over sparse infill ("floating vertical shell").
// The loops start over a supported spot and the unsupported stretches are marked, so that the G-code
// export prints them at bridge speed.
class FillFloatingConcentric : public Fill
{
public:
    ~FillFloatingConcentric() override = default;
    void fill_surface_extrusion(const Surface *surface, const FillParams &params, ExtrusionEntitiesPtr &out) override;
    bool is_self_crossing() override { return false; }

    // Sparse infill areas of the layer below, shrunk by an epsilon.
    ExPolygons lower_layer_unsupport_areas;
    // Area covered by the sparse infill lines of the layer below.
    Polygons   lower_sparse_polys;

protected:
    Fill* clone() const override { return new FillFloatingConcentric(*this); };
    bool no_sort() const override { return true; }

    friend class Layer;
};

} // namespace Slic3r

#endif // slic3r_FillFloatingConcentric_hpp_
