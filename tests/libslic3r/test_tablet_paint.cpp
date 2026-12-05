#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/TabletPaint.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
TEST_CASE("Tablet painting preserves native subdivisions and every filament state", "[TabletPaint]")
{
    const TriangleMesh mesh = make_cube(20., 20., 20.);
    std::vector<std::string> trees(mesh.its.indices.size(), "0");
    const int state = GENERATE(1, 2, 3, 17, 18, 32);
    const std::string leaf = state < 3 ? std::to_string(state * 4) : state < 18 ?
        std::string("c") + "0123456789abcdef"[state - 3] : std::string("cf") + "0123456789abcdef"[state - 18];
    // Native child order is reversed: one of four child triangles gets the selected filament.
    trees[0] = "3000" + leaf;
    size_t budget = TabletPaint::max_nodes;
    auto paint = TabletPaint::decode(trees, trees.size(), 32, budget);
    TriangleSelector restored(mesh);
    restored.deserialize(paint);
    REQUIRE(restored.num_facets(EnforcerBlockerType(state)) == 1);
    REQUIRE(TabletPaint::encode(restored.serialize(), trees.size()) == trees);
    // The actual FacetsAnnotation path used by 3MF stores and restores each triangle's string.
    Model source, destination;
    auto* original = source.add_object()->add_volume(mesh);
    auto* loaded = destination.add_object()->add_volume(mesh);
    original->mmu_segmentation_facets.set_data(std::move(paint));
    for (size_t i = 0; i < trees.size(); ++i)
        loaded->mmu_segmentation_facets.set_triangle_from_string(int(i), original->mmu_segmentation_facets.get_triangle_as_string(int(i)));
    TriangleSelector roundtrip(mesh);
    roundtrip.deserialize(loaded->mmu_segmentation_facets.get_data());
    REQUIRE(TabletPaint::encode(roundtrip.serialize(), trees.size()) == trees);
}
TEST_CASE("Tablet painting rejects malformed trees before native deserialization", "[TabletPaint]")
{
    const std::string invalid = GENERATE("", "g", "3", "30000f", "c", "cf", "cff", "d00", "70000", "400");
    size_t budget = TabletPaint::max_nodes;
    REQUIRE_THROWS_AS(TabletPaint::decode({invalid}, 1, 32, budget), std::invalid_argument);
}
TEST_CASE("Tablet painting enforces the palette and cumulative session limits", "[TabletPaint]")
{
    size_t budget = 5;
    REQUIRE_NOTHROW(TabletPaint::decode({"30004"}, 1, 2, budget));
    REQUIRE(budget == 0);
    REQUIRE_THROWS_AS(TabletPaint::decode({"0"}, 1, 2, budget), std::invalid_argument);
    budget = 100;
    REQUIRE_THROWS_AS(TabletPaint::decode({"8"}, 1, 1, budget), std::invalid_argument);
    REQUIRE_THROWS_AS(TabletPaint::decode({"4"}, 2, 2, budget), std::invalid_argument);
    std::string deep = "4";
    for (int i = 0; i < 18; ++i) deep = "3000" + deep;
    budget = 100;
    REQUIRE_THROWS_AS(TabletPaint::decode({deep}, 1, 2, budget), std::invalid_argument);
}
TEST_CASE("Tablet painting reproduces every native split orientation", "[TabletPaint]")
{
    const auto code = GENERATE("1", "5", "9", "2", "6", "a", "3");
    indexed_triangle_set its;
    its.vertices = {{0,0,0}, {20,0,0}, {0,20,0}};
    its.indices = {{0,1,2}};
    TriangleMesh mesh(its);
    const int children = (std::stoi(code, nullptr, 16) & 3) + 1;
    const std::string tree = std::string(code) + std::string(children - 1, '0') + "4";
    size_t budget = 100;
    auto data = TabletPaint::decode({tree}, 1, 2, budget);
    TriangleSelector selector(mesh); selector.deserialize(data);
    REQUIRE(selector.num_facets(EnforcerBlockerType::Extruder1) == 1);
    REQUIRE(TabletPaint::encode(selector.serialize(), 1) == std::vector<std::string>{tree});
}
