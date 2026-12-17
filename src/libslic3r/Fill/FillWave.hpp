#ifndef slic3r_FillWave_hpp_
#define slic3r_FillWave_hpp_

#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "FillBase.hpp"
#include <utility>
#include "libslic3r/Polyline.hpp"

namespace Slic3r { class Point; class Surface; }

namespace Slic3r {

// Orca: lines that spread like waves from where a bridge rests on the layer below, each one held by the one before it.
// Wave overhangs by Janis A. Andersons, on the arc overhangs of Steven McCulloch, who brought them to PrusaSlicer.
// Adapted from Dennis Klappe's port, github.com/dennisklappe/OrcaSlicer-WaveOverhangs. See docs/HLSD/wave-bridges.md.
class FillWave : public Fill
{
public:
    ~FillWave() override = default;
    bool is_self_crossing() override { return false; }
    void fill_surface_extrusion(const Surface *surface, const FillParams &params, ExtrusionEntitiesPtr &out) override;

    // Slices of the layer below.
    const ExPolygons *lower_slices{ nullptr };

protected:
    Fill* clone() const override { return new FillWave(*this); };
    void _fill_surface_single(
        const FillParams              &params,
        unsigned int                   thickness_layers,
        const std::pair<float, Point> &direction,
        ExPolygon                      expolygon,
        Polylines                     &polylines_out) override;

    bool no_sort() const override { return true; }
};

} // namespace Slic3r

#endif // slic3r_FillWave_hpp_
