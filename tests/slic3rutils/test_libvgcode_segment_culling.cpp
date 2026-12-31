// The chunks the G-code preview splits the toolpaths into, to leave out the ones hidden behind others.
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <utility>
#include <vector>

#include "libvgcode/include/ParallelBlocks.hpp"
#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/src/SegmentCulling.hpp"

using libvgcode::AABox;
using libvgcode::EBoxPlace;
using libvgcode::EGCodeExtrusionRole;
using libvgcode::EMoveType;
using libvgcode::Mat4x4;
using libvgcode::PathVertex;
using libvgcode::SegmentChunk;
using libvgcode::place_box;

namespace {

constexpr float LAYER_HEIGHT = 0.2f;
constexpr float LINE_WIDTH   = 0.4f;
constexpr float TRAVEL_RADIUS = 0.1f;
constexpr libvgcode::Vec3 UPRIGHT = { 0.0f, 0.0f, 1.0f };

// Adds a path along x from 0 to length in the given number of segments.
void add_path(std::vector<PathVertex>& vertices, uint32_t layer, EGCodeExtrusionRole role, float y, float length, size_t segments)
{
    for (size_t i = 0; i <= segments; ++i) {
        PathVertex v;
        v.type     = EMoveType::Extrude;
        v.role     = role;
        v.layer_id = layer;
        v.height   = LAYER_HEIGHT;
        v.width    = LINE_WIDTH;
        v.position = { length * float(i) / float(segments), y, LAYER_HEIGHT * float(layer + 1) };
        vertices.emplace_back(v);
    }
}

// Layers of a short wall 100 mm long and a long infill 50 mm long.
std::vector<PathVertex> walls_and_infill(uint32_t layers)
{
    std::vector<PathVertex> vertices;
    for (uint32_t layer = 0; layer < layers; ++layer) {
        add_path(vertices, layer, EGCodeExtrusionRole::ExternalPerimeter, 0.0f, 100.0f, 4);
        add_path(vertices, layer, EGCodeExtrusionRole::InternalInfill, 10.0f, 50.0f, 3000);
    }
    return vertices;
}

// every vertex but the last one starts a segment
std::vector<uint32_t> all_segments(const std::vector<PathVertex>& vertices)
{
    std::vector<uint32_t> segments(vertices.size() - 1);
    std::iota(segments.begin(), segments.end(), 0);
    return segments;
}

std::vector<SegmentChunk> chunks_of(const std::vector<PathVertex>& vertices, size_t split_at, const libvgcode::Vec3& layer_up = UPRIGHT)
{
    return libvgcode::make_segment_chunks(all_segments(vertices), split_at, vertices, TRAVEL_RADIUS, TRAVEL_RADIUS, layer_up);
}

// Looks along -z at the square from -10 to 10, from 1 to 100 below the origin.
const Mat4x4 ORTHO = { 0.1f, 0.0f, 0.0f, 0.0f, 0.0f, 0.1f, 0.0f, 0.0f, 0.0f, 0.0f, -2.0f / 99.0f, 0.0f, 0.0f, 0.0f, -101.0f / 99.0f, 1.0f };
constexpr std::array<float, 4> NO_CLIPPING = { 0.0f, 0.0f, 0.0f, 1.0f };

AABox box_at(float x, float y, float z) { return { libvgcode::Vec3{ x - 1.0f, y - 1.0f, z - 1.0f }, libvgcode::Vec3{ x + 1.0f, y + 1.0f, z + 1.0f } }; }

} // namespace

TEST_CASE("The chunks hold every enabled segment once and in order", "[Libvgcode]")
{
    // more segments than a task goes through at a time
    const std::vector<PathVertex> vertices = walls_and_infill(50);
    const size_t split_at = GENERATE(size_t(10000), libvgcode::PARALLEL_BLOCK_SIZE, size_t(100000));
    size_t next = 0;
    size_t starts_at_split = 0;
    for (const SegmentChunk& chunk : chunks_of(vertices, split_at)) {
        REQUIRE(chunk.first == next);
        REQUIRE(chunk.count > 0);
        next += chunk.count;
        starts_at_split += chunk.first == split_at ? 1 : 0;
    }
    CHECK(next == vertices.size() - 1);
    CHECK(starts_at_split == 1);
}

TEST_CASE("A print without enabled segments has no chunks", "[Libvgcode]")
{
    CHECK(libvgcode::make_segment_chunks({}, 0, {}, TRAVEL_RADIUS, TRAVEL_RADIUS, UPRIGHT).empty());
}

TEST_CASE("The box of a chunk encloses the extrusions of its segments", "[Libvgcode]")
{
    const std::vector<PathVertex> vertices = walls_and_infill(5);
    for (const SegmentChunk& chunk : chunks_of(vertices, vertices.size())) {
        for (size_t i = chunk.first; i <= chunk.first + chunk.count; ++i) {
            const PathVertex& v = vertices[i];
            // drawn from its top down
            CHECK(chunk.box[0][2] <= v.position[2] - v.height);
            CHECK(chunk.box[1][2] >= v.position[2]);
            for (size_t axis = 0; axis < 2; ++axis) {
                CHECK(chunk.box[0][axis] <= v.position[axis] - 0.5f * v.width);
                CHECK(chunk.box[1][axis] >= v.position[axis] + 0.5f * v.width);
            }
        }
    }
}

TEST_CASE("The box of a short vertical extrusion encloses its caps", "[Libvgcode]")
{
    // less than a thousandth of a millimeter up, and wide enough for the caps to reach further than half its height
    std::vector<PathVertex> vertices;
    add_path(vertices, 0, EGCodeExtrusionRole::ExternalPerimeter, 0.0f, 0.0f, 1);
    vertices[1].position[2] += 0.0009f;
    for (PathVertex& v : vertices)
        v.width = 0.6f;

    const std::vector<SegmentChunk> chunks = chunks_of(vertices, vertices.size());
    REQUIRE(chunks.size() == 1);
    // the caps extend the segment by half its width, from the middle of its height
    CHECK(chunks[0].box[0][2] <= vertices[0].position[2] - 0.5f * LAYER_HEIGHT - 0.3f);
    CHECK(chunks[0].box[1][2] >= vertices[1].position[2] - 0.5f * LAYER_HEIGHT + 0.3f);
}

TEST_CASE("The box of an extrusion in a tilted layer encloses it", "[Libvgcode]")
{
    // the upright view of a belt print: layers tilted by 45 degrees around x, with one line along x and one up the slope
    const float s = std::sqrt(0.5f);
    const libvgcode::Vec3 layer_up = { 0.0f, s, s };
    const libvgcode::Vec3 along_x = { 1.0f, 0.0f, 0.0f };
    const libvgcode::Vec3 up_the_slope = { 0.0f, s, -s };
    for (const auto& [line, side] : { std::pair{ along_x, up_the_slope }, std::pair{ up_the_slope, along_x } }) {
        std::vector<PathVertex> vertices;
        // wide and flat, so that its sides reach further up than the box of a level line does
        constexpr float width = 1.2f;
        add_path(vertices, 0, EGCodeExtrusionRole::TopSolidInfill, 0.0f, 0.0f, 1);
        for (PathVertex& v : vertices)
            v.width = width;
        for (size_t axis = 0; axis < 3; ++axis)
            vertices[1].position[axis] = vertices[0].position[axis] + 10.0f * line[axis];

        const std::vector<SegmentChunk> chunks = chunks_of(vertices, vertices.size(), layer_up);
        REQUIRE(chunks.size() == 1);
        for (size_t end = 0; end < 2; ++end) {
            const float outwards = end == 0 ? -1.0f : 1.0f;
            for (size_t axis = 0; axis < 3; ++axis) {
                CAPTURE(end, axis);
                // drawn from its top down, with caps half its width long
                const float top = vertices[end].position[axis];
                const float center = top - 0.5f * LAYER_HEIGHT * layer_up[axis];
                const float bottom = top - LAYER_HEIGHT * layer_up[axis];
                const float across = 0.5f * width * std::abs(side[axis]);
                const float tip = center + outwards * 0.5f * width * line[axis];
                CHECK(chunks[0].box[0][axis] <= std::min({ top, bottom, center - across, tip }));
                CHECK(chunks[0].box[1][axis] >= std::max({ top, bottom, center + across, tip }));
            }
        }
    }
}

TEST_CASE("A long infill is not in one chunk with the walls around it", "[Libvgcode]")
{
    const std::vector<PathVertex> vertices = walls_and_infill(50);
    for (const SegmentChunk& chunk : chunks_of(vertices, vertices.size())) {
        const auto first = vertices.begin() + chunk.first;
        const auto walls = std::count_if(first, first + chunk.count, [](const PathVertex& v) { return v.role == EGCodeExtrusionRole::ExternalPerimeter; });
        CHECK((walls == 0 || size_t(walls) == chunk.count));
    }
}

TEST_CASE("Runs of a few segments share a chunk", "[Libvgcode]")
{
    std::vector<PathVertex> vertices;
    for (uint32_t layer = 0; layer < 1000; ++layer) {
        add_path(vertices, layer, EGCodeExtrusionRole::ExternalPerimeter, 0.0f, 10.0f, 4);
        add_path(vertices, layer, EGCodeExtrusionRole::InternalInfill, 1.0f, 10.0f, 4);
    }
    // a chunk of fewer than about two thousand segments costs more to test than to draw
    CHECK(chunks_of(vertices, vertices.size()).size() <= vertices.size() / 2000);
}

TEST_CASE("A box is placed by the view and the clipping plane", "[Libvgcode]")
{
    CHECK(place_box(box_at(0.0f, 0.0f, -50.0f), ORTHO, NO_CLIPPING) == EBoxPlace::Inside);
    CHECK(place_box(box_at(10.0f, 0.0f, -50.0f), ORTHO, NO_CLIPPING) == EBoxPlace::Inside);
    CHECK(place_box(box_at(12.0f, 0.0f, -50.0f), ORTHO, NO_CLIPPING) == EBoxPlace::Outside);
    CHECK(place_box(box_at(0.0f, -12.0f, -50.0f), ORTHO, NO_CLIPPING) == EBoxPlace::Outside);
    CHECK(place_box(box_at(0.0f, 0.0f, -102.0f), ORTHO, NO_CLIPPING) == EBoxPlace::Outside);
    CHECK(place_box(box_at(0.0f, 0.0f, 1.0f), ORTHO, NO_CLIPPING) == EBoxPlace::Outside);
    // its near faces are cut open, so what it holds may show where they do not
    CHECK(place_box(box_at(0.0f, 0.0f, -1.0f), ORTHO, NO_CLIPPING) == EBoxPlace::AtNearPlane);

    // keeps x > 5
    constexpr std::array<float, 4> clipping = { 1.0f, 0.0f, 0.0f, -5.0f };
    CHECK(place_box(box_at(3.0f, 0.0f, -50.0f), ORTHO, clipping) == EBoxPlace::Outside);
    CHECK(place_box(box_at(5.0f, 0.0f, -50.0f), ORTHO, clipping) == EBoxPlace::Inside);
}
