#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/MultiMaterialSegmentation.hpp"

#include "test_helpers.hpp"
#include "test_utils.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

// 0-based tool indices used by extrusions whose role comment contains `role` (needs gcode_comments).
static std::set<int> tools_for_role(const std::string& gcode, const std::string& role)
{
    std::set<int> tools;
    int current_tool = 0;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader& self, const GCodeReader::GCodeLine& line) {
        const std::string cmd(line.cmd());
        if (cmd.size() >= 2 && cmd[0] == 'T' && std::isdigit((unsigned char)cmd[1]))
            current_tool = std::stoi(cmd.substr(1));
        else if (line.extruding(self) && std::string(line.comment()).find(role) != std::string::npos)
            tools.insert(current_tool);
    });
    return tools;
}

TEST_CASE("Painted filaments slice when the display palette is shorter than the filament list", "[MultiFilament][Regression]")
{
    auto config = multifilament_config(2, {
        { "filament_colour", "#FF0000" },
        { "enable_prime_tower", "0" },
        { "gcode_comments", "1" }
    });
    Print print;
    Model model;
    init_print({cube(10)}, print, model, config);
    auto *volume = model.objects.front()->volumes.front();
    TriangleSelector selector(volume->mesh());
    // Paint one side with the second filament, leaving the rest on the first.
    selector.set_facet(4, EnforcerBlockerType::Extruder2);
    selector.set_facet(5, EnforcerBlockerType::Extruder2);
    REQUIRE(volume->mmu_segmentation_facets.set(selector));
    print.apply(model, config);
    PrintObject *object = print.objects_mutable().front();
    object->slice();
    const auto segmentation = multi_material_segmentation_by_painting(*object, [] {});
    REQUIRE_FALSE(segmentation.empty());
    bool second_filament_present = false;
    for (const auto &layer : segmentation) {
        REQUIRE(layer.size() == 2);
        second_filament_present |= !layer[1].empty();
    }
    REQUIRE(second_filament_present);
}

TEST_CASE("Spiral vase mode prints a model painted all over with a filament other than its own", "[MultiFilament]")
{
    // Painting the whole cube leaves only filament 2. Painting half of it, or limiting the paint to a band near the
    // walls, leaves two filaments, which spiral vase can't print. Beam interlocking turns the band off.
    const bool all_over = GENERATE(true, false);
    const std::string band_key = GENERATE("", "mmu_segmented_region_max_width", "mmu_segmented_region_interlocking_depth");
    const bool beam = GENERATE(false, true);
    CAPTURE(all_over, band_key, beam);
    auto config = multifilament_config(2, {
        { "spiral_mode",        1 },
        { "enable_prime_tower", 0 },
        { "skirt_loops",        0 },
        { "brim_type",          "no_brim" },
        { "gcode_comments",     1 },
        { "layer_change_gcode", "G92 E0" },
        { "interlocking_beam",  beam },
    });
    if (!band_key.empty())
        config.set_deserialize_strict(band_key, "1");
    Print print;
    Model model;
    init_print({cube(20)}, print, model, config);
    ModelVolume *volume = model.objects.front()->volumes.front();
    TriangleSelector selector(volume->mesh());
    const int facets = int(volume->mesh().its.indices.size());
    for (int facet = 0; facet < (all_over ? facets : facets / 2); ++facet)
        selector.set_facet(facet, EnforcerBlockerType::Extruder2);
    REQUIRE(volume->mmu_segmentation_facets.set(selector));
    CHECK(volume->is_mm_painted_everywhere() == all_over);
    print.apply(model, config);

    const std::string error = print.validate().string;
    if (!all_over || (!band_key.empty() && !beam)) {
        CHECK_THAT(error, Catch::Matchers::ContainsSubstring("more than one material"));
        return;
    }
    INFO(error);
    REQUIRE(error.empty());
    const std::string gcode = Test::gcode(print);
    CHECK(tools_for_role(gcode, "perimeter") == std::set<int>{ 1 });
    CHECK(tools_for_role(gcode, "infill") == std::set<int>{ 1 });
}

TEST_CASE("Filament shrinkage applies to a model painted all over with a filament other than its own", "[MultiFilament]")
{
    const bool all_over = GENERATE(true, false);
    const std::string band_key = GENERATE("", "mmu_segmented_region_max_width");
    CAPTURE(all_over, band_key);
    auto config = multifilament_config(2, {
        { "filament_shrink",         "100%,90%" },
        { "enable_prime_tower",      0 },
        { "xy_contour_compensation", 0. },
        { "layer_change_gcode",      "G92 E0" },
    });
    if (!band_key.empty())
        config.set_deserialize_strict(band_key, "1");
    Print print;
    Model model;
    init_print({cube(20)}, print, model, config);
    ModelVolume *volume = model.objects.front()->volumes.front();
    TriangleSelector selector(volume->mesh());
    const int facets = int(volume->mesh().its.indices.size());
    for (int facet = 0; facet < (all_over ? facets : facets / 2); ++facet)
        selector.set_facet(facet, EnforcerBlockerType::Extruder2);
    REQUIRE(volume->mmu_segmentation_facets.set(selector));
    print.apply(model, config);

    std::vector<StringObjectException> warnings;
    REQUIRE(print.validate(&warnings).string.empty());
    const bool applied = all_over && band_key.empty();
    const bool mismatch_warning = std::any_of(warnings.begin(), warnings.end(), [](const StringObjectException &w) {
        return w.string.find("Filament shrinkage will not be used") != std::string::npos;
    });
    CHECK(mismatch_warning == !applied);
    print.process();
    const PrintObject &object = *print.objects().front();
    const BoundingBox extents = get_extents(object.get_layer(int(object.layer_count() / 2))->lslices);
    CHECK_THAT(unscale<double>(extents.size().x()), Catch::Matchers::WithinAbs(applied ? 20. * 100. / 90. : 20., 0.01));
}

// X where the nozzle sits while each tagged _WAIT_FOR_TEMP_ON_WIPE_TOWER M109 blocks:
// the nearest preceding G1 carrying an X (the park travel emitted just before the wait).
static std::vector<double> wait_park_xs(const std::string& gcode)
{
    std::vector<std::string> lines;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);)
        lines.emplace_back(std::move(line));
    std::vector<double> xs;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].rfind("M109", 0) != 0 || lines[i].find("_WAIT_FOR_TEMP_ON_WIPE_TOWER") == std::string::npos)
            continue;
        for (size_t j = i; j-- > 0;) {
            if (lines[j].rfind("G1 ", 0) != 0)
                continue;
            const size_t x_pos = lines[j].find('X');
            if (x_pos == std::string::npos)
                continue;
            xs.push_back(std::stod(lines[j].substr(x_pos + 1)));
            break;
        }
    }
    return xs;
}

// Estimated print time at each 1-based line of an exported G-code file, from a second
// GCodeProcessor pass over it. MoveVertex::time is the duration of one move and gcode_id is the
// line it came from (already rebased past the M73 insertions), so the running sum before the first
// move of a line is the elapsed time at that line. The file carries its own config footer, so
// process_file configures the processor from the settings the export itself used; the G-code comes
// from a non-Bambu print, so the processor reads it as one.
static std::vector<double> elapsed_time_by_line(const std::string& gcode)
{
    ScopedTemporaryFile temp_gcode(".gcode");
    {
        std::ofstream os(temp_gcode.string());
        os << gcode;
    }
    GCodeProcessor processor;
    processor.set_machine(Machine::from_bambu_flag(false));
    processor.process_file(temp_gcode.string());

    constexpr size_t    NORMAL  = size_t(PrintEstimatedStatistics::ETimeMode::Normal);
    const size_t        n_lines = size_t(std::count(gcode.begin(), gcode.end(), '\n')) + 2;
    std::vector<double> elapsed(n_lines, 0.);
    double              running = 0.;
    size_t              next    = 0;
    for (const auto& move : processor.get_result().moves) {
        const size_t id = std::min<size_t>(move.gcode_id, n_lines - 1);
        while (next <= id)
            elapsed[next++] = running;
        running += move.time[NORMAL];
    }
    while (next < n_lines)
        elapsed[next++] = running;
    return elapsed;
}

// The temperature-relevant projection of `gcode`: every M104/M109/Tn line, plus the toolchange and
// priming markers that anchor them, in order. A preheat -- an M104 the GCodeProcessor backtrace
// inserts mid-object, outside any block, naming a tool other than the one currently loaded -- also
// carries "lead <n>s", the estimated time from there to the tool change it heats for, which is the
// property preheat_time controls. No other temperature command gets one: for an M104 retargeting
// the active tool (the first-layer-to-other-layers bump) or one inside a block, the distance to the
// next Tn is a layer time or a handful of moves and says nothing about preheat_time. Everything
// else is dropped, so the trace does not move when travel, tower geometry or line numbering do.
static std::vector<std::string> temperature_trace(const std::string& gcode)
{
    std::vector<std::string> lines;
    std::istringstream       stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        line.erase(0, line.find_first_not_of(" \t"));
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        lines.emplace_back(std::move(line));
    }
    const std::vector<double> elapsed = elapsed_time_by_line(gcode);

    const auto is_tool = [](const std::string& l) { return l.size() >= 2 && l[0] == 'T' && std::isdigit((unsigned char) l[1]); };
    const auto is_temp = [](const std::string& l) { return l.rfind("M104", 0) == 0 || l.rfind("M109", 0) == 0; };
    const auto marker  = [](const std::string& l) -> const char* {
        for (const char* m : { "; CP TOOLCHANGE START", "; CP TOOLCHANGE END", "; CP PRIMING START", "; CP PRIMING END" })
            if (l.find(m) != std::string::npos)
                return m;
        return nullptr;
    };

    // Tool a "T<n>" line, or the "T<n>" argument of an M104, names -- or -1 when it names none.
    const auto tool_of = [&is_tool](const std::string& l) -> int {
        size_t t = std::string::npos; // index of the 'T'
        if (is_tool(l))
            t = 0;
        else if (l.rfind("M104", 0) == 0 && l.find(" T") != std::string::npos)
            t = l.find(" T") + 1;
        if (t == std::string::npos || t + 1 >= l.size() || !std::isdigit((unsigned char) l[t + 1]))
            return -1;
        return std::stoi(l.substr(t + 1));
    };

    std::vector<std::string> trace;
    bool                     in_block     = false;
    int                      current_tool = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (const char* m = marker(lines[i])) {
            in_block = std::string(m).find("START") != std::string::npos;
            trace.emplace_back(m); // the marker alone: some carry a trailing tool id, some do not
        } else if (is_tool(lines[i]) || is_temp(lines[i])) {
            std::string entry = lines[i];
            const int   named = tool_of(lines[i]);
            if (!in_block && lines[i].rfind("M104", 0) == 0 && current_tool != -1 && named != -1 && named != current_tool) {
                size_t tn = i;
                while (tn < lines.size() && !is_tool(lines[tn]))
                    ++tn;
                if (tn < lines.size()) {
                    char lead[32];
                    std::snprintf(lead, sizeof(lead), "\tlead %.1fs", elapsed[tn + 1] - elapsed[i + 1]);
                    entry += lead;
                }
            }
            if (is_tool(lines[i]))
                current_tool = named;
            trace.emplace_back(std::move(entry));
        }
    }
    return trace;
}

// "M104 S240 T0 ; preheat T0 time: 31s<TAB>lead 30.9s" carries the same quantity twice, and both
// vary by toolchain: the backtrace picks the first line at least preheat_time out, so a sub-tenth
// difference in the estimate selects a neighbouring move and "lead" steps by that move's duration.
// Tolerate "lead", still far below the tens of seconds a displaced preheat would shift it. Check
// "time:" against its own entry's "lead" instead of across runs -- being a rounding of it, that
// still catches a change in how it is derived without tracking the absolute estimate.
static constexpr double TRACE_TIME_TOLERANCE_S = 1.5;
static constexpr double TRACE_ROUNDING_SLACK_S = 0.05; // correct rounding keeps |time - lead| <= 0.5

struct TraceEntry
{
    std::string           text;   // timing values replaced by a placeholder
    std::optional<double> time_s;
    std::optional<double> lead_s;
};

static TraceEntry parse_trace_entry(const std::string& entry)
{
    TraceEntry out;
    std::string text = entry;

    // Split off the tail only when it really is a "lead <n>s", so an unexpected one still compares.
    const size_t tab = text.find('\t');
    if (tab != std::string::npos) {
        const std::string tail = text.substr(tab + 1); // "lead 30.2s"
        const size_t      sp   = tail.find(' ');
        if (sp != std::string::npos && sp + 1 < tail.size()
            && std::isdigit(static_cast<unsigned char>(tail[sp + 1]))) {
            out.lead_s = std::stod(tail.substr(sp + 1));
            text.erase(tab);
        }
    }

    static constexpr std::string_view k_time = "time: ";
    const size_t                      at     = text.find(k_time);
    // Require a digit first: a dots-only run would otherwise reach std::stod and throw.
    if (at != std::string::npos && at + k_time.size() < text.size()
        && std::isdigit(static_cast<unsigned char>(text[at + k_time.size()]))) {
        const size_t first = at + k_time.size();
        size_t       last  = first;
        while (last < text.size() && (std::isdigit(static_cast<unsigned char>(text[last])) || text[last] == '.'))
            ++last;
        out.time_s = std::stod(text.substr(first, last - first));
        text.replace(first, last - first, "<n>"); // surrounding text, incl. the "s", still compared
    }

    out.text = std::move(text);
    return out;
}

static bool timings_match(const std::optional<double>& a, const std::optional<double>& b)
{
    if (a.has_value() != b.has_value())
        return false;
    return !a.has_value() || std::abs(*a - *b) <= TRACE_TIME_TOLERANCE_S;
}

// "time:" must be its own entry's "lead" rounded to a whole second.
static bool time_is_rounded_lead(const TraceEntry& e)
{
    if (!e.time_s.has_value() || !e.lead_s.has_value())
        return true; // nothing to cross-check
    return std::abs(*e.time_s - *e.lead_s) <= 0.5 + TRACE_ROUNDING_SLACK_S;
}

// `a` is the slice under test, `b` the recorded golden.
static bool trace_entries_match(const std::string& a, const std::string& b)
{
    const auto x = parse_trace_entry(a);
    const auto y = parse_trace_entry(b);
    if (x.text != y.text)
        return false;
    // A field appearing or disappearing is a real change even though the values are tolerated.
    if (x.time_s.has_value() != y.time_s.has_value())
        return false;
    return timings_match(x.lead_s, y.lead_s) && time_is_rounded_lead(x);
}

// Tool index = filament id - 1; brim and skirt follow the wall filament.
TEST_CASE("Each feature prints with its assigned filament", "[MultiFilament]")
{
    auto [infill_filament, wall_filament] = GENERATE(table<int, int>({ {1, 1}, {1, 2}, {2, 1}, {2, 2} }));
    DYNAMIC_SECTION("infill filament " << infill_filament << ", wall filament " << wall_filament) {
        const std::string gcode = slice({ cube(20) },
            multifilament_config(2, {
                { "sparse_infill_filament_id",  infill_filament },
                { "internal_solid_filament_id", infill_filament },
                { "top_surface_filament_id",    infill_filament },
                { "bottom_surface_filament_id", infill_filament },
                { "outer_wall_filament_id",     wall_filament },
                { "inner_wall_filament_id",     wall_filament },
                { "skirt_loops",                1 },
                { "brim_type",                  "outer_only" },
                { "brim_width",                 5 },
            }));
        const std::set<int> wall_tool{ wall_filament - 1 };
        const std::set<int> infill_tool{ infill_filament - 1 };
        CHECK(tools_for_role(gcode, "perimeter") == wall_tool);
        CHECK(tools_for_role(gcode, "infill")    == infill_tool); // sparse + solid + top/bottom
        CHECK(tools_for_role(gcode, "brim")      == wall_tool);
        CHECK(tools_for_role(gcode, "skirt")     == wall_tool);
    }
}

TEST_CASE("Each feature prints with its assigned filament (three filaments)", "[MultiFilament]")
{
    const std::string gcode = slice({ cube(20) },
        multifilament_config(3, {
            { "sparse_infill_filament_id",  2 },
            { "internal_solid_filament_id", 2 },
            { "top_surface_filament_id",    2 },
            { "bottom_surface_filament_id", 2 },
            { "outer_wall_filament_id",     3 },
            { "inner_wall_filament_id",     3 },
            { "skirt_loops",                0 },
            { "brim_type",                  "no_brim" },
        }));
    CHECK(tools_for_role(gcode, "perimeter") == std::set<int>{ 2 }); // filament 3
    CHECK(tools_for_role(gcode, "infill")    == std::set<int>{ 1 }); // filament 2
}

// The override must survive tool ordering: object 1's walls print on their filament's
// tool, object 0 stays on the first. If dropped, every wall prints on tool 0.
TEST_CASE("Per-object wall filament override is honored", "[MultiFilament]")
{
    const std::string gcode = slice_with_object_overrides(
        { cube(20), cube(20) },
        multifilament_config(2, {
            { "skirt_loops",    0 },
            { "brim_type",      "no_brim" },
            { "print_sequence", "by object" },
        }),
        { {}, { { "outer_wall_filament_id", 2 }, { "inner_wall_filament_id", 2 } } });
    CHECK(tools_for_role(gcode, "perimeter") == std::set<int>{ 0, 1 });
    CHECK(tools_for_role(gcode, "infill")    == std::set<int>{ 0 }); // infill not overridden: stays on F1
}

// Filament 3 prints nothing but the brim, so the brim still needs a pass of its own.
TEST_CASE("Brim prints with its assigned filament", "[MultiFilament]")
{
    const int   brim_filament  = GENERATE(2, 3);
    const char *print_sequence = GENERATE("by layer", "by object");
    DYNAMIC_SECTION("brim filament " << brim_filament << ", " << print_sequence) {
        const std::string gcode = slice({ cube(20) },
            multifilament_config(3, {
                { "outer_wall_filament_id", 2 },
                { "inner_wall_filament_id", 2 },
                { "brim_filament_id",       brim_filament },
                { "skirt_loops",            0 },
                { "brim_type",              "outer_only" },
                { "brim_width",             5 },
                { "print_sequence",         print_sequence },
            }));
        CHECK(tools_for_role(gcode, "brim")      == std::set<int>{ brim_filament - 1 });
        CHECK(tools_for_role(gcode, "perimeter") == std::set<int>{ 1 });
    }
}

// Only the brim and the tool ordering depend on the brim filament on a flat bed.
TEST_CASE("Changing the brim filament keeps the sliced object", "[MultiFilament]")
{
    DynamicPrintConfig config = multifilament_config(3, {
        { "outer_wall_filament_id", 2 },
        { "inner_wall_filament_id", 2 },
        { "brim_filament_id",       2 },
        { "skirt_loops",            0 },
        { "brim_type",              "outer_only" },
        { "brim_width",             5 },
    });
    // init_print sets this on its own copy; set it here too so the re-apply below differs in the brim filament only.
    config.set_key_value("gcode_comments", new ConfigOptionBool(true));

    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    REQUIRE(tools_for_role(gcode(print), "brim") == std::set<int>{ 1 });

    config.set_deserialize_strict({ { "brim_filament_id", 3 } });
    DynamicPrintConfig changed = DynamicPrintConfig::full_print_config();
    changed.apply(config);
    print.apply(model, changed);
    CHECK(print.objects().front()->is_step_done(posSupportMaterial));
    CHECK_FALSE(print.is_step_done(psSkirtBrim));
    CHECK(tools_for_role(gcode(print), "brim") == std::set<int>{ 2 });
}

// The wall filament prints the first layer first; a brim left on Default goes with it,
// a brim assigned to the infill filament waits for that filament's pass.
TEST_CASE("Brim waits for its assigned filament when another prints first", "[MultiFilament]")
{
    auto [brim_filament, brim_tool] = GENERATE(table<int, int>({ { 0, 0 }, { 2, 1 } }));
    DYNAMIC_SECTION("brim filament " << brim_filament) {
        const std::string gcode = slice({ cube(20) },
            multifilament_config(2, {
                { "outer_wall_filament_id",     1 },
                { "inner_wall_filament_id",     1 },
                { "sparse_infill_filament_id",  2 },
                { "internal_solid_filament_id", 2 },
                { "top_surface_filament_id",    2 },
                { "bottom_surface_filament_id", 2 },
                { "brim_filament_id",           brim_filament },
                { "skirt_loops",                0 },
                { "brim_type",                  "outer_only" },
                { "brim_width",                 5 },
            }));
        CHECK(tools_for_role(gcode, "brim") == std::set<int>{ brim_tool });
    }
}

// 0-based tool indices extruding under the ";TYPE:" marker of `feature`.
static std::set<int> tools_for_feature(const std::string& gcode, std::string_view feature)
{
    std::set<int> tools;
    int  current_tool = 0;
    bool in_feature   = false;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader& self, const GCodeReader::GCodeLine& line) {
        const std::string cmd(line.cmd());
        if (cmd.size() >= 2 && cmd[0] == 'T' && std::isdigit((unsigned char)cmd[1]))
            current_tool = std::stoi(cmd.substr(1));
        else if (cmd.empty() && line.comment().substr(0, 5) == "TYPE:")
            in_feature = line.comment().substr(5) == feature;
        // Toolchange purges extrude in place under the previous feature's marker.
        else if (in_feature && line.extruding(self) && line.dist_XY(self) > 0)
            tools.insert(current_tool);
    });
    return tools;
}

// Choosing the filament of one infill or surface must not move the others off "Default", the object's filament.
TEST_CASE("Infill and surfaces left on Default print with the object filament", "[MultiFilament]")
{
    const std::pair<const char *, std::string_view> features[] = {
        { "sparse_infill_filament_id",  "Sparse infill" },
        { "internal_solid_filament_id", "Internal solid infill" },
        { "top_surface_filament_id",    "Top surface" },
        { "bottom_surface_filament_id", "Bottom surface" },
    };
    const std::string set_key = GENERATE("sparse_infill_filament_id", "internal_solid_filament_id",
                                         "top_surface_filament_id", "bottom_surface_filament_id");
    CAPTURE(set_key);

    DynamicPrintConfig config = multifilament_config(2, { { "skirt_loops", 0 }, { "brim_type", "no_brim" } });
    config.set_deserialize_strict(set_key, "2");
    const std::string gcode = slice({ cube(20) }, config);
    for (const auto &[key, feature] : features) {
        CAPTURE(feature);
        CHECK(tools_for_feature(gcode, feature) == std::set<int>{ key == set_key ? 1 : 0 });
    }
}

// A 20x20mm slab on a 4x4mm pillar: on the slab's first layer both walls are overhangs from end to end, so
// only their wall index tells the inner wall from the outer one.
TEST_CASE("Overhanging inner walls print with the inner wall filament", "[MultiFilament]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    TriangleMesh mesh = make_cube(4., 4., 5.);
    mesh.translate(8.f, 8.f, 0.f);
    TriangleMesh slab = make_cube(20., 20., 2.);
    slab.translate(0.f, 0.f, 5.f);
    mesh.merge(slab);

    const std::string gcode = slice({ mesh },
        multifilament_config(2, {
            { "wall_generator",                wall_generator },
            { "wall_loops",                    2 },
            { "outer_wall_filament_id",        1 },
            { "inner_wall_filament_id",        2 },
            { "sparse_infill_filament_id",     1 },
            { "internal_solid_filament_id",    1 },
            { "top_surface_filament_id",       1 },
            { "bottom_surface_filament_id",    1 },
            { "detect_overhang_wall",          true },
            { "extra_perimeters_on_overhangs", false },
            { "enable_support",                false },
            { "skirt_loops",                   0 },
            { "brim_type",                     "no_brim" },
        }));
    CHECK(tools_for_feature(gcode, "Outer wall")    == std::set<int>{ 0 });
    CHECK(tools_for_feature(gcode, "Inner wall")    == std::set<int>{ 1 });
    CHECK(tools_for_feature(gcode, "Overhang wall") == std::set<int>{ 0, 1 });
}

// Tool changes on a layer after which that tool extrudes nothing before the next tool or layer change.
static int idle_tool_changes(const std::string& gcode)
{
    int  idle = 0;
    bool in_layers = false, changed = false, extruded = false;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader& self, const GCodeReader::GCodeLine& line) {
        const std::string cmd(line.cmd());
        const bool tool_change = cmd.size() >= 2 && cmd[0] == 'T' && std::isdigit((unsigned char)cmd[1]);
        if (tool_change || line.comment() == "LAYER_CHANGE") {
            if (changed && !extruded)
                ++idle;
            in_layers |= !tool_change;
            changed  = tool_change && in_layers;
            extruded = false;
        } else if (line.extruding(self) && line.dist_XY(self) > 0)
            extruded = true;
    });
    return idle + (changed && !extruded ? 1 : 0);
}

// The fill of a top or bottom surface carries the gap fill around it, which must not move the surface to the
// internal solid filament, nor leave the surface's own filament scheduled with nothing to print. The round top and
// bottom of a cylinder leave gaps along their edge.
TEST_CASE("Top and bottom surfaces with gap fill print with their filaments", "[MultiFilament]")
{
    const std::string gcode = slice({ make_cylinder(10., 10.) },
        multifilament_config(4, {
            { "wall_generator",             "arachne" },
            { "gap_fill_target",            "topbottom" },
            { "outer_wall_filament_id",     1 },
            { "inner_wall_filament_id",     1 },
            { "sparse_infill_filament_id",  1 },
            { "internal_solid_filament_id", 2 },
            { "top_surface_filament_id",    3 },
            { "bottom_surface_filament_id", 4 },
            { "skirt_loops",                0 },
            { "brim_type",                  "no_brim" },
        }));
    REQUIRE_FALSE(tools_for_feature(gcode, "Gap infill").empty());
    CHECK(tools_for_feature(gcode, "Top surface")    == std::set<int>{ 2 });
    CHECK(tools_for_feature(gcode, "Bottom surface") == std::set<int>{ 3 });
    CHECK(idle_tool_changes(gcode) == 0);
}

// A 1.9mm plate leaves no room for sparse infill between its classic walls, only gap fill, which prints with the walls.
TEST_CASE("Gap fill between walls does not schedule the sparse infill filament", "[MultiFilament]")
{
    const std::string gcode = slice({ make_cube(20., 1.9, 5.) },
        multifilament_config(2, {
            { "wall_generator",             "classic" },
            { "wall_loops",                 2 },
            { "outer_wall_filament_id",     1 },
            { "inner_wall_filament_id",     1 },
            { "sparse_infill_filament_id",  2 },
            { "internal_solid_filament_id", 1 },
            { "top_surface_filament_id",    1 },
            { "bottom_surface_filament_id", 1 },
            { "skirt_loops",                0 },
            { "brim_type",                  "no_brim" },
        }));
    REQUIRE(tools_for_feature(gcode, "Gap infill") == std::set<int>{ 0 });
    CHECK(tools_for_feature(gcode, "Sparse infill").empty());
    CHECK(idle_tool_changes(gcode) == 0);
}

// Gap fill lies inside the outer wall, so choosing the outer wall filament must not move it.
TEST_CASE("Gap fill between walls prints with the inner wall filament", "[MultiFilament]")
{
    const std::string gcode = slice({ make_cube(20., 1.9, 5.) },
        multifilament_config(2, {
            { "wall_generator",         "classic" },
            { "wall_loops",             2 },
            { "outer_wall_filament_id", 2 },
            { "skirt_loops",            0 },
            { "brim_type",              "no_brim" },
        }));
    REQUIRE(tools_for_feature(gcode, "Gap infill") == std::set<int>{ 0 });
    CHECK(tools_for_feature(gcode, "Outer wall") == std::set<int>{ 1 });
    CHECK(idle_tool_changes(gcode) == 0);
}

// One wall leaves a 1.1mm plate a gap between its two sides, and the inner wall filament is not in use.
TEST_CASE("Gap fill with a single wall does not use the inner wall filament", "[MultiFilament]")
{
    const std::string gcode = slice({ make_cube(20., 1.1, 5.) },
        multifilament_config(2, {
            { "wall_generator",         "classic" },
            { "wall_loops",             1 },
            { "inner_wall_filament_id", 2 },
            { "skirt_loops",            0 },
            { "brim_type",              "no_brim" },
        }));
    REQUIRE(tools_for_feature(gcode, "Gap infill") == std::set<int>{ 0 });
    CHECK(idle_tool_changes(gcode) == 0);
}

// A 20x20x2mm base carrying a 0.5mm fin: the fin's layers fit a single wall, so they must not switch to the inner
// wall filament the base uses.
TEST_CASE("A layer without inner walls does not switch to the inner wall filament", "[MultiFilament]")
{
    TriangleMesh mesh = make_cube(20., 20., 2.);
    TriangleMesh fin  = make_cube(20., 0.5, 5.);
    fin.translate(0.f, 9.75f, 2.f);
    mesh.merge(fin);

    const std::string gcode = slice({ mesh },
        multifilament_config(2, {
            { "wall_generator",             "arachne" },
            { "wall_loops",                 2 },
            { "outer_wall_filament_id",     1 },
            { "inner_wall_filament_id",     2 },
            { "sparse_infill_filament_id",  1 },
            { "internal_solid_filament_id", 1 },
            { "top_surface_filament_id",    1 },
            { "bottom_surface_filament_id", 1 },
            { "skirt_loops",                0 },
            { "brim_type",                  "no_brim" },
        }));
    CHECK(tools_for_feature(gcode, "Inner wall") == std::set<int>{ 1 });
    CHECK(idle_tool_changes(gcode) == 0);
}

// FanMover's guard against splitting a G1 inside custom gcode keys off the ";_FAN_MOVER_SKIP_START/END"
// markers GCode::set_extruder() must emit around change_filament_gcode's output. Direct
// toolchanges and Type2's wipe-tower toolchange (append_tcr2() calls set_extruder()) both go
// through it; Type1's wipe-tower toolchange (WipeTowerIntegration::append_tcr(), append_tcr2's only
// sibling caller of change_filament_gcode) needs the same bracketing of its own.
TEST_CASE("Toolchange gcode is bracketed against FanMover splitting its moves", "[MultiFilament]")
{
    const std::string custom_gcode = "; fan full\nM106 P1 S255\nM400 S3\nG1 X77 F5000\nG1 X91 F3000\n";

    // "direct": no prime tower, GCode::set_extruder() runs the toolchange. By-object sequencing
    // with a per-object filament override is what makes one happen at all without a tower.
    // "type1": a Type1 prime tower routes the toolchange through WipeTowerIntegration::append_tcr()
    // instead (append_tcr2, Type2's equivalent, itself calls set_extruder() - so Type2 needs no
    // separate case here).
    const std::string path = GENERATE(as<std::string>{}, "direct", "type1");
    CAPTURE(path);

    std::string gcode_str;
    if (path == "direct") {
        const std::vector<std::vector<Slic3r::ConfigBase::SetDeserializeItem>> per_object_overrides = {
            {}, { { "outer_wall_filament_id", "2" }, { "inner_wall_filament_id", "2" } }
        };
        DynamicPrintConfig config = multifilament_config(2, {
            { "skirt_loops",           0 },
            { "brim_type",             "no_brim" },
            { "print_sequence",        "by object" },
            { "change_filament_gcode", custom_gcode },
            { "fan_speedup_time",      0.5 },
            { "fan_kickstart",         0.1 },
        });
        gcode_str = slice_with_object_overrides({ cube(20), cube(20) }, config, per_object_overrides);
    } else {
        const std::vector<std::vector<Slic3r::ConfigBase::SetDeserializeItem>> per_object_overrides = {
            { { "extruder", "1" } }, { { "extruder", "2" } }
        };
        DynamicPrintConfig config = multifilament_config(2, {
            { "change_filament_gcode", custom_gcode },
            { "fan_speedup_time",      0.5 },
            { "fan_kickstart",         0.1 },
            { "enable_prime_tower",    true },
            { "wipe_tower_type",       "type1" },
            { "prime_tower_width",     35 },
            { "wipe_tower_x",          120 },
            { "wipe_tower_y",          120 },
            { "printable_area",        "0x0,200x0,200x200,0x200" },
            { "skirt_loops",           0 },
            { "brim_type",             "no_brim" },
        });
        gcode_str = slice_with_object_overrides({ cube(20), cube(20) }, config, per_object_overrides);
    }

    // The resolved-settings config footer echoes "change_filament_gcode = ..." with its value
    // escaped, so drop it before counting or its own copy of "G1 X77 F5000" is miscounted.
    const size_t footer_start = gcode_str.find("; CONFIG_BLOCK_START");
    REQUIRE(footer_start != std::string::npos);
    gcode_str.erase(footer_start);

    auto count_occurrences = [](const std::string &haystack, const std::string &needle) {
        size_t count = 0, pos = 0;
        while ((pos = haystack.find(needle, pos)) != std::string::npos) {
            ++count;
            pos += needle.size();
        }
        return count;
    };
    const size_t total_waypoints = count_occurrences(gcode_str, "G1 X77 F5000");
    const size_t bracketed       = count_occurrences(gcode_str, "M400 S3\nG1 X77 F5000");
    REQUIRE(total_waypoints > 0);
    CHECK(bracketed == total_waypoints);
    // FanMover drops its own markers; only the start-of-print toolchange, which it never processes, keeps them.
    CHECK(count_occurrences(gcode_str, ";_FAN_MOVER_SKIP_START") <= 1);
}

TEST_CASE("Filament start and end G-code get the same placeholders on every toolchange path", "[MultiFilament]")
{
    const std::string path = GENERATE(as<std::string>{}, "direct", "type1");
    CAPTURE(path);

    DynamicPrintConfig config = multifilament_config(2, {
        { "skirt_loops", 0 },
        { "brim_type",   "no_brim" },
    });
    std::vector<std::vector<Slic3r::ConfigBase::SetDeserializeItem>> per_object_overrides;
    if (path == "direct") {
        config.set_deserialize_strict({ { "print_sequence", "by object" } });
        per_object_overrides = { {}, { { "outer_wall_filament_id", "2" }, { "inner_wall_filament_id", "2" } } };
    } else {
        config.set_deserialize_strict({
            { "enable_prime_tower", true },
            { "wipe_tower_type",    "type1" },
            { "prime_tower_width",  35 },
            { "wipe_tower_x",       120 },
            { "wipe_tower_y",       120 },
            { "printable_area",     "0x0,200x0,200x200,0x200" },
        });
        per_object_overrides = { { { "extruder", "1" } }, { { "extruder", "2" } } };
    }
    const std::string start = "; filament start [filament_extruder_id] [layer_num] [layer_z] [max_layer_z]";
    const std::string end   = "; filament end [filament_extruder_id] [layer_num] [layer_z] [max_layer_z]";
    config.set_key_value("filament_start_gcode", new ConfigOptionStrings({ start, start }));
    config.set_key_value("filament_end_gcode", new ConfigOptionStrings({ end, end }));

    std::string gcode;
    REQUIRE_NOTHROW(gcode = slice_with_object_overrides({ cube(20), cube(20) }, config, per_object_overrides));
    CHECK(gcode.find("\n; filament start 1 ") != std::string::npos);
    if (path == "direct") {
        CHECK(gcode.find("\n; filament end 0 ") != std::string::npos);
    } else {
        // Most layers unload filament 1, which the extruder index (always 0 on this single nozzle) can't show,
        // and the end of the print adds at most one such line.
        size_t unloads_of_1 = 0;
        for (size_t pos = gcode.find("\n; filament end 1 "); pos != std::string::npos; pos = gcode.find("\n; filament end 1 ", pos + 1))
            ++unloads_of_1;
        CHECK(unloads_of_1 > 1);
    }
}

// With wait_for_temp_on_wipe_tower the blocking M109 moves from right after the Tn command to
// a stop point parked beside the wipe tower (heat-up drool falls next to the tower, not onto
// its top): tagged with _WAIT_FOR_TEMP_ON_WIPE_TOWER, after the toolchange and before the
// repositioning move and the first extrusion of the purge. The restore that used to block there
// demotes to a non-blocking M104 and moves ahead of the Tn, so the incoming tool heats up over
// the change itself. Ordering and the off-tower stop are the contract here.
TEST_CASE("Toolchange temperature wait moves to the wipe tower when enabled", "[MultiFilament]")
{
    const bool wait_on_tower = GENERATE(false, true);
    DYNAMIC_SECTION("wait_for_temp_on_wipe_tower " << (wait_on_tower ? 1 : 0)) {
        const std::string gcode = slice_with_object_overrides(
            { cube(20), cube(20) },
            multifilament_config(2, {
                { "nozzle_diameter",                "0.4,0.4" },
                { "printer_extruder_id",            "1,2" },
                { "printer_extruder_variant",       "Direct Drive Standard,Direct Drive Standard" },
                { "extruder_printable_height",      "0,0" },
                { "single_extruder_multi_material", 0 },
                { "enable_prime_tower",             1 },
                { "prime_tower_width",              35 },
                { "wipe_tower_x",                   "50" },
                { "wipe_tower_y",                   "50" },
                { "ooze_prevention",                1 },
                { "standby_temperature_delta",      -40 },
                // The post-processor's own preheat pass also inserts an M104 for the incoming
                // filament ahead of the Tn; switch it off so the temperature commands under test
                // are the only ones in the toolchange block.
                { "preheat_time",                   0 },
                { "wait_for_temp_on_wipe_tower",    wait_on_tower ? 1 : 0 },
            }),
            // One filament per object -> a toolchange on every layer. Assigned at the object
            // level: the used-filament count that gates the prime tower is derived from
            // object/volume configs on the harness's single apply (region filament ids such
            // as sparse_infill_filament_id are not counted there and the tower would be
            // silently disabled).
            { { { "extruder", 1 } }, { { "extruder", 2 } } });

        // Split into lines and scan the "; CP TOOLCHANGE START".."; CP TOOLCHANGE END" blocks.
        std::vector<std::string> lines;
        std::istringstream gcode_stream(gcode);
        for (std::string line; std::getline(gcode_stream, line);)
            lines.emplace_back(std::move(line));
        const auto is_tool_line   = [](const std::string& l) { return l.size() >= 2 && l[0] == 'T' && std::isdigit((unsigned char)l[1]); };
        const auto is_m109_line   = [](const std::string& l) { return l.rfind("M109", 0) == 0; };
        // A non-blocking set-temperature naming one specific tool, e.g. "M104 S255 T1".
        const auto is_m104_for_tool = [](const std::string& l, int tool) {
            if (l.rfind("M104", 0) != 0)
                return false;
            const std::string token = " T" + std::to_string(tool);
            const size_t      at    = l.find(token);
            return at != std::string::npos && !std::isdigit((unsigned char)l[at + token.size()]);
        };
        const auto is_tagged_wait = [](const std::string& l) { return l.find("_WAIT_FOR_TEMP_ON_WIPE_TOWER") != std::string::npos; };
        const auto is_extruding   = [](const std::string& l) {
            if (l.rfind("G1 ", 0) != 0)
                return false;
            const size_t e = l.find(" E");
            return e != std::string::npos && l.find_first_of("XY") != std::string::npos && l[e + 2] != '-';
        };

        int checked_blocks = 0;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].find("; CP TOOLCHANGE START") == std::string::npos)
                continue;
            size_t block_end = i;
            while (block_end < lines.size() && lines[block_end].find("; CP TOOLCHANGE END") == std::string::npos)
                ++block_end;
            size_t tool_line = block_end;
            for (size_t j = i; j < block_end; ++j)
                if (is_tool_line(lines[j])) { tool_line = j; break; }
            if (tool_line == block_end)
                continue; // final unload block, no toolchange
            ++checked_blocks;

            // Where the incoming tool's target temperature is raised, relative to its Tn.
            const int new_tool = std::stoi(lines[tool_line].substr(1));
            size_t    preheat = tool_line, restore = block_end;
            for (size_t j = i; j < tool_line; ++j)
                if (is_m104_for_tool(lines[j], new_tool)) { preheat = j; break; }
            for (size_t j = tool_line + 1; j < block_end; ++j)
                if (is_m104_for_tool(lines[j], new_tool)) { restore = j; break; }

            size_t tagged_wait = block_end, untagged_m109 = block_end, first_extrusion = block_end;
            for (size_t j = tool_line + 1; j < block_end; ++j) {
                if (is_m109_line(lines[j]) && tagged_wait == block_end && is_tagged_wait(lines[j]))
                    tagged_wait = j;
                if (is_m109_line(lines[j]) && untagged_m109 == block_end && !is_tagged_wait(lines[j]))
                    untagged_m109 = j;
                if (first_extrusion == block_end && is_extruding(lines[j]))
                    first_extrusion = j;
            }
            INFO("toolchange block at line " << i + 1);
            if (wait_on_tower) {
                // The only blocking wait is the tagged one, parked beside the tower before the purge.
                REQUIRE(tagged_wait < block_end);
                CHECK(untagged_m109 == block_end);
                // The target is raised ahead of the toolchange, so the incoming tool heats up
                // while it is picked up, and nothing sets it again afterwards.
                CHECK(preheat < tool_line);
                CHECK(restore == block_end);
                REQUIRE(first_extrusion < block_end);
                CHECK(tagged_wait < first_extrusion);
                // The travel preceding the wait parks outside the tower footprint. The tower
                // auto-sizes, so derive its extent from the purge extrusions of this block.
                size_t stop_line = block_end;
                for (size_t j = tagged_wait; j-- > tool_line;)
                    if (lines[j].rfind("G1 ", 0) == 0 && lines[j].find('X') != std::string::npos) { stop_line = j; break; }
                REQUIRE(stop_line < block_end);
                const double stop_x = std::stod(lines[stop_line].substr(lines[stop_line].find('X') + 1));
                double purge_min_x = std::numeric_limits<double>::max(), purge_max_x = std::numeric_limits<double>::lowest();
                for (size_t j = tagged_wait; j < block_end; ++j) {
                    const size_t x_pos = lines[j].find('X');
                    if (!is_extruding(lines[j]) || x_pos == std::string::npos)
                        continue;
                    const double x = std::stod(lines[j].substr(x_pos + 1));
                    purge_min_x = std::min(purge_min_x, x);
                    purge_max_x = std::max(purge_max_x, x);
                }
                REQUIRE(purge_min_x <= purge_max_x);
                INFO("stop travel: " << lines[stop_line] << " purge x range: " << purge_min_x << ".." << purge_max_x);
                const bool beside_tower = stop_x < purge_min_x - 0.5 || stop_x > purge_max_x + 0.5;
                CHECK(beside_tower);
            } else {
                // Stock behavior: the blocking wait follows the toolchange command directly, and
                // nothing raises the incoming tool's target before it.
                REQUIRE(untagged_m109 < block_end);
                CHECK(tagged_wait == block_end);
                CHECK(preheat == tool_line);
                if (first_extrusion < block_end)
                    CHECK(untagged_m109 < first_extrusion);
            }
            i = block_end;
        }
        REQUIRE(checked_blocks > 0);
        if (!wait_on_tower)
            CHECK(gcode.find("_WAIT_FOR_TEMP_ON_WIPE_TOWER") == std::string::npos);
    }
}

TEST_CASE("Wipe tower temperature commands target independent heaters and omit T for SEMM",
          "[MultiFilament][Regression]")
{
    const bool semm = GENERATE(false, true);
    DynamicPrintConfig config = multifilament_config(4, {
        { "gcode_flavor",                      "klipper" },
        { "nozzle_diameter",                   semm ? "0.4" : "0.4,0.4,0.4,0.4" },
        { "printer_extruder_id",               semm ? "1" : "1,2,3,4" },
        { "printer_extruder_variant",          semm ? "Direct Drive Standard" :
            "Direct Drive Standard,Direct Drive Standard,Direct Drive Standard,Direct Drive Standard" },
        { "extruder_printable_height",         semm ? "0" : "0,0,0,0" },
        { "single_extruder_multi_material",    semm ? 1 : 0 },
        { "enable_prime_tower",                1 },
        { "prime_tower_width",                 35 },
        { "wipe_tower_x",                      "50" },
        { "wipe_tower_y",                      "50" },
        { "ooze_prevention",                   semm ? 0 : 1 },
        { "preheat_time",                      0 },
        { "wait_for_temp_on_wipe_tower",       1 },
        { "enable_tower_interface_features",   1 },
        { "enable_tower_interface_cooldown_during_tower", 1 },
        { "filament_tower_interface_print_temp", "240,240,240,240" },
        { "nozzle_temperature",               "215,215,215,215" },
        { "nozzle_temperature_initial_layer", "215,215,215,215" },
    });
    size_flush_to_nozzles(config);
    const std::string gcode = slice_with_object_overrides(
        { make_cube(20., 20., 2.), make_cube(20., 20., 2.),
          make_cube(20., 20., 2.), make_cube(20., 20., 2.) },
        config, { { { "extruder", 1 } }, { { "extruder", 2 } },
                  { { "extruder", 3 } }, { { "extruder", 4 } } });

    std::set<int> waited_tools;
    std::set<int> cooled_tools;
    int shared_heater_commands = 0;
    int tool = -1;
    bool in_block = false, waited = false;
    std::istringstream ss(gcode);
    for (std::string line; std::getline(ss, line);) {
        if (line.find("; CP TOOLCHANGE START") != std::string::npos) {
            in_block = true;
            waited = false;
        } else if (line.find("; CP TOOLCHANGE END") != std::string::npos) {
            in_block = false;
        } else if (line.size() >= 2 && line[0] == 'T' && std::isdigit((unsigned char)line[1])) {
            tool = std::stoi(line.substr(1));
        } else if (in_block && (line.rfind("M104 ", 0) == 0 || line.rfind("M109 ", 0) == 0)) {
            const std::string command = line.substr(0, line.find(';'));
            const size_t t = command.find(" T");
            const bool tagged = line.find("_WAIT_FOR_TEMP_ON_WIPE_TOWER") != std::string::npos;
            INFO(line);
            if (semm) {
                CHECK_FALSE(tagged);
                CHECK(t == std::string::npos);
                ++shared_heater_commands;
            } else if (tagged || (waited && command.rfind("M104 S215", 0) == 0)) {
                REQUIRE(tool >= 0);
                REQUIRE(t != std::string::npos);
                CHECK(std::stoi(command.substr(t + 2)) == tool);
                if (tagged) {
                    waited = true;
                    waited_tools.insert(tool);
                } else {
                    cooled_tools.insert(tool);
                }
            }
        }
    }
    if (semm) {
        CHECK(shared_heater_commands > 0);
    } else {
        const std::set<int> all_tools{0, 1, 2, 3};
        CHECK(waited_tools == all_tools);
        CHECK(cooled_tools == all_tools);
    }
}

// Priming runs before the first layer is set up, so set_extruder sees no layer at all: its
// on_first_layer() test is false and print_z is the initial layer height rather than 0. The
// tower nonetheless blocks on the first layer temperature there, so the pre-heat raised ahead
// of each priming Tn has to name that same temperature — pre-heating to the "other layers"
// value instead leaves the tagged M109 asking the firmware to cool back down before the
// priming lines are extruded.
TEST_CASE("Wipe tower priming pre-heats to the first layer temperature", "[MultiFilament]")
{
    const std::string gcode = slice_with_object_overrides(
        { cube(20), cube(20) },
        multifilament_config(2, {
            { "nozzle_diameter",                        "0.4,0.4" },
            { "printer_extruder_id",                    "1,2" },
            { "printer_extruder_variant",               "Direct Drive Standard,Direct Drive Standard" },
            { "extruder_printable_height",              "0,0" },
            { "single_extruder_multi_material",         0 },
            { "single_extruder_multi_material_priming", 1 },
            { "enable_prime_tower",                     1 },
            { "prime_tower_width",                      35 },
            { "wipe_tower_x",                           "50" },
            { "wipe_tower_y",                           "50" },
            { "preheat_time",                           0 }, // see the wait test above
            // Distinct enough that picking the wrong one is unambiguous.
            { "nozzle_temperature_initial_layer",       "215,215" },
            { "nozzle_temperature",                     "240,240" },
            { "wait_for_temp_on_wipe_tower",            1 },
        }),
        { { { "extruder", 1 } }, { { "extruder", 2 } } });

    std::vector<std::string> lines;
    std::istringstream gcode_stream(gcode);
    for (std::string line; std::getline(gcode_stream, line);)
        lines.emplace_back(std::move(line));
    // Temperature of an M104/M109, or -1 when the line is neither.
    const auto temp_of = [](const std::string& l) {
        if (l.rfind("M104", 0) != 0 && l.rfind("M109", 0) != 0)
            return -1;
        const size_t s = l.find('S');
        return s == std::string::npos ? -1 : std::stoi(l.substr(s + 1));
    };

    size_t start = lines.size(), end = lines.size();
    for (size_t i = 0; i < lines.size(); ++i) {
        if (start == lines.size() && lines[i].find("; CP PRIMING START") != std::string::npos)
            start = i;
        else if (start < lines.size() && lines[i].find("; CP PRIMING END") != std::string::npos) {
            end = i;
            break;
        }
    }
    REQUIRE(start < end);

    int checked_waits = 0;
    for (size_t i = start; i < end; ++i) {
        if (lines[i].find("_WAIT_FOR_TEMP_ON_WIPE_TOWER") == std::string::npos)
            continue;
        ++checked_waits;
        INFO("priming wait at line " << i + 1 << ": " << lines[i]);
        CHECK(temp_of(lines[i]) == 215); // the tower waits on the first layer temperature
        // The most recent set-temperature before it is the pre-heat, and must agree with it.
        int preheat = -1;
        size_t preheat_line = i;
        for (size_t j = i; j-- > start;)
            if ((preheat = temp_of(lines[j])) != -1) {
                preheat_line = j;
                break;
            }
        CHECK(preheat == 215);
        const size_t wait_tool = lines[i].find(" T");
        const size_t preheat_tool = lines[preheat_line].find(" T");
        REQUIRE(wait_tool != std::string::npos);
        REQUIRE(preheat_tool != std::string::npos);
        CHECK(std::stoi(lines[i].substr(wait_tool + 2)) == std::stoi(lines[preheat_line].substr(preheat_tool + 2)));
    }
    REQUIRE(checked_waits > 0); // the feature under test is active
}

// The temperature-wait park picks its side of the tower by testing bed containment with the
// tower position at psWipeTower generation time, while WipeTowerIntegration shifts the cached
// moves by the CURRENT position at export. Moving the tower normally invalidates only
// psSkirtBrim (tower gcode is position-independent), but the park makes it bed-relative, so a
// GUI-style move-and-reslice on the same Print must regenerate the tower — otherwise the stale
// park prints outside the bed. Contract: every tagged wait parks inside the printable area.
TEST_CASE("Wipe tower temperature-wait park is regenerated when the tower moves", "[MultiFilament]")
{
    // Two objects, one filament each: a toolchange (and a tagged wait) on every layer, like
    // the wait test above — but on a single-extruder machine profile: the synthetic
    // dual-extruder keys would drag in the extruder-variant expansion, which is not
    // idempotent on the default machine profile and would pollute the re-apply diff below.
    // Rectangle wall and no brim keep the tower-local footprint inside [0, 35], so the park
    // sits at the generator's 2mm side gap: local -2 or 37.
    DynamicPrintConfig config = multifilament_config(2, {
        { "single_extruder_multi_material", 0 },
        { "enable_prime_tower",             1 },
        { "prime_tower_width",              35 },
        { "wipe_tower_wall_type",           "rectangle" }, // the default rib bulges past the width
        { "prime_tower_brim_width",         0 },           // the default 3 widens the first-layer envelope
        { "printable_area",                 "0x0,200x0,200x200,0x200" },
        { "wipe_tower_x",                   "0" },
        { "wipe_tower_y",                   "50" },
        { "ooze_prevention",                1 },
        { "standby_temperature_delta",      -40 },
        { "wait_for_temp_on_wipe_tower",    1 },
    });
    // init_print force-sets this on its own copy; set it here too so the re-apply below
    // diffs in wipe_tower_x ONLY — the exact GUI increment under test.
    config.set_key_value("gcode_comments", new ConfigOptionBool(true));

    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        { { "extruder", 1 } }, { { "extruder", 2 } } }; // object-level, see the wait test above
    init_print(std::vector<TriangleMesh>{ cube(20), cube(20) }, print, model, config, &overrides);

    const std::string         at_edge       = gcode(print);
    const std::vector<double> at_edge_parks = wait_park_xs(at_edge);
    REQUIRE(!at_edge_parks.empty()); // the feature under test is active
    for (double x : at_edge_parks) {
        INFO("wait park X " << x << " with the tower at x=0 on a 200mm bed");
        CHECK(x >= -0.05);
        CHECK(x <= 200.05);
    }
    REQUIRE(print.is_step_done(psWipeTower));

    // Move the tower to the right bed edge (164 + 35 = 199 keeps the body printable) and
    // re-apply on the SAME Print, as the GUI does. Base the re-apply on the print's own
    // resolved config so the diff is wipe_tower_x alone — re-applying the caller's config
    // would also diff the apply-time extruder normalization write-backs, and those keys
    // regenerate the tower for the wrong reason. The cached right-side park would export
    // at 164 + 37 = 201, off the bed; regeneration clamps the park against the bed edge.
    // Assemble the moved config exactly the way init_print assembled the first one — the
    // apply-time normalization is only idempotent when both applies start from the same
    // derivation, and any stray diff key would regenerate the tower for the wrong reason.
    config.set_deserialize_strict({ { "wipe_tower_x", "164" } });
    DynamicPrintConfig moved_config = DynamicPrintConfig::full_print_config();
    moved_config.apply(config);
    moved_config.set_key_value("gcode_comments", new ConfigOptionBool(true));
    print.apply(model, moved_config);
    CHECK_FALSE(print.is_step_done(psWipeTower)); // the move must re-generate the tower

    const std::string         moved       = gcode(print);
    const std::vector<double> moved_parks = wait_park_xs(moved);
    REQUIRE(!moved_parks.empty()); // the waits must survive the re-slice
    for (double x : moved_parks) {
        INFO("wait park X " << x << " with the tower at x=164 on a 200mm bed");
        CHECK(x >= -0.05);
        CHECK(x <= 200.05);
    }
}

// The flag-off half of the three tests above. Every site wait_for_temp_on_wipe_tower touches is
// guarded -- set_extruder's pre-toolchange preheat block and its post_toolchange skip,
// toolchange_Change's park, the interface-temp guard in WipeTower2::tool_change, and append_tcr2's
// tagged-M109 filter -- so with the option off the feature has to be inert and temperature emission
// has to stay exactly as it was before the option existed. That is pinned against a trace captured
// from main rather than against expectations written from the current code, which would be
// re-derived from the very code they are meant to guard.
//
// Note what main emits here, since it is easy to misread as a missing wait: with preheat_time set,
// the toolchange carries no blocking M109 at all. GCodeProcessor's backtrace moves the heat-up to
// an M104 preheat_time seconds earlier and demotes the in-place command, which is the entire point
// of preheating. The lead times below are what pin that placement.
TEST_CASE("Toolchange temperature commands are unchanged when the wipe tower wait is off", "[MultiFilament][Regression]")
{
    // 20x20x5 cubes at the default 0.2mm layer height are 25 layers, one filament each, so there is
    // a toolchange -- and a preheat ahead of it -- on every layer.
    const std::string gcode = slice_with_object_overrides(
        { make_cube(20., 20., 5.), make_cube(20., 20., 5.) },
        multifilament_config(2, {
            { "nozzle_diameter",                        "0.4,0.4" },
            { "printer_extruder_id",                    "1,2" },
            { "printer_extruder_variant",               "Direct Drive Standard,Direct Drive Standard" },
            { "extruder_printable_height",              "0,0" },
            { "single_extruder_multi_material",         0 },
            { "single_extruder_multi_material_priming", 1 }, // reaches toolchange_Change's priming path
            { "enable_prime_tower",                     1 },
            { "prime_tower_width",                      35 },
            { "wipe_tower_x",                           "50" },
            { "wipe_tower_y",                           "50" },
            // GCodeProcessor::apply_config enables the preheat backtrace on
            // ooze_prevention && preheat_time > 0 && !SEMM && filaments > 1. That is what puts an
            // M104 preheat_time seconds ahead of every Tn, and it also gives set_extruder's
            // standby/restore pair, which the option demotes and moves when it is on.
            { "ooze_prevention",                        1 },
            { "standby_temperature_delta",              -40 },
            { "preheat_time",                           30 },
            { "preheat_steps",                          1 },
            // enable_tower_interface_features is deliberately left off: the interface temperature
            // is observable only through a change_filament_gcode template that reads
            // new_filament_temp, since append_tcr2 strips the tower's own M109 for it, and the
            // default template here has none. The option's interface-temp guard is covered by the
            // enabled-path tests above instead.
            //
            // Distinct enough that a wrong pick between the two is unambiguous in the trace.
            { "nozzle_temperature_initial_layer",       "215,215" },
            { "nozzle_temperature",                     "240,240" },
            { "wait_for_temp_on_wipe_tower",            0 },
        }),
        // Object-level, so the used-filament count that gates the prime tower is derived from it.
        { { { "extruder", 1 } }, { { "extruder", 2 } } });

    const std::vector<std::string> trace = temperature_trace(gcode);
    REQUIRE(trace.size() > 1);
    CHECK(gcode.find("_WAIT_FOR_TEMP_ON_WIPE_TOWER") == std::string::npos);

    const std::string golden_path = std::string(TEST_DATA_DIR PATH_SEPARATOR "wipe_tower_temperature_trace_main.txt");

    // Regenerate by appending this test and its helpers to the same file on main (dropping the
    // wait_for_temp_on_wipe_tower key, which main's config does not know), rebuilding
    // fff_print_tests there, running it with ORCA_UPDATE_WIPE_TOWER_TEMP_TRACE=1, copying the file
    // it writes back here, and filling in the commit it was captured from.
    if (std::getenv("ORCA_UPDATE_WIPE_TOWER_TEMP_TRACE") != nullptr) {
        std::ofstream out(golden_path);
        REQUIRE(out.good());
        out << "# Temperature and tool-change commands of a wait_for_temp_on_wipe_tower-off slice,\n"
               "# captured from the main branch at <fill in the commit>. Regeneration is described\n"
               "# at the test that reads this file: \"Toolchange temperature commands are unchanged\n"
               "# when the wipe tower wait is off\" in tests/fff_print/test_multifilament.cpp.\n";
        for (const std::string& entry : trace)
            out << entry << "\n";
        WARN("Rewrote " << golden_path << " from this run; it no longer reflects main.");
        return;
    }

    std::vector<std::string> golden;
    {
        std::ifstream in(golden_path);
        INFO("reading " << golden_path);
        REQUIRE(in.good());
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!line.empty() && line[0] != '#')
                golden.push_back(std::move(line));
        }
    }
    REQUIRE(!golden.empty());

    // Reported separately from the golden comparison below: it is a different failure.
    for (size_t i = 0; i < trace.size(); ++i) {
        const auto entry = parse_trace_entry(trace[i]);
        if (time_is_rounded_lead(entry))
            continue;
        INFO("at trace entry " << i + 1);
        INFO("  " << trace[i]);
        FAIL("\"time:\" is not its entry's \"lead\" rounded to a whole second");
    }

    const size_t common = std::min(trace.size(), golden.size());
    for (size_t i = 0; i < common; ++i) {
        if (trace_entries_match(trace[i], golden[i]))
            continue;
        // Report the first difference only: past it the two are misaligned and every later entry
        // would be reported as a difference too.
        INFO("first difference at trace entry " << i + 1);
        INFO("  main:   " << golden[i]);
        INFO("  branch: " << trace[i]);
        FAIL("temperature emission differs from main with wait_for_temp_on_wipe_tower off");
    }
    CHECK(trace.size() == golden.size());
}

// max_layer_height can be shorter than the extruder count (normalization sizes it to the
// filament count under single_extruder_multi_material). calc_max_layer_height() in ToolOrdering
// indexed it per-nozzle and read past the end. Shortened directly here to isolate that read;
// the other per-extruder keys stay extruder-length so slicing reaches the code under test.
TEST_CASE("Multi-extruder slice stays in bounds with a short max_layer_height", "[MultiFilament]")
{
    DynamicPrintConfig config = multifilament_config(2);
    config.set_deserialize_strict({
        { "nozzle_diameter",           "0.4,0.4" },
        { "printer_extruder_id",       "1,2" },
        { "printer_extruder_variant",  "Direct Drive Standard,Direct Drive Standard" },
        { "extruder_printable_height", "0,0" },
        { "max_layer_height",          "0.3" }, // deliberately one entry short
    });
    Print print;
    init_and_process_print({ cube(20) }, print, config);
    REQUIRE_FALSE(print.objects().front()->layers().empty());
}


// Shared IMEX printer geometry: 7 logical extruders across 4 physical heads.
// physical_extruder_map is only honoured when its length matches the nozzle count
// (PrintApply feeds effective_physical_extruder_map the nozzle_diameter size), so the
// nozzle keys must be sized to 7 or the map is silently replaced with the identity and
// every logical slot resolves to its own head -- which hides the defects under test.
static void imex_7x4_printer(DynamicPrintConfig &config)
{
    config.set_deserialize_strict({
        { "nozzle_diameter",           "0.4,0.4,0.4,0.4,0.4,0.4,0.4" },
        { "printer_extruder_id",       "1,2,3,4,5,6,7" },
        { "printer_extruder_variant",  "Direct Drive Standard,Direct Drive Standard,Direct Drive Standard,"
                                       "Direct Drive Standard,Direct Drive Standard,Direct Drive Standard,"
                                       "Direct Drive Standard" },
        { "extruder_printable_height", "0,0,0,0,0,0,0" },
        { "physical_extruder_map",     "0,0,0,0,1,2,3" },
        { "is_imex",                   "1" },
        { "imex_mode_names",           "primary;copy" },
        { "imex_mode_active_tools",    "0:P;0:P,1:C" },
        { "skirt_loops",               "0" },
        { "brim_type",                 "no_brim" },
        // Temperature assertions below spell "M104 S<t> T<n>"; RepRapFirmware would emit
        // "G10 S<t> P<n>" from the same code, so the flavor is pinned rather than defaulted.
        { "gcode_flavor",              "klipper" },
    });
    size_flush_to_nozzles(config);
}

TEST_CASE("IMEX wipe tower temperatures target physical heaters rather than logical filaments",
          "[MultiFilament][IMEX][Regression]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    config.set_deserialize_strict({
        { "imex_parallel_mode",                "primary" },
        { "single_extruder_multi_material",    "0" },
        { "enable_prime_tower",                "1" },
        { "wipe_tower_type",                   "type2" },
        { "prime_tower_width",                 "35" },
        { "wipe_tower_x",                      "50" },
        { "wipe_tower_y",                      "50" },
        { "ooze_prevention",                   "1" },
        { "preheat_time",                      "0" },
        { "wait_for_temp_on_wipe_tower",        "1" },
        { "enable_tower_interface_features",    "1" },
        { "enable_tower_interface_cooldown_during_tower", "1" },
        { "filament_tower_interface_print_temp", "240,240,240,240,240,240,240" },
        { "nozzle_temperature",                "215,215,215,215,215,215,215" },
        { "nozzle_temperature_initial_layer",  "215,215,215,215,215,215,215" },
    });

    const std::string gcode = slice_with_object_overrides(
        { make_cube(20., 20., 2.), make_cube(20., 20., 2.) },
        config, { { { "extruder", 1 } }, { { "extruder", 5 } } });

    // Bare toolchanges use logical slots 0 and 4; temperature commands use heads 0 and 1.
    const std::map<int, int> expected_heaters{ {0, 0}, {4, 1} };
    std::set<int> waited_tools, cooled_tools;
    int tool = -1;
    bool in_block = false, waited = false;
    std::istringstream ss(gcode);
    for (std::string line; std::getline(ss, line);) {
        if (line.find("; CP TOOLCHANGE START") != std::string::npos) {
            in_block = true;
            waited = false;
        } else if (line.find("; CP TOOLCHANGE END") != std::string::npos) {
            in_block = false;
        } else if (line.size() >= 2 && line[0] == 'T' && std::isdigit((unsigned char)line[1])) {
            tool = std::stoi(line.substr(1));
        } else if (in_block) {
            const std::string command = line.substr(0, line.find(';'));
            const bool tagged_wait = command.rfind("M109 ", 0) == 0 &&
                line.find("_WAIT_FOR_TEMP_ON_WIPE_TOWER") != std::string::npos;
            if (!tagged_wait && !(waited && command.rfind("M104 S215", 0) == 0))
                continue;
            const size_t t = command.find(" T");
            INFO(line);
            REQUIRE(expected_heaters.count(tool) == 1);
            REQUIRE(t != std::string::npos);
            CHECK(std::stoi(command.substr(t + 2)) == expected_heaters.at(tool));
            if (tagged_wait) {
                waited = true;
                waited_tools.insert(tool);
            } else {
                cooled_tools.insert(tool);
            }
        }
    }

    const std::set<int> logical_tools{0, 4};
    CHECK(waited_tools == logical_tools);
    CHECK(cooled_tools == logical_tools);
}

// Route every region to one filament. An unset *_filament_id is not "inherit":
// clamp_feature_filament_to_valid rewrites <=0 to 1, which would drag tool 0 into
// tool_ordering and mask what these tests assert. PrintObject.cpp's call to that
// function is the source of truth for this key list -- a new one has to be added here.
static constexpr const char *REGION_FILAMENT_KEYS[] = { "outer_wall_filament_id", "inner_wall_filament_id",
                                                        "sparse_infill_filament_id", "internal_solid_filament_id",
                                                        "top_surface_filament_id", "bottom_surface_filament_id" };

static void all_regions_on_filament(DynamicPrintConfig &config, int filament_1based)
{
    for (const char *key : REGION_FILAMENT_KEYS)
        config.set_deserialize_strict({ { key, std::to_string(filament_1based) } });
}

// IMEX parallel modes emit per-carriage temperatures from a branch that is mutually
// exclusive with the standard per-extruder path, and that branch skipped the head the
// print's own toolpaths run on. That head therefore never received its 1st->2nd layer
// transition and held nozzle_temperature_initial_layer for the whole job.
TEST_CASE("Parallel-mode IMEX prints transition the printing head to its second-layer temperature",
          "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 1); // filament 1 => logical slot 0 => physical head 0
    // The multi-extruder normalization collapses per-filament temperature vectors to a
    // single value, so heads are told apart by their tool qualifier, not by temperature.
    config.set_deserialize_strict({
        { "imex_parallel_mode",                "copy" },
        { "nozzle_temperature_initial_layer",  "200" },
        { "nozzle_temperature",                "240" },
    });

    const std::string gcode = slice({ cube(20) }, config);

    // Head 0 runs the print's own toolpaths and must step 200 -> 240 at the second layer.
    CHECK(gcode.find("M104 S240 T0") != std::string::npos);
    // Head 1 is the copy carriage; it already worked and must keep working.
    CHECK(gcode.find("M104 S240 T1") != std::string::npos);
}

// IMEX supplements is_extruder_used for the secondary carriages a parallel mode drives.
// `primary` drives exactly one tool, so the supplement must not run: routing every region
// to filament 6 puts the initial tool on physical head 2, while the mode's only declared
// head is 0, which the unguarded supplement resolved back to filament slot 0.
TEST_CASE("Primary-mode IMEX prints mark only the filament slot they print with",
          "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 6); // filament 6 => logical slot 5 => physical head 2
    config.set_deserialize_strict({
        { "imex_parallel_mode", "primary" },
        { "machine_start_gcode",
          ";USED0:{if is_extruder_used[0]}1{else}0{endif}\n"
          ";USED5:{if is_extruder_used[5]}1{else}0{endif}\n" },
    });

    const std::string gcode = slice({ cube(20) }, config);

    CHECK(gcode.find(";USED5:1") != std::string::npos);
    CHECK(gcode.find(";USED0:0") != std::string::npos);
}

// Guard rail for the fix above: the modes the supplement exists for must keep marking their
// secondaries. Printed on filament 1 (slot 0), which pem routes to head 0 -- the head `copy`
// declares Primary -- so the plate is well-formed and validate() lets it through. Head 0 is
// the initial tool's head and is skipped (tool_ordering already marked slot 0); head 1 is the
// secondary and resolves to slot 4.
//
// This case previously printed on filament 6, which routes to head 2 while `copy` declares
// head 0 Primary. Print::validate() now refuses that plate outright (no filament on it can
// feed the Primary tool), so asserting it slices correctly would contradict
// "An IMEX plate whose filament never routes to the primary carriage is blocked" below.
// slice() does not surface validate()'s return, so the contradiction would have gone unnoticed.
TEST_CASE("Copy-mode IMEX prints still mark every secondary carriage's filament slot",
          "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 1);
    config.set_deserialize_strict({
        { "imex_parallel_mode", "copy" },
        { "machine_start_gcode",
          ";USED0:{if is_extruder_used[0]}1{else}0{endif}\n"
          ";USED4:{if is_extruder_used[4]}1{else}0{endif}\n"
          ";USED5:{if is_extruder_used[5]}1{else}0{endif}\n" },
    });

    const std::string gcode = slice({ cube(20) }, config);

    CHECK(gcode.find(";USED0:1") != std::string::npos);  // the filament actually printed
    CHECK(gcode.find(";USED4:1") != std::string::npos);  // head 1, the secondary carriage
    CHECK(gcode.find(";USED5:0") != std::string::npos);
}

// The two IMEX changes are coupled: get_imex_active_tools() now returns an empty roster in
// primary mode, so if the temperature branch ever stopped excluding primary it would enter,
// emit nothing, skip the standard path, and silently restore the bug the copy-mode case above
// covers -- with every other test still green.
TEST_CASE("Primary-mode IMEX prints still transition to the second-layer temperature",
          "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 1);
    config.set_deserialize_strict({
        { "imex_parallel_mode",                "primary" },
        { "nozzle_temperature_initial_layer",  "200" },
        { "nozzle_temperature",                "240" },
    });

    const std::string gcode = slice({ cube(20) }, config);

    CHECK(gcode.find("M104 S240") != std::string::npos);
}

// A plate carries its IMEX mode as a name, matched against the printer's imex_mode_names at
// slice time, so a mode renamed or deleted underneath the plate -- or a project opened against a
// preset that names its modes differently -- leaves the plate pointing at nothing. That used to
// take every "not Primary" branch in the exporter while every name-keyed lookup came back empty,
// which is worse than either interpretation on its own:
//   * the 1st->2nd layer temperature branch is mutually exclusive with the standard one, so an
//     empty active-tool roster meant NO head was transitioned and every one of them held
//     nozzle_temperature_initial_layer for the whole print; and
//   * the initial T<n> was suppressed on the assumption that the mode's setup script would
//     select the tool, while that script -- resolved by the same name -- did not exist.
// Print::validate() does not catch it either: the unresolved name yields an empty tools string,
// so there is no declared primary and its IMEX routing guard is skipped.
//
// Falling back to Primary is what makes the file coherent again. Asserted on the two emissions
// that were actually broken rather than on the mode string, which the placeholder test in
// test_imex_mode_gcode.cpp covers.
TEST_CASE("An IMEX plate set to a mode the printer no longer defines slices as Primary",
          "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 1); // filament 1 => logical slot 0 => physical head 0
    config.set_deserialize_strict({
        // imex_mode_names is "primary;copy" -- this is `copy` after a rename.
        { "imex_parallel_mode",                "copy-renamed" },
        { "nozzle_temperature_initial_layer",  "200" },
        { "nozzle_temperature",                "240" },
    });

    const std::string gcode = slice({ cube(20) }, config);

    // The head the toolpaths run on steps 200 -> 240 at the second layer, via the standard
    // per-extruder path a Primary-mode print uses.
    CHECK(gcode.find("M104 S240") != std::string::npos);
    // ...and only that head, addressed the way a single-head print addresses it: nothing drives
    // a copy carriage here, so the fallback goes through the standard per-extruder path, where
    // only filament slot 0 prints. GCodeWriter::set_temperature therefore sees
    // multiple_extruders == false and emits no tool qualifier at all. Excluding the whole
    // " T" suffix rather than " T1" is what makes that the assertion: a regression that routed
    // the transition to T2 or T3 instead would satisfy an exclusion of T1, and the unqualified
    // find above is itself prefix-satisfied by any "M104 S240 T<n>".
    CHECK(gcode.find("M104 S240 T") == std::string::npos);

    // The initial tool selection is emitted. Matched as a line-leading token rather than a whole
    // line so the assertion does not depend on the trailing "; change extruder" comment, which
    // is switched off by a global unrelated to IMEX.
    bool               selects_initial_tool = false;
    std::istringstream tool_lines(gcode);
    std::string        line;
    while (std::getline(tool_lines, line))
        if (line.rfind("T0", 0) == 0) {
            selects_initial_tool = true;
            break;
        }
    CHECK(selects_initial_tool);
}

// IQEX: when the second gantry is active the mode drives all four carriages, so every one of
// them needs its own filament resolved -- for the first layer via is_extruder_used (consumed by
// machine_start_gcode) and for the second via the per-tool transition. pem routes filament 1 to
// head 0, and heads 1/2/3 to filament slots 4/5/6, so all four slots must appear.
TEST_CASE("IQEX modes emit first- and second-layer temperatures for every active carriage",
          "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 1);
    config.set_deserialize_strict({
        { "imex_mode_names",                   "primary;copy;iq-copy" },
        { "imex_mode_active_tools",            "0:P;0:P,1:C;0:P,1:C,2:C,3:C" },
        { "imex_parallel_mode",                "iq-copy" },
        { "nozzle_temperature_initial_layer",  "200" },
        { "nozzle_temperature",                "240" },
        { "machine_start_gcode",
          ";USED0:{if is_extruder_used[0]}1{else}0{endif}\n"
          ";USED4:{if is_extruder_used[4]}1{else}0{endif}\n"
          ";USED5:{if is_extruder_used[5]}1{else}0{endif}\n"
          ";USED6:{if is_extruder_used[6]}1{else}0{endif}\n" },
    });

    const std::string gcode = slice({ cube(20) }, config);

    // First layer: every active carriage's filament is declared to machine_start_gcode.
    CHECK(gcode.find(";USED0:1") != std::string::npos);
    CHECK(gcode.find(";USED4:1") != std::string::npos);
    CHECK(gcode.find(";USED5:1") != std::string::npos);
    CHECK(gcode.find(";USED6:1") != std::string::npos);

    // Second layer: every active carriage gets its own transition.
    CHECK(gcode.find("M104 S240 T0") != std::string::npos);
    CHECK(gcode.find("M104 S240 T1") != std::string::npos);
    CHECK(gcode.find("M104 S240 T2") != std::string::npos);
    CHECK(gcode.find("M104 S240 T3") != std::string::npos);
}

// M104/M109 name a physical heater, but every caller of the instance set_temperature overload
// addresses filaments by logical id. pem routes filament 5 (logical 4) to head 1, so a
// toolchange between filaments 1 and 5 must cool and wait on T1 -- never T4, which on this
// machine is an AFC lane index and names no heater at all.
//
// Regression: the same-physical short-circuit in set_extruder hides this for lane swaps within
// one head (filaments 1-4 all map to head 0, so no cool-down is emitted), so only a toolchange
// that CROSSES heads reaches the emission. Ooze prevention must be on for pre/post_toolchange
// to run at all.
TEST_CASE("IMEX heater commands name the physical head, not the logical filament",
          "[MultiFilament][IMEX][Regression]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    config.set_deserialize_strict({
        { "imex_parallel_mode",                "primary" },
        { "ooze_prevention",                   "1" },
        { "standby_temperature_delta",         "-50" },
        { "single_extruder_multi_material",    "0" },
        { "nozzle_temperature_initial_layer",  "200,200,200,200,200,200,200" },
        { "nozzle_temperature",                "240,240,240,240,240,240,240" },
    });

    // Two objects on filaments 1 and 5: logical 0 -> head 0, logical 4 -> head 1.
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        { { "extruder", "1" } },
        { { "extruder", "5" } },
    };
    const std::string gcode = slice_with_object_overrides({ cube(20), cube(20) }, config, overrides);

    // The bare toolchange stays LOGICAL -- it is an AFC lane selector, not a heater.
    CHECK(gcode.find("\nT4") != std::string::npos);

    // Every heater command carrying a tool must name a configured head (0-3 here), never a
    // logical slot above the head count. Scanning beats a fixed-string check: it fails on any
    // stray unmapped emission, not just the two sites this test was written for.
    std::istringstream ss(gcode);
    std::string        line;
    std::vector<std::string> offenders;
    while (std::getline(ss, line)) {
        if (line.rfind("M104", 0) != 0 && line.rfind("M109", 0) != 0)
            continue;
        const size_t t = line.find(" T");
        if (t == std::string::npos || t + 2 >= line.size() || !std::isdigit((unsigned char) line[t + 2]))
            continue;
        if (std::stoi(line.substr(t + 2)) > 3)
            offenders.push_back(line);
    }
    INFO("heater commands naming a non-existent head: " << offenders.size()
         << (offenders.empty() ? "" : " e.g. " + offenders.front()));
    CHECK(offenders.empty());
}

// The other half of that translation, and the half nothing else covers: GCodeWriter::set_temperature
// passes `this->config.is_imex.value` as the guard, NOT a constant, so a printer that is not an
// IMEX printer keeps addressing heaters by logical filament id exactly as upstream does.
//
// physical_extruder_map is not an IMEX-only key. Shipping dual-nozzle BBL profiles author it --
// fdm_bbl_3dp_002_common ships {1, 0} -- for the inherited BBL reading of the key, and PrintApply
// deliberately leaves a non-IMEX printer's map exactly as it arrives (IMEXHelpers.hpp spells out
// the two readings). Hardcode `true` at that call site and this whole suite still passes, because
// every other case here runs either on an IMEX printer or on one with no authored map -- while
// those profiles start sending filament 0's M104/M109 to heater 1 and filament 1's to heater 0.
//
// The two filaments carry DIFFERENT idle temperatures, so the S value and the T index cross-check
// each other: a remap moves both onto the other tool and fails both halves, and no assertion can
// be satisfied by a prefix.
//
// Idle temperature rather than nozzle_temperature, for a reason specific to THIS HARNESS. Keys in
// filament_options_with_variant are rewritten at apply time by
// update_values_to_printer_extruders_for_multiple_filaments, which sets each filament's value to
// `opt->get_at(variant_index[f])` -- it RE-INDEXES per filament by that filament's extruder
// variant, it does not flatten. Per-filament nozzle temperature is a real, working feature and
// survives that pass on a printer whose filaments resolve to different variant slots.
// multifilament_config pins nozzle_diameter to a single 0.4, so every filament here resolves to
// the SAME variant slot and therefore ends up with the same value -- which is why the IMEX cases
// above tell heads apart by tool qualifier rather than by temperature. idle_temperature is not in
// that key set, so "151,173" reaches the emitter intact and the two filaments stay distinguishable.
// Ooze prevention is what puts the idle temperatures into the file at all.
TEST_CASE("Heater commands keep the logical filament id on a non-IMEX printer",
          "[MultiFilament][IMEX][Regression]")
{
    DynamicPrintConfig config = multifilament_config(2, {
        { "nozzle_diameter",                  "0.4,0.4" },
        { "printer_extruder_id",              "1,2" },
        { "printer_extruder_variant",         "Direct Drive Standard,Direct Drive Standard" },
        { "extruder_printable_height",        "0,0" },
        // The shipping two-nozzle profile: not an IMEX printer, but it authors the swap map.
        { "is_imex",                          "0" },
        { "physical_extruder_map",            "1,0" },
        { "single_extruder_multi_material",   "0" },
        // Ooze prevention drops the outgoing filament to its idle temperature on every tool
        // change, through the instance set_temperature overload that carries the guard.
        { "ooze_prevention",                  "1" },
        { "standby_temperature_delta",        "-50" },  // unused while idle_temperature is set
        // Per filament and distinct: these are the values the assertions pair with a heater.
        { "idle_temperature",                 "151,173" },
        { "nozzle_temperature_initial_layer", "215,215" },
        { "nozzle_temperature",               "240,240" },
        // GCodeProcessor's preheat pass rewrites the tool-change temperature commands and drops
        // the ";cooldown" M104s outright, applying physical_extruder_map itself as it does. That
        // pass is not the code under test, so switch it off and let the writer's emissions stand.
        { "preheat_time",                     "0" },
        { "enable_prime_tower",               "0" },
        // The assertions spell "M104 S<t> T<n>"; RepRapFirmware emits "G10 S<t> P<n>" from the
        // same code, so the flavor is pinned rather than defaulted.
        { "gcode_flavor",                     "klipper" },
    });

    // One filament per object, so both heaters are addressed and a tool change happens in both
    // directions. Assigned at the object level: a region-level filament id would not raise the
    // used-filament count the tool ordering works from.
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        { { "extruder", "1" } },
        { { "extruder", "2" } },
    };
    const std::string gcode = slice_with_object_overrides({ cube(20), cube(20) }, config, overrides);

    // Every heater command that names a tool, collected as temperature -> the tools it was
    // addressed to. Scanning beats fixed-string finds: "M104 S151" on its own is prefix-satisfied
    // by "M104 S151 T1", and excluding just " T1" would let a command routed to some third tool
    // through. Mirrors the offender scan in the IMEX case above.
    std::map<int, std::set<int>> tools_by_temp;
    std::istringstream           ss(gcode);
    for (std::string line; std::getline(ss, line);) {
        if (line.rfind("M104", 0) != 0 && line.rfind("M109", 0) != 0)
            continue;
        const size_t s = line.find('S');
        const size_t t = line.find(" T");
        if (s == std::string::npos || t == std::string::npos)
            continue;
        if (s + 1 >= line.size() || !std::isdigit((unsigned char) line[s + 1]))
            continue;
        if (t + 2 >= line.size() || !std::isdigit((unsigned char) line[t + 2]))
            continue;
        tools_by_temp[std::stoi(line.substr(s + 1))].insert(std::stoi(line.substr(t + 2)));
    }

    std::string seen;
    for (const auto& [temperature, tools] : tools_by_temp) {
        seen += " S" + std::to_string(temperature) + "->";
        for (int tool : tools)
            seen += "T" + std::to_string(tool);
    }
    INFO("heater commands naming a tool:" << seen);

    // Both idle temperatures have to be in the file, or the pairing below would prove nothing.
    REQUIRE(tools_by_temp.count(151) == 1);
    REQUIRE(tools_by_temp.count(173) == 1);
    // Filament 0's idle temperature goes to heater 0 and nowhere else, filament 1's to heater 1.
    // Applying physical_extruder_map {1, 0} here would swap both.
    CHECK(tools_by_temp[151] == std::set<int>{ 0 });
    CHECK(tools_by_temp[173] == std::set<int>{ 1 });
}

// The IMEX Primary tool prints the sliced paths directly, so it can only use a filament the
// printer's physical_extruder_map routes to it. The ghost filament picker enforces that for
// the secondary tools; the primary's filament comes from the ordinary object selector, which
// has no IMEX awareness. `copy` declares T0 Primary, but every filament this plate uses --
// filament 6, slot 5 -- routes to head 2, so nothing can feed T0 and validate() must refuse.
//
// The object's own extruder is pinned too: ModelVolume::get_extruders() reports the volume's
// extruder_id (1 by default), which would put slot 0 on the plate. Slot 0 routes to head 0,
// the declared primary, so the plate would be well-formed and correctly NOT blocked.
TEST_CASE("An IMEX plate whose filament never routes to the Primary tool is blocked",
          "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 6);
    config.set_deserialize_strict({ { "imex_parallel_mode", "copy" } });

    std::vector<TriangleMesh> meshes;
    meshes.push_back(cube(20));
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{ { { "extruder", "6" } } };

    Slic3r::Model model;
    Slic3r::Print print;
    init_print(std::move(meshes), print, model, config, &overrides, false);

    std::vector<StringObjectException> warnings;
    const StringObjectException err = print.validate(&warnings);

    REQUIRE_FALSE(err.string.empty());
    CHECK(err.string.find("T1") != std::string::npos);   // the declared primary
    CHECK(err.string.find("T3") != std::string::npos);   // where the filament actually lives
}

// A mixed filament is blended at the nozzle by its component toolheads, which a parallel
// mode is already using to print copies. Unsupported regardless of where the components
// route, so this must refuse even though component filament 1 sits on the declared primary
// T0 -- and it must refuse with the mixed message, not the routing one. Mixed slots normally
// sit past the end of physical_extruder_map, so the routing rule would call them unrouted.
TEST_CASE("An IMEX plate using a mixed filament is blocked", "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(8);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 8);
    config.set_deserialize_strict({
        { "imex_parallel_mode",               "copy" },
        { "filament_is_mixed",                "0,0,0,0,0,0,0,1" },
        { "filament_mixed_components",        ";;;;;;;1,5" },
        // The mixed arrays run parallel to filament_colour and must be sized to the filament
        // count (see test_mixed_filament.cpp). validate() returns before the other five are
        // read, but that is a property of where the rule sits, not something to rely on.
        { "filament_mixed_sublayer_ratios",   ";;;;;;;" },
        { "filament_mixed_gradient",          "0,0,0,0,0,0,0,0" },
        { "filament_mixed_gradient_range",    ";;;;;;;" },
        { "filament_mixed_gradient_curve",    ";;;;;;;" },
        { "filament_mixed_gradient_per_part", "0,0,0,0,0,0,0,0" },
    });

    std::vector<TriangleMesh> meshes;
    meshes.push_back(cube(20));
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{ { { "extruder", "8" } } };

    Slic3r::Model model;
    Slic3r::Print print;
    init_print(std::move(meshes), print, model, config, &overrides, false);

    std::vector<StringObjectException> warnings;
    const StringObjectException err = print.validate(&warnings);

    REQUIRE_FALSE(err.string.empty());
    CHECK(err.string.find("Mixed filaments") != std::string::npos);
}

// Filament 8 (slot 7) is the blend, filament 1 (slot 0) is ordinary, so used_filaments is > 1
// and the multi-color rule's gate opens too. This pins that the mixed rule still wins: with the
// two the other way round the user is told the mode's active tools all sit on one gantry --
// a lecture about a multi-color print they never asked for -- and never learns the blend is
// the problem.
//
// The second half is what keeps this honest. The multi-color rule only fires here because this
// fixture's `copy` mode is degenerate (imex_tools_per_gantry defaults to 2, so "0:P,1:C" puts
// both tools on gantry 0). Give the mode a Span tool and it returns nothing, and this test would
// pass under EITHER ordering while appearing to guard it. So assert the rule is actually armed.
TEST_CASE("A mixed filament outranks the multi-color rule on the same plate",
          "[MultiFilament][IMEX][Regression]")
{
    // Two cubes, offset: make_cube() is corner-at-origin, so identical meshes would be exactly
    // coincident. validate() returns from the IMEX block before any geometry check today, but a
    // future check landing earlier would fail this test for a reason it is not about.
    const auto build = [](bool blend_slot_8) {
        DynamicPrintConfig config = multifilament_config(8);
        imex_7x4_printer(config);
        all_regions_on_filament(config, 8);
        config.set_deserialize_strict({
            { "imex_parallel_mode",               "copy" },
        { "filament_is_mixed",                "0,0,0,0,0,0,0,1" },
        { "filament_mixed_components",        ";;;;;;;1,5" },
        // The mixed arrays run parallel to filament_colour and must be sized to the filament
        // count (see test_mixed_filament.cpp). validate() returns before the other five are
        // read, but that is a property of where the rule sits, not something to rely on.
        { "filament_mixed_sublayer_ratios",   ";;;;;;;" },
        { "filament_mixed_gradient",          "0,0,0,0,0,0,0,0" },
        { "filament_mixed_gradient_range",    ";;;;;;;" },
        { "filament_mixed_gradient_curve",    ";;;;;;;" },
        { "filament_mixed_gradient_per_part", "0,0,0,0,0,0,0,0" },
        });
        if (!blend_slot_8)
            config.set_deserialize_strict({ { "filament_is_mixed", "0,0,0,0,0,0,0,0" } });
        return config;
    };
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        { { "extruder", "8" } }, { { "extruder", "1" } },
    };
    const auto validate_plate = [&](const DynamicPrintConfig& config, Slic3r::Print& print,
                                    Slic3r::Model& model) {
        std::vector<TriangleMesh> meshes;
        meshes.push_back(cube(20));
        TriangleMesh second = cube(20);
        second.translate(30.0, 0.0, 0.0);
        meshes.push_back(second);
        init_print(std::move(meshes), print, model, config, &overrides, false);
        std::vector<StringObjectException> warnings;
        return print.validate(&warnings);
    };

    // The multi-color rule IS armed for this plate -- without that, the check below proves nothing.
    {
        Slic3r::Model model;
        Slic3r::Print print;
        const StringObjectException err = validate_plate(build(false), print, model);
        REQUIRE_FALSE(err.string.empty());
        CHECK(err.string.find("Multi-color") != std::string::npos);
    }

    // With the blend present the mixed rule takes precedence over it.
    {
        Slic3r::Model model;
        Slic3r::Print print;
        const StringObjectException err = validate_plate(build(true), print, model);
        REQUIRE_FALSE(err.string.empty());
        CHECK(err.string.find("not supported in IDEX/IQEX parallel modes") != std::string::npos);
        CHECK(err.string.find("Multi-color") == std::string::npos);
        // The two rules differ in more than wording: the mixed path attaches an object (for the
        // notification's "Jump to" link), the multi-color path returns none. Pins which fired
        // independently of the message text.
        CHECK(err.object == print.objects().front());
    }
}

// A tool change added from the layer slider switches heads mid-print just as a painted color
// does, so a parallel mode has to judge it with the plate's other filaments. Before it counted,
// a one-filament plate with a slider change to a copying head's filament passed validate().
TEST_CASE("A layer slider tool change counts as a color in a parallel mode", "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 1); // filament 1 => logical slot 0 => physical head 0
    config.set_deserialize_strict({ { "imex_parallel_mode", "copy" } });

    Slic3r::Model model;
    Slic3r::Print print;
    init_print({ cube(20) }, print, model, config);
    std::vector<StringObjectException> warnings;
    REQUIRE(print.validate(&warnings).string.empty());

    // Filament 5 routes to head 1, which copies the primary in this mode.
    model.plates_custom_gcodes[model.curr_plate_index].gcodes.push_back(
        { 5.0, CustomGCode::Type::ToolChange, 5, "", "" });
    print.apply(model, print.full_print_config());
    REQUIRE_FALSE(print.validate(&warnings).string.empty());
}

// Guard rail: the block must not fire on a well-formed plate. Filament 1 (slot 0) routes to
// head 0, which `copy` declares Primary, so the Primary tool has something to print with.
TEST_CASE("An IMEX plate whose filament routes to the Primary tool validates",
          "[MultiFilament][IMEX]")
{
    DynamicPrintConfig config = multifilament_config(7);
    imex_7x4_printer(config);
    all_regions_on_filament(config, 1);
    config.set_deserialize_strict({ { "imex_parallel_mode", "copy" } });

    Slic3r::Model model;
    Slic3r::Print print;
    init_print({ cube(20) }, print, model, config);

    std::vector<StringObjectException> warnings;
    const StringObjectException err = print.validate(&warnings);

    CHECK(err.string.empty());
}
// A filament can define several variants (Standard, High Flow). Each filament prints with its
// variant of the extruder's variant string, or with its own first variant when it defines none, on a
// printer listing a single variant as on one listing several.
TEST_CASE("Each filament prints with its variant of the extruder's variant string", "[MultiFilament]")
{
    auto [variant_list, nozzle_volume_type, filament, temperature, resolved] = GENERATE(table<std::string, NozzleVolumeType, int, int, std::string>({
        { "Direct Drive Standard",                        nvtStandard, 1, 211, "211,223" },
        { "Direct Drive Standard",                        nvtStandard, 2, 223, "211,223" },
        { "Direct Drive High Flow",                       nvtHighFlow, 1, 239, "239,223" },
        { "Direct Drive High Flow",                       nvtHighFlow, 2, 223, "239,223" }, // filament 2 defines no High Flow variant
        { "Direct Drive Standard,Direct Drive High Flow", nvtHighFlow, 1, 239, "239,223" },
        { "Direct Drive Standard,Direct Drive High Flow", nvtHighFlow, 2, 223, "239,223" },
    }));
    DYNAMIC_SECTION(variant_list << " printer, " << get_nozzle_volume_type_string(nozzle_volume_type) << " nozzle, filament " << filament) {
        DynamicPrintConfig config = multifilament_config(2, {
            { "extruder_variant_list",            variant_list },
            // filament 1 defines Standard (211) and High Flow (239), filament 2 Standard (223)
            { "filament_extruder_variant",        "Direct Drive Standard;Direct Drive High Flow;Direct Drive Standard" },
            { "filament_self_index",              "1,1,2" },
            { "nozzle_temperature",               "211,239,223" },
            { "nozzle_temperature_initial_layer", "211,239,223" },
            { "sparse_infill_filament_id",        filament },
            { "internal_solid_filament_id",       filament },
            { "top_surface_filament_id",          filament },
            { "bottom_surface_filament_id",       filament },
            { "outer_wall_filament_id",           filament },
            { "inner_wall_filament_id",           filament },
            { "enable_prime_tower",               0 },
            { "skirt_loops",                      0 },
            { "brim_type",                        "no_brim" },
            // custom G-code indexes the per-filament arrays by filament
            { "machine_start_gcode",              "; start temperature {nozzle_temperature_initial_layer[initial_extruder]}" },
        });
        config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = { nozzle_volume_type };
        const std::string gcode = slice({ cube(20) }, config);

        std::set<int> temperatures;
        std::istringstream stream(gcode);
        for (std::string line; std::getline(stream, line);) {
            if (line.rfind("M104 ", 0) != 0 && line.rfind("M109 ", 0) != 0)
                continue;
            const size_t s = line.find(" S");
            if (s != std::string::npos && std::stoi(line.substr(s + 2)) > 0)
                temperatures.insert(std::stoi(line.substr(s + 2)));
        }
        CHECK(temperatures == std::set<int>{ temperature });
        CHECK(gcode.find("; start temperature " + std::to_string(temperature) + "\n") != std::string::npos);
        // The config the slice ran with holds one value per filament, as the readers that index
        // it by filament (the wipe tower, the filament compatibility check) expect.
        CHECK(gcode.find("; nozzle_temperature = " + resolved + "\n") != std::string::npos);
    }
}

// An adaptive pressure advance model predicting the same pressure advance at every flow and acceleration.
static std::string constant_pressure_advance_model(const std::string &pa)
{
    return pa + ",1,1000\n" + pa + ",500,1000\n" + pa + ",1,100000\n" + pa + ",500,100000";
}

// The pressure advance values a Klipper G-code sets.
static std::set<std::string> pressure_advance_values(const std::string &gcode)
{
    const std::string token = "SET_PRESSURE_ADVANCE ADVANCE=";
    std::set<std::string> values;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);)
        if (line.rfind(token, 0) == 0)
            values.insert(line.substr(token.size(), line.find(" ;") - token.size()));
    return values;
}

// Pressure advance, and the adaptive pressure advance model, are tuned per extruder variant like the
// other filament variant settings.
TEST_CASE("Each filament sets the pressure advance of its extruder variant", "[MultiFilament]")
{
    auto [nozzle_volume_type, filament, pressure_advance, adaptive_pressure_advance] = GENERATE(table<NozzleVolumeType, int, std::string, std::string>({
        { nvtStandard, 1, "0.021", "0.012" },
        { nvtHighFlow, 1, "0.037", "0.034" },
        { nvtHighFlow, 2, "0.043", "0.056" }, // filament 2 defines no High Flow variant
    }));
    const bool adaptive = GENERATE(false, true);
    DYNAMIC_SECTION(get_nozzle_volume_type_string(nozzle_volume_type) << " nozzle, filament " << filament << (adaptive ? ", adaptive" : "")) {
        DynamicPrintConfig config = multifilament_config(2, {
            { "gcode_flavor",               "klipper" },
            { "extruder_variant_list",      "Direct Drive Standard,Direct Drive High Flow" },
            // filament 1 defines Standard (0.021) and High Flow (0.037), filament 2 Standard (0.043)
            { "filament_extruder_variant",  "Direct Drive Standard;Direct Drive High Flow;Direct Drive Standard" },
            { "filament_self_index",        "1,1,2" },
            { "enable_pressure_advance",    "1,1,1" },
            { "pressure_advance",           "0.021,0.037,0.043" },
            { "adaptive_pressure_advance",  adaptive ? "1,1,1" : "0,0,0" },
            { "sparse_infill_filament_id",  filament },
            { "internal_solid_filament_id", filament },
            { "top_surface_filament_id",    filament },
            { "bottom_surface_filament_id", filament },
            { "outer_wall_filament_id",     filament },
            { "inner_wall_filament_id",     filament },
            { "enable_prime_tower",         0 },
            { "skirt_loops",                0 },
            { "brim_type",                  "no_brim" },
            // custom G-code indexes the per-filament arrays by filament
            { "machine_start_gcode",        "; start pressure advance {pressure_advance[initial_extruder]}" },
        });
        config.option<ConfigOptionStrings>("adaptive_pressure_advance_model")->values = {
            constant_pressure_advance_model("0.012"), constant_pressure_advance_model("0.034"), constant_pressure_advance_model("0.056") };
        config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = { nozzle_volume_type };
        const std::string gcode = slice({ cube(20) }, config);

        // The toolchange sets the variant's pressure advance; with adaptive pressure advance, the
        // prediction of the variant's model then replaces it.
        std::set<std::string> expected{ pressure_advance };
        if (adaptive)
            expected.insert(adaptive_pressure_advance);
        CHECK(pressure_advance_values(gcode) == expected);
        CHECK(gcode.find("; start pressure advance " + pressure_advance + "\n") != std::string::npos);
    }
}

// A two-extruder printer, Standard nozzle on extruder 1 and High Flow on extruder 2, whose per-variant arrays
// hold filament 1 Standard, filament 1 High Flow, filament 2 Standard and filament 2 High Flow.
static DynamicPrintConfig two_extruder_pressure_advance_config(const std::string &filament_map, const std::string &adaptive_pressure_advance,
                                                               int wall_filament, int infill_filament)
{
    DynamicPrintConfig config = multifilament_config(2, {
        { "gcode_flavor",                   "klipper" },
        { "single_extruder_multi_material", 0 },
        { "nozzle_diameter",                "0.4,0.4" },
        { "extruder_printable_height",      "0,0" },
        { "printer_extruder_id",            "1,2" },
        { "printer_extruder_variant",       "Direct Drive Standard;Direct Drive High Flow" },
        { "extruder_variant_list",          "Direct Drive Standard;Direct Drive High Flow" },
        { "filament_map",                   filament_map },
        { "filament_extruder_variant",      "Direct Drive Standard;Direct Drive High Flow;Direct Drive Standard;Direct Drive High Flow" },
        { "filament_self_index",            "1,1,2,2" },
        { "enable_pressure_advance",        "1,1,1,1" },
        { "pressure_advance",               "0.021,0.037,0.043,0.049" },
        { "adaptive_pressure_advance",      adaptive_pressure_advance },
        { "sparse_infill_filament_id",      infill_filament },
        { "internal_solid_filament_id",     infill_filament },
        { "top_surface_filament_id",        infill_filament },
        { "bottom_surface_filament_id",     infill_filament },
        { "outer_wall_filament_id",         wall_filament },
        { "inner_wall_filament_id",         wall_filament },
        { "enable_prime_tower",             0 },
        { "skirt_loops",                    0 },
        { "brim_type",                      "no_brim" },
        // custom G-code indexes the per-filament arrays by filament
        { "machine_start_gcode",            "; start pressure advance {pressure_advance[initial_extruder]}" },
    });
    config.option<ConfigOptionStrings>("adaptive_pressure_advance_model")->values = {
        constant_pressure_advance_model("0.012"), constant_pressure_advance_model("0.034"),
        constant_pressure_advance_model("0.056"), constant_pressure_advance_model("0.078") };
    config.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = { etDirectDrive, etDirectDrive };
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = { nvtStandard, nvtHighFlow };
    // print each filament on the extruder filament_map gives it
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = fmmManual;
    return config;
}

// On a printer with two extruders, a filament takes the pressure advance of the variant of the extruder
// it is mapped to, whichever filament and extruder that is.
TEST_CASE("Each filament sets the pressure advance of its extruder variant on a two-extruder printer", "[MultiFilament]")
{
    auto [filament, extruder, pressure_advance, adaptive_pressure_advance] = GENERATE(table<int, int, std::string, std::string>({
        { 1, 1, "0.021", "0.012" },
        { 1, 2, "0.037", "0.034" },
        { 2, 1, "0.043", "0.056" },
        { 2, 2, "0.049", "0.078" },
    }));
    const bool adaptive = GENERATE(false, true);
    DYNAMIC_SECTION("filament " << filament << " on extruder " << extruder << (adaptive ? ", adaptive" : "")) {
        // the other filament goes on the other extruder
        const std::string filament_map = filament == 1 ? std::to_string(extruder) + "," + std::to_string(3 - extruder) :
                                                         std::to_string(3 - extruder) + "," + std::to_string(extruder);
        const std::string gcode = slice({ cube(20) },
            two_extruder_pressure_advance_config(filament_map, adaptive ? "1,1,1,1" : "0,0,0,0", filament, filament));

        std::set<std::string> expected{ pressure_advance };
        if (adaptive)
            expected.insert(adaptive_pressure_advance);
        CHECK(pressure_advance_values(gcode) == expected);
        CHECK(gcode.find("; start pressure advance " + pressure_advance + "\n") != std::string::npos);
    }
}

// Without a dynamic nozzle map the hotend placeholders carry no hotend index (-1) on a BBL printer: Bambu
// firmware reads an explicit index as a request for the Filament Track Switch and rejects the job. Any other
// printer gets the extruder index of the filament.
TEST_CASE("Hotend placeholders resolve to -1 on a BBL printer and to the extruder index elsewhere", "[MultiFilament]")
{
    // filament 1 prints the walls on extruder 2, filament 2 the infill on extruder 1
    auto [is_bbl, start, changes] = GENERATE(table<bool, std::string, std::set<std::string>>({
        { true,  "; hotend start filament 0: -1 -1 -1",
          { "; hotend change filament 0: -1 -1", "; hotend change filament 1: -1 -1" } },
        // the first change loads filament 1 with no filament before it, so there is no outgoing extruder
        { false, "; hotend start filament 0: 1 1 1",
          { "; hotend change filament -1: -1 1", "; hotend change filament 0: 1 0", "; hotend change filament 1: 0 1" } },
    }));
    DynamicPrintConfig config = two_extruder_pressure_advance_config("2,1", "0,0,0,0", 1, 2);
    config.set_key_value("machine_start_gcode", new ConfigOptionString(
        "; hotend start filament [initial_no_support_extruder]: [initial_no_support_hotend] [current_hotend] {first_non_support_hotend[0]}"));
    config.set_key_value("change_filament_gcode", new ConfigOptionString(
        "; hotend change filament [current_filament_id]: [current_hotend] [next_hotend]"));
    Print print;
    print.set_machine(Machine::from_bambu_flag(is_bbl));
    Model model;
    init_print({ cube(20) }, print, model, config);
    const std::string gcode = Slic3r::Test::gcode(print);

    INFO("BBL printer: " << is_bbl);
    std::vector<std::string> starts;
    std::set<std::string>    found;
    std::istringstream       stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        if (line.rfind("; hotend start ", 0) == 0)
            starts.push_back(line);
        else if (line.rfind("; hotend change ", 0) == 0)
            found.insert(line);
    }
    CHECK(starts == std::vector<std::string>{ start });
    CHECK(found == changes);
}

// Filament 1 prints the walls on extruder 1 (variant index 0), filament 2 the infill on extruder 2 (variant index 3).
TEST_CASE("Adaptive pressure advance on one extruder leaves the other extruder's pressure advance alone", "[MultiFilament]")
{
    auto [adaptive, expected] = GENERATE(table<std::string, std::set<std::string>>({
        { "1,0,0,0", { "0.021", "0.049", "0.012" } },
        { "0,0,0,1", { "0.021", "0.049", "0.078" } },
    }));
    DYNAMIC_SECTION("adaptive " << adaptive) {
        const std::string gcode = slice({ cube(20) }, two_extruder_pressure_advance_config("1,2", adaptive, 1, 2));
        CHECK(pressure_advance_values(gcode) == expected);
    }
}

// The pressure advance values a Klipper G-code sets while `tool` is active, in order, without repeating the value already set.
static std::vector<std::string> pressure_advance_sequence(const std::string &gcode, int tool)
{
    const std::string token = "SET_PRESSURE_ADVANCE ADVANCE=";
    std::vector<std::string> values;
    int current_tool = 0;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        if (line.size() > 1 && line[0] == 'T' && std::isdigit((unsigned char) line[1]))
            current_tool = std::stoi(line.substr(1));
        else if (current_tool == tool && line.rfind(token, 0) == 0) {
            std::string value = line.substr(token.size(), line.find(" ;") - token.size());
            if (values.empty() || values.back() != value)
                values.push_back(std::move(value));
        }
    }
    return values;
}

TEST_CASE("Adaptive pressure advance predicts the same values after layers only a non-adaptive extruder prints", "[MultiFilament]")
{
    auto slice_with = [](const std::string &adaptive) {
        DynamicPrintConfig config = two_extruder_pressure_advance_config("1,2", adaptive, 1, 1);
        config.set_deserialize_strict({
            { "print_sequence",                "by object" },
            // extruder 2 moves at one speed on its first layer, so no G1 F follows its first PA_CHANGE tag
            { "filament_max_volumetric_speed", "100" },
            { "slow_down_for_layer_cooling",   "0" },
            { "travel_speed",                  "120,40" },
            { "retraction_speed",              "30,40" },
            { "deretraction_speed",            "30,40" },
            { "initial_layer_speed",           "30,40" },
            { "initial_layer_infill_speed",    "60,40" },
        });
        auto &models = config.option<ConfigOptionStrings>("adaptive_pressure_advance_model")->values;
        // with adaptive pressure advance on, filament 1 gets PA_CHANGE tags on every layer but keeps its pressure advance
        models[0] = constant_pressure_advance_model("0.021");
        // a prediction that rises with flow, so it depends on the print speed
        models[3] = "0.01,1,1000\n0.09,40,1000\n0.01,1,100000\n0.09,40,100000";
        return slice_with_object_overrides({ cube(20), cube(20) }, config,
            { {}, { { "outer_wall_filament_id", 2 }, { "inner_wall_filament_id", 2 }, { "sparse_infill_filament_id", 2 },
                    { "internal_solid_filament_id", 2 }, { "top_surface_filament_id", 2 }, { "bottom_surface_filament_id", 2 } } });
    };
    const std::vector<std::string> expected = pressure_advance_sequence(slice_with("1,0,0,1"), 1);
    REQUIRE(expected.size() > 2);
    CHECK(pressure_advance_sequence(slice_with("0,0,0,1"), 1) == expected);
}

TEST_CASE("Adaptive pressure advance on an unused extruder variant leaves the G-code unchanged", "[MultiFilament]")
{
    const std::string adaptive = GENERATE("0,1,0,0", "0,0,1,0");
    DYNAMIC_SECTION("adaptive " << adaptive) {
        // the time and object ids differ between any two slices, and the config block lists the setting itself
        auto masked = [](const std::string &gcode) {
            return std::regex_replace(gcode.substr(0, gcode.find("; CONFIG_BLOCK_START")), std::regex("; generated by .*| id:\\d+"), "");
        };
        const std::string reference = masked(slice({ cube(20) }, two_extruder_pressure_advance_config("1,2", "0,0,0,0", 1, 2)));
        const std::string gcode     = masked(slice({ cube(20) }, two_extruder_pressure_advance_config("1,2", adaptive, 1, 2)));
        REQUIRE(reference.find("SET_PRESSURE_ADVANCE") != std::string::npos);
        CHECK(gcode == reference);
    }
}

// The speeds, in percent, a G-code turns a fan on at: the part cooling fan for `M106 S`, the auxiliary
// fan for `M106 P2 S`.
static std::set<int> fan_speeds(const std::string &gcode, const std::string &command)
{
    std::set<int> speeds;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);)
        if (line.rfind(command, 0) == 0)
            if (const int pwm = std::stoi(line.substr(command.size())); pwm > 0)
                speeds.insert(int(std::lround(pwm * 100. / 255.)));
    return speeds;
}

// The fan speeds and the recommended nozzle temperature range are tuned per extruder variant like the
// other filament variant settings.
TEST_CASE("Each filament cools with the fan speeds of its extruder variant", "[MultiFilament]")
{
    auto [nozzle_volume_type, filament, fan_min_speed, fan_max_speed, additional_fan_speed, range_high] = GENERATE(table<NozzleVolumeType, int, int, int, int, int>({
        { nvtStandard, 1, 15, 25, 10, 240 },
        { nvtHighFlow, 1, 35, 45, 20, 260 },
        { nvtHighFlow, 2, 55, 65, 40, 280 }, // filament 2 defines no High Flow variant
    }));
    // Layers printed faster than slow_down_layer_time run the fan at its maximum speed, layers slower than
    // fan_cooling_layer_time at its minimum.
    const bool fast_layers = GENERATE(false, true);
    DYNAMIC_SECTION(get_nozzle_volume_type_string(nozzle_volume_type) << " nozzle, filament " << filament << (fast_layers ? ", fast layers" : ", slow layers")) {
        DynamicPrintConfig config = multifilament_config(2, {
            { "extruder_variant_list",          "Direct Drive Standard,Direct Drive High Flow" },
            // filament 1 defines Standard and High Flow, filament 2 Standard
            { "filament_extruder_variant",      "Direct Drive Standard;Direct Drive High Flow;Direct Drive Standard" },
            { "filament_self_index",            "1,1,2" },
            { "fan_min_speed",                  "15,35,55" },
            { "fan_max_speed",                  "25,45,65" },
            { "additional_cooling_fan_speed",   "10,20,40" },
            { "nozzle_temperature_range_high",  "240,260,280" },
            { "auxiliary_fan",                  1 },
            { "reduce_fan_stop_start_freq",     "1,1" },
            { "slow_down_layer_time",           fast_layers ? "1000,1000" : "0,0" },
            { "fan_cooling_layer_time",         fast_layers ? "1000,1000" : "0,0" },
            { "slow_down_for_layer_cooling",    "0,0" },
            { "enable_overhang_bridge_fan",     "0,0" },
            { "sparse_infill_filament_id",      filament },
            { "internal_solid_filament_id",     filament },
            { "top_surface_filament_id",        filament },
            { "bottom_surface_filament_id",     filament },
            { "outer_wall_filament_id",         filament },
            { "inner_wall_filament_id",         filament },
            { "enable_prime_tower",             0 },
            { "skirt_loops",                    0 },
            { "brim_type",                      "no_brim" },
            // custom G-code indexes the per-filament arrays by filament
            { "machine_start_gcode",            "; start range high {nozzle_temperature_range_high[initial_extruder]}" },
        });
        config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = { nozzle_volume_type };
        const std::string gcode = slice({ cube(20) }, config);

        CHECK(fan_speeds(gcode, "M106 S") == std::set<int>{ fast_layers ? fan_max_speed : fan_min_speed });
        CHECK(fan_speeds(gcode, "M106 P2 S") == std::set<int>{ additional_fan_speed });
        CHECK(gcode.find("; start range high " + std::to_string(range_high) + "\n") != std::string::npos);
    }
}

// An object moved onto a second filament makes the plate need a prime tower, and moving it back
// makes the tower unnecessary again. One apply has to settle each move, so that applying the same
// model once more leaves the print untouched.
TEST_CASE("The prime tower follows an object switching filaments within one apply", "[MultiFilament]")
{
    const DynamicPrintConfig config = multifilament_config(2, {
        { "enable_prime_tower",               1 },
        { "independent_support_layer_height", 1 },
        { "gcode_comments",                   1 }, // init_print sets it, so re-applying config differs in nothing else
    });
    Print print;
    Model model;
    init_print({ cube(20), cube(20) }, print, model, config);
    REQUIRE_FALSE(print.config().enable_prime_tower.value); // both objects on filament 1

    for (const int filament : { 2, 1 }) {
        INFO("second object moved to filament " << filament);
        model.objects.back()->config.set("extruder", filament);
        print.apply(model, config);
        const bool two_filaments = filament == 2;
        CHECK(print.config().enable_prime_tower.value == two_filaments);
        CHECK(print.config().independent_support_layer_height.value != two_filaments);
        CHECK(print.apply(model, config) == PrintBase::APPLY_STATUS_UNCHANGED);
    }
}

TEST_CASE("The prime tower follows the number of printable copies in a sequential print", "[MultiFilament][Regression]")
{
    auto config = multifilament_config(2, {
        { "print_sequence", "by object" }, { "enable_prime_tower", 1 }, { "outer_wall_filament_id", 2 },
        { "timelapse_type", 0 }, { "enable_wrapping_detection", 0 }
    });
    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{cube(10)}, print, model, config, nullptr, true, 2);
    REQUIRE(print.objects().size() == 1);
    REQUIRE(print.num_object_instances() == 2);
    REQUIRE(print.extruders().size() == 2);
    CHECK_FALSE(print.has_wipe_tower());

    ModelInstance *copy = model.objects.front()->instances.back();
    copy->printable = false;
    print.apply(model, config);
    REQUIRE(print.num_object_instances() == 1);
    CHECK(print.has_wipe_tower());

    copy->printable = true;
    config.set_deserialize_strict("print_sequence", "by layer");
    print.apply(model, config);
    REQUIRE(print.num_object_instances() == 2);
    CHECK(print.has_wipe_tower());
}

// The tower turns independent_support_layer_height off, which rounds the raft gap up to a whole layer
// and lifts the objects. Objects sliced before the move have to be sliced again.
TEST_CASE("Objects above a raft are re-sliced when a filament switch turns the prime tower on", "[MultiFilament]")
{
    const DynamicPrintConfig config = multifilament_config(2, {
        { "enable_prime_tower",               1 },
        { "independent_support_layer_height", 1 },
        { "raft_layers",                      2 },
        { "raft_contact_distance",            0.1 },
        { "layer_height",                     0.2 },
        { "initial_layer_print_height",       0.2 },
        { "prime_tower_width",                35 },
        { "wipe_tower_x",                     120 },
        { "wipe_tower_y",                     120 },
        { "printable_area",                   "0x0,200x0,200x200,0x200" },
    });
    const auto first_layer_z = [](const Print &print) { return print.objects().front()->layers().front()->print_z; };
    Print print;
    Model model;
    init_print({ cube(20), cube(20) }, print, model, config);
    print.process();

    model.objects.back()->config.set("extruder", 2);
    print.apply(model, config);
    REQUIRE(print.config().enable_prime_tower.value);
    print.process();

    Print fresh;
    fresh.apply(model, config);
    fresh.set_status_silent();
    fresh.process();
    CHECK_THAT(first_layer_z(print), Catch::Matchers::WithinAbs(first_layer_z(fresh), EPSILON));
}

// Without sparse layers the tower has its own Z, so support keeps its own layer height. Smooth
// timelapse and clumping detection put the tower on every layer, and a prime tower filament is visited
// on every layer, which brings the restriction back.
TEST_CASE("A prime tower without sparse layers keeps independent support layer height", "[MultiFilament]")
{
    const bool no_sparse      = GENERATE(false, true);
    const bool smooth         = GENERATE(false, true);
    const bool wrapping       = GENERATE(false, true);
    const bool tower_filament = GENERATE(false, true);
    CAPTURE(no_sparse, smooth, wrapping, tower_filament);
    const DynamicPrintConfig config = multifilament_config(2, {
        { "enable_prime_tower",               1 },
        { "independent_support_layer_height", 1 },
        { "wipe_tower_no_sparse_layers",      no_sparse },
        { "timelapse_type",                   smooth ? "1" : "0" },
        { "enable_wrapping_detection",        wrapping },
        { "wipe_tower_filament",              tower_filament ? 1 : 0 },
        { "outer_wall_filament_id",           2 },
    });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    const bool tower_compacted = no_sparse && !smooth && !wrapping && !tower_filament;
    REQUIRE(print.config().enable_prime_tower.value);
    CHECK(print.config().independent_support_layer_height.value == tower_compacted);
}

// Turning "No sparse layers" on turns independent support layer height back on, which stops rounding
// the raft gap to a whole layer and lowers the objects. Objects sliced before have to be sliced again.
TEST_CASE("Objects above a raft are re-sliced when no sparse layers changes the support layer height", "[MultiFilament]")
{
    DynamicPrintConfig config = multifilament_config(2, {
        { "enable_prime_tower",               1 },
        { "independent_support_layer_height", 1 },
        { "wipe_tower_no_sparse_layers",      0 },
        { "timelapse_type",                   "0" },
        { "enable_wrapping_detection",        0 },
        { "outer_wall_filament_id",           2 },
        { "raft_layers",                      2 },
        { "raft_contact_distance",            0.1 },
        { "layer_height",                     0.2 },
        { "initial_layer_print_height",       0.2 },
        { "prime_tower_width",                35 },
        { "wipe_tower_x",                     120 },
        { "wipe_tower_y",                     120 },
        { "printable_area",                   "0x0,200x0,200x200,0x200" },
    });
    const auto first_layer_z = [](const Print &print) { return print.objects().front()->layers().front()->print_z; };
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    REQUIRE_FALSE(print.config().independent_support_layer_height.value);
    print.process();
    const double rounded_gap_z = first_layer_z(print);

    config.set("wipe_tower_no_sparse_layers", true);
    print.apply(model, config);
    REQUIRE(print.config().independent_support_layer_height.value);
    print.process();

    Print fresh;
    fresh.apply(model, config);
    fresh.set_status_silent();
    fresh.process();
    // A 0.1 mm raft gap rounds up to one 0.2 mm layer, so the object really moves.
    REQUIRE_THAT(first_layer_z(fresh), Catch::Matchers::WithinAbs(rounded_gap_z - 0.1, EPSILON));
    CHECK_THAT(first_layer_z(print), Catch::Matchers::WithinAbs(first_layer_z(fresh), EPSILON));
}

TEST_CASE("Shared heater on IMEX printer stays hot until all filaments on it are done", "[MultiFilament]")
{
    DynamicPrintConfig cfg = multifilament_config(7);
    cfg.set_deserialize_strict({
        {"ooze_prevention", 1},
        {"preheat_time", 0},
        {"single_extruder_multi_material", 0},
    });
    imex_7x4_printer(cfg);

    const std::string gcode = slice_with_object_overrides({make_cube(20., 20., 10.), make_cube(20., 20., 4.), make_cube(20., 20., 10.)},
                                                          cfg,
                                                          {{{"extruder", 1}, {"layer_height", 0.30}},
                                                           {{"extruder", 2}, {"layer_height", 0.15}},
                                                           {{"extruder", 5}}});

    bool premature_s0_t0 = false;
    double current_z     = 0.0;

    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader& /*self*/, const GCodeReader::GCodeLine& line) {
        if (line.has_z())
            current_z = line.z();

        const std::string raw = line.raw();
        if (raw.find("M104 S0 T0") != std::string::npos && raw.find(";cooldown") != std::string::npos) {
            if (current_z < 9.0)
                premature_s0_t0 = true;
        }
    });

    // Filaments 1 and 2 share head 0, and filament 1 prints up to 10mm.
    // T0 must not shut down at ~4mm when filament 2 finishes.
    CHECK_FALSE(premature_s0_t0);
}

TEST_CASE("Unused extruder turns off after its final layer on multi-object print", "[MultiFilament]")
{
    const std::string gcode = slice_with_object_overrides(
        { make_cube(20., 20., 10.), make_cube(20., 20., 4.) },
        multifilament_config(2, {
            { "single_extruder_multi_material", 0 },
            { "ooze_prevention",                1 },
            { "standby_temperature_delta",      -40 },
            { "nozzle_temperature",             "240,240" },
        }),
        {
            { { "extruder", 1 }, { "layer_height", 0.20 } },
            { { "extruder", 2 }, { "layer_height", 0.15 } }
        });

    int t1_s0_cooldown_count = 0;
    int t0_s0_cooldown_count = 0;

    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        if (line.find(";cooldown") != std::string::npos) {
            if (line.find("M104 S0 T1") != std::string::npos)
                ++t1_s0_cooldown_count;
            if (line.find("M104 S0 T0") != std::string::npos)
                ++t0_s0_cooldown_count;
        }
    }

    // T1 (extruder 2, 4mm cube) gets exactly one S0 after its last layer.
    // T0 (extruder 1, 10mm cube) never gets S0 mid-print.
    CHECK(t1_s0_cooldown_count == 1);
    CHECK(t0_s0_cooldown_count == 0);
}

TEST_CASE("Unused extruder turns off on non-IMEX three-tool print", "[MultiFilament]")
{
    const std::string gcode = slice_with_object_overrides(
        { make_cube(20., 20., 4.), make_cube(20., 20., 10.), make_cube(20., 20., 10.) },
        multifilament_config(3, {
            { "single_extruder_multi_material", 0 },
            { "ooze_prevention",                1 },
            { "standby_temperature_delta",      -40 },
            { "nozzle_temperature",             "240,240,240" },
        }),
        {
            { { "extruder", 1 } },
            { { "extruder", 2 } },
            { { "extruder", 3 } }
        });

    bool premature_s0_t1 = false;
    bool premature_s0_t2 = false;
    double current_z     = 0.0;

    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader& /*self*/, const GCodeReader::GCodeLine& line) {
        if (line.has_z())
            current_z = line.z();

        const std::string raw = line.raw();
        if (raw.find(";cooldown") != std::string::npos && current_z < 9.0) {
            if (raw.find("M104 S0 T1") != std::string::npos)
                premature_s0_t1 = true;
            if (raw.find("M104 S0 T2") != std::string::npos)
                premature_s0_t2 = true;
        }
    });

    // T1 and T2 print up to 10mm — neither should get S0 before that.
    CHECK_FALSE(premature_s0_t1);
    CHECK_FALSE(premature_s0_t2);
}

// The GUI re-applies the unchanged config after every slice; that must not invalidate it.
TEST_CASE("Reapplying an unchanged config after slicing reports no change", "[MultiFilament]") {
    DynamicPrintConfig config = multifilament_config(2, {
        { "wall_filament",                    "1" },
        { "sparse_infill_filament",           "2" },
        { "solid_infill_filament",            "2" },
        { "enable_prime_tower",               "1" },
        { "independent_support_layer_height", "1" },
        { "wipe_tower_x",                     "50" },
        { "wipe_tower_y",                     "50" },
        // init_print sets it, so the reapply differs only in what apply() itself normalizes.
        { "gcode_comments",                   "1" },
    });
    Model model;
    Print print;
    Slic3r::Test::init_print({ TestMesh::cube_with_hole }, print, model, config);
    print.process();
    const bool ept_before  = print.config().enable_prime_tower.value;
    const bool islh_before = print.config().independent_support_layer_height.value;

    const auto status = print.apply(model, config);

    CHECK(print.config().enable_prime_tower.value == ept_before);
    CHECK(print.config().independent_support_layer_height.value == islh_before);
    CHECK(status == PrintBase::APPLY_STATUS_UNCHANGED);
}

static DynamicPrintConfig short_change_length_config() {
    DynamicPrintConfig config = multifilament_config(2, {
        // One value for two filaments: the tower must not read past it.
        { "filament_change_length",         "10" },
        { "filament_change_length_nc",      "10" },
        { "nozzle_diameter",                "0.4,0.4" },
        { "printer_extruder_id",            "1,2" },
        { "printer_extruder_variant",       "Direct Drive Standard,Direct Drive Standard" },
        { "extruder_printable_height",      "0,0" },
        { "single_extruder_multi_material", 0 },
        { "filament_map_mode",              "Manual" },
        { "filament_map",                   "1,2" },
        { "enable_prime_tower",             1 },
        { "prime_tower_width",              35 },
        { "wipe_tower_x",                   "50" },
        { "wipe_tower_y",                   "50" },
        { "layer_height",                   "0.3" },
        { "wipe_tower_type",                "type1" },
    });
    size_flush_to_nozzles(config);
    return config;
}

// Sum of positive extrusion per NOZZLE_CHANGE block, keyed by the block's direction tag.
static std::map<std::string, std::vector<double>> nozzle_change_e_sums(const std::string& gcode)
{
    std::map<std::string, std::vector<double>> sums;
    std::istringstream in(gcode);
    std::string dir;
    double esum = 0.;
    for (std::string line; std::getline(in, line);) {
        if (const size_t at = line.find("NOZZLE_CHANGE_START"); at != std::string::npos) {
            dir  = line.substr(at + std::string("NOZZLE_CHANGE_START").size() + 1);
            esum = 0.;
        } else if (line.find("NOZZLE_CHANGE_END") != std::string::npos) {
            sums[dir].push_back(esum);
            dir.clear();
        } else if (!dir.empty() && line.rfind("G1 ", 0) == 0) {
            const size_t e = line.find(" E");
            if (e != std::string::npos && line[e + 2] != '-')
                esum += std::stod(line.substr(e + 2));
        }
    }
    return sums;
}

// Identical filaments ram the same length in both directions. Medians skip the first layer's
// flow-ratio outlier.
TEST_CASE("Nozzle change ramming is symmetric for identical filaments", "[MultiFilament]")
{
    TriangleMesh a = cube(20);
    a.translate(80, 80, 0);
    TriangleMesh b = cube(20);
    b.translate(110, 80, 0);
    std::vector<TriangleMesh> meshes;
    meshes.push_back(std::move(a));
    meshes.push_back(std::move(b));
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides =
        { { { "extruder", 1 } }, { { "extruder", 2 } } };
    Print print;
    Model model;
    init_print(std::move(meshes), print, model, short_change_length_config(), &overrides, /*arrange=*/false);
    const std::string gcode = Slic3r::Test::gcode(print);
    REQUIRE(gcode.find("; WIPE_TOWER_START") != std::string::npos);
    auto sums = nozzle_change_e_sums(gcode);
    REQUIRE(sums.size() == 2);
    std::vector<double> medians;
    for (auto& [dir, e] : sums) {
        INFO("direction " << dir);
        REQUIRE_FALSE(e.empty());
        std::sort(e.begin(), e.end());
        medians.push_back(e[e.size() / 2]);
        CHECK(medians.back() > 0.);
    }
    CHECK_THAT(medians[0], Catch::Matchers::WithinRel(medians[1], 0.01));
}

// Regression for #14753: emit M104 after T0 in single-extruder MM to override firmware/CFS reset.
TEST_CASE("Single-extruder MM emits M104 after T0 toolchange", "[MultiFilament]")
{
    const int expected_temp = 240;
    const std::string gcode = slice({ cube(20) },
        multifilament_config(2, {
            { "nozzle_temperature",               std::to_string(expected_temp) + "," + std::to_string(expected_temp) },
            { "nozzle_temperature_initial_layer", std::to_string(expected_temp) + "," + std::to_string(expected_temp) },
            { "machine_start_gcode",              "" },
            { "enable_prime_tower",               "0" },
        }));

    bool found_t0 = false;
    std::string first_cmd_after_t0;
    int first_temp_after_t0 = -1;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader& self, const GCodeReader::GCodeLine& line) {
        const std::string cmd(line.cmd());
        if (cmd.empty())
            return;
        if (!found_t0) {
            if (cmd == "T0")
                found_t0 = true;
        } else {
            first_cmd_after_t0 = cmd;
            float s_val = 0;
            if (line.has_value('S', s_val))
                first_temp_after_t0 = int(s_val);
            self.quit_parsing();
        }
    });

    REQUIRE(found_t0);
    REQUIRE(first_cmd_after_t0 == "M104");
    REQUIRE(first_temp_after_t0 == expected_temp);
}

// Single-filament prints must not get an M104 after start G-code when no T command was written.
TEST_CASE("Single-filament print does not emit M104 after start G-code", "[MultiFilament]")
{
    const std::string gcode = slice({ cube(20) },
        multifilament_config(1, {
            { "machine_start_gcode", "; START_GCODE_END\n" },
            { "enable_prime_tower",  "0" },
        }));

    const size_t start_pos = gcode.find("; START_GCODE_END");
    REQUIRE(start_pos != std::string::npos);
    const size_t layer_pos = gcode.find(";LAYER_CHANGE", start_pos);
    REQUIRE(layer_pos != std::string::npos);

    const std::string between = gcode.substr(start_pos, layer_pos - start_pos);
    CHECK(between.find("M104") == std::string::npos);
    CHECK(between.find("M109") == std::string::npos);
    CHECK(between.find("T0") == std::string::npos);
}

// A custom M104 in filament start G-code must be preserved after T0 and the slicer's default M104.
TEST_CASE("Custom M104 in filament start G-code wins on a T0-only print", "[MultiFilament]")
{
    const int slicer_temp = 240;
    const int custom_temp = 255;
    const std::string gcode = slice({ cube(20) },
        multifilament_config(2, {
            { "nozzle_temperature",               std::to_string(slicer_temp) + "," + std::to_string(slicer_temp) },
            { "nozzle_temperature_initial_layer", std::to_string(slicer_temp) + "," + std::to_string(slicer_temp) },
            { "filament_start_gcode",             std::string("M104 S") + std::to_string(custom_temp) + "\n" },
            { "machine_start_gcode",              "" },
            { "enable_prime_tower",               "0" },
        }));

    bool found_t0 = false;
    std::vector<int> temps_after_t0;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader& self, const GCodeReader::GCodeLine& line) {
        const std::string cmd(line.cmd());
        if (cmd == ";LAYER_CHANGE" || line.comment() == "LAYER_CHANGE") {
            if (found_t0)
                self.quit_parsing();
            return;
        }
        if (!found_t0) {
            if (cmd == "T0")
                found_t0 = true;
        } else if (cmd == "M104" || cmd == "M109") {
            float s_val = 0;
            if (line.has_value('S', s_val))
                temps_after_t0.push_back(int(s_val));
        }
    });

    REQUIRE(found_t0);
    REQUIRE(temps_after_t0.size() >= 2);
    CHECK(temps_after_t0.front() == slicer_temp);
    CHECK(temps_after_t0.back() == custom_temp);
}

// Two filaments on a two-nozzle Marlin printer that emits its machine limits, with the second
// filament printing the infill so that its nozzle is used.
static DynamicPrintConfig two_nozzle_map_config(const std::string &filament_map, const std::string &physical_extruder_map = "0")
{
    DynamicPrintConfig config = multifilament_config(2, {
        { "gcode_flavor",                   "marlin2" },
        { "emit_machine_limits_to_gcode",   1 },
        { "single_extruder_multi_material", 0 },
        { "nozzle_diameter",                "0.4,0.4" },
        { "extruder_printable_height",      "0,0" },
        { "printer_extruder_id",            "1,2" },
        { "printer_extruder_variant",       "Direct Drive Standard,Direct Drive Standard" },
        { "filament_map_mode",              "Manual" },
        { "filament_map",                   filament_map },
        { "physical_extruder_map",          physical_extruder_map },
        { "sparse_infill_filament_id",      2 },
        { "enable_prime_tower",             0 },
        { "skirt_loops",                    0 },
        { "brim_type",                      "no_brim" },
        // the nozzles sit at different offsets, so the body shows which nozzle printed
        { "extruder_offset",                "0x0,10x5" },
    });
    size_flush_to_nozzles(config);
    // one value per nozzle and, for the paired keys, per silent/normal column
    for (const char *key : { "machine_max_acceleration_x", "machine_max_acceleration_y", "machine_max_acceleration_z",
                             "machine_max_acceleration_e", "machine_max_acceleration_extruding", "machine_max_acceleration_retracting",
                             "machine_max_acceleration_travel", "machine_max_speed_x", "machine_max_speed_y", "machine_max_speed_z",
                             "machine_max_speed_e", "machine_max_jerk_x", "machine_max_jerk_y", "machine_max_jerk_z",
                             "machine_max_jerk_e", "machine_max_junction_deviation" })
        config.set_key_value(key, new ConfigOptionFloats({ 500, 0, 1000, 0 }));
    return config;
}

// The G-code without the timestamp line and the config block, which echo the config under test.
static std::string gcode_body(const std::string &gcode)
{
    std::string body;
    bool        in_config = false;
    std::istringstream in(gcode);
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("; CONFIG_BLOCK_START", 0) == 0)
            in_config = true;
        if (! in_config && line.rfind("; generated by", 0) != 0)
            body += line + "\n";
        if (line.rfind("; CONFIG_BLOCK_END", 0) == 0)
            in_config = false;
    }
    return body;
}

// A filament_map entry the printer has no nozzle for prints on the first nozzle.
TEST_CASE("A filament_map entry outside the nozzle range prints that filament on the first nozzle", "[MultiFilament]")
{
    const std::string nozzle1 = gcode_body(slice({ cube(20) }, two_nozzle_map_config("1,1")));
    const std::string nozzle2 = gcode_body(slice({ cube(20) }, two_nozzle_map_config("1,2")));
    REQUIRE(nozzle1.find("M201 ") != std::string::npos);
    // the nozzles are distinguishable in the body
    REQUIRE(nozzle1 != nozzle2);

    const std::string bad_value = GENERATE(as<std::string>(), "0", "3", "-1", "100");
    DYNAMIC_SECTION("filament 2 mapped to nozzle " << bad_value) {
        const std::string body = gcode_body(slice({ cube(20) }, two_nozzle_map_config("1," + bad_value)));
        CHECK(body == nozzle1);
        CHECK(body != nozzle2);
    }
}

// In-range maps are left as they are.
TEST_CASE("A filament_map within the nozzle range is not changed", "[MultiFilament]")
{
    DynamicPrintConfig config = two_nozzle_map_config("1,2");
    Print              print;
    init_and_process_print({ cube(20) }, print, config);
    CHECK(print.config().filament_map.values == std::vector<int>({ 1, 2 }));
}

TEST_CASE("Filament maps longer than the filament list are cut to the filament count", "[MultiFilament]")
{
    DynamicPrintConfig config = two_nozzle_map_config("1,2,1,1");
    config.set_key_value("filament_volume_map", new ConfigOptionInts({ 0, 0, 0, 0 }));
    config.set_key_value("filament_nozzle_map", new ConfigOptionInts({ 0, 1, 0, 0 }));
    Print print;
    init_and_process_print({ cube(20) }, print, config);
    CHECK(print.config().filament_map.values == std::vector<int>({ 1, 2 }));
    CHECK(print.config().filament_volume_map.values.size() == 2);
    CHECK(print.config().filament_nozzle_map.values.size() == 2);
    CHECK(gcode_body(slice({ cube(20) }, config)) == gcode_body(slice({ cube(20) }, two_nozzle_map_config("1,2"))));
}

// The map value is a firmware tool number, so a value outside the nozzle range must not index the
// per-nozzle first-filament table.
TEST_CASE("A physical_extruder_map entry outside the nozzle range still exports", "[MultiFilament]")
{
    const std::string map = GENERATE(as<std::string>(), "0,-1", "0,2", "0,100", "-1,0");
    DYNAMIC_SECTION("physical_extruder_map " << map) {
        const std::string gcode = slice({ cube(20) }, two_nozzle_map_config("1,2", map));
        CHECK(gcode.find("; CONFIG_BLOCK_END") != std::string::npos);
        CHECK(gcode.find("; EXECUTABLE_BLOCK_END") != std::string::npos);
    }
}

// ---------------------------------------------------------------------------
// Filament-slot / tool-count warning
// ---------------------------------------------------------------------------
namespace {

DynamicPrintConfig slot_tool_warning_config(size_t tools, size_t filaments, bool semm = false)
{
    std::string nozzle_diameters, extruder_ids, extruder_variants, printable_heights;
    for (size_t i = 0; i < tools; ++i) {
        const std::string sep = i ? "," : "";
        nozzle_diameters  += sep + "0.4";
        extruder_ids      += sep + std::to_string(i + 1);
        extruder_variants += sep + "Direct Drive Standard";
        printable_heights += sep + "0";
    }
    DynamicPrintConfig config = multifilament_config(unsigned(filaments), {
        { "single_extruder_multi_material", semm ? "1" : "0" },
        { "enable_prime_tower",             "0" },
        { "layer_change_gcode",             "G92 E0\n" },
    });
    config.set_deserialize_strict("nozzle_diameter", nozzle_diameters);
    config.set_deserialize_strict("printer_extruder_id", extruder_ids);
    config.set_deserialize_strict("printer_extruder_variant", extruder_variants);
    config.set_deserialize_strict("extruder_printable_height", printable_heights);
    size_flush_to_nozzles(config);
    return config;
}

std::vector<std::vector<ConfigBase::SetDeserializeItem>> slot_tool_overrides(std::initializer_list<int> extruders)
{
    std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides;
    for (int extruder : extruders)
        overrides.push_back({ ConfigBase::SetDeserializeItem(std::string("extruder"), std::to_string(extruder)) });
    return overrides;
}

void add_slot_tool_custom_change(Model &model, CustomGCode::Mode mode, int extruder)
{
    CustomGCode::Info info;
    info.mode = mode;
    CustomGCode::Item item;
    item.print_z  = 1.0;
    item.type     = CustomGCode::ToolChange;
    item.extruder = extruder;
    info.gcodes.push_back(item);
    model.plates_custom_gcodes[0] = info;
}

bool has_slot_tool_warning(const std::vector<StringObjectException> &warnings, const std::string &slot)
{
    for (const StringObjectException &warning : warnings) {
        if (warning.string.find("configured tool count") == std::string::npos)
            continue;
        if (warning.string.find("(used: " + slot + ";") != std::string::npos ||
            warning.string.find(" " + slot + ";") != std::string::npos)
            return true;
    }
    return false;
}

} // namespace

TEST_CASE("Only Bambu's two-extruder printers regroup filaments per layer", "[MultiFilament]")
{
    // Two extruders with the per-layer map turned on, as a 3MF or the smart filament checkbox sets it.
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/2);
    config.set_key_value("enable_filament_dynamic_map", new ConfigOptionBool(true));
    config.set_deserialize_strict("filament_map_mode", "Auto For Flush");
    const bool bambu = GENERATE(true, false);
    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    print.set_machine(Machine::from_bambu_flag(bambu));

    CHECK(print.is_dynamic_group_reorder() == bambu);
}

TEST_CASE("A printer agent's report reaches the topology on the next apply", "[MultiFilament]")
{
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/2);
    config.set_deserialize_strict("extruder_ams_count", "4#1;");
    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    CHECK(print.topology()->own_lanes(0) == 4);
    CHECK_FALSE(print.takes_filament_mapping());

    // One four-lane unit on the second tool, from a printer that takes a filament_mapping.
    ReportedCapabilities reported;
    reported.material_units.push_back({4, {1}, {}});
    reported.takes_filament_mapping = true;
    print.set_reported_capabilities(reported);
    CHECK_FALSE(print.takes_filament_mapping());
    print.apply(model, print.full_print_config());
    CHECK(print.topology()->own_lanes(0) == 0);
    CHECK(print.topology()->own_lanes(1) == 4);
    CHECK(print.takes_filament_mapping());
    CHECK(print.filament_map_assigns_tools());

    // Without a report the printer is described from its settings again.
    print.set_reported_capabilities(std::nullopt);
    print.apply(model, print.full_print_config());
    CHECK(print.topology()->own_lanes(0) == 4);
    CHECK_FALSE(print.filament_map_assigns_tools());
}

TEST_CASE("A report that changes who assigns the tools slices the objects again", "[MultiFilament]")
{
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/2);
    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    print.process();
    REQUIRE(print.objects().front()->is_step_done(posPerimeters));

    // New units on a printer that takes no map change only the grouping.
    ReportedCapabilities reported;
    reported.material_units.push_back({4, {1}, {}});
    print.set_reported_capabilities(reported);
    print.apply(model, print.full_print_config());
    CHECK(print.objects().front()->is_step_done(posPerimeters));

    // Taking a map changes which nozzle prints each filament.
    reported.takes_filament_mapping = true;
    print.set_reported_capabilities(reported);
    print.apply(model, print.full_print_config());
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
}

TEST_CASE("lane_feeds makes a toolchanger follow filament_map and flush per toolhead, and slices the objects again", "[MultiFilament]")
{
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/4, /*filaments=*/5);
    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    print.process();
    CHECK_FALSE(print.filament_map_assigns_tools());
    CHECK_FALSE(print.flushes_per_toolhead());

    DynamicPrintConfig wired = print.full_print_config();
    wired.set_deserialize_strict("lane_feeds", "1,1,2,3,4");
    print.apply(model, wired);
    CHECK(print.filament_map_assigns_tools());
    CHECK(print.flushes_per_toolhead());
    CHECK(print.topology()->own_lanes(0) == 2);
    // The lanes pick the tools, and nothing reports that the printer takes a filament_mapping.
    CHECK_FALSE(print.takes_filament_mapping());
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));

    // Without the setting the lanes no longer pick the tools.
    wired.set_deserialize_strict("lane_feeds", "");
    print.apply(model, wired);
    CHECK_FALSE(print.takes_filament_mapping());
    CHECK_FALSE(print.filament_map_assigns_tools());
    CHECK_FALSE(print.flushes_per_toolhead());
}

TEST_CASE("A printer change that changes who assigns the tools slices the objects again", "[MultiFilament]")
{
    // The same two tools with and without Bambu's identity, so no setting differs.
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/2);
    Print print;
    Model model;
    print.set_machine(Machine::from_bambu_flag(true));
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    print.process();
    REQUIRE(print.filament_map_assigns_tools());

    print.apply(model, print.full_print_config());
    CHECK(print.objects().front()->is_step_done(posPerimeters));

    print.set_machine(Machine::from_bambu_flag(false));
    print.apply(model, print.full_print_config());
    CHECK_FALSE(print.filament_map_assigns_tools());
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));

    print.process();
    print.set_machine(Machine::from_bambu_flag(true));
    print.apply(model, print.full_print_config());
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
}

TEST_CASE("An apply keeps a loaded G-code file when no object was sliced", "[MultiFilament]")
{
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/2);
    Print print;
    Model model;
    print.set_machine(Machine::from_bambu_flag(true));
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    // The first apply() of the print's own config changes some of its options, which invalidates the export.
    print.apply(model, print.full_print_config());
    print.set_gcode_file_ready();
    REQUIRE(print.filament_map_assigns_tools());

    print.apply(model, print.full_print_config());
    CHECK(print.is_step_done(psGCodeExport));
}

TEST_CASE("The objects' positions lift the diameter limit only when that leaves a tool", "[MultiFilament]")
{
    // The filament starts on the 0.4 tool; the second tool has a 0.6 nozzle.
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/1);
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.6");
    config.set_deserialize_strict("filament_map", "1");
    config.set_deserialize_strict("filament_map_mode", "Auto For Flush");
    Print print;
    Model model;
    print.set_machine(Machine::from_bambu_flag(true));
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    REQUIRE(print.filament_map_assigns_tools());

    // The tools the objects' positions bar the filament from, and whether it may go to the 0.6 tool.
    const auto [first_tool_barred, second_tool_barred, may_use_second] = GENERATE(table<bool, bool, bool>({
        {false, false, false}, {true, false, true}, {true, true, false}}));
    std::vector<std::set<int>> geometric(2);
    if (first_tool_barred)
        geometric[0].insert(0);
    if (second_tool_barred)
        geometric[1].insert(0);
    print.set_geometric_unprintable_filaments(geometric);
    CHECK(print.get_physical_unprintable_filaments({0})[1].count(0) == (may_use_second ? 0u : 1u));
}

namespace {
// Slices a one-tool print once, so a later apply shows which steps a change takes back.
void process_settled(Print &print, Model &model, const DynamicPrintConfig &config)
{
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    print.apply(model, print.full_print_config());
    print.process();
}
} // namespace

TEST_CASE("A change of the rack's keys slices the grouping again", "[MultiFilament]")
{
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/1, /*filaments=*/2);
    config.set_deserialize_strict("handle_hotend_as_extruder", "1");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    Print print;
    Model model;
    process_settled(print, model, config);
    REQUIRE(print.is_step_done(psWipeTower));

    // The same config changes nothing.
    print.apply(model, print.full_print_config());
    CHECK(print.is_step_done(psWipeTower));

    DynamicPrintConfig two_nozzles = print.full_print_config();
    two_nozzles.set_deserialize_strict("extruder_nozzle_count", "2");
    two_nozzles.set_deserialize_strict("extruder_nozzle_volume_type", "Standard,High Flow");
    two_nozzles.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.6");
    two_nozzles.set_deserialize_strict("extruder_nozzle_slot", "0,3");
    print.apply(model, two_nozzles);
    std::vector<int> installed;
    for (const MachineTopology::Nozzle &nozzle : print.topology()->nozzles)
        if (nozzle.installed)
            installed.push_back(nozzle.addr_id);
    CHECK(installed == std::vector<int>{0, 3});
    CHECK_FALSE(print.is_step_done(psWipeTower));
}

TEST_CASE("A change of lane_feeds changes the topology and slices the grouping again", "[MultiFilament]")
{
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/2);
    config.set_deserialize_strict("lane_feeds", "1,2");
    Print print;
    Model model;
    process_settled(print, model, config);
    REQUIRE(print.is_step_done(psWipeTower));
    CHECK(print.topology()->own_lanes(0) == 1);
    const MachineTopology earlier = *print.topology();

    // The same config changes nothing.
    print.apply(model, print.full_print_config());
    CHECK(*print.topology() == earlier);
    CHECK(print.is_step_done(psWipeTower));

    DynamicPrintConfig changed = print.full_print_config();
    changed.set_deserialize_strict("lane_feeds", "1,1");
    print.apply(model, changed);
    CHECK(print.topology()->own_lanes(0) == 2);
    CHECK(print.topology()->own_lanes(1) == 0);
    CHECK_FALSE(print.is_step_done(psWipeTower));
    CHECK(print.objects().front()->is_step_done(posSlice));
}

TEST_CASE("Print::validate stops on a lane_feeds the topology cannot read", "[MultiFilament]")
{
    // Validates a printer of the given tool count whose extruder_max_nozzle_count is max_nozzles.
    const auto validate_error = [](size_t tools, bool semm, const char *max_nozzles, const char *lane_feeds, bool reports = false) {
        DynamicPrintConfig config = slot_tool_warning_config(tools, /*filaments=*/tools, semm);
        config.set_deserialize_strict("extruder_max_nozzle_count", max_nozzles);
        config.set_deserialize_strict("lane_feeds", lane_feeds);
        Print print;
        Model model;
        if (reports)
            print.set_reported_capabilities(ReportedCapabilities{});
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
        return print.validate();
    };

    SECTION("a malformed list on two tools is reported") {
        const char *text = GENERATE("1,x", "1,3", "0,1", "1,,2");
        CAPTURE(text);
        const StringObjectException err = validate_error(2, false, "1,1", text);
        CHECK_FALSE(err.string.empty());
        CHECK(err.opt_key == "lane_feeds");
    }

    SECTION("a position on a toolhead that holds one nozzle is reported") {
        const char *text = GENERATE("1:2", "1:1,2:1", "1,2:1");
        CAPTURE(text);
        const StringObjectException err = validate_error(2, false, "1,1", text);
        CHECK_FALSE(err.string.empty());
        CHECK(err.opt_key == "lane_feeds");
    }

    SECTION("a list the topology reads is not an error") {
        const StringObjectException err = validate_error(2, false, "1,1", "1,2");
        INFO(err.string);
        CHECK(err.string.empty());
    }

    SECTION("a rack takes positions up to its nozzle count") {
        CHECK(validate_error(1, false, "9", "1:1,1:9").string.empty());
        const StringObjectException err = validate_error(1, false, "9", "1:10");
        CHECK_FALSE(err.string.empty());
        CHECK(err.opt_key == "lane_feeds");
    }

    SECTION("a rack reports a malformed list under single extruder multi-material too") {
        const StringObjectException err = validate_error(1, true, "9", "1:10");
        CHECK_FALSE(err.string.empty());
        CHECK(err.opt_key == "lane_feeds");
    }

    SECTION("a list that applies to no printer is not read") {
        const auto [tools, semm, max_nozzles, text] = GENERATE(table<size_t, bool, const char *, const char *>({
            {2, true, "1,1", "1,x"},      // single extruder multi-material
            {2, true, "1,1", "1:1,2:x"},  // single extruder multi-material, with a position
            {1, false, "1", "x"},         // one tool and no rack
            {1, false, "1", "1:x"},       // one tool and no rack, with a position
            {2, false, "1,1", "   "},     // blank
        }));
        CAPTURE(tools, semm, max_nozzles, text);
        const StringObjectException err = validate_error(tools, semm, max_nozzles, text);
        INFO(err.string);
        CHECK(err.string.empty());
    }

    SECTION("validate reads a list when the topology does") {
        // A list that parses, the same list with a bad entry, and whether the printer reads lane_feeds.
        const auto [tools, semm, max_nozzles, good, bad, read] = GENERATE(table<size_t, bool, const char *, const char *, const char *, bool>({
            {2, true, "1,6", "1,2", "1,3", true},
            {1, false, "9", "1:1", "1:x", true},
            {1, false, "9", "1,1", "1,x", true},
            {2, true, "1,1", "1,2", "1,3", false},
            {1, false, "1", "1", "x", false},
        }));
        CAPTURE(tools, semm, max_nozzles);
        DynamicPrintConfig config = slot_tool_warning_config(tools, /*filaments=*/tools, semm);
        config.set_deserialize_strict("extruder_max_nozzle_count", max_nozzles);
        config.set_deserialize_strict("lane_feeds", good);
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
        CHECK(print.topology()->material_units.empty() == !read);
        CHECK(validate_error(tools, semm, max_nozzles, bad).string.empty() == !read);
    }

    SECTION("a list is not read when the printer reports its units") {
        const StringObjectException err = validate_error(2, false, "1,1", "1,x", /*reports=*/true);
        INFO(err.string);
        CHECK(err.string.empty());
    }
}

TEST_CASE("A change of the profile's per-slot defaults or of ams_nozzle_idx slices the grouping again", "[MultiFilament]")
{
    const auto [key, before, after] = GENERATE(table<const char *, const char *, const char *>({
        {"default_nozzle_volume_type", "Standard", "High Flow"},
        {"ams_nozzle_idx", "0", "2"},
    }));
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/1, /*filaments=*/2);
    config.set_deserialize_strict(key, before);
    Print print;
    Model model;
    process_settled(print, model, config);
    REQUIRE(print.is_step_done(psWipeTower));

    config = print.full_print_config();
    config.set_deserialize_strict(key, after);
    print.apply(model, config);
    CHECK_FALSE(print.is_step_done(psWipeTower));
}

TEST_CASE("A printer that reports nozzles has them in its topology", "[MultiFilament]")
{
    Print print;
    Model model;
    process_settled(print, model, slot_tool_warning_config(/*tools=*/1, /*filaments=*/2));
    REQUIRE(print.is_step_done(psWipeTower));

    MachineTopology::Nozzle nozzle;
    nozzle.diameter  = 0.6;
    nozzle.flow_type = nvtHighFlow;
    ReportedCapabilities reported;
    reported.nozzles = {nozzle};
    print.set_reported_capabilities(reported);
    print.apply(model, print.full_print_config());
    CHECK(print.topology()->nozzles == reported.nozzles);
    CHECK_FALSE(print.is_step_done(psWipeTower));

    // A report that differs only in its nozzles is a change.
    print.process();
    REQUIRE(print.is_step_done(psWipeTower));
    reported.nozzles[0].installed = false;
    print.set_reported_capabilities(reported);
    print.apply(model, print.full_print_config());
    CHECK_FALSE(print.is_step_done(psWipeTower));
}

TEST_CASE("A tool whose own flow type has no counts is still compared on its own diameter", "[MultiFilament]")
{
    // Synced counts hold only Standard nozzles, so the High Flow second tool lists none and keeps its 0.6 nozzle.
    DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/1);
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.6");
    config.set_deserialize_strict("extruder_max_nozzle_count", "1,6");
    config.set_deserialize_strict("nozzle_volume_type", "Standard,High Flow");
    config.set_deserialize_strict("extruder_nozzle_stats", ";Standard#4");
    config.set_deserialize_strict("filament_map_mode", "Auto For Flush");
    // The tool the filament starts on, and the other tool it is barred from by its diameter.
    const auto [filament_map, barred_tool] = GENERATE(table<const char *, int>({{"2", 0}, {"1", 1}}));
    config.set_deserialize_strict("filament_map", filament_map);
    Print print;
    Model model;
    print.set_machine(Machine::from_bambu_flag(true));
    init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config);
    REQUIRE(print.filament_map_assigns_tools());

    const std::vector<std::set<int>> unprintable = print.get_physical_unprintable_filaments({0});
    CHECK(unprintable[size_t(barred_tool)].count(0) == 1);
    CHECK(unprintable[size_t(1 - barred_tool)].count(0) == 0);
}

TEST_CASE("Print::validate warns when used filament slots exceed the configured tool count", "[MultiFilament]")
{
    SECTION("an assigned slot past the tool count warns") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/3);
        auto overrides = slot_tool_overrides({ 3 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        CHECK(err.string.empty());
        CHECK(has_slot_tool_warning(warnings, "3"));
    }

    SECTION("a single-tool printer warns for a second assigned slot") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/1, /*filaments=*/2);
        auto overrides = slot_tool_overrides({ 2 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        CHECK(err.string.empty());
        CHECK(has_slot_tool_warning(warnings, "2"));
    }

    SECTION("single-tool multi-material does not warn") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/1, /*filaments=*/2, /*semm=*/true);
        auto overrides = slot_tool_overrides({ 2 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        CHECK(err.string.empty());
        CHECK_FALSE(has_slot_tool_warning(warnings, "2"));
    }

    SECTION("single-extruder multi-material does not warn") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/3, /*semm=*/true);
        auto overrides = slot_tool_overrides({ 3 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        CHECK(err.string.empty());
        CHECK_FALSE(has_slot_tool_warning(warnings, "3"));
    }

    SECTION("Bambu Lab does not warn") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/3);
        auto overrides = slot_tool_overrides({ 3 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);
        print.set_machine(Machine::from_bambu_flag(true));

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        CHECK(err.string.empty());
        CHECK_FALSE(has_slot_tool_warning(warnings, "3"));
    }

    SECTION("a single extruder with a nozzle rack does not warn") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/1, /*filaments=*/2);
        config.set_deserialize_strict("extruder_max_nozzle_count", "6");
        auto overrides = slot_tool_overrides({ 2 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        CHECK(err.string.empty());
        CHECK_FALSE(has_slot_tool_warning(warnings, "2"));
    }

    SECTION("a mixed slot is expanded to its physical components") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/3);
        config.set_deserialize_strict({
            { "filament_is_mixed",         "0,0,1" },
            { "filament_mixed_components", ";;1,2" },
        });
        auto overrides = slot_tool_overrides({ 3 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        CHECK(err.string.empty());
        CHECK_FALSE(has_slot_tool_warning(warnings, "3"));
    }

    SECTION("an applicable plate tool change is included") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/4);
        auto overrides = slot_tool_overrides({ 1 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);
        add_slot_tool_custom_change(model, CustomGCode::MultiAsSingle, 4);
        print.apply(model, config);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        CHECK(err.string.empty());
        CHECK(has_slot_tool_warning(warnings, "4"));
    }

    SECTION("an ignored plate tool change is excluded") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/4);
        auto overrides = slot_tool_overrides({ 1 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20) }, print, model, config, &overrides);
        add_slot_tool_custom_change(model, CustomGCode::SingleExtruder, 4);
        print.apply(model, config);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        CHECK(err.string.empty());
        CHECK_FALSE(has_slot_tool_warning(warnings, "4"));
    }

    SECTION("the wipe tower filament is included") {
        DynamicPrintConfig config = slot_tool_warning_config(/*tools=*/2, /*filaments=*/3);
        config.set_deserialize_strict({
            { "enable_prime_tower",  "1" },
            { "wipe_tower_filament", "3" },
            { "wipe_tower_x",        "150" },
            { "wipe_tower_y",        "20" },
        });
        auto overrides = slot_tool_overrides({ 1, 2 });
        Print print;
        Model model;
        init_print(std::vector<TriangleMesh>{ cube(20), cube(20) }, print, model, config, &overrides);

        std::vector<StringObjectException> warnings;
        const StringObjectException err = print.validate(&warnings);
        INFO(err.string);
        CHECK(err.string.empty());
        CHECK(has_slot_tool_warning(warnings, "3"));
    }
}

// Peak volumetric flow in mm3/s of each tool's straight wall moves over 1 mm (needs gcode_comments).
static std::map<int, double> max_wall_volumetric_flow(const std::string& gcode, const DynamicPrintConfig& config)
{
    const auto*           diameters = config.option<ConfigOptionFloats>("filament_diameter");
    REQUIRE(diameters != nullptr);
    std::map<int, double> peak_flow;
    int                   tool = 0;
    bool                  wall = false;
    GCodeReader           reader;
    reader.apply_config(config); // dist_E() needs the E mode the G-code was written in
    reader.parse_buffer(gcode, [&](GCodeReader& self, const GCodeReader::GCodeLine& line) {
        const std::string cmd(line.cmd());
        if (cmd.size() >= 2 && cmd[0] == 'T' && std::isdigit((unsigned char) cmd[1])) {
            const int selected = std::stoi(cmd.substr(1));
            // A tool number at or above the filament count is a marker (Bambu's T255, T1000), not a tool.
            if (selected < (int) diameters->size()) {
                tool = selected;
                wall = false; // the marker before a tool change belongs to the old tool
            }
            return;
        }
        const std::string_view comment = line.comment();
        if (comment.find("LAYER_CHANGE") != std::string_view::npos || comment.find("CHANGE_LAYER") != std::string_view::npos)
            wall = false; // the marker before a layer change belongs to the old layer
        if (comment.find("FEATURE:") != std::string_view::npos || comment.find("TYPE:") != std::string_view::npos)
            wall = comment.find("Outer wall") != std::string_view::npos || comment.find("Inner wall") != std::string_view::npos;
        // dist_XY() measures the chord, so only G1 gives a true length. E is written to a few
        // decimals, so a short segment's flow is mostly rounding error.
        if (!wall || !line.cmd_is("G1") || line.dist_E(self) <= 0 || line.dist_XY(self) < 1.0)
            return;
        const double diameter      = diameters->get_at(tool);
        const double filament_area = 0.25 * PI * diameter * diameter;
        const double flow          = line.dist_E(self) * filament_area / line.dist_XY(self) * line.new_F(self) / 60.0;
        peak_flow[tool]            = std::max(peak_flow[tool], flow);
    });
    return peak_flow;
}

TEST_CASE("Each filament's walls keep their own max volumetric speed", "[MultiFilament][Regression]")
{
    // 0.42 mm wide, 0.2 mm tall walls at 200 mm/s demand far more than filament 2's 2 mm3/s cap
    // and less than filament 1's 20.
    DynamicPrintConfig config = multifilament_config(2, {
        { "filament_max_volumetric_speed", "20,2" },
        { "filament_self_index",           "1,2" },
        { "filament_extruder_variant",     "Direct Drive Standard" }, // one column, as a project saved before filament variants has
        { "layer_height",                  "0.2" },
        { "wall_loops",                    2 },
        { "outer_wall_line_width",         "0.42" },
        { "inner_wall_line_width",         "0.42" },
        { "inner_wall_speed",              "200" },
        { "outer_wall_speed",              "200" },
        { "enable_overhang_speed",         0 },
        { "slow_down_for_layer_cooling",   0 },
        { "slow_down_layers",              0 },
        { "skirt_loops",                   0 },
        { "brim_type",                     "no_brim" },
        // custom G-code indexes the per-filament arrays by filament
        { "machine_start_gcode",           "; filament 2 cap {filament_max_volumetric_speed[1]}" },
    });
    // The CLI calls this after merging the project config and before Print applies it.
    ensure_filament_variant_columns(config, 2);

    const std::string gcode = slice_with_object_overrides(
        { make_cube(20., 20., 4.), make_cube(20., 20., 4.) }, config,
        { { { "extruder", 1 } }, { { "extruder", 2 } } });

    const std::map<int, double> peak_flow = max_wall_volumetric_flow(gcode, config);
    REQUIRE(peak_flow.count(0) == 1);
    REQUIRE(peak_flow.count(1) == 1);
    UNSCOPED_INFO("filament 1 walls peak at " << peak_flow.at(0) << " mm3/s, filament 2 at " << peak_flow.at(1) << " mm3/s");

    // Filament 2's 2 mm3/s cap binds, so its walls run at it.
    CHECK_THAT(peak_flow.at(1), Catch::Matchers::WithinRel(2.0, 0.01));
    // Filament 1's 20 mm3/s cap does not bind, so its walls stay near the demanded flow.
    CHECK(peak_flow.at(0) > 10.0);

    // The placeholder parser resolves per-filament columns through the same lookup.
    const std::string tag = "; filament 2 cap ";
    const size_t      at  = gcode.find(tag);
    REQUIRE(at != std::string::npos);
    CHECK_THAT(std::stod(gcode.substr(at + tag.size())), Catch::Matchers::WithinRel(2.0, 0.01));
}

// A single extruder multi-material printer whose firmware purges the flush length it gets on each filament change,
// with or without a prime tower that only primes, orders each layer's filaments by those flush volumes.
TEST_CASE("Filament order follows the flush volumes when the firmware purges", "[MultiFilament]")
{
    const bool prime_tower = GENERATE(false, true);
    CAPTURE(prime_tower);
    // 30 mm3 along the cycle 1 -> 3 -> 2 -> 4 -> 1, 300 mm3 between any other two filaments.
    const std::vector<unsigned int> next_in_cycle = { 2, 3, 1, 0 };
    const double                    cycle_flush   = 30.;
    DynamicPrintConfig config = multifilament_config(4, {
        { "flush_volumes_matrix",           "0,300,30,300,"
                                            "300,0,300,30,"
                                            "300,30,0,300,"
                                            "30,300,300,0" },
        { "flush_multiplier",               "1" },
        { "single_extruder_multi_material", 1 },
        { "purge_in_prime_tower",           0 },
        { "enable_prime_tower",             prime_tower },
        { "wipe_tower_type",                "type2" },
        { "prime_tower_width",              35 },
        { "wipe_tower_x",                   120 },
        { "wipe_tower_y",                   120 },
        { "gcode_flavor",                   "klipper" },
        { "skirt_loops",                    0 },
        { "brim_type",                      "no_brim" },
        { "change_filament_gcode",          "T[next_extruder] PURGE_LENGTH=[flush_length]\n" },
    });
    // One box per filament, so every layer prints all four.
    std::vector<TriangleMesh> boxes;
    for (int box_index = 1; box_index <= 4; ++box_index) {
        TriangleMesh box = make_cube(10., 10., 3.);
        box.translate(20.f * box_index, 20.f, 0.f);
        boxes.push_back(std::move(box));
    }
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides =
        { { { "extruder", 1 } }, { { "extruder", 2 } }, { { "extruder", 3 } }, { { "extruder", 4 } } };
    Print print;
    Model model;
    init_print(std::move(boxes), print, model, config, &overrides, /*arrange=*/false);
    const std::string gcode = Slic3r::Test::gcode(print);
    CHECK((gcode.find("; CP TOOLCHANGE START") != std::string::npos) == prime_tower);

    // Per layer, the filaments loaded and the flush length of each; the first entry holds what precedes the first layer.
    std::vector<std::vector<std::pair<unsigned int, double>>> layer_changes(1);
    const std::regex change_line("T(\\d+) PURGE_LENGTH=(\\S+)");
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);) {
        std::smatch match;
        if (line.rfind(";LAYER_CHANGE", 0) == 0)
            layer_changes.emplace_back();
        else if (std::regex_match(line, match, change_line))
            layer_changes.back().emplace_back(unsigned(std::stoul(match[1].str())), std::stod(match[2].str()));
    }
    REQUIRE(layer_changes.size() > 3);
    REQUIRE_FALSE(layer_changes[1].empty());

    // After the first layer, whose order is chosen separately, each layer loads the other three filaments along the
    // cycle from the one the nozzle holds: 3 changes of 30 mm3, each a flush length of 30 mm3 over the filament area.
    unsigned int held_filament = layer_changes[1].back().first;
    size_t       changes       = 0;
    double       flush_length  = 0.;
    for (size_t layer = 2; layer < layer_changes.size(); ++layer) {
        INFO("layer " << layer);
        std::vector<unsigned int> expected;
        for (unsigned int filament = next_in_cycle[held_filament]; filament != held_filament; filament = next_in_cycle[filament])
            expected.push_back(filament);
        std::vector<unsigned int> loaded;
        for (const auto &[filament, length] : layer_changes[layer]) {
            loaded.push_back(filament);
            flush_length += length;
        }
        CHECK(loaded == expected);
        changes += loaded.size();
        if (!loaded.empty())
            held_filament = loaded.back();
    }
    const double diameter      = config.opt_float("filament_diameter", 0);
    const double filament_area = 0.25 * PI * diameter * diameter;
    CHECK_THAT(flush_length, Catch::Matchers::WithinAbs(changes * cycle_flush / filament_area, 1e-3 * changes));
}

// What a tool prints from its tool change up to the next tool or layer change.
struct ToolChange
{
    int                 tool = 0;
    size_t              layer = 0;
    // The layer already printed something when the tool came in.
    bool                mid_layer = false;
    // Wall extrusions the layer printed before the tool came in.
    size_t              walls_before = 0;
    std::string         first_feature;
    bool                prints_sparse_infill = false;
    // Sparse infill printed before any other feature.
    std::vector<Linef>  primed;

    bool   primes_into_infill() const { return ! primed.empty(); }
    double primed_length() const
    {
        return std::accumulate(primed.begin(), primed.end(), 0., [](double sum, const Linef &line) { return sum + line.length(); });
    }
};

struct ToolChanges
{
    std::vector<ToolChange>         changes;
    // Wall extrusions of each layer.
    std::vector<std::vector<Linef>> walls;
    // XY length of all sparse infill.
    double                          sparse_infill_length = 0.;

    std::vector<ToolChange> mid_layer() const
    {
        std::vector<ToolChange> out;
        std::copy_if(changes.begin(), changes.end(), std::back_inserter(out), [](const ToolChange &change) { return change.mid_layer; });
        return out;
    }
};

static ToolChanges tool_changes(const std::string &gcode)
{
    ToolChanges out;
    std::string feature;
    bool        layer_printed = false, in_change = false, priming = false;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string cmd(line.cmd());
        if (line.comment() == "LAYER_CHANGE") {
            layer_printed = in_change = priming = false;
            out.walls.emplace_back();
        } else if (cmd.size() >= 2 && cmd[0] == 'T' && std::isdigit((unsigned char) cmd[1])) {
            // Tool changes of the start G-code come before the first layer.
            in_change = priming = ! out.walls.empty();
            if (in_change) {
                out.changes.emplace_back();
                out.changes.back().tool      = std::stoi(cmd.substr(1));
                out.changes.back().layer     = out.walls.size() - 1;
                out.changes.back().mid_layer = layer_printed;
                out.changes.back().walls_before = out.walls.back().size();
            }
        } else if (cmd.empty() && line.comment().substr(0, 5) == "TYPE:")
            feature = std::string(line.comment().substr(5));
        // Toolchange purges extrude in place under the previous feature's marker.
        else if (line.extruding(self) && line.dist_XY(self) > 0 && ! out.walls.empty()) {
            layer_printed = true;
            const Linef move(Vec2d(self.x(), self.y()), Vec2d(line.new_X(self), line.new_Y(self)));
            const bool  sparse_infill = feature == "Sparse infill";
            if (sparse_infill)
                out.sparse_infill_length += line.dist_XY(self);
            else if (feature == "Outer wall" || feature == "Inner wall")
                out.walls.back().emplace_back(move);
            if (in_change) {
                ToolChange &change = out.changes.back();
                if (change.first_feature.empty())
                    change.first_feature = feature;
                change.prints_sparse_infill |= sparse_infill;
                priming &= sparse_infill;
                if (priming)
                    change.primed.emplace_back(move);
            }
        }
    });
    return out;
}

using ConfigItems = std::vector<ConfigBase::SetDeserializeItem>;

// For 5mm tall cubes without a prime tower, with `settings` on top.
// 25 layers of 0.2mm with 3 solid ones at each end leave both solid layers and layers with sparse infill.
static DynamicPrintConfig config_without_tower(const ConfigItems &settings, unsigned int filaments = 2)
{
    DynamicPrintConfig config = multifilament_config(filaments, {
        { "enable_prime_tower",       0 },
        { "flush_into_infill",        1 },
        { "flush_into_support",       0 },
        { "layer_height",             0.2 },
        { "sparse_infill_density",    "15%" },
        { "top_shell_layers",         3 },
        { "bottom_shell_layers",      3 },
        { "skirt_loops",              0 },
        { "brim_type",                "no_brim" },
    });
    for (const ConfigBase::SetDeserializeItem &item : settings)
        config.set_deserialize_strict({ item });
    return config;
}

static std::string slice_cubes(Print &print, const DynamicPrintConfig &config, const std::vector<ConfigItems> &cubes, size_t copies = 1)
{
    Model model;
    init_print(std::vector<TriangleMesh>(cubes.size(), make_cube(20., 20., 5.)), print, model, config, &cubes, true, copies);
    return gcode(print);
}

static std::string slice_cubes_without_tower(const ConfigItems &settings, const std::vector<ConfigItems> &cubes, size_t copies = 1)
{
    Print print;
    return slice_cubes(print, config_without_tower(settings), cubes, copies);
}

static ConfigItems all_features_on_filament(const char *filament)
{
    ConfigItems items;
    for (const char *key : REGION_FILAMENT_KEYS)
        items.emplace_back(key, filament);
    return items;
}

static ConfigItems all_features_on_filament_2() { return all_features_on_filament("2"); }

TEST_CASE("Without a prime tower a filament starts on its walls unless priming into infill is on", "[MultiFilament]")
{
    const auto [prime_volume, flush_into_infill] = GENERATE(table<double, bool>({ { 0., false }, { 0., true }, { 5., false } }));
    CAPTURE(prime_volume, flush_into_infill);

    const std::vector<ToolChange> changes = tool_changes(slice_cubes_without_tower(
        { { "prime_into_infill_volume", prime_volume }, { "flush_into_infill", flush_into_infill } }, { {}, all_features_on_filament_2() })).mid_layer();
    REQUIRE(! changes.empty());
    CHECK(std::none_of(changes.begin(), changes.end(), [](const ToolChange &change) { return change.primes_into_infill(); }));
}

TEST_CASE("Priming into infill starts a filament on sparse infill after a mid-layer filament change", "[MultiFilament]")
{
    const std::vector<ToolChange> changes =
        tool_changes(slice_cubes_without_tower({ { "prime_into_infill_volume", 5. } }, { {}, all_features_on_filament_2() })).mid_layer();

    size_t on_layers_with_sparse_infill = 0;
    for (const ToolChange &change : changes) {
        // The solid top and bottom layers have no sparse infill to start on.
        if (! change.prints_sparse_infill)
            continue;
        ++on_layers_with_sparse_infill;
        CHECK(change.first_feature == "Sparse infill");
    }
    CHECK(on_layers_with_sparse_infill > 0);
}

// The second cube prints only its walls with filament 2, so that filament has no infill of its own to start on.
TEST_CASE("Priming into infill starts a filament without infill of its own on the infill of another", "[MultiFilament]")
{
    const std::vector<ConfigItems> cubes = { {}, { { "outer_wall_filament_id", "2" }, { "inner_wall_filament_id", "2" } } };
    const std::set<int> filament_1{ 0 };
    const std::set<int> both_filaments{ 0, 1 };

    CHECK(tools_for_feature(slice_cubes_without_tower({ { "prime_into_infill_volume", 0. } }, cubes), "Sparse infill") == filament_1);

    const std::string gcode = slice_cubes_without_tower({ { "prime_into_infill_volume", 5. } }, cubes);
    CHECK(tools_for_feature(gcode, "Sparse infill") == both_filaments);
    // Only sparse infill is handed over: everything else keeps its filament.
    CHECK(tools_for_feature(gcode, "Outer wall") == both_filaments);
    CHECK(tools_for_feature(gcode, "Internal solid infill") == filament_1);
    CHECK(tools_for_feature(gcode, "Top surface") == filament_1);
    CHECK(tools_for_feature(gcode, "Bottom surface") == filament_1);
}

// Three cubes of filament 1 give the incoming filament 2 three infill islands a layer to choose from.
TEST_CASE("Priming into infill hands over the set volume and leaves the rest of the infill to its own filament", "[MultiFilament]")
{
    const std::vector<ConfigItems> cubes = { {}, {}, {}, all_features_on_filament_2() };
    const auto slice_with_volume = [&cubes](double volume) {
        return tool_changes(slice_cubes_without_tower({ { "prime_into_infill_volume", volume } }, cubes));
    };
    const ToolChanges unprimed = slice_with_volume(0.);
    const ToolChanges single   = slice_with_volume(2.);
    const ToolChanges twice    = slice_with_volume(4.);

    std::vector<ToolChange> single_changes = single.mid_layer();
    std::vector<ToolChange> twice_changes  = twice.mid_layer();
    REQUIRE(single_changes.size() == twice_changes.size());
    size_t primed = 0;
    for (size_t i = 0; i < single_changes.size(); ++i)
        if (single_changes[i].primes_into_infill()) {
            ++primed;
            CHECK_THAT(twice_changes[i].primed_length(), Catch::Matchers::WithinRel(2. * single_changes[i].primed_length(), 0.02));
        }
    CHECK(primed > 0);

    // Nothing of a split island is lost or printed twice.
    CHECK_THAT(twice.sparse_infill_length, Catch::Matchers::WithinRel(unprimed.sparse_infill_length, 0.001));
}

// Closest any infill primed into comes to a wall of its layer.
static double primed_infill_distance_to_walls(const ToolChanges &print)
{
    double distance = std::numeric_limits<double>::max();
    for (const ToolChange &change : print.changes)
        for (const Linef &primed : change.primed)
            for (const Linef &wall : print.walls[change.layer])
                distance = std::min({ distance, line_alg::distance_to(wall, primed.a), line_alg::distance_to(wall, primed.b) });
    return distance;
}

TEST_CASE("Infill primed into keeps the wall gap from the walls", "[MultiFilament]")
{
    const double wall_gap = 2.;
    const std::vector<ConfigItems> cubes = { {}, all_features_on_filament_2() };
    const ToolChanges touching = tool_changes(slice_cubes_without_tower({ { "prime_into_infill_volume", 2. } }, cubes));
    const ToolChanges gapped   = tool_changes(slice_cubes_without_tower(
        { { "prime_into_infill_volume", 2. }, { "prime_into_infill_wall_gap", wall_gap } }, cubes));

    const std::vector<ToolChange> gapped_changes = gapped.mid_layer();
    REQUIRE(std::any_of(gapped_changes.begin(), gapped_changes.end(), [](const ToolChange &change) { return change.primes_into_infill(); }));
    // Infill lines end on the inner wall.
    CHECK(primed_infill_distance_to_walls(touching) < 1.);
    CHECK(primed_infill_distance_to_walls(gapped) > wall_gap);
    // The island's own filament prints the trimmed ends.
    CHECK_THAT(gapped.sparse_infill_length, Catch::Matchers::WithinRel(touching.sparse_infill_length, 0.001));
}

// The infill lines of a corner lie mostly inside a wide gap, and an island can start with them.
TEST_CASE("The wall gap does not reduce the volume primed into infill", "[MultiFilament]")
{
    const std::vector<ConfigItems> cubes = { {}, all_features_on_filament_2() };
    const auto primed_changes = [&cubes](double wall_gap) {
        return tool_changes(slice_cubes_without_tower(
            { { "prime_into_infill_volume", 1. }, { "prime_into_infill_wall_gap", wall_gap } }, cubes)).mid_layer();
    };
    const std::vector<ToolChange> touching = primed_changes(0.);
    const std::vector<ToolChange> gapped   = primed_changes(4.);

    REQUIRE(touching.size() == gapped.size());
    size_t primed = 0;
    for (size_t i = 0; i < touching.size(); ++i)
        if (touching[i].primes_into_infill()) {
            ++primed;
            CHECK_THAT(gapped[i].primed_length(), Catch::Matchers::WithinRel(touching[i].primed_length(), 0.05));
        }
    CHECK(primed > 0);
}

// Only the first cube takes other filaments into its infill, so filaments 2 and 3 share its one island on each layer.
TEST_CASE("Several filament changes of a layer prime into the same infill island", "[MultiFilament]")
{
    const double wall_gap = GENERATE(0., 1.);
    CAPTURE(wall_gap);
    std::vector<ConfigItems> cubes = { {}, all_features_on_filament("2"), all_features_on_filament("3") };
    cubes[1].emplace_back("flush_into_infill", "0");
    cubes[2].emplace_back("flush_into_infill", "0");
    const auto slice_with_volume = [&cubes, wall_gap](double volume) {
        Print print;
        return tool_changes(slice_cubes(print, config_without_tower({ { "prime_into_infill_volume", volume }, { "prime_into_infill_wall_gap", wall_gap },
                                                                      { "toolchange_ordering", "cyclic" } }, 3), cubes));
    };
    const ToolChanges print = slice_with_volume(2.);

    // Changes on the layers with sparse infill, and those of them that prime, by the incoming filament.
    std::map<int, size_t> changes, primed;
    for (const ToolChange &change : print.mid_layer())
        if (change.prints_sparse_infill) {
            ++changes[change.tool];
            primed[change.tool] += change.primes_into_infill();
        }
    for (const int tool : { 1, 2 }) {
        CAPTURE(tool);
        CHECK(changes[tool] > 0);
        CHECK(primed[tool] == changes[tool]);
    }
    CHECK_THAT(print.sparse_infill_length, Catch::Matchers::WithinRel(slice_with_volume(0.).sparse_infill_length, 0.001));
}

// Slicing again only for the priming options must not prime into differently simplified paths than a fresh slicing.
TEST_CASE("Priming into infill does not depend on what was sliced before", "[MultiFilament]")
{
    const std::string arc_fitting = GENERATE(as<std::string>{}, "disabled", "enabled");
    CAPTURE(arc_fitting);
    const std::vector<ConfigItems> cubes = { {}, all_features_on_filament_2() };
    const auto config_with_volume = [&arc_fitting](double volume) {
        return config_without_tower({ { "prime_into_infill_volume", volume }, { "sparse_infill_pattern", "gyroid" }, { "enable_arc_fitting", arc_fitting } });
    };
    const auto moves = [](const std::string &gcode) {
        std::vector<std::string> out;
        std::istringstream lines(gcode);
        for (std::string line; std::getline(lines, line);)
            if (line.rfind("G1 ", 0) == 0 || line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0)
                out.emplace_back(line);
        return out;
    };

    Print fresh;
    const std::vector<std::string> expected = moves(slice_cubes(fresh, config_with_volume(2.), cubes));
    REQUIRE(! expected.empty());

    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>(cubes.size(), make_cube(20., 20., 5.)), print, model, config_with_volume(0.), &cubes);
    CHECK(moves(gcode(print)) != expected);
    // The configuration init_print() applies.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.apply(config_with_volume(2.));
    config.set_key_value("gcode_comments", new ConfigOptionBool(true));
    print.apply(model, config);
    CHECK(moves(gcode(print)) == expected);
}

// The infill of the first cube lies against an inner wall that filament 2 prints only after priming, so its printed
// outer wall does not make it ready. The second cube has all its walls printed and more infill than the set volume.
TEST_CASE("Priming into infill prefers infill whose outer and inner walls are printed", "[MultiFilament]")
{
    const ToolChanges print = tool_changes(slice_cubes_without_tower(
        { { "prime_into_infill_volume", 2. } }, { { { "inner_wall_filament_id", "2" } }, {} }));

    size_t primed_changes = 0;
    for (const ToolChange &change : print.mid_layer()) {
        if (change.tool != 1 || ! change.primes_into_infill())
            continue;
        ++primed_changes;
        const std::vector<Linef> &walls = print.walls[change.layer];
        double distance = std::numeric_limits<double>::max();
        for (size_t i = change.walls_before; i < walls.size(); ++i)
            for (const Linef &primed : change.primed)
                distance = std::min({ distance, line_alg::distance_to(walls[i], primed.a), line_alg::distance_to(walls[i], primed.b) });
        CAPTURE(change.layer);
        // Infill lines end on the inner wall.
        CHECK(distance > 1.);
    }
    CHECK(primed_changes > 0);
}

// A volume larger than an island hands the whole island over, and a wide gap trims most of it away:
// the trimmed part must still be printed, by the island's own filament.
TEST_CASE("Priming into infill with a wall gap prints all the infill of a small island", "[MultiFilament]")
{
    const std::vector<ConfigItems> cubes = { {}, all_features_on_filament_2() };
    const ToolChanges unprimed = tool_changes(slice_cubes_without_tower({ { "prime_into_infill_volume", 0. } }, cubes));
    const ToolChanges gapped   = tool_changes(slice_cubes_without_tower(
        { { "prime_into_infill_volume", 50. }, { "prime_into_infill_wall_gap", 6. } }, cubes));

    const std::vector<ToolChange> changes = gapped.mid_layer();
    CHECK(std::any_of(changes.begin(), changes.end(), [](const ToolChange &change) { return change.primes_into_infill(); }));
    CHECK_THAT(gapped.sparse_infill_length, Catch::Matchers::WithinRel(unprimed.sparse_infill_length, 0.001));
}

// Only the second cube takes other filaments into its infill, and its walls are of filament 2:
// when filament 2 comes in, the only infill it may print still waits for its walls.
TEST_CASE("Priming into infill falls back to infill whose walls are not printed yet", "[MultiFilament]")
{
    const std::vector<ToolChange> changes = tool_changes(slice_cubes_without_tower(
        { { "prime_into_infill_volume", 2. } },
        { { { "flush_into_infill", "0" } }, all_features_on_filament_2() })).changes;

    size_t to_filament_2 = 0, primed = 0;
    for (const ToolChange &change : changes)
        if (change.tool == 1 && change.prints_sparse_infill) {
            ++to_filament_2;
            primed += change.primes_into_infill();
        }
    REQUIRE(to_filament_2 > 0);
    CHECK(primed == to_filament_2);
}

// Each cube prints its outer wall with filament 1 and its inner wall with filament 2, so it changes filament on its own.
TEST_CASE("Priming into infill works when printing by object", "[MultiFilament]")
{
    const ConfigItems cube = { { "outer_wall_filament_id", "1" }, { "inner_wall_filament_id", "2" }, { "sparse_infill_filament_id", "1" } };
    // Different settings make the cube a print object of its own instead of one more copy of the others.
    ConfigItems other_cube = cube;
    other_cube.emplace_back("sparse_infill_density", "20%");

    const auto primed_changes = [](double volume, const std::vector<ConfigItems> &cubes, size_t copies = 1) {
        const ToolChanges print = tool_changes(slice_cubes_without_tower(
            { { "prime_into_infill_volume", volume }, { "print_sequence", "by object" } }, cubes, copies));
        return std::count_if(print.changes.begin(), print.changes.end(), [](const ToolChange &change) { return change.primes_into_infill(); });
    };
    CHECK(primed_changes(0., { cube }) == 0);
    const auto one_cube = primed_changes(2., { cube });
    CHECK(one_cube > 0);
    // Every copy and every object is primed into by its own filament changes.
    CHECK(primed_changes(2., { cube, cube }) == 2 * one_cube);
    CHECK(primed_changes(2., { cube, other_cube }) == 2 * one_cube);
    CHECK(primed_changes(2., { cube }, 2) == 2 * one_cube);
}

static std::string export_warnings(const Print &print)
{
    std::string warnings;
    for (const auto &warning : print.step_state_with_warnings(psGCodeExport).warnings)
        warnings += warning.message;
    return warnings;
}

TEST_CASE("Priming into infill reports the filament changes that found too little infill", "[MultiFilament]")
{
    const double prime_volume = GENERATE(0., 5.);
    const std::string print_sequence = GENERATE(as<std::string>{}, "by layer", "by object");
    CAPTURE(prime_volume, print_sequence);
    // One cube changes filament on its own, so there are changes to report by object too.
    ConfigItems two_filaments = { { "inner_wall_filament_id", "2" } };
    Print print;
    slice_cubes(print, config_without_tower({ { "prime_into_infill_volume", prime_volume }, { "print_sequence", print_sequence } }), { two_filaments });

    // The solid layers have no sparse infill, so some changes always come up short.
    CHECK((export_warnings(print).find("less to prime into than the set volume") != std::string::npos) == (prime_volume > 0.));
}

TEST_CASE("Priming into infill reports that nothing can be primed into", "[MultiFilament]")
{
    const std::string print_sequence = GENERATE(as<std::string>{}, "by layer", "by object");
    const bool        process_flushes = GENERATE(false, true);
    const bool        object_flushes  = GENERATE(false, true);
    CAPTURE(print_sequence, process_flushes, object_flushes);
    // One cube changes filament on its own, so there are changes to report by object too.
    // Its own flush option overrides the one of the process.
    const ConfigItems cube = { { "inner_wall_filament_id", "2" }, { "flush_into_infill", object_flushes ? "1" : "0" } };
    Print print;
    slice_cubes(print, config_without_tower({ { "prime_into_infill_volume", 5. }, { "flush_into_infill", process_flushes },
                                              { "print_sequence", print_sequence } }), { cube });

    const std::string warnings = export_warnings(print);
    CHECK((warnings.find("no filament change found anything to prime into") != std::string::npos) == ! object_flushes);
    // One warning is enough.
    CHECK((warnings.find("less to prime into than the set volume") != std::string::npos) == object_flushes);
}
