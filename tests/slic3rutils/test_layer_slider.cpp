#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/CustomGCode.hpp"
#include "slic3r/GUI/IMSlider.hpp"
#include "slic3r/GUI/TickCode.hpp"

#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::GUI;
using CustomGCode::Item;

namespace {

// Ten 0.2 mm layers of a plate whose objects print with the first of three filaments, as the Preview loads it.
struct LayerSlider : IMSlider
{
    LayerSlider() : IMSlider(0, 9, 0, 9)
    {
        SetSliderValues({0.2, 0.4, 0.6, 0.8, 1.0, 1.2, 1.4, 1.6, 1.8, 2.0});
        SetExtruderColors({"#FFFFFF", "#000000", "#FF0000"});
        SetModeAndOnlyExtruder(true, 1, true);
    }

    void load(const std::vector<Item>& codes) { SetTicksValues({CustomGCode::MultiAsSingle, codes}); }
};

Item pause(double z) { return {z, CustomGCode::PausePrint, 1, "", ""}; }
Item custom(double z, const std::string& gcode) { return {z, CustomGCode::Custom, 1, "", gcode}; }
Item filament(double z, int extruder)
{
    return {z, CustomGCode::ToolChange, extruder, std::vector<std::string>{"#FFFFFF", "#000000", "#FF0000"}[extruder - 1], ""};
}
Item inside(Item code)
{
    code.position = CustomGCode::LayerPosition{12.5, 1., 2.};
    return code;
}
TickCode tick_code(int tick, const Item& item) { return {tick, item.type, item.extruder, item.color, item.extra}; }

} // namespace

TEST_CASE("The layer slider hands back the codes it was given", "[LayerSlider]")
{
    const auto on_layer_5 = GENERATE(std::vector<Item>{}, std::vector<Item>{pause(1.0)}, std::vector<Item>{filament(1.0, 2)},
                                     std::vector<Item>{pause(1.0), filament(1.0, 2)}, std::vector<Item>{filament(1.0, 2), pause(1.0)},
                                     std::vector<Item>{filament(1.0, 2), filament(1.0, 3)}, std::vector<Item>{filament(1.0, 3), filament(1.0, 2)},
                                     std::vector<Item>{custom(1.0, "M117 A"), pause(1.0), filament(1.0, 2)},
                                     std::vector<Item>{pause(1.0), filament(1.0, 2), inside(pause(1.0))});
    std::vector<Item> codes{filament(0.4, 3)};
    codes.insert(codes.end(), on_layer_5.begin(), on_layer_5.end());
    codes.push_back(custom(2.0, "M117 Top"));

    LayerSlider slider;
    slider.load(codes);
    CHECK(slider.GetTicksValues().gcodes == codes);
    CHECK(slider.GetTicksValues().mode == CustomGCode::MultiAsSingle);
    // Loading alone changes nothing on the plate.
    CHECK_FALSE(slider.is_need_post_tick_event());
}

TEST_CASE("An edit on one layer leaves two codes on another layer alone", "[LayerSlider]")
{
    const auto  codes = GENERATE(std::vector<Item>{pause(1.0), filament(1.0, 2)}, std::vector<Item>{filament(1.0, 2), pause(1.0)});
    LayerSlider slider;
    slider.load(codes);

    REQUIRE(slider.add_code_as_tick(CustomGCode::PausePrint, -1, 1));
    CHECK(slider.GetTicksValues().gcodes == std::vector<Item>{pause(0.4), codes[0], codes[1]});
    slider.delete_tick(tick_code(1, pause(0.4)));
    CHECK(slider.GetTicksValues().gcodes == codes);
}

TEST_CASE("Deleting one of two codes on a layer keeps the other", "[LayerSlider]")
{
    const auto codes   = GENERATE(std::vector<Item>{pause(1.0), filament(1.0, 2)}, std::vector<Item>{filament(1.0, 2), filament(1.0, 3)});
    const int  deleted = GENERATE(0, 1);
    LayerSlider slider;
    slider.load(codes);

    slider.delete_tick(tick_code(4, codes[deleted]));
    CHECK(slider.GetTicksValues().gcodes == std::vector<Item>{codes[1 - deleted]});
    // The plater decides on this type whether the slice is out of date.
    CHECK(slider.get_post_tick_event_type() == codes[deleted].type);
}

TEST_CASE("Changing the filament on a layer switches its filament change in place", "[LayerSlider]")
{
    LayerSlider slider;
    SECTION("after a pause")
    {
        slider.load({pause(1.0), filament(1.0, 2)});
        REQUIRE(slider.add_code_as_tick(CustomGCode::ToolChange, 3, 4));
        CHECK(slider.GetTicksValues().gcodes == std::vector<Item>{pause(1.0), filament(1.0, 3)});
    }
    SECTION("before a pause")
    {
        slider.load({filament(1.0, 2), pause(1.0)});
        REQUIRE(slider.add_code_as_tick(CustomGCode::ToolChange, 3, 4));
        CHECK(slider.GetTicksValues().gcodes == std::vector<Item>{filament(1.0, 3), pause(1.0)});
    }
    SECTION("the last of two, which is the one that prints")
    {
        slider.load({filament(1.0, 2), filament(1.0, 3), pause(1.0)});
        REQUIRE(slider.add_code_as_tick(CustomGCode::ToolChange, 1, 4));
        CHECK(slider.GetTicksValues().gcodes == std::vector<Item>{filament(1.0, 2), filament(1.0, 1), pause(1.0)});
    }
    SECTION("and leaves a pause without one in place")
    {
        slider.load({pause(1.0)});
        REQUIRE(slider.add_code_as_tick(CustomGCode::ToolChange, 3, 4));
        CHECK(slider.GetTicksValues().gcodes == std::vector<Item>{pause(1.0), filament(1.0, 3)});
    }
}

TEST_CASE("New custom G-code on a layer replaces only its custom G-code", "[LayerSlider]")
{
    LayerSlider slider;
    slider.load({custom(1.0, "M117 A"), filament(1.0, 2)});
    slider.add_custom_gcode("M117 B", 4);
    CHECK(slider.GetTicksValues().gcodes == std::vector<Item>{custom(1.0, "M117 B"), filament(1.0, 2)});
}

TEST_CASE("Codes that a larger layer height brings to one layer all stay", "[LayerSlider]")
{
    LayerSlider slider;
    slider.SetSliderValues({0.4, 0.8, 1.2, 1.6, 2.0});
    slider.SetSelectionSpan(0, 4);
    slider.SetMaxValue(4);
    // Layers 5 and 6 of 0.2 mm are both in the layer from 0.8 to 1.2 mm.
    slider.load({pause(1.0), filament(1.2, 2)});
    CHECK(slider.GetTicksValues().gcodes == std::vector<Item>{pause(1.2), filament(1.2, 2)});
}
