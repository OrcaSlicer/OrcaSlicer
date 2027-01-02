#ifndef VGCODE_DISTANTCOLORS_HPP
#define VGCODE_DISTANTCOLORS_HPP

#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <tuple>
#include <vector>

namespace libvgcode {

//
// ORCA: the colors of a print whose filament alternates from layer to layer, as a mixed filament does, once
// the layers are too thin on screen to be told apart: each stretch takes the average of the layers
// above and below it. See docs/HLSD/distant-layers.md.
//
class DistantColors
{
public:
    // How many layers above and below a vertex are averaged. As many in a row in one filament are not part of a mix.
    static constexpr size_t REACH = 8;
    // How often the filament has to change over those layers, for a color change or two to stay sharp.
    static constexpr size_t MIN_CHANGES = 3;

    // One filament's share of a mix.
    struct Part
    {
        uint8_t extruder_id{ 0 };
        uint8_t color_id{ 0 };
        // in 1/SHARES
        uint8_t share{ 0 };
        bool operator<(const Part& other) const
        {
            return std::tie(extruder_id, color_id, share) < std::tie(other.extruder_id, other.color_id, other.share);
        }
    };
    static constexpr int SHARES = 64;
    using Mix = std::vector<Part>;

    // Finds the mix of every vertex. layer_up: see GCodeInputData::layer_up.
    void build(const std::vector<PathVertex>& vertices, const Vec3& layer_up = { 0.0f, 0.0f, 1.0f });
    void clear();
    bool empty() const { return m_mixes.empty(); }

    // The mix the vertex at the given index is part of, null where the filament does not alternate.
    const Mix* get_mix(size_t vertex_id) const;
    // The average of a mix, as the eye adds up its layers, given the color and the opacity of each of its parts.
    // It is for layers that keep the opacity of their own.
    static Color average(const Mix& mix, const std::function<ColorWithAlpha(const Part&)>& color_of);

    size_t size_in_bytes_cpu() const;

private:
    std::vector<Mix> m_mixes;
    // One per vertex, 1 based, 0 for none. Empty when there is no mix.
    std::vector<uint16_t> m_mix_ids;
};

} // namespace libvgcode

#endif // VGCODE_DISTANTCOLORS_HPP
