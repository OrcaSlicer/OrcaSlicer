#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/GCode/ToolOrdering.hpp"
#include "libslic3r/LaneLayout.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <math.h>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

constexpr int    toolhead_count       = 4;
constexpr int    filament_count       = 5;
constexpr double filament_diameter_mm = 1.75;
constexpr double layer_height_mm      = 0.4;

// Toolhead 1 is fed by filaments 1 and 2; toolheads 2 to 4 by one filament each.
const char *const        two_lanes_on_toolhead_1 = "1,1,2,3,4";
const std::vector<int>   two_lanes_on_toolhead_1_values{ 1, 1, 2, 3, 4 };

// Flush volume (mm3) between two 0-based filaments in the block of a 0-based toolhead. With four
// toolheads and five filaments every (toolhead, from, to) gives a different value, so a wrong pair or
// block shows up.
double flush_volume(int toolhead, int from, int to)
{
    return from == to ? 0. : 100. + 40. * from + 3. * to + 7. * toolhead;
}

double filament_cross_section()
{
    return M_PI / 4. * filament_diameter_mm * filament_diameter_mm;
}

// A non-BBL printer with `toolheads` toolheads and `filaments` filaments, no prime tower, whose change
// G-code hands the flush length to the firmware the way an AFC setup does. Objects are one outer wall.
DynamicPrintConfig lane_printer_config(const std::string &lane_feeds, int toolheads = toolhead_count, int filaments = filament_count)
{
    DynamicPrintConfig config = multifilament_config(unsigned(filaments), {
        { "single_extruder_multi_material", "0" },
        { "enable_prime_tower",             "0" },
        { "ooze_prevention",                "0" },
        { "gcode_flavor",                   "klipper" },
        { "skirt_loops",                    "0" },
        { "brim_type",                      "no_brim" },
        { "layer_change_gcode",             "G92 E0\n" }, // validate() wants the relative E reset
        { "wall_loops",                     "1" },
        { "top_shell_layers",               "0" },
        { "bottom_shell_layers",            "0" },
        { "sparse_infill_density",          "0" },
        { "filament_map_mode",              "Auto For Flush" },
    });
    config.set_key_value("layer_height", new ConfigOptionFloat(layer_height_mm));
    config.set_key_value("initial_layer_print_height", new ConfigOptionFloat(layer_height_mm));
    std::string nozzle_diameters, extruder_ids, extruder_variants, printable_heights;
    for (int toolhead = 0; toolhead < toolheads; ++toolhead) {
        const std::string separator = toolhead == 0 ? "" : ",";
        nozzle_diameters  += separator + "0.4";
        extruder_ids      += separator + std::to_string(toolhead + 1);
        extruder_variants += separator + "Direct Drive Standard";
        printable_heights += separator + "0";
    }
    config.set_deserialize_strict("nozzle_diameter", nozzle_diameters);
    config.set_deserialize_strict("printer_extruder_id", extruder_ids);
    config.set_deserialize_strict("printer_extruder_variant", extruder_variants);
    config.set_deserialize_strict("extruder_printable_height", printable_heights);

    // One filament x filament block per toolhead.
    std::vector<double> flush;
    for (int toolhead = 0; toolhead < toolheads; ++toolhead)
        for (int from = 0; from < filaments; ++from)
            for (int to = 0; to < filaments; ++to)
                flush.push_back(flush_volume(toolhead, from, to));
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats(flush));
    config.set_key_value("flush_multiplier", new ConfigOptionFloats(size_t(toolheads), 1.));
    config.set_key_value("flush_multiplier_fast", new ConfigOptionFloats(size_t(toolheads), 1.));
    config.set_key_value("grab_length", new ConfigOptionFloats(size_t(toolheads), 0.));

    config.set_key_value("filament_map", new ConfigOptionInts(size_t(filaments), 1));
    config.set_key_value("change_filament_gcode", new ConfigOptionString("T[next_extruder] PURGE_LENGTH=[flush_length]\n"));
    config.set_key_value("lane_feeds", new ConfigOptionString(lane_feeds));
    return config;
}

// Print every feature with one filament (1-based); an unset feature filament falls back to 1.
void all_regions_on_filament(DynamicPrintConfig &config, int filament)
{
    for (const char *key : { "outer_wall_filament_id", "inner_wall_filament_id",
                             "sparse_infill_filament_id", "internal_solid_filament_id",
                             "top_surface_filament_id", "bottom_surface_filament_id" })
        config.set_deserialize_strict({ { key, std::to_string(filament) } });
}

std::vector<std::vector<ConfigBase::SetDeserializeItem>> object_on_filament(int filament)
{
    return { { ConfigBase::SetDeserializeItem(std::string("extruder"), std::to_string(filament)) } };
}

// Set up a 20 layers high box printed with `first_filament` (1-based).
void init_box_on_filament(Print &print, Model &model, DynamicPrintConfig &config, int first_filament)
{
    all_regions_on_filament(config, first_filament);
    const auto overrides = object_on_filament(first_filament);
    init_print(std::vector<TriangleMesh>{ make_cube(10., 10., 20 * layer_height_mm) }, print, model, config, &overrides);
}

// Slice a box that starts on `first_filament` and changes to each of `changes` (1-based) in
// turn, one change every 2 layers, the way tool changes added on the layer slider do.
std::string slice_with_filament_changes(Print &print, Model &model, DynamicPrintConfig config, int first_filament,
                                        const std::vector<int> &changes)
{
    init_box_on_filament(print, model, config, first_filament);
    CustomGCode::Info &ticks = model.plates_custom_gcodes[model.curr_plate_index];
    ticks.mode = CustomGCode::MultiAsSingle;
    for (size_t i = 0; i < changes.size(); ++i)
        ticks.gcodes.push_back({ 2. * layer_height_mm * double(i + 1), CustomGCode::ToolChange, changes[i], "", "" });
    print.apply(model, config);
    return Slic3r::Test::gcode(print);
}

struct FilamentChange
{
    int    filament;     // 0-based
    double flush_length; // mm of filament
};

// The "T<n> PURGE_LENGTH=<mm>" lines the change G-code produced, in print order.
std::vector<FilamentChange> filament_changes(const std::string &gcode)
{
    static const std::regex change_line(R"(^T(\d+) PURGE_LENGTH=(-?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?))");
    std::vector<FilamentChange> changes;
    std::istringstream          stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        std::smatch match;
        if (std::regex_search(line, match, change_line))
            changes.push_back({ std::stoi(match[1]), std::stod(match[2]) });
    }
    return changes;
}

// The rules a replay of filament changes went through.
struct ReplayedChanges
{
    int first_uses_with_another_lane{ 0 };
    int lane_swaps{ 0 };
    int changes_to_a_loaded_toolhead{ 0 };
};

// Checks that each emitted change carries the flush length of its toolhead's block, from the filament the
// toolhead printed last. Filament f feeds the 1-based toolhead toolhead_of[f].
ReplayedChanges check_flush_lengths(const std::vector<FilamentChange> &emitted, const std::vector<int> &toolhead_of)
{
    // The filament each toolhead printed last (-1: not used yet).
    std::vector<int> last_filament_in_toolhead(size_t(*std::max_element(toolhead_of.begin(), toolhead_of.end())), -1);
    ReplayedChanges  replayed;
    for (const FilamentChange &change : emitted) {
        const int toolhead = toolhead_of[change.filament] - 1;
        const int previous = last_filament_in_toolhead[toolhead];
        double    volume   = 0.;
        if (previous == -1) {
            // Unknown what the toolhead holds: the largest flush from its other lanes.
            for (int other = 0; other < int(toolhead_of.size()); ++other)
                if (other != change.filament && toolhead_of[other] - 1 == toolhead)
                    volume = std::max(volume, flush_volume(toolhead, other, change.filament));
            if (volume > 0.)
                ++replayed.first_uses_with_another_lane;
        } else {
            volume = flush_volume(toolhead, previous, change.filament);
            ++(previous == change.filament ? replayed.changes_to_a_loaded_toolhead : replayed.lane_swaps);
        }
        INFO("change to filament " << change.filament + 1 << " on toolhead " << toolhead + 1 << ", toolhead last printed filament "
                                   << previous + 1);
        CHECK_THAT(change.flush_length, Catch::Matchers::WithinAbs(volume / filament_cross_section(), 0.05));
        last_filament_in_toolhead[toolhead] = change.filament;
    }
    return replayed;
}

bool has_tool_count_warning(const std::vector<StringObjectException> &warnings)
{
    return std::any_of(warnings.begin(), warnings.end(), [](const StringObjectException &warning) {
        return warning.string.find("configured tool count") != std::string::npos;
    });
}

} // namespace

TEST_CASE("The flush length of a filament change is taken from the filament last in the incoming toolhead",
          "[LaneFeeds]")
{
    const std::vector<int> &toolhead_of = two_lanes_on_toolhead_1_values; // 1-based toolhead per 0-based filament
    const int               first_filament = 3;
    // 1-based. Covers: toolhead 1's first use while it has another lane, a lane swap on
    // toolhead 1, first uses of single-lane toolheads, a return to toolhead 1 that needs the
    // other lane, and a return to a toolhead that still holds its filament.
    const std::vector<int> changes{ 2, 1, 5, 2, 3, 1, 4 };

    Print print;
    Model model;
    const std::string gcode = slice_with_filament_changes(print, model, lane_printer_config(two_lanes_on_toolhead_1),
                                                          first_filament, changes);

    CHECK(print.config().filament_map.values == toolhead_of);
    CHECK(print.config().filament_map_mode.value == fmmManual);

    // The first tool selection of the print runs the change G-code too.
    const std::vector<FilamentChange> emitted = filament_changes(gcode);

    std::vector<int> emitted_filaments;
    for (const FilamentChange &change : emitted)
        emitted_filaments.push_back(change.filament + 1);
    std::vector<int> selected_filaments{ first_filament };
    selected_filaments.insert(selected_filaments.end(), changes.begin(), changes.end());
    REQUIRE(emitted_filaments == selected_filaments);

    const ReplayedChanges replayed = check_flush_lengths(emitted, toolhead_of);
    // The sequence above must have exercised each rule.
    CHECK(replayed.first_uses_with_another_lane == 1);
    CHECK(replayed.lane_swaps == 3);
    CHECK(replayed.changes_to_a_loaded_toolhead == 1);
}

TEST_CASE("The first tool of a print flushes for the other filament of its toolhead", "[LaneFeeds]")
{
    Print print;
    Model model;
    // Start on filament 1, whose toolhead may still hold filament 2 from an earlier print.
    const std::string gcode = slice_with_filament_changes(print, model, lane_printer_config(two_lanes_on_toolhead_1), 1, { 3 });

    const std::vector<FilamentChange> emitted = filament_changes(gcode);
    REQUIRE(emitted.size() == 2);
    CHECK(emitted[0].filament == 0);
    CHECK_THAT(emitted[0].flush_length, Catch::Matchers::WithinAbs(flush_volume(0, 1, 0) / filament_cross_section(), 0.05));
    // Filament 3 has toolhead 2 to itself.
    CHECK(emitted[1].filament == 2);
    CHECK_THAT(emitted[1].flush_length, Catch::Matchers::WithinAbs(0., 0.05));
}

TEST_CASE("The first use of a toolhead flushes for no slot that is never loaded", "[LaneFeeds]")
{
    // Filament 3 is the only one loaded in its toolhead: filament 6 has no lane, or the lane beside it belongs to slot 4,
    // which mixes filaments 1 and 2.
    const bool mixed_slot = GENERATE(false, true);
    CAPTURE(mixed_slot);
    DynamicPrintConfig config = mixed_slot ? lane_printer_config("1,1,2,2,3", toolhead_count, 4) : lane_printer_config("2,2,1,3,4", toolhead_count, 6);
    if (mixed_slot)
        config.set_deserialize_strict({ { "filament_is_mixed", "0,0,0,1" }, { "filament_mixed_components", ";;;1,2" } });

    Print print;
    Model model;
    const std::vector<FilamentChange> emitted = filament_changes(slice_with_filament_changes(print, model, config, 3, { 1 }));

    REQUIRE(emitted.size() == 2);
    CHECK(emitted[0].filament == 2);
    CHECK_THAT(emitted[0].flush_length, Catch::Matchers::WithinAbs(0., 0.05));
}

TEST_CASE("A lane_feeds changed together with the filament of the model sets the filament map at once", "[LaneFeeds]")
{
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    Print print;
    Model model;
    init_box_on_filament(print, model, config, 1);
    print.process();

    // Filament 2, which the first slice did not use, moves to toolhead 2.
    config.set_deserialize_strict("lane_feeds", "1,2,2,3,4");
    all_regions_on_filament(config, 2);
    model.objects.front()->config.set_key_value("extruder", new ConfigOptionInt(2));
    print.apply(model, config);

    CHECK(print.config().filament_map.values == std::vector<int>{ 1, 2, 2, 3, 4 });
}

TEST_CASE("Crossed lanes print each filament with the nozzle of the toolhead its lane feeds", "[LaneFeeds]")
{
    const auto [filament, nozzle_diameter] = GENERATE(table<int, double>({ { 1, 0.6 }, { 2, 0.4 } }));
    CAPTURE(filament);
    DynamicPrintConfig config = lane_printer_config("2,1", 2, 2);
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.6");
    Print print;
    Model model;
    init_box_on_filament(print, model, config, filament);
    print.process();

    const LayerRegion *walls = print.objects().front()->layers().front()->regions().front();
    CHECK_THAT(walls->flow(frExternalPerimeter).nozzle_diameter(), Catch::Matchers::WithinAbs(nozzle_diameter, 1e-4));
}

namespace {

struct Standby
{
    int  filament;   // 0-based filament whose heater is addressed
    bool heater_off; // set to 0 rather than to a standby temperature
};

// The "M104 S<temp> T<n> ... ;cooldown" lines ooze prevention writes before a tool change.
std::vector<Standby> standby_commands(const std::string &gcode)
{
    static const std::regex standby_line(R"(^M104 S(\d+) T(\d+).*;cooldown)");
    std::vector<Standby> commands;
    std::istringstream   stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        std::smatch match;
        if (std::regex_search(line, match, standby_line))
            commands.push_back({ std::stoi(match[2]), std::stoi(match[1]) == 0 });
    }
    return commands;
}

DynamicPrintConfig lane_printer_config_with_ooze_prevention()
{
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    // preheat_time 0 keeps the standby command of a toolhead that is used again soon.
    config.set_deserialize_strict({ { "ooze_prevention", "1" }, { "standby_temperature_delta", "-30" }, { "preheat_time", "0" } });
    return config;
}

} // namespace

TEST_CASE("Ooze prevention leaves a toolhead hot while it changes filament", "[LaneFeeds]")
{
    SECTION("no standby on a filament change within a toolhead") {
        Print print;
        Model model;
        // 1 -> 2 and 2 -> 1 stay on toolhead 1; 2 -> 3 and 3 -> 2 change toolhead.
        const std::string gcode = slice_with_filament_changes(print, model, lane_printer_config_with_ooze_prevention(), 1, { 2, 3, 2, 1 });

        const std::vector<Standby> standby = standby_commands(gcode);
        REQUIRE(standby.size() == 2);
        CHECK(standby[0].filament == 1);
        CHECK_FALSE(standby[0].heater_off);
        CHECK(standby[1].filament == 2);
    }

    SECTION("a toolhead is not switched off while another of its filaments is still to print") {
        Print print;
        Model model;
        // Filament 2 prints for the last time before filament 3, but filament 1 uses its toolhead later.
        const std::string gcode = slice_with_filament_changes(print, model, lane_printer_config_with_ooze_prevention(), 2, { 3, 1 });

        const std::vector<Standby> standby = standby_commands(gcode);
        REQUIRE(standby.size() == 2);
        CHECK(standby[0].filament == 1);
        CHECK_FALSE(standby[0].heater_off);
    }

    SECTION("without a lane list every filament change is a change of toolhead") {
        Print print;
        Model model;
        DynamicPrintConfig config = lane_printer_config_with_ooze_prevention();
        config.set_deserialize_strict("lane_feeds", "");

        CHECK(standby_commands(slice_with_filament_changes(print, model, config, 1, { 2, 1 })).size() == 2);
    }
}

TEST_CASE("lane_feeds on a one-toolhead rack flushes nothing per toolhead and leaves the filament map to the rack", "[LaneFeeds]")
{
    Print              print;
    Model              model;
    DynamicPrintConfig config = lane_printer_config("1:1,1:2,1:3", 1, 3);
    config.set_deserialize_strict("extruder_max_nozzle_count", "3");
    init_box_on_filament(print, model, config, 1);

    CHECK_FALSE(print.flushes_per_toolhead());
    CHECK(print.filament_map_assigns_tools());
}

TEST_CASE("Print::validate checks lane_feeds", "[LaneFeeds]")
{
    SECTION("a used filament past the end of the map is an error") {
        DynamicPrintConfig config = lane_printer_config("1,1,2");
        Print print;
        Model model;
        init_box_on_filament(print, model, config, 5);

        CHECK_FALSE(print.validate().string.empty());
    }

    SECTION("a synced filament past the end of the map prints from its toolhead where a changer takes the map") {
        const bool changer = GENERATE(false, true);
        DynamicPrintConfig config = lane_printer_config("1,1,2");
        config.set_deserialize_strict("filament_synced_toolhead", "0,0,0,0,4");
        if (changer)
            config.set_deserialize_strict("device_changer", "afc");
        Print print;
        Model model;
        init_box_on_filament(print, model, config, 5);

        CHECK(print.validate().string.empty() == changer);
        if (changer)
            CHECK(print.get_filament_maps()[4] == 4);
    }

    SECTION("an unused filament past the end of the map is accepted") {
        DynamicPrintConfig config = lane_printer_config("1,1,2");
        Print print;
        Model model;
        init_box_on_filament(print, model, config, 1);

        const StringObjectException err = print.validate();
        INFO(err.string);
        CHECK(err.string.empty());
    }

    SECTION("a mapped filament past the toolhead count is accepted without the tool count warning") {
        DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
        Print print;
        Model model;
        init_box_on_filament(print, model, config, 5);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        INFO(err.string);
        CHECK(err.string.empty());
        CHECK_FALSE(has_tool_count_warning(warnings));
    }

    SECTION("the same filament is renumbered onto the tools when there is no map") {
        DynamicPrintConfig config = lane_printer_config("");
        Print print;
        Model model;
        init_box_on_filament(print, model, config, 5);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        INFO(err.string);
        CHECK(err.string.empty());
        CHECK_FALSE(has_tool_count_warning(warnings));
    }
}

namespace {

struct FilamentBox
{
    int filament; // 1-based
    int layers;
};

// 10 mm square boxes, each printed with its own filament, set up but not sliced.
void init_boxes(Print &print, Model &model, const DynamicPrintConfig &config, const std::vector<FilamentBox> &boxes, bool arrange = true)
{
    std::vector<TriangleMesh> meshes;
    std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides;
    for (const FilamentBox &box : boxes) {
        meshes.push_back(make_cube(10., 10., box.layers * layer_height_mm));
        overrides.push_back(object_on_filament(box.filament).front());
        for (const char *key : { "outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id",
                                 "internal_solid_filament_id", "top_surface_filament_id", "bottom_surface_filament_id" })
            overrides.back().emplace_back(std::string(key), std::to_string(box.filament));
    }
    init_print(std::move(meshes), print, model, config, &overrides, arrange);
}

std::string slice_boxes(Print &print, Model &model, const DynamicPrintConfig &config, const std::vector<FilamentBox> &boxes)
{
    init_boxes(print, model, config, boxes);
    return Slic3r::Test::gcode(print);
}

// The flush lengths of the changes added up, without the first change onto each toolhead, which loads
// a filament rather than swapping lanes. Filament f feeds the 1-based toolhead toolhead_of[f].
double lane_swap_flushed_length(const std::vector<FilamentChange> &changes, const std::vector<int> &toolhead_of)
{
    std::vector<bool> toolhead_used(size_t(*std::max_element(toolhead_of.begin(), toolhead_of.end())), false);
    double            length = 0.;
    for (const FilamentChange &change : changes) {
        const size_t toolhead = size_t(toolhead_of[size_t(change.filament)] - 1);
        if (toolhead_used[toolhead])
            length += change.flush_length;
        toolhead_used[toolhead] = true;
    }
    return length;
}

std::vector<int> filaments_of(const std::vector<FilamentChange> &changes)
{
    std::vector<int> filaments;
    for (const FilamentChange &change : changes)
        filaments.push_back(change.filament);
    return filaments;
}

} // namespace

TEST_CASE("Print::validate warns that the prime tower does not flush where a toolhead prints several filaments", "[LaneFeeds]")
{
    // The second filament prints on toolhead 1 beside filament 1, or on toolhead 2.
    const auto [second_filament, warns] = GENERATE(table<int, bool>({ { 2, true }, { 3, false } }));
    CAPTURE(second_filament);
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    config.set_deserialize_strict({ { "enable_prime_tower", "1" }, { "wipe_tower_x", "20" }, { "wipe_tower_y", "20" } });
    Print print;
    Model model;
    init_boxes(print, model, config, { { 1, 4 }, { second_filament, 4 } });
    REQUIRE(print.has_wipe_tower());

    std::vector<StringObjectException> warnings;
    const StringObjectException err = print.validate(&warnings);
    INFO(err.string);
    CHECK(err.string.empty());
    CHECK(std::any_of(warnings.begin(), warnings.end(),
                      [](const StringObjectException &warning) { return warning.opt_key == "lane_feeds"; }) == warns);
}

TEST_CASE("No lane layout advice without a configured lane_feeds", "[LaneFeeds][LaneLayout]")
{
    // With an AMS on each toolhead, as on a Bambu printer, each lane feeds a known toolhead, but no unit lists the
    // tool of each lane and nothing takes a filament_mapping.
    DynamicPrintConfig config = lane_printer_config("");
    config.set_deserialize_strict("extruder_ams_count", "4#1;4#1;4#1;4#1");
    Print print;
    Model model;
    init_boxes(print, model, config, { { 1, 4 }, { 2, 4 } });
    print.process();

    REQUIRE(print.topology()->own_lanes(0) == 4);
    CHECK_FALSE(print.lane_layout_advice());
}

TEST_CASE("The lane layout advice takes no extruder_ams_count unit for lanes", "[LaneFeeds][LaneLayout]")
{
    const std::vector<FilamentBox> boxes{ { 1, 4 }, { 2, 4 }, { 3, 4 }, { 4, 4 }, { 5, 4 } };
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    // Only filaments 4 and 5 change into each other for free, so they belong together on toolhead 1, the one with two lanes.
    std::vector<double> &flush = config.option<ConfigOptionFloats>("flush_volumes_matrix")->values;
    for (int toolhead = 0; toolhead < toolhead_count; ++toolhead)
        for (const int change : { 3 * filament_count + 4, 4 * filament_count + 3 })
            flush[size_t(toolhead * filament_count * filament_count + change)] = 0.;
    Print print;
    Model model;
    init_boxes(print, model, config, boxes);
    print.process();

    // As the command line sets it in the automatic map modes.
    config.set_deserialize_strict("extruder_ams_count", "1#0|4#1;1#0|4#1;1#0|4#1;1#0|4#1");
    Print ams_print;
    Model ams_model;
    init_boxes(ams_print, ams_model, config, boxes);
    ams_print.process();

    REQUIRE(ams_print.topology()->own_lanes(0) == 6);
    REQUIRE(print.lane_layout_advice());
    REQUIRE(ams_print.lane_layout_advice());
    CHECK(print.lane_layout_advice()->moves_filaments());
    CHECK(ams_print.lane_layout_advice()->lane_of_filament == print.lane_layout_advice()->lane_of_filament);
}

TEST_CASE("The lane layout advice says when the nozzle sizes of the toolheads differ", "[LaneFeeds][LaneLayout]")
{
    const auto [nozzle_diameters, differ] = GENERATE(table<std::string, bool>({ { "0.4,0.4,0.4,0.4", false }, { "0.4,0.4,0.6,0.4", true } }));
    CAPTURE(nozzle_diameters);
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    config.set_deserialize_strict("nozzle_diameter", nozzle_diameters);
    Print print;
    Model model;
    init_boxes(print, model, config, { { 1, 4 }, { 2, 4 } });
    print.process();

    REQUIRE(print.lane_layout_advice());
    CHECK(print.lane_layout_advice()->nozzle_sizes_differ == differ);
}

namespace {

// The 0-based filaments each layer prints, in the order the G-code generator was given them.
std::vector<std::vector<unsigned int>> layer_filament_orders(const Print &print)
{
    std::vector<std::vector<unsigned int>> orders;
    for (const LayerTools &layer : print.tool_ordering())
        orders.push_back(layer.extruders);
    return orders;
}

// The 0-based filaments the change G-code selects on each layer. The first selection of the print
// counts to the first layer even when it comes before the layer change.
std::vector<std::vector<int>> filament_selections_per_layer(const std::string &gcode)
{
    std::vector<std::vector<int>> layers;
    std::vector<int>              before_first_layer;
    std::istringstream            stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        if (line.rfind(";LAYER_CHANGE", 0) == 0) {
            layers.emplace_back(layers.empty() ? before_first_layer : std::vector<int>());
            continue;
        }
        if (line.rfind('T', 0) != 0)
            continue;
        for (const FilamentChange &change : filament_changes(line))
            (layers.empty() ? before_first_layer : layers.back()).push_back(change.filament);
    }
    return layers;
}

// The selections filament_selections_per_layer() reads when each layer prints its filaments in
// the given order: a layer that starts with the filament already printing does not select it again.
std::vector<std::vector<int>> selections_of(const std::vector<std::vector<unsigned int>> &orders)
{
    std::vector<std::vector<int>> selections;
    int                           printing = -1;
    for (const std::vector<unsigned int> &order : orders) {
        std::vector<int> &layer = selections.emplace_back();
        for (const unsigned int filament : order) {
            if (int(filament) != printing)
                layer.push_back(int(filament));
            printing = int(filament);
        }
    }
    return selections;
}

// The 0-based filaments, in ascending order, of the boxes that have a layer at print_z.
std::vector<unsigned int> filaments_of_boxes_at(const Print &print, const Model &model, const std::vector<FilamentBox> &boxes, coordf_t print_z)
{
    std::vector<unsigned int> filaments;
    for (const PrintObject *object : print.objects()) {
        // The print holds its own copy of the model, whose objects keep their ids.
        const auto box = size_t(std::find_if(model.objects.begin(), model.objects.end(),
                                             [object](const ModelObject *model_object) { return model_object->id() == object->model_object()->id(); }) -
                                model.objects.begin());
        if (box < boxes.size() && object->get_layer_at_printz(print_z, EPSILON) != nullptr)
            filaments.push_back(unsigned(boxes[box].filament - 1));
    }
    std::sort(filaments.begin(), filaments.end());
    return filaments;
}

// Times a toolhead changes from one of its filaments to another when the 0-based filaments are
// selected in this order and filament f feeds the 1-based toolhead toolhead_of[f].
int lane_swaps_of(const std::vector<int> &filaments, const std::vector<int> &toolhead_of)
{
    std::vector<int> last_filament_of_toolhead(size_t(*std::max_element(toolhead_of.begin(), toolhead_of.end())), -1);
    int              swaps = 0;
    for (const int filament : filaments) {
        int &last = last_filament_of_toolhead[size_t(toolhead_of[size_t(filament)] - 1)];
        if (last != -1 && last != filament)
            ++swaps;
        last = filament;
    }
    return swaps;
}

// For each layer, the times the 1-based toolhead changes between its filaments while printing the
// layer, starting from the filament it printed last on an earlier layer.
std::vector<int> lane_swaps_per_layer(const std::vector<std::vector<unsigned int>> &orders, const std::vector<int> &toolhead_of, int toolhead)
{
    std::vector<int> swaps;
    int              last = -1;
    for (const std::vector<unsigned int> &order : orders) {
        int &layer_swaps = swaps.emplace_back(0);
        for (const unsigned int filament : order) {
            if (toolhead_of[filament] != toolhead)
                continue;
            if (last != -1 && last != int(filament))
                ++layer_swaps;
            last = int(filament);
        }
    }
    return swaps;
}

bool prints_filaments(const std::vector<unsigned int> &order, unsigned int first, unsigned int second)
{
    return std::find(order.begin(), order.end(), first) != order.end() && std::find(order.begin(), order.end(), second) != order.end();
}

// Checks that the 1-based toolhead changes filament exactly once on each layer that prints both of
// the 0-based filaments, its only ones, and returns the number of those layers. The first layer is
// ordered for bed adhesion, so the turns start on the second.
int check_one_lane_swap_per_layer(const std::vector<std::vector<unsigned int>> &orders, const std::vector<int> &toolhead_of, int toolhead,
                                  unsigned int first, unsigned int second)
{
    const std::vector<int> swaps            = lane_swaps_per_layer(orders, toolhead_of, toolhead);
    int                    layers_with_both = 0;
    for (size_t layer = 1; layer < orders.size(); ++layer) {
        if (!prints_filaments(orders[layer], first, second))
            continue;
        ++layers_with_both;
        INFO("toolhead " << toolhead << ", layer " << layer + 1);
        CHECK(swaps[layer] == 1);
    }
    return layers_with_both;
}

const std::vector<FilamentBox> boxes_on_all_filaments{ { 1, 10 }, { 2, 8 }, { 3, 6 }, { 4, 4 }, { 5, 2 } };
// All five filaments print on every layer.
const std::vector<FilamentBox> boxes_of_one_height_on_all_filaments{ { 1, 8 }, { 2, 8 }, { 3, 8 }, { 4, 8 }, { 5, 8 } };

// Checks that the print the advice is for flushes and swaps lanes as the changes in its G-code do. Filament f
// feeds the 1-based toolhead toolhead_of[f].
void check_current_layout_cost(const LaneLayoutAdvice &advice, const std::vector<FilamentChange> &emitted, const std::vector<int> &toolhead_of)
{
    // Each emitted length is rounded for the G-code.
    CHECK_THAT(advice.current.flushed_length,
               Catch::Matchers::WithinAbs(lane_swap_flushed_length(emitted, toolhead_of), 0.01 * double(emitted.size())));
    CHECK(advice.current.lane_swaps == lane_swaps_of(filaments_of(emitted), toolhead_of));
}

// Slices the boxes again with each filament on the toolhead of the lane the advice gives it, and checks
// that the print flushes and swaps lanes as the advice promised. lane_toolheads: the 1-based toolhead of
// each lane.
void check_advised_layout_cost(const LaneLayoutAdvice &advice, const DynamicPrintConfig &config, const std::vector<int> &lane_toolheads,
                               const std::vector<FilamentBox> &boxes)
{
    std::vector<int> advised_toolheads;
    std::string      advised_lane_toolheads;
    for (size_t filament = 0; filament < advice.lane_of_filament.size(); ++filament) {
        advised_toolheads.push_back(lane_toolheads[size_t(advice.lane_of_filament[filament])]);
        advised_lane_toolheads += (filament == 0 ? "" : ",") + std::to_string(advised_toolheads.back());
    }
    DynamicPrintConfig advised_config = config;
    advised_config.set_key_value("lane_feeds", new ConfigOptionString(advised_lane_toolheads));

    Print advised_print;
    Model advised_model;
    const std::vector<FilamentChange> advised = filament_changes(slice_boxes(advised_print, advised_model, advised_config, boxes));
    CHECK_THAT(advice.best.flushed_length,
               Catch::Matchers::WithinAbs(lane_swap_flushed_length(advised, advised_toolheads), 0.01 * double(advised.size())));
    CHECK(advice.best.lane_swaps == lane_swaps_of(filaments_of(advised), advised_toolheads));
}

} // namespace

TEST_CASE("Every filament prints on every layer of its box when toolheads are fed by several lanes", "[LaneFeeds]")
{
    Print print;
    Model model;
    const std::string gcode = slice_boxes(print, model, lane_printer_config(two_lanes_on_toolhead_1), boxes_on_all_filaments);

    const std::vector<std::vector<unsigned int>> orders = layer_filament_orders(print);
    REQUIRE_FALSE(orders.empty());
    size_t printed_layers = 0, object_layers = 0;
    for (const LayerTools &layer : print.tool_ordering()) {
        std::vector<unsigned int> printed = layer.extruders;
        std::sort(printed.begin(), printed.end());
        INFO("layer at z " << layer.print_z);
        CHECK(printed == filaments_of_boxes_at(print, model, boxes_on_all_filaments, layer.print_z));
        printed_layers += printed.size();
    }
    for (const PrintObject *object : print.objects())
        object_layers += object->layer_count();
    CHECK(printed_layers == object_layers);

    CHECK(filament_selections_per_layer(gcode) == selections_of(orders));
}

TEST_CASE("Two toolheads fed by two lanes each print their filaments in turns from layer to layer", "[LaneFeeds]")
{
    // Filaments 1 and 2 share toolhead 1, filaments 3 and 4 toolhead 2. Toolhead 4 is not fed.
    const std::vector<int> toolhead_of{ 1, 1, 2, 2, 3 };

    Print print;
    Model model;
    const std::string gcode = slice_boxes(print, model, lane_printer_config("1,1,2,2,3"), { { 1, 12 }, { 2, 10 }, { 3, 9 }, { 4, 8 } });

    CHECK(print.config().filament_map.values == toolhead_of);
    const std::vector<std::vector<unsigned int>> orders = layer_filament_orders(print);
    REQUIRE(filament_selections_per_layer(gcode) == selections_of(orders));

    for (const int toolhead : { 1, 2 }) {
        const auto first = unsigned(2 * (toolhead - 1));
        INFO("toolhead " << toolhead);
        CHECK(check_one_lane_swap_per_layer(orders, toolhead_of, toolhead, first, first + 1) > 5);
    }
}

TEST_CASE("A toolhead fed by two lanes changes filament once a layer when all five filaments print on every layer",
          "[LaneFeeds]")
{
    Print print;
    Model model;
    const std::string gcode = slice_boxes(print, model, lane_printer_config(two_lanes_on_toolhead_1), boxes_of_one_height_on_all_filaments);

    const std::vector<std::vector<unsigned int>> orders = layer_filament_orders(print);
    REQUIRE(filament_selections_per_layer(gcode) == selections_of(orders));
    CHECK(check_one_lane_swap_per_layer(orders, two_lanes_on_toolhead_1_values, 1, 0, 1) > 5);
}

TEST_CASE("Each layer starts with the filament the previous layer ended on when a toolhead has no lane", "[LaneFeeds]")
{
    // Toolhead 2 has no lane, so the toolheads with filaments are 1, 3 and 4. Filaments 1 and 3 print
    // on toolheads 1 and 3.
    DynamicPrintConfig config = lane_printer_config("1,1,3,3,4");
    Print print;
    Model model;
    init_boxes(print, model, config, { { 1, 8 }, { 3, 8 } });
    const StringObjectException err = print.validate();
    INFO(err.string);
    REQUIRE(err.string.empty());
    CHECK(print.config().filament_map.values == std::vector<int>{ 1, 1, 3, 3, 4 });

    const std::vector<std::vector<int>> selections = filament_selections_per_layer(Slic3r::Test::gcode(print));
    REQUIRE(selections.size() > 6);
    for (size_t layer = 1; layer < selections.size(); ++layer) {
        INFO("layer " << layer + 1);
        CHECK(selections[layer].size() == 1);
    }
}

TEST_CASE("The lane layout advice of a print flushes and swaps lanes as its G-code does", "[LaneFeeds][LaneLayout]")
{
    const std::string tower = GENERATE(as<std::string>{}, "no", "type1", "type2");
    CAPTURE(tower);
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    // Toolhead 1 flushes 80.7 mm3 for the lane swap 1 -> 2, less than the smallest purge of a Type 1 tower, and 114 mm3 for 2 -> 1.
    config.set_key_value("flush_multiplier", new ConfigOptionFloats(toolhead_count, 0.9));
    config.set_key_value("grab_length", new ConfigOptionFloats(toolhead_count, 5.));
    if (tower != "no")
        config.set_deserialize_strict({ { "enable_prime_tower", "1" }, { "wipe_tower_type", tower }, { "wipe_tower_x", "20" }, { "wipe_tower_y", "20" } });

    Print print;
    Model model;
    const std::vector<FilamentChange> emitted = filament_changes(slice_boxes(print, model, config, boxes_on_all_filaments));
    REQUIRE(print.has_wipe_tower() == (tower != "no"));

    const std::optional<LaneLayoutAdvice> &advice = print.lane_layout_advice();
    REQUIRE(advice);
    check_current_layout_cost(*advice, emitted, two_lanes_on_toolhead_1_values);

    // Filaments 1 and 2 share toolhead 1 on the layers of the two tallest boxes, so the advice moves
    // one of them off it, and printing with the toolheads it gives the filaments flushes what it promised.
    CHECK(advice->moves_filaments());
    CHECK(advice->best.flushed_length < advice->current.flushed_length);
    check_advised_layout_cost(*advice, config, two_lanes_on_toolhead_1_values, boxes_on_all_filaments);
}

TEST_CASE("The lane layout advice of a print with a sub-layer mix swaps lanes as its G-code does", "[LaneFeeds][LaneLayout]")
{
    // Slot 4 mixes filaments 1 and 2, which every layer after the first prints in that order.
    const std::vector<int>         toolhead_of{ 1, 1, 2, 2 };
    const std::vector<FilamentBox> boxes{ { 4, 10 }, { 3, 10 } };
    DynamicPrintConfig             config = lane_printer_config("1,1,2,2", 2, 4);
    config.set_deserialize_strict({ { "filament_is_mixed", "0,0,0,1" }, { "filament_mixed_components", ";;;1,2" }, { "enable_mixed_color_sublayer", "1" } });

    Print print;
    Model model;
    const std::vector<FilamentChange> emitted = filament_changes(slice_boxes(print, model, config, boxes));

    const std::optional<LaneLayoutAdvice> &advice = print.lane_layout_advice();
    REQUIRE(advice);
    check_current_layout_cost(*advice, emitted, toolhead_of);
    check_advised_layout_cost(*advice, config, toolhead_of, boxes);
}

TEST_CASE("The lane layout advice leaves a mixed slot out of the lanes", "[LaneFeeds][LaneLayout]")
{
    // Slot 5 mixes filaments 1 and 2, so lane 5 is free for one of them.
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    config.set_deserialize_strict({ { "filament_is_mixed", "0,0,0,0,1" }, { "filament_mixed_components", ";;;;1,2" } });
    Print print;
    Model model;
    init_boxes(print, model, config, { { 5, 10 } });
    print.process();

    REQUIRE(print.lane_layout_advice());
    CHECK(print.lane_layout_advice()->lane_of_filament == std::vector<int>{ 0, 4, 2, 3, 4 });
}

TEST_CASE("Eight toolheads fed by twenty lanes in mixed order flush as the change rule says and as the lane layout advice promises",
          "[LaneFeeds][LaneLayout]")
{
    // Toolheads 4, 6, 7 and 8 are fed by two lanes, the others by three.
    const int              toolheads = 8, filaments = 20;
    const std::vector<int> toolhead_of{ 3, 1, 3, 2, 8, 5, 1, 6, 4, 7, 2, 5, 8, 6, 4, 7, 1, 3, 2, 5 };
    // Filaments 1 and 3 share toolhead 3, and filaments 2 and 7 toolhead 1, on every layer of the tall
    // boxes; filaments 4, 5 and 6 have toolheads 2, 8 and 5 to themselves. The 8!/1! = 40320 ways alone
    // to give the seven printed filaments different toolheads exceed the 2000 layouts the advice tries
    // all of, so the stepwise search runs.
    const std::vector<FilamentBox> boxes{ { 1, 8 }, { 3, 8 }, { 2, 8 }, { 7, 8 }, { 4, 4 }, { 5, 4 }, { 6, 4 } };
    const DynamicPrintConfig config = lane_printer_config("3,1,3,2,8,5,1,6,4,7,2,5,8,6,4,7,1,3,2,5", toolheads, filaments);

    Print print;
    Model model;
    init_boxes(print, model, config, boxes);
    const StringObjectException err = print.validate();
    INFO(err.string);
    REQUIRE(err.string.empty());
    const std::string gcode = Slic3r::Test::gcode(print);
    CHECK(print.config().filament_map.values == toolhead_of);

    const std::vector<std::vector<unsigned int>> orders = layer_filament_orders(print);
    REQUIRE(filament_selections_per_layer(gcode) == selections_of(orders));
    const std::vector<FilamentChange> emitted  = filament_changes(gcode);
    const ReplayedChanges             replayed = check_flush_lengths(emitted, toolhead_of);
    // Every toolhead has another lane, so the first use of each of the five printed toolheads flushes.
    CHECK(replayed.first_uses_with_another_lane == 5);
    CHECK(check_one_lane_swap_per_layer(orders, toolhead_of, 3, 0, 2) > 5);
    CHECK(check_one_lane_swap_per_layer(orders, toolhead_of, 1, 1, 6) > 5);

    const std::optional<LaneLayoutAdvice> &advice = print.lane_layout_advice();
    REQUIRE(advice);
    // Each emitted length is rounded for the G-code.
    CHECK_THAT(advice->current.flushed_length,
               Catch::Matchers::WithinAbs(lane_swap_flushed_length(emitted, toolhead_of), 0.01 * double(emitted.size())));
    CHECK(advice->current.lane_swaps == replayed.lane_swaps);

    REQUIRE(advice->lane_of_filament.size() == size_t(filaments));
    std::vector<bool> lane_taken(toolhead_of.size(), false);
    for (const int lane : advice->lane_of_filament) {
        REQUIRE(lane >= 0);
        REQUIRE(lane < int(toolhead_of.size()));
        CHECK_FALSE(lane_taken[size_t(lane)]);
        lane_taken[size_t(lane)] = true;
    }

    // One step of the search moves filament 3 to a free lane of toolhead 4, 6 or 7: toolhead 3 then no
    // longer swaps lanes on every layer.
    CHECK(advice->moves_filaments());
    CHECK(advice->best.flushed_length < advice->current.flushed_length);
    check_advised_layout_cost(*advice, config, toolhead_of, boxes);
}

TEST_CASE("A custom layer filament sequence is kept on a toolhead fed by two lanes", "[LaneFeeds]")
{
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    // Layers 3 to 5 print filament 2, then 3, then 1: toolhead 1 is left and taken up again.
    config.set_deserialize_strict({ { "other_layers_print_sequence_nums", "1" }, { "other_layers_print_sequence", "3,5,2,3,1" } });
    const size_t                    first_custom_layer = 2, last_custom_layer = 4; // 0-based
    const std::vector<unsigned int> custom_order{ 1, 2, 0 };
    // Reduced purging acts on cyclic ordering only, where it groups the filaments of each toolhead.
    const std::string ordering = GENERATE(as<std::string>{}, "default", "cyclic");
    CAPTURE(ordering);
    config.set_deserialize_strict({ { "toolchange_ordering", ordering }, { "toolchange_cyclic_reduce_purge", true } });

    Print print;
    Model model;
    const std::string gcode = slice_boxes(print, model, config, { { 1, 12 }, { 2, 11 }, { 3, 6 } });

    const std::vector<std::vector<unsigned int>> orders = layer_filament_orders(print);
    REQUIRE(orders.size() > last_custom_layer + 6);
    REQUIRE(filament_selections_per_layer(gcode) == selections_of(orders));

    for (size_t layer = first_custom_layer; layer <= last_custom_layer; ++layer) {
        INFO("layer " << layer + 1);
        CHECK(orders[layer] == custom_order);
    }

    const std::vector<int> swaps = lane_swaps_per_layer(orders, two_lanes_on_toolhead_1_values, 1);
    int other_layers_with_both = 0;
    for (size_t layer = 1; layer < orders.size(); ++layer) {
        if ((layer >= first_custom_layer && layer <= last_custom_layer) || !prints_filaments(orders[layer], 0, 1))
            continue;
        ++other_layers_with_both;
        INFO("layer " << layer + 1);
        CHECK(swaps[layer] <= 1);
    }
    CHECK(other_layers_with_both > 5);
}

TEST_CASE("Printing by object with a configured lane_feeds slices and gives no lane layout advice", "[LaneFeeds][LaneLayout]")
{
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    config.set_deserialize_strict({ { "print_sequence", "by object" }, { "extruder_clearance_radius", "20" } });

    Print print;
    Model model;
    init_boxes(print, model, config, { { 1, 4 }, { 2, 2 } }, false);
    model.objects[0]->instances.front()->set_offset(Vec3d(60., 100., 0.));
    model.objects[1]->instances.front()->set_offset(Vec3d(140., 100., 0.));
    print.apply(model, config);

    const StringObjectException err = print.validate();
    INFO(err.string);
    REQUIRE(err.string.empty());

    const std::vector<int> filaments = filaments_of(filament_changes(Slic3r::Test::gcode(print)));
    CHECK(std::count(filaments.begin(), filaments.end(), 0) > 0);
    CHECK(std::count(filaments.begin(), filaments.end(), 1) > 0);
    CHECK_FALSE(print.lane_layout_advice());
}

namespace {

// The lane printer with toolhead 1 fed by filaments 1 and 2, with cyclic tool change ordering.
// cyclic_order: 1-based filament numbers, empty for ascending.
DynamicPrintConfig cyclic_lane_printer_config(bool reduce_purge, const std::string &cyclic_order = "")
{
    DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
    config.set_deserialize_strict({ { "toolchange_ordering", "cyclic" },
                                    { "toolchange_cyclic_order", cyclic_order },
                                    { "toolchange_cyclic_reduce_purge", reduce_purge } });
    return config;
}

// The 1-based toolheads a layer prints with, in order, once for each run of their filaments.
std::vector<int> toolheads_in_order(const std::vector<unsigned int> &order, const std::vector<int> &toolhead_of)
{
    std::vector<int> toolheads;
    for (const unsigned int filament : order)
        if (toolheads.empty() || toolheads.back() != toolhead_of[filament])
            toolheads.push_back(toolhead_of[filament]);
    return toolheads;
}

// Checks that every layer after the first, which is ordered for bed adhesion, prints with the 1-based
// toolheads in the expected order, and returns the number of those layers.
int check_toolhead_order_per_layer(const std::vector<std::vector<unsigned int>> &orders, const std::vector<int> &toolhead_of,
                                   const std::vector<int> &expected)
{
    for (size_t layer = 1; layer < orders.size(); ++layer) {
        INFO("layer " << layer + 1);
        CHECK(toolheads_in_order(orders[layer], toolhead_of) == expected);
    }
    return std::max(int(orders.size()) - 1, 0);
}

} // namespace

TEST_CASE("Cyclic ordering with reduced purging prints the toolheads in a fixed order and changes the lane of a toolhead once a layer",
          "[LaneFeeds]")
{
    Print print;
    Model model;
    const std::string gcode = slice_boxes(print, model, cyclic_lane_printer_config(true), boxes_of_one_height_on_all_filaments);

    const std::vector<std::vector<unsigned int>> orders = layer_filament_orders(print);
    REQUIRE(filament_selections_per_layer(gcode) == selections_of(orders));
    // The lowest filaments of toolheads 1 to 4 are filaments 1, 3, 4 and 5.
    CHECK(check_toolhead_order_per_layer(orders, two_lanes_on_toolhead_1_values, { 1, 2, 3, 4 }) > 5);
    CHECK(check_one_lane_swap_per_layer(orders, two_lanes_on_toolhead_1_values, 1, 0, 1) > 5);

    // Toolhead 1 starts each layer with the filament it ended the previous one on: filaments 1 and 2
    // trade places from layer to layer.
    const auto filament_1_first = [](const std::vector<unsigned int> &order) {
        return std::find(order.begin(), order.end(), 0u) < std::find(order.begin(), order.end(), 1u);
    };
    for (size_t layer = 2; layer < orders.size(); ++layer) {
        INFO("layer " << layer + 1);
        CHECK(filament_1_first(orders[layer]) != filament_1_first(orders[layer - 1]));
    }

    // Only toolhead 1 has another lane, so only its first use flushes from an unknown filament. It swaps
    // lanes once on the first layer, which prints both of its filaments, and once on each later layer.
    const ReplayedChanges replayed = check_flush_lengths(filament_changes(gcode), two_lanes_on_toolhead_1_values);
    CHECK(replayed.first_uses_with_another_lane == 1);
    CHECK(replayed.lane_swaps == int(orders.size()));
}

TEST_CASE("Cyclic ordering without reduced purging prints the filaments in ascending order and changes the lane of a toolhead twice a layer",
          "[LaneFeeds]")
{
    Print print;
    Model model;
    const std::string gcode = slice_boxes(print, model, cyclic_lane_printer_config(false), boxes_of_one_height_on_all_filaments);

    const std::vector<std::vector<unsigned int>> orders = layer_filament_orders(print);
    REQUIRE(orders.size() > 6);
    REQUIRE(filament_selections_per_layer(gcode) == selections_of(orders));
    const std::vector<unsigned int> ascending{ 0, 1, 2, 3, 4 };
    for (size_t layer = 1; layer < orders.size(); ++layer) {
        INFO("layer " << layer + 1);
        CHECK(orders[layer] == ascending);
    }

    // From the third layer on toolhead 1 starts holding filament 2, the last of the layer before:
    // 2 -> 1 -> 2 is two lane swaps.
    const std::vector<int> swaps = lane_swaps_per_layer(orders, two_lanes_on_toolhead_1_values, 1);
    for (size_t layer = 2; layer < orders.size(); ++layer) {
        INFO("layer " << layer + 1);
        CHECK(swaps[layer] == 2);
    }
}

TEST_CASE("Cyclic ordering with reduced purging ranks the toolheads by the custom cyclic order", "[LaneFeeds]")
{
    Print print;
    Model model;
    const std::string gcode = slice_boxes(print, model, cyclic_lane_printer_config(true, "3,2,1,4,5"), boxes_of_one_height_on_all_filaments);

    const std::vector<std::vector<unsigned int>> orders = layer_filament_orders(print);
    REQUIRE(filament_selections_per_layer(gcode) == selections_of(orders));
    // Filament 3 (toolhead 2) ranks first, then filament 2 (toolhead 1); filaments 4 and 5 (toolheads 3
    // and 4) follow.
    CHECK(check_toolhead_order_per_layer(orders, two_lanes_on_toolhead_1_values, { 2, 1, 3, 4 }) > 5);
    CHECK(check_one_lane_swap_per_layer(orders, two_lanes_on_toolhead_1_values, 1, 0, 1) > 5);
}

TEST_CASE("Cyclic ordering with reduced purging keeps the toolhead order when a filament of a toolhead stops printing",
          "[LaneFeeds]")
{
    Print print;
    Model model;
    // Filament 2 stops after 7 layers; toolhead 1 keeps printing filament 1 up to layer 14.
    const std::string gcode = slice_boxes(print, model, cyclic_lane_printer_config(true),
                                          { { 1, 14 }, { 2, 7 }, { 3, 14 }, { 4, 14 }, { 5, 14 } });

    const std::vector<std::vector<unsigned int>> orders = layer_filament_orders(print);
    REQUIRE(filament_selections_per_layer(gcode) == selections_of(orders));
    // Toolhead 1 ranks by filament 1 on every layer, with or without filament 2.
    CHECK(check_toolhead_order_per_layer(orders, two_lanes_on_toolhead_1_values, { 1, 2, 3, 4 }) > 5);
    CHECK(check_one_lane_swap_per_layer(orders, two_lanes_on_toolhead_1_values, 1, 0, 1) > 5);

    // The first layer without filament 2 may change back from it to filament 1; the later ones keep
    // filament 1.
    const std::vector<int> swaps = lane_swaps_per_layer(orders, two_lanes_on_toolhead_1_values, 1);
    int layers_without_filament_2 = 0;
    for (size_t layer = 1; layer < orders.size(); ++layer) {
        if (std::find(orders[layer].begin(), orders[layer].end(), 1u) != orders[layer].end())
            continue;
        if (++layers_without_filament_2 == 1)
            continue;
        INFO("layer " << layer + 1);
        CHECK(swaps[layer] == 0);
    }
    CHECK(layers_without_filament_2 > 5);
}

TEST_CASE("The lane layout advice of a print with cyclic ordering and reduced purging flushes and swaps lanes as its G-code does",
          "[LaneFeeds][LaneLayout]")
{
    const DynamicPrintConfig config = cyclic_lane_printer_config(true);
    Print print;
    Model model;
    const std::vector<FilamentChange> emitted = filament_changes(slice_boxes(print, model, config, boxes_on_all_filaments));

    const std::optional<LaneLayoutAdvice> &advice = print.lane_layout_advice();
    REQUIRE(advice);
    check_current_layout_cost(*advice, emitted, two_lanes_on_toolhead_1_values);
    // The advised layout is sliced with the same cyclic settings.
    check_advised_layout_cost(*advice, config, two_lanes_on_toolhead_1_values, boxes_on_all_filaments);
}
