#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/Format/ProjectRecovery.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectTask.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Utils.hpp"
#include "test_utils.hpp"
#include <boost/filesystem/operations.hpp>
#include <boost/nowide/fstream.hpp>
#include <cstddef>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

using namespace Slic3r;

TEST_CASE("Recovery writes an owned editable snapshot after its source changes", "[ProjectRecovery]")
{
    ScopedTemporaryDir directory("porca_recovery");
    Model source;
    source.set_backup_path((directory.path() / "source").string());
    auto* object = source.add_object();
    object->name = "Original";
    auto* volume = object->add_volume(make_cube(10., 10., 10.));
    TriangleSelector paint(volume->mesh());
    paint.set_facet(0, EnforcerBlockerType::Extruder2);
    REQUIRE(volume->mmu_segmentation_facets.set(paint));
    object->add_instance();
    source.cad_recipe = "owned CAD recipe";
    source.model_info = std::make_shared<ModelInfo>();
    source.model_info->description = "Original description";
    const auto attachment = boost::filesystem::path(source.get_auxiliary_file_temp_path()) / "notes.txt";
    { boost::nowide::ofstream output(attachment.string()); output << "Original attachment"; }

    auto config = DynamicPrintConfig::full_print_config();
    PlateData plate;
    plate.plate_index = 0;
    plate.plate_name = "Original plate";
    plate.objects_and_instances.emplace_back(0, 0);
    plate.locked = true;
    plate.has_workspace_position = true;
    plate.workspace_position = Vec2d(123., 456.);
    plate.print_setup.config = config;
    plate.print_setup.config.set_key_value("layer_height", new ConfigOptionFloat(0.16));
    plate.print_setup.destination = "scanned-id:offline-test-printer";
    plate.print_setup.destination_name = "Workshop";
    PlateData empty;
    empty.plate_index = 1;
    empty.plate_name = "Empty plate";
    empty.locked = false;
    Preset embedded(Preset::TYPE_PRINTER, "Recovery printer");
    embedded.config.set_key_value("printer_settings_id", new ConfigOptionString("Recovery printer"));
    embedded.config.set_key_value("printer_model", new ConfigOptionString("Recovery printer"));
    embedded.config.set_key_value("printhost_apikey", new ConfigOptionString("local-secret"));
    const BBLProject project;
    auto snapshot = std::make_unique<ProjectRecoverySnapshot>(source, config, PlateDataPtrs{&plate, &empty},
                                                              std::vector<Preset*>{&embedded}, project);
    REQUIRE(snapshot->model().objects[0]->volumes[0]->mesh_ptr() == volume->mesh_ptr());
    // Editing replaces a shared immutable mesh; the snapshot retains the old one.
    volume->set_mesh(make_cube(20., 20., 20.));
    volume->mmu_segmentation_facets.reset();
    object->name = "Edited";
    source.model_info->description = "Edited description";
    source.cad_recipe.clear();
    plate.plate_name = "Edited plate";
    plate.workspace_position.setZero();
    plate.print_setup.config.set_key_value("layer_height", new ConfigOptionFloat(0.3));
    embedded.config.set_key_value("printer_model", new ConfigOptionString("Edited printer"));
    boost::filesystem::remove(attachment);
    source.clear_objects();

    const auto archive = (directory.path() / "checkpoint.3mf").string();
    auto writing = std::async(std::launch::async, [&] { return snapshot->write(archive); });
    REQUIRE(writing.get());
    snapshot.reset();
    // Snapshot cleanup must not remove or reassign the live model's backup.
    REQUIRE(boost::filesystem::is_directory(directory.path() / "source"));

    Model restored;
    restored.set_backup_path((directory.path() / "restored").string());
    DynamicPrintConfig restored_config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    PlateDataPtrs plates;
    std::vector<Preset*> presets;
    ScopeGuard cleanup([&] { release_PlateData_list(plates); for (auto* preset : presets) delete preset; });
    bool is_bambu = false, is_orca = false;
    Semver version;
    REQUIRE(load_bbs_3mf(archive.c_str(), &restored_config, &substitutions, &restored, &plates, &presets,
                        &is_bambu, &is_orca, &version, nullptr,
                        LoadStrategy::LoadModel | LoadStrategy::LoadConfig | LoadStrategy::LoadAuxiliary));
    REQUIRE(restored.objects.size() == 1);
    CHECK(restored.objects[0]->name == "Original");
    CHECK_THAT(restored.objects[0]->volumes[0]->mesh().bounding_box().size().x(), Catch::Matchers::WithinAbs(10., 1e-6));
    CHECK(restored.objects[0]->volumes[0]->mmu_segmentation_facets.get_data().used_states[std::size_t(EnforcerBlockerType::Extruder2)]);
    CHECK(restored.cad_recipe == "owned CAD recipe");
    REQUIRE(restored.model_info);
    CHECK(restored.model_info->description == "Original description");
    REQUIRE(plates.size() == 2);
    CHECK(plates[0]->plate_name == "Original plate");
    CHECK(plates[0]->locked);
    CHECK(plates[0]->has_workspace_position);
    CHECK_THAT(plates[0]->workspace_position.x(), Catch::Matchers::WithinAbs(123., 1e-6));
    CHECK_THAT(plates[0]->workspace_position.y(), Catch::Matchers::WithinAbs(456., 1e-6));
    CHECK(plates[0]->print_setup.destination == "scanned-id:offline-test-printer");
    CHECK(plates[0]->print_setup.destination_name == "Workshop");
    CHECK_THAT(plates[0]->print_setup.config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.16, 1e-6));
    CHECK(plates[1]->plate_name == "Empty plate");
    CHECK(plates[1]->objects_and_instances.empty());
    REQUIRE(presets.size() == 1);
    CHECK(presets[0]->config.opt_string("printer_model") == "Recovery printer");
    CHECK_FALSE(presets[0]->config.has("printhost_apikey"));
    boost::nowide::ifstream input(restored.get_auxiliary_file_temp_path() + "/notes.txt");
    const std::string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    CHECK(contents == "Original attachment");
}

TEST_CASE("Recovery reports an unwritable archive without touching its source", "[ProjectRecovery]")
{
    ScopedTemporaryDir directory("porca_recovery_failure");
    Model source;
    source.set_backup_path((directory.path() / "source").string());
    DynamicPrintConfig config;
    const BBLProject project;
    ProjectRecoverySnapshot snapshot(source, config, {}, {}, project);
    const auto blocked = directory.path() / "blocked.3mf";
    boost::filesystem::create_directory(blocked);
    CHECK_FALSE(snapshot.write(blocked.string()));
    CHECK(boost::filesystem::is_directory(directory.path() / "source"));
}

TEST_CASE("Canceling recovery retains the previous archive", "[ProjectRecovery]")
{
    ScopedTemporaryDir directory("porca_recovery_cancel");
    Model source;
    source.set_backup_path((directory.path() / "source").string());
    DynamicPrintConfig config;
    const BBLProject project;
    ProjectRecoverySnapshot snapshot(source, config, {}, {}, project);
    const auto archive = (directory.path() / "checkpoint.3mf").string();
    { boost::nowide::ofstream output(archive); output << "Previous complete checkpoint"; }
    unsigned polls = 0;
    CHECK_FALSE(snapshot.write(archive, [&] { return ++polls > 1; }));
    CHECK(polls > 1);
    boost::nowide::ifstream input(archive);
    const std::string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    CHECK(contents == "Previous complete checkpoint");
}
