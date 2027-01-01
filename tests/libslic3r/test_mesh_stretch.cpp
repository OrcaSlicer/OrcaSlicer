#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <utility>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/MeshStretch.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;
using Catch::Approx;

TEST_CASE("Stretching a mesh keeps it closed and adds the cross-section times the distance", "[MeshStretch]")
{
    // A 20 x 20 x 20 cube centred on the origin.
    TriangleMesh cube = make_cube(20., 20., 20.);
    cube.translate(-10.f, -10.f, -10.f);

    // The plane through the middle, on the top face and on the bottom face.
    const double offset = GENERATE(0., 3.5, 10., -10.);
    const indexed_triangle_set stretched = its_stretch(cube.its, Vec3d::UnitZ(), offset, Vec3d(0., 0., 5.));

    CHECK(its_num_open_edges(stretched) == 0);
    CHECK(its_volume(stretched) == Approx(20. * 20. * 25.));
}

TEST_CASE("Stretching along an oblique plane keeps the mesh closed", "[MeshStretch]")
{
    TriangleMesh cube = make_cube(20., 20., 20.);
    cube.translate(-10.f, -10.f, -10.f);

    const Vec3d normal = Vec3d(1., 2., 3.).normalized();
    const indexed_triangle_set stretched = its_stretch(cube.its, normal, 2., normal * 5.);

    CHECK(its_num_open_edges(stretched) == 0);
    CHECK(its_volume(stretched) > its_volume(cube.its));
}

TEST_CASE("A stretch moves the volumes above the plane and lengthens the ones it crosses", "[MeshStretch][Cut]")
{
    Model        model;
    ModelObject* object = model.add_object();

    TriangleMesh tall = make_cube(10., 10., 20.);
    tall.translate(-5.f, -5.f, -10.f);
    object->add_volume(std::move(tall));

    TriangleMesh above = make_cube(4., 4., 4.);
    above.translate(10.f, -2.f, 5.f);
    object->add_volume(std::move(above));
    object->add_instance();

    const size_t above_triangles = object->volumes[1]->mesh().its.indices.size();

    Cut cut(object, 0, Geometry::translation_transform(Vec3d::Zero()));
    const ModelObjectPtrs& result = cut.perform_with_stretch(7.);

    REQUIRE(result.size() == 1);
    REQUIRE(result.front()->volumes.size() == 2);

    const BoundingBoxf3 bbox = result.front()->raw_mesh_bounding_box();
    CHECK(bbox.min.z() == Approx(-10.));
    CHECK(bbox.max.z() == Approx(17.));

    CHECK(its_volume(result.front()->volumes[0]->mesh().its) == Approx(10. * 10. * 27.));
    CHECK(result.front()->volumes[1]->mesh().its.indices.size() == above_triangles);
}
