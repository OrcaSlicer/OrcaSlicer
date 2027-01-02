///|/ Copyright (c) Prusa Research 2023 Enrico Turri @enricoturri1966
///|/
///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#include "ExtrusionRoles.hpp"
#include "../include/Types.hpp"
#include <cstddef>
#include <vector>

namespace libvgcode {

std::vector<EGCodeExtrusionRole> ExtrusionRoles::get_roles() const
{
    std::vector<EGCodeExtrusionRole> ret;
    for (std::size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i].used)
            ret.emplace_back(static_cast<EGCodeExtrusionRole>(i));
    }
    return ret;
}

float ExtrusionRoles::get_time(EGCodeExtrusionRole role, ETimeMode mode) const
{
    return (role < EGCodeExtrusionRole::COUNT && mode < ETimeMode::COUNT) ?
        m_items[static_cast<std::size_t>(role)].times[static_cast<std::size_t>(mode)] : 0.0f;
}

} // namespace libvgcode
