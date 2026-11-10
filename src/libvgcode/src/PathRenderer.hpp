#pragma once

#include "PathData.hpp"
#include "OptionTemplate.hpp"
#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace libvgcode {

// GPU-generated, layer-resident prisms, following Snapmaker Orca v2.4.1.
// Shader uniforms and Porca's color calculation remain owned by ViewerImpl.
class PathRenderer
{
public:
    PathRenderer() = default;
    ~PathRenderer() { shutdown(); }
    PathRenderer(const PathRenderer&) = delete;
    PathRenderer& operator=(const PathRenderer&) = delete;
    void load(std::vector<PathLayerData>&& layers, const std::vector<PathVertex>& vertices,
              const std::vector<ColorWithAlpha>& colors, float travels_radius, float wipes_radius);
    void reset();
    void shutdown();
    void render(unsigned int shader, const std::vector<PathVertex>& vertices, const Interval& range,
                bool reverse, bool translucent, bool shadow_casters, OptionTemplate* markers = nullptr);
    size_t gpu_bytes() const;
    size_t cpu_bytes() const;
    size_t segments_count() const;
    size_t nodes_count() const;
    size_t translucent_count(const Interval& range) const;

private:
    struct Buffer {
        unsigned int buffer{}, texture{};
        size_t bytes{};
        void upload(const void* data, size_t size, unsigned int format);
        void bind(unsigned int unit) const;
        void reset();
    };
    struct Layer {
        PathLayerData data;
        std::vector<uint32_t> node_indices;
        size_t node_offset{}, opaque_offset{}, translucent_offset{}, marker_offset{};
    };
    void init_mesh();
    std::vector<Layer> m_layers;
    std::array<Buffer, 5> m_tables;
    unsigned int m_vao{}, m_indices{};
};

} // namespace libvgcode
