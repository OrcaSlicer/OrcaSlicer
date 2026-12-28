#ifndef slic3r_TreeSupportLandingCache_hpp_
#define slic3r_TreeSupportLandingCache_hpp_

#include "../ClipperUtils.hpp"
#include "ExPolygon.hpp"

#include <map>
#include <utility>

namespace Slic3r {

// One collision outline per support layer. Only the serial landing pass owns this cache.
class TreeSupportLandingCache
{
public:
    explicit TreeSupportLandingCache(ExPolygons collision) : m_collision(std::move(collision)) {}

    const ExPolygons& collision() const { return m_collision; }

    const ExPolygons& shrunk(float delta)
    {
        // Match shrink_ex's scaled float input exactly. Empty contours are valid cached results.
        auto [it, inserted] = m_shrunk.try_emplace(delta);
        if (inserted)
            it->second = shrink_ex(m_collision, delta);
        return it->second;
    }

private:
    ExPolygons                  m_collision;
    std::map<float, ExPolygons> m_shrunk;
};

} // namespace Slic3r

#endif
