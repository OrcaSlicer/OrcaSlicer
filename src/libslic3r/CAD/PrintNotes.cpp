#include "PrintCheck.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iomanip>
#include <locale>
#include <map>
#include <math.h>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <BRepBndLib.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <TopoDS_Face.hxx>

#include "CadDocument.hpp"
#include "GeometryEngine.hpp"
#include "libslic3r/AABBMesh.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/format.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <Eigen/Core>
#include <Eigen/Eigenvalues>

namespace Slic3r { namespace PrintCheck {
namespace {

std::string num(double v)
{
    std::ostringstream os;
    os.imbue(std::locale::classic());
    os.precision(3);
    if (std::abs(v) >= 1000) os << std::llround(v);
    else os << v;
    return os.str();
}

// the inscribed-circle diameter of a flat roof. A strip bridges its width whatever its length, an
// L or a ring bridge their narrowest corridor. Rasterise on a grid, chamfer distance transform to the nearest
// empty cell, double the largest distance = the circle diameter.
static double inscribed_span(const std::vector<std::array<float, 6>>& xy, double x0, double y0, double x1, double y1)
{
    if (xy.empty()) return std::min(x1 - x0, y1 - y0);   // fall back to the bbox short side
    const double sx = x1 - x0, sy = y1 - y0;
    double cell = std::max(sx, sy) / 200.0;
    if (cell < 0.05) cell = 0.05;
    int W = int(std::ceil(sx / cell)) + 3;   // 1-cell border of empty cells each side
    int H = int(std::ceil(sy / cell)) + 3;
    if (W > 260) W = 260;
    if (H > 260) H = 260;
    std::vector<double> dist(size_t(W) * size_t(H), 0.0);   // filled start at 1e9, empty at 0
    const double BIG = 1e9;
    for (const auto& t : xy) {   // rasterise: mark every cell whose centre lies inside a triangle
        const double ax = t[0], ay = t[1], bx = t[2], by = t[3], cx = t[4], cy = t[5];
        // grid cell i covers x0 + (i - 1) * cell: index 0 is the empty border on the low side
        const int i0 = std::max(1, int(std::floor((std::min({ax, bx, cx}) - x0) / cell)) + 1);
        const int i1 = std::min(W - 2, int(std::ceil((std::max({ax, bx, cx}) - x0) / cell)) + 1);
        const int j0 = std::max(1, int(std::floor((std::min({ay, by, cy}) - y0) / cell)) + 1);
        const int j1 = std::min(H - 2, int(std::ceil((std::max({ay, by, cy}) - y0) / cell)) + 1);
        const double v0x = bx - ax, v0y = by - ay, v1x = cx - ax, v1y = cy - ay;
        const double denom = v0x * v1y - v0y * v1x;
        if (denom == 0.0) continue;
        for (int j = j0; j <= j1; ++j) {
            const double py = y0 + (j - 0.5) * cell;
            for (int i = i0; i <= i1; ++i) {
                const double px = x0 + (i - 0.5) * cell;
                const double v2x = px - ax, v2y = py - ay;
                const double u = (v2x * v1y - v2y * v1x) / denom;
                const double v = (v0x * v2y - v0y * v2x) / denom;
                if (u >= -1e-9 && v >= -1e-9 && u + v <= 1.0 + 1e-9)
                    dist[size_t(j) * size_t(W) + size_t(i)] = BIG;
            }
        }
    }
    // two-pass chamfer distance transform to the nearest empty cell (orthogonal 1, diagonal 1.4142)
    for (int j = 0; j < H; ++j)
        for (int i = 0; i < W; ++i) {
            double& d = dist[size_t(j) * size_t(W) + size_t(i)];
            if (d <= 0) continue;
            const double up = j > 0 ? dist[size_t(j - 1) * size_t(W) + size_t(i)] + 1.0 : BIG;
            const double lf = i > 0 ? dist[size_t(j) * size_t(W) + size_t(i - 1)] + 1.0 : BIG;
            const double ul = (j > 0 && i > 0) ? dist[size_t(j - 1) * size_t(W) + size_t(i - 1)] + 1.4142 : BIG;
            const double ur = (j > 0 && i < W - 1) ? dist[size_t(j - 1) * size_t(W) + size_t(i + 1)] + 1.4142 : BIG;
            const double dl = (j < H - 1 && i > 0) ? dist[size_t(j + 1) * size_t(W) + size_t(i - 1)] + 1.4142 : BIG;
            d = std::min(d, std::min({up, lf, ul, ur, dl}));
        }
    for (int j = H - 1; j >= 0; --j)
        for (int i = W - 1; i >= 0; --i) {
            double& d = dist[size_t(j) * size_t(W) + size_t(i)];
            if (d <= 0) continue;
            const double dn = j < H - 1 ? dist[size_t(j + 1) * size_t(W) + size_t(i)] + 1.0 : BIG;
            const double rt = i < W - 1 ? dist[size_t(j) * size_t(W) + size_t(i + 1)] + 1.0 : BIG;
            const double lr = (j < H - 1 && i < W - 1) ? dist[size_t(j + 1) * size_t(W) + size_t(i + 1)] + 1.4142 : BIG;
            const double ll = (j < H - 1 && i > 0) ? dist[size_t(j + 1) * size_t(W) + size_t(i - 1)] + 1.4142 : BIG;
            const double lu = (j > 0 && i < W - 1) ? dist[size_t(j - 1) * size_t(W) + size_t(i + 1)] + 1.4142 : BIG;
            d = std::min(d, std::min({dn, rt, lr, ll, lu}));
        }
    double maxd = 0.0;
    for (double v : dist) maxd = std::max(maxd, v);
    return std::max(2.0 * maxd * cell, cell);
}

// What faces down at one height: its area, box, biggest triangle (where the pin goes) and every triangle.
struct Roof {
    double                            area{0}, x0{1e30}, y0{1e30}, x1{-1e30}, y1{-1e30}, z{0}, biggest{0};
    Vec3d                             at{Vec3d::Zero()}, normal{Vec3d::Zero()};
    std::vector<int>                  tris;
    std::vector<std::array<float, 6>> xy;
};
} // namespace

std::vector<Note> notes(const CadDocument& doc, int body, const TriangleMesh& m, const Transform3d& placement, const Options& opt)
{
    std::vector<Note> out;
    const double      ang        = opt.overhang_angle;
    const double      line_width = opt.line_width;
    if (body < 0 || body >= int(doc.bodies.size()) || m.its.indices.empty())
        return out;
    const auto&  V       = m.its.vertices;
    const auto&  F       = m.its.indices;
    const double cos_lim = std::cos((90.0 - ang) * M_PI / 180.0);
    auto add_note = [&](const char* kind, const char* severity, const std::string& text, const Vec3d& at, const Vec3d& normal,
                        const std::vector<int>& tris) {
        out.push_back({kind, std::string(severity) == "warning", text, at, normal, tris});
    };
    auto add_global = [&](const char* kind, bool warning, const std::string& text) {
        out.push_back({kind, warning, text, std::nullopt, Vec3d::Zero(), {}});
    };

    // Flat roofs: the down-facing area gathered by height, largest first. A roof longer than bridge_max sags.
    double bore_r = 0;
    {
        const double           zmin = m.bounding_box().min.z();
        std::map<long, Roof>   roofs;
        for (size_t i = 0; i < F.size(); ++i) {
            const Vec3f &p0 = V[F[i](0)], &p1 = V[F[i](1)], &p2 = V[F[i](2)];
            const Vec3d  n  = (p1 - p0).cast<double>().cross((p2 - p0).cast<double>());
            const double nn = n.norm(), a = 0.5 * nn;
            if (a < 1e-12) continue;
            const double nz = n.z() / nn, zc = (p0.z() + p1.z() + p2.z()) / 3.0;
            if (-nz < 0.999 || zc - zmin < 0.05) continue;   // a roof is flat (sloped faces are steep_chamfer's), and off the bed
            Roof& r = roofs[std::lround(zc * 10.0)];
            r.area += a;
            r.z = zc;
            if (a > r.biggest) {
                r.biggest = a;
                r.at      = Vec3d((p0.x() + p1.x() + p2.x()) / 3.0, (p0.y() + p1.y() + p2.y()) / 3.0, zc);
                r.normal  = n / nn;
            }
            if (r.tris.size() < 2000) r.tris.push_back(int(i));
            r.xy.push_back({p0.x(), p0.y(), p1.x(), p1.y(), p2.x(), p2.y()});
            for (const Vec3f* q : {&p0, &p1, &p2}) {
                r.x0 = std::min<double>(r.x0, q->x()); r.y0 = std::min<double>(r.y0, q->y());
                r.x1 = std::max<double>(r.x1, q->x()); r.y1 = std::max<double>(r.y1, q->y());
            }
        }
        std::vector<Roof> top;
        for (auto& kv : roofs) top.push_back(std::move(kv.second));
        std::sort(top.begin(), top.end(), [](const Roof& a, const Roof& b) { return a.area > b.area; });
        bool membrane = false;
        int  small    = 0;
        for (size_t i = 0; i < top.size() && i < 6; ++i) {
            const Roof&  r    = top[i];
            const double span = inscribed_span(r.xy, r.x0, r.y0, r.x1, r.y1);
            if (span > opt.bridge_max)
                add_note("long_bridge", "warning",
                         format(_u8L("Flat roof spans %1% mm (over %2%): add ribs or staggered triangles under it"), num(span), num(opt.bridge_max)),
                         r.at, r.normal, r.tris);
            else if (span > 5.0 && !membrane) {   // the biggest roof only: a curve's slices must not each get one
                membrane = true;
                add_note("sacrificial_layer", "suggestion",
                         format(_u8L("A %1% mm roof: a one-layer sacrificial membrane under it bridges cleanly"), num(span)), r.at, r.normal, r.tris);
            } else if (span > 0.5 && span <= 5.0 && small < 3) {
                ++small;
                add_note("small_overhang", "suggestion", format(_u8L("A %1% mm overhang: it bridges without support"), num(span)), r.at, r.normal, r.tris);
            }
        }
    }

    // Horizontal holes. A bore is split into several cylinder faces: group the faces that share an axis line and
    // radius. A bore whose faces cover less than 90 % of the cylinder already has its roof cut away (teardrop).
    {
        struct Bore { Vec3d base, ax; double r, lo, hi, area; };
        std::vector<Bore> bores;
        for (const TopoDS_Face& f : GeometryEngine::faces_of(doc.bodies[body].shape)) {
            const GeometryEngine::CylinderFace cyl = GeometryEngine::cylinder_of_face(f);
            if (!cyl.ok || !cyl.internal) continue;
            const Vec3d ax   = (placement.linear() * cyl.axis).normalized();
            const Vec3d base = placement * cyl.base;
            if (std::abs(ax.z()) > 0.5) continue;   // closer to vertical than horizontal: prints round
            GProp_GProps sp;
            BRepGProp::SurfaceProperties(f, sp);
            bool merged = false;
            for (Bore& o : bores) {
                const Vec3d d = base - o.base;
                if (std::abs(o.ax.dot(ax)) > 0.999 && std::abs(o.r - cyl.radius) < 1e-6 && (d - o.ax * d.dot(o.ax)).norm() < 1e-4) {
                    const double s = d.dot(o.ax), e = (d + ax * cyl.height).dot(o.ax);
                    o.lo = std::min({o.lo, s, e});
                    o.hi = std::max({o.hi, s, e});
                    o.area += sp.Mass();
                    merged = true;
                    break;
                }
            }
            if (!merged) bores.push_back({base, ax, cyl.radius, 0.0, cyl.height, sp.Mass()});
        }
        for (const Bore& o : bores) {
            bore_r = std::max(bore_r, o.r);
            const double full = 2 * M_PI * o.r * (o.hi - o.lo);
            if (full > 0 && o.area < 0.9 * full) continue;
            add_note("horizontal_hole", "warning", format(_u8L("Horizontal hole d=%1% mm: use a teardrop profile"), num(2 * o.r)),
                     o.base + o.ax * (0.5 * (o.lo + o.hi)) + Vec3d::UnitZ() * o.r, -Vec3d::UnitZ(), {});
        }
    }

    // print orientation. The six axis-aligned ways up, ranked by overhang area (bed contact breaks ties).
    struct Ori { Vec3d up; double over, bed, h; };
    std::vector<Ori> os;
    for (const Vec3d& u : {Vec3d(0, 0, 1), Vec3d(0, 0, -1), Vec3d(1, 0, 0), Vec3d(-1, 0, 0), Vec3d(0, 1, 0), Vec3d(0, -1, 0)}) {
        double lo = 1e30, hi = -1e30;
        for (const Vec3f& v : V) { const double h = v.cast<double>().dot(u); lo = std::min(lo, h); hi = std::max(hi, h); }
        double over = 0, bed = 0;
        for (const stl_triangle_vertex_indices& f : F) {
            const Vec3d p0 = V[f(0)].cast<double>(), p1 = V[f(1)].cast<double>(), p2 = V[f(2)].cast<double>();
            const Vec3d n = (p1 - p0).cross(p2 - p0);
            const double nn = n.norm();
            if (nn < 1e-12) continue;
            const double nu = n.dot(u) / nn;
            if (nu >= -1e-9) continue;
            const double hc = ((p0 + p1 + p2) / 3.0).dot(u);
            if (hc - lo < 0.05 && -nu > 0.99) { bed += 0.5 * nn; continue; }
            if (-nu > cos_lim + 1e-3) over += 0.5 * nn;
        }
        os.push_back({u, over, bed, hi - lo});
    }
    size_t best = 0;
    for (size_t i = 1; i < os.size(); ++i)
        if (os[i].over < os[best].over - 1e-6 || (std::abs(os[i].over - os[best].over) < 1e-6 && os[i].bed > os[best].bed)) best = i;

    if (best != 0 && os[best].over < 0.7 * os[0].over - 1.0) {
        const Vec3d& up = os[best].up;
        const std::string face = std::string(up.sum() > 0 ? "+" : "-") + (up.x() != 0 ? "X" : up.y() != 0 ? "Y" : "Z");
        add_global("orientation", false,
                   format(_u8L("Printing with the part's %1% direction up cuts the overhang from %2% to %3% mm2"), face, num(os[0].over), num(os[best].over)));
    }

    // warping / mouse ears. A large flat first layer with sharp corners lifts at
    // the corners; round them (R >= 3 mm) or add mouse ears (disc 10 mm, 0.3 mm thick).
    // hard thresholds for the heuristic; tune here if a real part mis-fires.
    constexpr double kWarpSpanMM = 50.0;        // max footprint span below which corners won't lift
    constexpr double kWarpAreaMM2 = 600.0;      // bed contact below which the risk is moot
    constexpr double kWarpSharpDeg = 120.0;     // hull corner below this counts as sharp
    {
        const double zmin = m.bounding_box().min.z();
        std::vector<Vec2d> pts;                 // bed footprint (x,y) in the print frame
        std::vector<int> bed_tris;
        double bed_area = 0.0;
        for (size_t i = 0; i < F.size(); ++i) {
            const stl_triangle_vertex_indices& f = F[i];
            const Vec3d p0 = V[f(0)].cast<double>(), p1 = V[f(1)].cast<double>(), p2 = V[f(2)].cast<double>();
            const Vec3d n = (p1 - p0).cross(p2 - p0);
            const double nn = n.norm();
            if (nn < 1e-12 || n.z() / nn > -0.99) continue;        // not facing the bed
            const Vec3d c = (p0 + p1 + p2) / 3.0;                  // same bed test the orientation block uses
            if (c.z() - zmin >= 0.05) continue;
            bed_area += 0.5 * nn;
            pts.emplace_back(p0.x(), p0.y()); pts.emplace_back(p1.x(), p1.y()); pts.emplace_back(p2.x(), p2.y());
            if (bed_tris.size() < 2000) bed_tris.push_back(int(i));
        }
        if (!pts.empty()) {
            double dx = 0, dy = 0;   // footprint bbox
            {
                double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
                for (const Vec2d& p : pts) {
                    x0 = std::min(x0, p.x()); y0 = std::min(y0, p.y());
                    x1 = std::max(x1, p.x()); y1 = std::max(y1, p.y());
                }
                dx = x1 - x0; dy = y1 - y0;
            }
            // Convex hull of the bed footprint (monotone chain).
            std::vector<Vec2d> hull;
            if (pts.size() >= 3) {
                auto cross2 = [](const Vec2d& o, const Vec2d& a, const Vec2d& b) {
                    return (a.x() - o.x()) * (b.y() - o.y()) - (a.y() - o.y()) * (b.x() - o.x()); };
                std::sort(pts.begin(), pts.end(), [](const Vec2d& a, const Vec2d& b) {
                    return a.x() < b.x() || (a.x() == b.x() && a.y() < b.y()); });
                std::vector<Vec2d> h;
                h.reserve(pts.size());
                for (size_t j = 0; j < pts.size(); ++j) {
                    while (h.size() >= 2 && cross2(h[h.size() - 2], h.back(), pts[j]) <= 0) h.pop_back();
                    h.push_back(pts[j]);
                }
                const size_t lower = h.size() + 1;
                for (size_t j = pts.size(); j-- > 0;) {
                    while (h.size() >= lower && cross2(h[h.size() - 2], h.back(), pts[j]) <= 0) h.pop_back();
                    h.push_back(pts[j]);
                }
                h.pop_back();
                hull.swap(h);
            }
            // Interior angle at each hull vertex; a sharp corner can lift and warp.
            std::vector<Vec3d> sharp_pts;                         // print-frame (x, y, zmin) of every sharp corner
            size_t worst = 0; double worst_ang = 1e9;
            if (hull.size() >= 3) {
                for (size_t j = 0; j < hull.size(); ++j) {
                    const Vec2d& pa = hull[(j + hull.size() - 1) % hull.size()];
                    const Vec2d& pb = hull[j];
                    const Vec2d& pc = hull[(j + 1) % hull.size()];
                    const Vec2d u = pa - pb, v = pc - pb;
                    const double dot = u.x() * v.x() + u.y() * v.y();
                    const double corner_deg = std::acos(std::min(1.0, std::max(-1.0, dot / (u.norm() * v.norm())))) * 180.0 / M_PI;
                    if (corner_deg < worst_ang) { worst_ang = corner_deg; worst = j; }
                    if (corner_deg < kWarpSharpDeg) sharp_pts.emplace_back(pb.x(), pb.y(), zmin);
                }
            }
            const bool risk = !sharp_pts.empty() && std::max(dx, dy) >= kWarpSpanMM && bed_area >= kWarpAreaMM2;
            if (risk) {
                const std::string text = format(_u8L("Flat first layer %1% x %2% mm with sharp corners: the corners may lift (warping). "
                                                    "Round them (R >= 3 mm) or add mouse ears (disc 10 mm, 0.3 mm thick)"), num(dx), num(dy));
                const Vec3d sharpest(hull[worst].x(), hull[worst].y(), zmin);
                add_note("warp_risk", "warning", text, sharpest, Vec3d(0, 0, -1), bed_tris);
            }
        }
    }

    // mesh integrity. Gaps (open edges), non-manifold edges, and reversed faces
    // (inconsistent winding) make the slicer fail or print holes.
    {
        // Weld vertices by quantised position .
        std::map<std::array<long, 3>, int> vid;
        std::vector<int> id(V.size());
        for (size_t i = 0; i < V.size(); ++i) {
            const std::array<long, 3> k{std::lround(V[i].x() * 1000.0), std::lround(V[i].y() * 1000.0), std::lround(V[i].z() * 1000.0)};
            id[i] = vid.emplace(k, int(vid.size())).first->second;
        }
        std::vector<Vec3d> pos(vid.size());
        for (size_t i = 0; i < V.size(); ++i) pos[id[i]] = V[i].cast<double>();
        // Per undirected edge (min,max): total traversals, forward count, one triangle index.
        struct EdgeC { int n = 0, fwd = 0, tri = -1; };
        std::map<std::pair<int, int>, EdgeC> edges;
        for (size_t i = 0; i < F.size(); ++i) {
            const stl_triangle_vertex_indices& f = F[i];
            const int a[3] = {id[f(0)], id[f(1)], id[f(2)]};
            for (int e = 0; e < 3; ++e) {
                const int u = a[e], v = a[(e + 1) % 3];
                if (u == v) continue;                 // degenerate edge
                const std::pair<int, int> key{std::min(u, v), std::max(u, v)};
                EdgeC& ec = edges[key];
                ++ec.n;
                if (u < v) ++ec.fwd;
                if (ec.tri < 0) ec.tri = int(i);
            }
        }
        int open = 0, nonmanifold = 0, flipped = 0;
        Vec3d first_at; bool have_first = false;
        std::vector<int> tris;
        for (const auto& kv : edges) {
            const EdgeC& ec = kv.second;
            const bool is_open = ec.n == 1, bad_manifold = ec.n > 2, bad_winding = !is_open && !bad_manifold && ec.fwd != 1;
            if (!is_open && !bad_manifold && !bad_winding) continue;
            if (is_open) ++open;
            if (bad_manifold) ++nonmanifold;
            if (bad_winding) ++flipped;
            if (!have_first) { first_at = (pos[kv.first.first] + pos[kv.first.second]) * 0.5; have_first = true; }
            if (tris.size() < 2000 && ec.tri >= 0) tris.push_back(ec.tri);
        }
        if (open + nonmanifold + flipped > 0) {
            const std::string text = format(_u8L("Mesh problems: %1% open edges, %2% non-manifold edges, %3% reversed faces. "
                                                "The slicer may fail or print holes; repair before slicing"), open, nonmanifold, flipped);
            add_note("mesh_integrity", "warning", text, first_at, Vec3d::Zero(), tris);
        }
    }

    // Edge and curve geometry (print frame). One welded edge adjacency
    // built once, reused by the three checks. Only edges with exactly two triangles count;
    // convex vs concave is read from the dihedral sign s = (n1 x n2).(b-a), where n1/n2 are
    // the two face normals and a->b the edge as traversed by the first triangle. Convex -> s > 0,
    // concave -> s < 0 (a cube's outer corner gives +, an inside corner gives -).
    {
        // Weld vertices at 1e-3 mm .
        std::map<std::array<long, 3>, int> vid;
        std::vector<int> id(V.size());
        for (size_t i = 0; i < V.size(); ++i) {
            const std::array<long, 3> k{std::lround(V[i].x() * 1000.0), std::lround(V[i].y() * 1000.0), std::lround(V[i].z() * 1000.0)};
            id[i] = vid.emplace(k, int(vid.size())).first->second;
        }
        std::vector<Vec3d> pos(vid.size());
        for (size_t i = 0; i < V.size(); ++i) pos[size_t(id[i])] = V[i].cast<double>();
        // Per undirected edge: the up-to-two triangles and the directed edge a->b as traversed by the first.
        struct EdgeD { int n = 0, t1 = -1, t2 = -1; int a = -1, b = -1; };
        std::map<std::pair<int, int>, EdgeD> edges;
        for (size_t i = 0; i < F.size(); ++i) {
            const stl_triangle_vertex_indices& f = F[i];
            const int a[3] = {id[f(0)], id[f(1)], id[f(2)]};
            for (int e = 0; e < 3; ++e) {
                const int u = a[e], v = a[(e + 1) % 3];
                if (u == v) continue;                 // degenerate edge
                const std::pair<int, int> key{std::min(u, v), std::max(u, v)};
                EdgeD& ed = edges[key];
                ++ed.n;
                if (ed.t1 < 0) { ed.t1 = int(i); ed.a = u; ed.b = v; }
                else if (ed.t2 < 0 && ed.t1 != int(i)) ed.t2 = int(i);
                // a third triangle -> non-manifold; the edge is rejected by the n != 2 check below
            }
        }
        auto tri_normal = [&](int ti) -> Vec3d {
            const auto& f = F[size_t(ti)];
            const Vec3d p0 = V[f(0)].cast<double>(), p1 = V[f(1)].cast<double>(), p2 = V[f(2)].cast<double>();
            const Vec3d n = (p1 - p0).cross(p2 - p0);
            const double nn = n.norm();
            return nn > 1e-12 ? Vec3d(n / nn) : Vec3d(Vec3d::Zero());
        };
        const double part_h = m.bounding_box().max.z() - m.bounding_box().min.z();

        // The walls of a sealed cavity (a tie-rod pocket) are a shell of their own, wound inwards (negative volume):
        // nothing there can be rounded or seen, so the corner notes below skip them.
        std::vector<int> shell(F.size());
        std::iota(shell.begin(), shell.end(), 0);
        auto shell_of = [&](int t) { while (shell[size_t(t)] != t) t = shell[size_t(t)] = shell[size_t(shell[size_t(t)])]; return t; };
        for (const auto& kv : edges)
            if (kv.second.n == 2) shell[size_t(shell_of(kv.second.t1))] = shell_of(kv.second.t2);
        std::vector<double> shell_volume(F.size(), 0.0);
        for (int t = 0; t < int(F.size()); ++t)
            shell_volume[size_t(shell_of(t))] += V[F[size_t(t)](0)].cast<double>().dot(V[F[size_t(t)](1)].cast<double>().cross(V[F[size_t(t)](2)].cast<double>()));

        // vertical_edge (convex). base_corner (concave wall+floor junction).
        int vert_n = 0, base_n = 0;
        double vert_longest = -1.0, base_longest = -1.0;
        Vec3d vert_mid, vert_norm = Vec3d::Zero(), base_mid, base_floor = Vec3d::Zero();
        std::vector<int> vert_tris, base_tris;
        int foot_n = 0; Vec3d foot_mid = Vec3d::Zero(); std::vector<int> foot_tris;   // sharp convex edges on the bed face
        const double zmin_b = m.bounding_box().min.z();
        int shelf_n = 0; Vec3d shelf_mid = Vec3d::Zero(); std::vector<int> shelf_tris;   // wall-to-shelf-underside inside corners above the bed
        struct Join { Vec3d a, b, out; int under, wall; };
        std::vector<Join> joins;
        std::vector<Vec3d> brace_pts;   // vertices of 45 degree down-facing faces (gussets, chamfers)
        for (int t = 0; t < int(F.size()); ++t)
            if (const double z = tri_normal(t).z(); z < -0.6 && z > -0.8)
                for (int k = 0; k < 3; ++k) brace_pts.push_back(V[F[size_t(t)](k)].cast<double>());
        // 2: p is a corner of a 45 degree face; 1: such a face reaches the wall straight below p; 0: bare.
        auto braced = [&](const Vec3d& p) {
            int r = 0;
            for (const Vec3d& q : brace_pts) {
                const Vec3d d = q - p;
                if (d.squaredNorm() < 1e-6) return 2;
                if (std::hypot(d.x(), d.y()) < 1e-3 && d.z() < 0) r = 1;
            }
            return r;
        };
        int knife_n = 0; double knife_min_wedge = 180.0; Vec3d knife_mid, knife_norm = Vec3d::Zero(); std::vector<int> knife_tris;
        int in_n = 0; double in_longest = -1.0; Vec3d in_mid, in_norm = Vec3d::Zero(); std::vector<int> in_tris;   // concave vertical edges
        for (const auto& kv : edges) {
            const EdgeD& ed = kv.second;
            if (ed.n != 2) continue;                  // needs exactly two triangles
            const Vec3d n1 = tri_normal(ed.t1), n2 = tri_normal(ed.t2);
            if (n1.isZero() || n2.isZero()) continue; // skip degenerate faces
            const Vec3d d = pos[size_t(ed.b)] - pos[size_t(ed.a)];
            const double L = d.norm();
            if (L < 1e-9) continue;
            const Vec3d e = d / L;
            const double theta = std::acos(std::max(-1.0, std::min(1.0, n1.dot(n2)))) * 180.0 / M_PI;
            const bool convex = (n1.cross(n2)).dot(d) > 0.0;   // convex -> + (see the sign note above)
            const Vec3d mid = (pos[size_t(ed.a)] + pos[size_t(ed.b)]) * 0.5;

            // a knife edge. Wedge = 180 - theta between the faces; under 30 deg the material at one line width from the tip is
            // under 2*tan(15 deg) = 0.54 line widths, i.e. less than one extrusion line, so the tip is not printed. Smooth seams
            // (fillets, curved faces) have theta near 0 and a wedge near 180, so they never reach this branch.
            if (convex && theta >= 60.0 && L >= 5.0 && mid.z() - zmin_b < 0.05 && std::abs(e.z()) < 0.1
                && ((n1.z() < -0.95 && std::abs(n2.z()) < 0.1) || (n2.z() < -0.95 && std::abs(n1.z()) < 0.1))) {   // bed face meets a wall: the first layers squash out
                if (foot_n++ == 0) foot_mid = mid;
                if (foot_tris.size() < 2000) foot_tris.push_back(n1.z() < -0.95 ? ed.t2 : ed.t1);
            }
            if (!convex && theta >= 80.0 && theta <= 100.0 && L >= 5.0 && std::abs(e.z()) < 0.1 && mid.z() - zmin_b > 0.5
                && ((n1.z() < -0.95 && std::abs(n2.z()) < 0.1) || (n2.z() < -0.95 && std::abs(n1.z()) < 0.1))) {
                // Braced at both ends: the side of a gusset (one end on its 45 degree face), or a gap of at most 10 mm between two.
                const int b1 = braced(pos[size_t(ed.a)]), b2 = braced(pos[size_t(ed.b)]);
                if (b1 && b2 && (b1 == 2 || b2 == 2 || L <= 10.1)) continue;
                const bool first_under = n1.z() < -0.95;
                joins.push_back({pos[size_t(ed.a)], pos[size_t(ed.b)], first_under ? n2 : n1, first_under ? ed.t1 : ed.t2, first_under ? ed.t2 : ed.t1});
            }
            if (convex && theta > 150.0 && L >= 3.0) {
                ++knife_n;
                if (knife_tris.size() < 2000) knife_tris.push_back(ed.t1);
                if (knife_tris.size() < 2000 && ed.t2 != ed.t1) knife_tris.push_back(ed.t2);
                const double wedge = 180.0 - theta;
                if (wedge < knife_min_wedge) { knife_min_wedge = wedge; knife_mid = mid; knife_norm = (n1 + n2).normalized(); }
                continue;
            }
            if (shell_volume[size_t(shell_of(ed.t1))] < 0.0) continue;   // inside a sealed cavity
            if (convex && std::abs(e.z()) > 0.95 && theta >= 45.0 && L >= 8.0 && part_h >= 10.0) {
                ++vert_n;
                if (vert_tris.size() < 2000) vert_tris.push_back(ed.t1);
                if (vert_tris.size() < 2000 && ed.t2 != ed.t1) vert_tris.push_back(ed.t2);
                if (L > vert_longest) { vert_longest = L; vert_mid = mid; vert_norm = (n1 + n2).normalized(); }
            }
            else if (!convex && std::abs(e.z()) > 0.95 && theta >= 45.0 && L >= 3.0 && part_h >= 10.0) {   // a square inside vertical corner (pocket, slot) is a stress riser; thresholds are guesses
                ++in_n;
                if (in_tris.size() < 2000) in_tris.push_back(ed.t1);
                if (in_tris.size() < 2000 && ed.t2 != ed.t1) in_tris.push_back(ed.t2);
                if (L > in_longest) { in_longest = L; in_mid = mid; in_norm = -(n1 + n2).normalized(); }   // the corner opens into the air: point away from the material
            }
            else if (!convex && theta >= 60.0 && L >= 8.0 && std::abs(e.z()) < 0.1) {
                const double z1 = n1.z(), z2 = n2.z();
                if ((z1 > 0.95 && std::abs(z2) < 0.1) || (z2 > 0.95 && std::abs(z1) < 0.1)) {   // one up-facing floor, one wall
                    ++base_n;
                    if (base_tris.size() < 2000) base_tris.push_back(ed.t1);
                    if (base_tris.size() < 2000 && ed.t2 != ed.t1) base_tris.push_back(ed.t2);
                    if (L > base_longest) { base_longest = L; base_mid = mid; base_floor = z1 > 0.95 ? n1 : n2; }
                }
            }
        }
        if (foot_n > 0 && opt.elephant_foot) {
            const std::string text = format(_u8L("Sharp edges where the part meets the bed: %1%. The first layers squash outward (elephant foot). "
                                                "Set the slicer's elephant foot compensation, or chamfer the bottom edge 0.2-0.4 mm"), foot_n);
            add_note("elephant_foot", "suggestion", text, foot_mid, Vec3d(0, 0, -1), foot_tris);
        }
        if (!joins.empty()) {   // an underside with a facing wall across it (pocket ceiling, nut slot) bridges: a gusset there would fill the pocket
            std::vector<int> flat(F.size());   // flat-face id per triangle
            std::iota(flat.begin(), flat.end(), 0);
            auto root = [&](int t) { while (flat[size_t(t)] != t) t = flat[size_t(t)] = flat[size_t(flat[size_t(t)])]; return t; };
            for (const auto& kv : edges)
                if (kv.second.n == 2 && tri_normal(kv.second.t1).dot(tri_normal(kv.second.t2)) > 0.999)
                    flat[size_t(root(kv.second.t1))] = root(kv.second.t2);
            std::vector<Join> open_joins;
            for (const Join& j : joins) {
                const Vec3d dir = (j.b - j.a).normalized();
                const bool bridged = std::any_of(joins.begin(), joins.end(), [&](const Join& k) {
                    if (k.out.dot(j.out) > -0.99 || root(k.under) != root(j.under) || (k.a - j.a).dot(j.out) <= 0.0) return false;
                    const double p = (k.a - j.a).dot(dir), q = (k.b - j.a).dot(dir);   // the facing wall must run alongside
                    return std::max(p, q) > 0.0 && std::min(p, q) < (j.b - j.a).norm();
                });
                if (bridged) continue;
                open_joins.push_back(j);
                if (shelf_n++ == 0) shelf_mid = (j.a + j.b) * 0.5;
                if (shelf_tris.size() < 2000) shelf_tris.push_back(j.under);
            }
            joins.swap(open_joins);
        }
        if (shelf_n > 0) {
            const std::string text = format(_u8L("Shelf undersides meeting a wall: %1%. A flat underside prints with sagging. "
                                                "Add a 45 deg chamfer along the join (small shelf) or a triangular gusset (deep shelf)"), shelf_n);
            add_note("shelf_underside", "suggestion", text, shelf_mid, Vec3d(0, 0, -1), shelf_tris);
        }
        if (knife_n > 0) {
            const std::string text = format(_u8L("Knife edges: %1%, sharpest %2% deg. The tip is thinner than one %3% mm line and will not print. "
                                                "Truncate it to a flat of at least %4% mm"), knife_n, num(knife_min_wedge), num(line_width), num(1.5 * line_width));
            add_note("knife_edge", "warning", text, knife_mid, Vec3d(knife_norm), knife_tris);
        }
        if (vert_n > 0) {
            const std::string text = format(_u8L("Sharp vertical edges: %1%. Fillet them (R >= 2 mm) to reduce ringing where the head changes direction"), vert_n);
            add_note("vertical_edge", "suggestion", text, vert_mid, vert_norm, vert_tris);
        }
        if (in_n > 0) {
            const std::string text = format(_u8L("Sharp inside vertical corners (pocket or slot): %1%. Round them (R >= 1 mm) so a crack does not start there under load"), in_n);
            add_note("inside_vertical_edge", "suggestion", text, in_mid, in_norm, in_tris);
        }
        if (base_n > 0) {
            const std::string text = format(_u8L("Sharp inside corners between a wall and a base: %1%. A fillet or 45 deg chamfer strengthens the join"), base_n);
            add_note("base_corner", "suggestion", text, base_mid, base_floor, base_tris);
        }

        // curve_axis. Group triangles into smooth components (union-find over the
        // 2-triangle edges with theta <= 25 deg); a cylinder-like component has a low-rank
        // normal covariance whose smallest eigenvalue (normalised) is ~0 and whose second is
        // substantial, and its axis is the corresponding eigenvector.
        std::vector<int> parent(F.size());
        for (size_t i = 0; i < parent.size(); ++i) parent[i] = int(i);
        std::function<int(int)> root = [&](int x) { while (parent[size_t(x)] != x) { parent[size_t(x)] = parent[size_t(parent[size_t(x)])]; x = parent[size_t(x)]; } return x; };
        for (const auto& kv : edges) {
            const EdgeD& ed = kv.second;
            if (ed.n != 2) continue;
            const Vec3d n1 = tri_normal(ed.t1), n2 = tri_normal(ed.t2);
            if (n1.isZero() || n2.isZero()) continue;
            if (std::acos(std::max(-1.0, std::min(1.0, n1.dot(n2)))) * 180.0 / M_PI <= 25.0) {
                const int r1 = root(ed.t1), r2 = root(ed.t2);
                if (r1 != r2) parent[size_t(r1)] = r2;
            }
        }
        struct CurveComp {
            double area{0}, s{0};      // s = sum of n.(tri centroid)
            Vec3d c{Vec3d::Zero()}, sn{Vec3d::Zero()};   // c: area-weighted centroid sum, sn: sum of normals
            Eigen::Matrix3d cov{Eigen::Matrix3d::Zero()};
            int biggest_tri{-1}; double big_area{0};
            std::vector<int> tris;
        };
        std::map<int, CurveComp> cs;
        for (size_t i = 0; i < F.size(); ++i) {
            const auto& f = F[i];
            const Vec3d p0 = V[f(0)].cast<double>(), p1 = V[f(1)].cast<double>(), p2 = V[f(2)].cast<double>();
            const Vec3d nraw = (p1 - p0).cross(p2 - p0);
            const double nn = nraw.norm();
            if (nn < 1e-12) continue;
            const double a = 0.5 * nn;
            const Vec3d n = nraw / nn;
            const Vec3d cen = (p0 + p1 + p2) / 3.0;
            CurveComp& cc = cs[root(int(i))];
            cc.area += a;
            cc.c += a * cen;
            cc.cov += a * (n * n.transpose());
            cc.s += n.dot(cen);
            cc.sn += n;
            if (a > cc.big_area) { cc.big_area = a; cc.biggest_tri = int(i); }
            if (cc.tris.size() < 2000) cc.tris.push_back(int(i));
        }
        int curve_count = 0;
        for (auto& kv : cs) {
            CurveComp& cc = kv.second;
            if (cc.area < 100.0) continue;
            cc.c /= cc.area;
            // Skip a concave (holed) surface: the mean of normal . (tri centroid - comp centroid) < 0.
            if (cc.s - cc.sn.dot(cc.c) < 0) continue;
            const Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> solver(cc.cov);
            const Eigen::Vector3d ev = solver.eigenvalues();
            const double tr = ev.sum();
            if (tr < 1e-12) continue;
            const double l0n = ev(0) / tr, l1n = ev(1) / tr;
            if (l0n > 0.02 || l1n < 0.15) continue;   // not cylinder-like
            const Eigen::Vector3d axis = solver.eigenvectors().col(0);
            if (std::abs(axis.z()) >= 0.9) {   // a vertical cylinder that is long for its width is weakest across layers; advice only (the load direction is unknown)
                double zlo = 1e30, zhi = -1e30;
                for (int ti : cc.tris) for (int k = 0; k < 3; ++k) { const double z = V[F[size_t(ti)](k)].z(); zlo = std::min(zlo, z); zhi = std::max(zhi, z); }
                const double Lp = zhi - zlo, dia = Lp > 1e-6 ? cc.area / (M_PI * Lp) : 0.0;   // lateral area = pi * d * L
                if (Lp >= 15.0 && dia > 0.5 && Lp / dia >= 4.0) {
                    const auto& pf = F[size_t(cc.biggest_tri)];
                    const Vec3d ppin = (V[pf(0)].cast<double>() + V[pf(1)].cast<double>() + V[pf(2)].cast<double>()) / 3.0;
                    add_note("slender_peg", "suggestion",
                             format(_u8L("Vertical peg %1% x %2% mm: layers split across its width, so it snaps easily. If it carries load, print it lying down"), num(dia), num(Lp)),
                             ppin, tri_normal(cc.biggest_tri), cc.tris);
                }
                continue;
            }
            if (std::abs(axis.z()) >= 0.7) continue;   // axis near-vertical: stair-stepping is not an issue
            const double ang_from_z = std::acos(std::max(0.0, std::min(1.0, std::abs(axis.z())))) * 180.0 / M_PI;
            const Vec3d t_n = tri_normal(cc.biggest_tri);
            const auto& bf = F[size_t(cc.biggest_tri)];
            const Vec3d pin = (V[bf(0)].cast<double>() + V[bf(1)].cast<double>() + V[bf(2)].cast<double>()) / 3.0;
            const std::string text = format(_u8L("Curved surface with its axis %1% deg from Z: layer steps show on it; "
                                                "make the axis vertical if the finish matters"), num(ang_from_z));
            add_note("curve_axis", "suggestion", text, pin, t_n, cc.tris);

            ++curve_count;
            if (curve_count >= 6) break;
        }
    }

    // Floating parts and bed adhesion (print frame, bed = lowest z). Components = triangles joined by shared (welded) vertices.
    {
        double bed = 1e30;
        for (const Vec3f& v : V) bed = std::min(bed, double(v.z()));
        std::map<std::array<long, 3>, int> vid;
        std::vector<int> id(V.size());
        for (size_t i = 0; i < V.size(); ++i) {
            const std::array<long, 3> k{std::lround(V[i].x() * 1000.0), std::lround(V[i].y() * 1000.0), std::lround(V[i].z() * 1000.0)};
            id[i] = vid.emplace(k, int(vid.size())).first->second;
        }
        std::vector<int> par(vid.size());
        for (size_t i = 0; i < par.size(); ++i) par[i] = int(i);
        std::function<int(int)> fnd = [&](int a) { while (par[a] != a) a = par[a] = par[par[a]]; return a; };
        for (const stl_triangle_vertex_indices& f : F) { par[fnd(id[f(0)])] = fnd(id[f(1)]); par[fnd(id[f(1)])] = fnd(id[f(2)]); }
        struct Comp { double z0 = 1e30, z1 = -1e30, x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30; std::vector<int> tris; };
        std::map<int, Comp> comps;
        for (size_t i = 0; i < F.size(); ++i) {
            Comp& c = comps[fnd(id[F[i](0)])];
            c.tris.push_back(int(i));
            for (int k = 0; k < 3; ++k) {
                const Vec3f& v = V[F[i](k)];
                c.z0 = std::min(c.z0, double(v.z())); c.z1 = std::max(c.z1, double(v.z()));
                c.x0 = std::min(c.x0, double(v.x())); c.x1 = std::max(c.x1, double(v.x()));
                c.y0 = std::min(c.y0, double(v.y())); c.y1 = std::max(c.y1, double(v.y()));
            }
        }
        // A component floats when it is above the bed and no other component reaches up to its lowest point under its footprint.
        // bounding-box footprint test; a component hooked over another's corner can be missed.
        int floating = 0;
        for (const auto& kv : comps) {
            const Comp& c = kv.second;
            if (c.z0 - bed < 0.1) continue;
            bool held = false;
            for (const auto& ov : comps) {
                if (ov.first == kv.first) continue;
                const Comp& o = ov.second;
                if (o.z1 >= c.z0 - 0.1 && o.z0 <= c.z0 && o.x0 <= c.x1 && o.x1 >= c.x0 && o.y0 <= c.y1 && o.y1 >= c.y0) { held = true; break; }
            }
            if (held || floating >= 6) continue;
            ++floating;
            std::vector<int> tr = c.tris;
            if (tr.size() > 2000) tr.resize(2000);
            add_note("floating_part", "warning",
                     format(_u8L("A part floats %1% mm above the bed with nothing under it: it will not print; connect it to the model or add a support"), num(c.z0 - bed)),
                     Vec3d(0.5 * (c.x0 + c.x1), 0.5 * (c.y0 + c.y1), c.z0), Vec3d(0, 0, -1), tr);
        }

        // Bed adhesion: the area (and narrowest side) of what touches the bed.
        double area = 0, x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
        Vec3d ctr(0, 0, 0);
        std::vector<int> btris;
        for (size_t i = 0; i < F.size(); ++i) {
            const Vec3d p0 = V[F[i](0)].cast<double>(), p1 = V[F[i](1)].cast<double>(), p2 = V[F[i](2)].cast<double>();
            if (std::max(std::max(p0.z(), p1.z()), p2.z()) - bed > 0.05) continue;
            const Vec3d nv = (p1 - p0).cross(p2 - p0);
            const double nn = nv.norm();
            if (nn < 1e-12 || nv.z() / nn > -0.99) continue;
            const double a = 0.5 * nn;
            area += a; ctr += a * ((p0 + p1 + p2) / 3.0);
            for (const Vec3d& q : {p0, p1, p2}) { x0 = std::min(x0, q.x()); x1 = std::max(x1, q.x()); y0 = std::min(y0, q.y()); y1 = std::max(y1, q.y()); }
            if (btris.size() < 2000) btris.push_back(int(i));
        }
        // 100 mm2 / 3 mm are rule-of-thumb limits for PLA/PETG on a textured plate; the bbox side misjudges a ring.
        if (!F.empty() && (area < 100.0 || std::min(x1 - x0, y1 - y0) < 3.0)) {
            const Vec3d at = area > 1e-6 ? Vec3d(ctr.x() / area, ctr.y() / area, bed) : Vec3d(0.0, 0.0, bed);
            add_note("bed_adhesion", "warning",
                     area > 1e-6 ? format(_u8L("Only %1% mm2 touches the bed (narrowest side %2% mm): it may peel off; use a brim, a wider base or a larger first-layer contact"),
                                          num(area), num(std::min(x1 - x0, y1 - y0)))
                                 : _u8L("Nothing flat touches the bed: use a brim or a flat base"),
                     at, Vec3d(0, 0, -1), btris);
        }
    }

    // a rounded surface facing the bed. Overhanging triangles joined by shared vertices; a component whose slope varies a lot is a curve.
    {
        std::map<std::array<long, 3>, int> vid;
        std::vector<int> id(V.size());
        for (size_t i = 0; i < V.size(); ++i) {
            const std::array<long, 3> k{std::lround(V[i].x() * 1000.0), std::lround(V[i].y() * 1000.0), std::lround(V[i].z() * 1000.0)};
            id[i] = vid.emplace(k, int(vid.size())).first->second;
        }
        std::vector<int> parent(vid.size());
        for (size_t i = 0; i < parent.size(); ++i) parent[i] = int(i);
        std::function<int(int)> root = [&](int x) { while (parent[size_t(x)] != x) { parent[size_t(x)] = parent[size_t(parent[size_t(x)])]; x = parent[size_t(x)]; } return x; };
        const double zmin = m.bounding_box().min.z();
        struct Comp { double area{0}, a0{1e9}, a1{-1e9}, z0{1e30}, z1{-1e30}, pa{0}; Vec3d p{Vec3d::Zero()}, pn{Vec3d::Zero()}; std::vector<int> tris; };
        std::map<int, Comp> comps;
        std::vector<std::array<int, 4>> tris;   // v0, v1, v2, kept
        for (const stl_triangle_vertex_indices& f : F) {
            const Vec3d p0 = V[f(0)].cast<double>(), p1 = V[f(1)].cast<double>(), p2 = V[f(2)].cast<double>();
            const Vec3d n = (p1 - p0).cross(p2 - p0);
            const double nn = n.norm();
            const double nz = nn > 1e-12 ? n.z() / nn : 0.0;
            const bool keep = nn > 1e-12 && nz < 0 && -nz > cos_lim * 0.5 && !((p0.z() + p1.z() + p2.z()) / 3.0 - zmin < 0.05 && -nz > 0.99);
            tris.push_back({id[f(0)], id[f(1)], id[f(2)], keep ? 1 : 0});
            if (keep) { parent[size_t(root(id[f(1)]))] = root(id[f(0)]); parent[size_t(root(id[f(2)]))] = root(id[f(0)]); }
        }
        size_t ti = 0;
        for (const stl_triangle_vertex_indices& f : F) {
            const auto& t = tris[ti++];
            if (!t[3]) continue;
            const Vec3d p0 = V[f(0)].cast<double>(), p1 = V[f(1)].cast<double>(), p2 = V[f(2)].cast<double>();
            const Vec3d n = (p1 - p0).cross(p2 - p0);
            const double nn = n.norm(), a = 0.5 * nn, deg = std::acos(std::min(1.0, -n.z() / nn)) * 180.0 / M_PI;   // angle from straight down
            Comp& c = comps[root(t[0])];
            c.area += a; c.a0 = std::min(c.a0, deg); c.a1 = std::max(c.a1, deg);
            if (a > c.pa) { c.pa = a; c.p = (p0 + p1 + p2) / 3.0; c.pn = n / nn; }
            if (c.tris.size() < 2000) c.tris.push_back(int(ti - 1));
            c.z0 = std::min(c.z0, std::min({p0.z(), p1.z(), p2.z()})); c.z1 = std::max(c.z1, std::max({p0.z(), p1.z(), p2.z()}));
        }

        for (const auto& kv : comps) {
            const Comp& c = kv.second;
            // a planar sloped face (e.g. a chamfer) that is neither a flat roof
            // (<=3 deg from straight down) nor at/above the overhang limit is still an
            // overhang; a chamfer there must be 45 deg or steeper to print without support.
            // reuse the component fields already gathered for the rounded branch.
            if (c.area >= 2.0 && c.a1 - c.a0 < 3.0 && c.a0 > 3.0 && c.a1 < 90.0 - ang - 0.5) {   // 0.5 deg slack: an exact 45 deg chamfer (our own elephant_foot fix) is the limit, not over it
                if (bore_r > 0 && c.z1 - c.z0 <= bore_r * 1.05) continue;   // the roof arc of a horizontal bore: under horizontal_holes
                const double from_vert = 90.0 - 0.5 * (c.a0 + c.a1);
                const std::string text = format(_u8L("Sloped face %1% deg from vertical overhangs (limit %2%): make this chamfer 45 deg or steeper so it prints without support"),
                                                num(from_vert), num(ang));
                add_note("steep_chamfer", "warning", text, c.p, c.pn, c.tris);

                continue;
            }
            if (c.area < 4.0 || c.a1 - c.a0 < 12.0 || c.a1 < 90.0 - ang) continue;   // flat, tiny, or never steep enough to matter
            if (bore_r > 0 && c.z1 - c.z0 <= bore_r * 1.05) continue;                 // the roof arc of a horizontal bore: reported under horizontal_holes
            add_note("fillet_from_below", "suggestion", _u8L("A rounded surface faces the bed: an equal 45 deg chamfer prints cleaner"), c.p, c.pn, c.tris);
        }
    }

    // wall thickness against the extrusion line width. Rays from sampled side faces inward to the opposite surface,
    // plus downward-facing bore-roof faces: a horizontal bore under a flat top leaves a thin lid over the bore
    // that side-face rays miss (their normals are near-vertical).
    {
        AABBMesh am(m);
        const double zmin = m.bounding_box().min.z();
        auto is_roof = [&](const Vec3d& p0, const Vec3d& p1, const Vec3d& p2) {
            // a downward-facing (bore-roof) face off the bed: the roof arc of a horizontal bore
            const Vec3d n = (p1 - p0).cross(p2 - p0);
            const double nn = n.norm();
            if (nn < 1e-9) return false;
            const double nz_n = n.z() / nn;
            const Vec3d c = (p0 + p1 + p2) / 3.0;
            return nz_n < -0.3 && !(c.z() - zmin < 0.05 && -nz_n > 0.99);
        };
        size_t side = 0, roof = 0;
        for (const stl_triangle_vertex_indices& f : F) {
            const Vec3d p0 = V[f(0)].cast<double>(), p1 = V[f(1)].cast<double>(), p2 = V[f(2)].cast<double>();
            const Vec3d n = (p1 - p0).cross(p2 - p0);
            const double nn = n.norm();
            if (nn < 1e-9 || 0.5 * nn < 0.2) continue;
            if (std::abs(n.z()) / nn < 0.3) ++side;
            else if (is_roof(p0, p1, p2)) ++roof;
        }
        const size_t stride = std::max<size_t>(1, (side + roof) / 1200);
        size_t seen = 0, thin = 0, fi = 0;
        double tmin = 1e30;
        Vec3d tat = Vec3d::Zero(), tat_n = Vec3d::Zero();   // where the thinnest wall was measured
        std::vector<int> thin_tris;   // faces whose measured wall is under 2 line widths (first 2000)
        for (const stl_triangle_vertex_indices& f : F) {
            const size_t fidx = fi++;
            const Vec3d p0 = V[f(0)].cast<double>(), p1 = V[f(1)].cast<double>(), p2 = V[f(2)].cast<double>();
            const Vec3d n = (p1 - p0).cross(p2 - p0);
            const double nn = n.norm();
            if (nn < 1e-9 || 0.5 * nn < 0.2) continue;
            const double nz_n = n.z() / nn;
            if (std::abs(nz_n) >= 0.3 && !is_roof(p0, p1, p2)) continue;
            if (seen++ % stride) continue;
            const Vec3d nu = n / nn, c = (p0 + p1 + p2) / 3.0;
            // same query as side faces: offset slightly along the inward normal, cast the opposite way to the far surface
            const AABBMesh::hit_result h = am.query_ray_hit(c - nu * 0.02, -nu);
            if (!h.is_hit()) continue;
            const double t = h.distance() + 0.02;
            if (t > 10.0 * line_width) continue;   // a block, not a wall
            if (t < tmin) { tmin = t; tat = c; tat_n = nu; }
            // exactly 2 lines is solid; float mesh vertices measure it a hair under
            if (t < 2.0 * line_width - 1e-3) { ++thin; if (thin_tris.size() < 2000) thin_tris.push_back(int(fidx)); }
        }

        if (thin > 0)
            add_note("thin_wall", "warning",
                     format(_u8L("Wall %1% mm thick: under 2 line widths (%2% mm), it will not print solid"), num(tmin), num(2 * line_width)),
                     tat, tat_n, thin_tris);
    }

    // strokes thinner than one extrusion line vanish in the slice. Open each glyph region by line_width (erode then dilate
    // by half of it): what the opening drops is what the nozzle cannot print. Fires when >=10 % of the glyph area is lost.
    for (size_t i = 0; i < doc.features.size(); ++i) {
        const CadFeature& f = doc.features[i];
        if (!f.is_text() || !f.enabled || f.imported_regions.empty() || line_width <= 0) continue;
        ExPolygons glyphs;
        for (const auto& region : f.imported_regions) {
            ExPolygon ex;
            for (size_t k = 0; k < region.size(); ++k) {
                Polygon pl;
                for (const Vec2d& v : region[k])
                    pl.points.emplace_back(coord_t(scale_(v.x() * f.import_scale_x + f.import_offset.x())), coord_t(scale_(v.y() * f.import_scale_y + f.import_offset.y())));
                if (pl.points.size() < 3) continue;
                if (k == 0) { ex.contour = pl; ex.contour.make_counter_clockwise(); }
                else        { ex.holes.push_back(pl); ex.holes.back().make_clockwise(); }
            }
            if (ex.contour.points.size() >= 3) glyphs.push_back(std::move(ex));
        }
        double a0 = 0; for (const ExPolygon& e : glyphs) a0 += e.area();
        if (a0 <= 0) continue;
        double a1 = 0; for (const ExPolygon& e : offset2_ex(glyphs, -float(scale_(line_width * 0.5)), float(scale_(line_width * 0.5)))) a1 += e.area();
        const double lost = 100.0 * (1.0 - a1 / a0);
        if (lost >= 10.0) {
            add_global("thin_text", true,
                       format(_u8L("Text \"%1%\" has strokes thinner than the %2% mm line: %3%%% of the glyph area will not print. "
                                   "Use a bolder font or a larger text height"), f.text_string, num(line_width), num(std::round(lost))));
        }
    }

    // Parts meant to fit each other need a gap: this body against the others, as the design places them.
    for (int j = 0; j < int(doc.bodies.size()) && j < 12; ++j) {
        if (j == body || doc.bodies[j].shape.IsNull() || doc.bodies[body].shape.IsNull()) continue;
        BRepExtrema_DistShapeShape dist(doc.bodies[body].shape, doc.bodies[j].shape);
        if (!dist.IsDone()) continue;
        const double d = dist.Value();
        if (d > 1e-6 && d < opt.clearance - 1e-9)
            add_global("tight_pair", true,
                       format(_u8L("Bodies %1% and %2% are %3% mm apart: fitted parts need about %4% mm of clearance"), body, j, num(d), num(opt.clearance)));
    }

    if (opt.bed.x() > 0 && opt.bed.y() > 0 && opt.bed.z() > 0) {
        const Vec3d sz = m.bounding_box().size();
        const Vec3d b  = opt.bed;
        if (sz.z() > b.z() || !((sz.x() <= b.x() && sz.y() <= b.y()) || (sz.x() <= b.y() && sz.y() <= b.x())))
            add_global("exceeds_bed", true,
                       format(_u8L("The part (%1% x %2% x %3% mm) does not fit the %4% x %5% x %6% mm build volume: split it or lay it diagonally"),
                              num(sz.x()), num(sz.y()), num(sz.z()), num(b.x()), num(b.y()), num(b.z())));
    }
    return out;
}
}} // namespace Slic3r::PrintCheck
