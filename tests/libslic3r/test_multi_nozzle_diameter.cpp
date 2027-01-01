#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "libslic3r/Config.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/AdaptiveLayerMerge.hpp"
#include "libslic3r/FilamentGroup.hpp"
#include "libslic3r/FilamentGroupUtils.hpp"

#include <nlohmann/json.hpp>

using namespace Slic3r;
using namespace Slic3r::MultiNozzleUtils;

// H3C-shaped printer: one extruder with a 9-slot hotend rack.
static PrintConfig h3c_config()
{
    PrintConfig config;
    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    config.set_deserialize_strict("handle_hotend_as_extruder", "1");
    return config;
}

static std::vector<NozzleInfo> topology_nozzle_list(const PrintConfig &config)
{
    return build_nozzle_list(describe_topology(config, config));
}

TEST_CASE("The per-slot rack list is only used when a project or sync provided it", "[MultiNozzle]")
{
    PrintConfig config = h3c_config();
    config.set_deserialize_strict("nozzle_volume_type", "High Flow");
    // Either the one-nozzle defaults every printer carries, or a volume-type list that does not match the nozzle count.
    if (GENERATE(false, true)) {
        config.set_deserialize_strict("extruder_nozzle_count", "3");
        config.set_deserialize_strict("extruder_nozzle_volume_type", "Standard,Standard");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.4,0.8");
    }

    const std::vector<NozzleInfo> list = topology_nozzle_list(config);
    REQUIRE(list.size() == 9);
    for (const NozzleInfo &nozzle : list) {
        CHECK(nozzle.installed);
        CHECK(nozzle.diameter == "0.4");
        CHECK(nozzle.volume_type == nvtHighFlow);
    }
}

TEST_CASE("A topology's nozzle list ends at each toolhead's last installed hotend", "[MultiNozzle]")
{
    // The docks the two hotends are in, and the length of the list.
    const auto [slots, size] = GENERATE(table<const char *, size_t>({{"0,3", 4}, {"0,8", 9}}));
    PrintConfig config = h3c_config();
    config.set_deserialize_strict("extruder_nozzle_count", "2");
    config.set_deserialize_strict("extruder_nozzle_volume_type", "Standard,Standard");
    config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.4");
    config.set_deserialize_strict("extruder_nozzle_slot", slots);
    const MachineTopology topology = describe_topology(config, config);

    const std::vector<NozzleInfo> list = build_nozzle_list(topology);
    CHECK(topology.nozzles.size() == 9);
    REQUIRE(list.size() == size);
    for (size_t i = 0; i < list.size(); ++i) {
        CHECK(list[i].group_id == int(i));
        CHECK(list[i].installed == (i == 0 || i + 1 == size));
    }
}

TEST_CASE("A topology's nozzle list keeps one entry for a toolhead with no installed hotend", "[MultiNozzle]")
{
    MachineTopology topology;
    topology.tools.resize(2);
    for (int tool = 0; tool < 2; ++tool)
        for (int addr = 0; addr < 2; ++addr) {
            MachineTopology::Nozzle nozzle;
            nozzle.tool      = tool;
            nozzle.addr_id   = addr;
            nozzle.installed = tool == 1 && addr == 0;
            topology.nozzles.push_back(nozzle);
        }

    const std::vector<NozzleInfo> list = build_nozzle_list(topology);
    REQUIRE(list.size() == 2);
    CHECK(list[0].extruder_id == 0);
    CHECK_FALSE(list[0].installed);
    CHECK(list[1].extruder_id == 1);
    CHECK(list[1].installed);
}

TEST_CASE("The per-slot rack list keeps each nozzle at its physical slot", "[MultiNozzle]")
{
    PrintConfig config = h3c_config();
    // Three nozzles in slots 0, 2 and 7: 0.4 Standard, 0.8 Standard, 0.4 TPU285.
    config.set_deserialize_strict("extruder_nozzle_count", "3");
    config.set_deserialize_strict("extruder_nozzle_volume_type", "Standard,Standard,TPU285");
    config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.8,0.4");
    config.set_deserialize_strict("extruder_nozzle_slot", "0,2,7");

    const std::vector<NozzleInfo> list = topology_nozzle_list(config);
    REQUIRE(list.size() == 8);
    for (size_t i = 0; i < list.size(); ++i) {
        REQUIRE(list[i].group_id == int(i));
        REQUIRE(list[i].extruder_id == 0);
    }
    REQUIRE(list[0].installed);
    REQUIRE(list[0].diameter == "0.4");
    REQUIRE(list[2].installed);
    REQUIRE(list[2].diameter == "0.8");
    REQUIRE(list[7].installed);
    REQUIRE(list[7].volume_type == nvtTPU285);
    for (int empty : {1, 3, 4, 5, 6})
        REQUIRE_FALSE(list[size_t(empty)].installed);
}

TEST_CASE("nozzle_diameter_for_filament uses the filament's chosen diameter", "[MultiNozzle]")
{
    PrintConfig config = h3c_config();
    // Strings serialize with ";" between entries, so set the entries directly.
    config.filament_diameter_map.values = {"0.8", "", "0.4;0.6"};
    REQUIRE(nozzle_diameter_for_filament(config, 1, true) == 0.8);
    // Not chosen, or several candidates: the extruder's nozzle.
    REQUIRE(nozzle_diameter_for_filament(config, 2, true) == 0.4);
    REQUIRE(nozzle_diameter_for_filament(config, 3, true) == 0.4);
}

TEST_CASE("multi_nozzle_diameter_mode and the rack check read the config", "[MultiNozzle]")
{
    DynamicPrintConfig config;
    REQUIRE_FALSE(multi_nozzle_diameter_mode_enabled(config));
    config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
    REQUIRE(multi_nozzle_diameter_mode_enabled(config));

    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    REQUIRE_FALSE(is_single_ext_multi_nozzle(config));
    config.set_deserialize_strict("handle_hotend_as_extruder", "1");
    REQUIRE(is_single_ext_multi_nozzle(config));
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.4");
    REQUIRE_FALSE(is_single_ext_multi_nozzle(config));
}

TEST_CASE("Adaptive layer band size follows the nozzle ratio inside the printable window", "[MultiNozzle]")
{
    CHECK(adaptive_layer_band_size(0.8, 0.2, 0.1) == 4);
    CHECK(adaptive_layer_band_size(0.4, 0.2, 0.1) == 2);
    CHECK(adaptive_layer_band_size(0.6, 0.2, 0.1) == 3);
    CHECK(adaptive_layer_band_size(0.4, 0.4, 0.2) == 1);
    CHECK(adaptive_layer_band_size(0.6, 0.4, 0.2) == 2);
    CHECK(adaptive_layer_band_size(0.599, 0.4, 0.2) == 1);
    CHECK(adaptive_layer_band_size(0.6, 0.4, 0.22) == 1); // Two layers exceed the 0.42 mm maximum.
    // 4 x 0.2 = 0.8 is above what a 0.8 nozzle extrudes (0.56), so the band shrinks to 2.
    CHECK(adaptive_layer_band_size(0.8, 0.2, 0.2) == 2);
    CHECK(adaptive_layer_height_range(0.4).contains(0.28));
    CHECK_FALSE(adaptive_layer_height_range(0.4).contains(0.3));
}

TEST_CASE("Adaptive layer bands cover the whole stack", "[MultiNozzle]")
{
    const std::vector<double> heights(8, 0.1);
    const auto range = adaptive_layer_height_range(0.8);

    auto bands = build_adaptive_layer_bands(heights, 4, range);
    REQUIRE(bands.size() == 2);
    CHECK(bands[0].bottom_idx == 0);
    CHECK(bands[0].top_idx == 3);
    CHECK(bands[1].bottom_idx == 4);
    CHECK(bands[1].top_idx == 7);
    CHECK(bands[1].merged_height == Catch::Approx(0.4));

    // A short tail is folded back rather than left as an orphan.
    bands = build_adaptive_layer_bands(heights, 5, range);
    size_t covered = 0;
    for (const AdaptiveLayerBand &band : bands)
        covered += band.top_idx - band.bottom_idx + 1;
    CHECK(covered == heights.size());
    CHECK(bands.back().top_idx == 7);

    // Nothing merges for a band size of one.
    CHECK(build_adaptive_layer_bands(heights, 1, range).empty());
}

TEST_CASE("Layer grid anchors to 0.2 only in multi nozzle diameter mode", "[MultiNozzle]")
{
    DynamicPrintConfig config;
    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("printer_variant", "0.4");
    CHECK(primary_nozzle_diameter(config) == Catch::Approx(0.4));
    CHECK(layer_grid_nozzle_diameter(config) == Catch::Approx(0.4));
    CHECK(layer_grid_subdivision(config) == 1);

    config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
    CHECK(layer_grid_nozzle_diameter(config) == Catch::Approx(0.2));
    CHECK(layer_grid_subdivision(config) == 2);

    config.set_deserialize_strict("printer_variant", "0.8");
    CHECK(layer_grid_subdivision(config) == 4);
}

TEST_CASE("A rack built from filament sizes gives each extra size its own hotend", "[MultiNozzle]")
{
    DynamicPrintConfig config;
    config.set_deserialize_strict("printer_variant", "0.4");
    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    config.set_deserialize_strict("default_nozzle_volume_type",
                                  "Standard,Standard,Standard,Standard,Standard,Standard,Standard,TPU285,Standard");

    // Two 0.4 filaments share the AMS hotend; two 0.8 filaments need a hotend each.
    MultiNozzleRackSlots rack = build_multi_nozzle_rack_for_filaments(config, {0.4, 0.8, 0.4, 0.8});
    REQUIRE(rack.counts == std::vector<int>{9});
    REQUIRE(rack.volume_types.size() == 9);
    REQUIRE(rack.diameters.size() == 9);
    CHECK(rack.diameters[0] == Catch::Approx(0.4));
    CHECK(rack.diameters[1] == Catch::Approx(0.8));
    CHECK(rack.diameters[2] == Catch::Approx(0.8));
    CHECK(rack.diameters[3] == Catch::Approx(0.4));
    CHECK(rack.volume_types[7] == int(nvtTPU285));

    // The most used size takes the AMS hotend; the TPU285 slot is skipped.
    rack = build_multi_nozzle_rack_for_filaments(config, {0.6, 0.6, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2});
    CHECK(rack.diameters[0] == Catch::Approx(0.2));
    for (size_t slot = 1; slot <= 2; ++slot)
        CHECK(rack.diameters[slot] == Catch::Approx(0.6));
    CHECK(rack.diameters[7] == Catch::Approx(0.2));

    // No rack, no slots.
    DynamicPrintConfig single;
    single.set_deserialize_strict("nozzle_diameter", "0.4");
    CHECK(build_multi_nozzle_rack_for_filaments(single, {0.4, 0.8}).counts.empty());
}

TEST_CASE("A synced rack reports the filament sizes no installed hotend has", "[MultiNozzle]")
{
    PrintConfig config;
    config.handle_hotend_as_extruder.value = true;
    config.nozzle_diameter.values           = {0.4};
    config.extruder_max_nozzle_count.values = {9};
    // A synced rack: 0.4 in slot 0, 0.8 in slot 3, TPU285 0.4 in slot 7.
    config.extruder_nozzle_count.values       = {3};
    config.extruder_nozzle_volume_type.values = {int(nvtStandard), int(nvtStandard), int(nvtTPU285)};
    config.extruder_nozzle_diameter.values    = {0.4, 0.8, 0.4};
    config.extruder_nozzle_slot.values        = {0, 3, 7};

    const MachineTopology topology = describe_topology(config, config);
    const std::vector<MultiNozzleUtils::NozzleInfo> list = MultiNozzleUtils::build_nozzle_list(topology);
    REQUIRE(list.size() == 8);
    CHECK(list[0].installed);
    CHECK_FALSE(list[1].installed);
    CHECK(list[3].installed);
    CHECK(list[3].diameter == "0.8");
    CHECK(list[7].volume_type == nvtTPU285);

    config.filament_diameter_map.values = {"0.4", "0.8", "", "0.6", "0.2", "0.6"};
    CHECK(MultiNozzleUtils::missing_rack_nozzle_diameters(topology, config, {0, 1, 2}).empty());
    const std::vector<double> missing = MultiNozzleUtils::missing_rack_nozzle_diameters(topology, config, {0, 1, 2, 3, 4, 5});
    REQUIRE(missing.size() == 2);
    CHECK(missing[0] == Catch::Approx(0.2));
    CHECK(missing[1] == Catch::Approx(0.6));

    // Without a per-slot rack every hotend has the printer's nozzle size.
    PrintConfig plain;
    plain.nozzle_diameter.values       = {0.4};
    plain.filament_diameter_map.values = {"0.6", "0.4"};
    CHECK(MultiNozzleUtils::missing_rack_nozzle_diameters(describe_topology(plain, plain), plain, {1}).empty());
    REQUIRE(MultiNozzleUtils::missing_rack_nozzle_diameters(describe_topology(plain, plain), plain, {0, 1}).size() == 1);
}

TEST_CASE("A topology's nozzle list keeps empty docks and takes the tool as the extruder", "[MultiNozzle]")
{
    PrintConfig config = h3c_config();
    // Slot 4 is empty.
    config.set_deserialize_strict("extruder_nozzle_count", "8");
    config.set_deserialize_strict("extruder_nozzle_volume_type", "Standard,High Flow,Standard,High Flow,Standard,Standard,TPU285,Standard");
    config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.6,0.4,0.6,0.4,0.4,0.4,0.2");
    config.set_deserialize_strict("extruder_nozzle_slot", "0,1,2,3,5,6,7,8");

    const std::vector<NozzleInfo> list = topology_nozzle_list(config);
    REQUIRE(list.size() == 9);
    CHECK_FALSE(list[4].installed);
    for (size_t i = 0; i < list.size(); ++i) {
        CHECK(list[i].extruder_id == 0);
        CHECK(list[i].group_id == int(i));
    }
}

TEST_CASE("The nozzle list of a topology equals the per-type groups' list for every counts-only printer", "[MultiNozzle]")
{
    struct Case
    {
        const char                    *diameters;
        const char                    *max_counts;
        const char                    *volume_types;
        const char                    *stats;
        std::vector<NozzleGroupInfo> groups;
    };
    const Case row = GENERATE(values<Case>({
        {"0.4,0.4", "1,1", "Standard,Standard", "", {{"0.4", nvtStandard, 0, 1}, {"0.4", nvtStandard, 1, 1}}},
        {"0.4,0.4", "1,6", "Standard,Hybrid", "", {{"0.4", nvtStandard, 0, 1}, {"0.4", nvtHybrid, 1, 6}}},
        {"0.4,0.4", "1,6", "Standard,Hybrid", ";Standard#2|High Flow#2",
         {{"0.4", nvtStandard, 0, 1}, {"0.4", nvtStandard, 1, 2}, {"0.4", nvtHighFlow, 1, 2}}},
        {"0.4,0.4", "1,6", "Standard,Hybrid", ";High Flow#3|Standard#0", {{"0.4", nvtStandard, 0, 1}, {"0.4", nvtHighFlow, 1, 3}}},
        {"0.4,0.4", "1,6", "Standard,Standard", ";Standard#2|High Flow#4", {{"0.4", nvtStandard, 0, 1}, {"0.4", nvtStandard, 1, 2}}},
        {"0.4,0.4", "1,6", "Standard,Standard", "Standard#1;Standard#6", {{"0.4", nvtStandard, 0, 1}, {"0.4", nvtStandard, 1, 6}}},
        {"0.4,0.4", "1,6", "Standard", "", {{"0.4", nvtStandard, 0, 1}, {"0.4", nvtStandard, 1, 6}}},
        {"0.4,0.4", "1,6", "Standard,Standard", "Standard#1;Standard#6;High Flow#5", {{"0.4", nvtStandard, 0, 1}, {"0.4", nvtStandard, 1, 6}}},
    }));
    PrintConfig config;
    config.set_deserialize_strict("nozzle_diameter", row.diameters);
    config.set_deserialize_strict("extruder_max_nozzle_count", row.max_counts);
    config.set_deserialize_strict("nozzle_volume_type", row.volume_types);
    config.set_deserialize_strict("extruder_nozzle_stats", row.stats);

    const std::vector<NozzleInfo> expected = build_nozzle_list(row.groups);
    const std::vector<NozzleInfo> list     = topology_nozzle_list(config);
    REQUIRE(list.size() == expected.size());
    for (size_t i = 0; i < list.size(); ++i) {
        CHECK(list[i].diameter == expected[i].diameter);
        CHECK(list[i].volume_type == expected[i].volume_type);
        CHECK(list[i].extruder_id == expected[i].extruder_id);
        CHECK(list[i].group_id == expected[i].group_id);
        CHECK(list[i].installed == expected[i].installed);
    }
}

TEST_CASE("A filament size stored with two decimals groups onto the hotend of that size", "[MultiNozzle]")
{
    // The filament list and the printer sync store "0.60"; the nozzle list holds "0.6".
    const std::vector<std::string> keys = nozzle_diameter_keys_for_filaments({"0.40", "0.60", "", "0.4;0.6", "0.8"});
    REQUIRE(keys.size() == 5);
    CHECK(keys[0] == "0.4");
    CHECK(keys[1] == "0.6");
    CHECK(keys[2].empty());
    CHECK(keys[3] == "0.4;0.6");
    CHECK(keys[4] == "0.8");

    // H3C rack as synced from the printer: slot 0 a 0.4 Standard, slot 1 a 0.6 High Flow. Filament 2 (the body)
    // is set to 0.6 and prints first, filament 1 (a band on top) to 0.4.
    PrintConfig config;
    config.handle_hotend_as_extruder.value    = true;
    config.nozzle_diameter.values             = {0.4};
    config.extruder_max_nozzle_count.values   = {9};
    config.extruder_nozzle_count.values       = {2};
    config.extruder_nozzle_volume_type.values = {int(nvtStandard), int(nvtHighFlow)};
    config.extruder_nozzle_diameter.values    = {0.4, 0.6};
    config.extruder_nozzle_slot.values        = {0, 1};
    config.filament_diameter_map.values       = {"0.40", "0.60"};

    const auto topology = describe_topology(config, config);
    REQUIRE(topology.nozzles.size() == 9);
    for (size_t dock = 2; dock < topology.nozzles.size(); ++dock)
        CHECK_FALSE(topology.nozzles[dock].installed);

    FilamentGroupContext ctx{};
    ctx.nozzle_info.nozzle_list = build_nozzle_list(topology);
    REQUIRE(ctx.nozzle_info.nozzle_list.size() == 2);
    REQUIRE(ctx.nozzle_info.nozzle_list[1].diameter == "0.6");
    ctx.nozzle_info.extruder_nozzle_list = {{0, {0, 1}}};

    ctx.machine_info.max_group_size            = {2};
    ctx.machine_info.prefer_non_model_filament = {false};
    ctx.machine_info.master_extruder_id        = 0;
    ctx.machine_info.machine_filament_info.resize(1);

    const std::vector<std::vector<float>> matrix = {{0.f, 200.f}, {200.f, 0.f}};
    ctx.model_info.flush_matrix          = {matrix, matrix};
    ctx.model_info.unprintable_filaments.resize(1);
    ctx.model_info.layer_filaments       = {{1}, {1}, {0}};
    ctx.model_info.filament_info         = {{FilamentGroupUtils::Color("#000000"), "PETG", false},
                                            {FilamentGroupUtils::Color("#06402B"), "PETG", false}};
    ctx.model_info.filament_ids          = {"GFG00", "GFG00"};
    ctx.model_info.selected_nozzle_diameters = nozzle_diameter_keys_for_filaments(config.filament_diameter_map.values);

    ctx.group_info.total_filament_num = 2;
    ctx.group_info.max_gap_threshold  = 0.01;
    ctx.group_info.mode               = FGMode::FlushMode;
    ctx.group_info.strategy           = FGStrategy::BestCost;
    ctx.group_info.filament_volume_map.assign(2, int(nvtHybrid));

    ctx.speed_info.change_time_params  = {14.5f, 14.5f, 29.f, 29.f};
    ctx.speed_info.ams_preload_enabled = {false};

    FilamentGroup fg(ctx);
    const std::vector<int> nozzles = fg.calc_filament_group();
    REQUIRE(nozzles.size() == 2);
    CHECK(nozzles[0] == 0); // the 0.4 filament on the 0.4 Standard hotend
    CHECK(nozzles[1] == 1); // the 0.6 filament on the 0.6 High Flow hotend
}

TEST_CASE("Pruning physical rack orders preserves the winning order and every AMS alternative", "[MultiNozzle][FilamentGroup][Exhaustive]")
{
    // Three identical hotends share the second extruder. Their physical order can still
    // affect change time when the last filament on one layer starts the next.
    FilamentGroupContext ctx{};
    ctx.nozzle_info.nozzle_list = {{"0.4", nvtStandard, 0, 0}, {"0.4", nvtStandard, 1, 1},
                                   {"0.4", nvtStandard, 1, 2}, {"0.4", nvtStandard, 1, 3}};
    ctx.nozzle_info.extruder_nozzle_list = {{0, {0}}, {1, {1, 2, 3}}};
    ctx.machine_info.master_extruder_id  = 1;
    ctx.machine_info.max_group_size      = {5, 5};
    ctx.machine_info.prefer_non_model_filament = {false, false};
    ctx.machine_info.machine_filament_info.resize(2);
    ctx.model_info.unprintable_filaments.resize(2);
    ctx.model_info.filament_info.resize(5);
    ctx.model_info.filament_ids.assign(5, "GFA00");
    ctx.model_info.selected_nozzle_diameters.resize(5); // Multi-diameter mode with all five diameters on Auto.
    const std::vector<std::vector<float>> matrix = {
        {0, 150, 250, 300, 450}, {100, 0, 200, 300, 350}, {150, 200, 0, 250, 300},
        {400, 350, 300, 0, 150}, {500, 400, 250, 100, 0}};
    ctx.model_info.flush_matrix = {matrix, matrix};
    for (int i = 0; i < 5; ++i) {
        ctx.model_info.layer_filaments.push_back({0, 1, 2, 3, 4});
        ctx.model_info.layer_filaments.push_back({1, 2, 4});
        ctx.model_info.layer_filaments.push_back({0, 2, 3});
    }
    ctx.group_info.total_filament_num = 5;
    ctx.group_info.max_gap_threshold  = 0.01;
    ctx.group_info.mode               = FGMode::FlushMode;
    ctx.group_info.strategy           = FGStrategy::BestCost;
    ctx.group_info.filament_volume_map.assign(5, int(nvtHybrid));
    ctx.speed_info.change_time_params  = {14.5f, 14.5f, 29.f, 29.f};
    ctx.speed_info.ams_preload_enabled = {false, false};

    const bool pinned = GENERATE(false, true);
    if (pinned) {
        ctx.model_info.pinned_nozzles = {-1, 3};
        ctx.model_info.selected_nozzle_diameters[2] = "0.4";
        ctx.nozzle_info.per_nozzle_capacity = {2, 1, 1, 1};
    }

    // A custom sequence disables the bound. Decline every override so the full scorer
    // evaluates the same problem, including the alternatives kept for AMS matching.
    FilamentGroup reference(ctx);
    reference.get_custom_seq = [](int, std::vector<int> &) { return false; };
    REQUIRE(reference.count_exhaustive_groupings(false) == 4 * 4 * 4 * 4 * 4);
    int reference_flush = 0;
    const auto expected = reference.calc_filament_group(&reference_flush);
    FilamentGroup pruned(ctx);
    int flush = 0;
    const auto result = pruned.calc_filament_group(&flush);
    CHECK(result == expected);
    CHECK(flush == reference_flush);
    CHECK(pruned.get_memoryed_groups() == reference.get_memoryed_groups());
    if (pinned)
        CHECK(result.at(1) == 3);
}

TEST_CASE("A synced rack puts each hotend at the address the printer reports", "[MultiNozzle]")
{
    using Hotend = MultiNozzleUtils::ReportedRackHotend;

    SECTION("an H3C with two empty docks keeps every hotend at its address") {
        // An H3C with the hotend of address 0 on the toolhead and none at addresses 2 and 5.
        std::vector<Hotend> hotends;
        for (int addr : {1, 3, 4, 6, 7, 8})
            hotends.push_back({false, addr, addr});
        hotends.push_back({true, 0, 0});
        const std::vector<int> placed = MultiNozzleUtils::place_rack_hotends(hotends, 9);
        CHECK(placed == std::vector<int>{6, 0, -1, 1, 2, -1, 3, 4, 5});
    }

    SECTION("a reported address wins over the hotend id") {
        // The rack hotend with id 3 reports address 6, and the toolhead's hotend reports address 4.
        std::vector<Hotend> hotends = {{false, 1, 1}, {false, 3, 6}, {true, 0, 4}};
        const std::vector<int> placed = MultiNozzleUtils::place_rack_hotends(hotends, 9);
        CHECK(placed == std::vector<int>{-1, 0, -1, -1, 2, -1, 1, -1, -1});
    }

    SECTION("without addresses the toolhead's hotend takes the first vacant dock") {
        std::vector<Hotend> hotends = {{false, 1, std::nullopt}, {false, 3, std::nullopt}, {true, 0, std::nullopt}};
        const std::vector<int> placed = MultiNozzleUtils::place_rack_hotends(hotends, 4);
        CHECK(placed == std::vector<int>{2, 0, -1, 1});
    }

    SECTION("hotends outside the rack are left out") {
        std::vector<Hotend> hotends = {{false, 12, std::nullopt}, {true, 0, 9}, {false, 1, 1}};
        const std::vector<int> placed = MultiNozzleUtils::place_rack_hotends(hotends, 3);
        CHECK(placed == std::vector<int>{1, 2, -1});
    }
}

TEST_CASE("A hotend pulled from its dock is left out of the synced rack", "[MultiNozzle]")
{
    using Hotend = MultiNozzleUtils::ReportedRackHotend;

    // An H3C's nozzle report with the 0.2 hotend (id 24, dock 9) pulled out: it is still listed, with
    // status 1 like the TPU hotend in dock 8, but its bit in "exist" is clear.
    const nlohmann::json report = nlohmann::json::parse(R"({"exist":1099528339456,"hc":511,"info":[
        {"id":16,"addr_id":0,"diameter":0.4,"type":"HS01","stat":160},
        {"id":17,"addr_id":1,"diameter":0.6,"type":"HH01","stat":160},
        {"id":18,"addr_id":2,"diameter":0.4,"type":"HS01","stat":160},
        {"id":19,"addr_id":3,"diameter":0.6,"type":"HH01","stat":0},
        {"id":20,"addr_id":4,"diameter":0.4,"type":"HS01","stat":160},
        {"id":21,"addr_id":5,"diameter":0.4,"type":"HS01","stat":160},
        {"id":22,"addr_id":6,"diameter":0.4,"type":"HS01","stat":161},
        {"id":23,"addr_id":7,"diameter":0.4,"type":"HT01","stat":1},
        {"id":24,"addr_id":8,"diameter":0.2,"type":"HS01","stat":1}]})");
    const uint64_t exist = report["exist"].get<uint64_t>();

    std::vector<Hotend> present;
    for (const auto &hotend : report["info"]) {
        const int id = hotend["id"].get<int>();
        CHECK(MultiNozzleUtils::reported_hotend_present(exist, id) == (id != 24));
        if (MultiNozzleUtils::reported_hotend_present(exist, id))
            present.push_back({false, id - 0x10, hotend["addr_id"].get<int>()});
    }
    const std::vector<int> placed = MultiNozzleUtils::place_rack_hotends(present, 9);
    CHECK(placed == std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, -1});

    // Ids the mask cannot hold count as present.
    CHECK(MultiNozzleUtils::reported_hotend_present(0, -1));
    CHECK(MultiNozzleUtils::reported_hotend_present(0, 64));
    CHECK_FALSE(MultiNozzleUtils::reported_hotend_present(0, 63));
}

TEST_CASE("normalize_fdm_1 keeps only the chosen nozzle sizes the printer has", "[MultiNozzle]")
{
    // A 3MF saved with chosen sizes, sliced the way the CLI does: Print::apply() runs normalize_fdm_1().
    DynamicPrintConfig config;
    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    config.set_deserialize_strict("handle_hotend_as_extruder", "1");
    const std::vector<std::string> chosen  = {"0.8", "", "0.4"};
    const std::vector<std::string> cleared = {"", "", ""};
    const std::vector<std::string> only_04 = {"", "", "0.4"};
    config.set_key_value("filament_diameter_map", new ConfigOptionStrings(chosen));
    auto map = [&config]() { return config.option<ConfigOptionStrings>("filament_diameter_map")->values; };

    SECTION("Mode off: a 0.8 filament slices with the printer's 0.4 nozzle") {
        config.normalize_fdm_1();
        CHECK(map() == cleared);
    }
    SECTION("Mode on, every rack slot 0.4: the 0.8 pick is cleared and the 0.4 pick stays") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.4,0.4");
        config.normalize_fdm_1();
        CHECK(map() == only_04);
    }
    SECTION("Mode on, without a rack list, on a printer with one nozzle size") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.normalize_fdm_1();
        CHECK(map() == only_04);
    }
    SECTION("Mode on, a rack built of only 0.8 hotends: a lone 0.8 filament keeps its size") {
        // #18404's update_multi_nozzle_rack() builds this rack when every filament asks for 0.8 on a 0.4 printer.
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.8,0.8");
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.8"}));
        config.normalize_fdm_1();
        CHECK(map() == std::vector<std::string>{"0.8"});
        PrintConfig print_config;
        print_config.apply(config, true);
        CHECK(nozzle_diameter_for_filament(print_config, 1, true) == Catch::Approx(0.8));
    }
    SECTION("Mode on, a rack of only 0.8 hotends: a 0.4 pick is cleared") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.8,0.8");
        config.normalize_fdm_1();
        CHECK(map() == std::vector<std::string>{"0.8", "", ""});
    }
    SECTION("Mode on with a rack of mixed sizes: the chosen sizes stay") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.8,0.4");
        config.normalize_fdm_1();
        CHECK(map() == chosen);
    }
    SECTION("Mode on with a rack of mixed sizes: a size the rack lacks is cleared") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.6,0.4");
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.8", "0.6", "0.4;0.6", "0.4;0.8"}));
        config.normalize_fdm_1();
        CHECK(map() == std::vector<std::string>{"", "0.6", "0.4;0.6", ""});
    }
    SECTION("Mode on, two extruders of different sizes and no rack list: the chosen sizes stay") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("handle_hotend_as_extruder", "0");
        config.set_deserialize_strict("nozzle_diameter", "0.4,0.8");
        config.normalize_fdm_1();
        CHECK(map() == chosen);
    }
}

TEST_CASE("sync_mixed_filament_nozzle_diameters gives a mixed slot the size its components share", "[MultiNozzle]")
{
    // Filaments 1 and 2 are physical; slot 3 mixes them.
    DynamicPrintConfig config;
    config.set_key_value("filament_is_mixed", new ConfigOptionBools({false, false, true}));
    config.set_key_value("filament_mixed_components", new ConfigOptionStrings({"", "", "1,2"}));
    auto map = [&config]() { return config.option<ConfigOptionStrings>("filament_diameter_map")->values; };

    SECTION("Components that share a size give it to the mixed slot") {
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.6", "0.6", ""}));
        sync_mixed_filament_nozzle_diameters(config);
        const std::vector<std::string> values = map();
        REQUIRE(values.size() == 3);
        CHECK(values[0] == "0.6");
        CHECK(values[1] == "0.6");
        CHECK(string_to_double_decimal_point(values[2]) == Catch::Approx(0.6));
    }
    SECTION("Components of different sizes leave the mixed slot unsized, clearing an old size") {
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.6", "0.4", "0.6"}));
        sync_mixed_filament_nozzle_diameters(config);
        CHECK(map() == std::vector<std::string>{"0.6", "0.4", ""});
    }
    SECTION("An unsized component leaves the mixed slot unsized") {
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.6", "", "0.6"}));
        sync_mixed_filament_nozzle_diameters(config);
        CHECK(map() == std::vector<std::string>{"0.6", "", ""});
    }
}
