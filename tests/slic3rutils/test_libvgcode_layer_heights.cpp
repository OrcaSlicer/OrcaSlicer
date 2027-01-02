// The grid of layer heights that lets SSAO tell the layers of a print from the shape of the model.
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <vector>

#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/src/LayerHeights.hpp"

using libvgcode::EGCodeExtrusionRole;
using libvgcode::EMoveType;
using libvgcode::LayerHeights;
using libvgcode::PathVertex;
using libvgcode::Vec3;

namespace {

// Adds a wall 40 mm long from the given x on, one line to a layer, from one z to another.
void add_wall(std::vector<PathVertex>& vertices, float x, float from_z, float to_z, float height,
              EGCodeExtrusionRole role = EGCodeExtrusionRole::ExternalPerimeter)
{
    for (float z = from_z + height; z < to_z + 0.5f * height; z += height) {
        PathVertex v;
        v.role = role;
        v.height = height;
        v.type = EMoveType::Travel;
        v.position = { x, 0.0f, z };
        vertices.emplace_back(v);
        v.type = EMoveType::Extrude;
        vertices.emplace_back(v);
        v.position[0] += 40.0f;
        vertices.emplace_back(v);
    }
}

void add_line(std::vector<PathVertex>& vertices, const Vec3& from, const Vec3& to, float height)
{
    PathVertex v;
    v.type = EMoveType::Travel;
    v.role = EGCodeExtrusionRole::ExternalPerimeter;
    v.height = height;
    v.position = from;
    vertices.emplace_back(v);
    v.type = EMoveType::Extrude;
    vertices.emplace_back(v);
    v.position = to;
    vertices.emplace_back(v);
}

LayerHeights heights_of(const std::vector<PathVertex>& vertices)
{
    LayerHeights ret;
    ret.build(vertices);
    return ret;
}

} // namespace

TEST_CASE("Objects side by side keep their own layer height", "[Libvgcode]")
{
    std::vector<PathVertex> vertices;
    add_wall(vertices, 0.0f, 0.0f, 20.0f, 0.1f);
    add_wall(vertices, 60.0f, 0.0f, 20.0f, 0.3f);
    const LayerHeights heights = heights_of(vertices);
    // also in the middle of a line, which has no vertex there
    for (const float x : { 0.5f, 20.0f, 39.5f }) {
        CHECK(heights.get_height_at({ x, 0.0f, 10.0f }) == 0.1f);
        CHECK(heights.get_height_at({ 60.0f + x, 0.0f, 10.0f }) == 0.3f);
    }
}

TEST_CASE("Variable layer height changes along an object", "[Libvgcode]")
{
    std::vector<PathVertex> vertices;
    add_wall(vertices, 0.0f, 0.0f, 10.0f, 0.28f);
    add_wall(vertices, 0.0f, 10.0f, 20.0f, 0.08f);
    const LayerHeights heights = heights_of(vertices);
    CHECK(heights.get_height_at({ 20.0f, 0.0f, 5.0f }) == 0.28f);
    CHECK(heights.get_height_at({ 20.0f, 0.0f, 15.0f }) == 0.08f);
}

TEST_CASE("The side of the outermost extrusions has their layer height, and the space around the print none", "[Libvgcode]")
{
    std::vector<PathVertex> vertices;
    add_wall(vertices, 0.0f, 0.0f, 20.0f, 0.2f);
    const LayerHeights heights = heights_of(vertices);
    CHECK(heights.get_height_at({ -0.3f, 0.0f, 10.0f }) == 0.2f);
    CHECK(heights.get_height_at({ 20.0f, -0.3f, 10.0f }) == 0.2f);
    CHECK(heights.get_height_at({ 20.0f, 0.3f, 10.0f }) == 0.2f);
    CHECK(heights.get_height_at({ 20.0f, 0.0f, 0.0f }) == 0.2f);
    CHECK(heights.get_height_at({ 20.0f, 30.0f, 10.0f }) == 0.0f);
    CHECK(heights.get_height_at({ 20.0f, 0.0f, 40.0f }) == 0.0f);
}

TEST_CASE("A line counts wherever it passes", "[Libvgcode]")
{
    SECTION("where it cuts the corner of a cell with a thicker path in it")
    {
        std::vector<PathVertex> vertices;
        add_line(vertices, { 0.0f, 0.0f, 0.1f }, { 41.0f, 40.1f, 0.1f }, 0.1f);
        add_line(vertices, { 6.0f, 1.0f, 0.3f }, { 7.0f, 1.0f, 0.3f }, 0.3f);
        CHECK(heights_of(vertices).get_height_at({ 6.0f, 1.0f, 0.3f }) == 0.1f);
    }
    SECTION("on its way up")
    {
        std::vector<PathVertex> vertices;
        add_line(vertices, { 0.0f, 0.0f, 0.2f }, { 8.0f, 0.0f, 10.2f }, 0.2f);
        const LayerHeights heights = heights_of(vertices);
        CHECK(heights.get_height_at({ 0.1f, 0.0f, 0.3f }) == 0.2f);
        CHECK(heights.get_height_at({ 3.9f, 0.0f, 5.1f }) == 0.2f);
        CHECK(heights.get_height_at({ 7.9f, 0.0f, 10.1f }) == 0.2f);
    }
}

TEST_CASE("Ironing does not count as a layer", "[Libvgcode]")
{
    std::vector<PathVertex> vertices;
    add_wall(vertices, 0.0f, 0.0f, 20.0f, 0.2f);
    add_wall(vertices, 0.0f, 19.9f, 19.95f, 0.02f, EGCodeExtrusionRole::Ironing);
    CHECK(heights_of(vertices).get_height_at({ 20.0f, 0.0f, 19.9f }) == 0.2f);
}

TEST_CASE("The grid of a very large print stays small", "[Libvgcode]")
{
    std::vector<PathVertex> vertices;
    add_wall(vertices, 0.0f, 0.0f, 5.0f, 0.2f);
    add_wall(vertices, 2000.0f, 995.0f, 1000.0f, 0.4f);
    const LayerHeights heights = heights_of(vertices);
    CHECK(heights.get_heights().size() <= size_t(70 * 70 * 140));
    CHECK(heights.get_height_at({ 20.0f, 0.0f, 3.0f }) == 0.2f);
    CHECK(heights.get_height_at({ 2020.0f, 0.0f, 998.0f }) == 0.4f);
}

TEST_CASE("A print without extrusions has no layer heights", "[Libvgcode]")
{
    CHECK(heights_of({}).get_heights().empty());
    CHECK(heights_of({ PathVertex() }).get_height_at({ 0.0f, 0.0f, 0.0f }) == 0.0f);
}
