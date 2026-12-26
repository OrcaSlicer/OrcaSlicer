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

static bool is_infill(const PathVertex& v)
{
    return v.type == EMoveType::Extrude &&
           (v.role == EGCodeExtrusionRole::InternalInfill ||
            v.role == EGCodeExtrusionRole::SolidInfill ||
            v.role == EGCodeExtrusionRole::TopSolidInfill ||
            v.role == EGCodeExtrusionRole::Ironing ||
            v.role == EGCodeExtrusionRole::BridgeInfill ||
            v.role == EGCodeExtrusionRole::BottomSurface ||
            v.role == EGCodeExtrusionRole::InternalBridgeInfill);
}

void Layers::update(const PathVertex& vertex, uint32_t vertex_id)
{
    // ORCA: the start G-code is tagged as custom G-code, so the print starts at the first extrusion of any other role.
    // G-code without role tags starts it at its first extrusion.
    if (!m_printing && vertex.type == EMoveType::Extrude && vertex.role != EGCodeExtrusionRole::Custom)
        m_printing = true;
    if (m_items.empty() || vertex.layer_id == m_items.size()) {
        // this code assumes that gcode paths are sent sequentially, one layer after the other
        assert(vertex.layer_id == static_cast<uint32_t>(m_items.size()));
        Item& item = m_items.emplace_back(Item());
        if (vertex.type == EMoveType::Extrude && vertex.role != EGCodeExtrusionRole::Custom)
            item.z = vertex.position[2];
        item.range.set(vertex_id, vertex_id);
        item.times = vertex.times;
        if (m_printing)
            item.print_times = vertex.times;
        item.has_infill = is_infill(vertex);
        item.has_sparse_infill = vertex.type == EMoveType::Extrude && vertex.role == EGCodeExtrusionRole::InternalInfill;
        if (vertex.is_extrusion())
            item.roles = role_bit(vertex.role);
    }
    else {
        Item& item = m_items.back();
        if (vertex.type == EMoveType::Extrude && vertex.role != EGCodeExtrusionRole::Custom && item.z != vertex.position[2])
            item.z = vertex.position[2];
        item.range.set_max(vertex_id);
        for (size_t i = 0; i < TIME_MODES_COUNT; ++i) {
            item.times[i] += vertex.times[i];
            if (m_printing)
                item.print_times[i] += vertex.times[i];
        }
        item.has_infill |= is_infill(vertex);
        item.has_sparse_infill |= vertex.type == EMoveType::Extrude && vertex.role == EGCodeExtrusionRole::InternalInfill;
        if (vertex.is_extrusion())
            item.roles |= role_bit(vertex.role);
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

Interval Layers::get_whole_end_layers(std::size_t max_depth) const
{
    const Interval& range = m_view_range.get();
    // the nearest layer that passes the test, from the end layer towards the other end, or the
    // end layer itself when none is within reach
    auto nearest = [&](Interval::value_type end, Interval::value_type limit, bool (Layers::*test)(std::size_t) const) {
        const int step = (end <= limit) ? 1 : -1;
        Interval::value_type layer = end;
        for (std::size_t depth = 1; depth < max_depth && layer != limit; ++depth) {
            if ((this->*test)(layer))
                return layer;
            layer = (step > 0) ? layer + 1 : layer - 1;
        }
        return (this->*test)(layer) ? layer : end;
    };
    auto band_edge = [&](Interval::value_type end, Interval::value_type limit) {
        if (m_closed_known) {
            // the top band looks down onto the layers, the bottom band up at them
            bool (Layers::*closed)(std::size_t) const = (end >= limit) ? &Layers::layer_closed_from_above : &Layers::layer_closed_from_below;
            return (this->*closed)(end) ? end : nearest(end, limit, closed);
        }
        if (layer_has_sparse_infill(end))
            return end;
        const Interval::value_type sparse = nearest(end, limit, &Layers::layer_has_sparse_infill);
        return (sparse != end) ? sparse : nearest(end, limit, &Layers::layer_has_infill);
    };
    Interval ret = range;
    ret[1] = band_edge(range[1], range[0]);
    // nothing is cut under the print's first layer, so it needs no band
    ret[0] = (range[0] == 0) ? 0 : band_edge(range[0], ret[1]);
    return ret;
}

void Layers::reset()
{
    m_items.clear();
    m_view_range.reset();
    m_closed_known = false;
    m_open_options.clear();
    m_tool_changed = false;
    m_printing = false;
}

void Layers::set_closed_layers(const std::vector<uint8_t>& closed)
{
    m_closed_known = closed.size() == m_items.size();
    for (std::size_t i = 0; i < m_items.size(); ++i) {
        m_items[i].closed_from_above = m_closed_known && (closed[i] & 1) != 0;
        m_items[i].closed_from_below = m_closed_known && (closed[i] & 2) != 0;
    }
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

std::vector<float> Layers::get_print_times(ETimeMode mode) const
{
    std::vector<float> ret;
    if (mode < ETimeMode::COUNT) {
        ret.reserve(m_items.size());
        for (const Item& item : m_items) {
            ret.emplace_back(item.print_times[static_cast<size_t>(mode)]);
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
