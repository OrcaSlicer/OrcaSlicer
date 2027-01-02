#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cstddef>
#include <vector>

#include "libslic3r/AABBMesh.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

// A 20 x 20 x 10 block with a 6 x 6 x 5 block resting on the middle of its top face: two closed
// shells in one mesh that touch at z = 10, the way raised text touches the body it sits on.
TriangleMesh block_resting_on_block()
{
    TriangleMesh mesh  = make_cube(20., 20., 10.);
    TriangleMesh upper = make_cube(6., 6., 5.);
    upper.translate(7.f, 7.f, 10.f);
    mesh.merge(upper);
    return mesh;
}

size_t count_leaving(const std::vector<AABBMesh::hit_result> &hits)
{
    return std::count_if(hits.begin(), hits.end(), [](const AABBMesh::hit_result &hit) { return hit.is_inside(); });
}

} // namespace

TEST_CASE("A ray through a shell resting on another reports both crossings at the shared plane", "[AABBMesh]")
{
    // AABBMesh keeps a pointer to the mesh it is built on, so the mesh has to outlive it.
    const TriangleMesh mesh = block_resting_on_block();
    const AABBMesh     raycaster(mesh);

    // Straight down through both blocks, off the diagonals that split their faces into triangles.
    // It enters the upper block at z = 15, leaves it and enters the lower one at z = 10, and
    // leaves the lower one at z = 0.
    const std::vector<AABBMesh::hit_result> hits = raycaster.query_ray_hits(Vec3d(9., 8., 30.), -Vec3d::UnitZ());

    REQUIRE(hits.size() == 4);
    CHECK_THAT(hits[0].distance(), WithinAbs(15., 1e-4));
    CHECK_THAT(hits[1].distance(), WithinAbs(20., 1e-4));
    CHECK_THAT(hits[2].distance(), WithinAbs(20., 1e-4));
    CHECK_THAT(hits[3].distance(), WithinAbs(30., 1e-4));
    // Two closed shells: the ray enters twice and leaves twice.
    CHECK(count_leaving(hits) == 2);
    CHECK_FALSE(hits.front().is_inside());
    CHECK(hits.back().is_inside());
}

TEST_CASE("A ray through the edge shared by two triangles of a face crosses that face once", "[AABBMesh]")
{
    const TriangleMesh mesh = make_cube(20., 20., 10.);
    const AABBMesh     raycaster(mesh);

    // The centre of the top and bottom faces lies on the diagonal between their two triangles,
    // so the ray can hit both triangles of each face at the same distance.
    const std::vector<AABBMesh::hit_result> hits = raycaster.query_ray_hits(Vec3d(10., 10., 30.), -Vec3d::UnitZ());

    REQUIRE(hits.size() == 2);
    CHECK_THAT(hits[0].distance(), WithinAbs(20., 1e-4));
    CHECK_THAT(hits[1].distance(), WithinAbs(30., 1e-4));
    CHECK_FALSE(hits[0].is_inside());
    CHECK(hits[1].is_inside());
}
