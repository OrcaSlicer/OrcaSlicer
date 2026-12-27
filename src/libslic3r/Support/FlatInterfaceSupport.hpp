#ifndef slic3r_FlatInterfaceSupport_hpp_
#define slic3r_FlatInterfaceSupport_hpp_

#include "../libslic3r.h"
#include "../Polygon.hpp"
#include "../Point.hpp"

#include <cstddef>
#include <utility>
#include <vector>

namespace Slic3r {

class PrintObject;

// One horizontal (bed-parallel) downward-facing model surface that is allowed to
// participate in the support top interface speed split. The patch is a connected
// set of coplanar triangles of the transformed object mesh, so sloped and curved
// undersides never produce a patch and always keep the plain interface speed.
struct FlatContactPatch {
    // Plane height of the model underside, unscaled, object frame (the same frame
    // the slices and support polygons live in).
    coordf_t z = 0.;
    // Patch outline, scaled coordinates.
    Polygons footprint;
    // Footprint area in scaled^2.
    double area = 0.;
};

// Registry of the horizontal underside patches of a PrintObject.
class FlatContactPatches
{
public:
    // Collected from the volumes of the object using trafo_centered() * volume matrix,
    // so rotation / scaling of the model is applied before the horizontal test.
    static FlatContactPatches collect(const PrintObject &object);

    bool empty() const { return m_patches.empty(); }

    // Split polygons of a contact layer into the flat sourced part and the rest.
    // A connected component of src is flat sourced if at least flat_min_overlap_ratio
    // of its area is covered by footprints of patches whose plane lies inside
    // [z_low, z_high] - the window of model undersides this layer may have been
    // generated from. Everything else falls back conservatively.
    void split_flat(const Polygons &src, coordf_t z_low, coordf_t z_high,
                    Polygons *flat, Polygons *rest) const;

    // Attribute polygons already known to be flat sourced to individual patches,
    // split by footprint overlap per connected component. The part of a flat component
    // that lies within margin_scaled of the dominant patch footprint (support margin)
    // is attributed as well; everything further away stays at the plain interface
    // speed, so a sloped overhang merging into the same component keeps its fallback.
    void attribute_per_patch(const Polygons &flat_src, coordf_t z_low, coordf_t z_high,
                             std::vector<std::pair<size_t, Polygons>> *out,
                             double margin_scaled = 0.) const;

    const std::vector<FlatContactPatch> &patches() const { return m_patches; }

private:
    // Footprints of the patches inside the z window, unioned.
    Polygons footprint_union(coordf_t z_low, coordf_t z_high) const;

    std::vector<FlatContactPatch> m_patches;
};

// Whether the support top interface speed split is enabled and worth running for
// the object: the switch is on, top interface layers are configured, and the three
// split speeds are not all equal to the effective support interface speed (with
// equal speeds the split is a no-op, so the whole analysis is skipped).
bool top_interface_speed_split_active(const PrintObject &object);

} // namespace Slic3r

#endif // slic3r_FlatInterfaceSupport_hpp_
