// The end bands of the reduced toolpath set, decided by libvgcode's layer table from the roles
// each layer was printed with.
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/src/Layers.hpp"
#include "libvgcode/src/Utils.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/LibVGCode/LibVGCodeWrapper.hpp"

using Slic3r::Transform3d;
using Slic3r::Vec3d;
using libvgcode::EGCodeExtrusionRole;
using libvgcode::EMoveType;
using libvgcode::ETimeMode;
using libvgcode::Interval;
using libvgcode::Layers;
using libvgcode::PathVertex;

namespace {

// One extrusion of each given role per layer, layers 0 to count - 1, 0.2 mm apart.
Layers layers_with(std::size_t count, const std::vector<std::vector<EGCodeExtrusionRole>>& roles_per_layer)
{
    Layers layers;
    uint32_t id = 0;
    for (std::size_t layer = 0; layer < count; ++layer) {
        const std::vector<EGCodeExtrusionRole>& roles = roles_per_layer[layer % roles_per_layer.size()];
        PathVertex v;
        v.type = EMoveType::Travel;
        v.layer_id = static_cast<uint32_t>(layer);
        v.position = { 0.0f, 0.0f, 0.2f * static_cast<float>(layer + 1) };
        layers.update(v, id++);
        for (EGCodeExtrusionRole role : roles) {
            v.type = EMoveType::Extrude;
            v.role = role;
            layers.update(v, id++);
        }
    }
    return layers;
}

const std::vector<EGCodeExtrusionRole> walls_and_infill = { EGCodeExtrusionRole::ExternalPerimeter, EGCodeExtrusionRole::Perimeter, EGCodeExtrusionRole::InternalInfill };
const std::vector<EGCodeExtrusionRole> walls_only = { EGCodeExtrusionRole::ExternalPerimeter, EGCodeExtrusionRole::Perimeter };
const std::vector<EGCodeExtrusionRole> support_only = { EGCodeExtrusionRole::SupportMaterial };

} // namespace

TEST_CASE("A range whose end layers have infill keeps just those two layers whole", "[Libvgcode]")
{
    Layers layers = layers_with(10, { walls_and_infill });
    layers.set_view_range(2, 7);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 2, 7 });
}

TEST_CASE("A top layer with walls alone takes the layers down to the nearest infill along", "[Libvgcode]")
{
    // infill combination over three layers: the infill lands on layers 0, 3, 6 and 9
    Layers layers = layers_with(10, { walls_and_infill, walls_only, walls_only });
    layers.set_view_range(0, 8);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 6 });
    layers.set_view_range(0, 7);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 6 });
    layers.set_view_range(0, 9);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 9 });
}

TEST_CASE("A bottom layer with walls alone takes the layers up to the nearest infill along", "[Libvgcode]")
{
    Layers layers = layers_with(10, { walls_and_infill, walls_only, walls_only });
    layers.set_view_range(4, 9);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 6, 9 });
}

TEST_CASE("A range from the first layer has no bottom band", "[Libvgcode]")
{
    // the bottom shells: no sparse infill on layers 0 to 2
    Layers layers = layers_with(10, { walls_only, walls_only, walls_only, walls_and_infill });
    layers.set_view_range(0, 7);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 7 });
    layers.set_view_range(1, 7);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 3, 7 });
}

TEST_CASE("A layer of support alone at the top of the range is drawn with the object layer below it", "[Libvgcode]")
{
    Layers layers = layers_with(6, { walls_and_infill, support_only });
    layers.set_view_range(0, 5);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 4 });
}

TEST_CASE("A layer with only solid infill ends the band on a print with no sparse infill in reach", "[Libvgcode]")
{
    Layers layers = layers_with(6, { { EGCodeExtrusionRole::ExternalPerimeter, EGCodeExtrusionRole::TopSolidInfill }, walls_only });
    layers.set_view_range(0, 5);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 4 });
}

TEST_CASE("Another object's solid infill on the layer does not end the band while sparse infill is in reach", "[Libvgcode]")
{
    // infill combined over two layers, and a second object topping out on the odd layers
    const std::vector<EGCodeExtrusionRole> walls_and_top = { EGCodeExtrusionRole::ExternalPerimeter, EGCodeExtrusionRole::TopSolidInfill };
    Layers layers = layers_with(8, { walls_and_infill, walls_only, walls_and_infill, walls_and_top });
    layers.set_view_range(0, 7);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 6 });
    layers.set_view_range(3, 7);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 4, 6 });
}

TEST_CASE("An end band reaches at most the given depth and otherwise stays on the end layer", "[Libvgcode]")
{
    // infill on layers 0, 10 and 20: from the top layer 29, layer 20 is the tenth layer down
    Layers layers = layers_with(30, { walls_and_infill, walls_only, walls_only, walls_only, walls_only,
                                      walls_only, walls_only, walls_only, walls_only, walls_only });
    layers.set_view_range(0, 29);
    CHECK(layers.get_whole_end_layers(10) == Interval{ 0, 20 });
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 29 });
}

TEST_CASE("A print with no infill keeps just the end layers whole", "[Libvgcode]")
{
    Layers layers = layers_with(30, { walls_only });
    layers.set_view_range(0, 29);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 29 });
}

TEST_CASE("The two end bands never cross", "[Libvgcode]")
{
    // infill on layers 0, 4 and 8: the top band of the range 4..7 reaches layer 4, the bottom layer
    Layers layers = layers_with(10, { walls_and_infill, walls_only, walls_only, walls_only });
    layers.set_view_range(4, 7);
    const Interval whole = layers.get_whole_end_layers(8);
    CHECK(whole[0] == 4);
    CHECK(whole[1] == 4);
}

TEST_CASE("Layers the caller marks as closed decide the bands over the layer's own roles", "[Libvgcode]")
{
    // sparse infill on every layer, but the caller knows layers 5 and 6 leave an object open
    Layers layers = layers_with(8, { walls_and_infill });
    layers.set_closed_layers({ 3, 3, 3, 3, 3, 0, 0, 3 });
    layers.set_view_range(0, 6);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 4 });
    layers.set_view_range(0, 7);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 7 });
}

TEST_CASE("The top band reads the closure from above and the bottom band the one from below", "[Libvgcode]")
{
    // an object's bottom shells on layers 1 and 2, its top shells on 7 and 8
    Layers layers = layers_with(10, { walls_and_infill });
    layers.set_closed_layers({ 3, 2, 2, 3, 3, 3, 3, 1, 1, 3 });
    layers.set_view_range(1, 8);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 1, 8 });
    layers.set_view_range(2, 7);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 2, 7 });
}

TEST_CASE("A closed-layer list of the wrong size is ignored", "[Libvgcode]")
{
    Layers layers = layers_with(8, { walls_and_infill });
    layers.set_closed_layers({ 0, 0, 0 });
    layers.set_view_range(0, 6);
    CHECK(layers.get_whole_end_layers(8) == Interval{ 0, 6 });
}

TEST_CASE("A layer is closed when every object printed on it has infill", "[Libvgcode]")
{
    using libvgcode::LayersClosedByInfill;
    LayersClosedByInfill closed;
    const int a = 1, b = 2, none = -1;
    // layer 0: both objects print walls and sparse infill
    closed.add(0, a, EGCodeExtrusionRole::ExternalPerimeter, EMoveType::Extrude);
    closed.add(0, a, EGCodeExtrusionRole::InternalInfill, EMoveType::Extrude);
    closed.add(0, b, EGCodeExtrusionRole::Perimeter, EMoveType::Extrude);
    closed.add(0, b, EGCodeExtrusionRole::InternalInfill, EMoveType::Extrude);
    // layer 1: a's infill was combined into another layer, b has its sparse infill
    closed.add(1, a, EGCodeExtrusionRole::ExternalPerimeter, EMoveType::Extrude);
    closed.add(1, b, EGCodeExtrusionRole::Perimeter, EMoveType::Extrude);
    closed.add(1, b, EGCodeExtrusionRole::InternalInfill, EMoveType::Extrude);
    // layer 2: b tops out with solid infill, a has walls and the solid infill under its skin,
    // its sparse middle combined into layer 3
    closed.add(2, a, EGCodeExtrusionRole::ExternalPerimeter, EMoveType::Extrude);
    closed.add(2, a, EGCodeExtrusionRole::SolidInfill, EMoveType::Extrude);
    closed.add(2, b, EGCodeExtrusionRole::Perimeter, EMoveType::Extrude);
    closed.add(2, b, EGCodeExtrusionRole::TopSolidInfill, EMoveType::Extrude);
    // layer 3: only a, with its sparse infill; a travel changes nothing
    closed.add(3, a, EGCodeExtrusionRole::ExternalPerimeter, EMoveType::Extrude);
    closed.add(3, a, EGCodeExtrusionRole::InternalInfill, EMoveType::Extrude);
    closed.add(3, b, EGCodeExtrusionRole::InternalInfill, EMoveType::Travel);
    // layer 4: support alone
    closed.add(4, a, EGCodeExtrusionRole::SupportMaterial, EMoveType::Extrude);
    // layer 5: moves of no object, walls and infill
    closed.add(5, none, EGCodeExtrusionRole::Perimeter, EMoveType::Extrude);
    closed.add(5, none, EGCodeExtrusionRole::SolidInfill, EMoveType::Extrude);
    // layer 6: nothing at all
    const std::vector<uint8_t> result = closed.finish(7);
    REQUIRE(result.size() == 7);
    CHECK(result[0] == 3);
    CHECK(result[1] == 0);
    // b's top shell closes b from above, but a's sparse middle lies both above and below
    CHECK(result[2] == 0);
    CHECK(result[3] == 3);
    CHECK(result[4] == 0);
    CHECK(result[5] == 3);
    CHECK(result[6] == 0);
}

TEST_CASE("An object's top shells close it from above and its bottom shells from below", "[Libvgcode]")
{
    using libvgcode::LayersClosedByInfill;
    LayersClosedByInfill closed;
    // bottom shells on layers 0 and 1, sparse infill on 2 to 4, top shells on 5 and 6
    for (uint32_t layer = 0; layer < 7; ++layer) {
        closed.add(layer, 7, EGCodeExtrusionRole::ExternalPerimeter, EMoveType::Extrude);
        closed.add(layer, 7, (layer >= 2 && layer <= 4) ? EGCodeExtrusionRole::InternalInfill : EGCodeExtrusionRole::SolidInfill, EMoveType::Extrude);
    }
    const std::vector<uint8_t> result = closed.finish(7);
    REQUIRE(result.size() == 7);
    CHECK(result[0] == 2);
    CHECK(result[1] == 2);
    CHECK(result[2] == 3);
    CHECK(result[3] == 3);
    CHECK(result[4] == 3);
    CHECK(result[5] == 1);
    CHECK(result[6] == 1);
}

TEST_CASE("An object with no sparse infill anywhere is closed by its solid infill", "[Libvgcode]")
{
    using libvgcode::LayersClosedByInfill;
    LayersClosedByInfill closed;
    closed.add(0, 7, EGCodeExtrusionRole::ExternalPerimeter, EMoveType::Extrude);
    closed.add(0, 7, EGCodeExtrusionRole::SolidInfill, EMoveType::Extrude);
    closed.add(1, 7, EGCodeExtrusionRole::ExternalPerimeter, EMoveType::Extrude);
    closed.add(1, 7, EGCodeExtrusionRole::SolidInfill, EMoveType::Extrude);
    const std::vector<uint8_t> result = closed.finish(2);
    REQUIRE(result.size() == 2);
    CHECK(result[0] == 3);
    CHECK(result[1] == 3);
}

TEST_CASE("A tally with no labelled object yields no closed-layer list", "[Libvgcode]")
{
    using libvgcode::LayersClosedByInfill;
    LayersClosedByInfill closed;
    closed.add(0, -1, EGCodeExtrusionRole::Perimeter, EMoveType::Extrude);
    closed.add(0, -1, EGCodeExtrusionRole::InternalInfill, EMoveType::Extrude);
    closed.add(1, -1, EGCodeExtrusionRole::Perimeter, EMoveType::Extrude);
    CHECK(closed.finish(2).empty());
}

namespace {

PathVertex move_of(EMoveType type, EGCodeExtrusionRole role = EGCodeExtrusionRole::None)
{
    PathVertex v;
    v.type = type;
    v.role = role;
    return v;
}

} // namespace

TEST_CASE("The places for a code inside a layer lie before its extrusions and after the last one", "[Libvgcode]")
{
    std::vector<PathVertex> vertices;
    const auto move_to = [&vertices](float x, float y, EMoveType type, EGCodeExtrusionRole role, uint32_t layer) {
        PathVertex v;
        v.type     = type;
        v.role     = role;
        v.layer_id = layer;
        v.position = { x, y, 0.2f * static_cast<float>(layer + 1) };
        vertices.push_back(v);
        return vertices.size() - 1;
    };
    // The plate is 100 mm to the right of the origin.
    move_to(100.0f, 0.0f, EMoveType::Travel, EGCodeExtrusionRole::None, 0);
    move_to(150.0f, 0.0f, EMoveType::Extrude, EGCodeExtrusionRole::ExternalPerimeter, 0);
    const std::size_t travel = move_to(110.0f, 20.0f, EMoveType::Travel, EGCodeExtrusionRole::None, 1);
    const std::size_t wall   = move_to(120.0f, 20.0f, EMoveType::Extrude, EGCodeExtrusionRole::ExternalPerimeter, 1);
    move_to(180.0f, 80.0f, EMoveType::Travel, EGCodeExtrusionRole::None, 1);
    move_to(190.0f, 80.0f, EMoveType::Extrude, EGCodeExtrusionRole::WipeTower, 1);
    move_to(190.0f, 85.0f, EMoveType::Extrude, EGCodeExtrusionRole::Custom, 1);
    move_to(120.0f, 30.0f, EMoveType::Travel, EGCodeExtrusionRole::None, 1);
    // the vertex that opens a path repeats the position before it
    move_to(120.0f, 30.0f, EMoveType::Extrude, EGCodeExtrusionRole::InternalInfill, 1);
    const std::size_t infill = move_to(123.0f, 34.0f, EMoveType::Extrude, EGCodeExtrusionRole::InternalInfill, 1);
    move_to(100.0f, 0.0f, EMoveType::Travel, EGCodeExtrusionRole::None, 1);
    move_to(150.0f, 0.0f, EMoveType::Extrude, EGCodeExtrusionRole::ExternalPerimeter, 2);

    Transform3d to_plate = Transform3d(Eigen::Translation3d(-100.0, 0.0, 0.0));
    // A belt print can be shown upright.
    const bool upright = GENERATE(false, true);
    CAPTURE(upright);
    if (upright) {
        const Transform3d view = Transform3d(Eigen::AngleAxisd(0.25 * PI, Vec3d::UnitX()));
        for (PathVertex& v : vertices) {
            const Vec3d shown = view * Vec3d(v.position[0], v.position[1], v.position[2]);
            v.position = { float(shown.x()), float(shown.y()), float(shown.z()) };
        }
        to_plate = to_plate * view.inverse();
    }

    const auto places_of = [&vertices, &to_plate](uint32_t layer) {
        return libvgcode::code_places([&vertices](std::size_t id) -> const PathVertex& { return vertices[id]; }, vertices.size(), layer, to_plate);
    };
    const auto check = [](const libvgcode::CodePlace& place, std::size_t vertex, double length, double x, double y) {
        CHECK(place.vertex == vertex);
        CHECK_THAT(place.position.length, Catch::Matchers::WithinAbs(length, 1e-4));
        CHECK_THAT(place.position.x, Catch::Matchers::WithinAbs(x, 1e-4));
        CHECK_THAT(place.position.y, Catch::Matchers::WithinAbs(y, 1e-4));
    };
    const std::vector<libvgcode::CodePlace> places = places_of(1);
    REQUIRE(places.size() == 3);
    check(places[0], travel, 0.0, 10.0, 20.0);
    check(places[1], wall, 10.0, 20.0, 30.0);
    check(places[2], infill, 15.0, 23.0, 34.0);

    CHECK(places_of(0).size() == 2);
    CHECK(places_of(2).size() == 2);
    CHECK(places_of(3).empty());
}

TEST_CASE("Between the end layers the solid model keeps the supports and the travels alone", "[Libvgcode]")
{
    using libvgcode::EReducedDetailMode;
    using libvgcode::keep_in_reduced_set;
    const EReducedDetailMode solid = EReducedDetailMode::EndLayersOnly;
    CHECK(keep_in_reduced_set(solid, false, move_of(EMoveType::Travel), false));
    CHECK(keep_in_reduced_set(solid, false, move_of(EMoveType::Extrude, EGCodeExtrusionRole::SupportMaterial), false));
    CHECK_FALSE(keep_in_reduced_set(solid, false, move_of(EMoveType::Extrude, EGCodeExtrusionRole::ExternalPerimeter), false));
    CHECK_FALSE(keep_in_reduced_set(solid, false, move_of(EMoveType::Retract), false));
    CHECK(keep_in_reduced_set(solid, false, move_of(EMoveType::Extrude, EGCodeExtrusionRole::ExternalPerimeter), true));
}

TEST_CASE("Between the end layers the shell view drops only the infill under the skins", "[Libvgcode]")
{
    using libvgcode::EReducedDetailMode;
    using libvgcode::keep_in_reduced_set;
    const EReducedDetailMode shell = EReducedDetailMode::ShellOnly;
    CHECK(keep_in_reduced_set(shell, true, move_of(EMoveType::Travel), false));
    CHECK(keep_in_reduced_set(shell, true, move_of(EMoveType::Extrude, EGCodeExtrusionRole::ExternalPerimeter), false));
    CHECK_FALSE(keep_in_reduced_set(shell, true, move_of(EMoveType::Extrude, EGCodeExtrusionRole::InternalInfill), false));
    CHECK(keep_in_reduced_set(shell, false, move_of(EMoveType::Extrude, EGCodeExtrusionRole::InternalInfill), false));
}

TEST_CASE("The layer table records which extrusion roles each layer has", "[Libvgcode]")
{
    const std::vector<EGCodeExtrusionRole> top = { EGCodeExtrusionRole::ExternalPerimeter, EGCodeExtrusionRole::TopSolidInfill };
    const Layers layers = layers_with(3, { walls_and_infill, top, support_only });
    CHECK(layers.layer_has_role(0, EGCodeExtrusionRole::InternalInfill));
    CHECK(!layers.layer_has_role(0, EGCodeExtrusionRole::TopSolidInfill));
    CHECK(layers.layer_has_role(1, EGCodeExtrusionRole::TopSolidInfill));
    CHECK(layers.layer_has_role(1, EGCodeExtrusionRole::ExternalPerimeter));
    CHECK(!layers.layer_has_role(2, EGCodeExtrusionRole::ExternalPerimeter));
    // the travel that opens each layer counts for no role
    CHECK(!layers.layer_has_role(2, EGCodeExtrusionRole::None));
    CHECK(!layers.layer_has_role(3, EGCodeExtrusionRole::SupportMaterial));
}

TEST_CASE("A layer that opens with an extrusion records its role", "[Libvgcode]")
{
    Layers layers;
    PathVertex v;
    v.type = EMoveType::Extrude;
    v.role = EGCodeExtrusionRole::BridgeInfill;
    v.layer_id = 0;
    v.position = { 0.0f, 0.0f, 0.2f };
    layers.update(v, 0);
    CHECK(layers.layer_has_role(0, EGCodeExtrusionRole::BridgeInfill));
    CHECK(!layers.layer_has_role(0, EGCodeExtrusionRole::ExternalPerimeter));
}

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

namespace {

struct TimedMove
{
    uint32_t            layer;
    EMoveType           type;
    EGCodeExtrusionRole role;
    float               seconds;
};

// The given moves, in order, each on its layer and taking the given time in both time modes.
Layers timed_layers(const std::vector<TimedMove>& moves)
{
    Layers layers;
    uint32_t id = 0;
    for (const TimedMove& move : moves) {
        PathVertex v;
        v.layer_id = move.layer;
        v.position = { 0.0f, 0.0f, 0.2f * static_cast<float>(move.layer + 1) };
        v.type = move.type;
        v.role = move.role;
        v.times = { move.seconds, move.seconds };
        layers.update(v, id++);
    }
    return layers;
}

} // namespace

// The start G-code, tagged as custom G-code, shares the first layer: its bed leveling, waits and purge line would
// make that layer look the slowest and stretch the layer time scale.
TEST_CASE("The start G-code's time stays out of the first layer's print time", "[Libvgcode][Regression]")
{
    const Layers layers = timed_layers({
        { 0, EMoveType::Travel,  EGCodeExtrusionRole::Custom,            260.0f }, // bed leveling
        { 0, EMoveType::Extrude, EGCodeExtrusionRole::Custom,             20.0f }, // purge line
        { 0, EMoveType::Travel,  EGCodeExtrusionRole::Custom,              1.0f },
        { 0, EMoveType::Extrude, EGCodeExtrusionRole::ExternalPerimeter,  10.0f },
        { 0, EMoveType::Travel,  EGCodeExtrusionRole::ExternalPerimeter,   2.0f },
        { 1, EMoveType::Extrude, EGCodeExtrusionRole::Perimeter,          15.0f } });
    const ETimeMode mode = GENERATE(ETimeMode::Normal, ETimeMode::Stealth);
    CHECK(layers.get_layer_time(mode, 0) == 12.0f);
    CHECK(layers.get_layer_time(mode, 1) == 15.0f);
    CHECK(layers.get_print_times(mode) == std::vector<float>{ 12.0f, 15.0f });
    // the time to reach a layer still includes the start G-code
    CHECK(layers.get_times(mode) == std::vector<float>{ 293.0f, 15.0f });
}

TEST_CASE("Custom G-code after the print's first extrusion counts toward its layer's print time", "[Libvgcode]")
{
    const Layers layers = timed_layers({
        { 0, EMoveType::Extrude, EGCodeExtrusionRole::Custom,            20.0f },
        { 0, EMoveType::Extrude, EGCodeExtrusionRole::ExternalPerimeter, 10.0f },
        { 1, EMoveType::Travel,  EGCodeExtrusionRole::Custom,             5.0f }, // layer change G-code
        { 1, EMoveType::Extrude, EGCodeExtrusionRole::Perimeter,         15.0f } });
    CHECK(layers.get_print_times(ETimeMode::Normal) == std::vector<float>{ 10.0f, 20.0f });
}

TEST_CASE("G-code without role tags is timed from its first extrusion", "[Libvgcode]")
{
    const Layers layers = timed_layers({
        { 0, EMoveType::Travel,  EGCodeExtrusionRole::None, 30.0f },
        { 0, EMoveType::Extrude, EGCodeExtrusionRole::None, 10.0f },
        { 1, EMoveType::Extrude, EGCodeExtrusionRole::None, 15.0f } });
    CHECK(layers.get_print_times(ETimeMode::Normal) == std::vector<float>{ 10.0f, 15.0f });
}

TEST_CASE("A reset layer table leaves the next G-code's start G-code out again", "[Libvgcode]")
{
    Layers layers = timed_layers({ { 0, EMoveType::Extrude, EGCodeExtrusionRole::ExternalPerimeter, 10.0f } });
    layers.reset();
    PathVertex v;
    v.type = EMoveType::Extrude;
    v.role = EGCodeExtrusionRole::Custom;
    v.times = { 20.0f, 20.0f };
    layers.update(v, 0);
    v.role = EGCodeExtrusionRole::ExternalPerimeter;
    v.times = { 10.0f, 10.0f };
    layers.update(v, 1);
    CHECK(layers.get_layer_time(ETimeMode::Normal, 0) == 10.0f);
}
