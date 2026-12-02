#include "TextureBakeDecimate.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TextureBake/TextureBakeIndex.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <utility>

#include <boost/log/trivial.hpp>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>
#include <tbb/parallel_sort.h>
#include <tbb/task_arena.h>
#include <vector>

namespace Slic3r {
namespace TextureBake {

namespace {

// Symmetric 4x4 quadric, as its 10 upper-triangle values.
struct Quadric
{
    // Left uninitialised, so a vertex's quadric is first written by the parallel loop that builds it
    // rather than zeroed on one thread: use zero() for an empty one.
    std::array<double, 10> q;

    static Quadric zero()
    {
        Quadric z;
        z.q.fill(0.);
        return z;
    }

    void add_plane(double a, double b, double c, double d)
    {
        q[0] += a * a; q[1] += a * b; q[2] += a * c; q[3] += a * d;
                       q[4] += b * b; q[5] += b * c; q[6] += b * d;
                                      q[7] += c * c; q[8] += c * d;
                                                     q[9] += d * d;
    }
    void operator+=(const Quadric &o)
    {
        for (int i = 0; i < 10; ++i)
            q[size_t(i)] += o.q[size_t(i)];
    }
    double eval(double x, double y, double z) const
    {
        return q[0] * x * x + 2 * q[1] * x * y + 2 * q[2] * x * z + 2 * q[3] * x +
               q[4] * y * y + 2 * q[5] * y * z + 2 * q[6] * y +
               q[7] * z * z + 2 * q[8] * z + q[9];
    }
};

double eval_sum(const ScratchVector<Quadric> &qs, int v1, int v2, const Vec3d &p)
{
    return qs[size_t(v1)].eval(p.x(), p.y(), p.z()) + qs[size_t(v2)].eval(p.x(), p.y(), p.z());
}

// The position minimising the summed quadric, if the system is well conditioned enough to trust.
bool solve_q(const ScratchVector<Quadric> &qs, int v1, int v2, Vec3d &out)
{
    const auto &A = qs[size_t(v1)].q;
    const auto &B = qs[size_t(v2)].q;
    const double a00 = A[0] + B[0], a01 = A[1] + B[1], a02 = A[2] + B[2];
    const double a11 = A[4] + B[4], a12 = A[5] + B[5], a22 = A[7] + B[7];
    const double b0 = -(A[3] + B[3]), b1 = -(A[6] + B[6]), b2 = -(A[8] + B[8]);

    const double det = a00 * (a11 * a22 - a12 * a12) - a01 * (a01 * a22 - a12 * a02) +
                       a02 * (a01 * a12 - a11 * a02);
    const double max_el = std::max({ std::abs(a00), std::abs(a01), std::abs(a02), std::abs(a11),
                                     std::abs(a12), std::abs(a22) });
    // Scaled with the matrix, so it means the same at any model scale.
    const double threshold = max_el * max_el * max_el * 1e-10;
    if (std::abs(det) < std::max(threshold, 1e-30))
        return false;

    const double inv = 1.0 / det;
    out.x() = inv * (b0 * (a11 * a22 - a12 * a12) - a01 * (b1 * a22 - a12 * b2) + a02 * (b1 * a12 - a11 * b2));
    out.y() = inv * (a00 * (b1 * a22 - a12 * b2) - b0 * (a01 * a22 - a12 * a02) + a02 * (a01 * b2 - b1 * a02));
    out.z() = inv * (a00 * (a11 * b2 - b1 * a12) - a01 * (a01 * b2 - b1 * a02) + b0 * (a01 * a12 - a11 * a02));
    return true;
}

Vec3d face_normal_unit(const ScratchVector<Vec3d> &pos, int a, int b, int c)
{
    const Vec3d  n   = (pos[size_t(b)] - pos[size_t(a)]).cross(pos[size_t(c)] - pos[size_t(a)]);
    const double len = n.norm();
    return (len > 0.0) ? Vec3d(n / len) : Vec3d::Zero();
}

// Versions are captured at push time; a mismatch on pop means a later collapse invalidated the entry.
// Lazy deletion, far cheaper than removing entries eagerly - but it means the heap accumulates stale
// duplicates, so its size has to be reserved up front and it is compacted once the dead entries
// dominate (see maybe_compact below).
//
// The collapse target is not stored. A matching version stamp means neither endpoint's quadric nor its
// position has changed since the push, so the target recomputes to exactly the same value on pop - and
// the entry drops from 40 bytes to 24. Sifting is most of this stage's time, and it is memory traffic.
struct HeapEntry
{
    double   cost;
    int      v1, v2;
    uint32_t ver1, ver2;
    bool     operator>(const HeapEntry &o) const { return cost > o.cost; }
};

} // namespace

DecimateResult decimate(const TriSoup &geometry, size_t target_triangles, bool harvest_flat,
                        double harvest_tol, const std::vector<uint8_t> &locked_faces,
                        const DecimateProgressFn &on_progress, const std::vector<int> &face_color)
{
    DecimateResult result;
    const size_t   n = geometry.pos.size();
    if (n < 3) {
        result.geometry = geometry;
        return result;
    }

    // The finest grid. Anything coarser fuses distinct fine-feature vertices on a displaced mesh,
    // leaving it non-manifold before decimation starts and producing open edges afterwards.
    WeldResult         welded     = weld_vertices(geometry, WELD_GRID_DECIMATION);
    const size_t       vert_count = size_t(welded.unique_count);
    ScratchVector<Vec3d> pos(vert_count);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, vert_count), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v)
            pos[v] = geometry.pos[size_t(welded.first[v])].cast<double>();
    });
    const size_t     face_count = n / 3;
    ScratchVector<int> faces    = std::move(welded.vertex_id);

    if (face_count <= target_triangles && !harvest_flat) {
        result.geometry = geometry;
        return result;
    }

    // Every vertex's corners in order: what the quadrics and the incidence lists below are built from,
    // a vertex at a time and in parallel, in the order a walk over the faces would build them.
    const CornerFans fans = corner_fans(faces.data(), faces.size(), vert_count);

    // An edge with a locked endpoint never reaches the heap. A vertex is locked when any of its faces is.
    std::vector<uint8_t> locked_vert;
    size_t               locked_face_count = 0;
    if (!locked_faces.empty()) {
        const size_t lockable = std::min(face_count, locked_faces.size());
        locked_face_count     = size_t(std::count_if(locked_faces.begin(), locked_faces.begin() + ptrdiff_t(lockable),
                                                     [](uint8_t l) { return l != 0; }));
        locked_vert.resize(vert_count);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, vert_count), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t v = r.begin(); v < r.end(); ++v) {
                uint8_t l = 0;
                for (uint32_t i = fans.start[v]; i < fans.start[v + 1] && !l; ++i)
                    l = fans.list[i] / 3 < lockable && locked_faces[fans.list[i] / 3];
                locked_vert[v] = l;
            }
        });
    }
    // With the locked faces alone at the target, chasing it would grind the free region to its guard
    // limit for nothing - harvest only, and say so.
    const bool locked_over_budget =
        !locked_vert.empty() && face_count > target_triangles && locked_face_count >= target_triangles;
    result.locked_over_budget = locked_over_budget;
    if (locked_over_budget && !harvest_flat) {
        result.geometry = geometry;
        return result;
    }

    ScratchVector<Quadric> quadrics(vert_count);
    {
        ScratchVector<Vec4d> planes(face_count); // every entry written below
        tbb::parallel_for(tbb::blocked_range<size_t>(0, face_count),
                          [&](const tbb::blocked_range<size_t> &range) {
                              for (size_t f = range.begin(); f < range.end(); ++f) {
                                  const int a = faces[f * 3], b = faces[f * 3 + 1], c = faces[f * 3 + 2];
                                  const Vec3d nrm = a < 0 ? Vec3d::Zero() : face_normal_unit(pos, a, b, c);
                                  planes[f] = nrm.isZero() ? Vec4d::Zero() :
                                                             Vec4d(nrm.x(), nrm.y(), nrm.z(), -nrm.dot(pos[size_t(a)]));
                              }
                          });
        tbb::parallel_for(tbb::blocked_range<size_t>(0, vert_count), [&](const tbb::blocked_range<size_t> &range) {
            for (size_t v = range.begin(); v < range.end(); ++v) {
                quadrics[v] = Quadric::zero();
                for (uint32_t i = fans.start[v]; i < fans.start[v + 1]; ++i) {
                    const Vec4d &pl = planes[fans.list[i] / 3];
                    if (!pl.head<3>().isZero())
                        quadrics[v].add_plane(pl.x(), pl.y(), pl.z(), pl.w());
                }
            }
        });
    }

    // Vertex-face incidence as intrusive linked lists of slots over flat arrays, with each list's length.
    const size_t     S = face_count * 3;
    // Every entry is written below, in parallel, so none is filled first.
    ScratchVector<int> vf_head = scratch_filled(vert_count, -1), vf_count(vert_count), slot_face(S), slot_vert(S),
                       slot_next(S), slot_prev(S), face_slot(S);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, S), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t s = range.begin(); s < range.end(); ++s) {
            slot_face[s] = int(s / 3);
            slot_vert[s] = faces[s];
            face_slot[s] = int(s);
        }
    });
    // Newest first, as prepending each slot in turn leaves a list: the fan read backwards.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, vert_count), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t v = range.begin(); v < range.end(); ++v) {
            const uint32_t b = fans.start[v], e = fans.start[v + 1];
            vf_count[v]      = int(e - b);
            if (e == b)
                continue;
            vf_head[v] = int(fans.list[e - 1]);
            for (uint32_t i = b; i < e; ++i) {
                const int s          = int(fans.list[i]);
                slot_next[size_t(s)] = i > b ? int(fans.list[i - 1]) : -1;
                slot_prev[size_t(s)] = i + 1 < e ? int(fans.list[i + 1]) : -1;
            }
        }
    });
    const auto unlink_slot = [&](int s) {
        const int p = slot_prev[size_t(s)], nx = slot_next[size_t(s)], v = slot_vert[size_t(s)];
        if (p >= 0) slot_next[size_t(p)] = nx;
        else        vf_head[size_t(v)] = nx;
        if (nx >= 0) slot_prev[size_t(nx)] = p;
        --vf_count[size_t(v)];
    };
    const auto move_slot = [&](int s, int nv) {
        unlink_slot(s);
        slot_next[size_t(s)] = vf_head[size_t(nv)];
        slot_prev[size_t(s)] = -1;
        if (vf_head[size_t(nv)] >= 0)
            slot_prev[size_t(vf_head[size_t(nv)])] = s;
        vf_head[size_t(nv)]  = s;
        slot_vert[size_t(s)] = nv;
        ++vf_count[size_t(nv)];
    };

    // Two penalty planes per endpoint on a sharp interior edge, each perpendicular to one adjacent
    // face and containing the edge, constraining the vertex to the crease line.
    //
    // Found per vertex from its own fan rather than from a table of every edge: each vertex adds the
    // planes of its own edges to its own quadric only, so the vertices go in parallel with nothing
    // shared, and an edge's planes still reach both of its endpoints, once each.
    {
        const double sqrt_w = std::sqrt(DECIMATE_CREASE_WEIGHT);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, vert_count), [&](const tbb::blocked_range<size_t> &range) {
            std::vector<int> seen;
            for (size_t v = range.begin(); v < range.end(); ++v) {
                seen.clear();
                for (int s = vf_head[v]; s >= 0; s = slot_next[size_t(s)]) {
                    const size_t f = size_t(slot_face[size_t(s)]);
                    for (int k = 0; k < 3; ++k) {
                        const int w = faces[f * 3 + size_t(k)];
                        if (w == int(v) || std::find(seen.begin(), seen.end(), w) != seen.end())
                            continue;
                        seen.push_back(w);
                        // The faces on edge v-w, from v's fan; two of them, or it is a boundary or
                        // non-manifold edge and never feeds a crease.
                        int f0 = -1, f1 = -1, count = 0;
                        for (int t = vf_head[v]; t >= 0 && count < 3; t = slot_next[size_t(t)]) {
                            const int g = slot_face[size_t(t)];
                            if (faces[size_t(g) * 3] == w || faces[size_t(g) * 3 + 1] == w ||
                                faces[size_t(g) * 3 + 2] == w) {
                                (count == 0 ? f0 : f1) = g;
                                ++count;
                            }
                        }
                        if (count != 2)
                            continue;
                        const Vec3d n0 = face_normal_unit(pos, faces[size_t(f0) * 3], faces[size_t(f0) * 3 + 1],
                                                          faces[size_t(f0) * 3 + 2]);
                        const Vec3d n1 = face_normal_unit(pos, faces[size_t(f1) * 3], faces[size_t(f1) * 3 + 1],
                                                          faces[size_t(f1) * 3 + 2]);
                        const bool color_edge = face_color.size() > size_t(std::max(f0, f1)) &&
                                                face_color[size_t(f0)] != face_color[size_t(f1)];
                        if (!color_edge && n0.dot(n1) >= DECIMATE_CREASE_COS)
                            continue; // smooth enough to be no crease, and no colour changes across it

                        // Low to high, as a table of edges had it; the plane comes out the same either way.
                        const int    va = std::min(int(v), w), vb = std::max(int(v), w);
                        const Vec3d  e    = pos[size_t(vb)] - pos[size_t(va)];
                        const double elen = e.norm();
                        if (elen <= 0.0)
                            continue;
                        const Vec3d ed = e / elen;
                        for (const Vec3d &fn : { n0, n1 }) {
                            Vec3d        pn   = fn.cross(ed);
                            const double plen = pn.norm();
                            if (plen < 1e-10)
                                continue; // edge parallel to the face normal
                            pn /= plen;
                            const double d = -pn.dot(pos[size_t(va)]);
                            // sqrt(w) on the inputs gives w times the accumulated products.
                            quadrics[v].add_plane(pn.x() * sqrt_w, pn.y() * sqrt_w, pn.z() * sqrt_w, d * sqrt_w);
                        }
                    }
                }
            }
        });
    }


    ScratchVector<uint8_t>  active  = scratch_filled<uint8_t>(vert_count, 1);
    ScratchVector<uint32_t> version = scratch_filled<uint32_t>(vert_count, 0);
    size_t                active_faces = face_count;

    // A queue of candidate collapses and the scratch its checks use. The serial pass has one for the
    // whole mesh; the parallel pass below gives every cell its own, so no two threads share any of it.
    struct Queue
    {
        // A plain vector driven by the heap algorithms, so the capacity can be reserved. Lazy deletion
        // means roughly one entry per edge plus one per re-push after each collapse.
        std::vector<HeapEntry> heap;
        size_t                 active_faces = 0; // live faces in what this queue works on
        size_t                 pops = 0, stale_pops = 0, compactions = 0;
        // The fan of a collapse's surviving vertex and the apexes of the faces it removes. Small: a
        // collapse is refused above DECIMATE_MAX_VALENCE before either is filled.
        std::vector<int> ring, apex;
    };
    const auto heap_push = [](Queue &q, const HeapEntry &e) {
        q.heap.push_back(e);
        std::push_heap(q.heap.begin(), q.heap.end(), std::greater<HeapEntry>());
    };
    const auto heap_pop = [](Queue &q) {
        std::pop_heap(q.heap.begin(), q.heap.end(), std::greater<HeapEntry>());
        const HeapEntry e = q.heap.back();
        q.heap.pop_back();
        return e;
    };
    const auto contains = [](const std::vector<int> &v, int x) { return std::find(v.begin(), v.end(), x) != v.end(); };

    // An entry is stale once either endpoint has been removed or moved by a later collapse.
    const auto is_stale = [&](const HeapEntry &e) {
        return !active[size_t(e.v1)] || !active[size_t(e.v2)] || version[size_t(e.v1)] != e.ver1 ||
               version[size_t(e.v2)] != e.ver2;
    };
    // Measured on a 2.4 M -> 750 k run, 82% of pops were stale: every collapse re-pushes the survivor's
    // edges and orphans the old ones, so the heap grows to several times the live edge set and every
    // sift walks that much further through memory. Dropping the dead entries and re-heapifying once
    // they dominate costs one linear pass, amortised against the growth that triggered it.
    //
    // Keyed to the live face count rather than to the heap's own size: lazy popping keeps the heap from
    // ever doubling, but the live edge set (about 1.5 per face) shrinks as decimation proceeds, so by the
    // end the heap is several times what is still collapsible. Compact once it passes twice that.
    const auto maybe_compact = [&](Queue &q) {
        if (q.heap.size() < std::max<size_t>(size_t(1) << 16, q.active_faces * 3))
            return;
        q.heap.erase(std::remove_if(q.heap.begin(), q.heap.end(), is_stale), q.heap.end());
        std::make_heap(q.heap.begin(), q.heap.end(), std::greater<HeapEntry>());
        ++q.compactions;
    };

    // Where an edge collapses to. Also re-run on pop instead of stored - see HeapEntry.
    const auto collapse_target = [&](int v1, int v2) -> Vec3d {
        Vec3d p;
        if (!solve_q(quadrics, v1, v2, p)) {
            const Vec3d  mid = (pos[size_t(v1)] + pos[size_t(v2)]) * 0.5;
            const double e1  = eval_sum(quadrics, v1, v2, pos[size_t(v1)]);
            const double e2  = eval_sum(quadrics, v1, v2, pos[size_t(v2)]);
            const double em  = eval_sum(quadrics, v1, v2, mid);
            const double emin = std::min({ e1, e2, em });
            const double etol = emin * 1e-2 + 1e-12;
            // The midpoint when the three are near-equal, i.e. flat: it moves adjacent triangles
            // least, so fewer normal flips and no stalling on coplanar geometry.
            if (em <= emin + etol)      p = mid;
            else if (e1 <= e2)          p = pos[size_t(v1)];
            else                        p = pos[size_t(v2)];
        }
        return p;
    };
    const auto edge_entry = [&](int v1, int v2) {
        const Vec3d p = collapse_target(v1, v2);
        // The cost is evaluated at the exact target and the collapse moves to its float rounding -
        // the same split as when the rounded target was stored in the entry, so no ordering changes.
        // Where quadric costs are all near zero, shorter edges first keeps triangle quality up.
        const double len2 = (pos[size_t(v2)] - pos[size_t(v1)]).squaredNorm();
        return HeapEntry{ eval_sum(quadrics, v1, v2, p) + len2 * 1e-8, v1, v2, version[size_t(v1)],
                          version[size_t(v2)] };
    };

    // 0 means a stale entry, 1 a boundary edge, 2 or more safe.
    const auto shared_face_count = [&](int v1, int v2) {
        int count = 0;
        for (int s = vf_head[size_t(v1)]; s >= 0; s = slot_next[size_t(s)]) {
            const int f = slot_face[size_t(s)];
            if (faces[size_t(f) * 3] < 0)
                continue;
            for (int k = 0; k < 3; ++k)
                if (faces[size_t(f) * 3 + size_t(k)] == v2) {
                    if (++count >= 2)
                        return 2;
                    break;
                }
        }
        return count;
    };

    // Which cell owns each vertex in the parallel pass: a vertex all of whose faces lie in one cell
    // belongs to it, anything else (a cell border, a locked vertex) to none and stays put until the
    // serial pass. Empty when there is no parallel pass. `cell` < 0 is the serial pass, which owns all.
    std::vector<int> vcell;
    const auto       owned = [&vcell](int v, int cell) { return cell < 0 || vcell[size_t(v)] == cell; };

    // Safe only when the sole common neighbours of the endpoints are the apexes of the faces the edge
    // already shares; any other would pile a third triangle onto an edge after the collapse. In the
    // parallel pass the apexes must also be the cell's own: the two faces that go are unlinked from
    // their fans too.
    const auto has_link_violation = [&](Queue &q, int v1, int v2, int cell) {
        q.ring.clear();
        q.apex.clear();
        int shared = 0;
        for (int s = vf_head[size_t(v1)]; s >= 0; s = slot_next[size_t(s)]) {
            const int f = slot_face[size_t(s)];
            if (faces[size_t(f) * 3] < 0)
                continue;
            const int a = faces[size_t(f) * 3], b = faces[size_t(f) * 3 + 1], c = faces[size_t(f) * 3 + 2];
            for (const int x : { a, b, c })
                if (x != v1 && x != v2)
                    q.ring.push_back(x);
            if (a == v2 || b == v2 || c == v2) {
                ++shared;
                q.apex.push_back((a != v1 && a != v2) ? a : (b != v1 && b != v2) ? b : c); // a legal apex
            }
        }
        if (shared > 2)
            return true; // already non-manifold
        for (const int a : q.apex)
            if (!owned(a, cell))
                return true;
        for (int s = vf_head[size_t(v2)]; s >= 0; s = slot_next[size_t(s)]) {
            const int f = slot_face[size_t(s)];
            if (faces[size_t(f) * 3] < 0)
                continue;
            for (int k = 0; k < 3; ++k) {
                const int x = faces[size_t(f) * 3 + size_t(k)];
                if (x != v2 && x != v1 && contains(q.ring, x) && !contains(q.apex, x))
                    return true;
            }
        }
        return false;
    };

    // Squared-dot, so no square root or division. Faces containing the other endpoint are the ones
    // being removed, so they are skipped. A face shrunk to a needle counts as flipped too.
    const auto check_flipped = [&](int vc, int vo, const Vec3d &np) {
        for (int s = vf_head[size_t(vc)]; s >= 0; s = slot_next[size_t(s)]) {
            const size_t f = size_t(slot_face[size_t(s)]);
            if (faces[f * 3] < 0)
                continue;
            const int fa = faces[f * 3], fb = faces[f * 3 + 1], fc = faces[f * 3 + 2];
            if (fa == vo || fb == vo || fc == vo)
                continue;
            const Vec3d oa = pos[size_t(fa)], ob = pos[size_t(fb)], oc = pos[size_t(fc)];
            const Vec3d on = (ob - oa).cross(oc - oa);
            const Vec3d na = (fa == vc) ? np : oa;
            const Vec3d nb = (fb == vc) ? np : ob;
            const Vec3d nc = (fc == vc) ? np : oc;
            const Vec3d nn = (nb - na).cross(nc - na);
            if (nn.squaredNorm() <= DECIMATE_MIN_AREA_RATIO_SQ * on.squaredNorm())
                return true; // a needle, see DECIMATE_MIN_AREA_RATIO_SQ
            const double raw = on.dot(nn);
            if (raw < 0.0)
                return true;
            if (raw * raw < DECIMATE_FLIP_DOT * DECIMATE_FLIP_DOT * on.squaredNorm() * nn.squaredNorm())
                return true;
        }
        return false;
    };

    // One popped entry: every check, then the collapse and the re-push of the survivor's edges. True
    // when it collapsed. Touches only the two endpoints, their fans and the removed faces' apexes, which
    // in the parallel pass are all the cell's own.
    const auto try_collapse = [&](Queue &q, const HeapEntry &top, int cell) {
        const int v1 = top.v1, v2 = top.v2;
        if (is_stale(top)) {
            ++q.stale_pops;
            return false;
        }
        // Ahead of the checks below, which walk the fans (see DECIMATE_MAX_VALENCE). The two shared
        // faces, counted in both fans, go.
        if (vf_count[size_t(v1)] + vf_count[size_t(v2)] - 4 > DECIMATE_MAX_VALENCE)
            return false;
        if (shared_face_count(v1, v2) < 2)
            return false;
        if (has_link_violation(q, v1, v2, cell))
            return false;
        const Vec3d target = collapse_target(v1, v2).cast<float>().cast<double>();
        if (check_flipped(v1, v2, target) || check_flipped(v2, v1, target))
            return false;

        // v1 survives at the new position, v2 goes.
        pos[size_t(v1)] = target;
        quadrics[size_t(v1)] += quadrics[size_t(v2)];
        ++version[size_t(v1)];

        for (int s = vf_head[size_t(v2)]; s >= 0;) {
            const size_t f      = size_t(slot_face[size_t(s)]);
            const int    s_next = slot_next[size_t(s)]; // read before the list is modified
            if (faces[f * 3] >= 0) {
                for (int k = 0; k < 3; ++k)
                    if (faces[f * 3 + size_t(k)] == v2) {
                        faces[f * 3 + size_t(k)] = v1;
                        break;
                    }
                const int fa = faces[f * 3], fb = faces[f * 3 + 1], fc = faces[f * 3 + 2];
                if (fa == fb || fb == fc || fa == fc) {
                    for (int k = 0; k < 3; ++k)
                        if (const int sk = face_slot[f * 3 + size_t(k)]; sk >= 0) {
                            unlink_slot(sk);
                            face_slot[f * 3 + size_t(k)] = -1;
                        }
                    faces[f * 3] = faces[f * 3 + 1] = faces[f * 3 + 2] = -1;
                    --q.active_faces;
                } else
                    move_slot(s, v1);
            }
            s = s_next;
        }
        active[size_t(v2)] = 0;

        q.ring.clear();
        for (int sv = vf_head[size_t(v1)]; sv >= 0; sv = slot_next[size_t(sv)]) {
            const size_t f = size_t(slot_face[size_t(sv)]);
            if (faces[f * 3] < 0)
                continue;
            for (int k = 0; k < 3; ++k) {
                const int nb = faces[f * 3 + size_t(k)];
                if (nb == v1 || contains(q.ring, nb))
                    continue;
                q.ring.push_back(nb);
                // v1 is never locked - a locked edge never entered the heap.
                if (active[size_t(nb)] && (locked_vert.empty() || !locked_vert[size_t(nb)]) && owned(nb, cell))
                    heap_push(q, edge_entry(v1, nb));
            }
        }
        maybe_compact(q);
        return true;
    };

    const size_t init_faces   = active_faces;
    const size_t to_remove    = std::max<size_t>(1, init_faces > target_triangles
                                                        ? init_faces - target_triangles : init_faces);
    const double harvest_ceil = harvest_tol * harvest_tol;
    bool         reached_target = locked_over_budget;
    bool         canceled       = false;
    size_t       pops = 0, stale_pops = 0, compactions = 0;

    // ---- The parallel pass ----------------------------------------------------------------------
    //
    // A greedy decimation is one long serial loop over one heap, and at bake scale that heap holds tens
    // of millions of entries, so every pop is a walk through memory. Most of what it does is local,
    // though: the cheapest collapses are the flat ground between features, and where one lands decides
    // nothing about a collapse a few millimetres away. So the mesh is cut into cells, and each cell runs
    // the same loop over its own interior with its own small heap, all at once. A cell stops at a cost
    // ceiling the serial loop would have passed anyway - flat faces under the harvest tolerance are
    // collapsed whatever the budget, and on top of that a conservative share of the cheapest edges - and
    // never moves a vertex it shares with another cell. The serial pass then picks up the much smaller
    // mesh where it left off and does the rest, the cell borders and every expensive collapse included,
    // in one global order and with the exact target.
    //
    // Only for large meshes: below this the serial pass takes a fraction of a second anyway, and every
    // result there is exactly what it always was.
    // The faces still live, low to high, gathered in parallel: after the first collapses most of the
    // face table is dead, and walking all of it serially was most of each later step's setup.
    const auto live_faces = [&faces, face_count]() {
        constexpr size_t    chunk  = size_t(1) << 16;
        const size_t        chunks = (face_count + chunk - 1) / chunk;
        std::vector<size_t> before(chunks + 1, 0);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t c = r.begin(); c < r.end(); ++c) {
                size_t k = 0;
                for (size_t f = c * chunk, e = std::min(face_count, f + chunk); f < e; ++f)
                    k += faces[f * 3] >= 0;
                before[c + 1] = k;
            }
        });
        for (size_t c = 0; c < chunks; ++c)
            before[c + 1] += before[c];
        ScratchVector<int> out(before[chunks]);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t c = r.begin(); c < r.end(); ++c) {
                size_t at = before[c];
                for (size_t f = c * chunk, e = std::min(face_count, f + chunk); f < e; ++f)
                    if (faces[f * 3] >= 0)
                        out[at++] = int(f);
            }
        });
        return out;
    };

    constexpr size_t PARALLEL_MIN_FACES = 400000;
    if (face_count >= PARALLEL_MIN_FACES && tbb::this_task_arena::max_concurrency() > 1) {
        const BoundingBoxf3 box = tbb::parallel_reduce(
            tbb::blocked_range<size_t>(0, vert_count), BoundingBoxf3(),
            [&](const tbb::blocked_range<size_t> &r, BoundingBoxf3 acc) {
                for (size_t v = r.begin(); v < r.end(); ++v)
                    acc.merge(pos[v]);
                return acc;
            },
            [](BoundingBoxf3 a, const BoundingBoxf3 &b) {
                a.merge(b);
                return a;
            });
        // Each face's area in parallel, summed in order: the grid below is sized from it, and a sum in
        // another order would round differently and could move a cell boundary.
        double area = 0.0;
        {
            ScratchVector<double> face_area(face_count);
            tbb::parallel_for(tbb::blocked_range<size_t>(0, face_count), [&](const tbb::blocked_range<size_t> &r) {
                for (size_t f = r.begin(); f < r.end(); ++f)
                    face_area[f] = 0.5 * (pos[size_t(faces[f * 3 + 1])] - pos[size_t(faces[f * 3])])
                                             .cross(pos[size_t(faces[f * 3 + 2])] - pos[size_t(faces[f * 3])])
                                             .norm();
            });
            for (const double a : face_area)
                area += a;
        }

        // Progress and Cancel from whichever thread gets there: the callback is not written for
        // concurrent calls, so one at a time, and a thread that finds it busy simply carries on.
        std::atomic<size_t> removed{ 0 }, total_pops{ 0 }, total_stale{ 0 }, total_compactions{ 0 };
        std::atomic<bool>   stop{ false }, cost_detail{ false };
        std::mutex          progress_mutex;

        // In rounds. A cell cannot touch its border, and its ceiling is a guess at how far the serial
        // loop would go; both leave work behind. Each round asks again from what is left - a new
        // ceiling from the edges as they are now, and a grid shifted by half a cell, so the last
        // round's borders are this round's interiors - until a round no longer earns its setup.
        constexpr int MAX_ROUNDS = 4;
        for (int round = 0; round < MAX_ROUNDS && !stop.load(); ++round) {
            const size_t round_faces = active_faces;
            const bool   over_budget = round_faces > target_triangles && !locked_over_budget;

            // The ceiling. Edge costs only grow as collapses merge quadrics, so the k-th cheapest edge
            // now is a lower bound on the cost at which the serial loop would make its k-th collapse;
            // half of the collapses still needed is well inside what it would reach. Flat faces under
            // the harvest tolerance go whatever the budget.
            double ceiling = harvest_flat ? harvest_ceil : -1.0;
            if (over_budget) {
                const size_t        stride = std::max<size_t>(1, face_count / 200000);
                std::vector<double> sample((face_count + stride - 1) / stride, std::numeric_limits<double>::infinity());
                tbb::parallel_for(tbb::blocked_range<size_t>(0, sample.size()), [&](const tbb::blocked_range<size_t> &r) {
                    for (size_t i = r.begin(); i < r.end(); ++i) {
                        const size_t f = i * stride;
                        const int    a = faces[f * 3], b = faces[f * 3 + 1];
                        if (a >= 0 && (locked_vert.empty() || (!locked_vert[size_t(a)] && !locked_vert[size_t(b)])))
                            sample[i] = edge_entry(a, b).cost;
                    }
                });
                const size_t live = size_t(std::count_if(sample.begin(), sample.end(),
                                                         [](double c) { return std::isfinite(c); }));
                // Edges are about 1.5 per face and every collapse removes two faces.
                const double share = 0.5 * double(round_faces - target_triangles) / 2.0 / (1.5 * double(round_faces));
                if (live > 0) {
                    const size_t k = std::min(live - 1, size_t(share * double(live)));
                    std::nth_element(sample.begin(), sample.begin() + ptrdiff_t(k), sample.end());
                    ceiling = std::max(ceiling, sample[k]);
                }
            }
            if (ceiling < 0.0)
                break;

            // Cells from a uniform grid sized for a few tens of thousands of live faces each: big
            // enough that their borders are a small share of them, and many more of them than threads,
            // so a cell over a busy patch does not hold everyone up.
            //
            // Sized by the typical face where the faces are, not by the whole surface: refinement packs
            // them onto the painted part, and a grid sized by total area put twenty times the intended
            // count into each cell there - one of them, still running, held the whole round up.
            constexpr double         FACES_PER_CELL = 15000.0;
            const ScratchVector<int> live           = live_faces();
            double                   typical_area   = 0.0;
            {
                const size_t        stride = std::max<size_t>(1, live.size() / 100000);
                std::vector<double> sample;
                sample.reserve(live.size() / stride + 1);
                for (size_t i = 0; i < live.size(); i += stride) {
                    const size_t f = size_t(live[i]);
                    sample.push_back(0.5 * (pos[size_t(faces[f * 3 + 1])] - pos[size_t(faces[f * 3])])
                                               .cross(pos[size_t(faces[f * 3 + 2])] - pos[size_t(faces[f * 3])])
                                               .norm());
                }
                if (!sample.empty()) {
                    std::nth_element(sample.begin(), sample.begin() + ptrdiff_t(sample.size() / 2), sample.end());
                    typical_area = sample[sample.size() / 2];
                }
            }
            const double wanted = std::max(64.0, double(round_faces) / FACES_PER_CELL);
            double       h      = std::max(1e-6, std::sqrt(area / wanted));
            if (typical_area > 0.0)
                h = std::max(1e-6, std::min(h, std::sqrt(typical_area * FACES_PER_CELL)));
            Vec3i32      dims;
            for (;;) {
                for (int i = 0; i < 3; ++i)
                    dims[i] = int(std::floor(box.size()[i] / h)) + 2; // +1 for the shifted rounds
                if (double(dims.x()) * double(dims.y()) * double(dims.z()) <= double(1 << 22))
                    break;
                h *= 1.25;
            }
            const Vec3d origin = box.min - Vec3d::Constant((round & 1) ? 0.5 * h : 0.0);
            ScratchVector<int>       face_cell = scratch_filled(face_count, -1);
            tbb::parallel_for(tbb::blocked_range<size_t>(0, live.size()), [&](const tbb::blocked_range<size_t> &r) {
                for (size_t li = r.begin(); li < r.end(); ++li) {
                    const size_t f = size_t(live[li]);
                    const Vec3d m = (pos[size_t(faces[f * 3])] + pos[size_t(faces[f * 3 + 1])] +
                                     pos[size_t(faces[f * 3 + 2])]) / 3.0 - origin;
                    Vec3i32     g;
                    for (int i = 0; i < 3; ++i)
                        g[i] = std::clamp(int(m[i] / h), 0, dims[i] - 1);
                    face_cell[f] = (g.z() * dims.y() + g.y()) * dims.x() + g.x();
                }
            });
            // Grid slots to dense cell ids, in first-seen order, so the result never depends on timing.
            std::vector<int> grid_id(size_t(dims.x()) * size_t(dims.y()) * size_t(dims.z()), -1);
            int              cells = 0;
            for (const int f : live) {
                int &c = face_cell[size_t(f)];
                if (c >= 0) {
                    int &id = grid_id[size_t(c)];
                    if (id < 0)
                        id = cells++;
                    c = id;
                }
            }
            // A vertex is its faces' cell when they all share one, else on a border; from its own live
            // faces, so the vertices go in parallel.
            vcell.resize(vert_count);
            tbb::parallel_for(tbb::blocked_range<size_t>(0, vert_count), [&](const tbb::blocked_range<size_t> &r) {
                for (size_t v = r.begin(); v < r.end(); ++v) {
                    int o = -1;
                    for (int s = vf_head[v]; s >= 0 && o != -2; s = slot_next[size_t(s)]) {
                        const int c = face_cell[size_t(slot_face[size_t(s)])];
                        if (c >= 0)
                            o = (o == -1 || o == c) ? c : -2;
                    }
                    vcell[v] = (!locked_vert.empty() && locked_vert[v]) ? -2 : o;
                }
            });
            // Each cell's faces in the order of `live`: counted per chunk of it, then each chunk writes
            // its own from where the chunks before it left off in that cell.
            std::vector<size_t> cell_start(size_t(cells) + 1, 0);
            std::vector<int>    cell_faces;
            {
                constexpr size_t      chunk  = size_t(1) << 16;
                const size_t          chunks = (live.size() + chunk - 1) / chunk;
                std::vector<uint32_t> at(chunks * size_t(cells), 0);
                tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
                    for (size_t ch = r.begin(); ch < r.end(); ++ch)
                        for (size_t i = ch * chunk, e = std::min(live.size(), i + chunk); i < e; ++i)
                            if (const int c = face_cell[size_t(live[i])]; c >= 0)
                                ++at[ch * size_t(cells) + size_t(c)];
                });
                size_t total = 0;
                for (int c = 0; c < cells; ++c) {
                    cell_start[size_t(c)] = total;
                    for (size_t ch = 0; ch < chunks; ++ch) {
                        const uint32_t k = at[ch * size_t(cells) + size_t(c)];
                        at[ch * size_t(cells) + size_t(c)] = uint32_t(total);
                        total += k;
                    }
                }
                cell_start[size_t(cells)] = total;
                cell_faces.resize(total);
                tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
                    for (size_t ch = r.begin(); ch < r.end(); ++ch)
                        for (size_t i = ch * chunk, e = std::min(live.size(), i + chunk); i < e; ++i)
                            if (const int c = face_cell[size_t(live[i])]; c >= 0)
                                cell_faces[at[ch * size_t(cells) + size_t(c)]++] = live[i];
                });
            }

            const size_t removed_before = removed.load();
            // Biggest cells first, each thread taking the next as it frees up, so no large cell starts
            // last and holds the round open. The cells share nothing, so the order changes no result.
            std::vector<int> by_size(static_cast<size_t>(cells));
            for (int c = 0; c < cells; ++c)
                by_size[size_t(c)] = c;
            std::stable_sort(by_size.begin(), by_size.end(), [&cell_start](int a, int b) {
                return cell_start[size_t(a) + 1] - cell_start[size_t(a)] > cell_start[size_t(b) + 1] - cell_start[size_t(b)];
            });
            std::atomic<size_t> next_cell{ 0 };
            const int           workers = std::min(cells, tbb::this_task_arena::max_concurrency());
            tbb::parallel_for(tbb::blocked_range<int>(0, workers, 1), [&](const tbb::blocked_range<int> &) {
                for (size_t at; (at = next_cell.fetch_add(1)) < by_size.size();) {
                    const int cell = by_size[at];
                    Queue q;
                    q.active_faces = cell_start[size_t(cell) + 1] - cell_start[size_t(cell)];
                    // Each interior edge is seen from both of its faces; taking it only where it runs
                    // low to high pushes it once.
                    for (size_t i = cell_start[size_t(cell)]; i < cell_start[size_t(cell) + 1]; ++i) {
                        const size_t f = size_t(cell_faces[i]);
                        for (int e = 0; e < 3; ++e) {
                            const int va = faces[f * 3 + size_t(e)], vb = faces[f * 3 + size_t((e + 1) % 3)];
                            if (va < vb && vcell[size_t(va)] == cell && vcell[size_t(vb)] == cell)
                                q.heap.push_back(edge_entry(va, vb));
                        }
                    }
                    std::make_heap(q.heap.begin(), q.heap.end(), std::greater<HeapEntry>());
                    size_t counted = q.active_faces; // faces at the last report into `removed`
                    while (!q.heap.empty() && !stop.load(std::memory_order_relaxed)) {
                        const HeapEntry top = heap_pop(q);
                        if (top.cost > ceiling)
                            break;
                        if (try_collapse(q, top, cell) && top.cost > harvest_ceil)
                            cost_detail.store(true, std::memory_order_relaxed);
                        if ((++q.pops & 0x3fff) == 0 && on_progress) {
                            const size_t delta = counted - q.active_faces;
                            const size_t done  = removed.fetch_add(delta) + delta;
                            counted            = q.active_faces;
                            if (std::unique_lock<std::mutex> lock(progress_mutex, std::try_to_lock); lock.owns_lock())
                                if (!on_progress(std::min(1.0, double(done) / double(to_remove))))
                                    stop.store(true);
                        }
                    }
                    removed.fetch_add(counted - q.active_faces);
                    total_pops.fetch_add(q.pops);
                    total_stale.fetch_add(q.stale_pops);
                    total_compactions.fetch_add(q.compactions);
                }
            });
            const size_t round_removed = removed.load() - removed_before;
            active_faces -= round_removed;
            BOOST_LOG_TRIVIAL(info) << "TextureBake decimate: parallel round " << round << " over " << cells
                                    << " cells, ceiling " << ceiling << ", " << round_faces << " -> " << active_faces
                                    << " faces";
            // Done when a round sheds little, or when what is left to reach the target is too little to
            // be worth another setup.
            if (round_removed < round_faces / 50 ||
                (active_faces > target_triangles && active_faces - target_triangles < active_faces / 20))
                break;
        }
        pops        = total_pops.load();
        stale_pops  = total_stale.load();
        compactions = total_compactions.load();
        canceled    = stop.load();
        if (cost_detail.load())
            result.target_cost_detail = true;
        vcell.clear(); // the serial pass owns everything
    }

    // ---- The serial pass ------------------------------------------------------------------------
    Queue main;
    main.active_faces = active_faces;
    if (!canceled) {
        // Every live, unlocked edge once. The costs are independent of one another, so they are
        // computed in parallel and heapified in one go.
        //
        // Each edge from the first face side that has it, in the order of the faces: sorted by edge to
        // find each one's first side, then those put back in face order - which is the heap's input
        // order, and so what decides how its ties fall.
        ScratchVector<uint32_t> seeds;
        {
            const ScratchVector<int> live = live_faces();
            struct Side
            {
                uint64_t key;
                uint32_t slot;
                bool     operator<(const Side &o) const { return key != o.key ? key < o.key : slot < o.slot; }
            };
            constexpr uint64_t  NO_EDGE = std::numeric_limits<uint64_t>::max();
            ScratchVector<Side> sides(live.size() * 3);
            tbb::parallel_for(tbb::blocked_range<size_t>(0, live.size()), [&](const tbb::blocked_range<size_t> &r) {
                for (size_t i = r.begin(); i < r.end(); ++i) {
                    const size_t f = size_t(live[i]);
                    for (int e = 0; e < 3; ++e) {
                        const int va = faces[f * 3 + size_t(e)], vb = faces[f * 3 + size_t((e + 1) % 3)];
                        const bool locked = !locked_vert.empty() && (locked_vert[size_t(va)] || locked_vert[size_t(vb)]);
                        sides[i * 3 + size_t(e)] = { locked ? NO_EDGE : (uint64_t(uint32_t(std::min(va, vb))) << 32) | uint32_t(std::max(va, vb)),
                                                     uint32_t(f * 3 + size_t(e)) };
                    }
                }
            });
            tbb::parallel_sort(sides.begin(), sides.end());
            for (size_t i = 0; i < sides.size() && sides[i].key != NO_EDGE; ++i)
                if (i == 0 || sides[i].key != sides[i - 1].key)
                    seeds.push_back(sides[i].slot);
            tbb::parallel_sort(seeds.begin(), seeds.end());
        }
        main.heap.resize(seeds.size());
        tbb::parallel_for(tbb::blocked_range<size_t>(0, seeds.size()), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t i = r.begin(); i < r.end(); ++i) {
                const size_t s = seeds[i];
                main.heap[i]   = edge_entry(faces[s], faces[s - s % 3 + (s % 3 + 1) % 3]);
            }
        });
        std::make_heap(main.heap.begin(), main.heap.end(), std::greater<HeapEntry>());
    }

    double last_progress = 0.0;
    while (!canceled && !main.heap.empty()) {
        if (main.active_faces <= target_triangles) {
            if (!harvest_flat)
                break;
            reached_target = true;
        }

        const HeapEntry top = heap_pop(main);
        ++main.pops;
        if (on_progress) {
            // Every 16 k pops as well as whenever the fraction moves: this is the only place a cancel
            // is seen, and past the target the fraction stops moving.
            const double p = std::min(1.0, double(init_faces - main.active_faces) / double(to_remove));
            if (p - last_progress > 0.005 || (main.pops & 0x3fff) == 0) {
                last_progress = p;
                if (!on_progress(p))
                    break;
            }
        }
        // The popped entry is the cheapest left, so exceeding the tolerance ends the run.
        if (reached_target && top.cost > harvest_ceil)
            break;
        if (try_collapse(main, top, -1) && !reached_target && top.cost > harvest_ceil)
            result.target_cost_detail = true;
    }
    active_faces = main.active_faces;
    pops += main.pops;
    stale_pops += main.stale_pops;
    compactions += main.compactions;

    BOOST_LOG_TRIVIAL(info) << "TextureBake decimate: pops=" << pops << " stale=" << stale_pops
                            << " compactions=" << compactions << " heap_peak=" << main.heap.capacity()
                            << " faces=" << active_faces;

    // Rebuild from the surviving faces, with per-face normals.
    TriSoup                 &out  = result.geometry;
    const ScratchVector<int> live = live_faces();
    out.pos.resize(live.size() * 3);
    out.nrm.resize(live.size() * 3);
    if (!face_color.empty())
        result.face_color.resize(live.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, live.size()), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t i = r.begin(); i < r.end(); ++i) {
            const size_t f = size_t(live[i]);
            if (!face_color.empty())
                result.face_color[i] = f < face_color.size() ? face_color[f] : -1;
            const Vec3f a   = pos[size_t(faces[f * 3])].cast<float>();
            const Vec3f b   = pos[size_t(faces[f * 3 + 1])].cast<float>();
            const Vec3f c   = pos[size_t(faces[f * 3 + 2])].cast<float>();
            const Vec3f nrm = (b - a).cross(c - a).normalized();
            out.pos[i * 3] = a; out.pos[i * 3 + 1] = b; out.pos[i * 3 + 2] = c;
            out.nrm[i * 3] = out.nrm[i * 3 + 1] = out.nrm[i * 3 + 2] = nrm;
        }
    });
    return result;
}

} // namespace TextureBake
} // namespace Slic3r
