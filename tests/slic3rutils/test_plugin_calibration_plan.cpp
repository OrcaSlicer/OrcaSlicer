#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "slic3r/GUI/PluginCalibrationPlan.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using Slic3r::GUI::PluginCalibrationPlanStatus;
using Slic3r::GUI::parse_plugin_calibration_plan;
using Slic3r::GUI::plugin_calibration_plan_max_name_length;
using Slic3r::GUI::plugin_calibration_plan_max_role_length;
using Slic3r::GUI::validate_plugin_calibration_plan;

namespace {

using json = nlohmann::json;

json point(double x, double y, double z)
{
    return json::array({x, y, z});
}

json triangle(std::uint32_t a, std::uint32_t b, std::uint32_t c)
{
    return json::array({a, b, c});
}

json tetrahedron_vertices()
{
    return json::array({point(0.0, 0.0, 0.0), point(10.0, 0.0, 0.0), point(0.0, 10.0, 0.0), point(0.0, 0.0, 10.0)});
}

json tetrahedron_triangles()
{
    return json::array({triangle(0, 2, 1), triangle(0, 1, 3), triangle(0, 3, 2), triangle(1, 2, 3)});
}

json make_object(std::string role,
                 std::string name,
                 json vertices,
                 json triangles,
                 std::optional<json> translation = std::nullopt,
                 std::optional<json> flow_ratio  = std::nullopt)
{
    json object{{"role", std::move(role)},
                {"name", std::move(name)},
                {"vertices", std::move(vertices)},
                {"triangles", std::move(triangles)}};
    if (translation)
        object["translation"] = std::move(*translation);
    if (flow_ratio)
        object["print_flow_ratio"] = std::move(*flow_ratio);
    return object;
}

json make_tetrahedron_object(std::string role, std::string name)
{
    return make_object(std::move(role), std::move(name), tetrahedron_vertices(), tetrahedron_triangles());
}

json make_plan(std::vector<json> objects)
{
    json array = json::array();
    for (json& object : objects)
        array.push_back(std::move(object));
    return json{{"objects", std::move(array)}};
}

std::string with_control_byte(char control)
{
    std::string value = "Speci";
    value.push_back(control);
    value += "men";
    return value;
}

json nested_array(std::size_t depth)
{
    json value = 0;
    for (std::size_t i = 0; i < depth; ++i) {
        json array = json::array();
        array.push_back(std::move(value));
        value = std::move(array);
    }
    return value;
}

void check_invalid(const json& document, std::string_view expected_error)
{
    const auto result = validate_plugin_calibration_plan(document);
    INFO("error: " << result.error);
    CHECK_FALSE(result.ok());
    CHECK(result.status == PluginCalibrationPlanStatus::Invalid);
    CHECK(result.error.find(std::string(expected_error)) != std::string::npos);
    CHECK(result.plan.objects.empty());
}

void check_malformed(std::string_view text, std::string_view expected_error)
{
    const auto result = parse_plugin_calibration_plan(text);
    INFO("error: " << result.error);
    CHECK_FALSE(result.ok());
    CHECK(result.status == PluginCalibrationPlanStatus::Malformed);
    CHECK(result.error.find(std::string(expected_error)) != std::string::npos);
    CHECK(result.plan.objects.empty());
}

void check_invalid_text(std::string_view text, std::string_view expected_error)
{
    const auto result = parse_plugin_calibration_plan(text);
    INFO("error: " << result.error);
    CHECK_FALSE(result.ok());
    CHECK(result.status == PluginCalibrationPlanStatus::Invalid);
    CHECK(result.error.find(std::string(expected_error)) != std::string::npos);
    CHECK(result.plan.objects.empty());
}

} // namespace

TEST_CASE("A plugin calibration plan parses a tetrahedron with translation and flow ratio", "[PluginCalibrationPlan]")
{
    const json document = make_plan({make_object("specimen", "Flow specimen", tetrahedron_vertices(),
                                                 tetrahedron_triangles(), point(1.0, 2.0, 3.0), json(1.05))});

    const auto result = validate_plugin_calibration_plan(document);
    INFO("error: " << result.error);
    REQUIRE(result.ok());

    REQUIRE(result.plan.objects.size() == 1);
    const auto& object = result.plan.objects.front();
    CHECK(object.role == "specimen");
    CHECK(object.name == "Flow specimen");
    REQUIRE(object.vertices.size() == 4);
    REQUIRE(object.triangles.size() == 4);

    CHECK_THAT(object.vertices[1][0], Catch::Matchers::WithinAbs(10.0, 1e-12));
    CHECK_THAT(object.vertices[1][1], Catch::Matchers::WithinAbs(0.0, 1e-12));
    CHECK(object.triangles[0][0] == 0);
    CHECK(object.triangles[0][1] == 2);
    CHECK(object.triangles[0][2] == 1);

    CHECK_THAT(object.translation[0], Catch::Matchers::WithinAbs(1.0, 1e-12));
    CHECK_THAT(object.translation[1], Catch::Matchers::WithinAbs(2.0, 1e-12));
    CHECK_THAT(object.translation[2], Catch::Matchers::WithinAbs(3.0, 1e-12));
    REQUIRE(object.print_flow_ratio.has_value());
    CHECK_THAT(*object.print_flow_ratio, Catch::Matchers::WithinRel(1.05, 1e-12));
}

TEST_CASE("A plugin calibration plan defaults translation to zero and leaves flow ratio unset",
          "[PluginCalibrationPlan]")
{
    const auto result = validate_plugin_calibration_plan(make_plan({make_tetrahedron_object("plain", "Plain")}));
    INFO("error: " << result.error);
    REQUIRE(result.ok());
    REQUIRE(result.plan.objects.size() == 1);

    const auto& object = result.plan.objects.front();
    CHECK_THAT(object.translation[0], Catch::Matchers::WithinAbs(0.0, 1e-12));
    CHECK_THAT(object.translation[1], Catch::Matchers::WithinAbs(0.0, 1e-12));
    CHECK_THAT(object.translation[2], Catch::Matchers::WithinAbs(0.0, 1e-12));
    CHECK_FALSE(object.print_flow_ratio.has_value());
}

TEST_CASE("A plugin calibration plan accepts multiple objects with unique roles and names",
          "[PluginCalibrationPlan]")
{
    const auto result = validate_plugin_calibration_plan(
        make_plan({make_tetrahedron_object("first", "First"), make_tetrahedron_object("second", "Second")}));
    INFO("error: " << result.error);
    REQUIRE(result.ok());
    REQUIRE(result.plan.objects.size() == 2);
    CHECK(result.plan.objects[0].role == "first");
    CHECK(result.plan.objects[0].name == "First");
    CHECK(result.plan.objects[1].role == "second");
    CHECK(result.plan.objects[1].name == "Second");
}

TEST_CASE("A plugin calibration plan accepts UTF-8 text in roles and names", "[PluginCalibrationPlan]")
{
    const std::string role = "specimen-\xC2\xB5";
    const std::string name = "Flow specimen \xC3\xA9";

    const auto result = validate_plugin_calibration_plan(make_plan({make_tetrahedron_object(role, name)}));
    INFO("error: " << result.error);
    REQUIRE(result.ok());
    CHECK(result.plan.objects.front().role == role);
    CHECK(result.plan.objects.front().name == name);
}

TEST_CASE("A plugin calibration plan parses the documented text form", "[PluginCalibrationPlan]")
{
    constexpr std::string_view text = R"json({
        "objects": [{
            "role": "specimen",
            "name": "Flow specimen",
            "vertices": [[0, 0, 0], [10, 0, 0], [0, 10, 0], [0, 0, 10]],
            "triangles": [[0, 2, 1], [0, 1, 3], [0, 3, 2], [1, 2, 3]],
            "translation": [1, 2, 3],
            "print_flow_ratio": 1.05
        }]
    })json";

    const auto result = parse_plugin_calibration_plan(text);
    INFO("error: " << result.error);
    REQUIRE(result.ok());
    REQUIRE(result.plan.objects.size() == 1);
    CHECK(result.plan.objects.front().role == "specimen");
    REQUIRE(result.plan.objects.front().print_flow_ratio.has_value());
    CHECK_THAT(*result.plan.objects.front().print_flow_ratio, Catch::Matchers::WithinRel(1.05, 1e-12));
}

TEST_CASE("A plugin calibration plan rejects malformed documents", "[PluginCalibrationPlan]")
{
    SECTION("invalid JSON")
    {
        check_malformed("{", "not valid JSON");
    }

    SECTION("a JSON array is not a plan")
    {
        check_malformed("[]", "not a JSON object");
    }

    SECTION("a deeply nested document is refused before parsing")
    {
        std::string text;
        for (int i = 0; i < 20; ++i)
            text += '[';
        check_malformed(text, "nesting exceeds");
    }

    SECTION("an already parsed non-object is malformed")
    {
        const auto result = validate_plugin_calibration_plan(json::array());
        INFO("error: " << result.error);
        CHECK_FALSE(result.ok());
        CHECK(result.status == PluginCalibrationPlanStatus::Malformed);
        CHECK(result.plan.objects.empty());
    }

    SECTION("objects is missing")
    {
        check_invalid(json::object(), "objects: missing");
    }

    SECTION("objects is not an array")
    {
        check_invalid(json{{"objects", json::object()}}, "objects: expected an array");
    }

    SECTION("an object entry is not a JSON object")
    {
        check_invalid(make_plan({json(1)}), "objects[0]: expected a JSON object");
    }

    SECTION("an empty object list is refused")
    {
        check_invalid(make_plan(std::vector<json>{}), "between 1 and 64");
    }

    SECTION("more than 64 objects are refused")
    {
        std::vector<json> objects;
        for (int i = 0; i < 65; ++i)
            objects.push_back(make_tetrahedron_object("role_" + std::to_string(i), "name_" + std::to_string(i)));
        check_invalid(make_plan(std::move(objects)), "between 1 and 64");
    }
}

TEST_CASE("The plugin calibration plan text and JSON depth limits agree", "[PluginCalibrationPlan]")
{
    SECTION("the deepest allowed container level reaches the unknown-field check")
    {
        json document    = make_plan({make_tetrahedron_object("specimen", "Specimen")});
        document["deep"] = nested_array(15); // root object + 15 arrays = 16 containers.
        const std::string text = document.dump();

        const auto text_result = parse_plugin_calibration_plan(text);
        INFO("text error: " << text_result.error);
        CHECK_FALSE(text_result.ok());
        CHECK(text_result.status == PluginCalibrationPlanStatus::Invalid);
        CHECK(text_result.error.find("unknown plan member \"deep\"") != std::string::npos);

        const auto json_result = validate_plugin_calibration_plan(document);
        INFO("json error: " << json_result.error);
        CHECK_FALSE(json_result.ok());
        CHECK(json_result.status == PluginCalibrationPlanStatus::Invalid);
        CHECK(json_result.error.find("unknown plan member \"deep\"") != std::string::npos);
    }

    SECTION("one more container level is rejected by both paths")
    {
        json document    = make_plan({make_tetrahedron_object("specimen", "Specimen")});
        document["deep"] = nested_array(16); // root object + 16 arrays = 17 containers.
        const std::string text = document.dump();

        const auto text_result = parse_plugin_calibration_plan(text);
        INFO("text error: " << text_result.error);
        CHECK_FALSE(text_result.ok());
        CHECK(text_result.status == PluginCalibrationPlanStatus::Malformed);
        CHECK(text_result.error.find("nesting exceeds") != std::string::npos);

        const auto json_result = validate_plugin_calibration_plan(document);
        INFO("json error: " << json_result.error);
        CHECK_FALSE(json_result.ok());
        CHECK(json_result.status == PluginCalibrationPlanStatus::Invalid);
        CHECK(json_result.error.find("nested deeper") != std::string::npos);
    }
}

TEST_CASE("A plugin calibration plan rejects invalid object identities", "[PluginCalibrationPlan]")
{
    SECTION("role is missing")
    {
        json object = make_tetrahedron_object("specimen", "Specimen");
        object.erase("role");
        check_invalid(make_plan({std::move(object)}), "objects[0].role: missing");
    }

    SECTION("name is missing")
    {
        json object = make_tetrahedron_object("specimen", "Specimen");
        object.erase("name");
        check_invalid(make_plan({std::move(object)}), "objects[0].name: missing");
    }

    SECTION("role is not a string")
    {
        json object         = make_tetrahedron_object("specimen", "Specimen");
        object["role"]      = 7;
        check_invalid(make_plan({std::move(object)}), "objects[0].role: expected a string");
    }

    SECTION("role is empty")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["role"] = "";
        check_invalid(make_plan({std::move(object)}), "objects[0].role: must not be empty");
    }

    SECTION("role contains an embedded NUL")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["role"] = with_control_byte('\0');
        const std::string text = make_plan({std::move(object)}).dump();
        check_invalid_text(text, "objects[0].role: must not contain control characters");
    }

    SECTION("role contains a C0 control character")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["role"] = with_control_byte('\t');
        check_invalid(make_plan({std::move(object)}), "objects[0].role: must not contain control characters");
    }

    SECTION("role contains DEL")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["role"] = with_control_byte('\x7F');
        check_invalid(make_plan({std::move(object)}), "objects[0].role: must not contain control characters");
    }

    SECTION("name contains an embedded NUL")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["name"] = with_control_byte('\0');
        check_invalid(make_plan({std::move(object)}), "objects[0].name: must not contain control characters");
    }

    SECTION("name contains a C0 control character")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["name"] = with_control_byte('\n');
        check_invalid(make_plan({std::move(object)}), "objects[0].name: must not contain control characters");
    }

    SECTION("name contains DEL")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["name"] = with_control_byte('\x7F');
        check_invalid(make_plan({std::move(object)}), "objects[0].name: must not contain control characters");
    }

    SECTION("role exceeds its length bound")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["role"] = std::string(plugin_calibration_plan_max_role_length + 1, 'r');
        check_invalid(make_plan({std::move(object)}), "objects[0].role: exceeds 128 bytes");
    }

    SECTION("name exceeds its length bound")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["name"] = std::string(plugin_calibration_plan_max_name_length + 1, 'n');
        check_invalid(make_plan({std::move(object)}), "objects[0].name: exceeds 1024 bytes");
    }

    SECTION("duplicate role")
    {
        check_invalid(make_plan({make_tetrahedron_object("same", "First"),
                                 make_tetrahedron_object("same", "Second")}),
                      "duplicate role");
    }

    SECTION("duplicate name")
    {
        check_invalid(make_plan({make_tetrahedron_object("first", "Same"),
                                 make_tetrahedron_object("second", "Same")}),
                      "duplicate name");
    }
}

TEST_CASE("A plugin calibration plan accepts the identity length bounds", "[PluginCalibrationPlan]")
{
    const std::string role(plugin_calibration_plan_max_role_length, 'r');
    const std::string name(plugin_calibration_plan_max_name_length, 'n');

    const auto result = validate_plugin_calibration_plan(make_plan({make_tetrahedron_object(role, name)}));
    INFO("error: " << result.error);
    REQUIRE(result.ok());
    CHECK(result.plan.objects.front().role.size() == plugin_calibration_plan_max_role_length);
    CHECK(result.plan.objects.front().name.size() == plugin_calibration_plan_max_name_length);
}

TEST_CASE("A plugin calibration plan rejects invalid vertices", "[PluginCalibrationPlan]")
{
    SECTION("vertices is missing")
    {
        json object = make_tetrahedron_object("specimen", "Specimen");
        object.erase("vertices");
        check_invalid(make_plan({std::move(object)}), "objects[0].vertices: missing");
    }

    SECTION("vertices is not an array")
    {
        json object       = make_tetrahedron_object("specimen", "Specimen");
        object["vertices"] = 3;
        check_invalid(make_plan({std::move(object)}), "objects[0].vertices: expected an array");
    }

    SECTION("fewer than three vertices is refused")
    {
        json object       = make_tetrahedron_object("specimen", "Specimen");
        object["vertices"] = json::array({point(0.0, 0.0, 0.0), point(1.0, 0.0, 0.0)});
        check_invalid(make_plan({std::move(object)}), "at least 3 vertices");
    }

    SECTION("more than the per-object vertex bound is refused")
    {
        json vertices = json::array();
        for (std::size_t i = 0; i <= Slic3r::GUI::plugin_calibration_plan_max_vertices_per_object; ++i)
            vertices.push_back(point(0.0, 0.0, 0.0));

        json object = make_object("specimen", "Specimen", std::move(vertices), json::array({triangle(0, 1, 2)}));
        check_invalid(make_plan({std::move(object)}), "more than 25000 vertices");
    }

    SECTION("a vertex is not an array")
    {
        json object         = make_tetrahedron_object("specimen", "Specimen");
        object["vertices"][0] = 0.0;
        check_invalid(make_plan({std::move(object)}), "expected an array of 3 numbers");
    }

    SECTION("a vertex does not have three coordinates")
    {
        json object         = make_tetrahedron_object("specimen", "Specimen");
        object["vertices"][0] = json::array({0.0, 0.0});
        check_invalid(make_plan({std::move(object)}), "expected exactly 3 numbers");
    }

    SECTION("a coordinate is not a number")
    {
        json object              = make_tetrahedron_object("specimen", "Specimen");
        object["vertices"][0][0] = "0";
        check_invalid(make_plan({std::move(object)}), "expected a number");
    }

    SECTION("a non-finite coordinate is refused")
    {
        json object              = make_tetrahedron_object("specimen", "Specimen");
        object["vertices"][0][0] = std::numeric_limits<double>::quiet_NaN();
        check_invalid(make_plan({std::move(object)}), "non-finite");
    }

    SECTION("a coordinate over the magnitude bound is refused")
    {
        json object              = make_tetrahedron_object("specimen", "Specimen");
        object["vertices"][0][0] = Slic3r::GUI::plugin_calibration_plan_max_coordinate_abs + 1.0;
        check_invalid(make_plan({std::move(object)}), "magnitude exceeds");
    }
}

TEST_CASE("A plugin calibration plan rejects invalid triangles", "[PluginCalibrationPlan]")
{
    SECTION("triangles is missing")
    {
        json object = make_tetrahedron_object("specimen", "Specimen");
        object.erase("triangles");
        check_invalid(make_plan({std::move(object)}), "objects[0].triangles: missing");
    }

    SECTION("triangles is not an array")
    {
        json object        = make_tetrahedron_object("specimen", "Specimen");
        object["triangles"] = 3;
        check_invalid(make_plan({std::move(object)}), "objects[0].triangles: expected an array");
    }

    SECTION("an empty triangle list is refused")
    {
        json object         = make_tetrahedron_object("specimen", "Specimen");
        object["triangles"] = json::array();
        check_invalid(make_plan({std::move(object)}), "at least 1 triangle");
    }

    SECTION("more than the per-object triangle bound is refused")
    {
        json triangles = json::array();
        for (std::size_t i = 0; i <= Slic3r::GUI::plugin_calibration_plan_max_triangles_per_object; ++i)
            triangles.push_back(triangle(0, 1, 2));

        json object = make_object("specimen", "Specimen", tetrahedron_vertices(), std::move(triangles));
        check_invalid(make_plan({std::move(object)}), "more than 50000 triangles");
    }

    SECTION("a triangle is not an array")
    {
        json object          = make_tetrahedron_object("specimen", "Specimen");
        object["triangles"][0] = 0.0;
        check_invalid(make_plan({std::move(object)}), "expected an array of 3 integers");
    }

    SECTION("a triangle does not have three indices")
    {
        json object          = make_tetrahedron_object("specimen", "Specimen");
        object["triangles"][0] = json::array({0, 1});
        check_invalid(make_plan({std::move(object)}), "expected exactly 3 integers");
    }

    SECTION("an index is not an integer")
    {
        json object               = make_tetrahedron_object("specimen", "Specimen");
        object["triangles"][0][0] = 1.5;
        check_invalid(make_plan({std::move(object)}), "expected an integer index");
    }

    SECTION("a negative index is refused")
    {
        json object               = make_tetrahedron_object("specimen", "Specimen");
        object["triangles"][0][0] = -1;
        check_invalid(make_plan({std::move(object)}), "is negative");
    }

    SECTION("an index outside the vertex range is refused")
    {
        json object               = make_tetrahedron_object("specimen", "Specimen");
        object["triangles"][0][0] = 4;
        check_invalid(make_plan({std::move(object)}), "out of range");
    }

    SECTION("a degenerate index triple is refused")
    {
        json object          = make_tetrahedron_object("specimen", "Specimen");
        object["triangles"][0] = triangle(0, 1, 1);
        check_invalid(make_plan({std::move(object)}), "indices must be distinct");
    }
}

TEST_CASE("A plugin calibration plan rejects invalid translations and flow ratios", "[PluginCalibrationPlan]")
{
    SECTION("translation is not an array")
    {
        json object          = make_tetrahedron_object("specimen", "Specimen");
        object["translation"] = 1.0;
        check_invalid(make_plan({std::move(object)}), "translation: expected an array of 3 numbers");
    }

    SECTION("translation does not have three coordinates")
    {
        json object          = make_tetrahedron_object("specimen", "Specimen");
        object["translation"] = json::array({1.0, 2.0});
        check_invalid(make_plan({std::move(object)}), "translation: expected exactly 3 numbers");
    }

    SECTION("a translation coordinate is not a number")
    {
        json object              = make_tetrahedron_object("specimen", "Specimen");
        object["translation"]    = point(1.0, 2.0, 3.0);
        object["translation"][0] = "1";
        check_invalid(make_plan({std::move(object)}), "translation[0]: expected a number");
    }

    SECTION("a translation coordinate over the magnitude bound is refused")
    {
        json object              = make_tetrahedron_object("specimen", "Specimen");
        object["translation"]    = point(1.0, 2.0, 3.0);
        object["translation"][0] = Slic3r::GUI::plugin_calibration_plan_max_translation_abs + 1.0;
        check_invalid(make_plan({std::move(object)}), "translation[0]: magnitude exceeds");
    }

    SECTION("flow ratio is not a number")
    {
        json object               = make_tetrahedron_object("specimen", "Specimen");
        object["print_flow_ratio"] = "1.0";
        check_invalid(make_plan({std::move(object)}), "print_flow_ratio: expected a number");
    }

    SECTION("flow ratio is below the safe range")
    {
        json object               = make_tetrahedron_object("specimen", "Specimen");
        object["print_flow_ratio"] = 0.009;
        check_invalid(make_plan({std::move(object)}), "must be between");
    }

    SECTION("flow ratio is above the safe range")
    {
        json object               = make_tetrahedron_object("specimen", "Specimen");
        object["print_flow_ratio"] = 10.001;
        check_invalid(make_plan({std::move(object)}), "must be between");
    }

    SECTION("a non-finite flow ratio is refused")
    {
        json object               = make_tetrahedron_object("specimen", "Specimen");
        object["print_flow_ratio"] = std::numeric_limits<double>::infinity();
        check_invalid(make_plan({std::move(object)}), "non-finite");
    }
}

TEST_CASE("A plugin calibration plan enforces the flow ratio bounds inclusively", "[PluginCalibrationPlan]")
{
    const double flow_ratio = GENERATE(0.01, 10.0);
    json object = make_tetrahedron_object("specimen", "Specimen");
    object["print_flow_ratio"] = flow_ratio;

    const auto result = validate_plugin_calibration_plan(make_plan({std::move(object)}));
    INFO("error: " << result.error);
    REQUIRE(result.ok());
    REQUIRE(result.plan.objects.front().print_flow_ratio.has_value());
    CHECK_THAT(*result.plan.objects.front().print_flow_ratio, Catch::Matchers::WithinRel(flow_ratio, 1e-12));
}

TEST_CASE("A plugin calibration plan accepts the coordinate and translation magnitude bounds",
          "[PluginCalibrationPlan]")
{
    json object = make_tetrahedron_object("specimen", "Specimen");
    object["vertices"][0][0] = Slic3r::GUI::plugin_calibration_plan_max_coordinate_abs;
    object["translation"]    = point(-Slic3r::GUI::plugin_calibration_plan_max_translation_abs,
                                     Slic3r::GUI::plugin_calibration_plan_max_translation_abs, 0.0);

    const auto result = validate_plugin_calibration_plan(make_plan({std::move(object)}));
    INFO("error: " << result.error);
    REQUIRE(result.ok());
    CHECK_THAT(result.plan.objects.front().vertices[0][0],
               Catch::Matchers::WithinAbs(Slic3r::GUI::plugin_calibration_plan_max_coordinate_abs, 1e-12));
    CHECK_THAT(result.plan.objects.front().translation[0],
               Catch::Matchers::WithinAbs(-Slic3r::GUI::plugin_calibration_plan_max_translation_abs, 1e-12));
}

TEST_CASE("A plugin calibration plan rejects unknown fields", "[PluginCalibrationPlan]")
{
    SECTION("unknown top-level field")
    {
        json plan    = make_plan({make_tetrahedron_object("specimen", "Specimen")});
        plan["extra"] = true;
        check_invalid(plan, "unknown plan member \"extra\"");
    }

    SECTION("unknown object field")
    {
        json object    = make_tetrahedron_object("specimen", "Specimen");
        object["extra"] = true;
        check_invalid(make_plan({std::move(object)}), "unknown object member \"extra\"");
    }
}

TEST_CASE("A plugin calibration plan enforces cumulative mesh limits", "[PluginCalibrationPlan]")
{
    SECTION("total vertices")
    {
        std::vector<json> objects;
        for (std::size_t object_index = 0; object_index < Slic3r::GUI::plugin_calibration_plan_max_objects;
             ++object_index) {
            json vertices = json::array();
            // 64 * 800 exceeds the 50,000 total while staying below the per-object bound.
            for (std::size_t i = 0; i < 800; ++i)
                vertices.push_back(point(static_cast<double>(i % 10), 0.0, 0.0));

            objects.push_back(make_object("role_" + std::to_string(object_index),
                                          "name_" + std::to_string(object_index), std::move(vertices),
                                          json::array({triangle(0, 1, 2)})));
        }
        check_invalid(make_plan(std::move(objects)), "total vertices exceed");
    }

    SECTION("total triangles")
    {
        std::vector<json> objects;
        for (std::size_t object_index = 0; object_index < Slic3r::GUI::plugin_calibration_plan_max_objects;
             ++object_index) {
            json triangles = json::array();
            // 64 * 1,600 exceeds the 100,000 total while staying below the per-object bound.
            for (std::size_t i = 0; i < 1'600; ++i)
                triangles.push_back(triangle(0, 1, 2));

            objects.push_back(make_object("role_" + std::to_string(object_index),
                                          "name_" + std::to_string(object_index),
                                          json::array({point(0.0, 0.0, 0.0), point(1.0, 0.0, 0.0),
                                                       point(0.0, 1.0, 0.0)}),
                                          std::move(triangles)));
        }
        check_invalid(make_plan(std::move(objects)), "total triangles exceed");
    }
}

TEST_CASE("A rejected plugin calibration plan exposes no partial objects and does not modify the input",
          "[PluginCalibrationPlan]")
{
    json document = make_plan({make_tetrahedron_object("first", "First"),
                               make_tetrahedron_object("first", "Second")});
    const json original = document;

    const auto result = validate_plugin_calibration_plan(document);
    INFO("error: " << result.error);
    CHECK_FALSE(result.ok());
    CHECK(result.status == PluginCalibrationPlanStatus::Invalid);
    CHECK(result.plan.objects.empty());
    CHECK(document == original);
}

TEST_CASE("The plugin calibration plan status names are stable", "[PluginCalibrationPlan]")
{
    using Slic3r::GUI::plugin_calibration_plan_status_name;
    CHECK(std::string(plugin_calibration_plan_status_name(PluginCalibrationPlanStatus::Ok)) == "ok");
    CHECK(std::string(plugin_calibration_plan_status_name(PluginCalibrationPlanStatus::Malformed)) == "malformed");
    CHECK(std::string(plugin_calibration_plan_status_name(PluginCalibrationPlanStatus::Invalid)) == "invalid");
}
