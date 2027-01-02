///|/ Copyright (c) Prusa Research 2023 Enrico Turri @enricoturri1966
///|/
///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#ifndef VGCODE_EXTRUSION_ROLES_HPP
#define VGCODE_EXTRUSION_ROLES_HPP

#include "../include/Types.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace libvgcode {

class ExtrusionRoles
{
public:
    struct Item
    {
        std::array<float, TIME_MODES_COUNT> times{};
        bool used{ false };
    };

    // called for every extrusion of the print
    void add(EGCodeExtrusionRole role, const std::array<float, TIME_MODES_COUNT>& times)
    {
        Item& item = m_items[static_cast<std::size_t>(role)];
        item.used = true;
        for (std::size_t i = 0; i < TIME_MODES_COUNT; ++i) {
            item.times[i] += times[i];
        }
    }

    std::size_t get_roles_count() const { return get_roles().size(); }
    std::vector<EGCodeExtrusionRole> get_roles() const;
    float get_time(EGCodeExtrusionRole role, ETimeMode mode) const;

    void reset() { m_items = {}; }

private:
    std::array<Item, GCODE_EXTRUSION_ROLES_COUNT> m_items;
};

} // namespace libvgcode

#endif // VGCODE_EXTRUSION_ROLES_HPP
