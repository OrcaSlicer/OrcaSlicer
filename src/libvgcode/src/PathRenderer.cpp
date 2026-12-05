// Adapted from Snapmaker Orca v2.4.1 PathRenderer/BufferTexture (AGPL-3.0-or-later).
// Snapmaker's indexed diamond prism and per-layer resident table approach are
// retained; endpoints map to Porca's original samples and existing color tables.
#include "PathRenderer.hpp"
#include "OpenGLUtils.hpp"
#include "OpaqueSegments.hpp"
#include "OptionTemplate.hpp"
#include "PathData.hpp"
#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace libvgcode {
namespace {
constexpr size_t PATHS_PER_INSTANCE = 256;
Vec4 position_of(const PathVertex& v)
{
    return { v.position[0], v.position[1], v.position[2], float(v.layer_id) };
}
Vec4 dimensions_of(const PathVertex& v, float travel, float wipe)
{
    const float radius = v.type == EMoveType::Travel ? travel : v.type == EMoveType::Wipe ? wipe : 0.0f;
    return { radius > 0.0f ? radius : v.height, radius > 0.0f ? radius : v.width, v.type == EMoveType::Extrude ? 0.5f * v.height : 0.0f,
             v.type == EMoveType::Wipe ? 0.05f : v.type != EMoveType::Extrude && v.type != EMoveType::Travel ? 0.1f : 0.0f };
}
}

void PathRenderer::Buffer::upload(const void* data, size_t size, unsigned int format)
{
    if (size == 0) return;
    glsafe(glGenBuffers(1, &buffer));
    glsafe(glBindBuffer(GL_TEXTURE_BUFFER, buffer));
    glsafe(glBufferData(GL_TEXTURE_BUFFER, size, data, GL_STATIC_DRAW));
    glsafe(glGenTextures(1, &texture));
    glsafe(glBindTexture(GL_TEXTURE_BUFFER, texture));
    glsafe(glTexBuffer(GL_TEXTURE_BUFFER, format, buffer));
    glsafe(glBindBuffer(GL_TEXTURE_BUFFER, 0));
    bytes = size;
}
void PathRenderer::Buffer::bind(unsigned int unit) const
{
    glsafe(glActiveTexture(GL_TEXTURE0 + unit));
    glsafe(glBindTexture(GL_TEXTURE_BUFFER, texture));
}
void PathRenderer::Buffer::reset()
{
    if (texture != 0) glsafe(glDeleteTextures(1, &texture));
    if (buffer != 0) glsafe(glDeleteBuffers(1, &buffer));
    texture = buffer = 0;
    bytes = 0;
}

void PathRenderer::init_mesh()
{
    if (m_vao != 0) return;
    // Snapmaker's start/end diamonds, caps and previous-joint fill.
    constexpr uint16_t prism[] = {
        0,2,1, 0,3,2, 0,1,5, 0,5,4, 1,2,6, 1,6,5,
        2,3,7, 2,7,6, 3,0,4, 3,4,7, 4,5,6, 4,6,7,
        0,3,8, 8,3,2, 0,9,1, 1,9,2
    };
    std::array<uint16_t, 48 * PATHS_PER_INSTANCE> indices{};
    for (size_t i = 0; i < indices.size(); ++i)
        indices[i] = static_cast<uint16_t>(10 * (i / 48) + prism[i % 48]);
    int vao = 0;
    glsafe(glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao));
    glsafe(glGenVertexArrays(1, &m_vao));
    glsafe(glBindVertexArray(m_vao));
    glsafe(glGenBuffers(1, &m_indices));
    glsafe(glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_indices));
    glsafe(glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices.data(), GL_STATIC_DRAW));
    glsafe(glBindVertexArray(vao));
}

void PathRenderer::load(std::vector<PathLayerData>&& layers, const std::vector<PathVertex>& vertices,
                        const std::vector<ColorWithAlpha>& colors, float travel, float wipe)
{
    reset();
    init_mesh();
    int active = 0, bound = 0;
    glsafe(glGetIntegerv(GL_ACTIVE_TEXTURE, &active));
    glsafe(glGetIntegerv(GL_TEXTURE_BINDING_BUFFER, &bound));
    size_t nodes = 0, opaque = 0, steps_count = 0, markers_count = 0;
    for (const auto& layer : layers) {
        nodes += layer.sources.size();
        opaque += layer.opaque_spans.size();
        steps_count += layer.steps.size();
        markers_count += layer.markers.size();
    }
    std::vector<Vec4> positions, dimensions;
    std::vector<ColorWithAlpha> palette;
    std::vector<std::array<uint32_t, 4>> steps(steps_count);
    std::vector<uint32_t> markers;
    positions.reserve(nodes);
    dimensions.reserve(nodes);
    palette.reserve(nodes);
    markers.reserve(markers_count);
    size_t opaque_at = 0, translucent_at = opaque;
    for (auto& data : layers) {
        Layer layer;
        layer.data = std::move(data);
        auto nodes = compact_path_nodes(layer.data, vertices, colors);
        layer.node_offset = positions.size();
        layer.opaque_offset = opaque_at;
        layer.translucent_offset = translucent_at;
        layer.marker_offset = markers.size();
        for (uint32_t source : nodes.sources) {
            positions.push_back(position_of(vertices[source]));
            dimensions.push_back(dimensions_of(vertices[source], travel, wipe));
            palette.push_back(colors[source]);
        }
        for (uint32_t row : nodes.rows)
            layer.node_indices.push_back(static_cast<uint32_t>(layer.node_offset) + row);
        for (size_t i = 0; i < layer.data.steps.size(); ++i) {
            auto step = layer.data.steps[i];
            for (auto& node : step)
                if (node != std::numeric_limits<uint32_t>::max()) node = layer.node_indices[node];
            steps[i < layer.data.opaque_spans.size() ? opaque_at++ : translucent_at++] = step;
        }
        for (uint32_t node : layer.data.markers)
            markers.push_back(layer.node_indices[node]);
        // The step records are now resident; CPU selection needs only the source spans.
        std::vector<std::array<uint32_t, 4>>().swap(layer.data.steps);
        m_layers.push_back(std::move(layer));
    }
    m_tables[0].upload(positions.data(), positions.size() * sizeof(Vec4), GL_RGBA32F);
    m_tables[1].upload(dimensions.data(), dimensions.size() * sizeof(Vec4), GL_RGBA32F);
    m_tables[2].upload(palette.data(), palette.size() * sizeof(ColorWithAlpha), GL_RGBA8);
    m_tables[3].upload(steps.data(), steps.size() * sizeof(steps[0]), GL_RGBA32UI);
    m_tables[4].upload(markers.data(), markers.size() * sizeof(uint32_t), GL_R32UI);
    glsafe(glBindTexture(GL_TEXTURE_BUFFER, bound));
    glsafe(glActiveTexture(active));
}

void PathRenderer::render(unsigned int shader, const std::vector<PathVertex>& vertices, const Interval& range,
                          bool reverse, bool translucent, bool casters, OptionTemplate* markers)
{
    struct DrawRange {
        size_t first, count;
        int lower_node, upper_node;
        uint32_t lower_source, upper_source;
    };
    std::vector<DrawRange> draws;
    const auto append = [&draws](DrawRange draw) {
        if (draw.count == 0) return;
        if (!draws.empty() && draws.back().first + draws.back().count == draw.first) {
            draws.back().count += draw.count;
            draws.back().upper_node = draw.upper_node;
            draws.back().upper_source = draw.upper_source;
        } else draws.push_back(draw);
    };
    const auto gather = [&](bool transparent) {
        for (const Layer& layer : m_layers) {
            const auto& data = layer.data;
            if (data.sources.empty() || data.sources.front() > range[1] || data.sources.back() < range[0]) continue;
            if (markers != nullptr) {
                const auto first = std::lower_bound(data.markers.begin(), data.markers.end(), range[0],
                    [&](uint32_t node, size_t source) { return data.sources[node] < source; });
                const auto last = std::lower_bound(first, data.markers.end(), range[1],
                    [&](uint32_t node, size_t source) { return data.sources[node] < source; });
                append({ layer.marker_offset + size_t(first - data.markers.begin()), size_t(last - first), -1, -1, 0, 0 });
                continue;
            }
            const auto& spans = transparent ? data.translucent_spans : data.opaque_spans;
            const auto selected = opaque_segment_range(spans, static_cast<uint32_t>(range[0]), static_cast<uint32_t>(range[1]));
            if (selected[1] == 0) continue;
            const auto& first = spans[selected[0]];
            const auto& last = spans[selected[0] + selected[1] - 1];
            const uint32_t a = std::max(first[0], static_cast<uint32_t>(range[0]));
            const uint32_t b = std::min(last[1], static_cast<uint32_t>(range[1]));
            const auto node_at = [&](uint32_t source) {
                return int(layer.node_indices[size_t(std::lower_bound(data.sources.begin(), data.sources.end(), source) - data.sources.begin())]);
            };
            const int lower = a > first[0] ? node_at(first[0]) : -1;
            const int upper = b < last[1] ? node_at(last[1]) : -1;
            append({ (transparent ? layer.translucent_offset : layer.opaque_offset) + selected[0], selected[1], lower, upper, a, b });
        }
    };
    if (markers != nullptr || !translucent || casters) gather(false);
    if (markers == nullptr && (translucent || casters)) gather(true);
    if (draws.empty()) return;

    int vao = 0, kept = -1;
    glsafe(glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao));
    const int kept_uniform = glGetUniformLocation(shader, "kept_vertex");
    const int first_uniform = glGetUniformLocation(shader, "first_instance");
    const int count_uniform = glGetUniformLocation(shader, "instances_count");
    glsafe(glUniform1i(glGetUniformLocation(shader, "segments_per_instance"), static_cast<int>(PATHS_PER_INSTANCE)));
    const int boundary_uniform = glGetUniformLocation(shader, "boundary_nodes");
    const std::array<int, 2> boundary_values{
        glGetUniformLocation(shader, "boundary_position_a"), glGetUniformLocation(shader, "boundary_position_b") };
    if (kept_uniform >= 0) {
        glsafe(glGetUniformiv(shader, kept_uniform, &kept));
        int local = -1;
        if (kept >= 0) for (const auto& layer : m_layers) {
            const auto& sources = layer.data.sources;
            const auto node = std::lower_bound(sources.begin(), sources.end(), static_cast<uint32_t>(kept));
            if (node != sources.end() && *node == static_cast<uint32_t>(kept)) {
                local = int(layer.node_indices[size_t(node - sources.begin())]);
                break;
            }
        }
        glsafe(glUniform1i(kept_uniform, local));
    }
    glsafe(glBindVertexArray(m_vao));
    for (unsigned int i = 0; i < 3; ++i) m_tables[i].bind(i);
    m_tables[markers != nullptr ? 4 : 3].bind(3);
    const auto draw = [&](const DrawRange& selected) {
        glsafe(glUniform1i(first_uniform, static_cast<int>(selected.first)));
        if (markers != nullptr) {
            markers->render(selected.count);
            return;
        }
        glsafe(glUniform1i(count_uniform, static_cast<int>(selected.count)));
        glsafe(glUniform2i(boundary_uniform, selected.lower_node, selected.upper_node));
        if (selected.lower_node >= 0) {
            const Vec4 p = position_of(vertices[selected.lower_source]);
            glsafe(glUniform4fv(boundary_values[0], 1, p.data()));
        }
        if (selected.upper_node >= 0) {
            const Vec4 p = position_of(vertices[selected.upper_source]);
            glsafe(glUniform4fv(boundary_values[1], 1, p.data()));
        }
        glsafe(glDrawElementsInstanced(GL_TRIANGLES, 48 * PATHS_PER_INSTANCE, GL_UNSIGNED_SHORT, nullptr,
                                      static_cast<int>((selected.count + PATHS_PER_INSTANCE - 1) / PATHS_PER_INSTANCE)));
    };
    if (reverse) for (auto it = draws.rbegin(); it != draws.rend(); ++it) draw(*it);
    else for (const auto& selected : draws) draw(selected);
    if (kept_uniform >= 0) glsafe(glUniform1i(kept_uniform, kept));
    glsafe(glBindVertexArray(vao));
}

void PathRenderer::reset()
{
    for (auto& table : m_tables) table.reset();
    std::vector<Layer>().swap(m_layers);
}
void PathRenderer::shutdown()
{
    reset();
    if (m_indices != 0) glsafe(glDeleteBuffers(1, &m_indices));
    if (m_vao != 0) glsafe(glDeleteVertexArrays(1, &m_vao));
    m_indices = m_vao = 0;
}
size_t PathRenderer::gpu_bytes() const
{
    size_t bytes = m_indices == 0 ? 0 : 48 * PATHS_PER_INSTANCE * sizeof(uint16_t);
    for (const auto& table : m_tables) bytes += table.bytes;
    return bytes;
}
size_t PathRenderer::cpu_bytes() const
{
    size_t bytes = m_layers.capacity() * sizeof(Layer);
    for (const auto& layer : m_layers) {
        const auto& d = layer.data;
        bytes += layer.node_indices.capacity() * sizeof(uint32_t);
        bytes += (d.sources.capacity() + d.markers.capacity()) * sizeof(uint32_t) + d.steps.capacity() * sizeof(d.steps[0]);
        bytes += (d.opaque_spans.capacity() + d.translucent_spans.capacity()) * sizeof(SegmentSpan);
    }
    return bytes;
}
size_t PathRenderer::segments_count() const
{
    size_t count = 0;
    for (const auto& layer : m_layers) count += layer.data.opaque_spans.size() + layer.data.translucent_spans.size();
    return count;
}
size_t PathRenderer::nodes_count() const
{
    return m_tables[0].bytes / sizeof(Vec4);
}
size_t PathRenderer::translucent_count(const Interval& range) const
{
    size_t count = 0;
    for (const auto& layer : m_layers) count += opaque_segment_range(layer.data.translucent_spans, range[0], range[1])[1];
    return count;
}
} // namespace libvgcode
