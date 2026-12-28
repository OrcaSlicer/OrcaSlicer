#pragma once

#include "TriangleMesh.hpp"
#include <vector>
#include <cstdint>
#include <cstddef>

namespace Slic3r {
class TriangleMeshDeal
{
public:
    // Loop subdivision: every triangle is split into four and every vertex is moved to smooth the surface.
    // `unsmoothed`, when given, receives the same triangles before the vertices are moved, so it lies on the input surface.
    static TriangleMesh smooth_triangle_mesh(const TriangleMesh &mesh, bool &ok, TriangleMesh *unsmoothed = nullptr);

    // Why a local subdivision level failed (valid when ok == false). NonManifold
    // means the selection touches a non-manifold edge of the FULL mesh: either an
    // edge shared by more than two selected faces, or a selected edge whose total
    // incident face count (selected + outside faces) exceeds two — e.g. two of the
    // three faces of a junction edge selected, with the third left unselected.
    // DegenerateGeometry is NOT a rejection: the two-strike policy ships the
    // initial Loop result, and the GUI records this reason when the shipped
    // children turned out fully degenerate (the next level's grow then finds
    // nothing subdividable).
    enum class SubdivisionFailure {
        None,
        NonManifold,
        DegenerateGeometry,
    };


    static TriangleMesh smooth_triangle_mesh_local(const TriangleMesh& mesh, const std::vector<uint32_t>& facet_indices, bool& ok);

    // Same subdivision as smooth_triangle_mesh_local, but returns the bare triangle
    // set without building TriangleMesh stats (neighbour graph, volume, bounding box,
    // patch count). Use it for previewing, where the stats would be recomputed and
    // thrown away on every step; construct the TriangleMesh only when applying.
    // region_face_count (optional) receives how many faces at the FRONT of the
    // output are the subdivided region - the selection for the next level. The
    // caller cannot infer this by subtraction: the zero-area filter moves painted
    // faces into the untouched tail, so the tail size is not "input faces minus
    // painted faces". 0 on failure.
    static indexed_triangle_set smooth_triangle_mesh_local_its(const indexed_triangle_set& origin, const std::vector<uint32_t>& facet_indices, bool& ok,
                                                               SubdivisionFailure* failure = nullptr, size_t* region_face_count = nullptr);

    // Verification hook: how many times smooth_triangle_mesh_local_its ran since the
    // last reset (or process start). Lets the UI layer check that an unchanged
    // failing selection is not recomputed on every frame.
    static uint64_t smooth_triangle_mesh_local_its_call_count();
    static void     reset_smooth_triangle_mesh_local_its_call_count();

    // Diagnostic hooks for the test-side STL export: vertex triples (indices into
    // the subdivision INPUT vertex array) of the parents that failed the pure
    // smooth round, and of the faces the downgrade finally landed on. Empty after
    // a call that needs no downgrade.
    static std::vector<stl_triangle_vertex_indices> diag_round1_failing_faces();
    static std::vector<stl_triangle_vertex_indices> diag_final_downgraded_faces();
};
} // namespace Slic3r
