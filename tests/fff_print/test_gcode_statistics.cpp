#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCode/GCodeStatistics.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Utils.hpp"

#include "test_helpers.hpp"
#include "test_utils.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <math.h>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

TEST_CASE("The statistics of a sliced plate add up per layer, feature and object instance", "[GCodeStatistics]")
{
    // A 20 mm cube at 0.2 mm layers prints 100 of them; without skirt or brim all its filament goes to its instances.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "layer_height", 0.2 },
                                    { "initial_layer_print_height", 0.2 },
                                    { "skirt_loops", 0 },
                                    { "brim_type", "no_brim" },
                                    { "filament_density", 1.25 } });
    Print print;
    Model model;
    Test::init_print({ Test::cube(20) }, print, model, config, nullptr, true, 2);
    GCodeProcessorResult result;
    Test::gcode(print, &result);

    ScopedTemporaryFile file(".json");
    export_gcode_statistics(result, file.string());
    std::string text;
    load_string_file(file.path(), text);
    const nlohmann::json statistics = nlohmann::json::parse(text);

    const nlohmann::json &summary = statistics["summary"];
    const nlohmann::json &layers  = statistics["layers"];
    REQUIRE(layers.size() == 100);
    CHECK(summary["layer_count"] == 100);
    CHECK_THAT(layers.front()["z"].get<double>(), Catch::Matchers::WithinAbs(0.2, 1e-3));
    CHECK_THAT(layers.back()["z"].get<double>(), Catch::Matchers::WithinAbs(20., 1e-3));

    double time = 0., volume = 0.;
    for (const nlohmann::json &layer : layers) {
        time += layer["time"].get<double>();
        volume += layer["volume"].get<double>();
        double features_time = 0.;
        for (const auto &[name, feature] : layer["features"].items())
            features_time += feature["time"].get<double>();
        CHECK(features_time <= layer["time"].get<double>() + 1e-3);
    }
    // Each value is rounded to the millisecond and the cubic millimeter.
    CHECK_THAT(time, Catch::Matchers::WithinAbs(summary["time"].get<double>(), 0.1));
    CHECK_THAT(volume, Catch::Matchers::WithinAbs(summary["volume"].get<double>(), 0.1));
    CHECK_THAT(summary["weight"].get<double>(), Catch::Matchers::WithinRel(summary["volume"].get<double>() * 1.25 / 1000., 1e-4));
    CHECK(summary.contains("filament_cost"));

    // The filament splits by use as the preview's table does.
    REQUIRE(summary["filaments"].size() == 1);
    const nlohmann::json &filament = summary["filaments"].front();
    double used = 0.;
    for (const char *use : { "model", "support", "prime_tower", "flush" })
        used += filament[use]["volume"].get<double>();
    CHECK_THAT(used, Catch::Matchers::WithinAbs(filament["volume"].get<double>(), 0.01));

    const nlohmann::json &features = summary["features"];
    CHECK(features.contains("Outer wall"));
    CHECK(features.contains("Sparse infill"));
    double model_volume = 0.;
    for (const auto &[name, feature] : features.items())
        if (name != "Custom")
            model_volume += feature["volume"].get<double>();

    const nlohmann::json &objects = statistics["objects"];
    REQUIRE(objects.size() == 2);
    double objects_volume = 0.;
    for (size_t i = 0; i < objects.size(); ++i) {
        CHECK(objects[i]["name"] == model.objects.front()->name);
        CHECK(objects[i]["instance"] == int(i));
        CHECK(objects[i]["support_volume"].get<double>() == 0.);
        objects_volume += objects[i]["volume"].get<double>();
    }
    CHECK_THAT(objects_volume, Catch::Matchers::WithinAbs(model_volume, 0.1));
}

TEST_CASE("Copies sliced as objects of their own keep their number in the model object", "[GCodeStatistics]")
{
    // A copy of another scale slices as a print object of its own.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "skirt_loops", 0 }, { "brim_type", "no_brim" } });
    Print print;
    Model model;
    Test::init_print({ Test::cube(20) }, print, model, config, nullptr, true, 2);
    model.objects.front()->instances.back()->set_scaling_factor(Vec3d(0.5, 0.5, 0.5));
    model.objects.front()->ensure_on_bed();
    print.apply(model, config);
    REQUIRE(print.objects().size() == 2);
    GCodeProcessorResult result;
    Test::gcode(print, &result);

    const nlohmann::json objects = nlohmann::json::parse(gcode_statistics_json(result))["objects"];
    std::set<int>        instances;
    for (const nlohmann::json &object : objects)
        instances.insert(object["instance"].get<int>());
    CHECK(instances == std::set<int>{ 0, 1 });
}

TEST_CASE("An object instance's center of mass and inertia come in the world and in the frame its part was read in", "[GCodeStatistics]")
{
    // A solid 20 x 10 x 6 mm box lying 30 mm along X, 10 along Y and 5 up from the origin of its file, turned a quarter
    // around Z on the bed.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "layer_height", 0.2 },
                                    { "initial_layer_print_height", 0.2 },
                                    { "skirt_loops", 0 },
                                    { "brim_type", "no_brim" },
                                    { "sparse_infill_density", "100%" } });
    TriangleMesh box = make_cube(20., 10., 6.);
    box.translate(30.f, 10.f, 5.f);
    Print print;
    Model model;
    Test::init_print({ box }, print, model, config);
    ModelObject *object = model.objects.front();
    // As loading a file centers its objects.
    object->center_around_origin();
    object->instances.front()->set_offset(Vec3d(100., 100., 0.));
    object->instances.front()->set_rotation(Vec3d(0., 0., 0.5 * M_PI));
    object->ensure_on_bed();
    print.apply(model, config);
    GCodeProcessorResult result;
    Test::gcode(print, &result);

    const nlohmann::json objects = nlohmann::json::parse(gcode_statistics_json(result))["objects"];
    REQUIRE(objects.size() == 1);
    const nlohmann::json &world  = objects.front();
    REQUIRE(world.contains("source_frame"));
    const nlohmann::json &source = world["source_frame"];
    const double          mass   = world["weight"].get<double>();
    const auto inertia = [](const nlohmann::json &frame, int i, int j) { return frame["inertia"][i][j].get<double>(); };

    // In the file the box spans 30..50, 10..20 and 5..11, the beads' center lines filling it evenly.
    for (int i = 0; i < 3; ++i)
        CHECK_THAT(source["center_of_mass"][i].get<double>(), Catch::Matchers::WithinAbs(Vec3d(40., 15., 8.)(i), 0.2));
    // m (b² + c²) / 12 of a solid box, in g mm².
    CHECK_THAT(inertia(source, 0, 0), Catch::Matchers::WithinRel(mass * (10. * 10. + 6. * 6.) / 12., 0.05));
    CHECK_THAT(inertia(source, 1, 1), Catch::Matchers::WithinRel(mass * (20. * 20. + 6. * 6.) / 12., 0.05));
    CHECK_THAT(inertia(source, 2, 2), Catch::Matchers::WithinRel(mass * (20. * 20. + 10. * 10.) / 12., 0.05));
    for (const auto &[i, j] : { std::pair{ 0, 1 }, std::pair{ 0, 2 }, std::pair{ 1, 2 } }) {
        CHECK(std::abs(inertia(source, i, j)) < 0.02 * inertia(source, 2, 2));
        CHECK_THAT(inertia(source, i, j), Catch::Matchers::WithinAbs(inertia(source, j, i), 1e-6));
    }
    // Turned a quarter, the box's long side lies along the world's Y.
    CHECK_THAT(inertia(world, 0, 0), Catch::Matchers::WithinRel(inertia(source, 1, 1), 1e-3));
    CHECK_THAT(inertia(world, 1, 1), Catch::Matchers::WithinRel(inertia(source, 0, 0), 1e-3));
    CHECK_THAT(inertia(world, 2, 2), Catch::Matchers::WithinRel(inertia(source, 2, 2), 1e-3));
}

TEST_CASE("The statistics file takes the G-code's name with the statistics extension", "[GCodeStatistics]")
{
    CHECK(gcode_statistics_path("plate_1.gcode") == "plate_1.statistics.json");
    CHECK(gcode_statistics_path("out/Cube_PLA_1h.gcode") == "out/Cube_PLA_1h.statistics.json");
}
