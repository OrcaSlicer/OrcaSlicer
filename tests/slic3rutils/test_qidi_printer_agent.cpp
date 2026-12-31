#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"

#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/Utils/QidiPrinterAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

using namespace Slic3r;

// ams_mapping2 entries as the print dialog writes them
static const std::string no_choice     = R"({"ams_id": 255, "slot_id": 255})";
static const std::string external_main = R"({"ams_id": 255, "slot_id": 0})";

static std::string box_slot(int box, int slot) { return R"({"ams_id": )" + std::to_string(box) + R"(, "slot_id": )" + std::to_string(slot) + "}"; }

// A Box slot as ams_mapping numbers it
static std::string key(int box, int slot) { return std::to_string(opcp_slot_key(box, slot)); }

TEST_CASE("A filament mapped to a Box slot turns the Box on and saves that slot in its tool variable", "[QidiPrinterAgent]")
{
    // Filament 2 is mapped to Box 2, slot 1, the firmware's slot5; filaments 0 and 1 have no slot.
    // SAVE_VARIABLE reads VALUE as a Python literal, so the slot name needs its own quotes.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1, " + key(1, 1) + "]", "[" + no_choice + ", " + no_choice + ", " + box_slot(1, 1) + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t2 VALUE=\"'slot5'\"");
}

TEST_CASE("Each mapped filament gets its own tool variable line", "[QidiPrinterAgent]")
{
    CHECK(QidiPrinterAgent::build_tool_slot_script("[" + key(0, 3) + ", -1, " + key(0, 0) + "]", "[" + box_slot(0, 3) + ", " + no_choice + ", " + box_slot(0, 0) + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t0 VALUE=\"'slot3'\"\n"
          "SAVE_VARIABLE VARIABLE=value_t2 VALUE=\"'slot0'\"");
}

TEST_CASE("The last slot of the fourth Box is the firmware's slot15", "[QidiPrinterAgent]")
{
    CHECK(QidiPrinterAgent::build_tool_slot_script("[" + key(3, 3) + "]", "") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t0 VALUE=\"'slot15'\"");
}

TEST_CASE("Filaments on the external spool turn the Box off and save no tool variable", "[QidiPrinterAgent]")
{
    // The print dialog writes -1 in ams_mapping for the external spool and marks it in ams_mapping2.
    // A printer without a Box offers only the external spool, so the dialog maps every filament there.
    const int ams_id = GENERATE(255, 254); // main and deputy external spool
    CAPTURE(ams_id);
    const std::string external = R"({"ams_id": )" + std::to_string(ams_id) + R"(, "slot_id": 0})";

    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1]", "[" + external + ", " + external + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
}

TEST_CASE("A mapping with both Box slots and the external spool turns the Box off and keeps the Box slots", "[QidiPrinterAgent]")
{
    // Filament 0 is on the external spool and filament 1 on slot 2.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, " + key(0, 2) + "]", "[" + external_main + ", " + box_slot(0, 2) + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=0\n"
          "SAVE_VARIABLE VARIABLE=value_t1 VALUE=\"'slot2'\"");
}

TEST_CASE("An external spool tray id in the slot mapping turns the Box off", "[QidiPrinterAgent]")
{
    // Calibration prints put the external spool's tray id in ams_mapping itself.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[255]", "[" + external_main + "]") == "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
    CHECK(QidiPrinterAgent::build_tool_slot_script("[254]", "") == "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
}

TEST_CASE("A mapping without a usable Box slot or the external spool saves nothing", "[QidiPrinterAgent]")
{
    const std::string mapping = GENERATE(as<std::string>{},
                                         "",           // empty mapping
                                         "[]",         // no filaments
                                         "[-1, -1]",   // no filament has a slot
                                         "[" + key(4, 0) + "]", // a fifth Box, past the firmware's slot15
                                         "[" + key(0, 4) + "]", // a Box has four slots
                                         "[\"slot1\"]", // not a slot index
                                         "{\"0\": 1}", // not an array
                                         "[1,");       // not valid JSON
    CAPTURE(mapping);
    CHECK(QidiPrinterAgent::build_tool_slot_script(mapping, "").empty());
}

TEST_CASE("A filament with no choice in ams_mapping2 is not taken for the external spool", "[QidiPrinterAgent]")
{
    const std::string mapping2 = GENERATE(as<std::string>{},
                                          "[" + no_choice + ", " + no_choice + "]", // no filament was mapped
                                          "[" + box_slot(0, 1) + "]",               // a Box slot the dialog then dropped
                                          R"([{"ams_id": "255", "slot_id": 0}])",   // not a number
                                          R"({"ams_id": 255, "slot_id": 0})",       // not an array
                                          "[{");                                    // not valid JSON
    CAPTURE(mapping2);
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1]", mapping2).empty());
}

TEST_CASE("The external spool is not read from a mapping that is not an array", "[QidiPrinterAgent]")
{
    CHECK(QidiPrinterAgent::build_tool_slot_script("", "[" + external_main + "]").empty());
}

TEST_CASE("Filaments past the firmware's last tool variable are skipped", "[QidiPrinterAgent]")
{
    // The firmware has value_t0 to value_t15: filament 15 maps to slot 1, filament 16 to Box 2.
    std::string mapping = "[";
    for (int filament = 0; filament < 15; ++filament)
        mapping += "-1, ";
    mapping += key(0, 1) + ", " + key(1, 0) + "]";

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

TEST_CASE("Qidi slot response rejects null variables without throwing", "[QidiPrinterAgent]")
{
    const std::string response = R"({
        "result": {
            "status": {
                "save_variables": {
                    "variables": null
                }
            }
        }
    })";
    nlohmann::json status;
    nlohmann::json variables;
    std::string    error;
    bool           parsed = true;

    REQUIRE_NOTHROW(parsed = QidiPrinterAgent::parse_slot_response(response, status, variables, error));
    CHECK_FALSE(parsed);
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("variables"));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("object"));
}

TEST_CASE("Qidi slot response rejects missing and non-object fields without throwing", "[QidiPrinterAgent]")
{
    const std::string response = GENERATE(as<std::string>{},
                                          R"({})",                                                // missing result
                                          R"({"result":null})",                                   // non-object result
                                          R"({"result":{}})",                                     // missing status
                                          R"({"result":{"status":null}})",                        // non-object status
                                          R"({"result":{"status":{}}})",                          // missing save_variables
                                          R"({"result":{"status":{"save_variables":null}}})",     // non-object save_variables
                                          R"({"result":{"status":{"save_variables":{}}}})",       // missing variables
                                          R"({"result":{"status":{"save_variables":{"variables":42}}}})", // scalar
                                          R"({"result":{"status":{"save_variables":{"variables":[]}}}})"); // array
    CAPTURE(response);

    nlohmann::json status;
    nlohmann::json variables;
    std::string    error;
    bool           parsed = true;

    REQUIRE_NOTHROW(parsed = QidiPrinterAgent::parse_slot_response(response, status, variables, error));
    CHECK_FALSE(parsed);
}

TEST_CASE("Qidi slot response exposes valid status and variables", "[QidiPrinterAgent]")
{
    const std::string response = R"({
        "result": {
            "status": {
                "save_variables": {
                    "variables": {
                        "box_count": 2,
                        "color_slot0": 3
                    }
                },
                "box_stepper slot0": {
                    "runout_button": 0
                }
            }
        }
    })";
    nlohmann::json status;
    nlohmann::json variables;
    std::string    error;
    bool           parsed = false;

    REQUIRE_NOTHROW(parsed = QidiPrinterAgent::parse_slot_response(response, status, variables, error));
    REQUIRE(parsed);
    CHECK(status.is_object());
    CHECK(variables.is_object());
    CHECK(variables.at("box_count") == 2);
    CHECK(status.contains("box_stepper slot0"));
}

TEST_CASE("Qidi slot response rejects invalid JSON", "[QidiPrinterAgent]")
{
    nlohmann::json status;
    nlohmann::json variables;
    std::string    error;
    bool           parsed = true;

    REQUIRE_NOTHROW(parsed = QidiPrinterAgent::parse_slot_response("{not json", status, variables, error));
    CHECK_FALSE(parsed);
    CHECK(error == "Invalid JSON response");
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

namespace {

struct FilamentSpec
{
    const char* name;
    const char* filament_id;
    const char* filament_type;
};

// A standalone collection of visible, compatible system base filament presets
struct FilamentPresets : public PresetCollection
{
    explicit FilamentPresets(const std::vector<FilamentSpec>& specs)
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(), static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()))
    {
        for (const FilamentSpec& spec : specs) {
            DynamicPrintConfig config(default_preset().config);
            config.option<ConfigOptionStrings>("filament_type", true)->values = {spec.filament_type};
            load_preset(std::string(), spec.name, config, /*select=*/false);
        }
        // A second pass, as load_preset() keeps the presets sorted and moves earlier ones
        for (const FilamentSpec& spec : specs) {
            Preset* preset        = find_preset(spec.name);
            preset->filament_id   = spec.filament_id;
            preset->is_system     = true;
            preset->is_default    = false;
            preset->is_visible    = true;
            preset->is_compatible = true;
        }
    }
};

} // namespace

TEST_CASE("A spool's carbon-fiber type picks a carbon-fiber preset over one of its plain material", "[QidiPrinterAgent]")
{
    // normalize_filament_type turns "PETG-CF" into "PETG" and "PA-CF" into "PA"
    const auto [plain, carbon_fiber] = GENERATE(table<const char*, const char*>({{"PETG", "PETG-CF"}, {"PA", "PA-CF"}}));
    const FilamentPresets filaments({{"Plain", "PLAIN", plain}, {"Carbon fiber", "CARBON-FIBER", carbon_fiber}});
    CHECK(QidiPrinterAgent::find_filament_id(filaments, "", carbon_fiber, plain, "") == "CARBON-FIBER");
}

TEST_CASE("A spool type with no preset of its own picks a preset of its normalized type", "[QidiPrinterAgent]")
{
    const FilamentPresets filaments({{"Plain", "PLAIN", "PETG"}});
    CHECK(QidiPrinterAgent::find_filament_id(filaments, "", "PETG-HF", "PETG", "") == "PLAIN");
}
