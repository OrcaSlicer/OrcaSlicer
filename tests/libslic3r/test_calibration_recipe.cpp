#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/CalibrationRecipe.hpp"

using namespace Slic3r;

namespace {

CalibrationRecipe make_recipe()
{
    CalibrationRecipe recipe;
    recipe.provider       = "org.orcaslicer.builtin";
    recipe.calibration_id = "pressure_advance.pattern";

    recipe.context.printer_preset  = "Bambu Lab X1 Carbon 0.4 nozzle";
    recipe.context.process_preset  = "0.20mm Standard @BBL X1C";
    recipe.context.filament_preset = "Bambu PLA Basic @BBL X1C";
    recipe.context.filament_index  = 0;
    recipe.context.extruder_index  = 1;
    recipe.context.extensions.emplace("nozzle_diameter", 0.4);

    recipe.parameters = nlohmann::json::parse(R"({
        "mode": "pattern",
        "start": 0.0,
        "end": 0.08,
        "step": 0.004,
        "print_numbers": true,
        "accelerations": [500, 1000, 2000],
        "custom": {"nested": [1, "two", false, null]}
    })");

    CalibrationRecipeObjectRole pattern;
    pattern.role        = "pattern";
    pattern.name        = "PA Pattern";
    pattern.fingerprint = "sha256:0123456789abcdef";
    pattern.extensions.emplace("generated_by", "unit-test");

    CalibrationRecipeObjectRole numbers;
    numbers.role        = "numbers";
    numbers.name        = "PA Numbers";
    numbers.fingerprint = "sha256:fedcba9876543210";

    recipe.objects.emplace_back(std::move(pattern));
    recipe.objects.emplace_back(std::move(numbers));
    recipe.extensions.emplace("written_by", "unit-test");
    return recipe;
}

std::string serialized_recipe()
{
    const CalibrationRecipeSerializeResult result = serialize_calibration_recipe(make_recipe());
    REQUIRE(result.ok());
    return result.json;
}

} // namespace

TEST_CASE("Calibration recipe round-trips through JSON", "[CalibrationRecipe]")
{
    const CalibrationRecipe original = make_recipe();

    const CalibrationRecipeSerializeResult serialized = serialize_calibration_recipe(original);
    REQUIRE(serialized.ok());
    CHECK_FALSE(serialized.json.empty());

    // version is explicit in the document, not implied by the absence of a field.
    const nlohmann::json document = nlohmann::json::parse(serialized.json);
    CHECK(document.at("version") == 1);
    CHECK(document.at("provider") == original.provider);
    CHECK(document.at("calibration_id") == original.calibration_id);

    const CalibrationRecipeParseResult parsed = parse_calibration_recipe(serialized.json);
    REQUIRE(parsed.ok());
    CHECK(parsed.recipe.version == calibration_recipe_version);
    CHECK(parsed.recipe.provider == original.provider);
    CHECK(parsed.recipe.calibration_id == original.calibration_id);

    CHECK(parsed.recipe.context.printer_preset == original.context.printer_preset);
    CHECK(parsed.recipe.context.process_preset == original.context.process_preset);
    CHECK(parsed.recipe.context.filament_preset == original.context.filament_preset);
    CHECK(parsed.recipe.context.filament_index == original.context.filament_index);
    CHECK(parsed.recipe.context.extruder_index == original.context.extruder_index);
    CHECK(parsed.recipe.context.extensions == original.context.extensions);
    CHECK(parsed.recipe.parameters == original.parameters);

    REQUIRE(parsed.recipe.objects.size() == original.objects.size());
    for (std::size_t i = 0; i < original.objects.size(); ++i) {
        CHECK(parsed.recipe.objects[i].role == original.objects[i].role);
        CHECK(parsed.recipe.objects[i].name == original.objects[i].name);
        CHECK(parsed.recipe.objects[i].fingerprint == original.objects[i].fingerprint);
        CHECK(parsed.recipe.objects[i].extensions == original.objects[i].extensions);
    }
    CHECK(parsed.recipe.extensions == original.extensions);
}

TEST_CASE("Parsing a calibration recipe leaves the source document untouched", "[CalibrationRecipe]")
{
    std::string source       = serialized_recipe();
    const std::string before = source;

    const CalibrationRecipeParseResult parsed = parse_calibration_recipe(source);
    REQUIRE(parsed.ok());
    CHECK(source == before);
}

TEST_CASE("An unknown calibration recipe version is reported as unsupported", "[CalibrationRecipe]")
{
    const nlohmann::json base = nlohmann::json::parse(serialized_recipe());
    const int version         = GENERATE(-1, 0, 2, 999);

    nlohmann::json document = base;
    document["version"]     = version;

    const CalibrationRecipeParseResult parsed = parse_calibration_recipe(document.dump());
    INFO("version " << version);
    CHECK(parsed.status == CalibrationRecipeStatus::UnsupportedVersion);
    CHECK_FALSE(parsed.ok());
    CHECK_FALSE(parsed.error.empty());
}

TEST_CASE("A huge version is unsupported rather than malformed", "[CalibrationRecipe]")
{
    nlohmann::json document = nlohmann::json::parse(serialized_recipe());
    document["version"]     = std::numeric_limits<unsigned long long>::max();

    const CalibrationRecipeParseResult parsed = parse_calibration_recipe(document.dump());
    CHECK(parsed.status == CalibrationRecipeStatus::UnsupportedVersion);
}

TEST_CASE("An unknown calibration provider parses without being resolved", "[CalibrationRecipe]")
{
    CalibrationRecipe recipe = make_recipe();
    recipe.provider          = "com.example.third-party";

    const CalibrationRecipeSerializeResult serialized = serialize_calibration_recipe(recipe);
    REQUIRE(serialized.ok());
    const CalibrationRecipeParseResult parsed = parse_calibration_recipe(serialized.json);
    REQUIRE(parsed.ok());
    CHECK(parsed.recipe.provider == "com.example.third-party");
}

TEST_CASE("Malformed calibration recipe documents are rejected", "[CalibrationRecipe]")
{
    const std::string text = GENERATE(std::string(), std::string("{"), std::string("[]"), std::string("null"), std::string("not json"),
                                      std::string("{\"version\":1},"));
    const CalibrationRecipeParseResult parsed = parse_calibration_recipe(text);
    CHECK(parsed.status == CalibrationRecipeStatus::Malformed);
    CHECK_FALSE(parsed.error.empty());
}

TEST_CASE("A calibration recipe over the document bounds is rejected", "[CalibrationRecipe]")
{
    SECTION("more bytes than the document limit")
    {
        const std::string text(calibration_recipe_max_bytes + 1, ' ');
        const CalibrationRecipeParseResult parsed = parse_calibration_recipe(text);
        CHECK(parsed.status == CalibrationRecipeStatus::Malformed);
    }

    SECTION("nested deeper than the JSON depth limit")
    {
        const std::size_t depth = calibration_recipe_max_json_depth + 8;
        const std::string text  = std::string(R"({"version":1,"parameters":)") + std::string(depth, '[') + std::string(depth, ']') + "}";
        const CalibrationRecipeParseResult parsed = parse_calibration_recipe(text);
        CHECK(parsed.status == CalibrationRecipeStatus::Malformed);
    }

    SECTION("invalid UTF-8 in a string")
    {
        std::string text = R"({"version":1,"provider":")";
        text.push_back(static_cast<char>(0xFF));
        text += R"(","calibration_id":"c"})";
        const CalibrationRecipeParseResult parsed = parse_calibration_recipe(text);
        CHECK(parsed.status == CalibrationRecipeStatus::Malformed);
    }

    SECTION("a non-finite number in the parameters")
    {
        const CalibrationRecipeParseResult parsed = parse_calibration_recipe(
            R"({"version":1,"provider":"p","calibration_id":"c",)"
            R"("context":{"printer_preset":"","process_preset":"","filament_preset":"",)"
            R"("filament_index":0,"extruder_index":0},)"
            R"("parameters":{"value":NaN},"objects":[]})");
        CHECK(parsed.status == CalibrationRecipeStatus::Malformed);
    }

    SECTION("a field longer than its bound")
    {
        nlohmann::json document                   = nlohmann::json::parse(serialized_recipe());
        document["provider"]                      = std::string(calibration_recipe_max_provider_length + 1, 'p');
        const CalibrationRecipeParseResult parsed = parse_calibration_recipe(document.dump());
        CHECK(parsed.status == CalibrationRecipeStatus::Invalid);
    }
}

TEST_CASE("Calibration recipe fields of the wrong type are rejected", "[CalibrationRecipe]")
{
    struct Case
    {
        std::string description;
        std::function<void(nlohmann::json&)> mutate;
    };

    const std::vector<Case> cases = {
        {"version is a string", [](nlohmann::json& document) { document["version"] = "1"; }},
        {"version is missing", [](nlohmann::json& document) { document.erase("version"); }},
        {"provider is missing", [](nlohmann::json& document) { document.erase("provider"); }},
        {"provider is a number", [](nlohmann::json& document) { document["provider"] = 7; }},
        {"provider is empty", [](nlohmann::json& document) { document["provider"] = ""; }},
        {"calibration_id is empty", [](nlohmann::json& document) { document["calibration_id"] = ""; }},
        {"context is an array", [](nlohmann::json& document) { document["context"] = nlohmann::json::array(); }},
        {"filament preset is a number", [](nlohmann::json& document) { document["context"]["filament_preset"] = 3; }},
        {"filament index is a string", [](nlohmann::json& document) { document["context"]["filament_index"] = "0"; }},
        {"extruder index is negative", [](nlohmann::json& document) { document["context"]["extruder_index"] = -1; }},
        {"filament index is out of range",
         [](nlohmann::json& document) { document["context"]["filament_index"] = calibration_recipe_max_slot_index + 1; }},
        {"parameters is an array", [](nlohmann::json& document) { document["parameters"] = nlohmann::json::array(); }},
        {"objects is an object", [](nlohmann::json& document) { document["objects"] = nlohmann::json::object(); }},
        {"object is missing a fingerprint", [](nlohmann::json& document) { document["objects"][0].erase("fingerprint"); }},
        {"object fingerprint is a number", [](nlohmann::json& document) { document["objects"][0]["fingerprint"] = 1; }},
        {"object role is empty", [](nlohmann::json& document) { document["objects"][0]["role"] = ""; }},
        {"object name is missing", [](nlohmann::json& document) { document["objects"][0].erase("name"); }},
    };

    const Case test_case = GENERATE_REF(Catch::Generators::from_range(cases));

    nlohmann::json document = nlohmann::json::parse(serialized_recipe());
    test_case.mutate(document);

    const CalibrationRecipeParseResult parsed = parse_calibration_recipe(document.dump());
    INFO(test_case.description);
    CHECK(parsed.status == CalibrationRecipeStatus::Invalid);
    CHECK_FALSE(parsed.error.empty());
}

TEST_CASE("Object roles keep role, name and fingerprint as data", "[CalibrationRecipe]")
{
    CalibrationRecipe recipe = make_recipe();
    // Two objects with the same role but different names and fingerprints. The recipe keeps both:
    // object identity is not resolved by role or by name.
    recipe.objects[1].role        = recipe.objects[0].role;
    recipe.objects[1].name        = "PA Numbers Renamed";
    recipe.objects[1].fingerprint = "sha256:aaaabbbbccccdddd";

    const CalibrationRecipeSerializeResult serialized = serialize_calibration_recipe(recipe);
    REQUIRE(serialized.ok());
    const CalibrationRecipeParseResult parsed = parse_calibration_recipe(serialized.json);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.recipe.objects.size() == 2);
    CHECK(parsed.recipe.objects[0].role == "pattern");
    CHECK(parsed.recipe.objects[1].role == "pattern");
    CHECK(parsed.recipe.objects[0].name == "PA Pattern");
    CHECK(parsed.recipe.objects[1].name == "PA Numbers Renamed");
    CHECK(parsed.recipe.objects[0].fingerprint == "sha256:0123456789abcdef");
    CHECK(parsed.recipe.objects[1].fingerprint == "sha256:aaaabbbbccccdddd");
    CHECK(parsed.recipe.objects[0].extensions.at("generated_by") == "unit-test");
    CHECK_FALSE(parsed.recipe.objects[0].fingerprint.empty());
}

TEST_CASE("Calibration recipe serialization rejects out-of-contract data", "[CalibrationRecipe]")
{
    struct Case
    {
        std::string description;
        CalibrationRecipeStatus expected_status;
        std::function<void(CalibrationRecipe&)> mutate;
    };

    const std::vector<Case> cases = {
        {"an unsupported version", CalibrationRecipeStatus::UnsupportedVersion,
         [](CalibrationRecipe& recipe) { recipe.version = calibration_recipe_version + 1; }},
        {"a NaN parameter", CalibrationRecipeStatus::Invalid,
         [](CalibrationRecipe& recipe) { recipe.parameters["bad"] = std::numeric_limits<double>::quiet_NaN(); }},
        {"an infinite parameter", CalibrationRecipeStatus::Invalid,
         [](CalibrationRecipe& recipe) { recipe.parameters["bad"] = std::numeric_limits<double>::infinity(); }},
        {"a provider over the length limit", CalibrationRecipeStatus::Invalid,
         [](CalibrationRecipe& recipe) { recipe.provider.assign(calibration_recipe_max_provider_length + 1, 'p'); }},
        {"an empty fingerprint", CalibrationRecipeStatus::Invalid, [](CalibrationRecipe& recipe) { recipe.objects[0].fingerprint.clear(); }},
        {"a negative filament index", CalibrationRecipeStatus::Invalid,
         [](CalibrationRecipe& recipe) { recipe.context.filament_index = -1; }},
        {"an extension that collides with a known member", CalibrationRecipeStatus::Invalid,
         [](CalibrationRecipe& recipe) { recipe.extensions.emplace("provider", "shadow"); }},
        {"too many objects", CalibrationRecipeStatus::Invalid,
         [](CalibrationRecipe& recipe) {
             CalibrationRecipeObjectRole object;
             object.role        = "role";
             object.name        = "name";
             object.fingerprint = "fingerprint";
             recipe.objects.assign(calibration_recipe_max_objects + 1, object);
         }},
    };

    const Case test_case = GENERATE_REF(Catch::Generators::from_range(cases));

    CalibrationRecipe recipe = make_recipe();
    test_case.mutate(recipe);

    const CalibrationRecipeSerializeResult result = serialize_calibration_recipe(recipe);
    INFO(test_case.description);
    CHECK(result.status == test_case.expected_status);
    CHECK_FALSE(result.ok());
    CHECK_FALSE(result.error.empty());
    CHECK(result.json.empty());
}
