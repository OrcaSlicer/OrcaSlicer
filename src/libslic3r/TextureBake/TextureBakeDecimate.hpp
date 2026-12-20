#pragma once

// Quadric error metric decimation (Garland & Heckbert), with two additions that matter on a
// displaced mesh.
//
// Crease quadrics: an interior edge sharper than the threshold gets penalty planes at both endpoints,
// perpendicular to each adjacent face and through the edge, weighted so such edges collapse last or
// not at all. A texture's hard step keeps its geometry while the flat ground around it reduces.
//
// Flat-face harvesting: the loop keeps going past the triangle target while each collapse's error
// stays under an absolute bound, so flat faces that cost nothing to remove are not left behind.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "TextureBakeIndex.hpp"

namespace Slic3r {
namespace TextureBake {

// Reject a collapse deviating more than about 78 degrees from the old face normal.
static constexpr double DECIMATE_FLIP_DOT = 0.2;
// Reject a collapse that leaves a face with less than this share of its area (squared, since it is
// compared against squared cross products). The normal test above cannot see such a face: its normal
// is noise, or exactly zero for three collinear corners, which passes any dot product test. Such a
// needle still closes the mesh on paper, but a slicer drops it and the T-junction repair then has to
// guess which vertices it was holding together.
static constexpr double DECIMATE_MIN_AREA_RATIO_SQ = 1e-8;
// Edges sharper than 60 degrees are treated as creases.
static constexpr double DECIMATE_CREASE_COS = 0.5;
// Quadric penalty weight for a crease plane.
static constexpr double DECIMATE_CREASE_WEIGHT = 1e4;
// Most faces a collapse may leave around its surviving vertex. Uncapped, a pinned vertex on flat
// ground grows a fan of thousands of slivers, and validating each of its edges walks the whole fan,
// which turns a decimation of a second or two into minutes. At 64 the triangle count moves by about
// 1% at most, and by far less on large bakes.
static constexpr int DECIMATE_MAX_VALENCE = 64;

// Upper bound in mm on the deviation a harvested collapse may introduce; the real one is smaller,
// since the cost sums squared distances over all incident faces.
//
// Absolute, not relative to the cost at which the target was crossed. A relative band fails in the
// case with the most to shed: when the target is reached with a large flat surplus left, the crossing
// cost is essentially zero, so the band is too and nothing is harvested.
static constexpr double DECIMATE_DEFAULT_HARVEST_TOL = 0.005;

// Returns false to cancel.
using DecimateProgressFn = std::function<bool(double fraction)>;

struct DecimateResult
{
    TriSoup geometry;
    // One entry per output face, carried from the `face_color` handed in: a colour difference is a
    // crease, so no collapse ever merges two faces of different colour and every survivor keeps exactly
    // the colour it came with. Empty when no `face_color` was given.
    //
    // This is what lets the caller colour the simplified mesh by *provenance* rather than by sampling it
    // again: the input colours were masked by the paint on the fine mesh, where that mask is exact.
    std::vector<int> face_color;
    // The locked faces alone met the target, so it was unreachable without touching preserved
    // geometry.
    bool locked_over_budget = false;
    // Reaching the target took a collapse costing more than harvest_tol, so the target removed detail
    // and not only flat faces a harvest would have taken anyway.
    bool target_cost_detail = false;
};

// `locked_faces`: one entry per input triangle; a vertex touching one may neither move nor be
// removed, which also pins the ring between the two regions.
// `face_color`: optional, one entry per input triangle. An edge between two faces of different
// colour is treated as a crease, so the simplified triangles never span a colour boundary and the
// boundary keeps its place - a per-triangle colour read off the result then has nothing to smear.
DecimateResult decimate(const TriSoup &geometry, size_t target_triangles, bool harvest_flat = true,
                        double harvest_tol = DECIMATE_DEFAULT_HARVEST_TOL,
                        const std::vector<uint8_t> &locked_faces = {},
                        const DecimateProgressFn   &on_progress  = {},
                        const std::vector<int>     &face_color   = {});

} // namespace TextureBake
} // namespace Slic3r
