// The colors the layers of a mixed filament make up once they are too thin on screen to be told apart.
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/src/DistantColors.hpp"

using libvgcode::Color;
using libvgcode::ColorWithAlpha;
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

TEST_CASE("A painted area beside a mix does not run into it", "[Libvgcode]")
{
    // A wall of filaments 0 and 1 in turns, painted from about x = 50 on in a filament of its own or in one of the mix. The
    // border is not at the same place in every layer.
    const uint8_t paint = GENERATE(uint8_t(2), uint8_t(0));
    CAPTURE(static_cast<int>(paint));
    std::vector<PathVertex> vertices;
    for (size_t i = 0; i < 40; ++i) {
        const float border = 50.0f + 0.5f * static_cast<float>(7 * i % 5);
        vertices.emplace_back(wall_at(1.0f, i, static_cast<uint8_t>(i % 2)));
        vertices.emplace_back(wall_at(border, i, static_cast<uint8_t>(i % 2)));
        PathVertex travel = wall_at(border + 0.4f, i, paint);
        travel.type = EMoveType::Travel;
        vertices.emplace_back(travel);
        vertices.emplace_back(wall_at(border + 0.4f, i, paint));
        vertices.emplace_back(wall_at(101.0f, i, paint));
    }
    DistantColors colors;
    colors.build(vertices);
    for (size_t layer = 10; layer < 30; ++layer) {
        CAPTURE(layer);
        for (const size_t id : { 5 * layer, 5 * layer + 1 }) {
            const DistantColors::Mix* mix = colors.get_mix(id);
            REQUIRE(mix != nullptr);
            CHECK(share_of(*mix, 0) == 32);
            CHECK(share_of(*mix, 1) == 32);
        }
        CHECK(colors.get_mix(5 * layer + 3) == nullptr);
        CHECK(colors.get_mix(5 * layer + 4) == nullptr);
    }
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

TEST_CASE("A diagonal line counts in every column it clips", "[Libvgcode]")
{
    // the walls of filament 0 have a vertex in a column whose corner those of filament 1 cut by a tenth of a mm
    std::vector<PathVertex> vertices;
    const auto add = [&vertices](float x, float y, size_t layer) {
        PathVertex v = wall_at(x, layer, static_cast<uint8_t>(layer % 2));
        v.position[1] = y;
        vertices.emplace_back(v);
    };
    for (size_t i = 0; i < 40; ++i) {
        add(1.0f, 1.1f, i);
        if (i % 2 == 0)
            add(49.95f, 50.05f, i);
        add(101.0f, 101.1f, i);
    }
    DistantColors colors;
    colors.build(vertices);
    // layer 20, after ten pairs of layers of five vertices
    REQUIRE(vertices[51].position[0] == 49.95f);
    const DistantColors::Mix* mix = colors.get_mix(51);
    REQUIRE(mix != nullptr);
    CHECK(share_of(*mix, 1) == 32);
}

TEST_CASE("A line that ends on the border of a column counts in the column before it", "[Libvgcode]")
{
    // from x = 1 to x = 4 or back, those of filament 0 with a vertex at x = 3
    const bool reverse = GENERATE(false, true);
    CAPTURE(reverse);
    std::vector<PathVertex> vertices;
    for (size_t i = 0; i < 40; ++i) {
        const uint8_t filament = static_cast<uint8_t>(i % 2);
        vertices.emplace_back(wall_at(reverse ? 4.0f : 1.0f, i, filament));
        if (filament == 0)
            vertices.emplace_back(wall_at(3.0f, i, filament));
        vertices.emplace_back(wall_at(reverse ? 1.0f : 4.0f, i, filament));
    }
    DistantColors colors;
    colors.build(vertices);
    // layer 20, after ten pairs of layers of five vertices
    REQUIRE(vertices[51].position[0] == 3.0f);
    const DistantColors::Mix* mix = colors.get_mix(51);
    REQUIRE(mix != nullptr);
    CHECK(share_of(*mix, 1) == 32);
}

TEST_CASE("A mix and the single filament after it do not run into each other", "[Libvgcode]")
{
    // a filament of its own, or one of the mix
    const uint8_t after = GENERATE(uint8_t(2), uint8_t(0));
    CAPTURE(static_cast<int>(after));
    DistantColors colors;
    // layer 49 is the last of the mix, in filament 1
    colors.build(wall(100, [after](size_t layer) { return layer < 50 ? static_cast<uint8_t>(layer % 2) : after; }));
    for (const size_t layer : { size_t(48), size_t(49) }) {
        CAPTURE(layer);
        const DistantColors::Mix* mix = colors.get_mix(2 * layer);
        REQUIRE(mix != nullptr);
        CHECK(share_of(*mix, 2) == 0);
        // half each, but for the odd layer
        CHECK(share_of(*mix, 1) >= 30);
        CHECK(share_of(*mix, 1) <= 36);
    }
    for (const size_t layer : { size_t(50), size_t(51), size_t(55) }) {
        CAPTURE(layer);
        CHECK(colors.get_mix(2 * layer) == nullptr);
    }
}

TEST_CASE("A filament that follows a mix for a few layers is not part of it", "[Libvgcode]")
{
    DistantColors colors;
    colors.build(wall(25, [](size_t layer) { return layer < 20 ? static_cast<uint8_t>(layer % 2) : uint8_t(2); }));
    for (size_t layer = 10; layer < 20; ++layer) {
        CAPTURE(layer);
        const DistantColors::Mix* mix = colors.get_mix(2 * layer);
        REQUIRE(mix != nullptr);
        CHECK(share_of(*mix, 2) == 0);
    }
    for (size_t layer = 20; layer < 25; ++layer) {
        CAPTURE(layer);
        CHECK(colors.get_mix(2 * layer) == nullptr);
    }
}

TEST_CASE("A mix goes on in the new color after a color change", "[Libvgcode]")
{
    // the two filaments take turns, and the first changes from color 0 to color 2 at layer 48
    std::vector<PathVertex> vertices = wall(100, [](size_t layer) { return static_cast<uint8_t>(layer % 2); });
    for (PathVertex& v : vertices) {
        if (v.extruder_id == 0 && v.layer_id >= 48)
            v.color_id = 2;
    }
    DistantColors colors;
    colors.build(vertices);
    for (const size_t layer : { size_t(44), size_t(47), size_t(48), size_t(52) }) {
        CAPTURE(layer);
        const DistantColors::Mix* mix = colors.get_mix(2 * layer);
        REQUIRE(mix != nullptr);
        REQUIRE(mix->size() == 2);
        for (const DistantColors::Part& part : *mix) {
            if (part.extruder_id == 0)
                CHECK(part.color_id == (layer < 48 ? 0 : 2));
            // half each, but for the odd layer
            CHECK(part.share >= 28);
            CHECK(part.share <= 36);
        }
    }
}

TEST_CASE("Stripes of several layers are not a mix", "[Libvgcode]")
{
    const size_t stripe = GENERATE(size_t(3), size_t(4), size_t(6));
    CAPTURE(stripe);
    DistantColors colors;
    colors.build(wall(100, [stripe](size_t layer) { return static_cast<uint8_t>(layer / stripe % 2); }));
    CHECK(colors.empty());
}

TEST_CASE("The layers of a belt print mix along their tilt", "[Libvgcode]")
{
    // walls across the tilt, so that each layer covers a range of z
    const float c = std::sqrt(0.5f);
    std::vector<PathVertex> vertices;
    for (size_t i = 0; i < 40; ++i) {
        for (const float y : { 1.0f, 101.0f }) {
            PathVertex v = wall_at(1.0f, i, static_cast<uint8_t>(i % 2));
            const float z = v.position[2];
            v.position[1] = c * (y - z);
            v.position[2] = c * (y + z);
            vertices.emplace_back(v);
        }
    }
    DistantColors colors;
    colors.build(vertices, { 0.0f, -c, c });
    for (const size_t id : { size_t(2 * 20), size_t(2 * 20 + 1) }) {
        CAPTURE(id);
        const DistantColors::Mix* mix = colors.get_mix(id);
        REQUIRE(mix != nullptr);
        CHECK(share_of(*mix, 0) == 32);
        CHECK(share_of(*mix, 1) == 32);
    }
}

TEST_CASE("A filament mixes in all the layers or, where it is too rare, in none", "[Libvgcode]")
{
    DistantColors colors;
    colors.build(wall(100, [](size_t layer) { return static_cast<uint8_t>(layer % 8 == 0 ? 1 : 0); }));
    for (size_t layer = 40; layer < 48; ++layer) {
        CAPTURE(layer);
        const DistantColors::Mix* mix = colors.get_mix(2 * layer);
        REQUIRE(mix != nullptr);
        CHECK(share_of(*mix, 1) == 8);
    }

    colors.build(wall(100, [](size_t layer) { return static_cast<uint8_t>(layer % 9 == 0 ? 1 : 0); }));
    CHECK(colors.empty());
}

TEST_CASE("A path across a travel move does not take the mix of the one before it", "[Libvgcode]")
{
    // three layers of filament 0 next to a mixed wall, too few to tell a mix by themselves
    std::vector<PathVertex> vertices;
    std::vector<size_t> island;
    for (size_t i = 0; i < 40; ++i) {
        const uint8_t filament = static_cast<uint8_t>(i % 2);
        vertices.emplace_back(wall_at(1.0f, i, filament));
        vertices.emplace_back(wall_at(101.0f, i, filament));
        if (i < 3) {
            PathVertex travel = wall_at(201.0f, i, 0);
            travel.type = EMoveType::Travel;
            vertices.emplace_back(travel);
            island.emplace_back(vertices.size());
            vertices.emplace_back(wall_at(201.0f, i, 0));
            vertices.emplace_back(wall_at(211.0f, i, 0));
        }
    }
    DistantColors colors;
    colors.build(vertices);
    REQUIRE(colors.get_mix(0) != nullptr);
    for (const size_t id : island) {
        CAPTURE(id);
        CHECK(colors.get_mix(id) == nullptr);
        CHECK(colors.get_mix(id + 1) == nullptr);
    }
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
    const Color color = DistantColors::average(mix, [](const DistantColors::Part& part) -> ColorWithAlpha {
        return part.extruder_id == 0 ? ColorWithAlpha{ 255, 0, 100, 255 } : ColorWithAlpha{ 0, 0, 100, 255 };
    });
    CHECK(color == Color{ 180, 0, 100 });
}

TEST_CASE("A translucent filament tints a mix by its opacity", "[Libvgcode]")
{
    const DistantColors::Mix mix = { { 0, 0, 32 }, { 1, 1, 32 } };
    const auto average = [&mix](uint8_t blue_alpha, uint8_t red_alpha) {
        return DistantColors::average(mix, [=](const DistantColors::Part& part) -> ColorWithAlpha {
            return part.extruder_id == 0 ? ColorWithAlpha{ 0, 0, 255, blue_alpha } : ColorWithAlpha{ 255, 0, 0, red_alpha };
        });
    };
    // as opaque as each other
    CHECK(average(255, 255) == Color{ 180, 0, 180 });
    CHECK(average(100, 100) == Color{ 180, 0, 180 });
    // a quarter as opaque: a fifth of the light
    CHECK(average(200, 50) == Color{ 114, 0, 228 });
    // all but clear
    CHECK(average(255, 0)[2] >= 254);
    CHECK(average(0, 0) == Color{ 180, 0, 180 });
}
