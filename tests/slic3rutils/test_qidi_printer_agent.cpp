#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "slic3r/Utils/QidiPrinterAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

using namespace Slic3r;

TEST_CASE("A filament mapped to a Box slot turns the Box on and saves that slot in its tool variable", "[QidiPrinterAgent]")
{
    // Filament 2 is mapped to slot 5; filaments 0 and 1 have no slot.
    // The T<n> macros only read value_t<n> while enable_box is 1.
    // SAVE_VARIABLE reads VALUE as a Python literal, so the slot name needs its own quotes.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1, 5]", "") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t2 VALUE=\"'slot5'\"");
}

TEST_CASE("Each mapped filament gets its own tool variable line", "[QidiPrinterAgent]")
{
    const std::string info = R"([{"ams": 3}, {"ams": -1}, {"ams": 0}])";
    CHECK(QidiPrinterAgent::build_tool_slot_script("[3, -1, 0]", info) ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t0 VALUE=\"'slot3'\"\n"
          "SAVE_VARIABLE VARIABLE=value_t2 VALUE=\"'slot0'\"");
}

TEST_CASE("A filament mapped to the external spool turns the Box off", "[QidiPrinterAgent]")
{
    // The external spool is -1 in the mapping, so only the mapping info tells it from an unused filament.
    // The T<n> macros either all load from the Box or none do, so no slot is saved.
    const int external = GENERATE(255, 254);
    CAPTURE(external);
    const std::string info = R"([{"ams": 2}, {"ams": )" + std::to_string(external) + "}]";
    CHECK(QidiPrinterAgent::build_tool_slot_script("[2, -1]", info) == "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
}

TEST_CASE("A mapping without a usable Box slot saves nothing", "[QidiPrinterAgent]")
{
    const std::string mapping = GENERATE(as<std::string>{},
                                         "",           // empty mapping
                                         "[]",         // no filaments
                                         "[-1, -1]",   // no filament has a slot
                                         "[16]",       // past the firmware's slot15
                                         "[\"slot1\"]", // not a slot index
                                         "{\"0\": 1}", // not an array
                                         "[1,");       // not valid JSON
    CAPTURE(mapping);
    CHECK(QidiPrinterAgent::build_tool_slot_script(mapping, "").empty());
}

TEST_CASE("Filaments past the firmware's last tool variable are skipped", "[QidiPrinterAgent]")
{
    // The firmware has value_t0 to value_t15: filament 15 maps to slot 1, filament 16 to slot 4.
    std::string mapping = "[";
    for (int filament = 0; filament < 15; ++filament)
        mapping += "-1, ";
    mapping += "1, 4]";

    CHECK(QidiPrinterAgent::build_tool_slot_script(mapping, "") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t15 VALUE=\"'slot1'\"");
}

TEST_CASE("The print start of a 3MF names the plate to print", "[QidiPrinterAgent]")
{
    PrintParams params;
    params.plate_index = 2;

    CHECK(QidiPrinterAgent::print_start_request(params, "Cube.gcode.3mf") ==
          nlohmann::json{{"filename", "Cube.gcode.3mf"}, {"plateindex", "2"}});
    CHECK(QidiPrinterAgent::print_start_request(params, "Cube.gcode") == nlohmann::json{{"filename", "Cube.gcode"}});
}

TEST_CASE("A Box slot's filament name matches its per-printer preset", "[QidiPrinterAgent]")
{
    // The Box reports vendor and product ("QIDI" + "PETG Tough"); presets add an "@<printer> <nozzle>" suffix.
    CHECK(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough @Qidi X-Max 4 0.4 nozzle", "PETG", "QIDI PETG Tough", "PETG"));
    // The type is compared before normalize_filament_type, which turns "PETG-CF" into "PETG".
    CHECK(QidiPrinterAgent::preset_matches_slot("QIDI PETG-CF", "PETG-CF", "qidi petg-cf", "petg-cf"));
}

TEST_CASE("A Box slot's filament name does not match a different product or an empty name", "[QidiPrinterAgent]")
{
    // A shared prefix is not a match, so "QIDI PETG" must not pick "QIDI PETG Tough".
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough @Qidi X-Max 4 0.4 nozzle", "PETG", "QIDI PETG", "PETG"));
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("Generic PETG @Qidi X-Max 4 0.4 nozzle", "PETG", "QIDI PETG Tough", "PETG"));
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough", "PETG", "", "PETG"));
}

TEST_CASE("A Box slot's filament name does not match a preset for a different material", "[QidiPrinterAgent]")
{
    // The slot's name and type disagree, so the preset with that name is for another material.
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough @Qidi X-Max 4 0.4 nozzle", "PETG", "QIDI PETG Tough", "PLA"));
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough", "PETG", "QIDI PETG Tough", ""));
}

TEST_CASE("The external spool's filament is read from the controller's extra object", "[QidiPrinterAgent]")
{
    // As a Q2 on firmware that stores the external spool as slot16 reports it
    const auto status = nlohmann::json::parse(R"({"multi_color_controller": {"extra": {"identity": "external",
        "filament_info": {"filament_id": "QFB54", "filament_str": "ABS Rapido", "filament_type": "ABS",
                          "color_rgb_str": ["#060606"], "vendor_str": "QIDI", "min_temp": 240, "max_temp": 280}}}})");

    QidiPrinterAgent::ExternalSpool spool;
    REQUIRE(QidiPrinterAgent::parse_external_spool(status, spool));
    CHECK(spool.name == "QIDI ABS Rapido");
    CHECK(spool.type == "ABS");
    CHECK(spool.colors == std::vector<std::string>{"#060606"});
}

TEST_CASE("An external spool without a vendor or product keeps its type but no name", "[QidiPrinterAgent]")
{
    const auto status = nlohmann::json::parse(R"({"multi_color_controller": {"extra": {
        "filament_info": {"filament_type": "PETG", "vendor_str": "", "filament_str": "PETG Tough", "color_rgb_str": []}}}})");

    QidiPrinterAgent::ExternalSpool spool;
    REQUIRE(QidiPrinterAgent::parse_external_spool(status, spool));
    CHECK(spool.name.empty());
    CHECK(spool.type == "PETG");
    CHECK(spool.colors.empty());
}

TEST_CASE("No external spool is read when the printer reports no material for it", "[QidiPrinterAgent]")
{
    const std::string status = GENERATE(as<std::string>{},
                                        R"({})",                                                          // older firmware
                                        R"({"multi_color_controller": {"extra": {}}})",                    // no filament info
                                        R"({"multi_color_controller": {"extra": {"filament_info": []}}})", // not an object
                                        R"({"multi_color_controller": {"extra": {"filament_info": {"filament_type": " "}}}})",
                                        R"({"multi_color_controller": {"extra": {"filament_info": {"filament_type": 3}}}})");
    CAPTURE(status);

    QidiPrinterAgent::ExternalSpool spool;
    CHECK_FALSE(QidiPrinterAgent::parse_external_spool(nlohmann::json::parse(status), spool));
}
