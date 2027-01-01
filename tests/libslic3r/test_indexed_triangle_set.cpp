#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <fstream>
#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"
#include <limits>
#include <random>
#include <ratio>
#include <unordered_map>
#include <utility>
#include <catch2/catch_all.hpp>
#include <vector>
#include <string>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/Geometry.hpp"
#include "libslic3r/NormalUtils.hpp"
#include "libslic3r/PortableRandom.hpp"
#include "libslic3r/ShortEdgeCollapse.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include <Eigen/Core>
#include <igl/per_corner_normals.h>

#include "test_utils.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

TEST_CASE("Split empty mesh", "[its_split][its]") {

    indexed_triangle_set its;

    std::vector<indexed_triangle_set> res = its_split(its);

    REQUIRE(res.empty());
}

TEST_CASE("Split simple mesh consisting of one part", "[its_split][its]") {

    auto cube = its_make_cube(10., 10., 10.);

    std::vector<indexed_triangle_set> res = its_split(cube);

    REQUIRE(res.size() == 1);
    REQUIRE(res.front().indices.size() == cube.indices.size());
    REQUIRE(res.front().vertices.size() == cube.vertices.size());
}

// Dump each split part as its own OBJ for eyeballing; no-op in release.
void debug_write_obj(const std::vector<indexed_triangle_set> &res, const std::string &name)
{
#ifndef NDEBUG
    size_t part_idx = 0;
    for (const auto &part_its : res)
        write_debug_obj("indexed_triangle_set/" + name + std::to_string(part_idx++) + ".obj", part_its);
#else
    (void) res; (void) name;
#endif
}

TEST_CASE("Split two non-watertight mesh", "[its_split][its]") {

    auto cube1 = its_make_cube(10., 10., 10.);
    cube1.indices.pop_back();
    auto cube2 = cube1;

    its_transform(cube1, identity3f().translate(Vec3f{-5.f, 0.f, 0.f}));
    its_transform(cube2, identity3f().translate(Vec3f{5.f, 0.f, 0.f}));

    its_merge(cube1, cube2);

    std::vector<indexed_triangle_set> res = its_split(cube1);

    REQUIRE(res.size() == 2);
    REQUIRE(res[0].indices.size() == res[1].indices.size());
    REQUIRE(res[0].indices.size() == cube2.indices.size());
    REQUIRE(res[0].vertices.size() == res[1].vertices.size());
    REQUIRE(res[0].vertices.size() == cube2.vertices.size());

    debug_write_obj(res, "parts_non_watertight");
}

TEST_CASE("Split non-manifold mesh", "[its_split][its]") {

    auto cube = its_make_cube(10., 10., 10.), cube_low = cube;

    its_transform(cube_low, identity3f().translate(Vec3f{10.f, 10.f, 10.f}));
    its_merge(cube, cube_low);
    its_merge_vertices(cube);

    std::vector<indexed_triangle_set> res = its_split(cube);

    REQUIRE(res.size() == 2);
    REQUIRE(res[0].indices.size() == res[1].indices.size());
    REQUIRE(res[0].indices.size() == cube_low.indices.size());
    REQUIRE(res[0].vertices.size() == res[1].vertices.size());
    REQUIRE(res[0].vertices.size() == cube_low.vertices.size());

    debug_write_obj(res, "cubes_non_manifold");
}

TEST_CASE("Split two watertight meshes", "[its_split][its]") {

    auto sphere1 = its_make_sphere(10., 2 * PI / 200.), sphere2 = sphere1;

    its_transform(sphere1, identity3f().translate(Vec3f{-5.f, 0.f, 0.f}));
    its_transform(sphere2, identity3f().translate(Vec3f{5.f, 0.f, 0.f}));

    its_merge(sphere1, sphere2);

    std::vector<indexed_triangle_set> res = its_split(sphere1);

    REQUIRE(res.size() == 2);
    REQUIRE(res[0].indices.size() == res[1].indices.size());
    REQUIRE(res[0].indices.size() == sphere2.indices.size());
    REQUIRE(res[0].vertices.size() == res[1].vertices.size());
    REQUIRE(res[0].vertices.size() == sphere2.vertices.size());

    debug_write_obj(res, "parts_watertight");
}

TEST_CASE("Faces sharing one edge pair up in face order", "[its]")
{
    // All five faces share the edge between vertices 0 and 1: faces 0, 1 and 4 run along it from 0 to 1, faces 2 and 3
    // from 1 to 0. In face order, each face takes the first later face of the other direction that is still free, so
    // 0 pairs with 2, 1 with 3, and the edge of 4 stays open, as do all the other edges.
    indexed_triangle_set its;
    its.vertices = {{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, -1.f, 0.f},
                    {0.f, 0.f, 1.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 1.f}};
    its.indices  = {{0, 1, 2}, {0, 1, 3}, {1, 0, 4}, {1, 0, 5}, {0, 1, 6}};
    const std::vector<Vec3i32> expected = {{2, -1, -1}, {3, -1, -1}, {0, -1, -1}, {1, -1, -1}, {-1, -1, -1}};

    CHECK(its_face_neighbors(its) == expected);
    CHECK(its_face_neighbors_par(its) == expected);
}

TEST_CASE("Parallel face neighbors match the sequential ones where many faces share an edge", "[its]")
{
    // Every spine edge is shared by six pages of both directions, with the spine on each of the three edges of a face.
    // The pages of a spine lie far apart in the face list, so different threads reach them, and which pages pair up
    // must not depend on which thread gets there first.
    constexpr int spines = 2000;
    constexpr int pages  = 6;
    indexed_triangle_set its;
    for (int spine = 0; spine < spines; ++spine) {
        its.vertices.emplace_back(float(spine), 0.f, 0.f);
        its.vertices.emplace_back(float(spine), 1.f, 0.f);
    }
    for (int page = 0; page < pages; ++page)
        for (int spine = 0; spine < spines; ++spine) {
            const int  apex    = int(its.vertices.size());
            const bool forward = (page + spine) % 3 != 0;
            const int  from    = forward ? 2 * spine : 2 * spine + 1;
            const int  to      = forward ? 2 * spine + 1 : 2 * spine;
            its.vertices.emplace_back(float(spine), 0.5f, float(page + 1));
            its.indices.emplace_back(page % 3 == 0 ? stl_triangle_vertex_indices(from, to, apex) :
                                     page % 3 == 1 ? stl_triangle_vertex_indices(apex, from, to) :
                                                     stl_triangle_vertex_indices(to, apex, from));
        }

    const std::vector<Vec3i32> sequential = its_face_neighbors(its);
    // Each spine has four pages of one direction and two of the other, so two pairs.
    REQUIRE(std::count_if(sequential.begin(), sequential.end(), [](const Vec3i32 &n) { return n.maxCoeff() >= 0; }) ==
            4 * spines);
    CHECK(its_face_neighbors_par(its) == sequential);
}

#include <libslic3r/QuadricEdgeCollapse.hpp>
static float triangle_area(const Vec3f &v0, const Vec3f &v1, const Vec3f &v2)
{
    Vec3f ab = v1 - v0;
    Vec3f ac = v2 - v0;
    return ab.cross(ac).norm() / 2.f;
}

static float triangle_area(const stl_triangle_vertex_indices &triangle_indices, const std::vector<Vec3f> &vertices)
{
    return triangle_area(vertices[triangle_indices[0]],
                         vertices[triangle_indices[1]],
                         vertices[triangle_indices[2]]);
}

#if 0
// clang complains about unused functions
static std::mt19937 create_random_generator() {
    std::random_device rd;
    std::mt19937 gen(rd());
    return gen;
}
#endif

std::vector<Vec3f> its_sample_surface(const indexed_triangle_set &its,
                                      double        sample_per_mm2,
                                      std::mt19937 random_generator) // = create_random_generator())
{
    std::vector<Vec3f> samples;
    std::uniform_real_distribution<float> rand01(0.f, 1.f);
    for (const auto &triangle_indices : its.indices) {
        float area = triangle_area(triangle_indices, its.vertices);
        float countf;
        float fractional = std::modf(area * sample_per_mm2, &countf);
        int count = static_cast<int>(countf);

        float generate = rand01(random_generator);
        if (generate < fractional) ++count;
        if (count == 0) continue;

        const Vec3f &v0 = its.vertices[triangle_indices[0]];
        const Vec3f &v1 = its.vertices[triangle_indices[1]];
        const Vec3f &v2 = its.vertices[triangle_indices[2]];
        for (int c = 0; c < count; c++) {
            // barycentric coordinate
            Vec3f b;
            b[0] = rand01(random_generator);
            b[1] = rand01(random_generator);
            if ((b[0] + b[1]) > 1.f) {
                b[0] = 1.f - b[0];
                b[1] = 1.f - b[1];
            }
            b[2] = 1.f - b[0] - b[1];
            Vec3f pos;
            for (int i = 0; i < 3; i++) {
                pos[i] = b[0] * v0[i] + b[1] * v1[i] + b[2] * v2[i];
            }
            samples.push_back(pos);
        }        
    }
    return samples;
}


#include "libslic3r/AABBTreeIndirect.hpp"

struct CompareConfig
{
    float max_distance = 3.f;
    float max_average_distance = 2.f;
};

bool is_similar(const indexed_triangle_set &from,
             const indexed_triangle_set &to,
             const CompareConfig &cfg)
{
    // create ABBTree
    auto tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(
        from.vertices, from.indices);
    float sum_distance = 0.f;
    float max_distance = 0.f;

    auto  collect_distances = [&](const Vec3f &surface_point) {
        size_t hit_idx;
        Vec3f  hit_point;
        float  distance2 =
            AABBTreeIndirect::squared_distance_to_indexed_triangle_set(
                from.vertices, from.indices, tree, surface_point, hit_idx, hit_point);
        float distance = sqrt(distance2);
        if (max_distance < distance) max_distance = distance;
        sum_distance += distance;
    };

    for (const Vec3f &vertex : to.vertices) { 
        collect_distances(vertex);
    }

    for (const Vec3i32 &t : to.indices) {
        Vec3f center(0,0,0);
        for (size_t i = 0; i < 3; ++i) { 
            center += to.vertices[t[i]] / 3;
        }
        collect_distances(center);
    }

    size_t count        = to.vertices.size() + to.indices.size();
    float avg_distance = sum_distance / count;
    if (avg_distance > cfg.max_average_distance || 
        max_distance > cfg.max_distance)
        return false;
    return true;
}

TEST_CASE("Reduce one edge by Quadric Edge Collapse", "[its]")
{
    indexed_triangle_set its;
    its.vertices = {Vec3f(-1.f, 0.f, 0.f), Vec3f(0.f, 1.f, 0.f),
                    Vec3f(1.f, 0.f, 0.f), Vec3f(0.f, 0.f, 1.f),
                    // vertex to be removed
                    Vec3f(0.9f, .1f, -.1f)};
    its.indices  = {Vec3i32(1, 0, 3), Vec3i32(2, 1, 3), Vec3i32(0, 2, 3),
                   Vec3i32(0, 1, 4), Vec3i32(1, 2, 4), Vec3i32(2, 0, 4)};
    // edge to remove is between vertices 2 and 4 on triangles 4 and 5

    indexed_triangle_set its_ = its; // copy
    // its_write_obj(its, "tetrhedron_in.obj");
    uint32_t wanted_count = its.indices.size() - 1;
    its_quadric_edge_collapse(its, wanted_count);
    // its_write_obj(its, "tetrhedron_out.obj");
    CHECK(its.indices.size() == 4);
    CHECK(its.vertices.size() == 4);

    for (size_t i = 0; i < 3; i++) { 
        CHECK(its.indices[i] == its_.indices[i]);
    }

    for (size_t i = 0; i < 4; i++) {
        if (i == 2) continue;
        CHECK(its.vertices[i] == its_.vertices[i]);
    }

    const Vec3f &v = its.vertices[2]; // new vertex
    const Vec3f &v2 = its_.vertices[2]; // moved vertex
    const Vec3f &v4 = its_.vertices[4]; // removed vertex
    for (size_t i = 0; i < 3; i++) { 
        bool is_between = (v[i] < v4[i] && v[i] > v2[i]) ||
                          (v[i] > v4[i] && v[i] < v2[i]);
        CHECK(is_between);
    }
    CompareConfig cfg;
    cfg.max_average_distance = 0.014f;
    cfg.max_distance         = 0.75f;

    CHECK(is_similar(its, its_, cfg));
    CHECK(is_similar(its_, its, cfg));
}

TEST_CASE("Simplify mesh by Quadric edge collapse to 5%", "[its]")
{
    TriangleMesh mesh = load_model("frog_legs.obj");
    double original_volume = its_volume(mesh.its);
    uint32_t wanted_count = mesh.its.indices.size() * 0.05;
    REQUIRE_FALSE(mesh.empty());
    indexed_triangle_set its = mesh.its; // copy
    float max_error = std::numeric_limits<float>::max();
    its_quadric_edge_collapse(its, wanted_count, &max_error);
    //its_write_obj(its, "frog_legs_qec.obj");
    CHECK(its.indices.size() <= wanted_count);
    double volume = its_volume(its);
    CHECK(fabs(original_volume - volume) < 33.);

    CompareConfig cfg;
    cfg.max_average_distance = 0.043f;
    cfg.max_distance         = 0.32f;

    CHECK(is_similar(mesh.its, its, cfg));
    CHECK(is_similar(its, mesh.its, cfg));
}

static indexed_triangle_set reference_short_edge_collapse(const indexed_triangle_set &mesh, size_t target_triangle_count)
{
    std::vector<size_t> merged_into(mesh.vertices.size());
    for (size_t i = 0; i < merged_into.size(); ++i)
        merged_into[i] = i;
    auto final_index = [&merged_into](size_t i) {
        while (merged_into[i] != i)
            i = merged_into[i];
        return i;
    };

    std::vector<Vec3i32> neighbors      = its_face_neighbors(mesh);
    std::vector<Vec3f>   face_normals   = its_face_normals(mesh);
    std::vector<Vec3f>   vertex_normals = NormalUtils::create_normals(mesh);
    std::vector<float>   min_dot(mesh.vertices.size(), 1.f);
    for (size_t f = 0; f < mesh.indices.size(); ++f)
        for (int v : mesh.indices[f])
            min_dot[v] = std::min(min_dot[v], face_normals[f].dot(vertex_normals[v]));

    std::vector<bool> removed(mesh.indices.size(), false);
    auto remove_face = [&](int face, int other) {
        if (face < 0)
            return;
        removed[face] = true;
        const Vec3i32 around = neighbors[face];
        const int     a      = around[0] != other ? around[0] : around[1];
        const int     b      = around[2] != other ? around[2] : around[1];
        // Face 0 never gets its neighbors updated.
        for (auto [from, to] : {std::pair(a, b), std::pair(b, a)})
            if (from > 0)
                if (auto it = std::find(neighbors[from].begin(), neighbors[from].end(), face); it != neighbors[from].end())
                    *it = to;
    };

    std::mt19937_64     generator{27644437};
    std::vector<size_t> faces(mesh.indices.size());
    for (size_t i = 0; i < faces.size(); ++i)
        faces[i] = i;
    float removed_ratio = 1.f, edge_len = 0.2f;
    while (faces.size() > target_triangle_count) {
        edge_len = edge_len * (1.0f + 1.0 - removed_ratio);
        portable::shuffle(faces.begin(), faces.end(), generator);
        int to_remove = int(faces.size()) - int(target_triangle_count);
        for (size_t face : faces) {
            for (int edge = 0; edge < 3 && !removed[face]; ++edge) {
                size_t keep = final_index(mesh.indices[face][edge]);
                size_t drop = final_index(mesh.indices[face][(edge + 1) % 3]);
                if ((mesh.vertices[keep] - mesh.vertices[drop]).squaredNorm() > edge_len * edge_len)
                    continue;
                if (min_dot[drop] < min_dot[keep])
                    std::swap(keep, drop);
                merged_into[drop] = keep;
                const int neighbor = neighbors[face][edge];
                remove_face(int(face), neighbor);
                remove_face(neighbor, int(face));
                to_remove -= 2;
            }
            if (to_remove <= 0)
                break;
        }
        const size_t count = faces.size();
        faces.erase(std::remove_if(faces.begin(), faces.end(), [&removed](size_t face) { return removed[face]; }), faces.end());
        removed_ratio = float(count - faces.size()) / float(count);
    }

    indexed_triangle_set            result;
    std::unordered_map<size_t, int> new_index;
    for (size_t face : faces) {
        const size_t v[3] = {final_index(mesh.indices[face][0]), final_index(mesh.indices[face][1]), final_index(mesh.indices[face][2])};
        if (v[0] == v[1] || v[1] == v[2] || v[2] == v[0])
            continue;
        Vec3i32 triangle;
        for (int i = 0; i < 3; ++i) {
            const auto [it, added] = new_index.emplace(v[i], int(result.vertices.size()));
            if (added)
                result.vertices.push_back(mesh.vertices[v[i]]);
            triangle[i] = it->second;
        }
        result.indices.push_back(triangle);
    }
    return result;
}

static indexed_triangle_set make_flat_grid(int squares)
{
    indexed_triangle_set grid;
    for (int y = 0; y <= squares; ++y)
        for (int x = 0; x <= squares; ++x)
            grid.vertices.emplace_back(0.1f * x, 0.1f * y, 0.f);
    for (int y = 0; y < squares; ++y)
        for (int x = 0; x < squares; ++x) {
            const int corner = y * (squares + 1) + x, above = corner + squares + 1;
            grid.indices.emplace_back(corner, corner + 1, above);
            grid.indices.emplace_back(corner + 1, above + 1, above);
        }
    return grid;
}

TEST_CASE("Collapsing short edges gives the same mesh as the plain algorithm", "[its]")
{
    const bool           tied_scores = GENERATE(false, true);
    const bool           open_edges  = GENERATE(false, true);
    indexed_triangle_set mesh        = tied_scores ? make_flat_grid(100) : load_model("frog_legs.obj").its;
    REQUIRE(mesh.indices.size() > 18000);
    if (open_edges)
        for (size_t i = mesh.indices.size() / 50; i > 0; --i)
            mesh.indices.erase(mesh.indices.begin() + 50 * i - 1);
    const size_t target = GENERATE(100, 2000, 16000, 20000);
    CAPTURE(tied_scores, open_edges, mesh.indices.size(), target);

    const indexed_triangle_set expected = reference_short_edge_collapse(mesh, target);
    its_short_edge_collpase(mesh, target);

    CHECK(mesh.indices.size() <= target);
    CHECK(mesh.vertices == expected.vertices);
    CHECK(mesh.indices == expected.indices);
}

bool exist_triangle_with_twice_vertices(const std::vector<stl_triangle_vertex_indices>& indices)
{
    for (const auto &face : indices)
        if (face[0] == face[1] || 
            face[0] == face[2] || 
            face[1] == face[2]) return true;
    return false;
}

TEST_CASE("Simplify trouble case", "[its]")
{
    TriangleMesh tm = load_model("simplification.obj");
    REQUIRE_FALSE(tm.empty());
    float max_error = std::numeric_limits<float>::max();
    uint32_t wanted_count = 0;
    its_quadric_edge_collapse(tm.its, wanted_count, &max_error);
    CHECK(!exist_triangle_with_twice_vertices(tm.its.indices));
}

TEST_CASE("Simplified cube should not be empty.", "[its]")
{
    auto its = its_make_cube(1, 2, 3);
    float    max_error    = std::numeric_limits<float>::max();
    uint32_t wanted_count = 0;
    its_quadric_edge_collapse(its, wanted_count, &max_error);
    CHECK(!its.indices.empty());
}

TEST_CASE("A box far from the origin has its center of mass at its center and spreads as a box", "[its]")
{
    indexed_triangle_set box = its_make_cube(10., 20., 30.);
    for (Vec3f &v : box.vertices)
        v += Vec3f(1000.f, 2000.f, 300.f);
    const MassProperties solid = its_mass_properties(box);
    CHECK_THAT(solid.volume, WithinRel(10. * 20. * 30., 1e-6));
    CHECK_THAT(solid.mass, WithinRel(solid.volume, 1e-12));
    CHECK_THAT(solid.center.x(), WithinAbs(1005., 1e-6));
    CHECK_THAT(solid.center.y(), WithinAbs(2010., 1e-6));
    CHECK_THAT(solid.center.z(), WithinAbs(315., 1e-6));
    // A box of side a spreads a^2 / 12 along it.
    const Matrix3d spread = Vec3d(100., 400., 900.).asDiagonal() * (1. / 12.);
    CHECK_THAT((solid.spread - spread).norm(), WithinAbs(0., 1e-6));
}

TEST_CASE("The center of mass of a cone lies a quarter of its height above the base", "[its]")
{
    // Neither the surface centroid nor the vertex average lands there.
    const double         h     = 40.;
    const MassProperties solid = its_mass_properties(its_make_cone(10., h));
    CHECK(solid.volume > 0.);
    CHECK_THAT(solid.center.z(), WithinAbs(h / 4., 1e-4));
    CHECK_THAT(solid.center.x(), WithinAbs(0., 1e-4));
    CHECK_THAT(solid.center.y(), WithinAbs(0., 1e-4));
    // 3 h^2 / 80 along the axis.
    CHECK_THAT(solid.spread(2, 2), WithinRel(3. * h * h / 80., 1e-4));
}

TEST_CASE("A cavity moves the center of mass away from it", "[its]")
{
    indexed_triangle_set solid  = its_make_cube(20., 20., 20.);
    indexed_triangle_set cavity = its_make_cube(10., 10., 8.);
    for (Vec3f &v : cavity.vertices)
        v += Vec3f(5.f, 5.f, 10.f);
    its_flip_triangles(cavity);
    its_merge(solid, cavity);
    const MassProperties hollow = its_mass_properties(solid);
    // A 20 mm cube centered at z 10 less a 10x10x8 mm cavity centered at z 14.
    CHECK_THAT(hollow.volume, WithinRel(8000. - 800., 1e-6));
    CHECK_THAT(hollow.center.x(), WithinAbs(10., 1e-6));
    CHECK_THAT(hollow.center.y(), WithinAbs(10., 1e-6));
    CHECK_THAT(hollow.center.z(), WithinAbs((8000. * 10. - 800. * 14.) / (8000. - 800.), 1e-6));
}

TEST_CASE("The mass properties follow an affine transformation of the mesh", "[its]")
{
    indexed_triangle_set cone  = its_make_cone(10., 40.);
    const MassProperties solid = its_mass_properties(cone);
    const Transform3d trafo = Geometry::translation_transform({ 50., -20., 7. }) * Geometry::rotation_transform({ 0.3, -0.5, 1.2 }) *
                              Geometry::scale_transform({ 2., 0.5, 1.5 });
    for (Vec3f &v : cone.vertices)
        v = (trafo * v.cast<double>()).cast<float>();
    const MassProperties moved    = its_mass_properties(cone);
    const MassProperties expected = solid.transformed(trafo);
    CHECK_THAT(moved.volume, WithinRel(expected.volume, 1e-5));
    CHECK_THAT(moved.mass, WithinRel(expected.mass, 1e-5));
    CHECK_THAT((moved.center - expected.center).norm(), WithinAbs(0., 1e-4));
    CHECK_THAT((moved.spread - expected.spread).norm(), WithinAbs(0., 1e-3));
}

TEST_CASE("Flipped faces keep the mass properties", "[its]")
{
    indexed_triangle_set cone  = its_make_cone(10., 40.);
    const MassProperties solid = its_mass_properties(cone);
    its_flip_triangles(cone);
    const MassProperties flipped = its_mass_properties(cone);
    CHECK_THAT(flipped.volume, WithinRel(solid.volume, 1e-9));
    CHECK_THAT((flipped.center - solid.center).norm(), WithinAbs(0., 1e-9));
    CHECK_THAT((flipped.spread - solid.spread).norm(), WithinAbs(0., 1e-9));
}

static std::vector<Vec3f> igl_corner_normals(const indexed_triangle_set &its, double threshold_degrees)
{
    Eigen::MatrixXd vertices(its.vertices.size(), 3);
    for (size_t i = 0; i < its.vertices.size(); ++i)
        vertices.row(Eigen::Index(i)) = its.vertices[i].cast<double>().transpose();
    Eigen::MatrixXi indices(its.indices.size(), 3);
    for (size_t i = 0; i < its.indices.size(); ++i)
        indices.row(Eigen::Index(i)) = its.indices[i].transpose();
    Eigen::MatrixXd corner_normals;
    igl::per_corner_normals(vertices, indices, threshold_degrees, corner_normals);
    std::vector<Vec3f> normals(size_t(corner_normals.rows()));
    for (size_t i = 0; i < normals.size(); ++i)
        normals[i] = corner_normals.row(Eigen::Index(i)).transpose().cast<float>();
    return normals;
}

static indexed_triangle_set rim_fanned_cylinder(int sides)
{
    indexed_triangle_set its;
    for (int z = 0; z < 2; ++z)
        for (int i = 0; i < sides; ++i) {
            const double angle = 2. * PI * i / sides;
            its.vertices.emplace_back(float(10. * std::cos(angle)), float(10. * std::sin(angle)), float(20 * z));
        }
    for (int i = 1; i + 1 < sides; ++i) {
        its.indices.emplace_back(0, i + 1, i);
        its.indices.emplace_back(sides, sides + i, sides + i + 1);
    }
    for (int i = 0; i < sides; ++i) {
        const int next = (i + 1) % sides;
        its.indices.emplace_back(i, next, sides + next);
        its.indices.emplace_back(i, sides + next, sides + i);
    }
    return its;
}

// A triangle fan around an apex raised apex_height above its rim, plus one degenerate face.
static indexed_triangle_set fan_with_degenerate_face(int segments, double radius, const Vec3d &center, double apex_height)
{
    indexed_triangle_set its;
    its.vertices.emplace_back((center + apex_height * Vec3d::UnitZ()).cast<float>());
    for (int i = 0; i < segments; ++i) {
        const double angle = 2. * PI * i / segments;
        its.vertices.emplace_back((center + radius * Vec3d(std::cos(angle), std::sin(angle), 0.)).cast<float>());
    }
    for (int i = 0; i < segments; ++i)
        its.indices.emplace_back(0, 1 + i, 1 + (i + 1) % segments);
    its.indices.emplace_back(1, 1, 2);
    return its;
}

static indexed_triangle_set with_nan_vertex(indexed_triangle_set its, size_t vertex_id)
{
    its.vertices[vertex_id].x() = std::numeric_limits<float>::quiet_NaN();
    return its;
}

// A flat fan plus one small face at its apex for each direction on a 1 degree grid, except 3 to 7 degrees from the
// fan, where faces would sit near the 5 degree threshold. The small faces come first.
static indexed_triangle_set fan_with_scattered_faces(int segments, int grid)
{
    indexed_triangle_set its       = fan_with_degenerate_face(segments, 10., Vec3d::Zero(), 0.);
    const size_t         fan_faces = its.indices.size();
    for (int a = 0; a < grid; ++a)
        for (int b = 0; b < grid; ++b) {
            const Vec3d  normal = Vec3d(std::tan((a - grid / 2) * PI / 180.), std::tan((b - grid / 2) * PI / 180.), 1.).normalized();
            const double tilt   = std::acos(std::clamp(normal.z(), -1., 1.)) * 180. / PI;
            if (tilt > 3. && tilt < 7.)
                continue;
            const Vec3d side = normal.unitOrthogonal();
            its.vertices.emplace_back(side.cast<float>());
            its.vertices.emplace_back(normal.cross(side).cast<float>());
            its.indices.emplace_back(0, int(its.vertices.size()) - 2, int(its.vertices.size()) - 1);
        }
    std::rotate(its.indices.begin(), its.indices.begin() + fan_faces, its.indices.end());
    return its;
}

// How many times longer smoothing takes than computing the face normals of the same mesh, best of 3 runs each.
static double smoothing_time_ratio(const indexed_triangle_set &its, double rounding)
{
    const auto best_ms = [](const auto &run) {
        double best = std::numeric_limits<double>::max();
        for (int i = 0; i < 3; ++i) {
            const auto started = std::chrono::steady_clock::now();
            run();
            best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
        }
        return best;
    };
    const double face_normals_ms = best_ms([&its] { REQUIRE(its_face_normals(its).size() == its.indices.size()); });
    const double smoothing_ms    = best_ms([&its, rounding] { REQUIRE(its_smooth_corner_normals(its, 5., rounding).size() == 3 * its.indices.size()); });
    return smoothing_ms / face_normals_ms;
}

TEST_CASE("Smooth corner normals match libigl's per-corner normals", "[its]")
{
    // The raised fan's faces differ by up to 5 degrees around its apex, at the smoothing threshold.
    const indexed_triangle_set its =
        GENERATE(its_make_sphere(10., PI / 90.), its_make_sphere(10., PI / 12.), its_make_cylinder(10., 20., PI / 180.),
                 rim_fanned_cylinder(180), fan_with_degenerate_face(400, 10., Vec3d::Zero(), 0.),
                 fan_with_degenerate_face(400, 10., Vec3d(150., 150., 0.), 0.),
                 fan_with_degenerate_face(360, 10., Vec3d::Zero(), 10. * std::tan(2.5 * PI / 180.)),
                 with_nan_vertex(fan_with_degenerate_face(400, 10., Vec3d::Zero(), 0.5), 5), its_make_cube(10., 20., 30.));
    const std::vector<Vec3f> expected = igl_corner_normals(its, 5.);
    const std::vector<Vec3f> normals  = its_smooth_corner_normals(its, 5.);
    REQUIRE(normals.size() == expected.size());
    float  max_deviation = 0.f;
    size_t non_finite    = 0;
    for (size_t corner = 0; corner < normals.size(); ++corner) {
        non_finite += !normals[corner].allFinite();
        max_deviation = std::max(max_deviation, (normals[corner] - expected[corner]).norm());
    }
    CHECK(non_finite == 0);
    CHECK_THAT(max_deviation, WithinAbs(0., 1e-5));
}

// Tilts the mesh by tilt_degrees and rounds its coordinates to step, as a mesh file with few decimals does.
static indexed_triangle_set tilted_and_rounded(indexed_triangle_set its, double tilt_degrees, double step)
{
    its_transform(its, Geometry::rotation_transform({tilt_degrees * PI / 180., 0., 0.3}));
    for (stl_vertex &vertex : its.vertices)
        vertex = ((vertex.cast<double>() / step).array().round() * step).matrix().cast<float>();
    return its;
}

// A flat 20 mm plate fanned from one corner, with the opposite corner rounded by slivers 0.04 mm wide at most.
static indexed_triangle_set plate_with_slivers()
{
    indexed_triangle_set its;
    its.vertices = {{0.f, 0.f, 0.f}, {20.f, 0.f, 0.f}};
    for (int i = 0; i <= 40; ++i) {
        const double angle = 0.5 * PI * i / 40;
        its.vertices.emplace_back(float(19. + std::cos(angle)), float(19. + std::sin(angle)), 0.f);
    }
    its.vertices.emplace_back(0.f, 20.f, 0.f);
    for (int i = 1; i + 1 < int(its.vertices.size()); ++i)
        its.indices.emplace_back(0, i, i + 1);
    return its;
}

static double max_degrees_from(const Vec3d &direction, const std::vector<Vec3f> &normals)
{
    double min_cos = 1.;
    for (const Vec3f &normal : normals)
        min_cos = std::min(min_cos, normal.cast<double>().dot(direction));
    return std::acos(std::clamp(min_cos, -1., 1.)) * 180. / PI;
}

TEST_CASE("Smooth corner normals of a flat face joined by slivers ignore the rounding of its coordinates", "[its]")
{
    const indexed_triangle_set its   = tilted_and_rounded(plate_with_slivers(), 5.5, 0.001);
    const Vec3d                plane = Geometry::rotation_transform({5.5 * PI / 180., 0., 0.3}).linear() * Vec3d::UnitZ();
    // Averaging alone leaves the slivers tilted, as the vertices on the rounded corner belong to slivers only.
    CHECK(max_degrees_from(plane, its_smooth_corner_normals(its, 5.)) > 0.3);
    CHECK(max_degrees_from(plane, its_smooth_corner_normals(its, 5., 0.001)) < 0.05);
}

TEST_CASE("Smooth corner normals ignore a vertex exactly one rounding step off a flat face", "[its]")
{
    // In floats, one step of 0.001 mm is slightly longer than 0.001.
    const float                z = GENERATE(0.f, 100.f);
    const indexed_triangle_set its({{0, 1, 2}, {0, 3, 1}}, {{0.f, 0.f, z}, {20.f, 0.f, z}, {10.f, 20.f, z}, {10.f, -0.05f, z + 0.001f}});
    CHECK(max_degrees_from(Vec3d::UnitZ(), its_smooth_corner_normals(its, 5.)) > 1.);
    CHECK(max_degrees_from(Vec3d::UnitZ(), its_smooth_corner_normals(its, 5., 0.001)) < 0.05);
}

TEST_CASE("Smooth corner normals take the direction of a thick face over that of a longer sliver with more area", "[its]")
{
    // The first face is flat and 0.6 mm thick. The second one, 0.02 mm thick and 50 mm long, has more area and is tilted
    // 0.5 degrees by its last vertex. The third one, 10 times thinner, continues the second one.
    const Vec3f                b(1.f, 0.f, 0.f);
    const Vec3f                c(50.f, 1.f, 0.009f);
    const indexed_triangle_set its({{0, 2, 1}, {0, 1, 3}, {0, 3, 4}}, {{0.f, 0.f, 0.f}, b, {0.5f, -0.6f, 0.f}, c, 0.5f * c - 0.095f * b});
    CHECK(max_degrees_from(Vec3d::UnitZ(), its_smooth_corner_normals(its, 5.)) > 0.3);
    CHECK(max_degrees_from(Vec3d::UnitZ(), its_smooth_corner_normals(its, 5., 0.01)) < 0.05);
}

TEST_CASE("Ignoring the rounding of the coordinates keeps the smooth corner normals of real shapes", "[its]")
{
    // The last one is a plate with a 0.05 mm wide chamfer at 4 degrees, which drops 3.5 times the rounding.
    indexed_triangle_set chamfered;
    const float          drop = float(0.05 * std::tan(4. * PI / 180.));
    chamfered.vertices = {{0.f, 0.f, 0.f}, {20.f, 0.f, 0.f}, {20.f, 20.f, 0.f}, {0.f, 20.f, 0.f}, {20.05f, 0.f, -drop}, {20.05f, 20.f, -drop}};
    chamfered.indices  = {{0, 1, 2}, {0, 2, 3}, {1, 4, 5}, {1, 5, 2}};
    const indexed_triangle_set its = tilted_and_rounded(GENERATE_COPY(its_make_sphere(10., PI / 90.), its_make_sphere(10., PI / 12.),
                                                                      its_make_torus(20., 2., 0.05, 0.3), chamfered), 5.5, 0.001);
    const std::vector<Vec3f> expected = its_smooth_corner_normals(its, 5.);
    const std::vector<Vec3f> normals  = its_smooth_corner_normals(its, 5., 0.001);
    REQUIRE(normals.size() == expected.size());
    float max_deviation = 0.f;
    for (size_t corner = 0; corner < normals.size(); ++corner)
        max_deviation = std::max(max_deviation, (normals[corner] - expected[corner]).norm());
    CHECK_THAT(max_deviation, WithinAbs(0., 1e-6));
}

TEST_CASE("Smooth corner normals are zero for a mesh with an index outside its vertices", "[its]")
{
    indexed_triangle_set its = fan_with_degenerate_face(10, 10., Vec3d::Zero(), 1.);
    its.indices.emplace_back(0, 1, int(its.vertices.size()));
    for (const Vec3f &normal : its_smooth_corner_normals(its, 5.))
        CHECK_THAT(normal.norm(), WithinAbs(0., 0.));
}

TEST_CASE("Smoothing a large tilted flat fan far from the origin costs a small multiple of its face normals", "[its]")
{
    // Tilted, so rounding its vertices to float scatters the face normals.
    indexed_triangle_set its = fan_with_degenerate_face(30000, 50., Vec3d::Zero(), 0.);
    its_transform(its, Geometry::translation_transform({150., 150., 100.}) * Geometry::rotation_transform({0.5, 0.3, 0.}));
    const double ratio = smoothing_time_ratio(its, GENERATE(0., 0.001));
    // Comparing every pair of faces around the apex takes thousands of times longer.
    CHECK(ratio < 100.);
}

TEST_CASE("Smoothing a fan with thousands of faces that repeat its apex costs a small multiple of its face normals", "[its]")
{
    const int            segments = 30000;
    indexed_triangle_set its      = fan_with_degenerate_face(segments, 10., Vec3d::Zero(), 0.);
    for (int i = 1; i <= segments; ++i)
        its.indices.emplace_back(0, 0, i);
    const double ratio = smoothing_time_ratio(its, GENERATE(0., 0.001));
    // Looking for the neighbors of those faces around the apex takes hundreds of times longer.
    CHECK(ratio < 100.);
}

TEST_CASE("Smoothing a vertex shared by one large flat group and thousands of small ones costs a small multiple of its face normals", "[its]")
{
    const double ratio = smoothing_time_ratio(fan_with_scattered_faces(1000000, 80), GENERATE(0., 0.001));
    // Scanning every face once per group, or every group for each face, takes hundreds of times longer.
    CHECK(ratio < 100.);
}

TEST_CASE("A torus has its own segment counts around the ring and around the tube", "[its]")
{
    const double               r     = 20.;
    const double               h     = 2.;
    const indexed_triangle_set torus = its_make_torus(r, h, 0.05, 0.3);
    // ceil(2 pi / 0.05) = 126 segments around the ring, ceil(2 pi / 0.3) = 21 around the tube.
    CHECK(torus.vertices.size() == 126 * 21);
    CHECK(torus.indices.size() == 2 * 126 * 21);
    // The true torus holds 2 pi^2 r h^2; 21 segments around the tube lose about 1.5 % of it.
    CHECK_THAT(its_mass_properties(torus).volume, WithinRel(2. * PI * PI * r * h * h, 0.02));
}
