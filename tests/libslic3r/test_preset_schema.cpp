#include <catch2/catch_test_macros.hpp>

#include <string>

#include <nlohmann/json.hpp>

#include "libslic3r/PresetSchema.hpp"

using namespace Slic3r;
using nlohmann::json;

TEST_CASE("The preset schema lists each kind of preset with its own settings", "[PresetSchema]")
{
    const json schema = json::parse(preset_json_schema());
    const json& defs  = schema.at("$defs");

    CHECK(defs.at("process").at("properties").contains("layer_height"));
    CHECK_FALSE(defs.at("process").at("properties").contains("nozzle_temperature"));
    CHECK(defs.at("filament").at("properties").contains("nozzle_temperature"));
    CHECK(defs.at("machine").at("properties").contains("nozzle_diameter"));
}

TEST_CASE("The preset schema gives an enum setting its stored values and their names", "[PresetSchema]")
{
    const json schema  = json::parse(preset_json_schema());
    const json& values = schema.at("$defs").at("process").at("properties").at("ironing_type").at("anyOf").at(0).at("anyOf");

    bool found = false;
    for (const json& value : values)
        if (value.at("const") == "top") {
            found = true;
            CHECK(value.at("title") == "All top surfaces");
        }
    CHECK(found);
}

TEST_CASE("The preset schema stores a value as text and a per-extruder setting as a list", "[PresetSchema]")
{
    const json schema = json::parse(preset_json_schema());
    const json& defs  = schema.at("$defs");

    CHECK(defs.at("process").at("properties").at("layer_height").at("anyOf").at(0).at("type") == "string");
    const json& nozzle_diameter = defs.at("machine").at("properties").at("nozzle_diameter");
    CHECK(nozzle_diameter.at("type") == json::array({"array", "string"}));
    CHECK(nozzle_diameter.at("items").at("type") == "string");
}

TEST_CASE("The preset schema takes a value an older version wrote as deprecated", "[PresetSchema]")
{
    const json schema  = json::parse(preset_json_schema());
    const json& values = schema.at("$defs").at("process").at("properties").at("ironing_pattern").at("anyOf").at(0).at("anyOf");

    bool found = false;
    for (const json& value : values)
        if (value.at("const") == "zig-zag") {
            found = true;
            CHECK(value.at("deprecated") == true);
        }
    CHECK(found);
}
