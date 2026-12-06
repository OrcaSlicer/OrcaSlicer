///|/ Copyright (c) Prusa Research 2023 Enrico Turri @enricoturri1966, Pavel Mikuš @Godrak
///|/
///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#include "Layers.hpp"

#include "../include/PathVertex.hpp"
#include "Utils.hpp"

#include <assert.h>
#include <algorithm>
#include "../include/Types.hpp"
#include <cstdint>
#include <cstddef>
#include <vector>
#include <iterator>

namespace libvgcode {

static bool is_colorprint_option(const PathVertex& v)
{
    return v.type == EMoveType::PausePrint || v.type == EMoveType::CustomGCode;
}

void Layers::update(const PathVertex& vertex, uint32_t vertex_id)
{
    if (m_items.empty() || vertex.layer_id == m_items.size()) {
        // this code assumes that gcode paths are sent sequentially, one layer after the other
        assert(vertex.layer_id == static_cast<uint32_t>(m_items.size()));
        Item& item = m_items.emplace_back(Item());
        if (vertex.type == EMoveType::Extrude && vertex.role != EGCodeExtrusionRole::Custom)
            item.z = vertex.position[2];
        item.range.set(vertex_id, vertex_id);
        item.times = vertex.times;
    }
    else {
        Item& item = m_items.back();
        if (vertex.type == EMoveType::Extrude && vertex.role != EGCodeExtrusionRole::Custom && item.z != vertex.position[2])
            item.z = vertex.position[2];
        item.range.set_max(vertex_id);
        for (size_t i = 0; i < TIME_MODES_COUNT; ++i) {
            item.times[i] += vertex.times[i];
        }
    }
    update_colorprint_options(vertex);
}

// A pause or custom G-code may be where the user swaps the filament by hand, so the color of the layer it is on is not
// known. One with a tool change between the extrusions around it is part of that filament change (as ;PAUSE_PRINT in the
// filament change G-code is), the colors after it are known and the layer keeps them. The processor stores such a pause
// just before the next extrusion, so the tool change may come before or after it.
void Layers::update_colorprint_options(const PathVertex& vertex)
{
    if (vertex.type == EMoveType::ToolChange) {
        for (const std::size_t layer : m_open_options) {
            --m_items[layer].colorprint_options;
        }
        m_open_options.clear();
        m_tool_changed = true;
    }
    else if (vertex.type == EMoveType::Extrude) {
        m_open_options.clear();
        m_tool_changed = false;
    }
    else if (is_colorprint_option(vertex) && !m_tool_changed) {
        ++m_items.back().colorprint_options;
        m_open_options.push_back(m_items.size() - 1);
    }
}

void Layers::reset()
{
    m_items.clear();
    m_view_range.reset();
    m_open_options.clear();
    m_tool_changed = false;
}

std::vector<float> Layers::get_times(ETimeMode mode) const
{
    std::vector<float> ret;
    if (mode < ETimeMode::COUNT) {
        for (const Item& item : m_items) {
            ret.emplace_back(item.times[static_cast<size_t>(mode)]);
        }
    }
    return ret;
}

std::vector<float> Layers::get_zs() const
{
    std::vector<float> ret;
    ret.reserve(m_items.size());
    for (const Item& item : m_items) {
        ret.emplace_back(item.z);
    }
    return ret;
}

size_t Layers::get_layer_id_at(float z) const
{
    auto iter = std::upper_bound(m_items.begin(), m_items.end(), z, [](float z, const Item& item) { return item.z > z; });
    return std::distance(m_items.begin(), iter);
}

size_t Layers::size_in_bytes_cpu() const
{
    size_t ret = STDVEC_MEMSIZE(m_items, Item);
    return ret;
}

} // namespace libvgcode
