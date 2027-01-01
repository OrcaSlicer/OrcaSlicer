#ifndef slic3r_MeshStretch_hpp_
#define slic3r_MeshStretch_hpp_

#include "Point.hpp"

#include <admesh/stl.h>

namespace Slic3r {

// Splits the mesh by the plane normal.dot(p) == offset, moves the side the normal points to by `shift`
// and joins the two cut contours with walls, so a closed mesh stays closed.
// `normal` does not have to be unit length; vertices with |normal.dot(p) - offset| below 1e-4 count as
// lying on the plane. `shift` has to point to the positive side: normal.dot(shift) > 0.
indexed_triangle_set its_stretch(const indexed_triangle_set &mesh, const Vec3d &normal, double offset, const Vec3d &shift);

} // namespace Slic3r

#endif // slic3r_MeshStretch_hpp_
