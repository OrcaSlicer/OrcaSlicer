#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Semver.hpp"

using namespace Slic3r;

namespace {

struct FilamentSpec
{
    const char* name;
    const char* filament_id;
    const char* filament_type;
};

// A standalone filament collection of visible, compatible system base presets.
struct FilamentCollection : public PresetCollection
{
    explicit FilamentCollection(const std::vector<FilamentSpec>& specs)
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(), static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()))
    {
        for (const FilamentSpec& spec : specs) {
            DynamicPrintConfig config(default_preset().config);
            config.option<ConfigOptionStrings>("filament_type", true)->values = {spec.filament_type};
            load_preset(std::string(), spec.name, config, /*select=*/false);
        }
        // A second pass: load_preset() keeps the presets sorted, so earlier references can move.
        for (auto it = begin(); it != end(); ++it) {
            const auto spec = std::find_if(specs.begin(), specs.end(), [&](const FilamentSpec& s) { return it->name == s.name; });
            if (spec == specs.end())
                continue;
            it->filament_id   = spec->filament_id;
            it->is_system     = true;
            it->is_default    = false;
            it->is_visible    = true;
            it->is_compatible = true;
        }
    }
};

} // namespace

TEST_CASE("A filament type resolves to the visible preset of that type", "[PresetCollection]")
{
    const FilamentCollection filaments({{"Generic PLA", "PLA-GENERIC", "PLA"}, {"Generic ABS", "ABS-GENERIC", "ABS"}});
    CHECK(filaments.filament_id_by_type("ABS") == "ABS-GENERIC");
}

TEST_CASE("A filament type with a modifier resolves to its base type", "[PresetCollection]")
{
    const FilamentCollection filaments({{"Generic PLA", "PLA-GENERIC", "PLA"}});
    CHECK(filaments.filament_id_by_type("PLA High Speed") == "PLA-GENERIC");
}

TEST_CASE("A filament type with no visible preset resolves to no preset, not another material", "[PresetCollection]")
{
    const FilamentCollection filaments({{"Generic PLA", "PLA-GENERIC", "PLA"}});
    CHECK(filaments.filament_id_by_type("ABS").empty());
}

TEST_CASE("A filament type with no visible preset has no preset index", "[PresetCollection]")
{
    const FilamentCollection filaments({{"Generic PLA", "PLA-GENERIC", "PLA"}});
    CHECK(filaments.first_visible_idx_by_type("ABS") == size_t(-1));
}

TEST_CASE("Loading a project preserves the local printer agent", "[PresetCollection][ExternalPreset][Regression]")
{
    const std::string local_agent = GENERATE("", "moonraker", "bbl", "custom-agent");
    const auto project_agent = GENERATE(std::optional<std::string>{}, std::optional<std::string>{""},
                                        std::optional<std::string>{"orca"}, std::optional<std::string>{"moonraker"});
    const bool inherited = GENERATE(false, true);
    const bool agent_listed_as_different = GENERATE(false, true);
    CAPTURE(local_agent, project_agent, inherited, agent_listed_as_different);

    PresetCollection printers(Preset::TYPE_PRINTER, Preset::printer_options(),
                               static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()));
    DynamicPrintConfig local(printers.default_preset().config);
    if (inherited) {
        local.set("printer_agent", "base-agent", true);
        printers.load_preset(std::string(), "Base Printer", local, false);
        local.set("inherits", "Base Printer", true);
    }
    local.set("printer_agent", local_agent, true);
    local.set("print_host", "http://local-printer", true);
    local.set("printer_notes", "local notes", true);
    printers.load_preset(std::string(), "Local Printer", local, true);

    DynamicPrintConfig project(printers.default_preset().config);
    project.set("inherits", inherited ? "Base Printer" : "", true);
    project.set("print_host", "http://project-printer", true);
    project.set("printer_notes", "project notes", true);
    if (project_agent)
        project.set("printer_agent", *project_agent, true);
    else
        project.erase("printer_agent");
    std::set<std::string> different{"inherits", "printer_notes", "printer_settings_id"};
    if (agent_listed_as_different)
        different.insert("printer_agent");

    const auto [loaded, modified] = printers.load_external_preset("project.3mf", "project.3mf", "Local Printer", project, different,
                                                                  PresetCollection::LoadAndSelect::Always, Semver("2.5.4"));
    REQUIRE(loaded != nullptr);
    CHECK(loaded->name == "Local Printer");
    const auto& actual = printers.get_edited_preset().config;
    CHECK(actual.opt_string("printer_agent") == local_agent);
    CHECK(actual.opt_string("print_host") == local.opt_string("print_host"));
    CHECK(actual.opt_string("printer_notes") == project.opt_string("printer_notes"));
}

TEST_CASE("A new project printer does not import another machine's agent", "[PresetCollection][ExternalPreset][Regression]")
{
    const std::string project_agent = GENERATE("", "moonraker", "custom-agent");
    CAPTURE(project_agent);
    PresetCollection printers(Preset::TYPE_PRINTER, Preset::printer_options(),
                               static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()));
    DynamicPrintConfig project(printers.default_preset().config);
    project.set("printer_agent", project_agent, true);
    project.set("printer_notes", "project notes", true);

    const auto [loaded, modified] = printers.load_external_preset("project.3mf", "project.3mf", "Unknown Printer", project,
                                                                  {"printer_agent", "printer_notes"},
                                                                  PresetCollection::LoadAndSelect::Always, Semver("2.5.4"));
    REQUIRE(loaded != nullptr);
    const auto& actual = printers.get_edited_preset().config;
    CHECK(actual.opt_string("printer_agent") == printers.default_preset().config.opt_string("printer_agent"));
    CHECK(actual.opt_string("printer_notes") == project.opt_string("printer_notes"));
}

TEST_CASE("A project without its original printer keeps the local base printer agent", "[PresetCollection][ExternalPreset][Regression]")
{
    const std::string project_agent = GENERATE("", "orca", "custom-agent");
    CAPTURE(project_agent);
    PresetCollection printers(Preset::TYPE_PRINTER, Preset::printer_options(),
                               static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()));
    DynamicPrintConfig base(printers.default_preset().config);
    base.set("printer_agent", "moonraker", true);
    printers.load_preset(std::string(), "Base Printer", base, false);
    DynamicPrintConfig project(printers.default_preset().config);
    project.set("inherits", "Base Printer", true);
    project.set("printer_agent", project_agent, true);
    project.set("printer_notes", "project notes", true);

    const auto [loaded, modified] = printers.load_external_preset("project.3mf", "project.3mf", "Unavailable Printer", project,
                                                                  {"inherits", "printer_agent", "printer_notes"},
                                                                  PresetCollection::LoadAndSelect::Always, Semver("2.5.4"));
    REQUIRE(loaded != nullptr);
    CHECK(loaded->name == "Base Printer");
    CHECK(printers.get_edited_preset().config.opt_string("printer_agent") == base.opt_string("printer_agent"));
    CHECK(printers.get_edited_preset().config.opt_string("printer_notes") == project.opt_string("printer_notes"));
}

TEST_CASE("A project differing only in its agent reuses an unchanged local printer", "[PresetCollection][ExternalPreset][Regression]")
{
    PresetCollection printers(Preset::TYPE_PRINTER, Preset::printer_options(),
                               static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()));
    DynamicPrintConfig local(printers.default_preset().config);
    local.set("printer_agent", "moonraker", true);
    printers.load_preset(std::string(), "Local Printer", local, true);
    DynamicPrintConfig project(local);
    project.set("printer_agent", "orca", true);

    const auto [loaded, modified] = printers.load_external_preset("project.3mf", "project.3mf", "Local Printer", project, {},
                                                                  PresetCollection::LoadAndSelect::Always, Semver("2.5.4"));
    REQUIRE(loaded != nullptr);
    CHECK_FALSE(modified);
    CHECK_FALSE(printers.get_edited_preset().is_dirty);
    CHECK(printers.get_edited_preset().config.opt_string("printer_agent") == local.opt_string("printer_agent"));
}
