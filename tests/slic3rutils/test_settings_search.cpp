#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/Search.hpp"
#include "slic3r/GUI/SettingsIndex.hpp"

using namespace Slic3r;

TEST_CASE("Settings registered after an empty index become searchable", "[SettingsSearch]")
{
    Search::OptionsSearcher searcher;
    DynamicPrintConfig config;
    config.set_key_value("filament_density", new ConfigOptionFloats(1, 1.24));

    // A project's sidebar can exist before its preset pages register settings.
    searcher.init({{&config, Preset::TYPE_FILAMENT, comExpert}});
    REQUIRE(searcher.size() == 0);
    searcher.index().add_key("filament_density", Preset::TYPE_FILAMENT, "Basic information", "Filament");
    searcher.apply(&config, Preset::TYPE_FILAMENT, comExpert);

    REQUIRE(searcher.size() == 1);
    CHECK(searcher.get_option(0).opt_key() == "filament_density");
    REQUIRE(searcher.index().all_options().size() == 1);
    CHECK(searcher.index().all_options().front().opt_key() == "filament_density");
}

TEST_CASE("Settings search switches between process material printer and all settings", "[SettingsSearch]")
{
    Search::OptionsSearcher searcher;
    DynamicPrintConfig print, filament, printer;
    print.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    filament.set_key_value("filament_density", new ConfigOptionFloats(1, 1.24));
    printer.set_key_value("printable_height", new ConfigOptionFloat(250.0));
    searcher.index().add_key("layer_height", Preset::TYPE_PRINT, "Layer height", "Quality");
    searcher.index().add_key("filament_density", Preset::TYPE_FILAMENT, "Basic information", "Filament");
    searcher.index().add_key("printable_height", Preset::TYPE_PRINTER, "Size", "Basic information");
    searcher.init({{&print, Preset::TYPE_PRINT, comExpert}, {&filament, Preset::TYPE_FILAMENT, comExpert},
                   {&printer, Preset::TYPE_PRINTER, comExpert}});

    for (auto type : {Preset::TYPE_PRINT, Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER}) {
        searcher.search("", true, type);
        REQUIRE(searcher.size() == 1);
        CHECK(searcher.get_option(0).type == type);
    }
    searcher.search("", true);
    CHECK(searcher.size() == 3);
}

TEST_CASE("Whitespace around a settings query does not hide matching results", "[SettingsSearch]")
{
    Search::OptionsSearcher searcher;
    DynamicPrintConfig config;
    config.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    searcher.index().add_key("layer_height", Preset::TYPE_PRINT, "Layer height", "Quality");
    searcher.init({{&config, Preset::TYPE_PRINT, comExpert}});

    for (const char* query : {"layer height", "  layer height  ", "   "}) {
        searcher.search(query, true, Preset::TYPE_PRINT);
        REQUIRE(searcher.size() == 1);
        CHECK(searcher.get_option(0).opt_key() == "layer_height");
    }
}

TEST_CASE("Refreshing one preset type preserves the other search results", "[SettingsSearch]")
{
    Search::OptionsSearcher searcher;
    DynamicPrintConfig print, filament;
    print.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    filament.set_key_value("filament_density", new ConfigOptionFloats(1, 1.24));
    searcher.index().add_key("layer_height", Preset::TYPE_PRINT, "Layer height", "Quality");
    searcher.index().add_key("filament_density", Preset::TYPE_FILAMENT, "Basic information", "Filament");
    searcher.init({{&print, Preset::TYPE_PRINT, comExpert}, {&filament, Preset::TYPE_FILAMENT, comExpert}});
    searcher.search("density", true, Preset::TYPE_FILAMENT);
    REQUIRE(searcher.size() == 1);
    searcher.apply(&print, Preset::TYPE_PRINT, comExpert);
    REQUIRE(searcher.size() == 1);
    CHECK(searcher.get_option(0).opt_key() == "filament_density");
    searcher.search("", true);
    CHECK(searcher.size() == 2);
}
