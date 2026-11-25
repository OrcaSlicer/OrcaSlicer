#ifndef VGCODE_ENABLEDENTITIES_HPP
#define VGCODE_ENABLEDENTITIES_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

#include "Bitset.hpp"

namespace libvgcode {

struct PathVertex;
struct Settings;

// ORCA: the vertices of [begin, end) the viewer draws under the visibility settings, appended as indices: the options to
// options and the rest to segments. A range that continues the last one only needs the vertices past its end.
void collect_enabled_entities(const std::vector<PathVertex>& vertices, const BitSet<>& valid_lines, const Settings& settings, std::size_t begin,
                              std::size_t end, std::vector<uint32_t>& segments, std::vector<uint32_t>& options);

} // namespace libvgcode

#endif // VGCODE_ENABLEDENTITIES_HPP
