#include <catch2/catch_test_macros.hpp>

#include "slic3r/GUI/ProjectPresets.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Zipper.hpp"
#include "test_utils.hpp"

#include <optional>
#include <string>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

std::optional<ProjectPresetNames> read_settings(const std::string& settings)
{
    ScopedTemporaryFile file(".3mf");
    Zipper              archive(file.string());
    archive.add_entry("3D/3dmodel.model");
    archive << "<model/>";
    if (!settings.empty()) {
        archive.add_entry("Metadata/project_settings.config");
        archive << settings;
    }
    archive.finalize();
    return read_project_preset_names(file.string());
}

Preset& add_preset(PresetCollection& presets, const std::string& name, const std::vector<std::string>& printers = {}, const std::string& type = {})
{
    DynamicPrintConfig config(presets.default_preset().config);
    if (!printers.empty())
        config.set_key_value("compatible_printers", new ConfigOptionStrings(printers));
    if (!type.empty())
        config.set_key_value("filament_type", new ConfigOptionStrings({type}));
    return presets.load_preset(std::string(), name, config, false);
}

// Two printers, each with its own processes and filaments; "Mine" is the current one.
struct Presets
{
    Presets()
    {
        add_preset(bundle.printers, "Mine");
        add_preset(bundle.printers, "Other");
        add_preset(bundle.prints, "Fast @Mine", {"Mine"});
        add_preset(bundle.prints, "Fine @Mine", {"Mine"});
        add_preset(bundle.prints, "Fast @Other", {"Other"});
        add_preset(bundle.prints, "Fine @Other", {"Other"});
        add_preset(bundle.filaments, "Brand PETG @Mine", {"Mine"}, "PETG");
        add_preset(bundle.filaments, "Brand PLA @Mine", {"Mine"}, "PLA").alias = "Brand PLA";
        add_preset(bundle.filaments, "Everyday PLA @Mine", {"Mine"}, "PLA");
        add_preset(bundle.filaments, "Generic PLA @Other", {"Other"}, "PLA");
        bundle.printers.select_preset_by_name("Mine", true);
        bundle.prints.select_preset_by_name("Fine @Mine", true);
        bundle.filaments.select_preset_by_name("Everyday PLA @Mine", true);
        bundle.filament_presets = {"Everyday PLA @Mine"};
    }
    PresetBundle bundle;
    AppConfig    config;
};

} // namespace

TEST_CASE("The presets of a project are read from its settings", "[ProjectPresets]")
{
    const std::optional<ProjectPresetNames> names = read_settings(R"({
        "printer_settings_id": "P", "print_settings_id": "Q",
        "filament_settings_id": ["A", "B", "A"], "filament_type": ["PLA", "PETG", "PLA"],
        "filament_colour": ["#FF0000", "#00FF00", "#808000"], "filament_is_mixed": ["0", "0", "1"],
        "different_settings_to_system": ["layer_height;wall_loops", "filament_cost", "", "", ""]})");
    REQUIRE(names);
    CHECK(names->printer == "P");
    CHECK(names->process == "Q");
    CHECK(names->process_changes == std::vector<std::string>{"layer_height", "wall_loops"});
    CHECK(names->filament_changes == std::vector<std::string>{"filament_cost"});
    REQUIRE(names->filaments.size() == 3);
    CHECK(names->filaments[1].name == "B");
    CHECK(names->filaments[1].type == "PETG");
    CHECK(names->filaments[1].color == "#00FF00");
    CHECK_FALSE(names->filaments[1].mixed);
    CHECK(names->filaments[2].mixed);
}

TEST_CASE("A 3MF without the settings of a project names no presets", "[ProjectPresets]")
{
    CHECK_FALSE(read_settings(""));
    CHECK_FALSE(read_settings("not json"));
    CHECK_FALSE(read_settings("{}"));
    CHECK_FALSE(read_settings(R"({"printer_settings_id": 3, "filament_settings_id": ["A"]})"));
}

TEST_CASE("Only presets that fit the printer can be chosen for a project", "[ProjectPresets]")
{
    Presets presets;
    add_preset(presets.bundle.prints, "Hidden @Mine", {"Mine"}).is_visible                       = false;
    add_preset(presets.bundle.prints, "External @Mine", {"Mine"}).is_external                    = true;
    add_preset(presets.bundle.prints, "From a project @Mine", {"Mine"}).is_project_embedded      = true;
    std::vector<std::string> names;
    for (const Preset* preset : selectable_presets(presets.bundle.prints, presets.bundle, *presets.bundle.printers.find_preset("Mine")))
        names.push_back(preset->name);
    CHECK(names == std::vector<std::string>{"Fast @Mine", "Fine @Mine"});
}

TEST_CASE("A project is offered the current presets and matching filaments", "[ProjectPresets]")
{
    Presets            presets;
    ProjectPresetNames project;
    project.printer   = "Other";
    project.process   = "Fast @Other";
    project.filaments = {{"Brand PLA @Other", "PLA", "#FF0000"},   // the same filament
                         {"Unknown @Other", "PLA", "#00FF00"},     // the current one of its type
                         {"Unknown", "PETG", "#0000FF"},           // one of its type
                         {"Brand PLA @Other", "PLA", "#FFFF00", true}};

    ProjectPresetSelection selection = suggest_project_presets(presets.bundle, presets.config, project);
    CHECK(selection.printer == "Mine");
    CHECK(selection.process == "Fine @Mine");
    CHECK(selection.filaments == std::vector<std::string>{"Brand PLA @Mine", "Everyday PLA @Mine", "Brand PETG @Mine", ""});

    // For another printer: the process last used with it, and only its filaments.
    presets.config.set_printer_setting("Other", PRESET_PRINT_NAME, "Fine @Other");
    selection = suggest_project_presets(presets.bundle, presets.config, project, "Other");
    CHECK(selection.printer == "Other");
    CHECK(selection.process == "Fine @Other");
    CHECK(selection.filaments == std::vector<std::string>{"Generic PLA @Other", "Generic PLA @Other", "Generic PLA @Other", ""});
}
