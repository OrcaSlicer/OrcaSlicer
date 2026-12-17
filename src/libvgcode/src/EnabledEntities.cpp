#include "EnabledEntities.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"
#include "Bitset.hpp"
#include "Settings.hpp"

namespace libvgcode {

void collect_enabled_entities(const std::vector<PathVertex>& vertices, const BitSet<>& valid_lines, const Settings& settings, std::size_t begin,
                              std::size_t end, std::vector<uint32_t>& segments, std::vector<uint32_t>& options)
{
    for (std::size_t i = begin; i < end; ++i) {
        const PathVertex& v = vertices[i];
        if (!valid_lines[i] && !v.is_option())
            continue;
        bool shown = false;
        if (v.is_travel())
            shown = settings.options_visibility[std::size_t(EOptionType::Travels)];
        else if (v.is_wipe())
            shown = settings.options_visibility[std::size_t(EOptionType::Wipes)];
        else if (v.is_option())
            shown = settings.options_visibility[std::size_t(move_type_to_option(v.type))];
        else if (v.is_extrusion())
            shown = settings.extrusion_roles_visibility[std::size_t(v.role)];
        if (!shown)
            continue;
        (v.is_option() ? options : segments).push_back(static_cast<uint32_t>(i));
    }
}

} // namespace libvgcode
