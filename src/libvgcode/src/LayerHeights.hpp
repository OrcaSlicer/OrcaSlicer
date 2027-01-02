// ORCA: not part of upstream libvgcode
#ifndef VGCODE_LAYERHEIGHTS_HPP
#define VGCODE_LAYERHEIGHTS_HPP

#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace libvgcode {

//
// How high the layers are all over a print, in a coarse grid: objects, supports and the prime tower may each
// have their own height, and variable layer height changes it along an object. For the passes that know no
// more of a pixel than where it is. See docs/HLSD/distant-layers.md.
//
class LayerHeights
{
public:
    void build(const std::vector<PathVertex>& vertices);

    // Number of cells along x, y and z, all 0 without extrusions.
    const std::array<size_t, 3>& get_size() const { return m_size; }
    const Vec3& get_origin() const { return m_origin; }
    const Vec3& get_cell_size() const { return m_cell_size; }
    // By x, then y, then z: the lowest height in the cell, or around it if it has none; 0 away from the print.
    const std::vector<float>& get_heights() const { return m_heights; }
    float get_height_at(const Vec3& position) const;

private:
    size_t get_cell(const Vec3& position) const;

    std::array<size_t, 3> m_size{ 0, 0, 0 };
    Vec3 m_origin{ 0.0f, 0.0f, 0.0f };
    Vec3 m_cell_size{ 0.0f, 0.0f, 0.0f };
    std::vector<float> m_heights;
};

} // namespace libvgcode

#endif // VGCODE_LAYERHEIGHTS_HPP
