#pragma once

#include <vector>

#include "../libslic3r.h"
#include "../Point.hpp"
#include "../Polygon.hpp"

namespace Slic3r::SupportGridInternal {

using Grid = std::vector<unsigned char>;

Grid dilate_trimming_region(const Grid &trimming, const Vec2i32 &grid_size);
void seed_fill_block(Grid &grid, Vec2i32 grid_size, const Grid &trimming, const Vec2i32 &grid_blocks, int oversampling);
Polygons contours_simplified(const Vec2i32 &grid_size, double pixel_size, Point left_bottom,
                            const Grid &grid, coord_t offset, bool fill_holes);

} // namespace Slic3r::SupportGridInternal
