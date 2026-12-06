// Whether libvgcode's layer table treats a pause or custom G-code as part of a filament change.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdint>
#include <utility>
#include <vector>

#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/src/Layers.hpp"

using libvgcode::EGCodeExtrusionRole;
using libvgcode::EMoveType;
using libvgcode::Layers;
using libvgcode::PathVertex;

namespace {

// The given moves, in order, each on its layer: an extrusion opens the print on layer 0.
Layers layers_of(const std::vector<std::pair<uint32_t, EMoveType>>& moves)
{
    Layers layers;
    uint32_t id = 0;
    for (const auto& [layer, type] : moves) {
        PathVertex v;
        v.layer_id = layer;
        v.position = { 0.0f, 0.0f, 0.2f * static_cast<float>(layer + 1) };
        v.type = type;
        v.role = type == EMoveType::Extrude ? EGCodeExtrusionRole::ExternalPerimeter : EGCodeExtrusionRole::None;
        layers.update(v, id++);
    }
    return layers;
}

} // namespace

// A pause added at a layer, where the user may swap the filament by hand, with no tool change after it.
TEST_CASE("A pause or custom G-code between extrusions of one tool leaves the color of its layer unknown", "[Libvgcode]")
{
    const EMoveType option = GENERATE(EMoveType::PausePrint, EMoveType::CustomGCode);
    const EMoveType next = GENERATE(EMoveType::Travel, EMoveType::Retract, EMoveType::Unretract, EMoveType::Extrude);
    const Layers layers = layers_of({ { 0, EMoveType::Extrude }, { 0, option }, { 0, next }, { 0, EMoveType::Extrude } });
    CHECK(layers.layer_contains_colorprint_options(0));
}

// The processor stores the pause of a filament change G-code just before the next extrusion, after the tool change.
TEST_CASE("A pause or custom G-code stored after its tool change keeps the layer's colors", "[Libvgcode]")
{
    const EMoveType option = GENERATE(EMoveType::PausePrint, EMoveType::CustomGCode);
    const Layers layers = layers_of({ { 0, EMoveType::Extrude }, { 0, EMoveType::ToolChange }, { 0, EMoveType::Travel },
                                      { 0, EMoveType::Unretract }, { 0, option }, { 0, EMoveType::Extrude } });
    CHECK_FALSE(layers.layer_contains_colorprint_options(0));
}

TEST_CASE("A pause or custom G-code before a tool change keeps the layer's colors", "[Libvgcode]")
{
    const EMoveType option = GENERATE(EMoveType::PausePrint, EMoveType::CustomGCode);
    const Layers layers = layers_of({ { 0, EMoveType::Extrude }, { 0, option }, { 0, EMoveType::Travel }, { 0, EMoveType::ToolChange },
                                      { 0, EMoveType::Extrude } });
    CHECK_FALSE(layers.layer_contains_colorprint_options(0));
}

// The start G-code loads the first filament with the filament change G-code.
TEST_CASE("A pause with the first tool change before the first extrusion keeps the layer's colors", "[Libvgcode]")
{
    const Layers layers = layers_of({ { 0, EMoveType::ToolChange }, { 0, EMoveType::Travel }, { 0, EMoveType::PausePrint },
                                      { 0, EMoveType::Extrude } });
    CHECK_FALSE(layers.layer_contains_colorprint_options(0));
}

TEST_CASE("A pause at the end of a layer is part of the tool change that opens the next one", "[Libvgcode]")
{
    const Layers layers = layers_of({ { 0, EMoveType::Extrude }, { 0, EMoveType::PausePrint }, { 1, EMoveType::ToolChange },
                                      { 1, EMoveType::Extrude } });
    CHECK_FALSE(layers.layer_contains_colorprint_options(0));
    CHECK_FALSE(layers.layer_contains_colorprint_options(1));
}

TEST_CASE("A tool change before the extrusion that precedes a pause is not part of it", "[Libvgcode]")
{
    const Layers layers = layers_of({ { 0, EMoveType::ToolChange }, { 0, EMoveType::Extrude }, { 0, EMoveType::PausePrint },
                                      { 0, EMoveType::Extrude } });
    CHECK(layers.layer_contains_colorprint_options(0));
}

TEST_CASE("Of two pauses on a layer only the one at a tool change is part of it", "[Libvgcode]")
{
    const Layers layers = layers_of({ { 0, EMoveType::Extrude }, { 0, EMoveType::PausePrint }, { 0, EMoveType::Extrude },
                                      { 0, EMoveType::PausePrint }, { 0, EMoveType::ToolChange }, { 0, EMoveType::Extrude } });
    CHECK(layers.layer_contains_colorprint_options(0));
}
