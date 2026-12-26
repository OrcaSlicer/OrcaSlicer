#ifndef slic3r_ExtraBridgeLayer_hpp_
#define slic3r_ExtraBridgeLayer_hpp_

#include "Polygon.hpp"
#include "Surface.hpp"

namespace Slic3r {

// ORCA: the second bridge layer of one region. Takes the surfaces of the layer above a bridge layer
// and the bridges below it (stBottomBridge, as polygons), and splits each stInternal surface into the
// part over a bridge, at least offset_distance wide and not next to that layer's stTop
// (stInternalAfterExternalBridge), and the rest (stInternal). Other surfaces are kept as they are.
// Each surface is clipped only with the bridges and top surfaces near it, so a layer of thousands of
// islands does not take thousands of Clipper calls over the whole layer.
Surfaces split_second_bridge_layer(Surfaces &&surfaces_above, const Polygons &bridges_below, float offset_distance);

} // namespace Slic3r

#endif // slic3r_ExtraBridgeLayer_hpp_
