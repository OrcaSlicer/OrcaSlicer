#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <vector>

#include <slic3r/Utils/MoonrakerOpcp.hpp>

using namespace Slic3r::MoonrakerOpcp;
using nlohmann::json;

TEST_CASE("Tools are numbered without gaps and keep Klipper's names", "[MoonrakerOpcp]")
{
    const PrinterConfig config = read_config(json::object(), {"extruder10", "extruder", "extruder4", "extruder_stepper x"});

    REQUIRE(config.tools.size() == 3);
    CHECK(config.tools[0].extruder == "extruder");
    CHECK(config.tools[1].extruder == "extruder4");
    CHECK(config.tools[2].extruder == "extruder10");
    CHECK(config.tools[0].number == 0);
    CHECK(config.tools[1].number == 4);
    CHECK(config.tools[2].number == 10);
    CHECK(opcp_tool(config, 4) == 1);
    CHECK(opcp_tool(config, 2) == -1);
}

TEST_CASE("The limits come from the printer's config", "[MoonrakerOpcp]")
{
    SECTION("numbers")
    {
        const json settings = {{"extruder", {{"nozzle_diameter", 0.4}, {"max_temp", 270}, {"max_extrude_only_distance", 101.5}}},
                               {"heater_bed", {{"max_temp", 120}}}};
        const PrinterConfig config = read_config(settings, {"extruder", "heater_bed"});
        REQUIRE(config.tools.size() == 1);
        CHECK(config.tools[0].nozzle_diameter == 0.4f);
        CHECK(config.tools[0].max_temp == 270);
        CHECK(config.tools[0].max_extrude_only_distance == 101.5f);
        CHECK(config.bed_max_temp == 120);
    }
    SECTION("the text of a raw config, under the owner's spelling")
    {
        const json settings = {{"Extruder", {{"nozzle_diameter", "0.4"}, {"max_temp", "270"}}}, {"heater_bed", {{"max_temp", "120.0"}}}};
        const std::set<std::string> objects = GENERATE(std::set<std::string>{"extruder"}, std::set<std::string>{});
        const PrinterConfig         config  = read_config(settings, objects);
        REQUIRE(config.tools.size() == 1);
        CHECK(config.tools[0].nozzle_diameter == 0.4f);
        CHECK(config.tools[0].max_temp == 270);
        CHECK(config.bed_max_temp == 120);
    }
    SECTION("a missing section or a value that is none")
    {
        const json settings = GENERATE(json(json::object()), json(nullptr),
                                       json({{"extruder", {{"nozzle_diameter", nullptr}, {"max_temp", "hot"}, {"max_extrude_only_distance", true}}},
                                             {"heater_bed", 120}}),
                                       json({{"extruder", {{"nozzle_diameter", "0,4"}, {"max_temp", 1e300}, {"max_extrude_only_distance", json::array()}}}}));
        CAPTURE(settings.dump());
        const PrinterConfig config = read_config(settings, {"extruder"});
        REQUIRE(config.tools.size() == 1);
        CHECK_FALSE(config.tools[0].nozzle_diameter);
        CHECK_FALSE(config.tools[0].max_temp);
        CHECK(config.tools[0].max_extrude_only_distance == 50.f);
        CHECK_FALSE(config.bed_max_temp);
    }
}

TEST_CASE("Fans are found by their usual names", "[MoonrakerOpcp]")
{
    struct Row {
        const char*              printer;
        std::set<std::string>    objects;
        std::vector<std::string> part;
        std::string              aux;
        std::string              chamber;
        bool                     has_m106;
    };
    const Row row = GENERATE(
        Row{"one fan", {"extruder", "fan"}, {"fan"}, "", "", true},
        Row{"Snapmaker", {"extruder", "extruder1", "fan", "fan_generic e1_fan"}, {"fan", "fan_generic e1_fan"}, "", "", true},
        Row{"Qidi",
            {"extruder", "fan_generic cooling_fan", "fan_generic auxiliary_cooling_fan", "fan_generic auxiliary_cooling_fan2",
             "fan_generic chamber_circulation_fan", "gcode_macro M106"},
            {"fan_generic cooling_fan"}, "fan_generic auxiliary_cooling_fan", "fan_generic chamber_circulation_fan", true},
        Row{"Creality", {"extruder", "output_pin fan0", "output_pin fan1", "output_pin fan2"}, {"output_pin fan0"},
            "output_pin fan2", "output_pin fan1", false},
        Row{"Sovol", {"extruder", "fan_generic fan0", "fan_generic fan1", "fan_generic fan2", "fan_generic fan3"}, {""}, "", "", false},
        Row{"self-driven fans", {"extruder", "heater_fan aux_fan", "temperature_fan chamber_fan", "controller_fan part_fan"}, {""}, "", "", false},
        Row{"other spelling", {"extruder", "fan_generic Aux-Fan"}, {""}, "fan_generic Aux-Fan", "", false},
        Row{"tool markers", {"extruder", "extruder1", "extruder11", "fan_generic T0_PartCoolingFan", "fan_generic part-fan-t1",
             "fan_generic t11_cooling_fan"},
            {"fan_generic T0_PartCoolingFan", "fan_generic part-fan-t1", "fan_generic t11_cooling_fan"}, "", "", false},
        Row{"a marked fan beats the shared one", {"extruder", "extruder1", "fan", "fan_generic Part_Fan_T1"},
            {"fan", "fan_generic Part_Fan_T1"}, "", "", true});
    CAPTURE(row.printer);

    const PrinterConfig config = read_config(json::object(), row.objects);
    std::vector<std::string> part;
    for (const Tool& tool : config.tools)
        part.push_back(tool.part_fan);
    CHECK(part == row.part);
    CHECK(config.aux_fan == row.aux);
    CHECK(config.chamber_fan == row.chamber);
    CHECK(config.has_m106 == row.has_m106);
}

TEST_CASE("An output pin keeps its scale", "[MoonrakerOpcp]")
{
    const json settings = {{"output_pin fan0", {{"scale", 255.0}}}, {"output_pin led", json::object()}, {"output_pin fan2", {{"scale", "255"}}}};
    const PrinterConfig config = read_config(settings, {"output_pin fan0", "output_pin LED", "output_pin fan2"});
    CHECK(config.pin_scale == std::map<std::string, float>{{"output_pin fan0", 255.f}, {"output_pin LED", 1.f}, {"output_pin fan2", 255.f}});
}

TEST_CASE("The chamber's heater and sensor", "[MoonrakerOpcp]")
{
    SECTION("Creality K2 Pro")
    {
        const PrinterConfig config = read_config({{"heater_generic chamber_heater", {{"max_temp", 80.0}}}},
                                                 {"heater_generic chamber_heater", "heater_fan chamber_fan", "temperature_fan chamber_fan",
                                                  "temperature_sensor chamber_temp"});
        CHECK(config.chamber_heater == "heater_generic chamber_heater");
        CHECK(config.chamber_sensor == "temperature_sensor chamber_temp");
        CHECK(config.chamber_max_temp == 80);
    }
    SECTION("Snapmaker U1")
    {
        const PrinterConfig config = read_config(json::object(), {"temperature_sensor cavity", "fan_generic cavity_fan"});
        CHECK(config.chamber_heater.empty());
        CHECK(config.chamber_sensor == "temperature_sensor cavity");
        CHECK_FALSE(config.chamber_max_temp);
    }
    SECTION("only a temperature fan")
    {
        const PrinterConfig config = read_config(json::object(), {"temperature_fan chamber_fan"});
        CHECK(config.chamber_heater.empty());
        CHECK(config.chamber_sensor == "temperature_fan chamber_fan");
    }
    SECTION("only a heater, under the owner's spelling")
    {
        const PrinterConfig config = read_config({{"heater_generic chamber", {{"max_temp", "65"}}}}, {"heater_generic Chamber"});
        CHECK(config.chamber_heater == "heater_generic Chamber");
        CHECK(config.chamber_sensor == "heater_generic Chamber");
        CHECK(config.chamber_max_temp == 65);
    }
    SECTION("Qidi's thermistor that protects the heater")
    {
        const PrinterConfig config = read_config(json::object(), {"heater_generic chamber", "temperature_sensor Chamber_Thermal_Protection_Sensor"});
        CHECK(config.chamber_heater == "heater_generic chamber");
        CHECK(config.chamber_sensor == "heater_generic chamber");
        CHECK(read_config(json::object(), {"temperature_sensor Chamber_Thermal_Protection_Sensor"}).chamber_sensor.empty());
    }
    SECTION("SET_CTT")
    {
        CHECK_FALSE(read_config(json::object(), {"gcode_macro M106"}).has_set_ctt);
        CHECK(read_config(json::object(), {"gcode_macro SET_CTT"}).has_set_ctt);
        CHECK(read_config({{"gcode_macro set_ctt", json::object()}}, {}).has_set_ctt);
        const char* section = GENERATE("heater_air", "heater_feng chamber", "set_ctt");
        CHECK(read_config({{section, json::object()}}, {}).has_set_ctt);
    }
}
