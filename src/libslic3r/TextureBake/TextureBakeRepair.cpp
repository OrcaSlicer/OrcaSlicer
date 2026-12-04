#include "TextureBakeRepair.hpp"
#include "libslic3r/TextureBake/TextureBakeIndex.hpp"
#include "libslic3r/Point.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <unordered_map>
#include <vector>
#include <utility>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_sort.h>

namespace Slic3r {
namespace TextureBake {

namespace {

inline uint64_t edge_key(int a, int b)
{
    const uint32_t lo = uint32_t(std::min(a, b)), hi = uint32_t(std::max(a, b));
    return (uint64_t(lo) << 32) | uint64_t(hi);
}

// On the export grid a squared cross product is either 0 (collinear) or at least about 1e-16, the
// smallest real triangle being one grid unit per leg, so this separates the two cleanly.
constexpr double DEGENERATE_AREA_SQ = 1e-18;

} // namespace

EdgeDefects count_edge_defects(const TriSoup &geometry, double quant)
{
    EdgeDefects       out;
    const size_t      n = geometry.pos.size();
    out.triangles = n / 3;
    QuantizedPointMap vmap(quant, std::min(n, size_t(1) << 22));
    std::vector<int>  id(n);
    int               next = 0;
    for (size_t i = 0; i < n; ++i) {
        id[i] = vmap.get_or_set(geometry.pos[i], next);
        if (vmap.inserted())
            ++next;
    }
    std::unordered_map<uint64_t, int> counts;
    for (size_t t = 0; t + 2 < n; t += 3) {
        const int a = id[t], b = id[t + 1], c = id[t + 2];
        if (a == b || b == c || a == c)
            continue;
        const int tri[3] = { a, b, c };
        for (int e = 0; e < 3; ++e)
            ++counts[edge_key(tri[e], tri[(e + 1) % 3])];
    }
    for (const auto &[key, c] : counts) {
        (void) key;
        if (c == 1)      ++out.open;
        else if (c > 2)  ++out.non_manifold;
    }
    return out;
}

size_t count_area_slivers(const TriSoup &geometry)
{
    size_t n = 0;
    for (size_t t = 0; t + 2 < geometry.pos.size(); t += 3) {
        const Vec3d u = (geometry.pos[t + 1] - geometry.pos[t]).cast<double>();
        const Vec3d v = (geometry.pos[t + 2] - geometry.pos[t]).cast<double>();
        // The threshold a slicer applies: area below 1e-12 mm^2.
        if (u.cross(v).squaredNorm() < 1e-24)
            ++n;
    }
    return n;
}

TriSoup resolve_t_junctions(const TriSoup &geometry, const RepairOptions &opts,
                            std::vector<int> *face_color)
{
    const size_t n_tri  = geometry.triangle_count();
    const double on_tol2 = opts.on_seg_tol * opts.on_seg_tol;
    const double Q       = opts.weld_quant;

    // Snapped, not just welded: keeping unrounded coordinates lets a thin triangle pass the
    // degeneracy test here and then collapse to collinear once the file is written, punching the very
    // hole this pass prevents. Snapping makes the check see what will be written.
    const WeldResult          welded = weld_vertices(geometry.pos, Q);
    const ScratchVector<int> &vid    = welded.vertex_id;
    std::vector<Vec3d>        vert(size_t(welded.unique_count));
    tbb::parallel_for(tbb::blocked_range<size_t>(0, vert.size()), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v) {
            const Vec3f &p = geometry.pos[size_t(welded.first[v])];
            vert[v]        = Vec3d(double(grid_round(double(p.x()) * Q)) / Q, double(grid_round(double(p.y()) * Q)) / Q,
                                   double(grid_round(double(p.z()) * Q)) / Q);
        }
    });

    // Dropped: faces whose corners welded together, and needles - distinct but collinear on this
    // grid. A needle reads as watertight yet is deleted downstream, and dropping it leaves exactly
    // the on-edge-vertex topology the pass below closes.
    std::vector<std::array<int, 3>> faces;
    // Parallel to `faces` throughout, so a split or a dropped degenerate keeps the two in step.
    const bool       track_color = face_color != nullptr && !face_color->empty();
    std::vector<int> colors;
    faces.reserve(n_tri);
    if (track_color)
        colors.reserve(n_tri);
    {
        ScratchVector<uint8_t> keep(n_tri);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, n_tri), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t t = r.begin(); t < r.end(); ++t) {
                const int a = vid[t * 3], b = vid[t * 3 + 1], c = vid[t * 3 + 2];
                keep[t]     = a != b && b != c && a != c &&
                          (vert[size_t(b)] - vert[size_t(a)]).cross(vert[size_t(c)] - vert[size_t(a)]).squaredNorm() >=
                              DEGENERATE_AREA_SQ;
            }
        });
        for (size_t t = 0; t < n_tri; ++t) {
            if (!keep[t])
                continue;
            faces.push_back({ vid[t * 3], vid[t * 3 + 1], vid[t * 3 + 2] });
            if (track_color)
                colors.push_back(t < face_color->size() ? (*face_color)[t] : -1);
        }
    }

    for (int iter = 0; iter < opts.max_iters; ++iter) {
        // How many faces share each face's edges, by sorting the edges rather than hashing them.
        struct Slot
        {
            uint64_t key;
            uint32_t slot;
            bool     operator<(const Slot &o) const { return key != o.key ? key < o.key : slot < o.slot; }
        };
        const size_t        slots = faces.size() * 3;
        ScratchVector<Slot> sorted(slots);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, faces.size()), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t fi = r.begin(); fi < r.end(); ++fi)
                for (int e = 0; e < 3; ++e)
                    sorted[fi * 3 + size_t(e)] = { edge_key(faces[fi][size_t(e)], faces[fi][size_t((e + 1) % 3)]),
                                                   uint32_t(fi * 3 + size_t(e)) };
        });
        tbb::parallel_sort(sorted.begin(), sorted.end());

        // The boundary edges, an edge only one face has: their faces' slots, and their ends low to high.
        ScratchVector<uint8_t> boundary_slot = scratch_filled<uint8_t>(slots, 0);
        std::vector<int>       bv;
        std::vector<uint32_t>  boundary_faces;
        for (size_t i = 0; i < slots;) {
            size_t j = i + 1;
            while (j < slots && sorted[j].key == sorted[i].key)
                ++j;
            if (j - i == 1) {
                boundary_slot[sorted[i].slot] = 1;
                boundary_faces.push_back(sorted[i].slot / 3);
                bv.push_back(int(uint32_t(sorted[i].key >> 32)));
                bv.push_back(int(uint32_t(sorted[i].key & 0xFFFFFFFFu)));
            }
            i = j;
        }
        if (bv.empty())
            break;
        std::sort(bv.begin(), bv.end());
        bv.erase(std::unique(bv.begin(), bv.end()), bv.end());
        std::sort(boundary_faces.begin(), boundary_faces.end());
        boundary_faces.erase(std::unique(boundary_faces.begin(), boundary_faces.end()), boundary_faces.end());

        // Only a face with a boundary edge can carry an unresolved T-junction; each is looked at on
        // its own, in parallel.
        struct Split { int a = -1, b = -1; std::vector<int> mids; };
        std::vector<Split> found_split(boundary_faces.size());
        tbb::parallel_for(tbb::blocked_range<size_t>(0, boundary_faces.size()), [&](const tbb::blocked_range<size_t> &r) {
          for (size_t k = r.begin(); k < r.end(); ++k) {
            const size_t fi = boundary_faces[k];
            const auto  &f  = faces[fi];
            for (int e = 0; e < 3; ++e) {
                const int a = f[size_t(e)], b = f[size_t((e + 1) % 3)];
                if (!boundary_slot[fi * 3 + size_t(e)])
                    continue; // only a boundary edge carries an unresolved T-junction
                const Vec3d  A     = vert[size_t(a)];
                const Vec3d  ev    = vert[size_t(b)] - A;
                const double elen2 = ev.squaredNorm();
                if (elen2 < 1e-20)
                    continue;
                std::vector<std::pair<double, int>> found;
                for (const int c : bv) {
                    if (c == a || c == b)
                        continue;
                    const Vec3d  cv = vert[size_t(c)] - A;
                    const double tp = cv.dot(ev) / elen2;
                    if (tp <= 1e-4 || tp >= 1.0 - 1e-4)
                        continue; // strictly between the ends
                    if ((cv - ev * tp).squaredNorm() < on_tol2)
                        found.emplace_back(tp, c);
                }
                if (!found.empty()) {
                    std::sort(found.begin(), found.end());
                    Split &sp = found_split[k];
                    sp.a      = a;
                    sp.b      = b;
                    for (const auto &m : found)
                        sp.mids.push_back(m.second);
                    break; // one site per face per pass; iteration handles cascades
                }
            }
          }
        });
        std::unordered_map<size_t, const Split *> splits;
        for (size_t k = 0; k < boundary_faces.size(); ++k)
            if (found_split[k].a >= 0)
                splits.emplace(boundary_faces[k], &found_split[k]);
        if (splits.empty())
            break;

        std::vector<std::array<int, 3>> next;
        std::vector<int>                next_colors;
        next.reserve(faces.size() + splits.size() * 2);
        if (track_color)
            next_colors.reserve(next.capacity());
        for (size_t fi = 0; fi < faces.size(); ++fi) {
            const auto it = splits.find(fi);
            if (it == splits.end()) {
                next.push_back(faces[fi]);
                if (track_color)
                    next_colors.push_back(colors[fi]);
                continue;
            }
            const auto &f  = faces[fi];
            const auto &sp = *it->second;
            const int   apex = (f[0] != sp.a && f[0] != sp.b) ? f[0]
                               : (f[1] != sp.a && f[1] != sp.b) ? f[1]
                                                                : f[2];
            // Walk the base the way the face already traverses it, so the winding survives.
            bool dir_ab = false;
            for (int e = 0; e < 3; ++e)
                if (f[size_t(e)] == sp.a && f[size_t((e + 1) % 3)] == sp.b) {
                    dir_ab = true;
                    break;
                }
            std::vector<int> seq;
            if (dir_ab) {
                seq.push_back(sp.a);
                seq.insert(seq.end(), sp.mids.begin(), sp.mids.end());
                seq.push_back(sp.b);
            } else {
                seq.push_back(sp.b);
                seq.insert(seq.end(), sp.mids.rbegin(), sp.mids.rend());
                seq.push_back(sp.a);
            }
            for (size_t s = 0; s + 1 < seq.size(); ++s) {
                next.push_back({ seq[s], seq[s + 1], apex });
                if (track_color)
                    next_colors.push_back(colors[fi]); // every piece of a split face keeps its colour
            }
        }
        faces.swap(next);
        if (track_color)
            colors.swap(next_colors);
    }
    if (track_color)
        *face_color = std::move(colors);

    TriSoup out;
    out.pos.resize(faces.size() * 3);
    out.nrm.resize(faces.size() * 3);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, faces.size()), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t fi = r.begin(); fi < r.end(); ++fi) {
            const auto &f   = faces[fi];
            const Vec3f a   = vert[size_t(f[0])].cast<float>();
            const Vec3f b   = vert[size_t(f[1])].cast<float>();
            const Vec3f c   = vert[size_t(f[2])].cast<float>();
            Vec3f       nrm = (b - a).cross(c - a);
            const float len = nrm.norm();
            nrm             = (len > 0.f) ? Vec3f(nrm / len) : Vec3f(0.f, 0.f, 1.f);
            out.pos[fi * 3] = a; out.pos[fi * 3 + 1] = b; out.pos[fi * 3 + 2] = c;
            out.nrm[fi * 3] = out.nrm[fi * 3 + 1] = out.nrm[fi * 3 + 2] = nrm;
        }
    });
    return out;
}

} // namespace TextureBake
} // namespace Slic3r
