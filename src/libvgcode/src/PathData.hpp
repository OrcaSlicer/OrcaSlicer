#pragma once

// Layer-resident path tables follow Snapmaker Orca's PathLayerStack design
// (Snapmaker/OrcaSlicer v2.4.1, AGPL-3.0-or-later). Original analytical vertices
// remain owned by ViewerImpl; only display endpoints are retained here.
#include "OpaqueSegments.hpp"
#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace libvgcode {

struct PathLayerData
{
    uint32_t layer_id{};
    std::vector<uint32_t> sources;
    std::vector<SegmentSpan> opaque_spans;
    std::vector<SegmentSpan> translucent_spans;
    // Local start/end nodes, previous start and next end. UINT_MAX means no joint.
    std::vector<std::array<uint32_t, 4>> steps;
    std::vector<uint32_t> markers;
};

struct PathNodeMap
{
    std::vector<uint32_t> sources;
    std::vector<uint32_t> rows;
};

inline PathNodeMap compact_path_nodes(const PathLayerData& layer, const std::vector<PathVertex>& vertices,
                                      const std::vector<ColorWithAlpha>& colors)
{
    // The adapter repeats a point when a setting changes. A repeated start
    // needs no second GPU node when its color agrees: each prism reads the
    // cross-section of its end node. Endpoints and markers keep their own data.
    std::vector<bool> needs_own_node(layer.sources.size(), false);
    for (const auto& step : layer.steps) needs_own_node[step[1]] = true;
    for (uint32_t node : layer.markers) needs_own_node[node] = true;
    PathNodeMap map;
    map.sources.reserve(layer.sources.size());
    map.rows.reserve(layer.sources.size());
    for (size_t i = 0; i < layer.sources.size(); ++i) {
        const uint32_t source = layer.sources[i];
        const bool duplicate_start = i > 0 && !needs_own_node[i] &&
            vertices[source].position == vertices[layer.sources[i - 1]].position &&
            vertices[source].type == vertices[layer.sources[i - 1]].type && colors[source] == colors[layer.sources[i - 1]];
        if (!duplicate_start) map.sources.push_back(source);
        map.rows.push_back(static_cast<uint32_t>(map.sources.size() - 1));
    }
    return map;
}

inline std::vector<PathLayerData> build_path_layers(const std::vector<PathVertex>& vertices,
    const std::vector<ColorWithAlpha>& colors, const std::vector<uint32_t>& segments,
    const std::vector<uint32_t>& markers)
{
    std::map<uint32_t, std::vector<uint32_t>> by_layer;
    std::map<uint32_t, std::vector<uint32_t>> markers_by_layer;
    for (uint32_t id : segments)
        by_layer[vertices[id].layer_id].push_back(id);
    for (uint32_t id : markers) {
        by_layer[vertices[id].layer_id];
        markers_by_layer[vertices[id].layer_id].push_back(id);
    }

    std::vector<PathLayerData> layers;
    for (const auto& entry : by_layer) {
        PathLayerData layer;
        layer.layer_id = entry.first;
        std::vector<SegmentSpan> spans;
        for (uint32_t id : entry.second) {
            // Actual Speed inserts width/height interpolation within a G-code
            // move. A displayed prism uses the ending move's cross-section,
            // as Snapmaker does; diagnostic color changes still split it.
            if (!spans.empty() && can_extend_opaque_segment(vertices, colors, spans.back(), id, false, true))
                spans.back()[1] = id + 1;
            else
                spans.push_back({ id, id + 1 });
        }
        for (const SegmentSpan& span : spans) {
            layer.sources.push_back(span[0]);
            layer.sources.push_back(span[1]);
        }
        for (uint32_t id : markers_by_layer[entry.first])
            layer.sources.push_back(id);
        std::sort(layer.sources.begin(), layer.sources.end());
        layer.sources.erase(std::unique(layer.sources.begin(), layer.sources.end()), layer.sources.end());
        const auto node = [&layer](uint32_t source) {
            return static_cast<uint32_t>(std::lower_bound(layer.sources.begin(), layer.sources.end(), source) - layer.sources.begin());
        };
        std::vector<std::array<uint32_t, 4>> translucent;
        constexpr uint32_t none = std::numeric_limits<uint32_t>::max();
        for (size_t i = 0; i < spans.size(); ++i) {
            const auto& span = spans[i];
            const auto connected = [&vertices](uint32_t a, uint32_t b) {
                return a == b || (a + 1 == b && vertices[a].position == vertices[b].position && vertices[a].type == vertices[b].type);
            };
            const bool has_prev = i > 0 && connected(spans[i - 1][1], span[0]);
            const bool has_next = i + 1 < spans.size() && connected(span[1], spans[i + 1][0]);
            const std::array<uint32_t, 4> step{ node(span[0]), node(span[1]),
                has_prev ? node(spans[i - 1][0]) : none, has_next ? node(spans[i + 1][1]) : none };
            if (colors[span[0]][3] == 255) {
                layer.opaque_spans.push_back(span);
                layer.steps.push_back(step);
            } else {
                layer.translucent_spans.push_back(span);
                translucent.push_back(step);
            }
        }
        layer.steps.insert(layer.steps.end(), translucent.begin(), translucent.end());
        for (uint32_t id : markers_by_layer[entry.first])
            layer.markers.push_back(node(id));
        layers.push_back(std::move(layer));
    }
    return layers;
}

} // namespace libvgcode
