#include "TextureBakeFlip.hpp"
#include "libslic3r/TextureBake/TextureBakeIndex.hpp"
#include "libslic3r/TextureBake/TextureBakeDisplace.hpp"
#include "libslic3r/Point.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <limits>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_sort.h>
#include <vector>
#include <utility>

namespace Slic3r {
namespace TextureBake {

FlipResult flip_edges_to_height(TriSoup soup, std::vector<int> face_parent_id_in,
                                const HeightSampleFn &sample, const FlipSettings &settings,
                                const std::vector<uint8_t> &locked)
{
    FlipResult result;
    result.geometry       = std::move(soup);
    result.face_parent_id = std::move(face_parent_id_in);
    // Read throughout; written only at the end, once everything it is read for is done.
    const TriSoup          &geometry       = result.geometry;
    const std::vector<int> &face_parent_id = result.face_parent_id;
    const size_t count    = geometry.pos.size();
    const size_t tri_ct   = count / 3;
    if (count == 0 || !sample || settings.passes <= 0)
        return result;

    // Weld, so a flip rewrites triangles in terms of shared vertices rather than positions.
    WeldResult              welded = weld_vertices(geometry, WELD_GRID_GEOMETRY);
    const ScratchVector<int> &vid  = welded.vertex_id;
    const size_t            nv     = size_t(welded.unique_count);
    ScratchVector<Vec3f>    pos(nv);
    ScratchVector<float>    weight; // exclude weight per unique vertex, the max over its copies
    const bool              has_weight = !geometry.exclude_weight.empty();
    tbb::parallel_for(tbb::blocked_range<size_t>(0, nv), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v)
            pos[v] = geometry.pos[size_t(welded.first[v])];
    });

    // Triangles as vertex ids; a locked or excluded triangle never takes part.
    ScratchVector<std::array<int, 3>> tri(tri_ct);
    ScratchVector<uint8_t>            fixed = scratch_filled<uint8_t>(tri_ct, 0);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, tri_ct), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t t = r.begin(); t < r.end(); ++t) {
            tri[t] = { vid[t * 3], vid[t * 3 + 1], vid[t * 3 + 2] };
            if (!locked.empty() && t < locked.size() && locked[t])
                fixed[t] = 1;
            if (has_weight && geometry.exclude_weight[t * 3] > 0.99f)
                fixed[t] = 1;
        }
    });

    // Height per unique vertex along its area-weighted normal, the direction displacement will use.
    // Each vertex sums its faces' normals in the order of the faces, as one walk over the faces adding
    // to every corner would, so the sum is the same to the bit while the vertices go in parallel.
    ScratchVector<Vec3f>  nrm(nv);
    ScratchVector<Vec3f>  face_n(tri_ct);
    const auto face_normal = [&](size_t t) {
        return Vec3f((pos[size_t(tri[t][1])] - pos[size_t(tri[t][0])]).cross(pos[size_t(tri[t][2])] - pos[size_t(tri[t][0])]));
    };
    tbb::parallel_for(tbb::blocked_range<size_t>(0, tri_ct), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t t = r.begin(); t < r.end(); ++t)
            face_n[t] = face_normal(t);
    });
    // Every vertex's corners as the triangles came in. A pass flips few triangles, so rather than build
    // this again after each one, a vertex's corners now are those it had in a triangle never flipped
    // plus those it has in the flipped ones, merged back into corner order.
    static_assert(sizeof(std::array<int, 3>) == 3 * sizeof(int));
    const CornerFans fans = corner_fans(tri.empty() ? nullptr : tri.front().data(), tri_ct * 3, nv);
    ScratchVector<uint8_t>                     ever_flipped = scratch_filled<uint8_t>(tri_ct, 0);
    std::vector<uint32_t>                      flipped_tris;
    std::vector<std::pair<uint32_t, uint32_t>> moved; // (vertex, corner) over the flipped triangles, sorted
    const auto for_each_corner = [&](size_t v, auto &&fn) {
        auto           it  = std::lower_bound(moved.begin(), moved.end(), std::make_pair(uint32_t(v), uint32_t(0)));
        const auto     end = std::upper_bound(it, moved.end(), std::make_pair(uint32_t(v), std::numeric_limits<uint32_t>::max()));
        for (uint32_t i = fans.start[v]; i < fans.start[v + 1]; ++i) {
            const uint32_t c = fans.list[i];
            if (ever_flipped[c / 3])
                continue;
            for (; it != end && it->second < c; ++it)
                fn(it->second);
            fn(c);
        }
        for (; it != end; ++it)
            fn(it->second);
    };
    // Each vertex sums its faces' normals in the order of the corners, as one walk over the faces adding
    // to every corner would, so the sum is the same to the bit while the vertices go in parallel.
    const auto vertex_normal = [&](size_t v) {
        Vec3f n = Vec3f::Zero();
        for_each_corner(v, [&](uint32_t c) { n += face_n[c / 3]; });
        const float l = n.norm();
        return (l > 0.f) ? Vec3f(n / l) : Vec3f(0.f, 0.f, 1.f);
    };
    tbb::parallel_for(tbb::blocked_range<size_t>(0, nv), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v)
            nrm[v] = vertex_normal(v);
    });
    // After a pass: what its flips changed, and nothing else, which is the same as starting over.
    const auto update_after_flips = [&](const std::vector<uint32_t> &pass_tris) {
        for (const uint32_t t : pass_tris) {
            face_n[t] = face_normal(t);
            if (!ever_flipped[t]) {
                ever_flipped[t] = 1;
                flipped_tris.push_back(t);
            }
        }
        moved.clear();
        for (const uint32_t t : flipped_tris)
            for (int k = 0; k < 3; ++k)
                moved.emplace_back(uint32_t(tri[t][size_t(k)]), t * 3 + uint32_t(k));
        std::sort(moved.begin(), moved.end());
        std::vector<int> touched_verts;
        touched_verts.reserve(pass_tris.size() * 3);
        for (const uint32_t t : pass_tris)
            for (int k = 0; k < 3; ++k)
                touched_verts.push_back(tri[t][size_t(k)]);
        std::sort(touched_verts.begin(), touched_verts.end());
        touched_verts.erase(std::unique(touched_verts.begin(), touched_verts.end()), touched_verts.end());
        tbb::parallel_for(tbb::blocked_range<size_t>(0, touched_verts.size()), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t i = r.begin(); i < r.end(); ++i)
                nrm[size_t(touched_verts[i])] = vertex_normal(size_t(touched_verts[i]));
        });
    };
    if (has_weight) {
        weight.resize(nv);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, nv), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t v = r.begin(); v < r.end(); ++v) {
                float w = 0.f;
                for (uint32_t i = fans.start[v]; i < fans.start[v + 1]; ++i)
                    w = std::max(w, geometry.exclude_weight[fans.list[i]]);
                weight[v] = w;
            }
        });
    }
    ScratchVector<float> h(nv);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, nv), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v)
            h[v] = sample(pos[v], nrm[v], nrm[v]);
    });
    float h_lo = std::numeric_limits<float>::max(), h_hi = -h_lo;
    for (const float x : h) { h_lo = std::min(h_lo, x); h_hi = std::max(h_hi, x); }
    const float range = h_hi - h_lo;
    if (!(range > 0.f))
        return result; // flat: every diagonal is as good as the other
    const float min_gain = float(settings.min_gain_fraction) * range;
    const float planar   = float(settings.min_planar_cos);

    struct Candidate
    {
        uint32_t t1, t2;   // the two triangles
        uint8_t  k1, k2;   // corner index in each where the shared edge starts (t1: a->c, t2: c->a)
        float    gain;
    };

    // Each corner's twin: the corner of the other triangle on the same edge, running the other way, or -1
    // where the edge is not a manifold interior one. Built once by sorting and then kept up to date
    // flip by flip, since a pass flips few triangles and re-sorting every half-edge each pass was most
    // of this stage's time.
    constexpr int     NO_TWIN = -1;
    ScratchVector<int> twin(count);
    const auto build_twins = [&]() {
        // From the fans: the half-edges of edge u-w all have a corner at u, the u->w ones as where they
        // start and the w->u ones as where they end, so u's fan sees every one of them. A manifold
        // interior edge is exactly two, one each way; its twin is where the other one starts.
        tbb::parallel_for(tbb::blocked_range<size_t>(0, count), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t c = r.begin(); c < r.end(); ++c) {
                twin[c]     = NO_TWIN;
                const int u = tri[c / 3][c % 3], w = tri[c / 3][(c % 3 + 1) % 3];
                if (u == w)
                    continue;
                int halves = 0, other = NO_TWIN;
                for_each_corner(size_t(u), [&](uint32_t c2) {
                    const uint32_t t2 = c2 / 3, k2 = c2 % 3;
                    if (tri[t2][(k2 + 1) % 3] == w)
                        ++halves;
                    if (tri[t2][(k2 + 2) % 3] == w) {
                        ++halves;
                        other = int(t2 * 3 + (k2 + 2) % 3);
                    }
                });
                if (halves == 2 && other != NO_TWIN)
                    twin[c] = other;
            }
        });
    };
    build_twins();
    bool twins_stale = false;

    for (int pass = 0; pass < settings.passes; ++pass) {
        if (twins_stale) {
            build_twins();
            twins_stale = false;
        }
        // The manifold interior edges, each once from its lower corner, and those worth flipping; in
        // the corners' order, which is what the sort below starts from.
        const auto consider = [&](uint32_t c1, uint32_t c2, Candidate &out) {
            const uint32_t t1 = c1 / 3, t2 = c2 / 3;
            const int      k1 = int(c1 % 3), k2 = int(c2 % 3);
            if (fixed[t1] || fixed[t2]) return false;
            if (!face_parent_id.empty() && face_parent_id[t1] != face_parent_id[t2]) return false;
            // a->c is the shared edge in t1, with b opposite; t2 runs c->a with d opposite.
            const int a = tri[t1][size_t(k1)], c = tri[t1][size_t((k1 + 1) % 3)], b = tri[t1][size_t((k1 + 2) % 3)];
            const int d = tri[t2][size_t((k2 + 2) % 3)];
            if (b == d) return false;
            // Level quads have nothing to gain; the test is on the corners, before any sampling.
            const float hmin = std::min({ h[size_t(a)], h[size_t(b)], h[size_t(c)], h[size_t(d)] });
            const float hmax = std::max({ h[size_t(a)], h[size_t(b)], h[size_t(c)], h[size_t(d)] });
            if (hmax - hmin < min_gain) return false;
            // Coplanar enough to have a real alternative, and convex so the alternative is valid:
            // the new triangles (a, d, b) and (d, c, b) must both face the way the quad does, with
            // a decent share of its area.
            const Vec3f n1 = face_n[t1], n2 = face_n[t2];
            const float l1 = n1.norm(), l2 = n2.norm();
            if (l1 <= 0.f || l2 <= 0.f || n1.dot(n2) < planar * l1 * l2) return false;
            const Vec3f quad_n = (n1 + n2).normalized();
            const Vec3f &pa = pos[size_t(a)], &pb = pos[size_t(b)], &pc = pos[size_t(c)], &pd = pos[size_t(d)];
            const Vec3f m1 = (pd - pa).cross(pb - pa), m2 = (pc - pd).cross(pb - pd);
            const float area_old = l1 + l2, area_new = m1.dot(quad_n) + m2.dot(quad_n);
            const float min_part = 0.05f * area_old;
            if (m1.dot(quad_n) < min_part || m2.dot(quad_n) < min_part) return false;
            if (std::abs(area_new - area_old) > 0.02f * area_old) return false; // not the same quad: folded
            // The diagonals' midpoint errors.
            const auto mid_err = [&](int u, int w) {
                const Vec3f p = 0.5f * (pos[size_t(u)] + pos[size_t(w)]);
                Vec3f       n = nrm[size_t(u)] + nrm[size_t(w)];
                const float l = n.norm();
                n = (l > 0.f) ? Vec3f(n / l) : quad_n;
                return std::abs(sample(p, n, n) - 0.5f * (h[size_t(u)] + h[size_t(w)]));
            };
            const float gain = mid_err(a, c) - mid_err(b, d);
            if (gain < min_gain) return false;
            out = { t1, t2, uint8_t(k1), uint8_t(k2), gain };
            return true;
        };
        std::vector<Candidate> chosen;
        {
            constexpr size_t                    chunk  = size_t(1) << 16;
            const size_t                        chunks = (count + chunk - 1) / chunk;
            std::vector<std::vector<Candidate>> found(chunks);
            tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
                for (size_t ch = r.begin(); ch < r.end(); ++ch)
                    for (size_t c = ch * chunk, e = std::min(count, c + chunk); c < e; ++c) {
                        Candidate cd;
                        if (twin[c] > int(c) && consider(uint32_t(c), uint32_t(twin[c]), cd))
                            found[ch].push_back(cd);
                    }
            });
            for (const std::vector<Candidate> &f : found)
                chosen.insert(chosen.end(), f.begin(), f.end());
        }
        tbb::parallel_sort(chosen.begin(), chosen.end(), [](const Candidate &x, const Candidate &y) {
            return x.gain != y.gain ? x.gain > y.gain : (x.t1 != y.t1 ? x.t1 < y.t1 : x.t2 < y.t2);
        });
        // Best first, and a triangle changes at most once per pass.
        ScratchVector<uint8_t> touched = scratch_filled<uint8_t>(tri_ct, 0);
        size_t               applied = 0;
        std::vector<uint32_t> pass_tris;
        for (const Candidate &cd : chosen) {
            if (touched[cd.t1] || touched[cd.t2]) continue;
            const int a = tri[cd.t1][cd.k1], c = tri[cd.t1][size_t((cd.k1 + 1) % 3)], b = tri[cd.t1][size_t((cd.k1 + 2) % 3)];
            const int d = tri[cd.t2][size_t((cd.k2 + 2) % 3)];
            // The four outer edges keep their neighbours: c->b, b->a from t1, a->d, d->c from t2.
            const size_t s1 = size_t(cd.t1) * 3, s2 = size_t(cd.t2) * 3;
            const int    x_cb = twin[s1 + size_t((cd.k1 + 1) % 3)], x_ba = twin[s1 + size_t((cd.k1 + 2) % 3)];
            const int    x_ad = twin[s2 + size_t((cd.k2 + 1) % 3)], x_dc = twin[s2 + size_t((cd.k2 + 2) % 3)];
            tri[cd.t1] = { a, d, b };
            tri[cd.t2] = { d, c, b };
            // t1 now runs a->d, d->b, b->a and t2 d->c, c->b, b->d. A neighbour that is one of the two
            // triangles, or a quad with a repeated corner, is left to a full rebuild.
            const auto inside = [&](int x) { return x >= 0 && (size_t(x) / 3 == cd.t1 || size_t(x) / 3 == cd.t2); };
            if (inside(x_cb) || inside(x_ba) || inside(x_ad) || inside(x_dc) || a == d || c == b || a == b || c == d)
                twins_stale = true;
            const auto link = [&](size_t slot, int other) {
                twin[slot] = other;
                if (other >= 0)
                    twin[size_t(other)] = int(slot);
            };
            link(s1 + 0, x_ad);
            link(s1 + 2, x_ba);
            link(s2 + 0, x_dc);
            link(s2 + 1, x_cb);
            twin[s1 + 1] = int(s2 + 2);
            twin[s2 + 2] = int(s1 + 1);
            touched[cd.t1] = touched[cd.t2] = 1;
            pass_tris.push_back(cd.t1);
            pass_tris.push_back(cd.t2);
            ++applied;
        }
        result.flipped += applied;
        if (applied == 0)
            break;
        update_after_flips(pass_tris); // face normals feed the planarity test of the next pass
    }

    if (result.flipped == 0)
        return result;
    result.geometry.vid.resize(count);
    result.geometry.vid_count = nv;
    result.geometry.vid_grid  = WELD_GRID_GEOMETRY; // the weld's own groups, and nothing moved

    // Back to the soup: positions, weights and per-face normals from the (possibly rewritten) triangles.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, tri_ct), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t t = r.begin(); t < r.end(); ++t) {
            for (int k = 0; k < 3; ++k) {
                const size_t i = t * 3 + size_t(k);
                const int    v = tri[t][size_t(k)];
                result.geometry.pos[i] = pos[size_t(v)];
                if (has_weight)
                    result.geometry.exclude_weight[i] = weight[size_t(v)];
            }
            Vec3f       n   = (result.geometry.pos[t * 3 + 1] - result.geometry.pos[t * 3]).cross(result.geometry.pos[t * 3 + 2] - result.geometry.pos[t * 3]);
            const float len = n.norm();
            n = (len > 0.f) ? Vec3f(n / len) : Vec3f(0.f, 0.f, 1.f);
            result.geometry.nrm[t * 3] = result.geometry.nrm[t * 3 + 1] = result.geometry.nrm[t * 3 + 2] = n;
            for (int k = 0; k < 3; ++k)
                result.geometry.vid[t * 3 + size_t(k)] = tri[t][size_t(k)];
        }
    });
    return result;
}

} // namespace TextureBake
} // namespace Slic3r
