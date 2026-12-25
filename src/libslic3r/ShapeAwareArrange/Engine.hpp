#ifndef slic3r_ShapeAwareArrange_Engine_hpp_
#define slic3r_ShapeAwareArrange_Engine_hpp_

#include "Scene.hpp"

#include "libslic3r/Arrange.hpp"
#include "libslic3r/ShapeAwareArrange.hpp"

#include <cstddef>
#include <functional>

namespace Slic3r { namespace arrangement { namespace shape_aware { namespace detail {

// Runs fn(0..n-1), in parallel when asked; each index must be independent of the others.
void for_each_index(size_t n, bool parallel, const std::function<void(size_t)> &fn);

// Arranges in place; false when canceled by the user, with the items untouched.
bool run(ArrangePolygons &items, const ArrangePolygons &fixed, BedGeom bed, const ArrangeParams &params, const Control &control);

}}}} // namespace Slic3r::arrangement::shape_aware::detail

#endif // slic3r_ShapeAwareArrange_Engine_hpp_
