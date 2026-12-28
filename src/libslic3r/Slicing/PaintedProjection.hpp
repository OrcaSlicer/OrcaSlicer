#ifndef slic3r_PaintedProjection_hpp_
#define slic3r_PaintedProjection_hpp_

#include "Line.hpp"
#include "Polygon.hpp"
#include "libslic3r/ExPolygon.hpp"
#include <cstddef>
#include <vector>

namespace Slic3r {

struct PaintedLine
{
    size_t contour_idx;
    size_t line_idx;
    Line   projected_line;
    int    color;
};

// The inclusive range [start_idx, end_idx] contains spans sorted by start position on one directed contour edge.
std::vector<PaintedLine> filter_painted_lines(const Line&                     line_to_process,
                                              size_t                          start_idx,
                                              size_t                          end_idx,
                                              const std::vector<PaintedLine>& painted_lines);

bool       painted_projection_uses_x_scan(const ExPolygons& merged);
ExPolygons open_painted_projection(const Polygons& projection, float radius);

} // namespace Slic3r

#endif
