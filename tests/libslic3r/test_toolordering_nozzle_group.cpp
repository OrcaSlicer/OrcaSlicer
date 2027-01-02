#include <boost/filesystem/operations.hpp>
#include <catch2/catch_all.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include "libslic3r/FilamentGroupUtils.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/GCode/ToolOrdering.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_utils.hpp"

#include <algorithm>
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/ToolOrderUtils.hpp"
#include "libslic3r/PrintBase.hpp"
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <boost/filesystem.hpp>
#include "libslic3r/Point.hpp"

// H2C/A2L multi-nozzle filament grouping core.
//
// These tests pin the behaviour of the grouping result type
// (Slic3r::MultiNozzleUtils::LayeredNozzleGroupResult) that GCode consumes via
// group_result->get_nozzle_id(filament, layer) and
// group_result->get_first_nozzle_for_filament(filament)->group_id.
//
// The central requirement is ZERO behaviour change for existing (single-nozzle)
// printers: with extruder_max_nozzle_count == 1 per extruder the result collapses
// to the classic filament->extruder grouping (nozzle id == extruder id).

using namespace Slic3r;
using namespace Slic3r::MultiNozzleUtils;

namespace {
// Build a trivial "one logical nozzle per extruder" list, the single-nozzle case
// that every current printer profile produces.
std::vector<NozzleInfo> single_nozzle_per_extruder(int extruder_count)
{
    std::vector<NozzleInfo> nozzle_list;
    for (int e = 0; e < extruder_count; ++e) {
        NozzleInfo n;
        n.diameter    = "0.4";
        n.volume_type = nvtStandard;
        n.extruder_id = e;
        n.group_id    = e; // one nozzle per extruder => nozzle id == extruder id
        nozzle_list.push_back(n);
    }
    return nozzle_list;
}
} // namespace

TEST_CASE("Multi-nozzle gate predicate mirrors BambuStudio", "[ToolOrdering][H2C]")
{
    // The multi-nozzle gate: std::any_of(extruder_max_nozzle_count > 1).
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();

    auto *opt = config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
    REQUIRE(opt != nullptr); // extruder_max_nozzle_count must be a real config option

    // extruder_nozzle_stats must be a real config option so printer profiles and
    // 3mf projects round-trip the per-extruder nozzle inventory (GUI producers wire it later).
    REQUIRE(config.option<ConfigOptionStrings>("extruder_nozzle_stats") != nullptr);

    auto has_multiple_nozzle = [](const std::vector<int> &values) {
        return std::any_of(values.begin(), values.end(), [](int v) { return v > 1; });
    };

    // Default for every existing printer: 1 nozzle per extruder => gate is closed.
    REQUIRE_FALSE(has_multiple_nozzle(opt->values));

    // Synthetic H2C-like machine: extruder 1 is a 6-nozzle cluster => gate opens.
    REQUIRE(has_multiple_nozzle(std::vector<int>{1, 6}));
}

TEST_CASE("Single-nozzle grouping: every filament maps to its extruder nozzle", "[ToolOrdering][H2C]")
{
    SECTION("single extruder => all filaments map to nozzle 0")
    {
        auto nozzle_list = single_nozzle_per_extruder(1);
        // 3 filaments, all assigned to the single extruder 0.
        std::vector<int>          filament_nozzle_map = {0, 0, 0};
        std::vector<unsigned int> used_filaments      = {0, 1, 2};

        auto group_opt = LayeredNozzleGroupResult::create(filament_nozzle_map, nozzle_list, used_filaments);
        REQUIRE(group_opt.has_value());
        auto &group = *group_opt;

        for (int f = 0; f < 3; ++f) {
            REQUIRE(group.get_nozzle_id(f) == 0);
            REQUIRE(group.get_extruder_id(f) == 0);
            auto first = group.get_first_nozzle_for_filament(f);
            REQUIRE(first.has_value());
            REQUIRE(first->group_id == 0);
        }
        REQUIRE_FALSE(group.is_support_dynamic_nozzle_map());
    }

    SECTION("dual extruder => nozzle id equals the classic extruder grouping")
    {
        auto nozzle_list = single_nozzle_per_extruder(2);
        // filament -> extruder map (the map Orca's reorder already computes).
        std::vector<int>          filament_map   = {0, 1, 0, 1};
        std::vector<unsigned int> used_filaments = {0, 1, 2, 3};

        auto group_opt = LayeredNozzleGroupResult::create(filament_map, nozzle_list, used_filaments);
        REQUIRE(group_opt.has_value());
        auto &group = *group_opt;

        REQUIRE(group.get_nozzle_id(0) == 0);
        REQUIRE(group.get_nozzle_id(1) == 1);
        REQUIRE(group.get_nozzle_id(2) == 0);
        REQUIRE(group.get_nozzle_id(3) == 1);
        // With one nozzle per extruder, nozzle id and extruder id agree.
        for (int f = 0; f < 4; ++f)
            REQUIRE(group.get_nozzle_id(f) == group.get_extruder_id(f));
    }
}

TEST_CASE("H2C multi-nozzle: filaments get distinct nozzles on the 6-nozzle extruder", "[ToolOrdering][H2C]")
{
    // Synthetic H2C-like config: 2 extruders, extruder_max_nozzle_count = {1, 6},
    // 4 filaments all assigned to extruder 1 (0-based).  Each filament requests a
    // distinct logical nozzle cluster (as the grouping algorithm would emit), so the
    // create() overload must resolve them to 4 distinct physical nozzles.
    std::vector<unsigned int> used_filaments      = {0, 1, 2, 3};
    std::vector<int>          filament_map        = {1, 1, 1, 1}; // extruder 1
    std::vector<int>          filament_volume_map = {0, 0, 0, 0}; // nvtStandard
    std::vector<int>          filament_nozzle_map = {0, 1, 2, 3}; // distinct clusters

    std::vector<std::map<NozzleVolumeType, int>> nozzle_count(2);
    nozzle_count[0] = {};                        // extruder 0: 1-nozzle (unused here)
    nozzle_count[1] = {{nvtStandard, 6}};        // extruder 1: 6-nozzle cluster

    auto group_opt = LayeredNozzleGroupResult::create(
        used_filaments, filament_map, filament_volume_map, filament_nozzle_map, nozzle_count, 0.4f);
    REQUIRE(group_opt.has_value());
    auto &group = *group_opt;

    // All four filaments live on extruder 1, on four distinct physical nozzles.
    std::set<int> distinct_nozzles;
    for (int f = 0; f < 4; ++f) {
        REQUIRE(group.get_extruder_id(f) == 1);
        int nid = group.get_nozzle_id(f);
        REQUIRE(nid >= 0);
        distinct_nozzles.insert(nid);
    }
    REQUIRE(distinct_nozzles.size() == 4);

    // get_nozzle_id must be stable across layers (no per-layer / selector map here).
    for (int f = 0; f < 4; ++f) {
        int base = group.get_nozzle_id(f, -1);
        REQUIRE(group.get_nozzle_id(f, 0) == base);
        REQUIRE(group.get_nozzle_id(f, 5) == base);
    }

    // first-nozzle lookup agrees with the per-layer lookup for a static map.
    for (int f = 0; f < 4; ++f) {
        auto first = group.get_first_nozzle_for_filament(f);
        REQUIRE(first.has_value());
        REQUIRE(first->extruder_id == 1);
        REQUIRE(first->group_id == group.get_nozzle_id(f));
    }
}

TEST_CASE("Grouping context spans the filament count with mis-sized config arrays", "[ToolOrdering][H2C]")
{
    // FilamentGroup indexes the grouping context's filament_info by filament id, so a short
    // per-filament array must not shorten it: the reads run off the end.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    // Single 6-nozzle extruder: opens the grouping engine without needing a BBL multi-extruder.
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4};
    config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count", true)->values = {6};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#6"};

    // Four filaments, with filament_type / filament_is_support left short on purpose.
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00", "#0000FF", "#FFFF00"};
    config.option<ConfigOptionStrings>("filament_type", true)->values = {"PLA"};
    config.option<ConfigOptionBools>("filament_is_support", true)->values = {0};
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {1.75, 1.75, 1.75, 1.75};
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 1, 1, 1};
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = std::vector<double>(16, 140.);
    config.option<ConfigOptionFloats>("flush_multiplier", true)->values = {1.};

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Print print;
    print.apply(model, config);
    // apply() pads the short per-filament arrays to the filament count before the engine reads them.
    REQUIRE(print.config().filament_type.values.size() == print.config().filament_colour.values.size());
    REQUIRE(print.config().filament_is_support.values.size() == print.config().filament_colour.values.size());

    std::vector<std::vector<unsigned int>> layer_filaments = {{0, 1}, {1, 2}, {2, 3}};

    SECTION("short per-filament arrays still yield one entry per filament") {
        auto result = ToolOrdering::get_recommended_filament_maps(layer_filaments, &print, FilamentMapMode::fmmAutoForFlush, {}, {});
        REQUIRE(result.get_extruder_map(false).size() == 4);
        for (int f = 0; f < 4; ++f)
            REQUIRE(result.get_extruder_id(f) == 0);
    }

    SECTION("filament_ids longer than the filament count is truncated, not paired past the end") {
        config.option<ConfigOptionStrings>("filament_ids", true)->values = {"a", "b", "c", "d", "e", "f"};
        print.apply(model, config);
        auto result = ToolOrdering::get_recommended_filament_maps(layer_filaments, &print, FilamentMapMode::fmmAutoForFlush, {}, {});
        REQUIRE(result.get_extruder_map(false).size() == 4);
    }
}

namespace {
// A filament the printer reports loaded, in the form Plater hands to Print::set_extruder_filament_info.
DynamicPrintConfig loaded_filament(const std::string &colour, const std::string &type, const std::string &tray_name,
                                   const std::string &filament_id = "")
{
    DynamicPrintConfig tray;
    tray.set_key_value("filament_colour", new ConfigOptionStrings{colour});
    tray.set_key_value("filament_type", new ConfigOptionStrings{type});
    tray.set_key_value("tray_name", new ConfigOptionStrings{tray_name});
    tray.set_key_value("filament_is_support", new ConfigOptionBools{false});
    tray.set_key_value("filament_id", new ConfigOptionStrings{filament_id});
    return tray;
}

// The AMS inventory rides the next Print::apply(), which is where the grouping steps get invalidated,
// so it has to be set before the apply, not after it.
void apply_with_filament_info(Print &print, const Model &model, const DynamicPrintConfig &config,
                              const std::vector<std::vector<DynamicPrintConfig>> &filament_info)
{
    print.set_extruder_filament_info(filament_info);
    print.apply(model, config);
}

// A two-extruder Bambu printer whose master is the second extruder, as on the H2D (one nozzle on
// each extruder) and the H2C (six on the second), printing PLA in the given colours. A change
// between two of them flushes extruder_flush[e] on extruder e.
DynamicPrintConfig master_second_extruder_config(int second_extruder_nozzles, const std::vector<std::string> &colours,
                                                 const std::vector<double> &extruder_flush = {100., 100.})
{
    const size_t n = colours.size();
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4};
    config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count", true)->values = {1, second_extruder_nozzles};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#1", "Standard#" + std::to_string(second_extruder_nozzles)};
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etDirectDrive};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtStandard, nvtStandard};
    config.option<ConfigOptionStrings>("extruder_ams_count", true)->values = {"1#0|4#1", "1#0|4#1"};
    config.option<ConfigOptionInt>("master_extruder_id", true)->value = 2;
    config.option<ConfigOptionFloat>("machine_load_filament_time", true)->value = 29.;
    config.option<ConfigOptionFloat>("machine_unload_filament_time", true)->value = 29.;

    config.option<ConfigOptionStrings>("filament_colour", true)->values = colours;
    config.option<ConfigOptionStrings>("filament_type", true)->values = std::vector<std::string>(n, "PLA");
    config.option<ConfigOptionBools>("filament_is_support", true)->values = std::vector<unsigned char>(n, 0);
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = std::vector<double>(n, 1.75);
    config.option<ConfigOptionInts>("filament_map", true)->values = std::vector<int>(n, 2);
    // One n x n matrix per extruder.
    std::vector<double> flush;
    for (int extruder = 0; extruder < 2; ++extruder)
        for (size_t from = 0; from < n; ++from)
            for (size_t to = 0; to < n; ++to)
                flush.push_back(from == to ? 0. : extruder_flush[extruder]);
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = flush;
    config.option<ConfigOptionFloats>("flush_multiplier", true)->values = {1., 1.};
    return config;
}
} // namespace

TEST_CASE("Filament-saving grouping puts a filament on the extruder the printer has it loaded in", "[ToolOrdering]")
{
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    // Only the first (non-master) extruder holds the printed PLA.
    apply_with_filament_info(print, model, master_second_extruder_config(1, {"#F98C36"}),
                             {{loaded_filament("#F98C36", "PLA", "A1"), loaded_filament("#BCBCBC", "PETG", "A2")},
                              {loaded_filament("#F95D73", "PETG", "Ext")}});

    auto result = ToolOrdering::get_recommended_filament_maps({{0}, {0}, {0}}, &print, FilamentMapMode::fmmAutoForFlush, {}, {});

    REQUIRE(result.get_extruder_id(0) == 0);
}

TEST_CASE("Filament-saving grouping keeps a lone filament on the master extruder when a filament switcher feeds both", "[ToolOrdering]")
{
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    DynamicPrintConfig config = master_second_extruder_config(1, {"#F98C36"});
    config.set_key_value("has_filament_switcher", new ConfigOptionBool(true));
    apply_with_filament_info(print, model, config,
                             {{loaded_filament("#F98C36", "PLA", "A1"), loaded_filament("#BCBCBC", "PETG", "A2")},
                              {loaded_filament("#F95D73", "PETG", "Ext")}});

    auto result = ToolOrdering::get_recommended_filament_maps({{0}, {0}, {0}}, &print, FilamentMapMode::fmmAutoForFlush, {}, {});

    REQUIRE(result.get_extruder_id(0) == 1);
}

TEST_CASE("Filament-saving grouping keeps a lone filament on the master extruder when the printer reports none", "[ToolOrdering]")
{
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.apply(model, master_second_extruder_config(1, {"#F98C36"}));
    print.set_machine(Machine::from_bambu_flag(true));

    auto result = ToolOrdering::get_recommended_filament_maps({{0}, {0}, {0}}, &print, FilamentMapMode::fmmAutoForFlush, {}, {});

    REQUIRE(result.get_extruder_id(0) == 1);
}

TEST_CASE("Filament-saving grouping prefers the master extruder when the printer's filaments match no grouping better", "[ToolOrdering]")
{
    // Three PLAs in turn, flushing far less on the first extruder: the least-flush grouping puts two
    // of them there, and the master preference swaps the groups. The printer holds only PETG, so
    // neither grouping matches it better and the swap stands.
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    apply_with_filament_info(print, model, master_second_extruder_config(1, {"#FFFFFF", "#000000", "#808080"}, {10., 100.}),
                             {{loaded_filament("#FF0000", "PETG", "A1")}, {loaded_filament("#F95D73", "PETG", "Ext")}});

    auto result = ToolOrdering::get_recommended_filament_maps({{0}, {1}, {2}, {0}, {1}, {2}}, &print, FilamentMapMode::fmmAutoForFlush, {}, {});

    int on_master = 0;
    for (int f = 0; f < 3; ++f)
        on_master += result.get_extruder_id(f) == 1;
    REQUIRE(on_master == 2);
}

namespace {
// A Direct Drive first extruder and a Bowden second one, as on the X2D. A change from filament `from`
// to filament `to` (0-based) flushes flush(from, to) on either extruder.
DynamicPrintConfig bowden_second_extruder_config(int master_extruder_id, const std::vector<std::string> &colours,
                                                 const std::function<double(int, int)> &flush)
{
    DynamicPrintConfig config = master_second_extruder_config(1, colours);
    config.option<ConfigOptionInt>("master_extruder_id", true)->value = master_extruder_id;
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etBowden};
    const int n = (int)colours.size();
    std::vector<double> flush_matrix;
    for (int extruder = 0; extruder < 2; ++extruder)
        for (int from = 0; from < n; ++from)
            for (int to = 0; to < n; ++to)
                flush_matrix.push_back(from == to ? 0. : flush(from, to));
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = flush_matrix;
    return config;
}

// One cube per 1-based filament id, printed with that filament.
Model cubes_printed_with(const std::vector<int> &filament_ids)
{
    Model model;
    for (int id : filament_ids) {
        ModelObject *object = model.add_object("cube", "", make_cube(20, 20, 20));
        object->add_instance();
        object->config.set("extruder", id);
    }
    return model;
}

MultiNozzleUtils::LayeredNozzleGroupResult group_for_flush(const Model &model, const DynamicPrintConfig &config,
                                                           const std::vector<unsigned int> &layer_filaments)
{
    Print print;
    print.apply(model, config);
    print.set_machine(Machine::from_bambu_flag(true));
    return ToolOrdering::get_recommended_filament_maps({layer_filaments, layer_filaments, layer_filaments}, &print,
                                                       FilamentMapMode::fmmAutoForFlush, {}, {});
}
} // namespace

TEST_CASE("Filament-saving grouping puts a support interface filament on the Bowden extruder", "[ToolOrdering]")
{
    // The object and its support print with filament 1, the support interface with filament 2.
    DynamicPrintConfig config = bowden_second_extruder_config(1, {"#FFFFFF", "#000000"}, [](int, int) { return 100.; });
    config.option<ConfigOptionInt>("support_filament", true)->value = 1;
    config.option<ConfigOptionInt>("support_interface_filament", true)->value = 2;

    auto result = group_for_flush(cubes_printed_with({1}), config, {0, 1});

    REQUIRE(result.get_extruder_id(0) == 0);
    REQUIRE(result.get_extruder_id(1) == 1);
}

TEST_CASE("Filament-saving grouping keeps a support-only filament on the Bowden extruder", "[ToolOrdering]")
{
    // Filaments 1 and 2 print the objects and filament 3 only the support interface. In each case the
    // least-flush grouping leaves more filaments on the non-master extruder.
    const int master_extruder_id = GENERATE(1, 2);
    CAPTURE(master_extruder_id);
    const double model_change   = master_extruder_id == 1 ? 300. : 20.;
    const double support_change = master_extruder_id == 1 ? 20. : 300.;
    DynamicPrintConfig config = bowden_second_extruder_config(master_extruder_id, {"#FFFFFF", "#000000", "#808080"},
        [&](int from, int to) { return from < 2 && to < 2 ? model_change : support_change; });
    config.option<ConfigOptionInt>("support_filament", true)->value = 1;
    config.option<ConfigOptionInt>("support_interface_filament", true)->value = 3;

    auto result = group_for_flush(cubes_printed_with({1, 2}), config, {0, 1, 2});

    REQUIRE(result.get_extruder_id(2) == 1);
}

TEST_CASE("Filament-saving grouping treats a filament that prints an object and its support as a model filament", "[ToolOrdering]")
{
    // Filament 2 prints an object, directly or through mixed slot 4, and the support interface.
    // Changes between filaments 2 and 3 flush the least, so they share the master extruder.
    const bool through_mixed_slot = GENERATE(false, true);
    CAPTURE(through_mixed_slot);
    DynamicPrintConfig config = bowden_second_extruder_config(1, {"#FFFFFF", "#000000", "#808080", "#404040"},
        [](int from, int to) { return std::set<int>{from, to} == std::set<int>{1, 2} ? 20. : 300.; });
    config.option<ConfigOptionInt>("support_interface_filament", true)->value = 2;
    if (through_mixed_slot) {
        config.option<ConfigOptionBools>("filament_is_mixed", true)->values = {0, 0, 0, 1};
        config.option<ConfigOptionStrings>("filament_mixed_components", true)->values = {"", "", "", "1,2"};
    }

    auto result = group_for_flush(cubes_printed_with(through_mixed_slot ? std::vector<int>{4, 3} : std::vector<int>{1, 2, 3}),
                                  config, {0, 1, 2});

    REQUIRE(result.get_extruder_id(1) == 0);
}

TEST_CASE("Convenience-mode grouping puts a filament where the printer holds its sub-type", "[ToolOrdering][H2C]")
{
    // Both extruders hold white PLA; only the second one's is the project filament's sub-type. One
    // nozzle on the second extruder runs the two-extruder match; six run the multi-nozzle one.
    const int second_extruder_nozzles = GENERATE(1, 6);
    DynamicPrintConfig config = master_second_extruder_config(second_extruder_nozzles, {"#FFFFFF"});
    config.option<ConfigOptionStrings>("filament_ids", true)->values = {"GFA00"};
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    apply_with_filament_info(print, model, config,
                             {{loaded_filament("#FFFFFF", "PLA", "A1", "GFL99")},
                              {loaded_filament("#FFFFFF", "PLA", "A1", "GFA00")}});

    auto result = ToolOrdering::get_recommended_filament_maps({{0}, {0}, {0}}, &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    INFO("Nozzles on the second extruder: " << second_extruder_nozzles);
    REQUIRE(result.get_extruder_id(0) == 1);
}

TEST_CASE("Filament-saving grouping on a multi-nozzle printer keeps filaments on the extruder the printer has them loaded in", "[ToolOrdering][H2C]")
{
    // On the H2C layout the master preference would move both filaments to the master's first two
    // nozzles, so choosing between that and the printer's match resolves nozzle ids past one per
    // extruder.
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    apply_with_filament_info(print, model, master_second_extruder_config(6, {"#F98C36", "#FFFFFF"}),
                             {{loaded_filament("#F98C36", "PLA", "A1"), loaded_filament("#FFFFFF", "PLA", "A2")},
                              {loaded_filament("#F95D73", "PETG", "Ext")}});

    auto result = ToolOrdering::get_recommended_filament_maps({{0}, {1}, {0}}, &print, FilamentMapMode::fmmAutoForFlush, {}, {});

    REQUIRE(result.get_extruder_id(0) == 0);
    REQUIRE(result.get_extruder_id(1) == 0);
}

TEST_CASE("H2C dynamic selector: per-layer nozzle ids reach the g-code surface", "[ToolOrdering][H2C][Dynamic]")
{
    // The per-layer regroup engine
    // (plan_filament_mapping_and_order_by_combo_ranges -> 4-arg LayeredNozzleGroupResult::create)
    // produces a *selector* result whose filament->nozzle map varies across layers. This is exactly
    // what GCode reads for H2C dynamic mode: hotend_id_for_gcode_placeholder /
    // nozzle_id_for_gcode_placeholder call group->is_support_dynamic_nozzle_map() and, when true,
    // group->get_nozzle_id(filament, layer) / get_first_nozzle_for_filament(filament). Here we build
    // the selector result directly (the engine's output shape) and assert those accessors return
    // per-layer values -- the surface that "goes live" only in dynamic mode. The static path (every
    // other test above) keeps is_support_dynamic_nozzle_map() == false and a stable nozzle id, so its
    // g-code is unchanged.

    // H2C-like fleet: extruder 0 = 1 nozzle (group 0), extruder 1 = a 3-nozzle rack (groups 1..3).
    std::vector<NozzleInfo> nozzle_list;
    for (int g = 0; g < 4; ++g) {
        NozzleInfo n;
        n.diameter    = "0.4";
        n.volume_type = nvtStandard;
        n.extruder_id = (g == 0) ? 0 : 1;
        n.group_id    = g;
        nozzle_list.push_back(n);
    }

    // Three filaments; filament 2 is reassigned from physical nozzle 2 (layers 0-1) to nozzle 3
    // (layers 2-3) by the per-layer selector -- the case that sets support_dynamic_nozzle_map.
    std::vector<std::vector<int>> layer_filament_nozzle_maps = {
        {0, 1, 2}, // layer 0
        {0, 1, 2}, // layer 1
        {0, 1, 3}, // layer 2: filament 2 moved to nozzle 3
        {0, 1, 3}, // layer 3
    };
    std::vector<std::vector<unsigned int>> layer_filament_sequences = {
        {0, 1, 2}, {0, 1, 2}, {0, 1, 2}, {0, 1, 2},
    };
    std::vector<unsigned int> used_filaments = {0, 1, 2};

    auto group_opt = LayeredNozzleGroupResult::create(layer_filament_nozzle_maps, nozzle_list, used_filaments, layer_filament_sequences);
    REQUIRE(group_opt.has_value());
    auto &group = *group_opt;

    // The selector is active: a filament maps to more than one physical nozzle across layers.
    REQUIRE(group.is_support_dynamic_nozzle_map());

    // Per-layer hotend/nozzle ids -- the values the dynamic g-code placeholders emit.
    REQUIRE(group.get_nozzle_id(2, 0) == 2);
    REQUIRE(group.get_nozzle_id(2, 1) == 2);
    REQUIRE(group.get_nozzle_id(2, 2) == 3); // reassigned on layer 2
    REQUIRE(group.get_nozzle_id(2, 3) == 3);
    REQUIRE(group.get_extruder_id(2, 0) == 1);
    REQUIRE(group.get_extruder_id(2, 2) == 1);

    // Unmoved filaments keep a stable id across layers.
    REQUIRE(group.get_nozzle_id(0, 0) == 0);
    REQUIRE(group.get_nozzle_id(0, 3) == 0);
    REQUIRE(group.get_nozzle_id(1, 0) == 1);
    REQUIRE(group.get_nozzle_id(1, 3) == 1);

    // first-nozzle lookup (used by the *_first_* placeholders / start g-code) is the first layer's id.
    auto first2 = group.get_first_nozzle_for_filament(2);
    REQUIRE(first2.has_value());
    REQUIRE(first2->group_id == 2);

    // every physical nozzle a filament visits is reported (3mf metadata / nozzle_diameters_by_nozzle_id).
    std::set<int> fil2_nozzles;
    for (const auto &n : group.get_nozzles_for_filament(2))
        fil2_nozzles.insert(n.group_id);
    REQUIRE(fil2_nozzles == std::set<int>({2, 3}));
}

TEST_CASE("Multi-nozzle reorder tolerates a filament with no nozzle (RL-48)", "[ToolOrdering][H2C][Dynamic]")
{
    // The per-layer engine can hand reorder_filaments_for_multi_nozzle_extruder a group result that
    // resolves no nozzle for a layer's filament (a degenerate/malformed input where a layer references
    // a filament index outside the grouping map). Unguarded, that dereferences std::max_element() on an
    // empty extruder set (SIGSEGV). The guard must instead emit each layer's filaments in order and
    // return, so a bad input degrades gracefully rather than crashing.
    auto             nozzle_list         = single_nozzle_per_extruder(2);
    std::vector<int> filament_nozzle_map = {0}; // map only covers filament 0
    auto             group_opt           = LayeredNozzleGroupResult::create(filament_nozzle_map, nozzle_list, std::vector<unsigned int>{0});
    REQUIRE(group_opt.has_value());

    std::vector<unsigned int>              filament_lists  = {3}; // filament 3 resolves to no nozzle
    std::vector<std::vector<unsigned int>> layer_filaments = {{3}, {3}};
    std::vector<std::vector<std::vector<float>>> flush_matrix(2, {{0.f}}); // unused on the guard path
    std::vector<std::vector<unsigned int>> sequences;

    REQUIRE_NOTHROW(reorder_filaments_for_multi_nozzle_extruder(filament_lists, *group_opt, layer_filaments, flush_matrix, nullptr, &sequences));
    // Each layer still gets a valid sequence (its own filaments) — no reorder, no crash.
    REQUIRE(sequences.size() == layer_filaments.size());
    REQUIRE(sequences[0] == std::vector<unsigned int>{3});
    REQUIRE(sequences[1] == std::vector<unsigned int>{3});
}

// The round-robin build_multi_nozzle_group_result adapter was superseded by the
// nozzle-centric FilamentGroup engine (get_recommended_filament_maps now decides nozzle co-location
// by flush cost, not round-robin). The two former pipeline tests are dropped:
//   * H2C multi-nozzle physical-nozzle resolution (6-arg create) is covered above by the
//     "H2C multi-nozzle: filaments get distinct nozzles" case;
//   * the single-nozzle "nozzle id == extruder id" degradation is covered above by the
//     "Single-nozzle grouping" case (build_default_nozzle_list + 3-arg create is the exact path the
//     gate-closed branch and by-object fallback use);
//   * end-to-end H2C/H2D grouping co-location is now pinned by the filament_group golden suite
//     (tests/filament_group, config_b/config_c).

TEST_CASE("extruder_nozzle_stats round-trips through save/parse", "[ToolOrdering][H2C]")
{
    // The per-extruder nozzle inventory must survive save_extruder_nozzle_stats_to_string ->
    // get_extruder_nozzle_stats unchanged, so printer presets and 3mf projects persist it.
    std::vector<std::map<NozzleVolumeType, int>> stats = {
        {{nvtStandard, 1}},                   // extruder 0: single standard nozzle
        {{nvtStandard, 5}, {nvtHighFlow, 1}}, // extruder 1: 6-nozzle mixed cluster
    };
    REQUIRE(get_extruder_nozzle_stats(save_extruder_nozzle_stats_to_string(stats)) == stats);
}

// The filament-change-time model (MultiNozzleUtils::simulate_filament_change_time) is self-contained
// analytic code with no slicing-pipeline caller yet; these fixtures pin its numeric output so future
// changes and its first consumer (the filament_group golden harness) build on a locked model. Expected
// values are hand-traced through the AMS -> selector -> extruder transport model.
TEST_CASE("Filament-change-time model matches the BBS analytic simulation", "[MultiNozzle][H2C][ChangeTime]")
{
    using Catch::Matchers::WithinAbs;

    // Load/unload constants mirror the golden config_c change_time_params
    // (selector 1/1, standard 3/2): a selector move costs 1, a full AMS load 3 / unload 2.
    FilamentChangeTimeParams params;
    params.selector_load_time   = 1.0f;
    params.selector_unload_time = 1.0f;
    params.standard_load_time   = 3.0f;
    params.standard_unload_time = 2.0f;

    // One extruder carrying one physical nozzle (nozzle id == extruder id == 0).
    std::vector<NozzleInfo> nozzle_list(1);
    nozzle_list[0].diameter    = "0.4";
    nozzle_list[0].volume_type = nvtStandard;
    nozzle_list[0].extruder_id = 0;
    nozzle_list[0].group_id    = 0;

    // Two filaments in distinct AMS groups, printed in the order A, B, A on nozzle 0.
    std::vector<int> logical_filaments  = {0, 1};
    std::vector<int> group_of_filament  = {0, 1};
    std::vector<int> filament_change_seq = {0, 1, 0};
    std::vector<int> nozzle_change_seq   = {0, 0, 0};

    SECTION("no AMS pre-load: each change is a full AMS<->extruder transport")
    {
        auto r = simulate_filament_change_time(
            logical_filaments, nozzle_list, filament_change_seq, nozzle_change_seq,
            group_of_filament, params, /*ams_preload_enabled=*/{}, /*calc_sliced_time=*/true);
        // load0(3) + [unload0(2)+load1(3)] + [unload1(2)+load0(3)] = 13
        REQUIRE_THAT(r.actual_time, WithinAbs(13.0, 1e-6));
        // Single nozzle, no selector overlap => slicer estimate equals the actual time.
        REQUIRE_THAT(r.sliced_time, WithinAbs(13.0, 1e-6));
    }

    SECTION("AMS pre-load overlaps transport, shrinking the actual time")
    {
        std::vector<bool> preload = {true, true};
        auto r = simulate_filament_change_time(
            logical_filaments, nozzle_list, filament_change_seq, nozzle_change_seq,
            group_of_filament, params, preload, /*calc_sliced_time=*/false);
        // Pre-loading the next filament into the selector runs in parallel with the current
        // extruder move, so the selector<->extruder legs dominate: 3 + (1+1) + (1+1) = 7.
        REQUIRE_THAT(r.actual_time, WithinAbs(7.0, 1e-6));
    }

    SECTION("degenerate inputs return zero")
    {
        auto r = simulate_filament_change_time({}, nozzle_list, filament_change_seq,
                                               nozzle_change_seq, {}, params);
        REQUIRE_THAT(r.actual_time, WithinAbs(0.0, 1e-6));
        REQUIRE_THAT(r.sliced_time, WithinAbs(0.0, 1e-6));
    }
}

TEST_CASE("NozzleStatusRecorder tracks nozzle/extruder occupancy", "[MultiNozzle][H2C][ChangeTime]")
{
    NozzleStatusRecorder rec;
    REQUIRE(rec.is_nozzle_empty(0));
    REQUIRE(rec.get_filament_in_nozzle(0) == -1);
    REQUIRE(rec.get_nozzle_in_extruder(0) == -1);

    rec.set_nozzle_status(2, 5, 1); // nozzle 2 holds filament 5, mounted on extruder 1
    REQUIRE_FALSE(rec.is_nozzle_empty(2));
    REQUIRE(rec.get_filament_in_nozzle(2) == 5);
    REQUIRE(rec.get_nozzle_in_extruder(1) == 2);

    rec.clear_nozzle_status(2);
    REQUIRE(rec.is_nozzle_empty(2));
    REQUIRE(rec.get_filament_in_nozzle(2) == -1);
    // Clearing a nozzle leaves the extruder->nozzle association intact.
    REQUIRE(rec.get_nozzle_in_extruder(1) == 2);
}

TEST_CASE("Hybrid nozzle stats resolve to concrete volume types", "[ToolOrdering][H2C]")
{
    // Extruder 0 is Standard-only; extruder 1 carries a mixed Standard + High Flow inventory
    // (the "Hybrid" flow selection). The write-back pipeline persists get_volume_map(), so the
    // result must always carry concrete per-filament volume types, never the Hybrid seed.
    auto stats = get_extruder_nozzle_stats({"Standard#1", "Standard#1|High Flow#1"});
    REQUIRE(stats.size() == 2);
    REQUIRE(stats[1].size() == 2);

    std::vector<unsigned int> used_filaments = {0, 1, 2};
    std::vector<int> filament_map    = {0, 1, 1}; // 0-based extruder ids
    std::vector<int> volume_requests = {(int) nvtStandard, (int) nvtHighFlow, (int) nvtStandard};
    std::vector<int> nozzle_requests = {0, 1, 2}; // distinct logical nozzles

    auto group = LayeredNozzleGroupResult::create(used_filaments, filament_map, volume_requests, nozzle_requests, stats, 0.4f);
    REQUIRE(group.has_value());

    auto volume_map = group->get_volume_map();
    REQUIRE(volume_map == volume_requests);
    for (auto fid : used_filaments)
        REQUIRE(volume_map[fid] != (int) nvtHybrid);

    // The Hybrid seed itself matches no physical nozzle: such a request is unsatisfiable.
    std::vector<int> hybrid_requests = {(int) nvtStandard, (int) nvtHybrid, (int) nvtStandard};
    REQUIRE_FALSE(LayeredNozzleGroupResult::create(used_filaments, filament_map, hybrid_requests, nozzle_requests, stats, 0.4f).has_value());
}

TEST_CASE("update_used_filament_values merges only used filaments", "[ToolOrdering][H2C]")
{
    // The config write-back merges the engine's per-filament values over the config baseline:
    // used filaments adopt the engine value, unused filaments keep their config assignment.
    std::vector<int>          old_values = {1, 1, 2, 1};
    std::vector<int>          new_values = {2, 2, 1, 2};
    std::vector<unsigned int> used       = {0, 2};

    auto merged = FilamentGroupUtils::update_used_filament_values(old_values, new_values, used);
    REQUIRE(merged == std::vector<int>{2, 1, 1, 1});

    // No used filaments => the config baseline is returned untouched.
    REQUIRE(FilamentGroupUtils::update_used_filament_values(old_values, new_values, {}) == old_values);
}

TEST_CASE("Print config-index resolvers pick per-filament Hybrid slots", "[Print][H2C]")
{
    // A 2-extruder printer whose second extruder is Hybrid (Standard + High Flow nozzles).
    // The preset-style variant columns carry one column per (extruder x volume type); apply()
    // expands them to the 3-slot layout [e1-Std, e2-Std, e2-HF].
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#1", "Standard#1|High Flow#2"};
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etDirectDrive};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtStandard, nvtHybrid};
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive High Flow",
                                                                                 "Direct Drive Standard,Direct Drive High Flow"};
    config.option<ConfigOptionInts>("print_extruder_id", true)->values = {1, 1, 2, 2};
    config.option<ConfigOptionStrings>("print_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                  "Direct Drive Standard", "Direct Drive High Flow"};
    config.option<ConfigOptionFloats>("outer_wall_speed", true)->values = {30., 200., 50., 500.};

    // Three filaments: 0 -> extruder 1 (Std), 1 -> extruder 2 (Std), 2 -> extruder 2 (High Flow).
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {1.75, 1.75, 1.75};
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00", "#0000FF"};
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 2, 2};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {(int) nvtStandard, (int) nvtStandard, (int) nvtHighFlow};

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Print print;
    print.apply(model, config);

    // Stub grouping result mirroring the maps above: one nozzle per (extruder, volume type).
    std::vector<NozzleInfo> nozzle_list;
    {
        NozzleInfo n;
        n.diameter = "0.4";
        n.volume_type = nvtStandard; n.extruder_id = 0; n.group_id = 0; nozzle_list.push_back(n);
        n.volume_type = nvtStandard; n.extruder_id = 1; n.group_id = 1; nozzle_list.push_back(n);
        n.volume_type = nvtHighFlow; n.extruder_id = 1; n.group_id = 2; nozzle_list.push_back(n);
    }
    std::vector<unsigned int> used_filaments = {0, 1, 2};
    auto group = LayeredNozzleGroupResult::create(std::vector<int>{0, 1, 2}, nozzle_list, used_filaments);
    REQUIRE(group.has_value());
    print.set_nozzle_group_result(std::make_shared<LayeredNozzleGroupResult>(*group));

    // The write-back re-expands the config and refreshes the resolver caches.
    print.update_filament_maps_to_config({1, 2, 2}, {(int) nvtStandard, (int) nvtStandard, (int) nvtHighFlow}, {0, 1, 2});

    // The expansion must have produced the 3-slot layout the resolvers index into.
    const auto &region_config = print.default_region_config();
    REQUIRE(region_config.print_extruder_variant.values ==
            std::vector<std::string>({"Direct Drive Standard", "Direct Drive Standard", "Direct Drive High Flow"}));
    REQUIRE(region_config.print_extruder_id.values == std::vector<int>({1, 2, 2}));

    SECTION("each filament resolves to its own (extruder x volume type) slot") {
        REQUIRE(print.get_nozzle_config_index(0, 0) == 0); // extruder 1, Standard
        REQUIRE(print.get_nozzle_config_index(1, 0) == 1); // extruder 2, Standard
        REQUIRE(print.get_nozzle_config_index(2, 0) == 2); // extruder 2, High Flow
    }

    SECTION("without a group result the resolver falls back to the filament's extruder slot") {
        print.set_nozzle_group_result(nullptr);
        REQUIRE(print.get_nozzle_config_index(0, 0) == 0);
        REQUIRE(print.get_nozzle_config_index(1, 0) == 1);
        REQUIRE(print.get_nozzle_config_index(2, 0) == 1); // extruder slot, not the High Flow slot
    }
}

TEST_CASE("Regrouping or rewriting the filament maps changes the config-index generation", "[Print][H2C]")
{
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.apply(model, DynamicPrintConfig::full_print_config());

    size_t generation = print.config_index_generation();
    print.set_nozzle_group_result(nullptr);
    REQUIRE(print.config_index_generation() != generation);

    generation = print.config_index_generation();
    print.update_filament_maps_to_config({1}, {(int) nvtStandard}, {0});
    REQUIRE(print.config_index_generation() != generation);
}

TEST_CASE("Re-applying an unchanged config after slicing keeps the result valid", "[Print][H2C]")
{
    // apply() rebuilds m_config.filament_map_2 to the real per-filament slot map, while the
    // incoming full config only ever carries the ConfigDef default for it. The engine-derived
    // key must therefore be kept out of the apply diff: the GUI re-applies right after slicing
    // completes, and a phantom filament_map_2 diff would invalidate every freshly sliced result
    // on any multi-extruder printer.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#1", "Standard#1|High Flow#2"};
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etDirectDrive};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtStandard, nvtHybrid};
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive High Flow",
                                                                                 "Direct Drive Standard,Direct Drive High Flow"};
    config.option<ConfigOptionInts>("print_extruder_id", true)->values = {1, 1, 2, 2};
    config.option<ConfigOptionStrings>("print_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                  "Direct Drive Standard", "Direct Drive High Flow"};
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {1.75, 1.75, 1.75};
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00", "#0000FF"};
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 2, 2};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {(int) nvtStandard, (int) nvtStandard, (int) nvtHighFlow};

    Model model;
    ModelObject *object = model.add_object("cube", "", make_cube(20, 20, 20));
    object->add_instance()->set_offset(Vec3d(100., 100., 0.));

    Print print;
    print.apply(model, config);
    print.process();
    REQUIRE(print.is_step_done(psSlicingFinished));

    auto status = print.apply(model, config);
    REQUIRE(status != PrintBase::APPLY_STATUS_INVALIDATED);
    REQUIRE(print.is_step_done(psSlicingFinished));
}

TEST_CASE("A degenerate process variant map on a custom multi-extruder printer slices to a stable result", "[Print][Regression]")
{
    // Non-BBL multi-extruder printers get machine-scope variant columns synthesized on preset
    // load (extend_extruder_variant), but nothing ships process-scope print_extruder_id /
    // print_extruder_variant: presets and 3mf project configs carry the length-1 defaults. The
    // apply-time expansion must synthesize the process columns from extruder_variant_list;
    // otherwise the failed per-extruder lookups collapse the per-extruder retract overrides
    // during slicing and the post-slice re-apply invalidates every fresh result, forever.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_extruders(5);
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4, 0.4, 0.4, 0.4};
    // per-extruder machine values that a first-slot collapse would destroy
    config.option<ConfigOptionPercents>("retract_before_wipe", true)->values = {100., 70., 70., 70., 100.};
    config.option<ConfigOptionEnumsGeneric>("z_hop_types", true)->values = {zhtSlope, zhtNormal, zhtNormal, zhtNormal, zhtSlope};
    // filament presets carry the nullable override twins (all-nil = "no override"); they are what
    // routes the machine values through apply_override in the in-slice override recompute
    config.option<ConfigOptionPercentsNullable>("filament_retract_before_wipe", true)->values =
        std::vector<double>(5, ConfigOptionPercentsNullable::nil_value());
    config.option<ConfigOptionEnumsGenericNullable>("filament_z_hop_types", true)->values =
        std::vector<int>(5, ConfigOptionEnumsGenericNullable::nil_value());
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = std::vector<double>(5, 1.75);
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00", "#0000FF", "#FFFF00", "#00FFFF"};
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 2, 3, 4, 1};

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance()->set_offset(Vec3d(100., 100., 0.));

    Print print;
    print.apply(model, config);
    print.process();
    REQUIRE(print.is_step_done(psSlicingFinished));

    // BackgroundSlicingProcess reads the engine-computed maps back into the plate config after
    // slicing; the next apply overlays that written-back state.
    config.option<ConfigOptionInts>("filament_map", true)->values = print.get_filament_maps();
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = print.get_filament_volume_maps();
    config.option<ConfigOptionInts>("filament_nozzle_map", true)->values = print.get_filament_nozzle_maps();

    auto status = print.apply(model, config);
    REQUIRE(status == PrintBase::APPLY_STATUS_UNCHANGED);
    REQUIRE(print.is_step_done(psSlicingFinished));
    // the per-extruder machine values must survive the in-slice override recompute
    REQUIRE(print.config().retract_before_wipe.values == std::vector<double>({100., 70., 70., 70., 100.}));
    REQUIRE(print.config().z_hop_types.values == std::vector<int>({zhtSlope, zhtNormal, zhtNormal, zhtNormal, zhtSlope}));
}

TEST_CASE("normalize_nozzle_map_per_layer makes per-filament assignments gap-free", "[MultiNozzle][H2C][Dynamic]")
{
    SECTION("gaps inherit the last used nozzle, entries on used layers stay untouched") {
        // Filament 1 extrudes on layers 0 (nozzle 1) and 3 (nozzle 2); the planner leaves stale
        // entries on the layers in between.
        std::vector<std::vector<int>> maps = {
            {0, 1},
            {0, -1}, // filament 1 idle
            {0, -1}, // filament 1 idle
            {0, 2},
        };
        std::vector<std::vector<unsigned int>> filaments = {{0, 1}, {0}, {0}, {0, 1}};

        normalize_nozzle_map_per_layer(maps, filaments);

        REQUIRE(maps[0] == std::vector<int>({0, 1}));
        REQUIRE(maps[1] == std::vector<int>({0, 1})); // carried forward
        REQUIRE(maps[2] == std::vector<int>({0, 1})); // carried forward
        REQUIRE(maps[3] == std::vector<int>({0, 2})); // used layer untouched
    }

    SECTION("layers before a filament's first use inherit its first nozzle") {
        std::vector<std::vector<int>> maps = {
            {0, -1},
            {0, -1},
            {0, 3}, // filament 1 first extrudes here
        };
        std::vector<std::vector<unsigned int>> filaments = {{0}, {0}, {0, 1}};

        normalize_nozzle_map_per_layer(maps, filaments);

        REQUIRE(maps[0] == std::vector<int>({0, 3})); // back-filled
        REQUIRE(maps[1] == std::vector<int>({0, 3})); // back-filled
        REQUIRE(maps[2] == std::vector<int>({0, 3}));
    }

    SECTION("empty and ragged inputs are safe no-ops") {
        std::vector<std::vector<int>> empty_maps;
        std::vector<std::vector<unsigned int>> no_filaments;
        REQUIRE_NOTHROW(normalize_nozzle_map_per_layer(empty_maps, no_filaments));
        REQUIRE(empty_maps.empty());

        // Rows of different widths and a filament list shorter than the map list.
        std::vector<std::vector<int>> ragged = {{0}, {0, 1, 2}};
        std::vector<std::vector<unsigned int>> short_filaments = {{0}};
        REQUIRE_NOTHROW(normalize_nozzle_map_per_layer(ragged, short_filaments));
        REQUIRE(ragged[0] == std::vector<int>({0}));
    }

    SECTION("a single layer is left unchanged") {
        std::vector<std::vector<int>> maps = {{2, 1, 0}};
        std::vector<std::vector<unsigned int>> filaments = {{0, 1, 2}};
        normalize_nozzle_map_per_layer(maps, filaments);
        REQUIRE(maps[0] == std::vector<int>({2, 1, 0}));
    }
}

TEST_CASE("Stitched sequential blocks resolve per-layer after normalization", "[MultiNozzle][H2C][Dynamic]")
{
    // Shape of the sequential (by-object) stitch: two per-object plan blocks concatenated on one
    // global layer axis, where the second object's plan moves filament 1 to another physical
    // nozzle. After normalization the 4-arg create() must detect the migration (selector result)
    // and resolve stable ids inside each object's layer range.
    std::vector<NozzleInfo> nozzle_list;
    for (int g = 0; g < 3; ++g) {
        NozzleInfo n;
        n.diameter    = "0.4";
        n.volume_type = nvtStandard;
        n.extruder_id = (g == 0) ? 0 : 1;
        n.group_id    = g;
        nozzle_list.push_back(n);
    }

    // Object A (layers 0-1): filament 1 on nozzle 1, filament 0 idle until layer 1.
    // Object B (layers 2-3): filament 1 moved to nozzle 2.
    std::vector<std::vector<int>> stitched_maps = {
        {-1, 1},
        {0, 1},
        {0, 2},
        {0, 2},
    };
    std::vector<std::vector<unsigned int>> stitched_filaments = {{1}, {0, 1}, {0, 1}, {0, 1}};
    std::vector<unsigned int>              used_filaments     = {0, 1};

    normalize_nozzle_map_per_layer(stitched_maps, stitched_filaments);
    REQUIRE(stitched_maps[0] == std::vector<int>({0, 1})); // filament 0 back-filled to its first nozzle

    auto group_opt = LayeredNozzleGroupResult::create(stitched_maps, nozzle_list, used_filaments, stitched_filaments);
    REQUIRE(group_opt.has_value());
    auto &group = *group_opt;

    // A filament on two physical nozzles across the objects => selector result.
    REQUIRE(group.is_support_dynamic_nozzle_map());
    REQUIRE(group.get_nozzle_id(1, 0) == 1);
    REQUIRE(group.get_nozzle_id(1, 1) == 1);
    REQUIRE(group.get_nozzle_id(1, 2) == 2); // second object's range
    REQUIRE(group.get_nozzle_id(1, 3) == 2);
    // The default (out-of-range) map is the first layer's normalized row.
    REQUIRE(group.get_nozzle_id(0, 999) == 0);
    REQUIRE(group.get_nozzle_id(1, 999) == 1);
}

TEST_CASE("Sequential selector prints publish a stitched result and cache the plans", "[Print][H2C][Dynamic]")
{
    // By-object + smart filament assign: the by-object branch of Print::process must plan each
    // object with nozzle-status threading, cache the plans for the g-code export, stitch them
    // into the published print-wide result, and write the grouping result back to the config
    // once (per-object orderings must not churn the config).
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#1", "Standard#1|High Flow#2"};
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etDirectDrive};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtStandard, nvtStandard};
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive High Flow",
                                                                                 "Direct Drive Standard,Direct Drive High Flow"};
    config.option<ConfigOptionInts>("print_extruder_id", true)->values = {1, 1, 2, 2};
    config.option<ConfigOptionStrings>("print_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                  "Direct Drive Standard", "Direct Drive High Flow"};
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {1.75, 1.75};
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00"};
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 2};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {(int) nvtStandard, (int) nvtStandard};
    config.set_key_value("enable_filament_dynamic_map", new ConfigOptionBool(true));
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = FilamentMapMode::fmmAutoForFlush;
    config.option<ConfigOptionEnum<PrintSequence>>("print_sequence", true)->value = PrintSequence::ByObject;
    // Export validates flush_volumes_matrix as filaments^2 values per head.
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = std::vector<double>(8, 140.);
    config.option<ConfigOptionFloats>("flush_multiplier", true)->values = {1., 1.};

    Model model;
    ModelObject *object_a = model.add_object("cube_a", "", make_cube(20, 20, 20));
    ModelInstance *instance_a = object_a->add_instance();
    instance_a->set_offset(Vec3d(70., 100., 0.));
    ModelObject *object_b = model.add_object("cube_b", "", make_cube(20, 20, 20));
    object_b->config.set_key_value("extruder", new ConfigOptionInt(2));
    ModelInstance *instance_b = object_b->add_instance();
    instance_b->set_offset(Vec3d(150., 100., 0.));
    // The sequential instance ordering keys on arrange_order, which validate() assigns before
    // process() in the real pipeline (instances tying at 0 get dropped from the ordering);
    // initialize it here since the test drives process() directly.
    instance_a->arrange_order = 1;
    instance_b->arrange_order = 2;

    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.apply(model, config);
    REQUIRE(print.objects().size() == 2);
    print.process();
    REQUIRE(print.is_step_done(psSlicingFinished));

    auto result = print.get_layered_nozzle_group_result();
    REQUIRE(result != nullptr);
    // One cached plan per unique object, and a stitched layer axis spanning both objects.
    REQUIRE(print.sequential_dynamic_orderings().size() == 2);
    REQUIRE(result->get_layer_count() > 0);
    // The write-back mirrors the stitched result's extruder map.
    REQUIRE(print.config().filament_map.values == result->get_extruder_map(false));
    // The per-slot filament arrays stay label-consistent whether or not the stitched plan
    // actually migrated a filament (one slot per filament, plus one per extra variant).
    REQUIRE(print.config().filament_extruder_variant.values.size() == print.config().filament_self_index.values.size());
    REQUIRE(print.config().filament_self_index.values.size() >= print.config().filament_map.values.size());

    // Export must consume the cached plans and produce g-code without throwing.
    ScopedTemporaryFile gcode(".gcode");
    REQUIRE_NOTHROW(print.export_gcode(gcode.string(), nullptr, nullptr));
    REQUIRE(boost::filesystem::exists(gcode.path()));
}

TEST_CASE("Per-variant expansion gives migrating filaments one slot per variant", "[PrintConfig][H2C][Dynamic]")
{
    // The selector write-back rebuilds the filament arrays from the grouping result: a filament
    // that prints through several (extruder x volume type) variants keeps one slot per variant,
    // and every key grows in lockstep with the self-index / variant labels.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    // Extruder 1 Standard, extruder 2 Hybrid (Standard + High Flow): 3 nozzle slots, 2 extruders.
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etDirectDrive};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtStandard, nvtHybrid};
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive High Flow",
                                                                                 "Direct Drive Standard,Direct Drive High Flow"};
    config.option<ConfigOptionInts>("print_extruder_id", true)->values = {1, 1, 2, 2};
    config.option<ConfigOptionStrings>("print_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                  "Direct Drive Standard", "Direct Drive High Flow"};
    // Two filaments with superset arrays: one column per (filament x variant).
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 2};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {(int) nvtStandard, (int) nvtHighFlow};
    config.option<ConfigOptionInts>("filament_self_index", true)->values = {1, 1, 2, 2};
    config.option<ConfigOptionStrings>("filament_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                     "Direct Drive Standard", "Direct Drive High Flow"};
    config.option<ConfigOptionInts>("nozzle_temperature", true)->values = {220, 230, 240, 250};

    std::set<std::string> key_set = {"filament_self_index", "filament_extruder_variant", "nozzle_temperature"};

    auto make_use = [](ExtruderType et, NozzleVolumeType nvt, int extruder_id) {
        FilamentVariantUse use;
        use.extruder_type      = et;
        use.nozzle_volume_type = nvt;
        use.extruder_id        = extruder_id;
        return use;
    };

    SECTION("a migrating filament expands, machine slots track each output slot") {
        std::unordered_map<int, std::vector<FilamentVariantUse>> uses;
        uses[0] = {make_use(etDirectDrive, nvtStandard, 0), make_use(etDirectDrive, nvtHighFlow, 1)};
        uses[1] = {make_use(etDirectDrive, nvtHighFlow, 1)};
        std::vector<int> slot_machine_indices;
        config.update_filament_config_values_for_multiple_extruders(config, uses, 2, 3, key_set,
                                                                    "filament_self_index", "filament_extruder_variant",
                                                                    &slot_machine_indices);
        REQUIRE(config.option<ConfigOptionInts>("filament_self_index")->values == std::vector<int>{1, 1, 2});
        REQUIRE(config.option<ConfigOptionStrings>("filament_extruder_variant")->values ==
                std::vector<std::string>({"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive High Flow"}));
        REQUIRE(config.option<ConfigOptionInts>("nozzle_temperature")->values == std::vector<int>{220, 230, 250});
        // Slot 0 backs onto extruder 1 Standard; slots 1-2 onto extruder 2 High Flow.
        REQUIRE(slot_machine_indices == std::vector<int>{0, 3, 3});
    }

    SECTION("filaments absent from the uses fall back to their static assignment") {
        std::unordered_map<int, std::vector<FilamentVariantUse>> uses;
        uses[0] = {make_use(etDirectDrive, nvtStandard, 0)};
        // Filament 1 unrouted: filament_map -> extruder 2 (Hybrid) -> volume map -> High Flow.
        config.update_filament_config_values_for_multiple_extruders(config, uses, 2, 3, key_set,
                                                                    "filament_self_index", "filament_extruder_variant");
        REQUIRE(config.option<ConfigOptionInts>("filament_self_index")->values == std::vector<int>{1, 2});
        REQUIRE(config.option<ConfigOptionInts>("nozzle_temperature")->values == std::vector<int>{220, 250});
    }

    SECTION("a mis-sized filament_volume_map is ignored") {
        config.option<ConfigOptionInts>("filament_volume_map", true)->values = {(int) nvtHighFlow};
        std::unordered_map<int, std::vector<FilamentVariantUse>> uses;
        uses[0] = {make_use(etDirectDrive, nvtStandard, 0)};
        // Unrouted filament 1 keeps the extruder's own typing (Hybrid folds to Standard).
        config.update_filament_config_values_for_multiple_extruders(config, uses, 2, 3, key_set,
                                                                    "filament_self_index", "filament_extruder_variant");
        REQUIRE(config.option<ConfigOptionInts>("nozzle_temperature")->values == std::vector<int>{220, 240});
    }
}

TEST_CASE("Selector write-back expands migrating filaments and survives re-apply", "[Print][H2C][Dynamic]")
{
    // A filament the per-layer plan moves between nozzle variants must end up with one config
    // slot per variant (so per-layer temperatures/retractions resolve correctly), the extruder
    // retract overrides must key each slot to its own variant's machine value, and an unchanged
    // re-apply must reproduce the expansion instead of trimming it back to one slot per
    // filament — a trim-back would diff the freshly written values and invalidate the result.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#1", "Standard#1|High Flow#2"};
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etDirectDrive};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtStandard, nvtHybrid};
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive High Flow",
                                                                                 "Direct Drive Standard,Direct Drive High Flow"};
    config.option<ConfigOptionInts>("print_extruder_id", true)->values = {1, 1, 2, 2};
    config.option<ConfigOptionStrings>("print_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                  "Direct Drive Standard", "Direct Drive High Flow"};
    // Three filaments: 0 -> extruder 1 (Std), 1 -> extruder 2 (Std), 2 -> extruder 2, migrating
    // Standard -> High Flow between layers. Superset arrays: one column per (filament x variant).
    // filament_type must be sized to the filament count: the variant-use collection (like the
    // full-config producers) keys the per-filament loop on it.
    config.option<ConfigOptionStrings>("filament_type", true)->values = {"PLA", "PLA", "PLA"};
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {1.75, 1.75, 1.75};
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00", "#0000FF"};
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 2, 2};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {(int) nvtStandard, (int) nvtStandard, (int) nvtStandard};
    config.option<ConfigOptionInts>("filament_self_index", true)->values = {1, 1, 2, 2, 3, 3};
    config.option<ConfigOptionStrings>("filament_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                     "Direct Drive Standard", "Direct Drive High Flow",
                                                                                     "Direct Drive Standard", "Direct Drive High Flow"};
    config.option<ConfigOptionInts>("nozzle_temperature", true)->values = {200, 210, 220, 230, 240, 250};
    // The migrating filament's Standard column is nil, so the override merge must fall back to
    // the machine value of the Standard slot (not the High Flow one).
    config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values =
        {0.5, 0.5, 0.6, 0.6, ConfigOptionFloatsNullable::nil_value(), 1.2};
    config.option<ConfigOptionFloats>("retraction_length", true)->values = {0.8, 0.9, 1.0, 1.1};

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Print print;
    print.apply(model, config);

    // Stub grouping result: nozzles as in the resolver test; filament 2 prints on the Standard
    // nozzle at layer 0 and on the High Flow nozzle at layer 1.
    std::vector<NozzleInfo> nozzle_list;
    {
        NozzleInfo n;
        n.diameter = "0.4";
        n.volume_type = nvtStandard; n.extruder_id = 0; n.group_id = 0; nozzle_list.push_back(n);
        n.volume_type = nvtStandard; n.extruder_id = 1; n.group_id = 1; nozzle_list.push_back(n);
        n.volume_type = nvtHighFlow; n.extruder_id = 1; n.group_id = 2; nozzle_list.push_back(n);
    }
    std::vector<std::vector<int>>          layer_maps = {{0, 1, 1}, {0, 1, 2}};
    std::vector<std::vector<unsigned int>> layer_seqs = {{0, 1, 2}, {0, 1, 2}};
    auto group = LayeredNozzleGroupResult::create(layer_maps, nozzle_list, {0, 1, 2}, layer_seqs);
    REQUIRE(group.has_value());
    REQUIRE(group->is_support_dynamic_nozzle_map());
    print.set_nozzle_group_result(std::make_shared<LayeredNozzleGroupResult>(*group));

    print.update_to_config_by_nozzle_group_result(*group);

    // Filament 2 holds two slots (Standard + High Flow), everything in lockstep.
    REQUIRE(print.config().filament_map.values == group->get_extruder_map(false));
    REQUIRE(print.config().filament_self_index.values == std::vector<int>{1, 2, 3, 3});
    REQUIRE(print.config().nozzle_temperature.values == std::vector<int>{200, 220, 240, 250});
    // The layer-aware resolver picks the slot matching each layer's variant.
    REQUIRE(print.get_filament_config_indx(2, 0) == 2);
    REQUIRE(print.get_filament_config_indx(2, 1) == 3);
    // Retract overrides: non-nil slots take the filament value; the nil Standard slot of the
    // migrating filament falls back to its own variant's machine value.
    const auto &machine_retract = print.full_print_config().option<ConfigOptionFloats>("retraction_length")->values;
    int f2_std_machine_slot = print.full_print_config().get_index_for_extruder(2, "print_extruder_id", etDirectDrive, nvtStandard,
                                                                               "print_extruder_variant");
    REQUIRE(f2_std_machine_slot >= 0);
    const std::vector<double> merged_retract = print.config().retraction_length.values;
    REQUIRE(merged_retract.size() == 4);
    REQUIRE_THAT(merged_retract[0], Catch::Matchers::WithinAbs(0.5, 1e-9));
    REQUIRE_THAT(merged_retract[1], Catch::Matchers::WithinAbs(0.6, 1e-9));
    REQUIRE_THAT(merged_retract[2], Catch::Matchers::WithinAbs(machine_retract[f2_std_machine_slot], 1e-9));
    REQUIRE_THAT(merged_retract[3], Catch::Matchers::WithinAbs(1.2, 1e-9));

    // Re-apply the unchanged config: the persisted result must reproduce the exact expansion.
    auto status = print.apply(model, config);
    REQUIRE(status != PrintBase::APPLY_STATUS_INVALIDATED);
    REQUIRE(print.config().filament_self_index.values == std::vector<int>{1, 2, 3, 3});
    REQUIRE(print.config().nozzle_temperature.values == std::vector<int>{200, 220, 240, 250});
    REQUIRE(print.config().retraction_length.values == merged_retract);
}

TEST_CASE("Filaments ordered after a migrator shift columns and the resolver tracks them", "[Print][H2C][Dynamic]")
{
    // When a mid-list filament expands to two columns, every later filament's values move one
    // column to the right — a raw get_at(filament_id) lands in the migrator's second column.
    // The layer-aware resolver must return the shifted column for both the expanded filament
    // arrays and the merged machine overrides.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#1", "Standard#1|High Flow#2"};
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etDirectDrive};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtStandard, nvtHybrid};
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive High Flow",
                                                                                 "Direct Drive Standard,Direct Drive High Flow"};
    config.option<ConfigOptionInts>("print_extruder_id", true)->values = {1, 1, 2, 2};
    config.option<ConfigOptionStrings>("print_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                  "Direct Drive Standard", "Direct Drive High Flow"};
    // Three filaments: 0 -> extruder 1 (Std), 1 -> extruder 2, migrating Standard -> High Flow
    // between layers, 2 -> extruder 2 (Std) — ordered AFTER the migrator.
    config.option<ConfigOptionStrings>("filament_type", true)->values = {"PLA", "PLA", "PLA"};
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {1.75, 1.75, 1.75};
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00", "#0000FF"};
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 2, 2};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {(int) nvtStandard, (int) nvtStandard, (int) nvtStandard};
    config.option<ConfigOptionInts>("filament_self_index", true)->values = {1, 1, 2, 2, 3, 3};
    config.option<ConfigOptionStrings>("filament_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                     "Direct Drive Standard", "Direct Drive High Flow",
                                                                                     "Direct Drive Standard", "Direct Drive High Flow"};
    config.option<ConfigOptionInts>("nozzle_temperature", true)->values = {200, 210, 220, 230, 240, 250};
    config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = {0.5, 0.5, 0.7, 0.9, 1.4, 1.4};
    config.option<ConfigOptionFloats>("retraction_length", true)->values = {0.8, 0.9, 1.0, 1.1};
    config.option<ConfigOptionFloats>("fan_max_speed", true)->values = {10, 10, 20, 60, 30, 30};
    config.option<ConfigOptionInts>("additional_cooling_fan_speed", true)->values = {1, 1, 2, 6, 3, 3};
    config.option<ConfigOptionInts>("nozzle_temperature_range_high", true)->values = {230, 230, 240, 280, 250, 250};

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Print print;
    print.apply(model, config);

    std::vector<NozzleInfo> nozzle_list;
    {
        NozzleInfo n;
        n.diameter = "0.4";
        n.volume_type = nvtStandard; n.extruder_id = 0; n.group_id = 0; nozzle_list.push_back(n);
        n.volume_type = nvtStandard; n.extruder_id = 1; n.group_id = 1; nozzle_list.push_back(n);
        n.volume_type = nvtHighFlow; n.extruder_id = 1; n.group_id = 2; nozzle_list.push_back(n);
    }
    // Filament 1: Standard nozzle on layer 0, High Flow nozzle on layer 1; filament 2 stays Standard.
    std::vector<std::vector<int>>          layer_maps = {{0, 1, 1}, {0, 2, 1}};
    std::vector<std::vector<unsigned int>> layer_seqs = {{0, 1, 2}, {0, 1, 2}};
    auto group = LayeredNozzleGroupResult::create(layer_maps, nozzle_list, {0, 1, 2}, layer_seqs);
    REQUIRE(group.has_value());
    REQUIRE(group->is_support_dynamic_nozzle_map());
    print.set_nozzle_group_result(std::make_shared<LayeredNozzleGroupResult>(*group));

    print.update_to_config_by_nozzle_group_result(*group);

    // Filament 1 holds columns 1-2; filament 2's values shift to column 3.
    REQUIRE(print.config().filament_self_index.values == std::vector<int>{1, 2, 2, 3});
    REQUIRE(print.config().nozzle_temperature.values == std::vector<int>{200, 220, 230, 240});
    // The migrator resolves per layer to its two columns.
    REQUIRE(print.get_filament_config_indx(1, 0) == 1);
    REQUIRE(print.get_filament_config_indx(1, 1) == 2);
    // The filament after it no longer lives at its raw index on any layer.
    REQUIRE(print.get_filament_config_indx(2, 0) == 3);
    REQUIRE(print.get_filament_config_indx(2, 1) == 3);
    // Merged machine override: filament 2's value sits in the shifted column, while a raw
    // get_at(2) would read the migrator's High Flow column.
    const std::vector<double> merged = print.config().retraction_length.values;
    REQUIRE(merged.size() == 4);
    REQUIRE_THAT(merged[3], Catch::Matchers::WithinAbs(1.4, 1e-9));
    REQUIRE_THAT(merged[2], Catch::Matchers::WithinAbs(0.9, 1e-9));

    // The cooling and temperature range options follow the variant as well.
    const PrintConfig &resolved = print.config();
    REQUIRE(resolved.fan_max_speed.values == std::vector<double>{10, 20, 60, 30});
    CHECK(resolved.fan_max_speed.get_at(print.get_filament_config_indx(1, 0)) == 20);
    CHECK(resolved.fan_max_speed.get_at(print.get_filament_config_indx(1, 1)) == 60);
    CHECK(resolved.additional_cooling_fan_speed.get_at(print.get_filament_config_indx(2, 1)) == 3);
    CHECK(resolved.nozzle_temperature_range_high.get_at(print.get_filament_config_indx(2, 1)) == 250);
    // The auxiliary fan maximum takes every variant of the filaments used, and only theirs.
    ToolOrdering ordering;
    ordering.layer_tools().emplace_back(0.2);
    ordering.layer_tools().back().extruders = {0, 2};
    CHECK(ordering.cal_max_additional_fan(resolved) == 3);
    ordering.layer_tools().back().extruders = {1};
    CHECK(ordering.cal_max_additional_fan(resolved) == 6);
}

TEST_CASE("Selector slicing keeps the result valid across re-apply", "[Print][H2C][Dynamic]")
{
    // The dynamic counterpart of the static re-apply test above: a full process() run through
    // the selector branch (whatever grouping it settles on) must leave the config in a state
    // the next apply reproduces without invalidating the freshly sliced result.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#1", "Standard#1|High Flow#2"};
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etDirectDrive};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtStandard, nvtHybrid};
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive High Flow",
                                                                                 "Direct Drive Standard,Direct Drive High Flow"};
    config.option<ConfigOptionInts>("print_extruder_id", true)->values = {1, 1, 2, 2};
    config.option<ConfigOptionStrings>("print_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                  "Direct Drive Standard", "Direct Drive High Flow"};
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {1.75, 1.75, 1.75};
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00", "#0000FF"};
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 2, 2};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {(int) nvtStandard, (int) nvtStandard, (int) nvtHighFlow};
    config.set_key_value("enable_filament_dynamic_map", new ConfigOptionBool(true));
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = FilamentMapMode::fmmAutoForFlush;

    Model model;
    ModelObject *object = model.add_object("cube", "", make_cube(20, 20, 20));
    object->add_instance()->set_offset(Vec3d(100., 100., 0.));

    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.apply(model, config);
    print.process();
    REQUIRE(print.is_step_done(psSlicingFinished));

    auto status = print.apply(model, config);
    REQUIRE(status != PrintBase::APPLY_STATUS_INVALIDATED);
    REQUIRE(print.is_step_done(psSlicingFinished));
}

TEST_CASE("parse_cyclic_order parses user cyclic toolchange sequences", "[ToolOrdering][Cyclic]")
{
    // Filament numbers are 1-based in the UI; the parser returns 0-based indices.
    SECTION("well-formed sequence") {
        REQUIRE(parse_cyclic_order("3,2,1,4", 4) == std::vector<unsigned int>({2, 1, 0, 3}));
    }

    SECTION("surrounding whitespace is tolerated") {
        REQUIRE(parse_cyclic_order(" 3 , 2 ,1, 4 ", 4) == std::vector<unsigned int>({2, 1, 0, 3}));
    }

    SECTION("out-of-range and non-positive entries are dropped") {
        // 0 is below the 1-based range, 5 is above it for a 4-filament setup, -1 is invalid.
        REQUIRE(parse_cyclic_order("0,5,-1,2", 4) == std::vector<unsigned int>({1}));
    }

    SECTION("duplicates keep only the first occurrence") {
        REQUIRE(parse_cyclic_order("2,2,1,2", 4) == std::vector<unsigned int>({1, 0}));
    }

    SECTION("garbage tokens are ignored") {
        REQUIRE(parse_cyclic_order("3,abc,,2,x1", 4) == std::vector<unsigned int>({2, 1}));
    }

    SECTION("tokens that only start with a number are ignored") {
        // "2x" must be dropped rather than parsed as filament 2.
        REQUIRE(parse_cyclic_order("3,2x,1", 4) == std::vector<unsigned int>({2, 0}));
    }

    SECTION("empty string yields an empty order") {
        REQUIRE(parse_cyclic_order("", 4).empty());
    }

    SECTION("a partial sequence only names the filaments it lists") {
        REQUIRE(parse_cyclic_order("3,1", 4) == std::vector<unsigned int>({2, 0}));
    }
}

namespace {
// One AMS slot in the raw per-tray shape the device reports it.
DynamicPrintConfig make_tray(const std::string &colour, const std::string &type, const std::string &tray_name,
                             bool is_support, const std::string &filament_id)
{
    DynamicPrintConfig tray;
    tray.set_key_value("filament_colour", new ConfigOptionStrings{colour});
    tray.set_key_value("filament_type", new ConfigOptionStrings{type});
    tray.set_key_value("tray_name", new ConfigOptionStrings{tray_name});
    tray.set_key_value("filament_is_support", new ConfigOptionBools{is_support});
    tray.set_key_value("filament_id", new ConfigOptionStrings{filament_id});
    return tray;
}

// The same slot plus the keys the grouping does not consume: remaining amount, temperatures, the
// change counters and the tray tags.
DynamicPrintConfig with_volatile_keys(DynamicPrintConfig tray, double remaining, int temperature, bool changed)
{
    tray.set_key_value("remaining", new ConfigOptionFloats{remaining});
    tray.set_key_value("nozzle_temperature", new ConfigOptionInts{temperature});
    tray.set_key_value("filament_changed", new ConfigOptionBools{changed});
    tray.set_key_value("tag_uid", new ConfigOptionStrings{"0123456789ABCDEF"});
    tray.set_key_value("filament_exist", new ConfigOptionBools{changed});
    return tray;
}

// An AMS inventory payload: outer index = extruder, inner = that extruder's slots in slot order.
using AmsPayload = std::vector<std::vector<DynamicPrintConfig>>;

bool filaments_changed(const AmsPayload &old_payload, const AmsPayload &new_payload)
{
    return FilamentGroupUtils::machine_filaments_changed(old_payload, new_payload);
}
} // namespace

// The filament grouping is invalidated by a change of the device's material inventory; a polled
// inventory that reports the same materials must leave the grouping alone.
TEST_CASE("An unchanged AMS inventory reports no filament change", "[ToolOrdering][FilamentGroup][Regression]")
{
    const AmsPayload payload = {
        {make_tray("#161616", "PLA", "A1", false, "GFL99"), make_tray("#FFFFFF", "PETG", "A2", false, "GFG99")},
        {make_tray("#F95D73", "PLA", "Ext", false, "GFL99")},
    };

    CHECK_FALSE(filaments_changed(payload, payload));
}

TEST_CASE("A tray colour change reports a filament change", "[ToolOrdering][FilamentGroup][Regression]")
{
    const AmsPayload before = {
        {make_tray("#161616", "PLA", "A1", false, "GFL99")},
        {make_tray("#F95D73", "PLA", "Ext", false, "GFL99")},
    };
    AmsPayload after = before;
    after[0][0]      = make_tray("#00FFFF", "PLA", "A1", false, "GFL99");

    CHECK(filaments_changed(before, after));
}

TEST_CASE("Changing only volatile AMS slot keys reports no filament change", "[ToolOrdering][FilamentGroup][Regression]")
{
    const AmsPayload before = {
        {make_tray("#161616", "PLA", "A1", false, "GFL99"), make_tray("#FFFFFF", "PETG", "A2", false, "GFG99")},
    };
    AmsPayload after = before;
    after[0][0]      = with_volatile_keys(before[0][0], 92., 220, true);
    after[0][1]      = with_volatile_keys(before[0][1], 3., 250, true);

    REQUIRE(after[0][0].has("remaining"));
    REQUIRE(after[0][0].has("nozzle_temperature"));
    REQUIRE(after[0][0].has("filament_changed"));
    REQUIRE(after[0][0].has("tag_uid"));
    REQUIRE(after[0][0].has("filament_exist"));

    CHECK_FALSE(filaments_changed(before, after));
}

TEST_CASE("A filament sub-type change reports a filament change", "[ToolOrdering][FilamentGroup][Regression]")
{
    // Same colour and type, a different preset id: PLA Translucent instead of Generic PLA.
    const AmsPayload before = {{make_tray("#161616", "PLA", "A1", false, "GFL99")}};
    AmsPayload after        = before;
    after[0][0]             = make_tray("#161616", "PLA", "A1", false, "GFA17");

    CHECK(filaments_changed(before, after));
}

TEST_CASE("Moving a tray to the external spool reports a filament change", "[ToolOrdering][FilamentGroup][Regression]")
{
    // The tray name tells an AMS slot ("A1") from the external spool ("Ext"); the same filament
    // loaded in either place groups differently.
    const AmsPayload in_ams = {{make_tray("#F95D73", "PLA", "A1", false, "GFL99")}};
    const AmsPayload on_ext = {{make_tray("#F95D73", "PLA", "Ext", false, "GFL99")}};

    CHECK(filaments_changed(in_ams, on_ext));
    CHECK(filaments_changed(on_ext, in_ams));
}

TEST_CASE("A tray losing its support flag reports a filament change", "[ToolOrdering][FilamentGroup][Regression]")
{
    const AmsPayload support    = {{make_tray("#FFFFFF", "PLA", "A1", true, "GFL99")}};
    const AmsPayload not_support = {{make_tray("#FFFFFF", "PLA", "A1", false, "GFL99")}};

    CHECK(filaments_changed(support, not_support));
}

TEST_CASE("Swapping two AMS slot positions reports a filament change", "[ToolOrdering][FilamentGroup][Regression]")
{
    // The grouping keys slots by position, so two swapped trays are a different inventory even
    // though the set of loaded materials is the same.
    const AmsPayload before = {
        {make_tray("#161616", "PLA", "A1", false, "GFL99"), make_tray("#FFFFFF", "PLA", "A2", false, "GFL99")},
    };
    AmsPayload after = before;
    after[0][0]      = before[0][1];
    after[0][1]      = before[0][0];

    CHECK(filaments_changed(before, after));
}

TEST_CASE("Adding an AMS tray reports a filament change", "[ToolOrdering][FilamentGroup][Regression]")
{
    const AmsPayload two_trays = {
        {make_tray("#161616", "PLA", "A1", false, "GFL99"), make_tray("#FFFFFF", "PLA", "A2", false, "GFL99")},
    };
    const AmsPayload one_tray = {{make_tray("#161616", "PLA", "A1", false, "GFL99")}};

    CHECK(filaments_changed(one_tray, two_trays));
    CHECK(filaments_changed(two_trays, one_tray));
}

TEST_CASE("An empty AMS inventory reports no filament change", "[ToolOrdering][FilamentGroup][Regression]")
{
    const AmsPayload filled = {{make_tray("#161616", "PLA", "A1", false, "GFL99")}};

    // No payload at all is "the device has not reported yet", in either direction.
    CHECK_FALSE(filaments_changed(AmsPayload{}, filled));
    CHECK_FALSE(filaments_changed(filled, AmsPayload{}));

    // A reported slot with no colour is still a reported tray, so it counts as inventory: a connected
    // device that reports empty slots is not "unknown", and losing a filament there is a change.
    CHECK(filaments_changed(AmsPayload{{make_tray("", "PLA", "A1", false, "GFL99")}}, filled));
}

TEST_CASE("An AMS slot missing a projected key is ignored by the inventory comparison", "[ToolOrdering][FilamentGroup][Regression]")
{
    const DynamicPrintConfig keeper = make_tray("#FFFFFF", "PLA", "A2", false, "GFL99");

    SECTION("no tray name") {
        // A slot that names no tray cannot be placed in the AMS, so its colour is not inventory.
        DynamicPrintConfig recoloured = make_tray("#00FFFF", "PLA", "A1", false, "GFL99");
        REQUIRE(recoloured.erase("tray_name"));
        DynamicPrintConfig unnamed = make_tray("#161616", "PLA", "A1", false, "GFL99");
        REQUIRE(unnamed.erase("tray_name"));

        CHECK_FALSE(filaments_changed(AmsPayload{{unnamed, keeper}}, AmsPayload{{recoloured, keeper}}));
    }

    SECTION("empty tray name") {
        const AmsPayload before = {{make_tray("#161616", "PLA", "", false, "GFL99"), keeper}};
        const AmsPayload after  = {{make_tray("#00FFFF", "PLA", "", false, "GFL99"), keeper}};

        CHECK_FALSE(filaments_changed(before, after));
    }

    SECTION("no filament type") {
        DynamicPrintConfig retyped = make_tray("#00FFFF", "PLA", "A1", false, "GFL99");
        REQUIRE(retyped.erase("filament_type"));
        DynamicPrintConfig untyped = make_tray("#161616", "PLA", "A1", false, "GFL99");
        REQUIRE(untyped.erase("filament_type"));

        CHECK_FALSE(filaments_changed(AmsPayload{{untyped, keeper}}, AmsPayload{{retyped, keeper}}));
    }

    SECTION("no colour") {
        const AmsPayload before = {{make_tray("", "PLA", "A1", false, "GFL99"), keeper}};
        const AmsPayload after  = {{make_tray("", "PETG", "A1", false, "GFL99"), keeper}};

        CHECK_FALSE(filaments_changed(before, after));
    }
}

TEST_CASE("Different extruder counts are compared bucket by bucket", "[ToolOrdering][FilamentGroup][Regression]")
{
    const DynamicPrintConfig tray = make_tray("#161616", "PLA", "A1", false, "GFL99");

    SECTION("a further extruder holding a tray is a change") {
        const AmsPayload two_extruders = {{tray}, {tray}};
        AmsPayload       three_extruders = two_extruders;
        three_extruders.push_back({make_tray("#FFFFFF", "PETG", "A2", false, "GFG99")});

        CHECK(filaments_changed(two_extruders, three_extruders));
        CHECK(filaments_changed(three_extruders, two_extruders));
    }

    SECTION("a second extruder that gains a tray is a change") {
        // The projection always keeps two buckets, so a one-extruder payload still has an empty
        // second bucket to differ from.
        CHECK(filaments_changed(AmsPayload{{tray}}, AmsPayload{{tray}, {tray}}));
    }

    SECTION("an extruder that holds no tray is the same as a missing one") {
        CHECK_FALSE(filaments_changed(AmsPayload{{tray}}, AmsPayload{{tray}, {}}));
    }
}

namespace {
// A printer with `extruders` single-nozzle extruders, four slots each and the first the master, printing
// filaments of the given types, where any filament change flushes 100.
DynamicPrintConfig several_extruder_config(int extruders, const std::vector<std::string> &types)
{
    const size_t n = types.size();
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_extruders(extruders);
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = std::vector<double>(extruders, 0.4);
    config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count", true)->values = std::vector<int>(extruders, 1);
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = std::vector<std::string>(extruders, "Standard#1");
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = std::vector<int>(extruders, etDirectDrive);
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = std::vector<int>(extruders, nvtStandard);
    config.option<ConfigOptionStrings>("extruder_ams_count", true)->values = std::vector<std::string>(extruders, "1#0|4#1");
    config.option<ConfigOptionInt>("master_extruder_id", true)->value = 1;

    const std::vector<std::string> palette = {"#FF0000", "#00FF00", "#0000FF", "#FFFF00", "#00FFFF", "#FF00FF"};
    config.option<ConfigOptionStrings>("filament_colour", true)->values = std::vector<std::string>(palette.begin(), palette.begin() + n);
    config.option<ConfigOptionStrings>("filament_type", true)->values = types;
    config.option<ConfigOptionBools>("filament_is_support", true)->values = std::vector<unsigned char>(n, 0);
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = std::vector<double>(n, 1.75);
    config.option<ConfigOptionInts>("filament_map", true)->values = std::vector<int>(n, 1);
    std::vector<double> flush;
    for (int extruder = 0; extruder < extruders; ++extruder)
        for (size_t from = 0; from < n; ++from)
            for (size_t to = 0; to < n; ++to)
                flush.push_back(from == to ? 0. : 100.);
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = flush;
    config.option<ConfigOptionFloats>("flush_multiplier", true)->values = std::vector<double>(extruders, 1.);
    return config;
}

// Groups for least flush with every filament printed on each of three layers.
MultiNozzleUtils::LayeredNozzleGroupResult group_every_layer(const DynamicPrintConfig &config, const std::vector<std::set<int>> &physical_unprintables = {})
{
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.apply(model, config);
    print.set_machine(Machine::from_bambu_flag(true));
    std::vector<unsigned int> filaments(config.option<ConfigOptionStrings>("filament_type")->values.size());
    std::iota(filaments.begin(), filaments.end(), 0u);
    return ToolOrdering::get_recommended_filament_maps({filaments, filaments, filaments}, &print, FilamentMapMode::fmmAutoForFlush,
                                                       physical_unprintables, {});
}
} // namespace

TEST_CASE("Grouping on more than two extruders keeps a filament off every extruder it cannot print on", "[ToolOrdering]")
{
    const int extruders = GENERATE(3, 4);
    // The one filament cannot print on any extruder but the last.
    std::vector<std::set<int>> physical_unprintables(extruders - 1, std::set<int>{0});

    auto result = group_every_layer(several_extruder_config(extruders, {"PLA"}), physical_unprintables);

    REQUIRE(result.get_extruder_id(0) == extruders - 1);
}

TEST_CASE("Grouping on more than two extruders prints TPU alone on the master and spreads the rest over the others", "[ToolOrdering]")
{
    const int extruders = GENERATE(3, 4);

    auto result = group_every_layer(several_extruder_config(extruders, {"TPU", "PLA", "PLA"}));

    REQUIRE(result.get_extruder_id(0) == 0);
    REQUIRE(result.get_extruder_id(1) != 0);
    REQUIRE(result.get_extruder_id(2) != 0);
    // Separate extruders save the change between the two PLAs.
    REQUIRE(result.get_extruder_id(1) != result.get_extruder_id(2));
}

TEST_CASE("Grouping on more than two extruders keeps TPU off a master it cannot print on", "[ToolOrdering]")
{
    const int extruders = GENERATE(3, 4);
    const std::vector<std::set<int>> physical_unprintables = {{0}};

    auto result = group_every_layer(several_extruder_config(extruders, {"TPU", "PLA"}), physical_unprintables);

    REQUIRE(result.get_extruder_id(0) > 0);
    REQUIRE(result.get_extruder_id(0) < extruders);
}

TEST_CASE("Flush reorder sequences the filaments of every extruder group", "[ToolOrdering]")
{
    const int extruders = GENERATE(3, 4);
    std::vector<unsigned int> filaments(extruders);
    std::iota(filaments.begin(), filaments.end(), 0u);
    std::vector<int> maps(filaments.begin(), filaments.end()); // filament n on extruder n
    FlushMatrix flush(extruders, std::vector<float>(extruders, 100.f));
    for (int f = 0; f < extruders; ++f)
        flush[f][f] = 0.f;

    std::vector<std::vector<unsigned int>> sequences;
    reorder_filaments_for_minimum_flush_volume(filaments, maps, {filaments, filaments}, std::vector<FlushMatrix>(extruders, flush),
                                               std::nullopt, &sequences);

    REQUIRE(sequences.size() == 2);
    for (auto layer_sequence : sequences) {
        std::sort(layer_sequence.begin(), layer_sequence.end());
        CHECK(layer_sequence == filaments);
    }
    // A layer starts on the extruder the layer below ended on.
    REQUIRE(sequences[1].front() == sequences[0].back());
}

TEST_CASE("Unprintable limits keep each filament at least one extruder", "[ToolOrdering]")
{
    // Filament 6 cannot print anywhere, and filament 5's geometric limit on 2 would leave it no extruder
    // after its physical limits on 0 and 1.
    std::vector<std::set<int>> physical   = {{5, 6}, {5, 6}, {6}};
    std::vector<std::set<int>> geometric  = {{}, {}, {5}};
    std::vector<std::set<int>> limits;

    REQUIRE_FALSE(FilamentGroupUtils::collect_unprintable_limits(physical, geometric, 3, limits));
    REQUIRE(limits == std::vector<std::set<int>>{{5}, {5}, {}});
}

namespace {
// One 0.4 tool with an H3C's nine docks: the TPU285 hotend at addr_id 7 and the default of Standard everywhere else. The
// rack is as the sync writes it when a dock is empty, or as the GUI seeds it, or as the CLI sees it:
// 0: synced with dock 5 (addr_id 4) empty, 1: synced with the last dock empty, 2: the GUI's seeded counts, 3: no counts.
DynamicPrintConfig h3c_group_config(int shape, const std::vector<double> &filament_diameters)
{
    const size_t n = filament_diameters.size();
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4};
    config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count", true)->values = {9};
    config.option<ConfigOptionBool>("handle_hotend_as_extruder", true)->value = true;
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {shape == 3 ? nvtStandard : nvtHybrid};
    config.set_deserialize_strict("default_nozzle_volume_type", "Standard,Standard,Standard,Standard,Standard,Standard,Standard,TPU285,Standard");
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive};
    config.option<ConfigOptionInt>("master_extruder_id", true)->value = 1;
    if (shape == 2)
        config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#8|TPU285#1"};
    if (shape < 2) {
        const int empty_addr = shape == 0 ? 4 : 8;
        std::string types, diameters, slots;
        for (int addr = 0; addr < 9; ++addr) {
            if (addr == empty_addr)
                continue;
            const std::string separator = slots.empty() ? "" : ",";
            types += separator + (addr == 7 ? "TPU285" : "Standard");
            diameters += separator + "0.4";
            slots += separator + std::to_string(addr);
        }
        config.set_deserialize_strict("extruder_nozzle_count", "8");
        config.set_deserialize_strict("extruder_nozzle_volume_type", types);
        config.set_deserialize_strict("extruder_nozzle_diameter", diameters);
        config.set_deserialize_strict("extruder_nozzle_slot", slots);
    }

    config.option<ConfigOptionStrings>("filament_colour", true)->values = std::vector<std::string>(n, "#FF0000");
    config.option<ConfigOptionStrings>("filament_type", true)->values = std::vector<std::string>(n, "PLA");
    config.option<ConfigOptionBools>("filament_is_support", true)->values = std::vector<unsigned char>(n, 0);
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = filament_diameters;
    config.option<ConfigOptionInts>("filament_map", true)->values = std::vector<int>(n, 1);
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = std::vector<double>(n * n, 100.);
    config.option<ConfigOptionFloats>("flush_multiplier", true)->values = {1.};
    return config;
}
} // namespace

TEST_CASE("An H3C keeps a 2.85 mm filament on the TPU285 hotend and every other filament off it", "[ToolOrdering][H2C]")
{
    const int shape = GENERATE(0, 1, 2, 3);
    INFO("Rack shape: " << shape);
    auto result = group_every_layer(h3c_group_config(shape, {1.75, 1.75, 1.75, 2.85}));

    for (int filament = 0; filament < 4; ++filament) {
        const std::optional<NozzleInfo> nozzle = result.get_nozzle_for_filament(filament);
        REQUIRE(nozzle.has_value());
        CHECK(nozzle->installed);
        CHECK((nozzle->volume_type == nvtTPU285) == (filament == 3));
        if (shape < 2)
            CHECK(nozzle->diameter == "0.4");
    }
}

TEST_CASE("Grouping on a synced H3C follows a TPU285 hotend moved to another dock", "[ToolOrdering][H2C]")
{
    // The sync reports the TPU285 hotend at addr_id 2 and a Standard one at 7, where the profile default puts the TPU285.
    DynamicPrintConfig config = h3c_group_config(0, {1.75, 2.85, 1.75, 1.75});
    config.set_deserialize_strict("extruder_nozzle_count", "9");
    config.set_deserialize_strict("extruder_nozzle_volume_type", "Standard,Standard,TPU285,Standard,Standard,Standard,Standard,Standard,Standard");
    config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.4,0.4,0.4,0.4,0.4,0.4,0.4,0.4");
    config.set_deserialize_strict("extruder_nozzle_slot", "0,1,2,3,4,5,6,7,8");
    auto result = group_every_layer(config);

    const std::optional<NozzleInfo> tpu = result.get_nozzle_for_filament(1);
    REQUIRE(tpu.has_value());
    CHECK(tpu->group_id == 2);
    CHECK(tpu->volume_type == nvtTPU285);
    for (int filament : {0, 2, 3}) {
        INFO("Filament " << filament);
        const std::optional<NozzleInfo> nozzle = result.get_nozzle_for_filament(filament);
        REQUIRE(nozzle.has_value());
        CHECK(nozzle->group_id != 2);
    }
    const std::optional<NozzleInfo> moved = result.get_nozzle_from_id(7);
    REQUIRE(moved.has_value());
    CHECK(moved->volume_type == nvtStandard);
}

TEST_CASE("An H3C's nozzle list puts the TPU285 hotend at dock 8 in every shape", "[ToolOrdering][H2C]")
{
    const int shape = GENERATE(0, 1, 2, 3);
    INFO("Rack shape: " << shape);
    auto result = group_every_layer(h3c_group_config(shape, {1.75, 2.85}));

    const std::optional<NozzleInfo> nozzle = result.get_nozzle_from_id(7);
    REQUIRE(nozzle.has_value());
    CHECK(nozzle->volume_type == nvtTPU285);
}

namespace {
// A one-tool printer with a nine-position hotend rack whose profile defaults put a TPU285 hotend at position 7, as the
// H3C's do, printing PLA in the given colours. Hotends can be added, removed and moved, so a test of a synced rack sets
// the positions the printer reported. A change between two of them flushes 100 mm3.
DynamicPrintConfig nozzle_rack_config(const std::vector<std::string> &colours, const std::string &type = "PLA")
{
    const size_t n = colours.size();
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4};
    config.option<ConfigOptionBool>("handle_hotend_as_extruder", true)->value = true;
    config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count", true)->values = {9};
    config.option<ConfigOptionEnumsGeneric>("default_nozzle_volume_type", true)->values = {
        nvtStandard, nvtStandard, nvtStandard, nvtStandard, nvtStandard, nvtStandard, nvtStandard, nvtTPU285, nvtStandard};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtHybrid};
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive};
    config.option<ConfigOptionStrings>("extruder_ams_count", true)->values = {"9#1"};
    config.option<ConfigOptionFloat>("machine_load_filament_time", true)->value = 29.;
    config.option<ConfigOptionFloat>("machine_unload_filament_time", true)->value = 29.;

    config.option<ConfigOptionStrings>("filament_colour", true)->values = colours;
    config.option<ConfigOptionStrings>("filament_type", true)->values = std::vector<std::string>(n, type);
    config.option<ConfigOptionBools>("filament_is_support", true)->values = std::vector<unsigned char>(n, 0);
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = std::vector<double>(n, 1.75);
    config.option<ConfigOptionInts>("filament_map", true)->values = std::vector<int>(n, 1);
    std::vector<double> flush;
    for (size_t from = 0; from < n; ++from)
        for (size_t to = 0; to < n; ++to)
            flush.push_back(from == to ? 0. : 100.);
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = flush;
    config.option<ConfigOptionFloats>("flush_multiplier", true)->values = {1.};
    return config;
}

// A filament the printer reports ready at a rack position, in the form Plater hands to
// Print::set_nozzle_loaded_filament_info.
FilamentGroupUtils::NozzleLoadedFilamentInfo loaded_at(int position, const std::string &colour, const std::string &type = "PLA",
                                                       const std::string &filament_id = "")
{
    FilamentGroupUtils::NozzleLoadedFilamentInfo info;
    info.nozzle_id   = position;
    info.color       = FilamentGroupUtils::Color(colour);
    info.type        = type;
    info.is_support  = false;
    info.filament_id = filament_id;
    info.valid       = true;
    return info;
}

std::vector<std::vector<unsigned int>> every_layer_prints(unsigned int filament_count)
{
    std::vector<unsigned int> all(filament_count);
    std::iota(all.begin(), all.end(), 0u);
    return {all, all, all};
}
} // namespace

TEST_CASE("Auto For Match grouping on a nozzle rack puts each filament on the position whose lane holds it", "[ToolOrdering][MultiNozzle]")
{
    // The five-colour Benchy: white, red, blue, black and grey, loaded on lanes 2, 3, 1, 6 and 5, and lane N feeds the
    // hotend at position N.
    const std::vector<std::string> colours = {"#FFFFFF", "#FF0000", "#0000FF", "#000000", "#808080"};
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(2, "#FFFFFF"), loaded_at(3, "#FF0000"), loaded_at(1, "#0000FF"),
                                           loaded_at(6, "#000000"), loaded_at(5, "#808080")});
    print.apply(model, nozzle_rack_config(colours));
    REQUIRE(print.get_nozzle_loaded_filament_info().size() == 5);

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(5), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    CHECK(result.get_nozzle_id(0) == 2);
    CHECK(result.get_nozzle_id(1) == 3);
    CHECK(result.get_nozzle_id(2) == 1);
    CHECK(result.get_nozzle_id(3) == 6);
    CHECK(result.get_nozzle_id(4) == 5);
    for (int filament = 0; filament < 5; ++filament)
        CHECK(result.get_extruder_id(filament) == 0);
}

TEST_CASE("Auto For Match grouping on a nozzle rack matches the nearest colour of the same type", "[ToolOrdering][MultiNozzle]")
{
    // An off-white project filament goes to the white spool, and the PETG on position 4 draws no PLA.
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(4, "#F0F0F0", "PETG"), loaded_at(3, "#FAFAFA"), loaded_at(5, "#202020")});
    print.apply(model, nozzle_rack_config({"#F5F5F5", "#101010"}));

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(2), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    CHECK(result.get_nozzle_id(0) == 3);
    CHECK(result.get_nozzle_id(1) == 5);
}

TEST_CASE("Auto For Match grouping on a nozzle rack puts an unmatched filament on a free Standard position", "[ToolOrdering][MultiNozzle]")
{
    // Only the red spool matches; green has no loaded match and goes to the first free hotend that prints 1.75 mm
    // filament, never the TPU285 hotend, which the profile defaults put at position 7 here.
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(0, "#FF0000")});
    print.apply(model, nozzle_rack_config({"#FF0000", "#00FF00"}));

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(2), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    CHECK(result.get_nozzle_id(0) == 0);
    CHECK(result.get_nozzle_id(1) == 1);
}

TEST_CASE("Auto For Match grouping on a nozzle rack without loaded filaments still gives every filament a 1.75 mm hotend", "[ToolOrdering][MultiNozzle]")
{
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.apply(model, nozzle_rack_config({"#FFFFFF", "#FF0000", "#0000FF"}));
    REQUIRE(print.get_nozzle_loaded_filament_info().empty());

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(3), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    for (int filament = 0; filament < 3; ++filament) {
        INFO("Filament " << filament);
        CHECK(result.get_nozzle_id(filament) >= 0);
        CHECK(result.get_nozzle_id(filament) != 7);
    }
}

TEST_CASE("Auto For Match grouping on a synced rack puts each filament on its lane's hotend at the size picked for it", "[ToolOrdering][MultiNozzle]")
{
    // A synced rack with a 0.6 High Flow hotend at position 1. Black PETG on lane 0 and silver PETG on lane 1, with
    // the silver filament sliced for 0.6, as in a multi nozzle diameter job.
    DynamicPrintConfig config = nozzle_rack_config({"#000000", "#C0C0C0"}, "PETG");
    config.option<ConfigOptionInts>("extruder_nozzle_count", true)->values = {9};
    config.option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type", true)->values = {
        nvtStandard, nvtHighFlow, nvtStandard, nvtHighFlow, nvtStandard, nvtStandard, nvtStandard, nvtTPU285, nvtStandard};
    config.option<ConfigOptionFloats>("extruder_nozzle_diameter", true)->values = {0.4, 0.6, 0.4, 0.6, 0.4, 0.4, 0.4, 0.4, 0.2};
    config.option<ConfigOptionInts>("extruder_nozzle_slot", true)->values = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    config.option<ConfigOptionBool>("multi_nozzle_diameter_mode", true)->value = true;
    config.option<ConfigOptionStrings>("filament_diameter_map", true)->values = {"0.4", "0.6"};
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(0, "#000000", "PETG"), loaded_at(1, "#C0C0C0", "PETG")});
    print.apply(model, config);

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(2), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    CHECK(result.get_nozzle_id(0) == 0);
    CHECK(result.get_nozzle_id(1) == 1);
}

TEST_CASE("A nozzle rack's loaded filaments take effect at the next apply, and an unchanged list is no change", "[Print][MultiNozzle]")
{
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    const DynamicPrintConfig config = nozzle_rack_config({"#FFFFFF", "#FF0000"});
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(2, "#FFFFFF")});
    print.apply(model, config);

    // The same list again is no change.
    print.set_nozzle_loaded_filament_info({loaded_at(2, "#FFFFFF")});
    CHECK(print.apply(model, config) != PrintBase::APPLY_STATUS_INVALIDATED);
    // The setter only stashes the list, apply() installs it.
    print.set_nozzle_loaded_filament_info({loaded_at(4, "#FFFFFF")});
    CHECK(print.get_nozzle_loaded_filament_info().front().nozzle_id == 2);
    print.apply(model, config);
    CHECK(print.get_nozzle_loaded_filament_info().front().nozzle_id == 4);
}

TEST_CASE("Slicing on a nozzle rack in Auto For Match prints each filament on the position whose lane holds it", "[Print][MultiNozzle]")
{
    // The five-colour Benchy's filaments, one cube each, with their spools on lanes 2, 3, 1, 6 and 5.
    const std::vector<std::string> colours = {"#FFFFFF", "#FF0000", "#0000FF", "#000000", "#808080"};
    DynamicPrintConfig config = nozzle_rack_config(colours);
    config.set_deserialize_strict("filament_map_mode", "Auto For Match");
    Model model;
    for (int filament = 1; filament <= 5; ++filament) {
        ModelObject *object = model.add_object("cube", "", make_cube(15, 15, 5));
        object->add_instance()->set_offset(Vec3d(30. * filament, 100., 0.));
        object->config.set("extruder", filament);
    }
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(2, "#FFFFFF"), loaded_at(3, "#FF0000"), loaded_at(1, "#0000FF"),
                                           loaded_at(6, "#000000"), loaded_at(5, "#808080")});
    print.apply(model, config);
    print.process();
    REQUIRE(print.is_step_done(psWipeTower));

    const auto result = print.get_layered_nozzle_group_result();
    REQUIRE(result != nullptr);
    const std::vector<int> expected = {2, 3, 1, 6, 5};
    for (int filament = 0; filament < 5; ++filament) {
        INFO("Filament " << filament + 1);
        CHECK(result->get_nozzle_id(filament) == expected[size_t(filament)]);
    }
}

TEST_CASE("Auto For Match grouping on a synced rack follows a TPU285 hotend moved to another position", "[ToolOrdering][MultiNozzle]")
{
    // Hotends can be added, removed and moved. The printer reports the TPU285 hotend at position 2 and a Standard one at
    // position 7, where the profile defaults put the TPU285. The 2.85 mm TPU goes to position 2, wherever that hotend
    // sits, and no 1.75 mm filament ever goes there, matched or not.
    DynamicPrintConfig config = nozzle_rack_config({"#FF0000", "#FFFFFF", "#00FF00", "#0000FF"});
    config.option<ConfigOptionStrings>("filament_type", true)->values     = {"PLA", "TPU", "PLA", "PLA"};
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {1.75, 2.85, 1.75, 1.75};
    config.option<ConfigOptionInts>("extruder_nozzle_count", true)->values = {9};
    config.option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type", true)->values = {
        nvtStandard, nvtStandard, nvtTPU285, nvtStandard, nvtStandard, nvtStandard, nvtStandard, nvtStandard, nvtStandard};
    config.option<ConfigOptionFloats>("extruder_nozzle_diameter", true)->values = {0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4};
    config.option<ConfigOptionInts>("extruder_nozzle_slot", true)->values = {0, 1, 2, 3, 4, 5, 6, 7, 8};

    SECTION("the TPU spool is ready on the moved hotend")
    {
        Model model;
        model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
        Print print;
        print.set_machine(Machine::from_bambu_flag(true));
        // Red PLA on lane 0, the TPU on position 2's external spool, and blue PLA on lane 7.
        print.set_nozzle_loaded_filament_info({loaded_at(0, "#FF0000"), loaded_at(2, "#FFFFFF", "TPU"), loaded_at(7, "#0000FF")});
        print.apply(model, config);

        auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(4), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

        CHECK(result.get_nozzle_id(0) == 0);
        CHECK(result.get_nozzle_id(1) == 2);
        CHECK(result.get_nozzle_id(3) == 7);
        // Green has no loaded match: any free 1.75 mm hotend, never the TPU285 one.
        CHECK(result.get_nozzle_id(2) >= 0);
        CHECK(result.get_nozzle_id(2) != 2);
    }

    SECTION("nothing is reported ready")
    {
        Model model;
        model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
        Print print;
        print.set_machine(Machine::from_bambu_flag(true));
        print.apply(model, config);

        auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(4), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

        CHECK(result.get_nozzle_id(1) == 2);
        for (int filament : {0, 2, 3}) {
            INFO("Filament " << filament);
            CHECK(result.get_nozzle_id(filament) >= 0);
            CHECK(result.get_nozzle_id(filament) != 2);
        }
    }
}

TEST_CASE("Auto For Match grouping puts the trays of the AMS-fed hotend on that hotend", "[ToolOrdering][MultiNozzle]")
{
    // A 4-slot AMS feeds the hotend at position 0, which has white and black ready; red is ready at position 4. The
    // AMS-fed hotend holds its four AMS lanes, so white and black stay on it and red takes the hotend it is loaded in.
    DynamicPrintConfig config = nozzle_rack_config({"#FFFFFF", "#000000", "#FF0000"});
    config.option<ConfigOptionStrings>("extruder_ams_count", true)->values = {"4#1"};
    config.option<ConfigOptionInts>("ams_nozzle_idx", true)->values         = {0};
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(0, "#FFFFFF"), loaded_at(0, "#000000"), loaded_at(4, "#FF0000")});
    print.apply(model, config);

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(3), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    CHECK(result.get_nozzle_id(0) == 0);
    CHECK(result.get_nozzle_id(1) == 0);
    CHECK(result.get_nozzle_id(2) == 4);
}

TEST_CASE("Auto For Match grouping puts every tray of a unit bound to a hotend on that hotend", "[ToolOrdering][MultiNozzle]")
{
    // An extra AMS bound to the hotend at position 3 holds red, green, blue and white, so that hotend takes a place for
    // each of them. Reported only as the trays that share one hotend's place, the same spools go on four hotends.
    const std::vector<std::string> colours = {"#FF0000", "#00FF00", "#0000FF", "#FFFFFF"};
    for (const bool own_place : {true, false}) {
        INFO("own_place " << own_place);
        std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> loaded;
        for (const std::string &colour : colours) {
            loaded.push_back(loaded_at(3, colour));
            loaded.back().own_place = own_place;
        }
        Model model;
        model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
        Print print;
        print.set_machine(Machine::from_bambu_flag(true));
        print.set_nozzle_loaded_filament_info(loaded);
        print.apply(model, nozzle_rack_config(colours));

        auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(4), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

        std::set<int> hotends;
        for (int filament = 0; filament < 4; ++filament)
            hotends.insert(result.get_nozzle_id(filament));
        if (own_place)
            CHECK(hotends == std::set<int>{3});
        else {
            CHECK(hotends.size() == 4);
            CHECK(hotends.count(3) == 1);
        }
    }
}

TEST_CASE("Auto For Match grouping without a hotend the printer reports loaded groups to save flush", "[ToolOrdering][MultiNozzle]")
{
    // A filament reported at an address the rack has no hotend for, or marked not valid, counts as nothing loaded.
    const std::vector<std::string> colours = {"#FFFFFF", "#000000", "#FF0000"};
    const auto nozzles = [&colours](const std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> &loaded) {
        Model model;
        model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
        Print print;
        print.set_machine(Machine::from_bambu_flag(true));
        print.set_nozzle_loaded_filament_info(loaded);
        print.apply(model, nozzle_rack_config(colours));
        auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(3), &print, FilamentMapMode::fmmAutoForMatch, {}, {});
        return std::vector<int>{result.get_nozzle_id(0), result.get_nozzle_id(1), result.get_nozzle_id(2)};
    };
    const std::vector<int> plain = nozzles({});
    CHECK(std::set<int>(plain.begin(), plain.end()).size() == 3);
    CHECK(nozzles({loaded_at(12, "#FF0000")}) == plain);
    auto invalid  = loaded_at(2, "#FF0000");
    invalid.valid = false;
    CHECK(nozzles({invalid}) == plain);
}

TEST_CASE("Loaded filaments reported by hotend address reach the hotend whatever its place in the nozzle list", "[MultiNozzle]")
{
    // A printer may report its hotends in any order, and the nozzle list keeps that order: the list's first hotend is
    // the one at address 2.
    MachineTopology topology;
    topology.tools = {MachineTopology::Tool{false, 3}};
    for (const int addr : {2, 0, 1}) {
        MachineTopology::Nozzle nozzle;
        nozzle.tool    = 0;
        nozzle.addr_id = addr;
        topology.nozzles.push_back(nozzle);
    }
    const std::vector<MultiNozzleUtils::NozzleInfo> list = MultiNozzleUtils::build_nozzle_list(topology);
    REQUIRE(list.size() == 3);
    CHECK(MultiNozzleUtils::nozzle_addr_ids(topology, list) == std::vector<int>{2, 0, 1});

    const auto by_group = MultiNozzleUtils::rack_loaded_filaments_by_group(topology, list, {loaded_at(2, "#FF0000"), loaded_at(1, "#00FF00"),
                                                                                           loaded_at(5, "#0000FF")});
    REQUIRE(by_group.size() == 2);
    CHECK(by_group[0].nozzle_id == 0);
    CHECK(by_group[1].nozzle_id == 2);
}

TEST_CASE("A hotend holds its own lane and the trays the printer reports in a unit bound to it", "[MultiNozzle]")
{
    std::vector<MultiNozzleUtils::NozzleInfo> list(3);
    list[0].installed = list[1].installed = true;
    list[2].installed = false;
    auto tray = [](int hotend, bool own_place) {
        auto loaded      = loaded_at(hotend, "#FF0000");
        loaded.own_place = own_place;
        return loaded;
    };

    std::vector<int> capacities{1, 1, 0};
    MultiNozzleUtils::add_reported_rack_places(capacities, list, {tray(1, true), tray(1, true), tray(1, false), tray(2, true), tray(7, true)});
    CHECK(capacities == std::vector<int>{1, 3, 0});

    // The settings already name the unit, so its trays are not counted twice.
    capacities = {1, 5, 0};
    MultiNozzleUtils::add_reported_rack_places(capacities, list, {tray(1, true), tray(1, true)});
    CHECK(capacities == std::vector<int>{1, 5, 0});
}

TEST_CASE("A custom rack map starts each filament on a hotend that has room and suits it", "[MultiNozzle]")
{
    // The third position is empty and the fourth hotend is a High Flow one.
    std::vector<MultiNozzleUtils::NozzleInfo> list(4);
    for (MultiNozzleUtils::NozzleInfo &hotend : list) {
        hotend.installed   = true;
        hotend.volume_type = nvtStandard;
    }
    list[2].installed   = false;
    list[3].volume_type = nvtHighFlow;
    const std::vector<int> one_each{1, 1, 0, 1};
    const auto place = [&](const std::vector<int> &capacities, const std::vector<int> &map, const std::vector<unsigned int> &used,
                           const std::map<int, std::set<NozzleVolumeType>> &unprintable = {}, bool keep_full = false) {
        return MultiNozzleUtils::place_filaments_on_rack(list, capacities, map, {used}, unprintable, keep_full);
    };

    SECTION("the default map of the first hotend for all is spread out")
    {
        CHECK(place(one_each, {0, 0, 0}, {0, 1, 2}) == std::vector<int>{0, 1, 3});
    }
    SECTION("a map that fits is kept")
    {
        CHECK(place(one_each, {3, 0, 1}, {0, 1, 2}) == std::vector<int>{3, 0, 1});
        CHECK(place({1, 3, 0, 1}, {1, 1, 1}, {0, 1, 2}) == std::vector<int>{1, 1, 1});
    }
    SECTION("a filament leaves a hotend whose flow type it has no settings for")
    {
        CHECK(place(one_each, {0, 3}, {0, 1}, {{1, {nvtHighFlow}}}) == std::vector<int>{0, 1});
    }
    SECTION("an unused filament leaves a hotend the rack does not have, after the used ones have chosen")
    {
        CHECK(place(one_each, {9, 0, 1}, {1, 2}) == std::vector<int>{3, 0, 1});
        CHECK(place(one_each, {-1, 2, 0}, {2}) == std::vector<int>{1, 3, 0});
    }
    SECTION("more filaments than places share a hotend they can print with")
    {
        CHECK(place(one_each, {0, 0, 0, 0}, {0, 1, 2, 3}) == std::vector<int>{0, 1, 3, 0});
    }
    SECTION("a filament that has to move does not take the place of one that fits")
    {
        CHECK(place(one_each, {2, 0, 1}, {0, 1, 2}) == std::vector<int>{3, 0, 1});
    }
    SECTION("a map to keep holds more than a hotend has room for, but not a hotend that is gone")
    {
        CHECK(place(one_each, {0, 0, 2}, {0, 1, 2}, {}, true) == std::vector<int>{0, 0, 1});
        CHECK(place(one_each, {0, 0, 2}, {0, 1, 2}) == std::vector<int>{0, 1, 3});
    }
    SECTION("two prints can use the same hotend, and a filament of both needs room in each")
    {
        CHECK(MultiNozzleUtils::place_filaments_on_rack(list, one_each, {0, 0, 0, 0}, {{0, 1}, {2, 3}}, {}) == std::vector<int>{0, 1, 0, 1});
        CHECK(MultiNozzleUtils::place_filaments_on_rack(list, one_each, {0, 0, 0}, {{0, 1}, {2, 1}}, {}) == std::vector<int>{0, 1, 0});
    }
    SECTION("a rack with no hotend installed leaves the map as it is")
    {
        for (MultiNozzleUtils::NozzleInfo &hotend : list)
            hotend.installed = false;
        CHECK(place({0, 0, 0, 0}, {0, 5}, {0, 1}) == std::vector<int>{0, 5});
    }
}

TEST_CASE("A custom rack map is refused where a print cannot use it", "[MultiNozzle]")
{
    using Kind = MultiNozzleUtils::RackMapProblem::Kind;
    std::vector<MultiNozzleUtils::NozzleInfo> list(3);
    for (MultiNozzleUtils::NozzleInfo &hotend : list) {
        hotend.installed   = true;
        hotend.volume_type = nvtStandard;
    }
    list[1].volume_type = nvtTPU285;
    list[2].installed   = false;
    const std::map<int, std::set<NozzleVolumeType>> unprintable{{0, {nvtTPU285}}};
    const auto check = [&](const std::vector<int> &map, const std::vector<std::vector<unsigned int>> &prints, bool one_lane_per_hotend = true) {
        return MultiNozzleUtils::check_rack_map(list, {1, 1, 0}, one_lane_per_hotend, map, prints, unprintable);
    };

    SECTION("a map that fits")
    {
        CHECK_FALSE(check({0, 1}, {{0, 1}}).has_value());
        CHECK_FALSE(check({0, 0}, {{0}}).has_value());
    }
    SECTION("a hotend the filament has no settings for, or that is not installed")
    {
        const int  hotend  = GENERATE(1, 2, 9, -1);
        const auto problem = check({hotend}, {{0}});
        REQUIRE(problem.has_value());
        CHECK(problem->kind == Kind::NoSettings);
        CHECK(problem->hotend == hotend);
        CHECK(problem->filament == 0);
    }
    SECTION("two filaments of one print on a hotend with one lane")
    {
        const auto problem = check({0, 0}, {{0}, {0, 1}});
        REQUIRE(problem.has_value());
        CHECK(problem->kind == Kind::NoRoom);
        CHECK(problem->hotend == 0);
    }
    SECTION("two filaments of different prints, or on hotends that share a path")
    {
        CHECK_FALSE(check({0, 0}, {{0}, {1}}).has_value());
        CHECK_FALSE(check({0, 0}, {{0, 1}}, false).has_value());
    }
    SECTION("a rack with no hotend installed")
    {
        list[0].installed = list[1].installed = false;
        const auto problem = check({0}, {{0}});
        REQUIRE(problem.has_value());
        CHECK(problem->kind == Kind::NoHotend);
    }
}

TEST_CASE("A custom rack map gives each filament a hotend of the size it is sliced for", "[MultiNozzle]")
{
    std::vector<MultiNozzleUtils::NozzleInfo> list(4);
    for (MultiNozzleUtils::NozzleInfo &hotend : list) {
        hotend.installed   = true;
        hotend.volume_type = nvtStandard;
        hotend.diameter    = "0.4";
    }
    list[0].diameter = list[1].diameter = "0.8";
    const std::vector<int>         capacities(4, 1);
    const std::vector<std::string> sizes{"0.4", "0.8", ""};
    const auto check = [&](const std::vector<int> &map, const std::vector<unsigned int> &used) {
        return MultiNozzleUtils::check_rack_map(list, capacities, true, map, {used}, {}, sizes);
    };

    for (const bool keep_full : {false, true}) {
        CAPTURE(keep_full);
        CHECK(MultiNozzleUtils::place_filaments_on_rack(list, capacities, {0, 2, 1}, {{0, 1, 2}}, {}, keep_full, sizes) == std::vector<int>{2, 0, 1});
    }
    CHECK_FALSE(check({2, 0, 1}, {0, 1, 2}).has_value());

    const auto problem = check({2, 3, 1}, {0, 1, 2});
    REQUIRE(problem.has_value());
    CHECK(problem->kind == MultiNozzleUtils::RackMapProblem::Kind::WrongSize);
    CHECK(problem->hotend == 3);
    CHECK(problem->filament == 1);
}

// A 2.85 mm filament can't go on a Standard hotend even when its settings are for one, as in a user copy of a 1.75 mm
// preset set to 2.85 mm.
TEST_CASE("A custom rack map keeps a filament off a hotend of the other filament size", "[MultiNozzle][TPU285]")
{
    std::vector<MultiNozzleUtils::NozzleInfo> list(2);
    for (MultiNozzleUtils::NozzleInfo &hotend : list) {
        hotend.installed = true;
        hotend.diameter  = "0.4";
    }
    list[0].volume_type = nvtStandard;
    list[1].volume_type = nvtTPU285;
    const std::vector<int> capacities{1, 1};
    // The filament has settings for both hotends, so only its size stops it.
    DynamicPrintConfig config;
    config.set_key_value("filament_diameter", new ConfigOptionFloats({2.85}));
    config.set_key_value("filament_extruder_variant", new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive TPU285"}));
    config.set_key_value("filament_self_index", new ConfigOptionInts({1, 1}));
    const std::map<int, std::set<NozzleVolumeType>> unprintable =
        filament_unprintable_flow(config, {"Direct Drive Standard", "Direct Drive TPU285"}, {0});

    const auto problem = MultiNozzleUtils::check_rack_map(list, capacities, true, {0}, {{0}}, unprintable);
    REQUIRE(problem.has_value());
    CHECK(problem->kind == MultiNozzleUtils::RackMapProblem::Kind::NoSettings);
    CHECK(problem->hotend == 0);
    CHECK(problem->filament == 0);
    CHECK_FALSE(MultiNozzleUtils::check_rack_map(list, capacities, true, {1}, {{0}}, unprintable).has_value());
    CHECK(MultiNozzleUtils::place_filaments_on_rack(list, capacities, {0}, {{0}}, unprintable) == std::vector<int>{1});
}

TEST_CASE("A print with one nozzle size leaves out the hotends of another size", "[MultiNozzle]")
{
    std::vector<MultiNozzleUtils::NozzleInfo> list(3);
    for (MultiNozzleUtils::NozzleInfo &hotend : list) {
        hotend.installed   = true;
        hotend.extruder_id = 0;
        hotend.diameter    = "0.4";
    }
    list[1].diameter  = "0.8";
    list[2].installed = false;

    MultiNozzleUtils::leave_out_other_sizes(list, {0.4});

    CHECK(list[0].installed);
    CHECK_FALSE(list[1].installed);
    CHECK_FALSE(list[2].installed);
}

TEST_CASE("Auto For Match grouping on a nozzle rack matches the type before the colour", "[ToolOrdering][MultiNozzle]")
{
    // The project's red PLA: PETG in its exact colour is ready on position 2, PLA a shade off on position 4.
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(2, "#FF0000", "PETG"), loaded_at(4, "#F00808")});
    print.apply(model, nozzle_rack_config({"#FF0000"}));

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(1), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    CHECK(result.get_nozzle_id(0) == 4);
}

TEST_CASE("Auto For Match grouping on a synced rack keeps a filament off a hotend of another size, even in its exact colour", "[ToolOrdering][MultiNozzle]")
{
    // Black PETG sliced for 0.4. Its exact colour is ready on the 0.6 High Flow hotend at position 1, a near black on
    // the 0.4 hotend at position 0.
    DynamicPrintConfig config = nozzle_rack_config({"#000000"}, "PETG");
    config.option<ConfigOptionInts>("extruder_nozzle_count", true)->values = {9};
    config.option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type", true)->values = {
        nvtStandard, nvtHighFlow, nvtStandard, nvtHighFlow, nvtStandard, nvtStandard, nvtStandard, nvtTPU285, nvtStandard};
    config.option<ConfigOptionFloats>("extruder_nozzle_diameter", true)->values = {0.4, 0.6, 0.4, 0.6, 0.4, 0.4, 0.4, 0.4, 0.2};
    config.option<ConfigOptionInts>("extruder_nozzle_slot", true)->values = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    config.option<ConfigOptionBool>("multi_nozzle_diameter_mode", true)->value = true;
    config.option<ConfigOptionStrings>("filament_diameter_map", true)->values = {"0.4"};
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(1, "#000000", "PETG"), loaded_at(0, "#141414", "PETG")});
    print.apply(model, config);

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(1), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    CHECK(result.get_nozzle_id(0) == 0);
}

TEST_CASE("Auto For Match grouping on a nozzle rack keeps 1.75 mm filament off the TPU285 hotend, even in its exact colour", "[ToolOrdering][MultiNozzle]")
{
    // The profile defaults put the TPU285 hotend at position 7. Red PLA's exact colour is ready there, a shade off on
    // position 3.
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(7, "#FF0000"), loaded_at(3, "#F00808")});
    print.apply(model, nozzle_rack_config({"#FF0000"}));

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(1), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    CHECK(result.get_nozzle_id(0) == 3);
}

TEST_CASE("Auto For Match grouping on a nozzle rack passes over the TPU285 hotend when it is the first free one", "[ToolOrdering][MultiNozzle]")
{
    // Seven filaments are ready on positions 0 to 6, so the first free hotend for the unmatched eighth is the TPU285
    // one at position 7, which can't take 1.75 mm filament. It goes to position 8.
    const std::vector<std::string> colours = {"#FF0000", "#00FF00", "#0000FF", "#FFFF00", "#00FFFF", "#FF00FF", "#FFFFFF", "#808080"};
    std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> loaded;
    for (int position = 0; position < 7; ++position)
        loaded.push_back(loaded_at(position, colours[size_t(position)]));
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info(loaded);
    print.apply(model, nozzle_rack_config(colours));

    auto result = ToolOrdering::get_recommended_filament_maps(every_layer_prints(8), &print, FilamentMapMode::fmmAutoForMatch, {}, {});

    for (int filament = 0; filament < 7; ++filament) {
        INFO("Filament " << filament);
        CHECK(result.get_nozzle_id(filament) == filament);
    }
    CHECK(result.get_nozzle_id(7) == 8);
}

TEST_CASE("A spool change on a nozzle rack after slicing in Auto For Match invalidates the slice", "[Print][MultiNozzle]")
{
    DynamicPrintConfig config = nozzle_rack_config({"#FFFFFF", "#FF0000"});
    config.set_deserialize_strict("filament_map_mode", "Auto For Match");
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance()->set_offset(Vec3d(100., 100., 0.));
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    print.set_nozzle_loaded_filament_info({loaded_at(2, "#FFFFFF"), loaded_at(4, "#FF0000")});
    print.apply(model, config);
    print.process();
    REQUIRE(print.is_step_done(psWipeTower));

    // The slicer reads the maps back after slicing, so the next apply sees them.
    config.option<ConfigOptionInts>("filament_map", true)->values        = print.get_filament_maps();
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = print.get_filament_volume_maps();
    config.option<ConfigOptionInts>("filament_nozzle_map", true)->values = print.get_filament_nozzle_maps();

    // The same spools, listed from another hotend first as after a hotend change, are no change.
    print.set_nozzle_loaded_filament_info({loaded_at(4, "#FF0000"), loaded_at(2, "#FFFFFF")});
    CHECK(print.apply(model, config) != PrintBase::APPLY_STATUS_INVALIDATED);
    CHECK(print.is_step_done(psWipeTower));

    // Red is swapped for blue on position 4.
    print.set_nozzle_loaded_filament_info({loaded_at(2, "#FFFFFF"), loaded_at(4, "#0000FF")});
    CHECK(print.apply(model, config) == PrintBase::APPLY_STATUS_INVALIDATED);
    CHECK_FALSE(print.is_step_done(psWipeTower));
}

TEST_CASE("A manual nozzle map on a hotend rack keeps each filament's rack position and hotend size", "[ToolOrdering][H3C]")
{
    // An H3C-shaped printer: one toolhead with a 9-position rack. Positions 2 and 6 (slots 3 and 7)
    // hold a 0.4 Standard and a 0.6 High Flow hotend, and the manual map puts filament 1 on
    // position 2 and filament 2 on position 6.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    config.set_deserialize_strict("handle_hotend_as_extruder", "1");
    config.set_deserialize_strict("extruder_nozzle_count", "2");
    config.set_deserialize_strict("extruder_nozzle_slot", "2,6");
    config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.6");
    config.set_deserialize_strict("extruder_nozzle_volume_type", "Standard,High Flow");
    config.set_deserialize_strict("extruder_nozzle_stats", "Standard#1|High Flow#1");
    config.set_deserialize_strict("filament_map_mode", "Nozzle Manual");
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {1.75, 1.75};
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00"};
    config.option<ConfigOptionInts>("filament_map", true)->values = {1, 1};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {(int) nvtStandard, (int) nvtHighFlow};
    config.option<ConfigOptionInts>("filament_nozzle_map", true)->values = {2, 6};

    Model model;
    for (int filament : {1, 2}) {
        ModelObject* object = model.add_object("cube", "", make_cube(20, 20, 20));
        object->add_instance()->set_offset(Vec3d(60. + 40. * filament, 100., 0.));
        object->config.set("extruder", filament);
    }

    Print print;
    print.apply(model, config);
    print.process();
    const auto group = print.get_layered_nozzle_group_result();
    REQUIRE(group != nullptr);

    CHECK(group->get_nozzle_id(0) == 2);
    CHECK(group->get_nozzle_id(1) == 6);
    const auto hotend = group->get_first_nozzle_for_filament(1);
    REQUIRE(hotend.has_value());
    CHECK(hotend->diameter == "0.6");
    CHECK(hotend->volume_type == nvtHighFlow);
}

namespace {
// Groups an H2C-shaped printer in Nozzle Manual mode: one nozzle on the first toolhead and a rack of six on the second.
MultiNozzleUtils::LayeredNozzleGroupResult group_h2c_manual(const std::string &rack_nozzles, const std::vector<int> &volume_map,
                                                            const std::vector<int> &nozzle_map)
{
    const size_t n = nozzle_map.size();
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4};
    config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count", true)->values = {1, 6};
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etDirectDrive};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nvtStandard, nvtHybrid};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"Standard#1", rack_nozzles};
    config.option<ConfigOptionStrings>("filament_colour", true)->values = std::vector<std::string>(n, "#FF0000");
    config.option<ConfigOptionStrings>("filament_type", true)->values = std::vector<std::string>(n, "PLA");
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = std::vector<double>(n, 1.75);
    config.set_deserialize_strict("filament_map_mode", "Nozzle Manual");
    config.option<ConfigOptionInts>("filament_map", true)->values = std::vector<int>(n, 2);
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = volume_map;
    config.option<ConfigOptionInts>("filament_nozzle_map", true)->values = nozzle_map;

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Print print;
    print.apply(model, config);
    print.set_machine(Machine::from_bambu_flag(true));
    std::vector<unsigned int> filaments(n);
    std::iota(filaments.begin(), filaments.end(), 0u);
    return ToolOrdering::get_recommended_filament_maps({filaments, filaments}, &print, FilamentMapMode::fmmNozzleManual, {}, {});
}
} // namespace

TEST_CASE("A manual map of grouping keys keeps every filament on its own extruder", "[ToolOrdering][H2C]")
{
    // Key 0 is also the position of the first toolhead's only nozzle, which none of these filaments use.
    auto group = group_h2c_manual("Standard#6", std::vector<int>(6, nvtStandard), {0, 1, 2, 3, 4, 5});

    std::set<int> nozzles;
    for (int filament = 0; filament < 6; ++filament) {
        INFO("Filament " << filament);
        CHECK(group.get_extruder_id(filament) == 1);
        nozzles.insert(group.get_nozzle_id(filament));
    }
    CHECK(nozzles.size() == 6);
}

TEST_CASE("A manual map of grouping keys keeps every filament on a hotend of its own flow type", "[ToolOrdering][H2C]")
{
    // Positions 1 and 2 are the rack's Standard hotends, and both filaments are set to High Flow.
    auto group = group_h2c_manual("Standard#2|High Flow#2", {nvtHighFlow, nvtHighFlow}, {1, 2});

    for (int filament : {0, 1}) {
        INFO("Filament " << filament);
        const std::optional<NozzleInfo> hotend = group.get_first_nozzle_for_filament(filament);
        REQUIRE(hotend.has_value());
        CHECK(hotend->extruder_id == 1);
        CHECK(hotend->volume_type == nvtHighFlow);
    }
    CHECK(group.get_nozzle_id(0) != group.get_nozzle_id(1));
}

TEST_CASE("A manual map of rack positions keeps them on a printer with two toolheads", "[ToolOrdering][H2C]")
{
    auto group = group_h2c_manual("Standard#2|High Flow#2", {nvtStandard, nvtHighFlow}, {2, 4});

    CHECK(group.get_nozzle_id(0) == 2);
    CHECK(group.get_nozzle_id(1) == 4);
}
