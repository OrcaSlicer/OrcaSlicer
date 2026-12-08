#include "PrintCheck.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <math.h>
#include <stdexcept>

#include <TopAbs_ShapeEnum.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS_Shape.hxx>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"

namespace Slic3r { namespace PrintCheck {

Report check(const TopoDS_Shape& shape, const TriangleMesh& m, double overhang_angle)
{
    if (!(overhang_angle > 0 && overhang_angle <= 90))
        throw std::runtime_error("overhang_angle is in (0, 90] degrees from vertical");
    Report              r;
    const BoundingBoxf3 bb      = m.bounding_box();
    const double        zmin    = bb.min.z();
    const double        cos_lim = std::cos((90.0 - overhang_angle) * M_PI / 180.0);   // -nz above this overhangs by more
    double              area    = 0;
    std::map<long, Level> levels;   // by z in 0.1 mm
    for (const stl_triangle_vertex_indices& f : m.its.indices) {
        const Vec3f& p0 = m.its.vertices[f(0)];
        const Vec3f& p1 = m.its.vertices[f(1)];
        const Vec3f& p2 = m.its.vertices[f(2)];
        const Vec3d  n  = (p1 - p0).cast<double>().cross((p2 - p0).cast<double>());
        const double a  = 0.5 * n.norm();
        if (a < 1e-12) continue;
        area += a;
        const double nz = n.z() / n.norm();
        if (nz >= -1e-9) continue;
        const double zc = (p0.z() + p1.z() + p2.z()) / 3.0;
        if (zc - zmin < 0.05 && -nz > 0.99) { r.bed_contact += a; continue; }   // flat on the bed: contact, not an overhang
        if (-nz <= cos_lim) continue;
        r.overhang += a;
        Level& l = levels[std::lround(zc * 10.0)];
        if (l.area == 0) { l.z = zc - zmin; l.min = Vec2d(1e30, 1e30); l.max = Vec2d(-1e30, -1e30); }
        l.area += a;
        for (const Vec3f* q : {&p0, &p1, &p2}) {
            l.min = l.min.cwiseMin(Vec2d(q->x(), q->y()));
            l.max = l.max.cwiseMax(Vec2d(q->x(), q->y()));
        }
    }
    for (const auto& kv : levels) r.levels.push_back(kv.second);
    std::sort(r.levels.begin(), r.levels.end(), [](const Level& x, const Level& y) { return x.area > y.area; });
    if (r.levels.size() > 6) r.levels.resize(6);
    for (TopExp_Explorer ex(shape, TopAbs_SOLID); ex.More(); ex.Next()) ++r.solids;
    r.height       = bb.size().z();
    r.footprint    = Vec2d(bb.size().x(), bb.size().y());
    r.overhang_pct = area > 0 ? 100.0 * r.overhang / area : 0.0;
    return r;
}

}} // namespace Slic3r::PrintCheck
