#include "test_helpers.hpp"
#include "test_process_plates.hpp"
#include "test_utils.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/ProjectProcessSettings.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {
TriangleMesh ramp()
{
    auto mesh = its_make_cube(20., 20., 10.);
    for (auto &point : mesh.vertices)
        if (point.z() > 0)
            point.z() += point.x() * 0.176327f; // 10 degrees
    return TriangleMesh(std::move(mesh));
}

DynamicPrintConfig ramp_config()
{
    return Test::multifilament_config(1, {
        {"layer_height", "0.2"}, {"initial_layer_print_height", "0.2"}, {"top_shell_layers", "3"},
        {"enable_arc_fitting", "0"}, {"enable_support", "0"}, {"enable_prime_tower", "0"},
        {"skirt_loops", "0"}, {"brim_type", "no_brim"}, {"gcode_comments", "1"}, {"use_relative_e_distances", "0"}
    });
}

std::vector<std::string> motion_commands(const std::string &gcode)
{
    std::vector<std::string> commands;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (line.cmd_is("G0") || line.cmd_is("G1") || line.cmd_is("G2") || line.cmd_is("G3")) {
            std::string command = line.raw();
            commands.push_back(command.substr(0, command.find(';')));
        }
    });
    return commands;
}

size_t sloped_extrusions(const std::string &gcode)
{
    size_t count = 0;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &state, const GCodeReader::GCodeLine &line) {
        if (line.extruding(state) && line.dist_XY(state) > 0 && std::abs(line.dist_Z(state)) > 0.001)
            ++count;
    });
    return count;
}
}

TEST_CASE("Non-planar top surfaces are opt-in and reslice back to planar toolpaths", "[Nonplanar]")
{
    auto config = ramp_config();
    CHECK_FALSE(config.opt_bool("use_nonplanar_layers"));
    config.set_deserialize_strict("wall_generator", GENERATE("classic", "arachne"));
    Print print;
    Model model;
    Test::init_print({ramp()}, print, model, config);

    const auto planar = Test::gcode(print);
    CHECK(sloped_extrusions(planar) == 0);

    config.set_deserialize_strict("use_nonplanar_layers", "1");
    print.apply(model, config);
    const auto nonplanar = Test::gcode(print);
    REQUIRE(sloped_extrusions(nonplanar) > 0);
    CHECK(nonplanar.find("conformal=1") != std::string::npos);

    config.set_deserialize_strict("use_nonplanar_layers", "0");
    print.apply(model, config);
    CHECK(motion_commands(Test::gcode(print)) == motion_commands(planar));
}

TEST_CASE("Object overrides can enable or disable non-planar top surfaces", "[Nonplanar]")
{
    const bool enabled_on_plate = GENERATE(false, true);
    auto config = ramp_config();
    config.set_deserialize_strict("use_nonplanar_layers", enabled_on_plate ? "1" : "0");
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides {
        {{"use_nonplanar_layers", enabled_on_plate ? "0" : "1"}}
    };
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{ramp()}, print, model, config, &overrides);
    REQUIRE(print.objects().front()->config().use_nonplanar_layers.value == !enabled_on_plate);
    CHECK((sloped_extrusions(Test::gcode(print)) > 0) == !enabled_on_plate);
}

TEST_CASE("A mesh with no eligible faces still slices with non-planar top surfaces enabled", "[Nonplanar]")
{
    auto config = ramp_config();
    config.set_deserialize_strict("use_nonplanar_layers", "1");
    const auto gcode = Test::slice({make_pyramid(20., 10.)}, config);
    REQUIRE_FALSE(gcode.empty());
    CHECK(sloped_extrusions(gcode) == 0);
}

TEST_CASE("A project preserves independent non-planar choices and object overrides", "[Nonplanar]")
{
    auto config = ramp_config();
    config.set_key_value("print_settings_id", new ConfigOptionString("Ramp"));
    Test::ProcessPlates plates;
    plates.presets["Ramp"] = config;
    plates.add(config);
    plates.add(config);
    ProjectProcessSettings process{plates};
    ConfigOptionBool enabled(true);
    REQUIRE(process.apply(process.prepare(ProcessSettingsTarget::Plate, 0, "use_nonplanar_layers", &enabled)));

    ScopedTemporaryFile file("nonplanar-project.3mf");
    ScopedTemporaryDir backup;
    Model model;
    model.set_backup_path(backup.string());
    auto *first_object = model.add_object();
    first_object->add_volume(ramp());
    first_object->add_instance();
    first_object->config.set_key_value("use_nonplanar_layers", new ConfigOptionBool(false));
    auto *second_object = model.add_object();
    second_object->add_volume(ramp());
    second_object->add_instance()->set_offset(Vec3d(300., 0., 0.));

    PlateData first, second;
    first.plate_index = 0;
    first.print_setup = plates.setups[0];
    first.objects_and_instances = {{0, 0}};
    second.plate_index = 1;
    second.print_setup = plates.setups[1];
    second.objects_and_instances = {{1, 0}};
    second.config.set_key_value("use_nonplanar_layers", new ConfigOptionBool(false));
    StoreParams params;
    params.path = file.string();
    params.model = &model;
    params.config = &config;
    params.plate_data_list = {&first, &second};
    REQUIRE(store_bbs_3mf(params));

    ScopedTemporaryDir restored_backup;
    Model restored;
    restored.set_backup_path(restored_backup.string());
    struct Imported {
        PlateDataPtrs plates;
        std::vector<Preset *> presets;
        ~Imported() {
            release_PlateData_list(plates);
            for (Preset *preset : presets)
                delete preset;
        }
    } imported;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Disable};
    DynamicPrintConfig restored_config;
    bool bambu = false, orca = false;
    Semver version;
    REQUIRE(load_bbs_3mf(file.string().c_str(), &restored_config, &substitutions, &restored, &imported.plates,
                         &imported.presets, &bambu, &orca, &version, nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig));
    REQUIRE(imported.plates.size() == 2);
    CHECK(imported.plates[0]->print_setup.config.opt_bool("use_nonplanar_layers"));
    CHECK_FALSE(imported.plates[1]->print_setup.config.opt_bool("use_nonplanar_layers"));
    REQUIRE(imported.plates[1]->config.has("use_nonplanar_layers"));
    CHECK_FALSE(imported.plates[1]->config.opt_bool("use_nonplanar_layers"));
    REQUIRE(restored.objects.size() == 2);
    REQUIRE(restored.objects.front()->config.has("use_nonplanar_layers"));
    CHECK_FALSE(restored.objects.front()->config.get().opt_bool("use_nonplanar_layers"));
}
