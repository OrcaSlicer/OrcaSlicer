#pragma once

#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace libvgcode {

using SegmentSpan = std::array<uint32_t, 2>;

// Half-open span range intersecting the requested inclusive vertex endpoints.
inline std::array<size_t, 2> opaque_segment_range(const std::vector<SegmentSpan>& spans, uint32_t min, uint32_t max)
{
    const auto first = std::upper_bound(spans.begin(), spans.end(), min,
        [](uint32_t id, const SegmentSpan& span) { return id < span[1]; });
    const auto last = min >= max ? first : std::lower_bound(first, spans.end(), max,
        [](const SegmentSpan& span, uint32_t id) { return span[0] < id; });
    return { static_cast<size_t>(first - spans.begin()), static_cast<size_t>(last - first) };
}

// Join straight subdivisions of one G-code move with constant display color.
// The layer renderer can use the original move's ending cross-section instead
// of the diagnostic samples' interpolated dimensions. Other callers retain the
// original cross-section guard. Original vertices remain available for inspection.
inline bool can_extend_opaque_segment(const std::vector<PathVertex>& vertices,
                                      const std::vector<ColorWithAlpha>& colors,
                                      const SegmentSpan& span, uint32_t next, bool opaque_only = true,
                                      bool original_move_geometry = false)
{
    const PathVertex& a = vertices[span[0]];
    const PathVertex& b = vertices[span[1]];
    const PathVertex& c = vertices[next];
    const PathVertex& d = vertices[next + 1];
    if (span[1] != next || a.type != EMoveType::Extrude || c.type != a.type || d.type != a.type ||
        b.gcode_id != d.gcode_id || a.layer_id != c.layer_id || a.layer_id != d.layer_id || a.role != c.role || a.role != d.role ||
        a.extruder_id != c.extruder_id || a.extruder_id != d.extruder_id ||
        ((!original_move_geometry || b.gcode_id == 0) &&
            (a.width != c.width || a.width != d.width || a.height != c.height || a.height != d.height)) ||
        (opaque_only && colors[span[0]][3] != 255) || colors[span[0]] != colors[next] || colors[span[0]] != colors[next + 1])
        return false;

    std::array<double, 3> line{};
    double length2 = 0.0;
    for (size_t axis = 0; axis < 3; ++axis) {
        line[axis] = double(d.position[axis]) - a.position[axis];
        length2 += line[axis] * line[axis];
    }
    if (length2 == 0.0)
        return false;
    // Recheck all intermediate points against the new chord: checking only the
    // last point could gradually straighten a finely subdivided arc.
    for (size_t id = span[0] + 1; id <= next; ++id) {
        double along = 0.0, offset2 = 0.0;
        for (size_t axis = 0; axis < 3; ++axis) {
            const double offset = double(vertices[id].position[axis]) - a.position[axis];
            along += line[axis] * offset;
            offset2 += offset * offset;
        }
        // Allow only float-rounding differences (0.0001 mm from the chord).
        if (along < 0.0 || along > length2 || offset2 - along * along / length2 > 1e-8)
            return false;
    }
    return true;
}

inline std::vector<SegmentSpan> opaque_segment_spans(const std::vector<PathVertex>& vertices,
                                                    const std::vector<ColorWithAlpha>& colors,
                                                    const std::vector<uint32_t>& enabled_segments)
{
    std::vector<SegmentSpan> spans;
    for (uint32_t id : enabled_segments) {
        if (!spans.empty() && can_extend_opaque_segment(vertices, colors, spans.back(), id))
            spans.back()[1] = id + 1;
        else
            spans.push_back({ id, id + 1 });
    }
    return spans;
}

} // namespace libvgcode
