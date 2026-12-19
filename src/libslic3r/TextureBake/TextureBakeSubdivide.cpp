#include "TextureBakeSubdivide.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TextureBake/TextureBakeIndex.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <math.h>
#include <unordered_map>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>
#include <tbb/parallel_sort.h>
#include <vector>
#include <utility>

namespace Slic3r {
namespace TextureBake {

namespace {

double edge_len_sq(const VertStore &v, int a, int b)
{
    return (v.pos[size_t(a)] - v.pos[size_t(b)]).squaredNorm();
}

// Both indexers accumulate raw, area-weighted cross products and normalise once at the end.
void normalize_store_normals(VertStore &verts)
{
    for (Vec3d &n : verts.nrm) {
        const double len = n.norm();
        n = (len > 0.0) ? Vec3d(n / len) : Vec3d(0.0, 0.0, 1.0);
    }
}

struct PassResult
{
    // Left uninitialised when sized: the parallel rebuild writes every entry.
    ScratchVector<int>     indices;
    ScratchVector<uint8_t> face_excluded;
    ScratchVector<int>     face_parent_id;
    bool                   changed = false;
    bool                 capped  = false;
};

// Three steps, so that no T-junction can appear:
//   1.   Mark every too-long edge globally, so both triangles on a shared edge decide alike.
//   1.5  Predict the exact resulting count from the marks (0->1, 1->2, 2->3, 3->4) and abort the
//        *whole* pass if it exceeds the cap - a partial pass leaves split parents beside unsplit
//        neighbours, the very crack step 1 prevents.
//   2.   Rebuild, allocating once at the now-known size.
//
// The pass runs in parallel and comes out as one walk over the triangles in order would: a split edge's
// midpoint is numbered by the first triangle corner that asks for it, and a vertex's canonical id is the
// first vertex at its position. Edges are found by sorting rather than hashing, which is what lets the
// passes run on every core; done serially they were most of a fine bake's refinement time.
PassResult subdivide_pass(VertStore &verts, const ScratchVector<int> &indices, double max_edge_length,
                          int safety_cap, const ScratchVector<uint8_t> &face_excluded,
                          const ScratchVector<int> &face_parent_id, const SubdivideWithinFn &within)
{
    PassResult   out;
    const double max_sq     = max_edge_length * max_edge_length;
    const size_t tri_count  = indices.size() / 3;
    const size_t slot_count = tri_count * 3;
    const bool   have_canon = !verts.canon.empty();

    // Slot t*3+k is triangle t's edge k, from corner k to corner k+1: ab, bc, ca.
    const auto slot_from = [&](size_t s) { return indices[s]; };
    const auto slot_to   = [&](size_t s) { return indices[s - s % 3 + (s % 3 + 1) % 3]; };

    // Graded, an edge splits while it is longer than max_edge_length + SUBDIVIDE_GRADE * (d - len/2),
    // d its midpoint's distance from the region; less half the length bounds the edge's own distance
    // from below, so the test errs toward splitting. Solved for d, that is the region coming within the
    // radius below. It reads the positions alone, so two triangles sharing the edge agree.
    const auto too_long = [&](int a, int b, const Vec3d &facing) {
        const double len_sq = edge_len_sq(verts, a, b);
        if (len_sq <= max_sq)
            return false;
        if (!within)
            return true;
        const double len = std::sqrt(len_sq);
        return within((verts.pos[size_t(a)] + verts.pos[size_t(b)]) * 0.5,
                      0.5 * len + (len - max_edge_length) / SUBDIVIDE_GRADE, facing);
    };
    ScratchVector<uint8_t> want(tri_count);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, tri_count), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t t = range.begin(); t < range.end(); ++t) {
            const int a = indices[t * 3], b = indices[t * 3 + 1], c = indices[t * 3 + 2];
            Vec3d     n = (verts.pos[size_t(b)] - verts.pos[size_t(a)]).cross(verts.pos[size_t(c)] - verts.pos[size_t(a)]);
            if (const double l = n.norm(); l > 0.0)
                n /= l;
            want[t] = uint8_t(too_long(a, b, n)) | uint8_t(too_long(b, c, n) << 1) | uint8_t(too_long(c, a, n) << 2);
        }
    });

    // The edges. A mark is decided per pair of canonical ids, so split copies either side of a sharp
    // edge see one another's decision; a midpoint belongs to the pair of vertices, since two such copies
    // need their own midpoints, their normals differing though the position does not.
    struct Edge
    {
        uint64_t mark_key, vert_key;
        uint32_t slot;
        bool     operator<(const Edge &o) const
        {
            return mark_key != o.mark_key ? mark_key < o.mark_key :
                   vert_key != o.vert_key ? vert_key < o.vert_key : slot < o.slot;
        }
    };
    const auto pair_key = [](int64_t u, int64_t v) {
        return u < v ? (uint64_t(u) << 32) | uint64_t(v) : (uint64_t(v) << 32) | uint64_t(u);
    };
    // Only an edge longer than the target can be marked, and the copies of one edge are all as long as
    // each other, so the shorter ones - most of them, in the last passes - are left out of the sort.
    constexpr size_t      chunk  = size_t(1) << 15;
    const size_t          chunks = (slot_count + chunk - 1) / chunk;
    std::vector<size_t>   chunk_start(chunks + 1, 0);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t c = range.begin(); c < range.end(); ++c) {
            size_t k = 0;
            for (size_t s = c * chunk, e = std::min(slot_count, s + chunk); s < e; ++s)
                k += edge_len_sq(verts, slot_from(s), slot_to(s)) > max_sq;
            chunk_start[c + 1] = k;
        }
    });
    for (size_t c = 0; c < chunks; ++c)
        chunk_start[c + 1] += chunk_start[c];
    if (chunk_start[chunks] == 0) {
        return out; // changed stays false and the caller keeps what it has: nothing left to refine
    }
    ScratchVector<Edge> edges(chunk_start[chunks]);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t c = range.begin(); c < range.end(); ++c) {
            size_t at = chunk_start[c];
            for (size_t s = c * chunk, e = std::min(slot_count, s + chunk); s < e; ++s) {
                const int a = slot_from(s), b = slot_to(s);
                if (edge_len_sq(verts, a, b) <= max_sq)
                    continue;
                edges[at++] = { have_canon ? pair_key(verts.canon[size_t(a)], verts.canon[size_t(b)]) : pair_key(a, b),
                                pair_key(a, b), uint32_t(s) };
            }
        }
    });
    tbb::parallel_sort(edges.begin(), edges.end());
    constexpr uint32_t    NO_GROUP = UINT32_MAX; // a short edge
    ScratchVector<uint32_t> mark_group = scratch_filled(slot_count, NO_GROUP), vert_group = scratch_filled(slot_count, NO_GROUP);
    // Groups numbered in the sorted order: each chunk counts where groups start, and the counts before
    // it say what its first group's number is.
    const size_t        edge_count  = edges.size();
    const size_t        edge_chunks = (edge_count + chunk - 1) / chunk;
    std::vector<size_t> mark_before(edge_chunks + 1, 0), vert_before(edge_chunks + 1, 0);
    const auto new_mark = [&edges](size_t i) { return i == 0 || edges[i].mark_key != edges[i - 1].mark_key; };
    const auto new_vert = [&edges, &new_mark](size_t i) { return new_mark(i) || edges[i].vert_key != edges[i - 1].vert_key; };
    tbb::parallel_for(tbb::blocked_range<size_t>(0, edge_chunks, 1), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t c = range.begin(); c < range.end(); ++c) {
            size_t m = 0, v = 0;
            for (size_t i = c * chunk, e = std::min(edge_count, i + chunk); i < e; ++i) {
                m += new_mark(i);
                v += new_vert(i);
            }
            mark_before[c + 1] = m;
            vert_before[c + 1] = v;
        }
    });
    for (size_t c = 0; c < edge_chunks; ++c) {
        mark_before[c + 1] += mark_before[c];
        vert_before[c + 1] += vert_before[c];
    }
    const uint32_t        mark_groups = uint32_t(mark_before[edge_chunks]);
    ScratchVector<uint32_t> vert_group_first(vert_before[edge_chunks]); // its lowest slot
    ScratchVector<uint32_t> vert_group_mark(vert_before[edge_chunks]);  // the mark group it is in
    tbb::parallel_for(tbb::blocked_range<size_t>(0, edge_chunks, 1), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t c = range.begin(); c < range.end(); ++c) {
            size_t m = mark_before[c], v = vert_before[c];
            for (size_t i = c * chunk, e = std::min(edge_count, i + chunk); i < e; ++i) {
                m += new_mark(i);
                if (new_vert(i)) {
                    vert_group_first[v] = edges[i].slot;
                    vert_group_mark[v]  = uint32_t(m - 1);
                    ++v;
                }
                mark_group[edges[i].slot] = uint32_t(m - 1);
                vert_group[edges[i].slot] = uint32_t(v - 1);
            }
        }
    });
    edges = {};

    // Step 1. An excluded triangle marks none of its own edges while left alone, so its interior never
    // refines; its boundary edges are still marked by an included neighbour, and ungraded it follows
    // that split. Graded, one the refinement reaches marks its own too-long edges too, and so on
    // outward. An earlier bake's relief meets the paint along edges already at the target length, so
    // it is never reached and stays as it was.
    std::vector<uint8_t> marked(mark_groups, 0);
    bool                 any_marked  = false;
    const auto           mark_wanted = [&](size_t t) {
        for (int k = 0; k < 3; ++k)
            if (want[t] & (1 << k)) {
                marked[mark_group[t * 3 + size_t(k)]] = 1;
                any_marked                            = true;
            }
    };
    const auto is_marked = [&](size_t s) { return mark_group[s] != NO_GROUP && marked[mark_group[s]] != 0; };
    std::vector<size_t> unreached;
    for (size_t t = 0; t < tri_count; ++t)
        if (face_excluded.empty() || !face_excluded[t])
            mark_wanted(t);
        else if (within && want[t] != 0)
            unreached.push_back(t);
    // Marks only accumulate, so the order the reached triangles are taken in does not matter.
    for (size_t n = 0; n != unreached.size();) {
        n = unreached.size();
        unreached.erase(std::remove_if(unreached.begin(), unreached.end(), [&](size_t t) {
            const bool reached = is_marked(t * 3) || is_marked(t * 3 + 1) || is_marked(t * 3 + 2);
            if (reached)
                mark_wanted(t);
            return reached;
        }), unreached.end());
    }
    if (!any_marked) {
        return out; // changed stays false and the caller keeps what it has: nothing left to refine
    }

    // Step 1.5. Each triangle's three marks (bit 0 = ab, 1 = bc, 2 = ca) and where its children go.
    ScratchVector<uint8_t> tri_marks(tri_count);
    ScratchVector<size_t>  first_child = scratch_filled<size_t>(tri_count + 1, 0);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, tri_count), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t t = range.begin(); t < range.end(); ++t) {
            const uint8_t m    = uint8_t(is_marked(t * 3)) | uint8_t(is_marked(t * 3 + 1) << 1) |
                                 uint8_t(is_marked(t * 3 + 2) << 2);
            tri_marks[t]       = m;
            const int n        = (m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1);
            first_child[t + 1] = (n == 0) ? 1 : size_t(n + 1);
        }
    });
    for (size_t t = 0; t < tri_count; ++t)
        first_child[t + 1] += first_child[t];
    const size_t predicted = first_child[tri_count];
    if (predicted > size_t(safety_cap)) {
        out.capped = true;
        return out; // coarser than asked for, but watertight; the caller keeps what it has
    }

    // The midpoints, numbered in the order of the first slot asking for each: a count per chunk of
    // slots that are some split edge's first, then each chunk numbers its own from where the ones
    // before it left off.
    const auto first_split = [&](size_t s) {
        const uint32_t g = vert_group[s];
        return g != NO_GROUP && vert_group_first[g] == s && marked[vert_group_mark[g]] != 0;
    };
    const size_t        slot_chunks = (slot_count + chunk - 1) / chunk;
    std::vector<size_t> split_before(slot_chunks + 1, 0);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, slot_chunks, 1), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t c = range.begin(); c < range.end(); ++c) {
            size_t k = 0;
            for (size_t s = c * chunk, e = std::min(slot_count, s + chunk); s < e; ++s)
                k += first_split(s);
            split_before[c + 1] = k;
        }
    });
    for (size_t c = 0; c < slot_chunks; ++c)
        split_before[c + 1] += split_before[c];
    const size_t     split_count = split_before[slot_chunks];
    const size_t     base = verts.count();
    ScratchVector<int> midpoint = scratch_filled(vert_group_first.size(), -1);
    scratch_grow(verts.pos, base + split_count);
    scratch_grow(verts.nrm, base + split_count);
    const bool have_wgt = !verts.wgt.empty();
    if (have_wgt)
        scratch_grow(verts.wgt, base + split_count);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, slot_chunks, 1), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t c = range.begin(); c < range.end(); ++c) {
            size_t idx = base + split_before[c];
            for (size_t s = c * chunk, e = std::min(slot_count, s + chunk); s < e; ++s) {
                if (!first_split(s))
                    continue;
                const int a     = slot_from(s), b = slot_to(s);
                verts.pos[idx]  = (verts.pos[size_t(a)] + verts.pos[size_t(b)]) * 0.5;
                Vec3d        n  = verts.nrm[size_t(a)] + verts.nrm[size_t(b)];
                const double nl = n.norm();
                verts.nrm[idx]  = (nl > 0.0) ? Vec3d(n / nl) : verts.nrm[size_t(a)];
                if (have_wgt)
                    verts.wgt[idx] = (verts.wgt[size_t(a)] + verts.wgt[size_t(b)]) * 0.5;
                midpoint[vert_group[s]] = int(idx);
                ++idx;
            }
        }
    });
    if (have_canon) {
        // The first vertex at each position, which is what the canonical id is.
        ScratchVector<Vec3f> pos(verts.count());
        tbb::parallel_for(tbb::blocked_range<size_t>(0, pos.size()), [&](const tbb::blocked_range<size_t> &range) {
            for (size_t v = range.begin(); v < range.end(); ++v)
                pos[v] = verts.pos[v].cast<float>();
        });
        const WeldResult welded = weld_vertices(pos, WELD_GRID_GEOMETRY);
        scratch_grow(verts.canon, verts.count());
        tbb::parallel_for(tbb::blocked_range<size_t>(base, verts.count()), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t v = r.begin(); v < r.end(); ++v)
                verts.canon[v] = welded.first[size_t(welded.vertex_id[v])];
        });
    }

    // Step 2.
    out.indices.resize(predicted * 3);
    if (!face_excluded.empty())
        out.face_excluded.resize(predicted);
    if (!face_parent_id.empty())
        out.face_parent_id.resize(predicted);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, tri_count), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t t = range.begin(); t < range.end(); ++t) {
            size_t     fi   = first_child[t];
            size_t     wi   = fi * 3;
            const auto emit = [&](int x, int y, int z) {
                out.indices[wi++] = x; out.indices[wi++] = y; out.indices[wi++] = z;
            };
            const int     a    = indices[t * 3], b = indices[t * 3 + 1], c = indices[t * 3 + 2];
            const uint8_t excl = face_excluded.empty() ? uint8_t(0) : face_excluded[t];
            const int     pid  = face_parent_id.empty() ? 0 : face_parent_id[t];
            const bool    s_ab = (tri_marks[t] & 1) != 0, s_bc = (tri_marks[t] & 2) != 0, s_ca = (tri_marks[t] & 4) != 0;
            const int     n    = int(s_ab) + int(s_bc) + int(s_ca);
            const auto    mid  = [&](int k) { return midpoint[vert_group[t * 3 + size_t(k)]]; };

            if (n == 0) {
                emit(a, b, c);
            } else if (n == 3) {
                //        a
                //       / \
                //     mCA-mAB
                //     / \ / \
                //    c--mBC--b
                const int m_ab = mid(0), m_bc = mid(1), m_ca = mid(2);
                emit(a, m_ab, m_ca);
                emit(m_ab, b, m_bc);
                emit(m_ca, m_bc, c);
                emit(m_ab, m_bc, m_ca);
            } else if (n == 1) {
                if (s_ab) {
                    const int m = mid(0);
                    emit(a, m, c);
                    emit(m, b, c);
                } else if (s_bc) {
                    const int m = mid(1);
                    emit(a, b, m);
                    emit(a, m, c);
                } else {
                    const int m = mid(2);
                    emit(a, b, m);
                    emit(m, b, c);
                }
            } else {
                // A corner triangle on the untouched-edge vertex, then the remaining quadrilateral split
                // along the midpoint-to-midpoint diagonal, which keeps the winding consistent.
                //
                // A sliver parent propagates: that inner diagonal inherits half the short edge and hands
                // the sliver to two children per pass. No better diagonal exists - one avoiding the
                // midpoints must pass through one of them, giving a zero-area triangle. Regularization
                // removes such slivers before the mesh reaches here.
                if (!s_ab) { // fan from c
                    const int m_bc = mid(1), m_ca = mid(2);
                    emit(a, b, m_bc);
                    emit(a, m_bc, m_ca);
                    emit(c, m_ca, m_bc);
                } else if (!s_bc) { // fan from a
                    const int m_ab = mid(0), m_ca = mid(2);
                    emit(a, m_ab, m_ca);
                    emit(m_ab, b, c);
                    emit(m_ab, c, m_ca);
                } else { // fan from b
                    const int m_ab = mid(0), m_bc = mid(1);
                    emit(b, m_bc, m_ab);
                    emit(a, m_ab, m_bc);
                    emit(a, m_bc, c);
                }
            }
            for (; fi < first_child[t + 1]; ++fi) {
                if (!out.face_excluded.empty())  out.face_excluded[fi]  = excl;
                if (!out.face_parent_id.empty()) out.face_parent_id[fi] = pid;
            }
        }
    });

    out.changed = true;
    return out;
}

} // namespace

IndexedMesh to_indexed_fast(const TriSoup &geometry)
{
    // Preview path: a plain position merge - no clustering, no sharp-edge splitting, no canonical ids.
    IndexedMesh       out;
    const size_t      n = geometry.pos.size();
    QuantizedPointMap vert_map(WELD_GRID_GEOMETRY, std::min(n, size_t(1) << 22));
    out.indices.resize(n);
    const bool has_w = !geometry.exclude_weight.empty();

    for (size_t i = 0; i < n; ++i) {
        const Vec3f &p   = geometry.pos[i];
        const Vec3f  nf  = geometry.nrm.empty() ? Vec3f(0.f, 0.f, 1.f) : geometry.nrm[i];
        const int    idx = vert_map.get_or_set(p, int(out.verts.count()));
        if (vert_map.inserted()) {
            out.verts.push(p.cast<double>(), nf.cast<double>());
            if (has_w)
                out.verts.wgt.push_back(double(geometry.exclude_weight[i]));
        } else {
            out.verts.nrm[size_t(idx)] += nf.cast<double>();
            // Merge exclusion by maximum: any excluded face marks the shared vertex.
            if (has_w && double(geometry.exclude_weight[i]) > out.verts.wgt[size_t(idx)])
                out.verts.wgt[size_t(idx)] = double(geometry.exclude_weight[i]);
        }
        out.indices[i] = idx;
    }
    normalize_store_normals(out.verts);
    return out;
}

IndexedMesh to_indexed(const TriSoup &geometry)
{
    // Export path. Two vertices at one position merge only when their face normals agree to within
    // SUBDIVIDE_SHARP_ANGLE_DEG, which keeps a cylinder from faceting while stopping a cube's edge
    // normal from leaking into the flat face interiors as subdivision carries it inward.
    IndexedMesh  out;
    out.has_canon      = true;
    const size_t n     = geometry.pos.size();
    const bool   has_w = !geometry.exclude_weight.empty();
    const double sharp_cos = std::cos(SUBDIVIDE_SHARP_ANGLE_DEG * M_PI / 180.0);

    // Per-face normals: unit for the angle test, raw for the area-weighted accumulation.
    std::vector<Vec3d> face_unit(n), face_raw(n);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, n / 3), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t f = range.begin(); f < range.end(); ++f) {
            const size_t t   = f * 3;
            const Vec3d  a   = geometry.pos[t].cast<double>();
            const Vec3d  r   = (geometry.pos[t + 1].cast<double>() - a).cross(
                                 geometry.pos[t + 2].cast<double>() - a);
            const double len = r.norm();
            const Vec3d  u   = (len > 0.0) ? Vec3d(r / len) : Vec3d(0.0, 0.0, 1.0);
            for (int v = 0; v < 3; ++v) {
                face_unit[t + size_t(v)] = u;
                face_raw[t + size_t(v)]  = r;
            }
        }
    });

    out.indices.resize(n);
    out.pos_canon_map = QuantizedPointMap(WELD_GRID_GEOMETRY, std::min(n, size_t(1) << 22));
    struct Cluster { int idx; Vec3d fn_unit; };
    std::unordered_map<int, std::vector<Cluster>> clusters_by_canon;

    for (size_t i = 0; i < n; ++i) {
        const Vec3f &p = geometry.pos[i];
        // The first vertex at a position becomes its canonical id; later split copies share it.
        const int  canon_id       = out.pos_canon_map.get_or_set(p, int(out.verts.count()));
        const bool fresh_position = out.pos_canon_map.inserted();

        const auto add_vertex = [&](int canon) {
            const int idx = out.verts.push(p.cast<double>(), face_raw[i]);
            if (has_w)
                out.verts.wgt.push_back(double(geometry.exclude_weight[i]));
            out.verts.canon.push_back(canon);
            return idx;
        };

        if (fresh_position) {
            const int idx = add_vertex(canon_id);
            clusters_by_canon[canon_id].push_back({ idx, face_unit[i] });
            out.indices[i] = idx;
            continue;
        }

        std::vector<Cluster> &clusters = clusters_by_canon[canon_id];
        bool                  matched  = false;
        for (Cluster &cl : clusters) {
            if (cl.fn_unit.dot(face_unit[i]) < sharp_cos)
                continue;
            out.verts.nrm[size_t(cl.idx)] += face_raw[i];
            if (has_w && double(geometry.exclude_weight[i]) > out.verts.wgt[size_t(cl.idx)])
                out.verts.wgt[size_t(cl.idx)] = double(geometry.exclude_weight[i]);
            // Track the running average, so gradual curvature stays in one cluster instead of
            // fragmenting when a distant face exceeds the threshold against the seed's fixed normal.
            cl.fn_unit += face_unit[i];
            if (const double rl = cl.fn_unit.norm(); rl > 0.0)
                cl.fn_unit /= rl;
            out.indices[i] = cl.idx;
            matched        = true;
            break;
        }
        if (!matched) {
            // A sharp-edge split: a new vertex at the same position, sharing its canonical id.
            const int idx = add_vertex(canon_id);
            clusters.push_back({ idx, face_unit[i] });
            out.indices[i] = idx;
        }
    }

    normalize_store_normals(out.verts);
    return out;
}

TriSoup to_non_indexed(const VertStore &verts, const ScratchVector<int> &indices,
                       const ScratchVector<uint8_t> &face_excluded)
{
    TriSoup      out;
    const size_t tri_count = indices.size() / 3;
    out.pos.resize(tri_count * 3);
    out.nrm.resize(tri_count * 3);
    const bool want_weights = !face_excluded.empty() || !verts.wgt.empty();
    if (want_weights)
        out.exclude_weight.resize(tri_count * 3);

    // Each triangle writes only its own three slots, so this is a plain parallel gather.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, tri_count), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t t = r.begin(); t < r.end(); ++t) {
            // The per-face flag, not the interpolated weight: merging by maximum can push an *included*
            // face's corners to 1 when it borders two excluded neighbours, wrongly excluding it.
            const bool  have_face_flag = !face_excluded.empty();
            const float face_w         = have_face_flag ? (face_excluded[t] ? 1.f : 0.f) : 0.f;
            for (int v = 0; v < 3; ++v) {
                const size_t vidx = size_t(indices[t * 3 + size_t(v)]);
                out.pos[t * 3 + size_t(v)] = verts.pos[vidx].cast<float>();
                out.nrm[t * 3 + size_t(v)] = verts.nrm[vidx].cast<float>();
                if (want_weights)
                    out.exclude_weight[t * 3 + size_t(v)] =
                        have_face_flag ? face_w : float(verts.wgt[vidx]);
            }
        }
    });
    return out;
}

SubdivideResult subdivide(const TriSoup &geometry, double max_edge_length,
                          const std::vector<uint8_t> &face_excluded, bool fast, int safety_cap,
                          const SubdivideProgressFn &on_progress, const SubdivideWithinFn &within)
{
    SubdivideResult result;
    if (geometry.empty() || max_edge_length <= 0.0) {
        result.geometry = geometry;
        return result;
    }

    IndexedMesh        indexed   = fast ? to_indexed_fast(geometry) : to_indexed(geometry);

    // Triangles with two corners at one point are left out. They have no area, so nothing of the
    // surface goes with them, and the edges they share with their neighbours lie on those neighbours'
    // own. Refined, each one's long edges kept splitting and its pieces stayed degenerate: a picture
    // plate's 72 became 157 thousand, carried by every stage until the repair dropped them.
    const size_t           initial_tris = indexed.indices.size() / 3;
    ScratchVector<int>     current_indices;
    ScratchVector<uint8_t> current_excluded;
    ScratchVector<int>     current_parent;
    current_indices.reserve(indexed.indices.size());
    current_parent.reserve(initial_tris);
    for (size_t i = 0; i < initial_tris; ++i) {
        const int a = indexed.indices[i * 3], b = indexed.indices[i * 3 + 1], c = indexed.indices[i * 3 + 2];
        const Vec3d &pa = indexed.verts.pos[size_t(a)], &pb = indexed.verts.pos[size_t(b)], &pc = indexed.verts.pos[size_t(c)];
        if (pa == pb || pb == pc || pa == pc)
            continue;
        current_indices.insert(current_indices.end(), { a, b, c });
        if (!face_excluded.empty())
            current_excluded.push_back(i < face_excluded.size() ? face_excluded[i] : 0);
        current_parent.push_back(int(i));
    }

    for (int iter = 0; iter < SUBDIVIDE_MAX_ITERATIONS; ++iter) {
        if (current_indices.size() / 3 >= size_t(safety_cap)) {
            result.safety_cap_hit = true;
            break;
        }

        PassResult pass = subdivide_pass(indexed.verts, current_indices, max_edge_length, safety_cap,
                                         current_excluded, current_parent, within);
        if (pass.changed)
            current_indices = std::move(pass.indices);
        if (!pass.face_excluded.empty())
            current_excluded = std::move(pass.face_excluded);
        if (!pass.face_parent_id.empty())
            current_parent = std::move(pass.face_parent_id);
        if (pass.capped || current_indices.size() / 3 >= size_t(safety_cap))
            result.safety_cap_hit = true;

        if (on_progress) {
            // Reported after the pass, so the value falls each iteration instead of lagging a step.
            // A max is order-independent, so the scan reduces in parallel to the same value.
            const double max_edge_sq = tbb::parallel_reduce(
                tbb::blocked_range<size_t>(0, current_indices.size() / 3), 0.0,
                [&](const tbb::blocked_range<size_t> &r, double acc) {
                    for (size_t f = r.begin(); f < r.end(); ++f) {
                        const int a = current_indices[f * 3], b = current_indices[f * 3 + 1],
                                  c = current_indices[f * 3 + 2];
                        acc = std::max({ acc, edge_len_sq(indexed.verts, a, b), edge_len_sq(indexed.verts, b, c),
                                         edge_len_sq(indexed.verts, c, a) });
                    }
                    return acc;
                },
                [](double x, double y) { return std::max(x, y); });
            if (!on_progress(std::min(0.95, double(iter + 1) / SUBDIVIDE_MAX_ITERATIONS),
                             current_indices.size() / 3, std::sqrt(max_edge_sq)))
                break; // whole passes only, so what we have is still crack-free
        }

        if (!pass.changed || result.safety_cap_hit)
            break;
    }

    result.geometry           = to_non_indexed(indexed.verts, current_indices, current_excluded);
    // With canonical ids, a corner's id is its vertex's: the first vertex in its cell of the geometry
    // grid, which is what a weld on that grid would group it by.
    if (!indexed.verts.canon.empty()) {
        const ScratchVector<int> &canon = indexed.verts.canon;
        tbb::parallel_for(tbb::blocked_range<size_t>(0, current_indices.size()), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t c = r.begin(); c < r.end(); ++c)
                current_indices[c] = canon[size_t(current_indices[c])];
        });
        result.geometry.vid_grid = WELD_GRID_GEOMETRY;
    }
    result.geometry.vid       = std::move(current_indices);
    result.geometry.vid_count = indexed.verts.count();
    result.face_parent_id.resize(current_parent.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, current_parent.size()), [&](const tbb::blocked_range<size_t> &r) {
        std::copy(current_parent.begin() + ptrdiff_t(r.begin()), current_parent.begin() + ptrdiff_t(r.end()),
                  result.face_parent_id.begin() + ptrdiff_t(r.begin()));
    });
    return result;
}

} // namespace TextureBake
} // namespace Slic3r
