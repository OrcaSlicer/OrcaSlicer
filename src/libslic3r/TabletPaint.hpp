#pragma once

#include "TriangleSelector.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r::TabletPaint {
// Bounds apply to the entire session, not just one triangle or HTTP request.
inline constexpr size_t max_faces = 250000;
inline constexpr size_t max_nodes = 1000000;
inline constexpr size_t max_depth = 16;
inline constexpr size_t max_body = 16 * 1024 * 1024;

// One forward, nibble-encoded native subdivision tree per original facet.
std::vector<std::string> encode(const TriangleSelector::TriangleSplittingData& paint, size_t faces);
// Validate everything before constructing native paint. Throws invalid_argument on malformed input.
TriangleSelector::TriangleSplittingData decode(const std::vector<std::string>& trees, size_t faces,
                                               size_t colors, size_t& remaining_nodes);
} // namespace Slic3r::TabletPaint
