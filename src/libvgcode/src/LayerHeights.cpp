// ORCA: not part of upstream libvgcode, see LayerHeights.hpp
#include "LayerHeights.hpp"

#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"
#include "Utils.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace libvgcode {

// The smallest size of a cell in mm, and the most cells the print is divided into, along x, y and z.
static constexpr Vec3 MIN_CELL_SIZE{ 4.0f, 4.0f, 1.0f };
static constexpr std::array<size_t, 3> MAX_CELLS{ 64, 64, 128 };

static bool has_layer_height(const PathVertex& v)
{
    // an ironing pass is next to no height, on top of the layer it smooths
    return v.is_extrusion() && v.role != EGCodeExtrusionRole::Ironing && v.height > 0.0f;
}

size_t LayerHeights::get_cell(const Vec3& position) const
{
    size_t ret = 0;
    for (size_t axis = 3; axis-- > 0;) {
        const float cell = std::floor((position[axis] - m_origin[axis]) / m_cell_size[axis]);
        if (!(cell >= 0.0f && cell < static_cast<float>(m_size[axis])))
            return m_heights.size();
        ret = ret * m_size[axis] + static_cast<size_t>(cell);
    }
    return ret;
}

float LayerHeights::get_height_at(const Vec3& position) const
{
    const size_t cell = m_heights.empty() ? 0 : get_cell(position);
    return cell < m_heights.size() ? m_heights[cell] : 0.0f;
}

void LayerHeights::build(const std::vector<PathVertex>& vertices)
{
    *this = LayerHeights();

    Vec3 low{ std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
    Vec3 high{ std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest() };
    for (const PathVertex& v : vertices) {
        if (!has_layer_height(v))
            continue;
        for (size_t axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], v.position[axis]);
            high[axis] = std::max(high[axis], v.position[axis]);
        }
    }
    if (low[0] > high[0])
        return;

    // and an empty cell all around, for the sides of the outermost extrusions
    for (size_t axis = 0; axis < 3; ++axis) {
        const float extent = high[axis] - low[axis];
        m_cell_size[axis] = std::max(MIN_CELL_SIZE[axis], extent / static_cast<float>(MAX_CELLS[axis]));
        m_size[axis] = std::min(static_cast<size_t>(extent / m_cell_size[axis]) + 1, MAX_CELLS[axis] + 1) + 2;
        m_origin[axis] = low[axis] - m_cell_size[axis];
    }
    m_heights.assign(m_size[0] * m_size[1] * m_size[2], 0.0f);

    const auto lower = [](float& height, float other) {
        if (other > 0.0f && (height == 0.0f || other < height))
            height = other;
    };
    std::vector<float> crossings;
    for (size_t i = 0; i < vertices.size(); ++i) {
        const PathVertex& v = vertices[i];
        if (!has_layer_height(v))
            continue;
        const auto add = [this, &lower, &v](const Vec3& position) {
            const size_t cell = get_cell(position);
            if (cell < m_heights.size())
                lower(m_heights[cell], v.height);
        };
        add(v.position);
        // a line has the height of its end, and crosses cells without a vertex in them
        if (i > 0 && vertices[i - 1].is_extrusion()) {
            add(vertices[i - 1].position);
            for_each_cell_between<3>(vertices[i - 1].position, v.position, m_origin, m_cell_size, crossings, add);
        }
    }

    // the side of an extrusion may be in the next cell, one axis at a time
    size_t stride = 1;
    for (size_t axis = 0; axis < 3; ++axis) {
        const std::vector<float> heights = m_heights;
        for (size_t cell = 0; cell < heights.size(); ++cell) {
            if (heights[cell] > 0.0f)
                continue;
            const size_t index = cell / stride % m_size[axis];
            if (index > 0)
                lower(m_heights[cell], heights[cell - stride]);
            if (index + 1 < m_size[axis])
                lower(m_heights[cell], heights[cell + stride]);
        }
        stride *= m_size[axis];
    }
}

} // namespace libvgcode
