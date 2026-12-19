#pragma once

// Adaptive subdivision to a target edge length, by global marked-edge (red-green) refinement rather
// than longest-edge bisection. Marking is global, so two triangles sharing an edge always agree and
// the result is crack-free by construction. A triangle is rebuilt from its marked-edge count: 0
// keeps, 1 bisects, 2 fans into three, 3 does the regular 1->4 split.
//
// The 1->4 case is what keeps the tessellation regular - its children are similar to the parent. An
// irregular one shows up after displacement as adjacent triangles tilting alternately, i.e. noise.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "libslic3r/Point.hpp"
#include "TextureBakeIndex.hpp"

namespace Slic3r {
namespace TextureBake {

// Memory guard for the stages downstream. At roughly 145 bytes per triangle this is about 2.9 GB.
static constexpr int SUBDIVIDE_SAFETY_CAP = 16'000'000;

// Vertices at one position stay separate when their faces disagree by more than this: a cube keeps
// hard edges, a cylinder keeps averaged ones.
static constexpr double SUBDIVIDE_SHARP_ANGLE_DEG = 30.0;

// A depth bound, not a work bound: the loop stops as soon as a pass changes nothing.
static constexpr int SUBDIVIDE_MAX_ITERATIONS = 12;

// Graded refinement: millimetres of edge length allowed per millimetre of distance from the region.
static constexpr double SUBDIVIDE_GRADE = 1.0;

// Built by the indexers, appended to by the passes. Double precision so repeated midpointing does
// not drift.
struct VertStore
{
    ScratchVector<Vec3d>  pos;
    ScratchVector<Vec3d>  nrm;
    ScratchVector<double> wgt;   // exclusion weights; empty when the caller supplied none
    ScratchVector<int>    canon; // canonical position ids; empty in fast mode

    size_t count() const { return pos.size(); }
    int    push(const Vec3d &p, const Vec3d &n)
    {
        const int idx = int(pos.size());
        pos.push_back(p);
        nrm.push_back(n);
        return idx;
    }
};

struct IndexedMesh
{
    VertStore         verts;
    std::vector<int>  indices; // 3 per triangle
    QuantizedPointMap pos_canon_map{ WELD_GRID_GEOMETRY, 256 };
    bool              has_canon = false;
};

// Fraction, triangle count, longest remaining edge. Returning false cancels; what comes back is
// still watertight, because passes apply whole or not at all.
using SubdivideProgressFn = std::function<bool(double fraction, size_t triangles, double longest_edge)>;
// Whether the region being refined comes within `radius` mm of `point`, on the triangle facing `facing`
// (unit, or zero when the triangle has no area). Called from several threads at once.
//
// Only paint facing within SUBDIVIDE_SHARP_ANGLE_DEG of the triangle counts: the grading is a smooth
// transition from the refined surface into the coarse one around it, which means something on ground
// continuing the painted surface and nothing across a sharp edge. A picture plate's frame, its bevels
// meeting the picture at a sharp angle, was graded anyway: rows of narrow strips split along their
// length, which was nearly all of a baked plate's triangles. The edges it shares with the refined region
// still split, so no T-junction is left.
using SubdivideWithinFn = std::function<bool(const Vec3d &point, double radius, const Vec3d &facing)>;

struct SubdivideResult
{
    TriSoup geometry;
    // Output triangle -> input triangle it descends from, so per-face data survives with no remap.
    std::vector<int> face_parent_id;
    bool             safety_cap_hit = false;
};

// `face_excluded`: one entry per input triangle; non-zero means its interior is not refined unless the
// graded refinement reaches it (see `within`). Its edges still split when an included neighbour marks
// them, so no T-junction appears at the boundary.
// `fast` selects the cheap position-only indexer for previews.
// `within`, when given, grades the refinement: an edge splits only while it is longer than
// max_edge_length plus SUBDIVIDE_GRADE times its distance from the region. Away from the region the
// triangles are then left as whole pieces of the input's own 1->4 grid rather than refined throughout.
// An excluded triangle the refinement reaches - one of its edges splits - splits the same graded way,
// instead of fanning from its far corner to follow the edge it shares with an included one.
SubdivideResult subdivide(const TriSoup &geometry, double max_edge_length,
                          const std::vector<uint8_t> &face_excluded = {}, bool fast = false,
                          int safety_cap = SUBDIVIDE_SAFETY_CAP,
                          const SubdivideProgressFn &on_progress = {},
                          const SubdivideWithinFn &within = {});

// Displacement needs the same welding and sharp-edge clustering.
IndexedMesh to_indexed(const TriSoup &geometry);
IndexedMesh to_indexed_fast(const TriSoup &geometry);
TriSoup     to_non_indexed(const VertStore &verts, const ScratchVector<int> &indices,
                           const ScratchVector<uint8_t> &face_excluded);

} // namespace TextureBake
} // namespace Slic3r
