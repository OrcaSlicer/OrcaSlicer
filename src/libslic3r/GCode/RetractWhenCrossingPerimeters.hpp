#ifndef slic3r_RetractWhenCrossingPerimeters_hpp_
#define slic3r_RetractWhenCrossingPerimeters_hpp_

#include <vector>

#include "../AABBTreeIndirect.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r {

// Forward declarations.
class ExPolygon;
class Layer;
class Polyline;
class SupportLayer;

class RetractWhenCrossingPerimeters
{
public:
    bool    travel_inside_internal_regions(const Layer &layer, const Polyline &travel);
    // Whether the travel runs inside a support island of the layer, or inside a base area of a tree support, which
    // lightning infill may fill.
    bool    travel_inside_support_islands(const SupportLayer &layer, const Polyline &travel);

private:
    // Last object layer visited, for which a cache of internal islands was created.
    const Layer                        *m_layer { nullptr };
    // Internal islands only, referencing data owned by m_layer->regions()->surfaces().
    std::vector<const ExPolygon*>       m_internal_islands;
    // Search structure over internal islands.
    using AABBTree = AABBTreeIndirect::Tree<2, coord_t>;
    AABBTree                            m_aabbtree_internal_islands;

    // An island with the boxes of its outlines: that of a wide support has thousands of holes and points, and few of
    // them lie near a travel.
    struct SupportIsland
    {
        const ExPolygon         *expolygon;
        // Of the contour, grown by SCALED_EPSILON.
        BoundingBox              box;
        std::vector<BoundingBox> holes;
    };
    // Last support layer visited, for which the islands were collected, referencing data owned by it.
    const SupportLayer                 *m_support_layer { nullptr };
    std::vector<SupportIsland>          m_support_islands;
};

} // namespace Slic3r

#endif // slic3r_RetractWhenCrossingPerimeters_hpp_
