#include <catch2/catch_test_macros.hpp>

#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/src/OpaqueSegments.hpp"
#include "libvgcode/src/PathData.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

using namespace libvgcode;

namespace {
std::vector<PathVertex> straight_move()
{
    std::vector<PathVertex> vertices(4);
    for (size_t i = 0; i < vertices.size(); ++i) {
        vertices[i].position = { float(i), 0.0f, 0.2f };
        vertices[i].width = 0.4f;
        vertices[i].height = 0.2f;
        vertices[i].type = EMoveType::Extrude;
        vertices[i].role = EGCodeExtrusionRole::Perimeter;
        vertices[i].gcode_id = i == 0 ? 9 : 10;
        vertices[i].actual_feedrate = float(i * 10);
    }
    return vertices;
}
}

TEST_CASE("Opaque preview joins straight speed subdivisions", "[GCodePreviewSegments]")
{
    const auto vertices = straight_move();
    const std::vector<ColorWithAlpha> colors(vertices.size(), { 10, 20, 30, 255 });
    const auto spans = opaque_segment_spans(vertices, colors, { 0, 1, 2 });
    REQUIRE(spans.size() == 1);
    CHECK(spans.front() == SegmentSpan{ 0, 3 });
}

TEST_CASE("Opaque preview retains bends and changes in colour or cross-section", "[GCodePreviewSegments]")
{
    auto vertices = straight_move();
    std::vector<ColorWithAlpha> colors(vertices.size(), { 10, 20, 30, 255 });
    SECTION("bend") { vertices[2].position[1] = 0.1f; }
    SECTION("width") { vertices[2].width = 0.5f; }
    SECTION("height") { vertices[2].height = 0.3f; }
    SECTION("speed colour") { colors[2] = { 40, 50, 60, 255 }; }
    SECTION("transparency") { colors[1][3] = 128; }
    SECTION("layer") { vertices[2].layer_id = 1; }
    SECTION("feature") { vertices[2].role = EGCodeExtrusionRole::InternalInfill; }
    SECTION("G-code line") { vertices[2].gcode_id = 11; }
    const auto spans = opaque_segment_spans(vertices, colors, { 0, 1, 2 });
    REQUIRE(spans.size() == 3);
}

TEST_CASE("Opaque preview retains filtered and sequential range boundaries", "[GCodePreviewSegments]")
{
    const auto vertices = straight_move();
    const std::vector<ColorWithAlpha> colors(vertices.size(), { 10, 20, 30, 255 });
    CHECK(opaque_segment_spans(vertices, colors, {}).empty());
    const auto filtered = opaque_segment_spans(vertices, colors, { 0, 2 });
    REQUIRE(filtered.size() == 2);
    CHECK(filtered[0] == SegmentSpan{ 0, 1 });
    CHECK(filtered[1] == SegmentSpan{ 2, 3 });
    const auto partial = opaque_segment_spans(vertices, colors, { 1, 2 });
    REQUIRE(partial.size() == 1);
    CHECK(partial[0] == SegmentSpan{ 1, 3 });
}

TEST_CASE("Resident opaque spans select only segments intersecting the requested moves", "[GCodePreviewSegments]")
{
    const std::vector<SegmentSpan> spans{{ 0, 3 }, { 4, 7 }, { 9, 10 }};
    CHECK(opaque_segment_range(spans, 0, 10) == std::array<size_t, 2>{ 0, 3 });
    CHECK(opaque_segment_range(spans, 1, 2) == std::array<size_t, 2>{ 0, 1 });
    CHECK(opaque_segment_range(spans, 3, 4) == std::array<size_t, 2>{ 1, 0 });
    CHECK(opaque_segment_range(spans, 3, 7) == std::array<size_t, 2>{ 1, 1 });
    CHECK(opaque_segment_range(spans, 7, 9) == std::array<size_t, 2>{ 2, 0 });
    CHECK(opaque_segment_range(spans, 1, 1) == std::array<size_t, 2>{ 0, 0 });
    CHECK(opaque_segment_range(spans, 10, 10) == std::array<size_t, 2>{ 3, 0 });
    CHECK(opaque_segment_range({}, 0, 10) == std::array<size_t, 2>{ 0, 0 });
}

TEST_CASE("Opaque preview does not accumulate error while joining a finely subdivided bend", "[GCodePreviewSegments]")
{
    auto vertices = straight_move();
    vertices.resize(101, vertices.back());
    for (size_t i = 0; i < vertices.size(); ++i)
        vertices[i].position = { float(i), float(1e-6 * i * i), 0.2f };
    const std::vector<ColorWithAlpha> colors(vertices.size(), { 10, 20, 30, 255 });
    std::vector<uint32_t> enabled;
    for (uint32_t i = 0; i + 1 < vertices.size(); ++i)
        enabled.push_back(i);
    const auto spans = opaque_segment_spans(vertices, colors, enabled);
    REQUIRE(spans.size() > 1);
    for (const SegmentSpan& span : spans) {
        const auto& a = vertices[span[0]].position;
        const auto& b = vertices[span[1]].position;
        const double dx = double(b[0]) - a[0], dy = double(b[1]) - a[1];
        for (uint32_t i = span[0] + 1; i < span[1]; ++i) {
            const double cross = dx * (double(vertices[i].position[1]) - a[1]) - dy * (double(vertices[i].position[0]) - a[0]);
            CHECK(cross * cross / (dx * dx + dy * dy) <= 1.00001e-8);
        }
    }
}

TEST_CASE("Layer tables retain only rendered endpoints and original source mappings", "[GCodePreviewSegments]")
{
    const auto vertices = straight_move();
    const std::vector<ColorWithAlpha> colors(vertices.size(), { 10, 20, 30, 255 });
    const auto layers = build_path_layers(vertices, colors, { 0, 1, 2 }, {});
    REQUIRE(layers.size() == 1);
    CHECK(layers[0].sources == std::vector<uint32_t>{ 0, 3 });
    CHECK(layers[0].opaque_spans == std::vector<SegmentSpan>{ { 0, 3 } });
    REQUIRE(layers[0].steps.size() == 1);
    CHECK(layers[0].steps[0][0] == 0);
    CHECK(layers[0].steps[0][1] == 1);
    // Original samples remain available for exact slider endpoints and inspection.
    CHECK(vertices.size() == 4);
    CHECK(opaque_segment_range(layers[0].opaque_spans, 1, 2) == std::array<size_t, 2>{ 0, 1 });
}

TEST_CASE("Layer tables retain Porca color boundaries and separate opacity passes", "[GCodePreviewSegments]")
{
    const auto vertices = straight_move();
    const std::vector<ColorWithAlpha> colors{{ 10,20,30,255 }, { 40,50,60,128 }, { 70,80,90,128 }, { 100,110,120,255 }};
    const auto layers = build_path_layers(vertices, colors, { 0, 1, 2 }, {});
    REQUIRE(layers.size() == 1);
    const auto& layer = layers[0];
    CHECK(layer.sources == std::vector<uint32_t>{ 0, 1, 2, 3 });
    CHECK(layer.opaque_spans == std::vector<SegmentSpan>{ { 0, 1 } });
    CHECK(layer.translucent_spans == std::vector<SegmentSpan>{ { 1, 2 }, { 2, 3 } });
    REQUIRE(layer.steps.size() == 3);
    CHECK(colors[layer.sources[layer.steps[1][0]]] == colors[1]);
    CHECK(colors[layer.sources[layer.steps[2][1]]] == colors[3]);
}

TEST_CASE("Layer tables preserve joints without bridging filtered gaps", "[GCodePreviewSegments]")
{
    auto vertices = straight_move();
    vertices[2].position[1] = 1.0f;
    const std::vector<ColorWithAlpha> colors(vertices.size(), { 10,20,30,255 });
    SECTION("connected bend") {
        const auto layers = build_path_layers(vertices, colors, { 0, 1, 2 }, {});
        REQUIRE(layers.size() == 1);
        const auto& layer = layers[0];
        REQUIRE(layer.steps.size() == 3);
        CHECK(layer.sources[layer.steps[1][2]] == 0);
        CHECK(layer.sources[layer.steps[1][3]] == 3);
    }
    SECTION("filtered middle") {
        const auto layers = build_path_layers(vertices, colors, { 0, 2 }, {});
        REQUIRE(layers.size() == 1);
        REQUIRE(layers[0].steps.size() == 2);
        CHECK(layers[0].steps[0][3] == std::numeric_limits<uint32_t>::max());
        CHECK(layers[0].steps[1][2] == std::numeric_limits<uint32_t>::max());
    }
}

TEST_CASE("Layer tables keep marker-only layers and nonconsecutive source ranges", "[GCodePreviewSegments]")
{
    auto vertices = straight_move();
    vertices[2].layer_id = vertices[3].layer_id = 2;
    const std::vector<ColorWithAlpha> colors(vertices.size(), { 10,20,30,255 });
    const auto layers = build_path_layers(vertices, colors, { 0 }, { 3 });
    REQUIRE(layers.size() == 2);
    CHECK(layers[0].layer_id == 0);
    CHECK(layers[1].layer_id == 2);
    CHECK(layers[1].sources == std::vector<uint32_t>{ 3 });
    CHECK(layers[1].markers == std::vector<uint32_t>{ 0 });
    CHECK(layers[1].steps.empty());
}

TEST_CASE("Layer geometry uses a G-code move's cross-section without losing diagnostic colors", "[GCodePreviewSegments]")
{
    auto vertices = straight_move();
    vertices[1].width = 0.41f;
    vertices[2].width = 0.42f;
    vertices[3].width = 0.43f;
    std::vector<ColorWithAlpha> colors(vertices.size(), { 10,20,30,255 });
    SECTION("ordinary view joins analytical width interpolation") {
        const auto layers = build_path_layers(vertices, colors, { 0,1,2 }, {});
        REQUIRE(layers.size() == 1);
        CHECK(layers[0].sources == std::vector<uint32_t>{ 0,3 });
        CHECK(layers[0].opaque_spans == std::vector<SegmentSpan>{ { 0,3 } });
    }
    SECTION("diagnostic colors retain their intermediate endpoints") {
        colors[2] = { 40,50,60,255 };
        const auto layers = build_path_layers(vertices, colors, { 0,1,2 }, {});
        REQUIRE(layers.size() == 1);
        CHECK(layers[0].sources == std::vector<uint32_t>{ 0,1,2,3 });
    }
    SECTION("generated paths without source lines retain real width changes") {
        for (auto& vertex : vertices) vertex.gcode_id = 0;
        const auto layers = build_path_layers(vertices, colors, { 0,1,2 }, {});
        REQUIRE(layers.size() == 1);
        CHECK(layers[0].sources == std::vector<uint32_t>{ 0,1,2,3 });
    }
}

TEST_CASE("Layer prisms connect across a repeated path-start vertex", "[GCodePreviewSegments]")
{
    auto vertices = straight_move();
    vertices[2].position = vertices[1].position;
    vertices[3].position = { 1.0f, 1.0f, 0.2f };
    const std::vector<ColorWithAlpha> colors(vertices.size(), { 10,20,30,128 });
    const auto layers = build_path_layers(vertices, colors, { 0,2 }, {});
    REQUIRE(layers.size() == 1);
    const auto& layer = layers[0];
    REQUIRE(layer.steps.size() == 2);
    CHECK(layer.opaque_spans.empty());
    CHECK(layer.sources[layer.steps[0][3]] == 3);
    CHECK(layer.sources[layer.steps[1][2]] == 0);
    const auto nodes = compact_path_nodes(layer, vertices, colors);
    CHECK(nodes.sources == std::vector<uint32_t>{ 0,1,3 });
    CHECK(nodes.rows == std::vector<uint32_t>{ 0,1,1,2 });
}

TEST_CASE("Coincident nodes retain distinct colors and marker dimensions", "[GCodePreviewSegments]")
{
    auto vertices = straight_move();
    vertices[2].position = vertices[1].position;
    std::vector<ColorWithAlpha> colors(vertices.size(), { 10,20,30,255 });
    SECTION("different color") {
        colors[2] = { 40,50,60,255 };
        const auto layers = build_path_layers(vertices, colors, { 0,2 }, {});
        CHECK(compact_path_nodes(layers[0], vertices, colors).sources == std::vector<uint32_t>{ 0,1,2,3 });
    }
    SECTION("marker needs its own dimensions") {
        const auto layers = build_path_layers(vertices, colors, { 0,2 }, { 2 });
        CHECK(compact_path_nodes(layers[0], vertices, colors).sources == std::vector<uint32_t>{ 0,1,2,3 });
    }
}
