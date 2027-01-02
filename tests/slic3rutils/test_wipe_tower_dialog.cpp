// WipeTowerDialog.hpp reaches wx/wxprec.h, which needs the Windows headers first.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    // Match the GUI precompiled header: wx/msw/wrapcctl.h needs HDITEM from CommCtrl.h.
    #include <CommCtrl.h>
#endif

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <map>
#include <numeric>
#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/WipeTowerDialog.hpp"

using namespace Slic3r;

using TableFilaments = std::map<int, std::vector<size_t>>;

TEST_CASE("The flushing dialog has a table for each toolhead that several lanes feed", "[WipeTowerDialog]")
{
    const std::vector<size_t> filaments{0, 1, 2, 3, 4};
    const auto [lane_feeds, single_extruder_multi_material, expected] = GENERATE_COPY(table<std::string, bool, TableFilaments>({
        {"1,1,2,3,3", false, {{1, {0, 1}}, {3, {3, 4}}}},
        // No toolhead shares its filaments.
        {"1,2,3,4", false, {{1, filaments}}},
        // Printers whose lanes do not pick a toolhead.
        {"", false, {}},
        {"1,1,2,3,3", true, {}},
    }));
    DynamicPrintConfig printer_config = DynamicPrintConfig::full_print_config();
    printer_config.set_key_value("nozzle_diameter", new ConfigOptionFloats(4, 0.4));
    printer_config.set("single_extruder_multi_material", single_extruder_multi_material);
    printer_config.set("lane_feeds", lane_feeds);

    CHECK(flush_tables_of_toolheads(printer_config, filaments) == expected);
}

TEST_CASE("A synced filament is in the flushing table of its own toolhead", "[WipeTowerDialog]")
{
    DynamicPrintConfig printer_config = DynamicPrintConfig::full_print_config();
    printer_config.set_key_value("nozzle_diameter", new ConfigOptionFloats(4, 0.4));
    printer_config.set("single_extruder_multi_material", false);
    printer_config.set("lane_feeds", "1,1,2");
    printer_config.set_key_value("device_changer", new ConfigOptionString("afc"));
    // Filament 1 sits on toolhead 2, and filament 4 has neither a lane nor a toolhead.
    CHECK(flush_tables_of_toolheads(printer_config, {0, 1, 2, 3, 4}, {2, 0, 0, 0, 1}) == TableFilaments{{1, {1, 4}}, {2, {0, 2}}});
}

TEST_CASE("A toolhead's flushing table is saved to that toolhead's volumes alone", "[WipeTowerDialog]")
{
    constexpr size_t filament_count = 5;
    constexpr size_t nozzle_count   = 4;
    std::vector<double> stored(nozzle_count * filament_count * filament_count);
    std::iota(stored.begin(), stored.end(), 1.);
    const TableFilaments table_filaments{{1, {0, 1}}, {3, {3, 4}}};

    std::vector<double> expected = stored;
    const auto          cell     = [&expected](size_t toolhead, size_t from, size_t to) -> double& {
        return expected[((toolhead - 1) * filament_count + from) * filament_count + to];
    };
    cell(1, 0, 0) = cell(1, 1, 1) = cell(3, 3, 3) = cell(3, 4, 4) = 0.;
    cell(1, 0, 1) = 210.;
    cell(1, 1, 0) = 220.;
    cell(3, 3, 4) = 230.;
    cell(3, 4, 3) = 240.;

    CHECK(store_toolhead_flush_tables(stored, {{0., 210., 220., 0.}, {0., 230., 240., 0.}}, table_filaments, filament_count, nozzle_count) ==
          expected);
}
