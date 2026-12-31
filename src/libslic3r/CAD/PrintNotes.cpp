#include "libslic3r/CAD/WallPattern.hpp"
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS_Face.hxx>
#include "PrintCheck.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <iomanip>
#include <locale>
#include <map>
#include <math.h>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <TopoDS_Face.hxx>

#include "CadDocument.hpp"
#include "GeometryEngine.hpp"
#include "libslic3r/AABBMesh.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PrintConfig.hpp"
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

constexpr size_t kMaxTint = 2000;   // faces a note tints

struct UnionFind {
    std::vector<int> parent;
    explicit UnionFind(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), 0); }
    int find(int x)
    {
        while (parent[size_t(x)] != x)
            x = parent[size_t(x)] = parent[size_t(parent[size_t(x)])];
        return x;
    }
    void join(int a, int b) { parent[size_t(find(a))] = find(b); }
};

// An edge of the welded mesh.
struct Edge {
    int n{0}, forward{0};   // triangles on it, and how many of them traverse it from the lower vertex
    int t1{-1}, t2{-1};     // the first two
    int a{-1}, b{-1};       // as the first one traverses it
};

// An edge between two faces. Convex or concave is read from the sign of (n1 x n2).(b - a).
struct Corner {
    int    t1, t2;
    Vec3d  a, b, mid, dir, n1, n2;
    double length, theta;   // theta: between the normals, degrees
    bool   convex;
    bool   cavity;          // on the wall of a sealed void: nothing there can be rounded or seen
};

// What faces down at one height: its area, box, biggest triangle (where the pin goes) and every triangle.
struct Roof {
    double                            area{0}, x0{1e30}, y0{1e30}, x1{-1e30}, y1{-1e30}, biggest{0}, span{0};
    Vec3d                             at{Vec3d::Zero()}, normal{Vec3d::Zero()};
    std::vector<int>                  tris;
    std::vector<std::array<float, 6>> xy;
};

// A horizontal hole: the cylinder faces that share an axis line and radius.
struct Bore { Vec3d base, axis; double r, lo, hi, area; };

// A smooth convex patch that bends about one axis.
struct Barrel { double area; Vec3d axis, pin, normal; std::vector<int> tris; };

// A patch of faces that lean over the bed; a0 / a1: the range of their angle from straight down.
struct Under {
    double           area{0}, a0{1e9}, a1{-1e9}, z0{1e30}, z1{-1e30}, biggest{0};
    Vec3d            at{Vec3d::Zero()}, normal{Vec3d::Zero()};
    std::vector<int> tris;
};

// The body as the checks read it, with what more than one of them needs worked out once.
struct Part {
    const CadDocument&  doc;
    const int           body;
    const TriangleMesh& mesh;
    const Transform3d&  placement;
    const Options&      opt;
    const std::vector<stl_vertex>&                  V;
    const std::vector<stl_triangle_vertex_indices>& F;
    double zmin{0}, height{0}, cos_limit{0};

    std::vector<int>                    id;        // welded vertex of each mesh vertex
    std::vector<Vec3d>                  pos;       // position of each welded vertex
    std::map<std::pair<int, int>, Edge> edges;     // by welded vertex pair
    std::vector<Vec3d>                  normals;   // per triangle; zero for a degenerate one
    std::vector<double>                 areas;
    std::vector<Corner>                 corners;
    std::vector<Roof>                   roofs;     // flat, off the bed, largest first, at most six
    std::vector<Bore>                   bores;
    double                              bore_r{0};
    std::vector<Barrel>                 barrels;
    std::vector<Under>                  unders;

    Part(const CadDocument& doc, int body, const TriangleMesh& mesh, const Transform3d& placement, const Options& opt)
        : doc(doc), body(body), mesh(mesh), placement(placement), opt(opt), V(mesh.its.vertices), F(mesh.its.indices)
    {
        const BoundingBoxf3 box = mesh.bounding_box();
        zmin      = box.min.z();
        height    = box.max.z() - zmin;
        cos_limit = std::cos((90.0 - opt.overhang_angle) * M_PI / 180.0);
        weld();
        find_corners();
        find_roofs();
        find_bores();
        find_barrels();
        find_unders();
    }

    Vec3d point(int tri, int k) const { return V[size_t(F[size_t(tri)](k))].cast<double>(); }
    int   vertex(int tri, int k) const { return id[size_t(F[size_t(tri)](k))]; }
    Vec3d centre(int tri) const { return (point(tri, 0) + point(tri, 1) + point(tri, 2)) / 3.0; }
    // Flat on the lowest level: bed contact, not overhang.
    bool  on_bed(int tri) const { return centre(tri).z() - zmin < 0.05 && normals[size_t(tri)].z() < -0.99; }

private:
    void weld()   // vertices that agree to 1e-3 mm are one
    {
        std::map<std::array<long, 3>, int> seen;
        id.resize(V.size());
        for (size_t i = 0; i < V.size(); ++i) {
            const std::array<long, 3> k{std::lround(V[i].x() * 1000.0), std::lround(V[i].y() * 1000.0), std::lround(V[i].z() * 1000.0)};
            id[i] = seen.emplace(k, int(seen.size())).first->second;
        }
        pos.resize(seen.size());
        for (size_t i = 0; i < V.size(); ++i)
            pos[size_t(id[i])] = V[i].cast<double>();
        for (int i = 0; i < int(F.size()); ++i) {
            const Vec3d  n  = (point(i, 1) - point(i, 0)).cross(point(i, 2) - point(i, 0));
            const double nn = n.norm();
            normals.push_back(nn > 1e-12 ? Vec3d(n / nn) : Vec3d(Vec3d::Zero()));
            areas.push_back(nn > 1e-12 ? 0.5 * nn : 0.0);
            for (int e = 0; e < 3; ++e) {
                const int u = vertex(i, e), v = vertex(i, (e + 1) % 3);
                if (u == v) continue;   // degenerate edge
                Edge& ed = edges[{std::min(u, v), std::max(u, v)}];
                ++ed.n;
                if (u < v) ++ed.forward;
                if (ed.t1 < 0) { ed.t1 = i; ed.a = u; ed.b = v; }
                else if (ed.t2 < 0 && ed.t1 != i) ed.t2 = i;
            }
        }
    }

    void find_corners()
    {
        // The walls of a sealed cavity are a shell of their own, wound inwards (negative volume).
        UnionFind shell(F.size());
        for (const auto& kv : edges)
            if (kv.second.n == 2) shell.join(kv.second.t1, kv.second.t2);
        std::vector<double> volume(F.size(), 0.0);
        for (int t = 0; t < int(F.size()); ++t)
            volume[size_t(shell.find(t))] += point(t, 0).dot(point(t, 1).cross(point(t, 2)));
        for (const auto& kv : edges) {
            const Edge& ed = kv.second;
            if (ed.n != 2) continue;
            const Vec3d &n1 = normals[size_t(ed.t1)], &n2 = normals[size_t(ed.t2)];
            if (n1.isZero() || n2.isZero()) continue;
            const Vec3d  a = pos[size_t(ed.a)], b = pos[size_t(ed.b)], d = b - a;
            const double length = d.norm();
            if (length < 1e-9) continue;
            corners.push_back({ed.t1, ed.t2, a, b, (a + b) * 0.5, d / length, n1, n2, length,
                               std::acos(std::max(-1.0, std::min(1.0, n1.dot(n2)))) * 180.0 / M_PI, n1.cross(n2).dot(d) > 0.0,
                               volume[size_t(shell.find(ed.t1))] < 0.0});
        }
    }

    void find_roofs()   // the down-facing area gathered by height
    {
        std::map<long, Roof> by_height;
        for (int i = 0; i < int(F.size()); ++i) {
            const double a = areas[size_t(i)], zc = centre(i).z();
            // a roof is flat (sloped faces are steep_chamfer's), and off the bed
            if (a < 1e-12 || -normals[size_t(i)].z() < 0.999 || zc - zmin < 0.05) continue;
            Roof& r = by_height[std::lround(zc * 10.0)];
            r.area += a;
            if (a > r.biggest) {
                r.biggest = a;
                r.at      = centre(i);
                r.normal  = normals[size_t(i)];
            }
            r.tris.push_back(i);
            const Vec3d p0 = point(i, 0), p1 = point(i, 1), p2 = point(i, 2);
            r.xy.push_back({float(p0.x()), float(p0.y()), float(p1.x()), float(p1.y()), float(p2.x()), float(p2.y())});
            for (const Vec3d& q : {p0, p1, p2}) {
                r.x0 = std::min(r.x0, q.x()); r.y0 = std::min(r.y0, q.y());
                r.x1 = std::max(r.x1, q.x()); r.y1 = std::max(r.y1, q.y());
            }
        }
        for (auto& kv : by_height)
            roofs.push_back(std::move(kv.second));
        std::sort(roofs.begin(), roofs.end(), [](const Roof& a, const Roof& b) { return a.area > b.area; });
        if (roofs.size() > 6) roofs.resize(6);
        for (Roof& r : roofs)
            r.span = inscribed_span(r.xy, r.x0, r.y0, r.x1, r.y1);
    }

    // A bore is split into several cylinder faces: group the faces that share an axis line and radius.
    void find_bores()
    {
        for (const TopoDS_Face& f : GeometryEngine::faces_of(doc.bodies[size_t(body)].shape)) {
            const GeometryEngine::CylinderFace cyl = GeometryEngine::cylinder_of_face(f);
            if (!cyl.ok || !cyl.internal) continue;
            const Vec3d axis = (placement.linear() * cyl.axis).normalized();
            const Vec3d base = placement * cyl.base;
            if (std::abs(axis.z()) > 0.5) continue;   // closer to vertical than horizontal: prints round
            GProp_GProps sp;
            BRepGProp::SurfaceProperties(f, sp);
            const auto same = std::find_if(bores.begin(), bores.end(), [&](const Bore& o) {
                const Vec3d d = base - o.base;
                return std::abs(o.axis.dot(axis)) > 0.999 && std::abs(o.r - cyl.radius) < 1e-6 &&
                       (d - o.axis * d.dot(o.axis)).norm() < 1e-4;
            });
            if (same == bores.end()) {
                bores.push_back({base, axis, cyl.radius, 0.0, cyl.height, sp.Mass()});
                continue;
            }
            const Vec3d  d = base - same->base;
            const double start = d.dot(same->axis), end = (d + axis * cyl.height).dot(same->axis);
            same->lo = std::min({same->lo, start, end});
            same->hi = std::max({same->hi, start, end});
            same->area += sp.Mass();
        }
        for (const Bore& o : bores)
            bore_r = std::max(bore_r, o.r);
    }

    // Triangles joined across edges under 25 degrees. A cylinder-like patch has a low-rank normal covariance whose
    // smallest eigenvalue (normalised) is ~0 and whose second is substantial; its axis is that first eigenvector.
    void find_barrels()
    {
        UnionFind smooth(F.size());
        for (const Corner& c : corners)
            if (c.theta <= 25.0) smooth.join(c.t1, c.t2);
        struct Patch {
            double area{0}, s{0};   // s: sum of n.(tri centroid)
            Vec3d  c{Vec3d::Zero()}, sn{Vec3d::Zero()};   // area-weighted centroid sum, sum of normals
            Eigen::Matrix3d  cov{Eigen::Matrix3d::Zero()};
            int              biggest{-1};
            double           biggest_area{0};
            std::vector<int> tris;
        };
        std::map<int, Patch> patches;
        for (int i = 0; i < int(F.size()); ++i) {
            const double a = areas[size_t(i)];
            if (a <= 0) continue;
            const Vec3d& n   = normals[size_t(i)];
            const Vec3d  cen = centre(i);
            Patch&       p   = patches[smooth.find(i)];
            p.area += a;
            p.c += a * cen;
            p.cov += a * (n * n.transpose());
            p.s += n.dot(cen);
            p.sn += n;
            if (a > p.biggest_area) { p.biggest_area = a; p.biggest = i; }
            p.tris.push_back(i);
        }
        for (auto& kv : patches) {
            Patch& p = kv.second;
            if (p.area < 100.0) continue;
            p.c /= p.area;
            // Skip a concave (holed) surface: the mean of normal . (tri centroid - patch centroid) < 0.
            if (p.s - p.sn.dot(p.c) < 0) continue;
            const Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> solver(p.cov);
            const Eigen::Vector3d ev = solver.eigenvalues();
            const double          tr = ev.sum();
            if (tr < 1e-12 || ev(0) / tr > 0.02 || ev(1) / tr < 0.15) continue;   // not cylinder-like
            barrels.push_back({p.area, solver.eigenvectors().col(0), centre(p.biggest), normals[size_t(p.biggest)], std::move(p.tris)});
        }
    }

    // Overhanging triangles joined by shared vertices; a patch whose slope varies a lot is a curve.
    void find_unders()
    {
        UnionFind         joined(pos.size());
        std::vector<bool> kept(F.size(), false);
        for (int i = 0; i < int(F.size()); ++i) {
            const double nz = normals[size_t(i)].z();
            if (nz >= 0 || -nz <= cos_limit * 0.5 || on_bed(i)) continue;
            kept[size_t(i)] = true;
            joined.join(vertex(i, 1), vertex(i, 0));
            joined.join(vertex(i, 2), vertex(i, 0));
        }
        std::map<int, Under> patches;
        for (int i = 0; i < int(F.size()); ++i) {
            if (!kept[size_t(i)]) continue;
            const double a   = areas[size_t(i)];
            const double deg = std::acos(std::min(1.0, -normals[size_t(i)].z())) * 180.0 / M_PI;
            Under&       u   = patches[joined.find(vertex(i, 0))];
            u.area += a;
            u.a0 = std::min(u.a0, deg);
            u.a1 = std::max(u.a1, deg);
            if (a > u.biggest) { u.biggest = a; u.at = centre(i); u.normal = normals[size_t(i)]; }
            u.tris.push_back(i);
            for (int k = 0; k < 3; ++k) {
                u.z0 = std::min(u.z0, point(i, k).z());
                u.z1 = std::max(u.z1, point(i, k).z());
            }
        }
        for (auto& kv : patches)
            unders.push_back(std::move(kv.second));
    }
};

// Where a check writes its notes: kind and severity come from its row in the table below.
struct Out {
    std::vector<Note>& notes;
    const Kind&        kind;

    Note& add(const std::string& text) const
    {
        Note n;
        n.kind    = kind.name;
        n.warning = kind.warning;
        n.text    = text;
        notes.push_back(std::move(n));
        return notes.back();
    }
    Note& add(const std::string& text, const Vec3d& at, const Vec3d& normal, std::vector<int> tris = {}) const
    {
        if (tris.size() > kMaxTint) tris.resize(kMaxTint);
        Note& n  = add(text);
        n.at     = at;
        n.normal = normal;
        n.tris   = std::move(tris);
        return n;
    }
};

// The edges a corner check picked: how many, where to pin and which faces to tint.
struct Picked {
    int              count{0};
    double           best{-1e30};
    Vec3d            at{Vec3d::Zero()}, normal{Vec3d::Zero()};
    std::vector<int> tris;

    // The pin goes to the highest score, the first of equals.
    void add(double score, const Vec3d& where, const Vec3d& facing, std::initializer_list<int> faces)
    {
        ++count;
        tris.insert(tris.end(), faces);
        if (score > best) { best = score; at = where; normal = facing; }
    }
};

void long_bridge(const Part& p, const Out& out)
{
    for (const Roof& r : p.roofs)
        if (r.span > p.opt.bridge_max) {
            Note& n = out.add(format(_u8L("Flat roof spans %1% mm (over %2%): add ribs or staggered triangles under it"), num(r.span), num(p.opt.bridge_max)),
                              r.at, r.normal, r.tris);
            n.value = r.span;
            n.limit = p.opt.bridge_max;
        }
}

void sacrificial_layer(const Part& p, const Out& out)
{
    for (const Roof& r : p.roofs)
        if (r.span > 5.0 && r.span <= p.opt.bridge_max) {
            Note& n = out.add(format(_u8L("A %1% mm roof: a one-layer sacrificial membrane under it bridges cleanly"), num(r.span)), r.at, r.normal, r.tris);
            n.value = r.span;
            n.limit = p.opt.bridge_max;
            return;   // the biggest roof only: a curve's slices must not each get one
        }
}

void small_overhang(const Part& p, const Out& out)
{
    const double limit = std::min(5.0, p.opt.bridge_max);
    int          found = 0;
    for (const Roof& r : p.roofs)
        if (r.span > 0.5 && r.span <= limit && found++ < 3) {
            Note& n = out.add(format(_u8L("A %1% mm overhang: it bridges without support"), num(r.span)), r.at, r.normal, r.tris);
            n.value = r.span;
            n.limit = limit;
        }
}

void horizontal_hole(const Part& p, const Out& out)
{
    for (const Bore& o : p.bores) {
        // A bore whose faces cover less than 90 % of the cylinder already has its roof cut away (teardrop).
        const double full = 2 * M_PI * o.r * (o.hi - o.lo);
        if (full > 0 && o.area < 0.9 * full) continue;
        out.add(format(_u8L("Horizontal hole d=%1% mm: use a teardrop profile"), num(2 * o.r)),
                o.base + o.axis * (0.5 * (o.lo + o.hi)) + Vec3d::UnitZ() * o.r, -Vec3d::UnitZ())
            .value = 2 * o.r;
    }
}

// The six axis-aligned ways up, ranked by overhang area (bed contact breaks ties).
void orientation(const Part& p, const Out& out)
{
    struct Way { Vec3d up; double over, bed; };
    std::vector<Way> ways;
    for (const Vec3d& u : {Vec3d(0, 0, 1), Vec3d(0, 0, -1), Vec3d(1, 0, 0), Vec3d(-1, 0, 0), Vec3d(0, 1, 0), Vec3d(0, -1, 0)}) {
        double lo = 1e30;
        for (const Vec3f& v : p.V)
            lo = std::min(lo, v.cast<double>().dot(u));
        double over = 0, bed = 0;
        for (int i = 0; i < int(p.F.size()); ++i) {
            const double nu = p.normals[size_t(i)].dot(u);
            if (nu >= -1e-9) continue;
            if (p.centre(i).dot(u) - lo < 0.05 && -nu > 0.99) { bed += p.areas[size_t(i)]; continue; }
            if (-nu > p.cos_limit + 1e-3) over += p.areas[size_t(i)];
        }
        ways.push_back({u, over, bed});
    }
    size_t best = 0;
    for (size_t i = 1; i < ways.size(); ++i)
        if (ways[i].over < ways[best].over - 1e-6 || (std::abs(ways[i].over - ways[best].over) < 1e-6 && ways[i].bed > ways[best].bed)) best = i;
    if (best == 0 || ways[best].over >= 0.7 * ways[0].over - 1.0) return;
    const Vec3d&      up   = ways[best].up;
    const std::string face = std::string(up.sum() > 0 ? "+" : "-") + (up.x() != 0 ? "X" : up.y() != 0 ? "Y" : "Z");
    out.add(format(_u8L("Printing with the part's %1% direction up cuts the overhang from %2% to %3% mm2"), face, num(ways[0].over), num(ways[best].over)));
}

// A large flat first layer with sharp corners lifts at the corners; round them or add mouse ears.
void warp_risk(const Part& p, const Out& out)
{
    // hard thresholds for the heuristic; tune here if a real part mis-fires.
    constexpr double kWarpSpanMM   = 50.0;    // max footprint span below which corners won't lift
    constexpr double kWarpAreaMM2  = 600.0;   // bed contact below which the risk is moot
    constexpr double kWarpSharpDeg = 120.0;   // hull corner below this counts as sharp

    std::vector<Vec2d> pts;   // bed footprint (x,y) in the print frame
    std::vector<int>   bed_tris;
    double             bed_area = 0.0;
    for (int i = 0; i < int(p.F.size()); ++i) {
        if (!p.on_bed(i)) continue;
        bed_area += p.areas[size_t(i)];
        for (int k = 0; k < 3; ++k)
            pts.emplace_back(p.point(i, k).x(), p.point(i, k).y());
        bed_tris.push_back(i);
    }
    if (pts.size() < 3 || bed_area < kWarpAreaMM2) return;
    // Convex hull of the bed footprint (monotone chain).
    const auto cross2 = [](const Vec2d& o, const Vec2d& a, const Vec2d& b) {
        return (a.x() - o.x()) * (b.y() - o.y()) - (a.y() - o.y()) * (b.x() - o.x());
    };
    std::sort(pts.begin(), pts.end(), [](const Vec2d& a, const Vec2d& b) { return a.x() < b.x() || (a.x() == b.x() && a.y() < b.y()); });
    std::vector<Vec2d> hull;
    for (const Vec2d& q : pts) {
        while (hull.size() >= 2 && cross2(hull[hull.size() - 2], hull.back(), q) <= 0) hull.pop_back();
        hull.push_back(q);
    }
    const size_t lower = hull.size() + 1;
    for (size_t j = pts.size(); j-- > 0;) {
        while (hull.size() >= lower && cross2(hull[hull.size() - 2], hull.back(), pts[j]) <= 0) hull.pop_back();
        hull.push_back(pts[j]);
    }
    hull.pop_back();
    if (hull.size() < 3) return;
    const BoundingBoxf box(hull);
    const double       dx = box.size().x(), dy = box.size().y(), span = std::max(dx, dy);
    // Interior angle at each hull vertex; a sharp corner can lift and warp.
    size_t worst     = 0;
    double worst_ang = 1e9;
    for (size_t j = 0; j < hull.size(); ++j) {
        const Vec2d  u = hull[(j + hull.size() - 1) % hull.size()] - hull[j], v = hull[(j + 1) % hull.size()] - hull[j];
        const double corner_deg = std::acos(std::min(1.0, std::max(-1.0, u.dot(v) / (u.norm() * v.norm())))) * 180.0 / M_PI;
        if (corner_deg < worst_ang) { worst_ang = corner_deg; worst = j; }
    }
    if (worst_ang >= kWarpSharpDeg || span < kWarpSpanMM) return;
    Note& n = out.add(format(_u8L("Flat first layer %1% x %2% mm with sharp corners: the corners may lift (warping). "
                                  "Round them (R >= 3 mm) or add mouse ears (disc 10 mm, 0.3 mm thick)"), num(dx), num(dy)),
                      Vec3d(hull[worst].x(), hull[worst].y(), p.zmin), Vec3d(0, 0, -1), bed_tris);
    n.value = span;
    n.limit = kWarpSpanMM;
}

// Gaps (open edges), non-manifold edges and reversed faces (inconsistent winding) make the slicer fail or print holes.
void mesh_integrity(const Part& p, const Out& out)
{
    int              open = 0, nonmanifold = 0, flipped = 0;
    Vec3d            first_at = Vec3d::Zero();
    std::vector<int> tris;
    for (const auto& kv : p.edges) {
        const Edge& e       = kv.second;
        const bool  is_open = e.n == 1, bad_manifold = e.n > 2, bad_winding = e.n == 2 && e.forward != 1;
        if (!is_open && !bad_manifold && !bad_winding) continue;
        if (tris.empty()) first_at = (p.pos[size_t(e.a)] + p.pos[size_t(e.b)]) * 0.5;
        open += int(is_open);
        nonmanifold += int(bad_manifold);
        flipped += int(bad_winding);
        tris.push_back(e.t1);
    }
    if (tris.empty()) return;
    out.add(format(_u8L("Mesh problems: %1% open edges, %2% non-manifold edges, %3% reversed faces. "
                        "The slicer may fail or print holes; repair before slicing"), open, nonmanifold, flipped),
            first_at, Vec3d::Zero(), tris);
}

// Where the bed face meets a wall, the first layers squash out.
void elephant_foot(const Part& p, const Out& out)
{
    if (!p.opt.elephant_foot) return;
    Picked found;
    for (const Corner& c : p.corners)
        if (c.convex && c.theta >= 60.0 && c.length >= 5.0 && c.mid.z() - p.zmin < 0.05 && std::abs(c.dir.z()) < 0.1 &&
            ((c.n1.z() < -0.95 && std::abs(c.n2.z()) < 0.1) || (c.n2.z() < -0.95 && std::abs(c.n1.z()) < 0.1)))
            found.add(0, c.mid, Vec3d(0, 0, -1), {c.n1.z() < -0.95 ? c.t2 : c.t1});
    if (found.count == 0) return;
    out.add(format(_u8L("Sharp edges where the part meets the bed: %1%. The first layers squash outward (elephant foot). "
                        "Set the slicer's elephant foot compensation, or chamfer the bottom edge 0.2-0.4 mm"), found.count),
            found.at, found.normal, found.tris);
}

// An underside meeting a wall from below. One with a facing wall across it (pocket ceiling, nut slot) bridges: a
// gusset there would fill the pocket.
void shelf_underside(const Part& p, const Out& out)
{
    std::vector<Vec3d> brace_pts;   // vertices of 45 degree down-facing faces (gussets, chamfers)
    for (int t = 0; t < int(p.F.size()); ++t)
        if (const double z = p.normals[size_t(t)].z(); z < -0.6 && z > -0.8)
            for (int k = 0; k < 3; ++k) brace_pts.push_back(p.point(t, k));
    // 2: q is a corner of a 45 degree face; 1: such a face reaches the wall straight below q; 0: bare.
    const auto braced = [&brace_pts](const Vec3d& q) {
        int r = 0;
        for (const Vec3d& b : brace_pts) {
            const Vec3d d = b - q;
            if (d.squaredNorm() < 1e-6) return 2;
            if (std::hypot(d.x(), d.y()) < 1e-3 && d.z() < 0) r = 1;
        }
        return r;
    };
    struct Join { Vec3d a, b, out; int under; };
    std::vector<Join> joins;
    for (const Corner& c : p.corners) {
        if (c.convex || c.theta < 80.0 || c.theta > 100.0 || c.length < 5.0 || std::abs(c.dir.z()) >= 0.1 || c.mid.z() - p.zmin <= 0.5 ||
            !((c.n1.z() < -0.95 && std::abs(c.n2.z()) < 0.1) || (c.n2.z() < -0.95 && std::abs(c.n1.z()) < 0.1)))
            continue;
        // Braced at both ends: the side of a gusset (one end on its 45 degree face), or a gap of at most 10 mm between two.
        const int b1 = braced(c.a), b2 = braced(c.b);
        if (b1 && b2 && (b1 == 2 || b2 == 2 || c.length <= 10.1)) continue;
        const bool first_under = c.n1.z() < -0.95;
        joins.push_back({c.a, c.b, first_under ? c.n2 : c.n1, first_under ? c.t1 : c.t2});
    }
    if (joins.empty()) return;
    UnionFind flat(p.F.size());   // flat-face id per triangle
    for (const Corner& c : p.corners)
        if (c.n1.dot(c.n2) > 0.999) flat.join(c.t1, c.t2);
    Picked found;
    for (const Join& j : joins) {
        const Vec3d dir     = (j.b - j.a).normalized();
        const bool  bridged = std::any_of(joins.begin(), joins.end(), [&](const Join& k) {
            if (k.out.dot(j.out) > -0.99 || flat.find(k.under) != flat.find(j.under) || (k.a - j.a).dot(j.out) <= 0.0) return false;
            const double s = (k.a - j.a).dot(dir), e = (k.b - j.a).dot(dir);   // the facing wall must run alongside
            return std::max(s, e) > 0.0 && std::min(s, e) < (j.b - j.a).norm();
        });
        if (!bridged) found.add(0, (j.a + j.b) * 0.5, Vec3d(0, 0, -1), {j.under});
    }
    if (found.count == 0) return;
    out.add(format(_u8L("Shelf undersides meeting a wall: %1%. A flat underside prints with sagging. "
                        "Add a 45 deg chamfer along the join (small shelf) or a triangular gusset (deep shelf)"), found.count),
            found.at, found.normal, found.tris);
}

// Wedge = 180 - theta between the faces; under 30 deg the material at one line width from the tip is under
// 2*tan(15 deg) = 0.54 line widths, i.e. less than one extrusion line, so the tip is not printed. Smooth seams (fillets,
// curved faces) have theta near 0 and a wedge near 180.
void knife_edge(const Part& p, const Out& out)
{
    Picked found;
    for (const Corner& c : p.corners)
        if (c.convex && c.theta > 150.0 && c.length >= 3.0)
            found.add(c.theta, c.mid, (c.n1 + c.n2).normalized(), {c.t1, c.t2});
    if (found.count == 0) return;
    const double wedge = 180.0 - found.best;
    Note&        n     = out.add(format(_u8L("Knife edges: %1%, sharpest %2% deg. The tip is thinner than one %3% mm line and will not print. "
                                             "Truncate it to a flat of at least %4% mm"),
                                        found.count, num(wedge), num(p.opt.line_width), num(1.5 * p.opt.line_width)),
                                 found.at, found.normal, found.tris);
    n.value = wedge;
    n.limit = 30.0;
}

void vertical_edge(const Part& p, const Out& out)
{
    Picked found;
    for (const Corner& c : p.corners)
        if (!c.cavity && c.convex && std::abs(c.dir.z()) > 0.95 && c.theta >= 45.0 && c.theta <= 150.0 && c.length >= 8.0 && p.height >= 10.0)
            found.add(c.length, c.mid, (c.n1 + c.n2).normalized(), {c.t1, c.t2});
    if (found.count == 0) return;
    out.add(format(_u8L("Sharp vertical edges: %1%. Fillet them (R >= 2 mm) to reduce ringing where the head changes direction"), found.count),
            found.at, found.normal, found.tris);
}

// A square inside vertical corner (pocket, slot) is a stress riser; the thresholds are guesses.
void inside_vertical_edge(const Part& p, const Out& out)
{
    Picked found;
    for (const Corner& c : p.corners)
        if (!c.cavity && !c.convex && std::abs(c.dir.z()) > 0.95 && c.theta >= 45.0 && c.length >= 3.0 && p.height >= 10.0)
            found.add(c.length, c.mid, -(c.n1 + c.n2).normalized(), {c.t1, c.t2});   // the corner opens into the air
    if (found.count == 0) return;
    out.add(format(_u8L("Sharp inside vertical corners (pocket or slot): %1%. Round them (R >= 1 mm) so a crack does not start there under load"),
                   found.count),
            found.at, found.normal, found.tris);
}

// One up-facing floor, one wall.
void base_corner(const Part& p, const Out& out)
{
    Picked found;
    for (const Corner& c : p.corners) {
        const double z1 = c.n1.z(), z2 = c.n2.z();
        if (!c.cavity && !c.convex && c.theta >= 60.0 && c.length >= 8.0 && std::abs(c.dir.z()) < 0.1 &&
            ((z1 > 0.95 && std::abs(z2) < 0.1) || (z2 > 0.95 && std::abs(z1) < 0.1)))
            found.add(c.length, c.mid, z1 > 0.95 ? c.n1 : c.n2, {c.t1, c.t2});
    }
    if (found.count == 0) return;
    out.add(format(_u8L("Sharp inside corners between a wall and a base: %1%. A fillet or 45 deg chamfer strengthens the join"), found.count),
            found.at, found.normal, found.tris);
}

// A vertical cylinder that is long for its width is weakest across layers; advice only (the load direction is unknown).
void slender_peg(const Part& p, const Out& out)
{
    for (const Barrel& b : p.barrels) {
        if (std::abs(b.axis.z()) < 0.9) continue;
        double lo = 1e30, hi = -1e30;
        for (int t : b.tris)
            for (int k = 0; k < 3; ++k) {
                lo = std::min(lo, p.point(t, k).z());
                hi = std::max(hi, p.point(t, k).z());
            }
        const double len = hi - lo, dia = len > 1e-6 ? b.area / (M_PI * len) : 0.0;   // lateral area = pi * d * L
        if (len < 15.0 || dia <= 0.5 || len / dia < 4.0) continue;
        out.add(format(_u8L("Vertical peg %1% x %2% mm: layers split across its width, so it snaps easily. If it carries load, print it lying down"),
                       num(dia), num(len)),
                b.pin, b.normal, b.tris)
            .value = dia;
    }
}

void curve_axis(const Part& p, const Out& out)
{
    int found = 0;
    for (const Barrel& b : p.barrels) {
        if (std::abs(b.axis.z()) >= 0.7) continue;   // axis near-vertical: stair-stepping is not an issue
        const double from_z = std::acos(std::max(0.0, std::min(1.0, std::abs(b.axis.z())))) * 180.0 / M_PI;
        out.add(format(_u8L("Curved surface with its axis %1% deg from Z: layer steps show on it; "
                            "make the axis vertical if the finish matters"), num(from_z)),
                b.pin, b.normal, b.tris)
            .value = from_z;
        if (++found >= 6) break;
    }
}

// A component (triangles joined by shared vertices) floats when it is above the bed and no other one reaches up to its
// lowest point under its footprint. Bounding-box footprint test; a component hooked over another's corner can be missed.
void floating_part(const Part& p, const Out& out)
{
    UnionFind joined(p.pos.size());
    for (int i = 0; i < int(p.F.size()); ++i) {
        joined.join(p.vertex(i, 0), p.vertex(i, 1));
        joined.join(p.vertex(i, 1), p.vertex(i, 2));
    }
    struct Comp { BoundingBoxf3 box; std::vector<int> tris; };
    std::map<int, Comp> comps;
    for (int i = 0; i < int(p.F.size()); ++i) {
        Comp& c = comps[joined.find(p.vertex(i, 0))];
        c.tris.push_back(i);
        for (int k = 0; k < 3; ++k)
            c.box.merge(p.point(i, k));
    }
    int found = 0;
    for (const auto& kv : comps) {
        const BoundingBoxf3& c = kv.second.box;
        if (c.min.z() - p.zmin < 0.1) continue;
        const bool held = std::any_of(comps.begin(), comps.end(), [&kv, &c](const auto& other) {
            const BoundingBoxf3& o = other.second.box;
            return other.first != kv.first && o.max.z() >= c.min.z() - 0.1 && o.min.z() <= c.min.z() && o.min.x() <= c.max.x() &&
                   o.max.x() >= c.min.x() && o.min.y() <= c.max.y() && o.max.y() >= c.min.y();
        });
        if (held || found++ >= 6) continue;
        const double gap = c.min.z() - p.zmin;
        out.add(format(_u8L("A part floats %1% mm above the bed with nothing under it: it will not print; connect it to the model or add a support"),
                       num(gap)),
                Vec3d(c.center().x(), c.center().y(), c.min.z()), Vec3d(0, 0, -1), kv.second.tris)
            .value = gap;
    }
}

// The area (and narrowest side) of what touches the bed.
void bed_adhesion(const Part& p, const Out& out)
{
    double             area = 0;
    Vec3d              ctr(0, 0, 0);
    std::vector<Vec2d> pts;
    std::vector<int>   tris;
    for (int i = 0; i < int(p.F.size()); ++i) {
        const double top = std::max({p.point(i, 0).z(), p.point(i, 1).z(), p.point(i, 2).z()});
        if (top - p.zmin > 0.05 || p.normals[size_t(i)].z() > -0.99) continue;
        area += p.areas[size_t(i)];
        ctr += p.areas[size_t(i)] * p.centre(i);
        for (int k = 0; k < 3; ++k)
            pts.emplace_back(p.point(i, k).x(), p.point(i, k).y());
        tris.push_back(i);
    }
    // 100 mm2 / 3 mm are rule-of-thumb limits for PLA/PETG on a textured plate; the bbox side misjudges a ring.
    double side = 0;
    if (!pts.empty()) {
        const BoundingBoxf box(pts);
        side = std::min(box.size().x(), box.size().y());
    }
    if (area >= 100.0 && side >= 3.0) return;
    if (area <= 1e-6) {
        out.add(_u8L("Nothing flat touches the bed: use a brim or a flat base"), Vec3d(0.0, 0.0, p.zmin), Vec3d(0, 0, -1), tris);
        return;
    }
    Note& n = out.add(format(_u8L("Only %1% mm2 touches the bed (narrowest side %2% mm): it may peel off; use a brim, a wider base or a larger first-layer contact"),
                             num(area), num(side)),
                      Vec3d(ctr.x() / area, ctr.y() / area, p.zmin), Vec3d(0, 0, -1), tris);
    n.value = side < 3.0 ? side : area;
    n.limit = side < 3.0 ? 3.0 : 100.0;
}

// A planar sloped face (a chamfer) that is neither a flat roof (<= 3 deg from straight down) nor at or above the
// overhang limit is still an overhang: it must be at the limit or steeper to print without support.
void steep_chamfer(const Part& p, const Out& out)
{
    const double limit = p.opt.overhang_angle;
    for (const Under& u : p.unders) {
        // 0.5 deg slack: a chamfer exactly at the limit (the elephant_foot fix at 45 deg) is not over it
        if (u.area < 2.0 || u.a1 - u.a0 >= 3.0 || u.a0 <= 3.0 || u.a1 >= 90.0 - limit - 0.5) continue;
        if (p.bore_r > 0 && u.z1 - u.z0 <= p.bore_r * 1.05) continue;   // the roof arc of a bore: under horizontal_hole
        const double from_vert = 90.0 - 0.5 * (u.a0 + u.a1);
        Note&        n         = out.add(format(_u8L("Sloped face %1% deg from vertical overhangs (limit %2%): make it %2% deg from vertical or "
                                                     "steeper so it prints without support"), num(from_vert), num(limit)),
                                         u.at, u.normal, u.tris);
        n.value = from_vert;
        n.limit = limit;
    }
}

// A rounded surface facing the bed.
void fillet_from_below(const Part& p, const Out& out)
{
    for (const Under& u : p.unders) {
        if (u.area < 4.0 || u.a1 - u.a0 < 12.0 || u.a1 < 90.0 - p.opt.overhang_angle) continue;   // flat, tiny, or never steep enough to matter
        if (p.bore_r > 0 && u.z1 - u.z0 <= p.bore_r * 1.05) continue;
        out.add(_u8L("A rounded surface faces the bed: an equal 45 deg chamfer prints cleaner"), u.at, u.normal, u.tris);
    }
}

// Wall thickness against the extrusion line width. Rays from sampled side faces inward to the opposite surface, plus
// downward-facing bore-roof faces: a horizontal bore under a flat top leaves a thin lid that side-face rays miss.
void thin_wall(const Part& p, const Out& out)
{
    const double     line_width = p.opt.line_width;
    const AABBMesh   am(p.mesh);
    std::vector<int> walls;
    for (int i = 0; i < int(p.F.size()); ++i) {
        const double nz = p.normals[size_t(i)].z();
        if (p.areas[size_t(i)] >= 0.2 && (std::abs(nz) < 0.3 || (nz < -0.3 && !p.on_bed(i)))) walls.push_back(i);
    }
    const size_t     stride = std::max<size_t>(1, walls.size() / 1200);
    double           tmin   = 1e30;
    Vec3d            at = Vec3d::Zero(), at_n = Vec3d::Zero();   // where the thinnest wall was measured
    std::vector<int> thin;                                       // faces whose measured wall is under 2 line widths
    for (size_t w = 0; w < walls.size(); w += stride) {
        const int    i = walls[w];
        const Vec3d  n = p.normals[size_t(i)], c = p.centre(i);
        // offset slightly along the inward normal, cast the opposite way to the far surface
        const AABBMesh::hit_result h = am.query_ray_hit(c - n * 0.02, -n);
        if (!h.is_hit()) continue;
        const double t = h.distance() + 0.02;
        if (t > 10.0 * line_width) continue;   // a block, not a wall
        if (t < tmin) { tmin = t; at = c; at_n = n; }
        // exactly 2 lines is solid; float mesh vertices measure it a hair under
        if (t < 2.0 * line_width - 1e-3) thin.push_back(i);
    }
    if (thin.empty()) return;
    Note& n = out.add(format(_u8L("Wall %1% mm thick: under 2 line widths (%2% mm), it will not print solid"), num(tmin), num(2 * line_width)),
                      at, at_n, thin);
    n.value = tmin;
    n.limit = 2 * line_width;
}

// The features that went into the body and those they use, the sketches among them.
std::set<int> features_of_body(const CadDocument& doc, int body)
{
    std::set<int>    used;
    std::vector<int> todo = doc.bodies[size_t(body)].built_by;
    while (!todo.empty()) {
        const int i = todo.back();
        todo.pop_back();
        if (i < 0 || i >= int(doc.features.size()) || !used.insert(i).second) continue;
        CadDocument::for_each_feature_ref(doc.features[size_t(i)], [&todo](const int& ref) { todo.push_back(ref); });
    }
    return used;
}

// Strokes thinner than one extrusion line vanish in the slice. Open each glyph region by line_width (erode then dilate
// by half of it): what the opening drops is what the nozzle cannot print. Fires when >= 10 % of the glyph area is lost.
void thin_text(const Part& p, const Out& out)
{
    const double line_width = p.opt.line_width;
    if (line_width <= 0) return;
    for (int i : features_of_body(p.doc, p.body)) {
        const CadFeature& f = p.doc.features[size_t(i)];
        if (!f.is_text() || !f.enabled || f.imported_regions.empty()) continue;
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
        double a0 = 0;
        for (const ExPolygon& e : glyphs) a0 += e.area();
        if (a0 <= 0) continue;
        double a1 = 0;
        for (const ExPolygon& e : offset2_ex(glyphs, -float(scale_(line_width * 0.5)), float(scale_(line_width * 0.5)))) a1 += e.area();
        const double lost = 100.0 * (1.0 - a1 / a0);
        if (lost < 10.0) continue;
        Note& n = out.add(format(_u8L("Text \"%1%\" has strokes thinner than the %2% mm line: %3%%% of the glyph area will not print. "
                                      "Use a bolder font or a larger text height"), f.text_string, num(line_width), num(std::round(lost))));
        n.value = lost;
        n.limit = 10.0;
    }
}

// The body's number and name, as the Bodies list gives them.
std::string body_label(const CadDocument& doc, int b)
{
    const CadBody&     body   = doc.bodies[size_t(b)];
    const std::string& name   = body.has_user_name ? body.user_name : body.name;
    const std::string  number = format(_u8L("Body %1%"), b + 1);
    return name.empty() ? number : number + " (" + name + ")";
}

// Parts meant to fit each other need a gap: this body against the others, as the design places them.
void tight_pair(const Part& p, const Out& out)
{
    const TopoDS_Shape& shape = p.doc.bodies[size_t(p.body)].shape;
    for (int j = 0; j < int(p.doc.bodies.size()) && j < 12; ++j) {
        const TopoDS_Shape& other = p.doc.bodies[size_t(j)].shape;
        if (j == p.body || other.IsNull() || shape.IsNull()) continue;
        BRepExtrema_DistShapeShape dist(shape, other);
        if (!dist.IsDone()) continue;
        const double d = dist.Value();
        if (d >= p.opt.clearance - 1e-9) continue;
        const std::string a = body_label(p.doc, p.body), b = body_label(p.doc, j);
        Note&             n = out.add(d > 1e-6 ? format(_u8L("%1% and %2% are %3% mm apart: fitted parts need about %4% mm of clearance"), a, b, num(d), num(p.opt.clearance))
                                               : format(_u8L("%1% and %2% touch: fitted parts need about %3% mm of clearance"), a, b, num(p.opt.clearance)));
        n.value = d;
        n.limit = p.opt.clearance;
    }
}

void exceeds_bed(const Part& p, const Out& out)
{
    const Vec3d b = p.opt.bed;
    if (b.x() <= 0 || b.y() <= 0 || b.z() <= 0) return;
    const Vec3d sz   = p.mesh.bounding_box().size();
    const bool  tall = sz.z() > b.z();
    if (!tall && ((sz.x() <= b.x() && sz.y() <= b.y()) || (sz.x() <= b.y() && sz.y() <= b.x()))) return;
    Note& n = out.add(format(_u8L("The part (%1% x %2% x %3% mm) does not fit the %4% x %5% x %6% mm build volume: split it or lay it diagonally"),
                             num(sz.x()), num(sz.y()), num(sz.z()), num(b.x()), num(b.y()), num(b.z())));
    // the side that does not fit: the height, else the longer or else the shorter one on the plate
    const double long_side = std::max(sz.x(), sz.y()), long_bed = std::max(b.x(), b.y());
    n.value = tall ? sz.z() : long_side > long_bed ? long_side : std::min(sz.x(), sz.y());
    n.limit = tall ? b.z() : long_side > long_bed ? long_bed : std::min(b.x(), b.y());
}

// A long thin wall standing on the bed lifts at its ends; a wall pattern relieves it.
void wall_pattern(const Part& p, const Out& out)
{
    // The wall has to stand as the part lies: a body laid on its side has no ends to lift this way.
    if ((p.placement.linear() * Vec3d::UnitZ()).normalized().z() < 0.999) return;
    const TopoDS_Shape& shape = p.doc.bodies[size_t(p.body)].shape;
    for (const auto& [face, wall] : WallPattern::long_walls(shape)) {
        int ordinal = 0;
        for (TopExp_Explorer e(shape, TopAbs_FACE); e.More() && !e.Current().IsSame(face); e.Next())
            ++ordinal;
        const Vec3d u(wall.along.X(), wall.along.Y(), wall.along.Z()), in(wall.inward.X(), wall.inward.Y(), wall.inward.Z());
        const Vec3d o(wall.origin.X(), wall.origin.Y(), wall.origin.Z());
        const Vec3d centre = p.placement * Vec3d(o + u * (wall.L / 2.0) + Vec3d(0, 0, wall.H / 2.0));
        const Vec3d normal = -(p.placement.linear() * in).normalized();
        // The mesh is in the placed frame: the triangles of the face are read back in the wall's own.
        const Transform3d back = p.placement.inverse();
        std::vector<int> tris;
        for (int i = 0; i < int(p.F.size()); ++i) {
            const Vec3d d = back * p.centre(i) - o;
            if (std::abs(d.dot(in)) < 0.05 && d.dot(u) > 0 && d.dot(u) < wall.L && d.z() > 0 && d.z() < wall.H)
                tris.push_back(i);
        }
        Note& n = out.add(format(_u8L("Long straight wall (%1% x %2% x %3% mm): its ends are likely to lift, add a wall pattern"),
                                 num(wall.L), num(wall.W), num(wall.H)),
                          centre, normal, std::move(tris));
        n.face  = ordinal;
        n.value = wall.L;
        n.limit = 70.0;
    }
}

// Every check, in the order its notes are listed. A new one is a function, a row here and its name in the
// body_print_check entry of tool_atlas.json (a test holds the two together).
struct Check {
    Kind kind;
    void (*run)(const Part&, const Out&);
};
constexpr bool kWarning = true, kSuggestion = false;
const Check    kChecks[] = {
    {{"long_bridge", kWarning}, long_bridge},
    {{"sacrificial_layer", kSuggestion}, sacrificial_layer},
    {{"small_overhang", kSuggestion}, small_overhang},
    {{"horizontal_hole", kWarning}, horizontal_hole},
    {{"orientation", kSuggestion}, orientation},
    {{"warp_risk", kWarning}, warp_risk},
    {{"mesh_integrity", kWarning}, mesh_integrity},
    {{"elephant_foot", kSuggestion}, elephant_foot},
    {{"shelf_underside", kSuggestion}, shelf_underside},
    {{"knife_edge", kWarning}, knife_edge},
    {{"vertical_edge", kSuggestion}, vertical_edge},
    {{"inside_vertical_edge", kSuggestion}, inside_vertical_edge},
    {{"base_corner", kSuggestion}, base_corner},
    {{"slender_peg", kSuggestion}, slender_peg},
    {{"curve_axis", kSuggestion}, curve_axis},
    {{"floating_part", kWarning}, floating_part},
    {{"bed_adhesion", kWarning}, bed_adhesion},
    {{"steep_chamfer", kWarning}, steep_chamfer},
    {{"fillet_from_below", kSuggestion}, fillet_from_below},
    {{"thin_wall", kWarning}, thin_wall},
    {{"thin_text", kWarning}, thin_text},
    {{"tight_pair", kWarning}, tight_pair},
    {{"exceeds_bed", kWarning}, exceeds_bed},
    {{"wall_pattern", kSuggestion}, wall_pattern},
};

} // namespace

std::vector<Kind> kinds()
{
    std::vector<Kind> out;
    for (const Check& c : kChecks)
        out.push_back(c.kind);
    return out;
}

Options options(const DynamicPrintConfig& config)
{
    Options o;
    double  nozzle = 0.4;
    if (const auto* d = config.opt<ConfigOptionFloats>("nozzle_diameter"); d && !d->values.empty())
        nozzle = d->values.front();
    if (const auto* w = config.opt<ConfigOptionFloatOrPercent>("line_width"))
        o.line_width = w->percent ? w->value * nozzle / 100. : w->value;
    if (o.line_width <= 0)   // automatic
        o.line_width = 1.05 * nozzle;
    if (const auto* foot = config.opt<ConfigOptionFloat>("elefant_foot_compensation"))
        o.elephant_foot = foot->value <= 0;
    if (const auto* bridge = config.opt<ConfigOptionFloat>("max_bridge_length"))
        o.bridge_max = bridge->value;
    // The slicer's threshold is the slope from horizontal; 0 means "by line overlap", which is no angle.
    if (const auto* slope = config.opt<ConfigOptionInt>("support_threshold_angle"); slope && slope->value > 0)
        o.overhang_angle = std::clamp(90. - slope->value, 1., 89.9);
    const auto* area   = config.opt<ConfigOptionPoints>("printable_area");
    const auto* height = config.opt<ConfigOptionFloat>("printable_height");
    if (area && !area->values.empty() && height) {
        const BoundingBoxf box(area->values);
        o.bed = Vec3d(box.size().x(), box.size().y(), height->value);
    }
    return o;
}

std::vector<Note> notes(const CadDocument& doc, int body, const TriangleMesh& mesh, const Transform3d& placement, const Options& opt)
{
    std::vector<Note> out;
    if (body < 0 || body >= int(doc.bodies.size()) || mesh.its.indices.empty())
        return out;
    const Part part(doc, body, mesh, placement, opt);
    for (const Check& c : kChecks)
        c.run(part, {out, c.kind});
    return out;
}
}} // namespace Slic3r::PrintCheck
