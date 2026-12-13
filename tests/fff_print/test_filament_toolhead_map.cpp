#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <math.h>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

constexpr int    toolhead_count       = 4;
constexpr int    filament_count       = 5;
constexpr double filament_diameter_mm = 1.75;

// Toolhead 1 is fed by filaments 1 and 2; toolheads 2 to 4 by one filament each.
const char *const        two_lanes_on_toolhead_1 = "1,1,2,3,4";
const std::vector<int>   two_lanes_on_toolhead_1_values{ 1, 1, 2, 3, 4 };

// Flush volume (mm3) between two 0-based filaments in the block of a 0-based toolhead.
// Every (toolhead, from, to) gives a different value, so a wrong pair or block shows up.
double flush_volume(int toolhead, int from, int to)
{
    return from == to ? 0. : 100. + 40. * from + 3. * to + 7. * toolhead;
}

double filament_cross_section()
{
    return M_PI / 4. * filament_diameter_mm * filament_diameter_mm;
}

// A non-BBL printer with four toolheads and five filaments, no prime tower, whose change
// G-code hands the flush length to the firmware the way an AFC setup does.
DynamicPrintConfig lane_printer_config(const std::string &filament_toolhead_map)
{
    DynamicPrintConfig config = multifilament_config(filament_count, {
        { "single_extruder_multi_material", "0" },
        { "enable_prime_tower",             "0" },
        { "ooze_prevention",                "0" },
        { "gcode_flavor",                   "klipper" },
        { "skirt_loops",                    "0" },
        { "brim_type",                      "no_brim" },
        { "layer_change_gcode",             "G92 E0\n" }, // validate() wants the relative E reset
    });
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.4,0.4,0.4");
    config.set_deserialize_strict("printer_extruder_id", "1,2,3,4");
    config.set_deserialize_strict("printer_extruder_variant",
        "Direct Drive Standard,Direct Drive Standard,Direct Drive Standard,Direct Drive Standard");
    config.set_deserialize_strict("extruder_printable_height", "0,0,0,0");

    // One filament x filament block per toolhead.
    std::vector<double> flush;
    for (int toolhead = 0; toolhead < toolhead_count; ++toolhead)
        for (int from = 0; from < filament_count; ++from)
            for (int to = 0; to < filament_count; ++to)
                flush.push_back(flush_volume(toolhead, from, to));
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats(flush));
    config.set_key_value("flush_multiplier", new ConfigOptionFloats(toolhead_count, 1.));
    config.set_key_value("flush_multiplier_fast", new ConfigOptionFloats(toolhead_count, 1.));
    config.set_key_value("grab_length", new ConfigOptionFloats(toolhead_count, 0.));

    config.set_key_value("filament_map", new ConfigOptionInts(filament_count, 1));
    config.set_key_value("change_filament_gcode", new ConfigOptionString("T[next_extruder] PURGE_LENGTH=[flush_length]\n"));
    config.set_key_value("filament_toolhead_map", new ConfigOptionString(filament_toolhead_map));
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

// Set up a 20 mm cube printed with `first_filament` (1-based).
void init_cube_on_filament(Print &print, Model &model, DynamicPrintConfig &config, int first_filament)
{
    all_regions_on_filament(config, first_filament);
    const auto overrides = object_on_filament(first_filament);
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);
}

// Slice a cube that starts on `first_filament` and changes to each of `changes` (1-based) in
// turn, one change every 2 mm, the way tool changes added on the layer slider do.
std::string slice_with_filament_changes(Print &print, Model &model, DynamicPrintConfig config, int first_filament,
                                        const std::vector<int> &changes)
{
    init_cube_on_filament(print, model, config, first_filament);
    CustomGCode::Info &ticks = model.plates_custom_gcodes[model.curr_plate_index];
    ticks.mode = CustomGCode::MultiAsSingle;
    for (size_t i = 0; i < changes.size(); ++i)
        ticks.gcodes.push_back({ 2. * double(i + 1), CustomGCode::ToolChange, changes[i], "", "" });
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

bool has_tool_count_warning(const std::vector<StringObjectException> &warnings)
{
    return std::any_of(warnings.begin(), warnings.end(), [](const StringObjectException &warning) {
        return warning.string.find("configured tool count") != std::string::npos;
    });
}

} // namespace

TEST_CASE("The flush length of a filament change is taken from the filament last in the incoming toolhead",
          "[filament_toolhead_map]")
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

    // Replay the changes with the filament each toolhead printed last (-1: not used yet).
    std::vector<int> last_filament_in_toolhead(toolhead_count, -1);
    int lane_swaps = 0, first_uses_with_another_lane = 0, changes_to_a_loaded_toolhead = 0;
    for (const FilamentChange &change : emitted) {
        const int toolhead = toolhead_of[change.filament] - 1;
        const int previous = last_filament_in_toolhead[toolhead];
        double    volume   = 0.;
        if (previous == -1) {
            // Unknown what the toolhead holds: the largest flush from its other lanes.
            for (int other = 0; other < filament_count; ++other)
                if (other != change.filament && toolhead_of[other] - 1 == toolhead)
                    volume = std::max(volume, flush_volume(toolhead, other, change.filament));
            if (volume > 0.)
                ++first_uses_with_another_lane;
        } else {
            volume = flush_volume(toolhead, previous, change.filament);
            ++(previous == change.filament ? changes_to_a_loaded_toolhead : lane_swaps);
        }
        INFO("change to filament " << change.filament + 1 << " on toolhead " << toolhead + 1 << ", toolhead last printed filament "
                                   << previous + 1);
        CHECK_THAT(change.flush_length, Catch::Matchers::WithinAbs(volume / filament_cross_section(), 0.05));
        last_filament_in_toolhead[toolhead] = change.filament;
    }
    // The sequence above must have exercised each rule.
    CHECK(first_uses_with_another_lane == 1);
    CHECK(lane_swaps == 3);
    CHECK(changes_to_a_loaded_toolhead == 1);
}

TEST_CASE("The first tool of a print flushes for the other filament of its toolhead", "[filament_toolhead_map]")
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
    config.set_deserialize_strict({ { "ooze_prevention", "1" }, { "standby_temperature_delta", "-30" } });
    return config;
}

} // namespace

TEST_CASE("Ooze prevention leaves a toolhead hot while it changes filament", "[filament_toolhead_map]")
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
}

TEST_CASE("Without a filament toolhead map the filaments are not placed by one", "[filament_toolhead_map]")
{
    Print print;
    Model model;
    const std::string gcode = slice_with_filament_changes(print, model, lane_printer_config(""), 1, { 2, 5, 1 });

    CHECK(print.config().filament_map.values != two_lanes_on_toolhead_1_values);
    CHECK(filament_changes(gcode).size() >= 3);
}

TEST_CASE("Print::validate checks the filament toolhead map", "[filament_toolhead_map]")
{
    SECTION("an entry that is not a toolhead of the printer is an error") {
        const std::string map = GENERATE(as<std::string>(), "1,1,2,9,4", "1,x", "0,1,2,3,4");
        CAPTURE(map);
        DynamicPrintConfig config = lane_printer_config(map);
        Print print;
        Model model;
        init_cube_on_filament(print, model, config, 1);

        const StringObjectException err = print.validate();
        REQUIRE_FALSE(err.string.empty());
        CHECK(err.opt_key == "filament_toolhead_map");
    }

    SECTION("a used filament past the end of the map is an error") {
        DynamicPrintConfig config = lane_printer_config("1,1,2");
        Print print;
        Model model;
        init_cube_on_filament(print, model, config, 5);

        CHECK_FALSE(print.validate().string.empty());
    }

    SECTION("an unused filament past the end of the map is accepted") {
        DynamicPrintConfig config = lane_printer_config("1,1,2");
        Print print;
        Model model;
        init_cube_on_filament(print, model, config, 1);

        const StringObjectException err = print.validate();
        INFO(err.string);
        CHECK(err.string.empty());
    }

    SECTION("a mapped filament past the toolhead count is accepted without the tool count warning") {
        DynamicPrintConfig config = lane_printer_config(two_lanes_on_toolhead_1);
        Print print;
        Model model;
        init_cube_on_filament(print, model, config, 5);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        INFO(err.string);
        CHECK(err.string.empty());
        CHECK_FALSE(has_tool_count_warning(warnings));
    }

    SECTION("the same filament warns about the tool count when there is no map") {
        DynamicPrintConfig config = lane_printer_config("");
        Print print;
        Model model;
        init_cube_on_filament(print, model, config, 5);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        INFO(err.string);
        CHECK(err.string.empty());
        CHECK(has_tool_count_warning(warnings));
    }
}
