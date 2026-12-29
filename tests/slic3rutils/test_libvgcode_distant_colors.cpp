// The colors the layers of a mixed filament make up once they are too thin on screen to be told apart.
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/src/DistantColors.hpp"

using libvgcode::Color;
using libvgcode::DistantColors;
using libvgcode::EGCodeExtrusionRole;
using libvgcode::EMoveType;
using libvgcode::PathVertex;

namespace {

constexpr float LAYER_HEIGHT = 0.2f;

PathVertex wall_at(float x, size_t layer, uint8_t filament)
{
    PathVertex v;
    v.type = EMoveType::Extrude;
    v.role = EGCodeExtrusionRole::ExternalPerimeter;
    v.layer_id = static_cast<uint32_t>(layer);
    v.position = { x, 1.0f, LAYER_HEIGHT * static_cast<float>(layer + 1) };
    v.height = LAYER_HEIGHT;
    v.extruder_id = filament;
    v.color_id = filament;
    return v;
}

// A wall from x = 1 to x = 101, two vertices to a layer, in the filament given for each layer.
std::vector<PathVertex> wall(size_t layers, const std::function<uint8_t(size_t)>& filament_of)
{
    std::vector<PathVertex> ret;
    for (size_t i = 0; i < layers; ++i) {
        ret.emplace_back(wall_at(1.0f, i, filament_of(i)));
        ret.emplace_back(wall_at(101.0f, i, filament_of(i)));
    }
    return ret;
}

int share_of(const DistantColors::Mix& mix, uint8_t filament)
{
    for (const DistantColors::Part& part : mix) {
        if (part.extruder_id == filament)
            return part.share;
    }
    return 0;
}

} // namespace

TEST_CASE("Layers that take turns mix in the ratio they are printed in", "[Libvgcode]")
{
    DistantColors colors;
    const std::vector<PathVertex> vertices = wall(100, [](size_t layer) { return static_cast<uint8_t>(layer % 4 == 0 ? 1 : 0); });
    colors.build(vertices);
    // away from the ends of the wall, on a layer of either filament
    for (const size_t layer : { size_t(48), size_t(49) }) {
        const DistantColors::Mix* mix = colors.get_mix(2 * layer);
        REQUIRE(mix != nullptr);
        CHECK(share_of(*mix, 0) == 48);
        CHECK(share_of(*mix, 1) == 16);
        CHECK(colors.get_mix(2 * layer + 1) == mix);
    }
}

TEST_CASE("A single filament and a color change keep their colors", "[Libvgcode]")
{
    DistantColors colors;
    colors.build(wall(100, [](size_t) { return uint8_t(0); }));
    CHECK(colors.empty());

    // one change, and a band of a few layers: two
    colors.build(wall(100, [](size_t layer) { return static_cast<uint8_t>(layer < 50 ? 0 : 1); }));
    CHECK(colors.empty());
    colors.build(wall(100, [](size_t layer) { return static_cast<uint8_t>(layer >= 50 && layer < 53 ? 1 : 0); }));
    CHECK(colors.empty());
}

TEST_CASE("A mix ends where the print goes on in one filament", "[Libvgcode]")
{
    DistantColors colors;
    colors.build(wall(100, [](size_t layer) { return static_cast<uint8_t>(layer < 50 ? layer % 2 : 0); }));
    CHECK(colors.get_mix(2 * 25) != nullptr);
    CHECK(colors.get_mix(2 * 75) == nullptr);
}

TEST_CASE("A filament printed beside the mix is left out of it", "[Libvgcode]")
{
    // a mix of 0 and 1 on x = 1, filament 2 at x = 51, in the same layers
    std::vector<PathVertex> vertices;
    for (size_t i = 0; i < 40; ++i) {
        vertices.emplace_back(wall_at(1.0f, i, static_cast<uint8_t>(i % 2)));
        vertices.emplace_back(wall_at(51.0f, i, 2));
    }
    DistantColors colors;
    colors.build(vertices);
    const DistantColors::Mix* mix = colors.get_mix(2 * 20);
    REQUIRE(mix != nullptr);
    CHECK(share_of(*mix, 2) == 0);
    CHECK(colors.get_mix(2 * 20 + 1) == nullptr);
}

TEST_CASE("The filaments side by side on the prime tower mix, those of an object do not", "[Libvgcode]")
{
    // both filaments in the same column of every layer
    std::vector<PathVertex> vertices;
    for (size_t i = 0; i < 40; ++i) {
        vertices.emplace_back(wall_at(0.5f, i, 0));
        vertices.emplace_back(wall_at(1.5f, i, 1));
    }
    DistantColors colors;
    colors.build(vertices);
    CHECK(colors.empty());

    for (PathVertex& v : vertices)
        v.role = EGCodeExtrusionRole::WipeTower;
    colors.build(vertices);
    const DistantColors::Mix* mix = colors.get_mix(2 * 20);
    REQUIRE(mix != nullptr);
    CHECK(share_of(*mix, 0) == 32);
    CHECK(share_of(*mix, 1) == 32);
}

TEST_CASE("A vertex the other layers lack takes the mix of its path", "[Libvgcode]")
{
    // a seam in the middle of one layer's wall
    std::vector<PathVertex> vertices = wall(40, [](size_t layer) { return static_cast<uint8_t>(layer % 2); });
    vertices.insert(vertices.begin() + 2 * 20 + 1, wall_at(51.0f, 20, 0));
    DistantColors colors;
    colors.build(vertices);
    REQUIRE(colors.get_mix(2 * 20 + 1) != nullptr);
    CHECK(colors.get_mix(2 * 20 + 1) == colors.get_mix(2 * 20));
}

TEST_CASE("A line across a column counts in it without a vertex there", "[Libvgcode]")
{
    // the walls of filament 1 run past the corner that those of filament 0 have at x = 51
    std::vector<PathVertex> vertices;
    for (size_t i = 0; i < 40; ++i) {
        const uint8_t filament = static_cast<uint8_t>(i % 2);
        vertices.emplace_back(wall_at(1.0f, i, filament));
        if (filament == 0)
            vertices.emplace_back(wall_at(51.0f, i, filament));
        vertices.emplace_back(wall_at(101.0f, i, filament));
    }
    DistantColors colors;
    colors.build(vertices);
    // layer 20, after ten pairs of layers of five vertices
    REQUIRE(vertices[51].position[0] == 51.0f);
    const DistantColors::Mix* mix = colors.get_mix(51);
    REQUIRE(mix != nullptr);
    CHECK(share_of(*mix, 1) == 32);
}

TEST_CASE("Thicker layers weigh more in a mix", "[Libvgcode]")
{
    // sublayers of 0.15 and 0.05 mm
    std::vector<PathVertex> vertices;
    for (size_t i = 0; i < 40; ++i) {
        PathVertex v = wall_at(1.0f, i / 2, static_cast<uint8_t>(i % 2));
        v.height = i % 2 == 0 ? 0.15f : 0.05f;
        v.position[2] = 0.2f * static_cast<float>(i / 2) + (i % 2 == 0 ? 0.15f : 0.2f);
        vertices.emplace_back(v);
    }
    DistantColors colors;
    colors.build(vertices);
    const DistantColors::Mix* mix = colors.get_mix(20);
    REQUIRE(mix != nullptr);
    CHECK(share_of(*mix, 0) == 48);
    CHECK(share_of(*mix, 1) == 16);
}

TEST_CASE("The average of a mix adds up light, not color values", "[Libvgcode]")
{
    const DistantColors::Mix mix = { { 0, 0, 32 }, { 1, 1, 32 } };
    const Color color = DistantColors::average(mix, [](const DistantColors::Part& part) -> Color {
        return part.extruder_id == 0 ? Color{ 255, 0, 100 } : Color{ 0, 0, 100 };
    });
    CHECK(color == Color{ 180, 0, 100 });
}
