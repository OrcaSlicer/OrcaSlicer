#include "TextureBakeDisplace.hpp"
#include "libslic3r/TextureBake/TextureBakeIndex.hpp"
#include "libslic3r/Point.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <math.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <vector>
#include <utility>

namespace Slic3r {
namespace TextureBake {

TriSoup apply_displacement(TriSoup geometry, const HeightSampleFn &sample,
                           const DisplaceSettings &settings, const DisplaceBounds &bounds,
                           const DisplaceProgressFn &on_progress)
{
    const size_t count = geometry.pos.size();
    if (count == 0 || !sample)
        return geometry;

    // Everything below is keyed by this id, which is what makes one vector per position expressible.
    const bool need_id_positions = settings.boundary_falloff > 0.f;
    WeldResult              welded       = weld_vertices(geometry, WELD_GRID_GEOMETRY);
    const ScratchVector<int> &vertex_id  = welded.vertex_id;
    const size_t            unique_count = size_t(welded.unique_count);
    ScratchVector<Vec3f>    id_pos;
    if (need_id_positions) {
        id_pos.resize(unique_count);
        for (size_t id = 0; id < unique_count; ++id)
            id_pos[id] = geometry.pos[size_t(welded.first[id])];
    }

    // Pass 1: area-weighted smooth normals per position, plus what masking and falloff need.
    ScratchVector<Vec3d>   smooth_nrm = scratch_filled<Vec3d>(unique_count, Vec3d::Zero());
    ScratchVector<double>  masked_area = scratch_filled(unique_count, 0.0), total_area = scratch_filled(unique_count, 0.0);
    const bool           have_weights = !geometry.exclude_weight.empty();
    ScratchVector<uint8_t> user_excluded_face = scratch_filled<uint8_t>(have_weights ? count / 3 : 0, 0);
    ScratchVector<uint8_t> excluded_pos = scratch_filled<uint8_t>(have_weights ? unique_count : 0, 0);

    const size_t         face_count = count / 3;
    ScratchVector<double>  face_area(face_count);
    ScratchVector<uint8_t> angle_masked(face_count);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, face_count), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t f = r.begin(); f < r.end(); ++f) {
            const size_t t = f * 3;
            const Vec3d a = geometry.pos[t].cast<double>();
            const Vec3d face_n = (geometry.pos[t + 1].cast<double>() - a).cross(geometry.pos[t + 2].cast<double>() - a);
            face_area[f]   = face_n.norm(); // twice the triangle area, so weighting is natural
            const double nz = face_area[f] > 1e-12 ? face_n.z() / face_area[f] : 0.0;
            const double face_angle = std::acos(std::min(1.0, std::abs(nz))) * (180.0 / M_PI);
            angle_masked[f] =
                nz < 0.0 ? (settings.bottom_angle_limit > 0.f && face_angle <= settings.bottom_angle_limit)
                         : (settings.top_angle_limit > 0.f && face_angle <= settings.top_angle_limit);

            // Thresholded high, not at a half: merging by maximum leaves a face bordering an excluded one
            // with two corners at 1.0, averaging about 0.67, which a half threshold would misread.
            if (have_weights) {
                const float avg = (geometry.exclude_weight[t] + geometry.exclude_weight[t + 1] +
                                   geometry.exclude_weight[t + 2]) / 3.f;
                user_excluded_face[f] = avg > 0.99f;
            }
        }
    });

    // Per position, over its corners in order, which keeps the sums the same to the bit.
    const CornerFans fans = corner_fans(vertex_id.data(), count, unique_count);
    // The pre-normalisation magnitude over the total area says how much the neighbouring faces agree:
    // near 1 they do, near 0 they cancelled, meaning a knife edge with no usable surface direction.
    ScratchVector<double> reliability(unique_count);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, unique_count), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t vid = r.begin(); vid < r.end(); ++vid) {
            for (uint32_t i = fans.start[vid]; i < fans.start[vid + 1]; ++i) {
                const size_t c = fans.list[i], f = c / 3;
                if (have_weights && user_excluded_face[f])
                    excluded_pos[vid] = 1;
                // Subdivision split vertices at sharp edges, so these are smooth across soft edges and
                // sharp across hard ones - no faceting on round surfaces, no rounding of corners.
                smooth_nrm[vid] += geometry.nrm[c].cast<double>() * face_area[f];
                if (angle_masked[f])
                    masked_area[vid] += face_area[f];
                total_area[vid] += face_area[f];
            }
            const double len = smooth_nrm[vid].norm();
            reliability[vid] = (len > 0.0 && total_area[vid] > 0.0) ? len / total_area[vid] : 0.0;
            smooth_nrm[vid]  = (len > 0.0) ? Vec3d(smooth_nrm[vid] / len) : Vec3d(0.0, 0.0, 1.0);
        }
    });

    // Pass 1.5: the smoothed blend normal - see the header for why it is separate.
    // The smooth normals themselves unless smoothing makes its own: copying them was a serial pass over
    // the whole vertex set for nothing.
    ScratchVector<Vec3d>        smoothed_blend;
    const ScratchVector<Vec3d> *blend = &smooth_nrm;
    if (settings.blend_normal_smoothing > 0 && unique_count > 0) {
        // CSR adjacency over the welded graph, deliberately a multigraph: duplicates weight a pair by
        // how often it shares an edge, so a well-connected surface couples more strongly.
        //
        // Each position lists its neighbours as a walk over the triangles adding edges ab, bc, ca would,
        // triangle by triangle from its fan, so the rows come out in that order while built in parallel.
        const auto row = [&](size_t id, const auto &emit) {
            size_t last = size_t(-1);
            for (uint32_t i = fans.start[id]; i < fans.start[id + 1]; ++i) {
                const size_t t = size_t(fans.list[i]) / 3 * 3;
                if (t == last)
                    continue; // the triangle was taken whole at its first corner
                last = t;
                const int v = int(id), a = vertex_id[t], b = vertex_id[t + 1], c = vertex_id[t + 2];
                for (const auto &[x, y] : { std::pair<int, int>{ a, b }, { b, c }, { c, a } }) {
                    if (x == y)
                        continue;
                    if (x == v)
                        emit(uint32_t(y));
                    else if (y == v)
                        emit(uint32_t(x));
                }
            }
        };
        ScratchVector<uint32_t> csr_start = scratch_filled<uint32_t>(unique_count + 1, 0);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, unique_count), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t id = r.begin(); id < r.end(); ++id) {
                uint32_t degree = 0;
                row(id, [&degree](uint32_t) { ++degree; });
                csr_start[id + 1] = degree;
            }
        });
        for (size_t id = 0; id < unique_count; ++id)
            csr_start[id + 1] += csr_start[id];
        ScratchVector<uint32_t> neighbors(csr_start[unique_count]);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, unique_count), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t id = r.begin(); id < r.end(); ++id) {
                uint32_t at = csr_start[id];
                row(id, [&](uint32_t n) { neighbors[at++] = n; });
            }
        });

        ScratchVector<Vec3d> cur = smooth_nrm, nxt(unique_count);
        for (int iter = 0; iter < settings.blend_normal_smoothing; ++iter) {
            // Jacobi, so every vertex reads the previous iteration and the rows are independent.
            tbb::parallel_for(tbb::blocked_range<size_t>(0, unique_count, 4096), [&](const tbb::blocked_range<size_t> &r) {
                for (size_t id = r.begin(); id < r.end(); ++id) {
                    const uint32_t s = csr_start[id], e = csr_start[id + 1];
                    if (e == s) {
                        nxt[id] = cur[id];
                        continue;
                    }
                    Vec3d sum = Vec3d::Zero();
                    for (uint32_t k = s; k < e; ++k)
                        sum += cur[neighbors[k]];
                    sum /= double(e - s);
                    const double len = sum.norm();
                    // Cancelling neighbours mean a knife edge; keep what we had.
                    nxt[id] = (len > 1e-12) ? Vec3d(sum / len) : cur[id];
                }
            });
            cur.swap(nxt);
        }
        smoothed_blend = std::move(cur);
        blend          = &smoothed_blend;
    }

    // A boundary position borders both masked and unmasked faces, or sits on the exclusion seam.
    // Every other position gets its distance to the nearest one, ramped to 1 at the falloff distance.
    std::vector<double> falloff;
    if (settings.boundary_falloff > 0.f && unique_count > 0) {
        std::vector<Vec3f> boundary;
        for (size_t id = 0; id < unique_count; ++id) {
            const double frac = total_area[id] > 0.0 ? masked_area[id] / total_area[id] : 0.0;
            const bool   on_excl = !excluded_pos.empty() && excluded_pos[id] != 0;
            if (on_excl || (frac > 0.0 && frac < 1.0))
                boundary.push_back(id_pos[id]);
        }
        falloff.assign(unique_count, 1.0);
        if (!boundary.empty()) {
            // A uniform grid: the query is nearest-point only, so a tree costs more than it saves.
            Vec3f lo = boundary.front(), hi = boundary.front();
            for (const Vec3f &p : boundary) {
                lo = lo.cwiseMin(p);
                hi = hi.cwiseMax(p);
            }
            const Vec3f  span = (hi - lo).cwiseMax(Vec3f(1e-6f, 1e-6f, 1e-6f));
            const int    res  = std::clamp(int(std::ceil(std::cbrt(double(boundary.size())) * 2.0)), 4, 128);
            const Vec3f  cell = span / float(res);
            const float  cell_min = cell.minCoeff();
            const auto cell_of = [&](const Vec3f &p) {
                Vec3i32 c;
                for (int k = 0; k < 3; ++k)
                    c[k] = std::clamp(int((p[k] - lo[k]) / span[k] * float(res)), 0, res - 1);
                return c;
            };
            const auto cell_index = [&](int x, int y, int z) {
                return size_t(z) * size_t(res) * size_t(res) + size_t(y) * size_t(res) + size_t(x);
            };
            std::vector<std::vector<int>> grid(size_t(res) * size_t(res) * size_t(res));
            for (size_t i = 0; i < boundary.size(); ++i) {
                const Vec3i32 c = cell_of(boundary[i]);
                grid[cell_index(c.x(), c.y(), c.z())].push_back(int(i));
            }

            const double radius = double(settings.boundary_falloff);
            for (size_t id = 0; id < unique_count; ++id) {
                const Vec3f &p = id_pos[id];
                const Vec3i32 c = cell_of(p);
                double       best = std::numeric_limits<double>::max();
                // Anything in shell r is at least (r - 1) cells away, so once the best found is within
                // that bound nothing closer can be hiding further out.
                for (int r = 0; r < res; ++r) {
                    for (int dz = -r; dz <= r; ++dz)
                        for (int dy = -r; dy <= r; ++dy)
                            for (int dx = -r; dx <= r; ++dx) {
                                // The shell only; its interior was covered by a smaller r.
                                if (r > 0 && std::abs(dx) != r && std::abs(dy) != r && std::abs(dz) != r)
                                    continue;
                                const int qx = c.x() + dx, qy = c.y() + dy, qz = c.z() + dz;
                                if (qx < 0 || qy < 0 || qz < 0 || qx >= res || qy >= res || qz >= res)
                                    continue;
                                for (const int bi : grid[cell_index(qx, qy, qz)])
                                    best = std::min(best, double((boundary[size_t(bi)] - p).norm()));
                            }
                    if (best <= double(r) * double(cell_min))
                        break;
                }
                falloff[id] = (best == std::numeric_limits<double>::max() || radius <= 0.0)
                                  ? 1.0
                                  : std::clamp(best / radius, 0.0, 1.0);
            }
        }
    }

    // Pass 2: one sample per unique position. A representative corner is picked first so the sampling
    // itself is a flat parallel loop - it is a texture fetch plus projection maths per layer, and by
    // far the most expensive thing in this stage.
    ScratchVector<double> grey = scratch_filled(unique_count, 0.0);
    const ScratchVector<int> &representative = welded.first;
    tbb::parallel_for(tbb::blocked_range<size_t>(0, unique_count),
                      [&](const tbb::blocked_range<size_t> &range) {
                          for (size_t vid = range.begin(); vid < range.end(); ++vid) {
                              const int rep = representative[vid];
                              if (rep < 0)
                                  continue;
                              grey[vid] = double(sample(geometry.pos[size_t(rep)],
                                                        smooth_nrm[vid].cast<float>(),
                                                        (*blend)[vid].cast<float>()));
                          }
                      });

    // Pass 3: move every copy of a position by the identical vector. Each iteration writes only its
    // own output slot, so the loop is independent per corner.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, count), [&](const tbb::blocked_range<size_t> &range) {
    for (size_t i = range.begin(); i < range.end(); ++i) {
        const Vec3f &p   = geometry.pos[i];
        const size_t vid = size_t(vertex_id[i]);

        // Only angle masking uses the per-position blend, so an excluded face never dims its
        // neighbours through a shared vertex.
        const bool face_excluded = !user_excluded_face.empty() && user_excluded_face[i / 3] != 0;
        // Pinned where an included face shares a position with an excluded one, sealing the boundary.
        const bool sealed_boundary =
            !face_excluded && !excluded_pos.empty() && excluded_pos[vid] != 0;
        const double masked_frac = total_area[vid] > 0.0 ? masked_area[vid] / total_area[vid] : 0.0;
        const double centered    = settings.symmetric ? (grey[vid] - 0.5) : grey[vid];
        const double ramp        = falloff.empty() ? 1.0 : falloff[vid];
        const double disp = (face_excluded || sealed_boundary)
                                ? 0.0
                                : ramp * (1.0 - masked_frac) * centered * double(settings.amplitude);

        Vec3d moved = p.cast<double>() + smooth_nrm[vid] * disp;

        // Stop a partly masked vertex poking through the surface it borders.
        if (masked_frac > 0.0) {
            if (settings.bottom_angle_limit > 0.f && moved.z() < double(p.z())) moved.z() = double(p.z());
            if (settings.top_angle_limit > 0.f && moved.z() > double(p.z()))    moved.z() = double(p.z());
        }
        if (settings.no_downward_z && moved.z() < double(p.z()))
            moved.z() = double(p.z());
        // A vertex starting on the bottom plane stays there: otherwise a downward-facing face pulls
        // *up* where the sample is below mid-grey, leaving bed-contact vertices at differing heights.
        if (settings.no_downward_z && double(p.z()) <= double(bounds.min.z()) + 1e-5)
            moved.z() = double(p.z());

        // Its own slot only, read just above: the soup is moved in place.
        geometry.pos[i] = moved.cast<float>();
    }
    });

    // Per-face, not averaged across shared positions: averaging can flip an excluded face's normal
    // when its neighbours moved outward.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, count / 3), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t f = r.begin(); f < r.end(); ++f) {
            const size_t t = f * 3;
            const Vec3f  n = (geometry.pos[t + 1] - geometry.pos[t]).cross(geometry.pos[t + 2] - geometry.pos[t]).normalized();
            geometry.nrm[t] = geometry.nrm[t + 1] = geometry.nrm[t + 2] = n;
        }
    });
    // Every copy of a position moved by the same vector, so the ids still say which corners coincide.
    geometry.vid       = std::move(welded.vertex_id);
    geometry.vid_count = unique_count;
    geometry.vid_grid  = 0.0; // moved, so two ids may now share a cell
    return geometry;
}

} // namespace TextureBake
} // namespace Slic3r
