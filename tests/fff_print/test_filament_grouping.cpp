#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/FilamentGroup.hpp"
#include "libslic3r/GCode/ToolOrdering.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_helpers.hpp"
#include "test_utils.hpp"

#include <boost/filesystem.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/cstdlib.hpp>

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <fstream>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {

// One multi-material print on one shipped printer profile.
struct GroupingFixture
{
    const char *name;
    const char *vendor;
    const char *printer;
    int         filaments;
    int         objects;
    // Project and plate settings set on top of the resolved presets, as the GUI or a 3MF would.
    std::vector<std::pair<std::string, std::string>> settings;
    // Slots, 0-based, that get the vendor's first TPU preset compatible with the printer.
    std::vector<int> tpu_slots;
    // Whether the printer reports the filaments it has loaded, as a Bambu printer synced to the GUI does.
    bool loaded_filaments = true;
    // The object placed at the bed's left edge, which only an H2D's left extruder can print; -1 for none.
    int left_edge_object = -1;
    // Whether each extruder has one AMS, as the CLI assumes for an auto-mode multi-extruder print.
    bool ams_units = true;
};

const std::vector<GroupingFixture> &grouping_fixtures()
{
    static const std::vector<GroupingFixture> fixtures = {
        {"h2d_flush", "BBL", "Bambu Lab H2D 0.4 nozzle", 6, 8, {{"filament_map_mode", "Auto For Flush"}}},
        {"h2d_switcher", "BBL", "Bambu Lab H2D 0.4 nozzle", 6, 8, {{"filament_map_mode", "Auto For Flush"}, {"has_filament_switcher", "1"}}},
        // A project saved with the switcher, opened where no AMS was synced.
        {"h2d_switcher_no_ams", "BBL", "Bambu Lab H2D 0.4 nozzle", 6, 8, {{"filament_map_mode", "Auto For Flush"}, {"has_filament_switcher", "1"}}, {}, false, -1, false},
        {"h2d_match", "BBL", "Bambu Lab H2D 0.4 nozzle", 6, 8, {{"filament_map_mode", "Auto For Match"}}},
        {"h2d_manual", "BBL", "Bambu Lab H2D 0.4 nozzle", 6, 8, {{"filament_map_mode", "Manual"}, {"filament_map", "1,2,2,1,2,1"}}},
        {"h2d_tpu", "BBL", "Bambu Lab H2D 0.4 nozzle", 5, 6, {{"filament_map_mode", "Auto For Flush"}}, {3}},
        // A set order on layers 6 and 7, printed by object so the first layer starts from it, with a bottom
        // surface filament so that layer prints two filaments.
        {"h2d_sequence", "BBL", "Bambu Lab H2D 0.4 nozzle", 6, 8,
         {{"filament_map_mode", "Auto For Flush"}, {"other_layers_print_sequence_nums", "1"}, {"other_layers_print_sequence", "6,7,6,5,4,3,2,1"},
          {"bottom_surface_filament_id", "2"},
          {"print_sequence", "by object"}, {"extruder_clearance_radius", "1"}, {"extruder_clearance_height_to_rod", "100"},
          {"extruder_clearance_height_to_lid", "100"}}},
        // The first filament may only print on the right extruder and its object only fits the left one, so the
        // grouping keeps the filament's limit and drops the object's.
        {"h2d_conflict", "BBL", "Bambu Lab H2D 0.4 nozzle", 6, 8, {{"filament_map_mode", "Auto For Flush"}, {"filament_printable", "2,3,3,3,3,3"}}, {}, true, 0},
        // Sixteen used filaments on two extruders are too many for the exhaustive search, so k-medoids runs.
        {"h2d_kmedoids", "BBL", "Bambu Lab H2D 0.4 nozzle", 16, 16, {{"filament_map_mode", "Auto For Flush"}}, {}, false},
        {"h2c_flush", "BBL", "Bambu Lab H2C 0.4 nozzle", 6, 8, {{"filament_map_mode", "Auto For Flush"}}},
        {"h2c_match", "BBL", "Bambu Lab H2C 0.4 nozzle", 6, 8, {{"filament_map_mode", "Auto For Match"}}},
        {"h2c_manual", "BBL", "Bambu Lab H2C 0.4 nozzle", 6, 8, {{"filament_map_mode", "Manual"}, {"filament_map", "1,2,2,1,2,2"}}},
        // Eight filaments need every nozzle, the left one and the six in the rack.
        {"h2c_full_rack", "BBL", "Bambu Lab H2C 0.4 nozzle", 8, 8, {{"filament_map_mode", "Auto For Flush"}}, {}, false},
        // The rack holds two standard and two high-flow hotends, as the printer reports them.
        {"h2c_rack_inventory", "BBL", "Bambu Lab H2C 0.4 nozzle", 6, 8,
         {{"filament_map_mode", "Auto For Flush"}, {"nozzle_volume_type", "Standard,Hybrid"}, {"extruder_nozzle_stats", ";Standard#2|High Flow#2"}}},
        {"a2l", "BBL", "Bambu Lab A2L 0.4 nozzle", 4, 6, {}},
        {"x1c_ams", "BBL", "Bambu Lab X1 Carbon 0.4 nozzle", 4, 6, {}},
        // The fifth filament has no head of its own and prints on the master head.
        {"u1", "Snapmaker", "Snapmaker U1 (0.4 nozzle)", 5, 6, {}, {}, false},
        // Moved right, because the XL's process preset turns the tower 90 degrees about its corner.
        {"xl_5t", "Prusa", "Prusa XL 5T 0.4 nozzle", 5, 6, {{"wipe_tower_x", "100"}}, {}, false},
        {"xplorer_idex", "Vivedino", "Xplorer IDEX 0.4 nozzle", 2, 4, {}, {}, false},
        {"mk4s_mmu3", "Prusa", "Prusa MK4S MMU3 0.4 nozzle", 5, 6, {}, {}, false},
    };
    return fixtures;
}

const char *const PALETTE[] = {"#FF0000", "#00AE42", "#0A2CA0", "#FFFFFF", "#000000", "#F4EE2A", "#FF6A13", "#8E9089",
                               "#A03CF7", "#00B1B7", "#E4BD68", "#7D6556", "#F95D73", "#39541A", "#5F6367", "#C0DF16"};

// A deterministic, uneven purge matrix with one block per extruder, laid out as flush_volumes_matrix stores it.
std::vector<double> flush_matrix(int filaments, int extruders)
{
    std::vector<double> matrix;
    for (int e = 0; e < extruders; ++e)
        for (int from = 0; from < filaments; ++from)
            for (int to = 0; to < filaments; ++to)
                matrix.push_back(from == to ? 0. : 100. + 37. * ((from * 7 + to * 3 + e) % 11));
    return matrix;
}

// The vendor's system presets on top of the filament library's, loaded once per vendor from the shipped profiles.
PresetBundle &vendor_bundle(const std::string &vendor)
{
    static std::map<std::string, std::unique_ptr<PresetBundle>> bundles;
    auto                                                        &bundle = bundles[vendor];
    if (!bundle) {
        auto                          loaded = std::make_unique<PresetBundle>();
        const boost::filesystem::path dir(PROFILES_DIR);
        const auto                    errors = loaded->load_vendors({{PresetBundle::ORCA_FILAMENT_LIBRARY, dir}, {vendor, dir}},
                                                                    ForwardCompatibilitySubstitutionRule::EnableSilent, false)
                                .second;
        INFO("load errors: " << errors);
        REQUIRE(errors.empty());
        bundle = std::move(loaded);
    }
    return *bundle;
}

const Preset *find_tpu(PresetBundle &bundle)
{
    for (const Preset &preset : bundle.filaments)
        if (preset.is_system && preset.is_compatible && preset.config.opt_string("filament_type", 0u) == "TPU")
            return &preset;
    return nullptr;
}

// Slices the fixture into print, with what its agent reports when reported is set, and returns the G-code.
std::string slice_fixture(const GroupingFixture &fixture, Print &print, const ReportedCapabilities *reported = nullptr)
{
    PresetBundle &bundle = vendor_bundle(fixture.vendor);
    // Each fixture starts from a new project.
    bundle.project_config.apply_only(FullPrintConfig::defaults(), bundle.project_config.keys());
    REQUIRE(bundle.printers.select_preset_by_name(fixture.printer, true));
    const DynamicPrintConfig &printer = bundle.printers.get_selected_preset().config;
    REQUIRE(bundle.prints.select_preset_by_name(printer.opt_string("default_print_profile"), true));
    bundle.update_compatible(PresetSelectCompatibleType::Never);

    const std::string default_filament = printer.option<ConfigOptionStrings>("default_filament_profile")->get_at(0);
    REQUIRE(bundle.filaments.find_preset(default_filament) != nullptr);
    bundle.filament_presets.assign(1, default_filament);
    REQUIRE(bundle.filaments.select_preset_by_name(default_filament, true));
    bundle.set_num_filaments(fixture.filaments);
    for (int slot : fixture.tpu_slots) {
        const Preset *tpu = find_tpu(bundle);
        REQUIRE(tpu != nullptr);
        bundle.filament_presets[slot] = tpu->name;
    }

    const int extruders = int(printer.option<ConfigOptionFloats>("nozzle_diameter")->values.size());
    std::vector<std::string> colours;
    for (int i = 0; i < fixture.filaments; ++i)
        colours.emplace_back(PALETTE[i % std::size(PALETTE)]);
    bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values       = colours;
    bundle.project_config.option<ConfigOptionStrings>("filament_multi_colour")->values = colours;
    bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values = flush_matrix(fixture.filaments, extruders);
    bundle.extruder_ams_counts.assign(size_t(extruders), fixture.ams_units ? std::map<int, int>{{1, 0}, {4, 1}} : std::map<int, int>{});

    // Skips applying the extruders, which Print::apply() does, as in the plater.
    DynamicPrintConfig config = bundle.full_config(false);
    // The prime tower goes in the front left corner, clear of the objects.
    const BoundingBoxf bed = BoundingBoxf(config.option<ConfigOptionPoints>("printable_area")->values);
    config.option<ConfigOptionFloats>("wipe_tower_x", true)->values = {bed.min.x() + 40.};
    config.option<ConfigOptionFloats>("wipe_tower_y", true)->values = {bed.min.y() + 40.};
    for (const auto &[key, value] : fixture.settings)
        config.set_deserialize_strict(key, value);

    // The filaments loaded in the printer, four to an AMS from the first extruder's, as a printer synced
    // to the GUI reports them.
    std::vector<std::vector<DynamicPrintConfig>> loaded(static_cast<size_t>(extruders));
    if (fixture.loaded_filaments) {
        const std::vector<std::string> &types = config.option<ConfigOptionStrings>("filament_type")->values;
        for (int f = 0; f < fixture.filaments; ++f) {
            DynamicPrintConfig tray;
            tray.set_key_value("filament_colour", new ConfigOptionStrings{colours[f]});
            tray.set_key_value("filament_type", new ConfigOptionStrings{types[f]});
            tray.set_key_value("tray_name", new ConfigOptionStrings{"A" + std::to_string(f % 4 + 1)});
            tray.set_key_value("filament_is_support", new ConfigOptionBools{false});
            loaded[size_t(f / 4 % extruders)].push_back(std::move(tray));
        }
    }

    // Small cubes of three heights in a grid near the bed center. Every other object prints its sparse
    // infill with the next filament, so some layers need two filaments from one object.
    const Vec2d center = bed.center();
    Model       model;
    for (int i = 0; i < fixture.objects; ++i) {
        ModelObject *object = model.add_object();
        object->name        = "cube_" + std::to_string(i) + ".stl";
        object->add_volume(make_cube(10., 10., 4. + 2. * (i % 3)));
        ModelInstance *instance = object->add_instance();
        // Label the object by its plate position, as a loaded 3MF does, because in-memory ids grow from one slice
        // to the next.
        instance->loaded_id               = i + 1;
        instance->use_loaded_id_for_label = true;
        const double x = i == fixture.left_edge_object ? bed.min.x() + 8. : center.x() - 20. + 18. * (i % 4);
        instance->set_offset(Vec3d(x, center.y() - 30. + 18. * (i / 4), 0.));
        DynamicPrintConfig overrides;
        overrides.set_deserialize_strict("extruder", std::to_string(i % fixture.filaments + 1));
        if (i % 2 == 1)
            overrides.set_deserialize_strict("sparse_infill_filament_id", std::to_string((i + 1) % fixture.filaments + 1));
        object->config.apply(overrides);
        object->ensure_on_bed();
    }

    print.set_machine(Machine::from_bambu_flag(bundle.is_bbl_vendor()));
    print.set_reported_capabilities(reported != nullptr ? std::optional<ReportedCapabilities>(*reported) : std::nullopt);
    print.set_extruder_filament_info(loaded);
    print.apply(model, config);
    const StringObjectException error = print.validate();
    INFO("validate: " << error.string);
    REQUIRE(error.string.empty());
    std::string gcode = Test::gcode(print);
    // The header's wall-clock time is the one line that differs between two exports of the same print.
    const size_t header = gcode.find("; generated by ");
    if (header != std::string::npos)
        gcode.erase(header, gcode.find('\n', header) - header);
    return gcode;
}

std::string slice_fixture(const GroupingFixture &fixture)
{
    Print print;
    return slice_fixture(fixture, print);
}

void slice_fixture(const std::string &name, Print &print)
{
    if (!boost::filesystem::exists(std::string(PROFILES_DIR)))
        SKIP("shipped profiles not present: " << PROFILES_DIR);
    const auto &fixtures = grouping_fixtures();
    const auto  it       = std::find_if(fixtures.begin(), fixtures.end(), [&](const GroupingFixture &f) { return f.name == name; });
    REQUIRE(it != fixtures.end());
    slice_fixture(*it, print);
}

// The line number and text of the first line where the two G-code files differ.
std::string first_difference(const std::string &expected, const std::string &actual)
{
    std::istringstream a(expected), b(actual);
    std::string        la, lb;
    for (size_t line = 1;; ++line) {
        const bool more_a = bool(std::getline(a, la));
        const bool more_b = bool(std::getline(b, lb));
        if (!more_a && !more_b)
            return "none";
        if (!more_a || !more_b || la != lb)
            return "line " + std::to_string(line) + "\n  baseline: " + (more_a ? la : "<end>") + "\n  this run: " + (more_b ? lb : "<end>");
    }
}

} // namespace

TEST_CASE("H2C Auto For Match keeps each filament on the head with its loaded spool", "[FilamentGrouping][H2C]")
{
    Print print;
    slice_fixture("h2c_match", print);
    // The first AMS holds four exact colour matches and the second holds the other two.
    CHECK(print.get_filament_maps() == std::vector<int>{1, 1, 1, 1, 2, 2});
}

TEST_CASE("H2C cycles through the rack slots of the manually assigned filaments", "[FilamentGrouping][H2C]")
{
    Print print;
    slice_fixture("h2c_manual", print);
    const auto heads = print.get_filament_maps();
    const auto slots = print.get_filament_nozzle_maps();
    REQUIRE(heads == std::vector<int>{1, 2, 2, 1, 2, 2});
    REQUIRE(slots.size() == heads.size());

    // While all four rack filaments are in use, each layer resumes at the previous
    // layer's last slot and visits the other slots in cyclic order.
    std::vector<int> expected;
    for (size_t i = 0; i < heads.size(); ++i)
        if (heads[i] == 2)
            expected.push_back(slots[i]);
    std::sort(expected.begin(), expected.end());
    REQUIRE(std::adjacent_find(expected.begin(), expected.end()) == expected.end());
    size_t full_layers = 0;
    for (const LayerTools &layer : print.tool_ordering()) {
        std::vector<int> order;
        for (unsigned filament : layer.extruders)
            if (heads.at(filament) == 2)
                order.push_back(slots.at(filament));
        if (order.size() != expected.size())
            break;
        CAPTURE(layer.print_z);
        if (full_layers > 0)
            CHECK(order == expected);
        std::rotate(expected.begin(), std::find(expected.begin(), expected.end(), order.back()), expected.end());
        ++full_layers;
    }
    CHECK(full_layers > 1);
}

// A before/after harness for refactors that must not change any printer's G-code, hidden because it needs a
// baseline from another build. With ORCA_GROUPING_BASELINE_DIR set to an empty or missing directory it writes one
// G-code file per fixture, and otherwise it compares each fixture with its file byte for byte.
TEST_CASE("Multi-material G-code matches the baseline from another build", "[.][FilamentGrouping][GroupingBaseline]")
{
    // Copied at once, because setting another variable may move the environment block the pointer points into.
    const char *baseline_env = boost::nowide::getenv("ORCA_GROUPING_BASELINE_DIR");
    if (baseline_env == nullptr)
        SKIP("ORCA_GROUPING_BASELINE_DIR is not set");
    const std::string baseline_dir = baseline_env;
    // Decided once per run, because writing the first fixture's file makes the directory non-empty.
    static const bool writing = !boost::filesystem::exists(baseline_dir) || boost::filesystem::is_empty(baseline_dir);
    if (!boost::filesystem::exists(std::string(PROFILES_DIR)))
        SKIP("shipped profiles not present: " << PROFILES_DIR);

    // A fixed clock for the custom G-code, and the filament_group goldens' restart budget with no time limit.
    const ScopedEnvVar epoch("ORCA_SOURCE_DATE_EPOCH", "1000000000");
    const ClusteringBudget production_budget = default_clustering_budget();
    default_clustering_budget()              = ClusteringBudget{/*timeout_ms*/ 0, /*max_restarts*/ 4};
    struct RestoreBudget
    {
        ClusteringBudget budget;
        ~RestoreBudget() { default_clustering_budget() = budget; }
    } restore{production_budget};

    const GroupingFixture &fixture = grouping_fixtures()[size_t(GENERATE(range(0, int(grouping_fixtures().size()))))];
    CAPTURE(fixture.name, fixture.printer);

    const std::string gcode = slice_fixture(fixture);
    // A fixture that slices differently on the same build would make every comparison meaningless.
    const std::string again = slice_fixture(fixture);
    INFO("first difference between two slices: " << first_difference(gcode, again));
    const bool deterministic = gcode == again;
    REQUIRE(deterministic);

    const boost::filesystem::path file = boost::filesystem::path(baseline_dir) / (std::string(fixture.name) + ".gcode");
    if (writing) {
        boost::filesystem::create_directories(file.parent_path());
        std::ofstream out(file.string(), std::ios::binary);
        out << gcode;
        INFO("writing " << file.string());
        REQUIRE(out.good());
        return;
    }
    INFO("baseline: " << file.string());
    REQUIRE(boost::filesystem::exists(file));
    std::ifstream     in(file.string(), std::ios::binary);
    const std::string baseline((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    INFO("first difference: " << first_difference(baseline, gcode));
    const bool same = baseline == gcode;
    CHECK(same);
}

namespace {

// A Snapmaker U1 whose agent reports a six-lane Box Turtle, two lanes on each of the first two toolheads and one on each
// of the others, and that it takes a filament_mapping.
ReportedCapabilities u1_lanes_report(bool takes_filament_mapping)
{
    ReportedCapabilities reported;
    reported.material_units.push_back({6, {0, 1, 2, 3}, {0, 0, 1, 1, 2, 3}});
    reported.takes_filament_mapping = takes_filament_mapping;
    return reported;
}

} // namespace

TEST_CASE("A toolchanger that takes a filament map groups its filaments within each toolhead's lanes", "[FilamentGrouping]")
{
    if (!boost::filesystem::exists(std::string(PROFILES_DIR)))
        SKIP("shipped profiles not present: " << PROFILES_DIR);
    const GroupingFixture       fixture{"u1_lanes", "Snapmaker", "Snapmaker U1 (0.4 nozzle)", 6, 6, {{"filament_map_mode", "Auto For Flush"}}, {}, false};
    const ReportedCapabilities reported = u1_lanes_report(true);
    Print print;
    slice_fixture(fixture, print, &reported);

    // Each toolhead holds its lanes and its external spool.
    const std::vector<int> capacity = {3, 3, 2, 2};
    const std::vector<int> map      = print.get_filament_maps();
    REQUIRE(map.size() == 6);
    std::vector<int> per_toolhead(4, 0);
    for (int toolhead : map) {
        REQUIRE(toolhead >= 1);
        REQUIRE(toolhead <= 4);
        ++per_toolhead[size_t(toolhead - 1)];
    }
    for (size_t toolhead = 0; toolhead < 4; ++toolhead) {
        CAPTURE(toolhead);
        CHECK(per_toolhead[toolhead] <= capacity[toolhead]);
    }
}

TEST_CASE("A filament change on one toolhead flushes and keeps the toolhead hot", "[FilamentGrouping]")
{
    if (!boost::filesystem::exists(std::string(PROFILES_DIR)))
        SKIP("shipped profiles not present: " << PROFILES_DIR);
    // Two filaments on alternating objects, so most layers change between them. The change G-code prints the flush
    // length it is given, and ooze prevention cools the toolhead a change leaves.
    auto slice = [](const char *map, bool takes_filament_mapping) {
        const GroupingFixture fixture{"u1_flush", "Snapmaker", "Snapmaker U1 (0.4 nozzle)", 2, 4,
                                      {{"filament_map_mode", "Manual"}, {"filament_map", map}, {"change_filament_gcode", "; flush_length=[flush_length]"},
                                       {"ooze_prevention", "1"}, {"standby_temperature_delta", "-20"}},
                                      {}, false};
        const ReportedCapabilities reported = u1_lanes_report(takes_filament_mapping);
        Print print;
        return slice_fixture(fixture, print, &reported);
    };
    auto flushes = [](const std::string &gcode) {
        std::istringstream lines(gcode);
        int                count = 0;
        for (std::string line; std::getline(lines, line);)
            if (line.rfind("; flush_length=", 0) == 0 && std::stod(line.substr(15)) > 0.)
                ++count;
        return count;
    };
    auto cooldowns = [](const std::string &gcode) {
        std::istringstream lines(gcode);
        int                count = 0;
        for (std::string line; std::getline(lines, line);)
            if (line.find(";cooldown") != std::string::npos)
                ++count;
        return count;
    };

    // The second filament replaces the first in the first toolhead, so changes between them flush, and the toolhead
    // that goes on printing is not cooled.
    const std::string shared_toolhead = slice("1,1", true);
    CHECK(flushes(shared_toolhead) > 0);
    CHECK(cooldowns(shared_toolhead) == 0);
    // Toolheads that keep their own filament never flush, and the one a change leaves is cooled.
    const std::string own_toolheads = slice("1,2", true);
    CHECK(flushes(own_toolheads) == 0);
    CHECK(cooldowns(own_toolheads) > 0);
    // The report lists the toolhead of each lane, so the lanes pick the tools and a change between two lanes of one toolhead keeps it hot.
    CHECK(cooldowns(slice("1,1", false)) == 0);
}

TEST_CASE("An IDEX printer that takes a filament map prints each filament with its mapped head's nozzle", "[FilamentGrouping]")
{
    if (!boost::filesystem::exists(std::string(PROFILES_DIR)))
        SKIP("shipped profiles not present: " << PROFILES_DIR);
    // With a second 0.6 mm nozzle the automatic layer grid doubles its step. Keep both steps inside
    // the Xplorer profile's 0.32 mm limit, including the unreported case that uses both heads.
    const GroupingFixture fixture{"idex_map", "Vivedino", "Xplorer IDEX 0.4 nozzle", 2, 4,
                                  {{"filament_map_mode", "Manual"}, {"filament_map", "2,1"}, {"nozzle_diameter", "0.4,0.6"},
                                   {"layer_height", "0.16"}}, {}, false};
    ReportedCapabilities reported;
    reported.takes_filament_mapping = true;

    // The first cube uses only filament 1. Its 0.6 mm head should span two grid
    // steps, while the 0.4 mm head should print every step after the first layer.
    const auto max_height = [](const Print &print) {
        double height = 0.;
        for (const Layer *layer : print.objects().front()->layers())
            if (layer->id() > 0)
                height = std::max(height, layer->effective_print_height());
        return height;
    };

    Print mapped;
    slice_fixture(fixture, mapped, &reported);
    CHECK(mapped.get_filament_maps() == std::vector<int>{2, 1});
    CHECK(mapped.filament_nozzle(1).diameter == Catch::Approx(0.6));
    CHECK(mapped.filament_nozzle(2).diameter == Catch::Approx(0.4));
    CHECK(max_height(mapped) == Catch::Approx(0.32));

    // Without the report filament n prints on head n.
    Print wired;
    slice_fixture(fixture, wired);
    CHECK(wired.filament_nozzle(1).diameter == Catch::Approx(0.4));
    CHECK(max_height(wired) == Catch::Approx(0.16));
}

TEST_CASE("Grouping keeps each filament on a nozzle of the diameter it was sliced with", "[FilamentGrouping]")
{
    if (!boost::filesystem::exists(std::string(PROFILES_DIR)))
        SKIP("shipped profiles not present: " << PROFILES_DIR);
    // Both filaments start on head 1, and any flush between them makes splitting them over the heads cheaper.
    auto group = [](Print &print, const char *nozzle_diameter) {
        const GroupingFixture fixture{"idex_auto", "Vivedino", "Xplorer IDEX 0.4 nozzle", 2, 4,
                                      {{"filament_map_mode", "Auto For Flush"}, {"filament_map", "1,1"}, {"nozzle_diameter", nozzle_diameter},
                                       {"layer_height", "0.16"}},
                                      {}, false};
        // Four lanes, two to each head.
        ReportedCapabilities reported;
        reported.material_units.push_back({4, {0, 1}, {0, 0, 1, 1}});
        reported.takes_filament_mapping = true;
        slice_fixture(fixture, print, &reported);
        return print.get_filament_maps();
    };

    // The same diameter written two ways.
    Print identical;
    const std::vector<int> same = group(identical, "0.40,0.4");
    REQUIRE(same.size() == 2);
    CHECK(same[0] != same[1]);
    Print mixed;
    CHECK(group(mixed, "0.4,0.6") == std::vector<int>{1, 1});
    CHECK_FALSE(mixed.objects().front()->slicing_parameters().use_extruder_layer_heights);

    // An updated starting map may change the active diameters without changing the filaments.
    const Model model(mixed.model());
    DynamicPrintConfig config = mixed.full_print_config();
    config.set_deserialize_strict("filament_map", "1,2");
    mixed.apply(model, config);
    CHECK(mixed.objects().front()->slicing_parameters().use_extruder_layer_heights);
    CHECK(mixed.validate().string.empty());
    config.set_deserialize_strict("filament_map", "1,1");
    mixed.apply(model, config);
    CHECK_FALSE(mixed.objects().front()->slicing_parameters().use_extruder_layer_heights);
}

TEST_CASE("The automatic modes keep a filament off the heads its filament_printable bars, at that head's diameter", "[FilamentGrouping]")
{
    if (!boost::filesystem::exists(std::string(PROFILES_DIR)))
        SKIP("shipped profiles not present: " << PROFILES_DIR);
    // Both filaments start on one head and filament_printable allows them only on the other, whose nozzle differs. The
    // outer walls are as wide as the nozzle.
    const auto [map, printable, head, diameter] = GENERATE(table<const char *, const char *, int, double>({{"2,2", "1,1", 1, 0.4}, {"1,1", "2,2", 2, 0.6}}));
    const GroupingFixture fixture{"idex_auto", "Vivedino", "Xplorer IDEX 0.4 nozzle", 2, 4,
                                  {{"filament_map_mode", "Auto For Flush"}, {"filament_map", map}, {"nozzle_diameter", "0.4,0.6"},
                                   {"filament_printable", printable}, {"layer_height", "0.16"}, {"wall_generator", "classic"},
                                   {"outer_wall_line_width", "100%"}, {"initial_layer_line_width", "100%"}},
                                  {}, false};
    // Four lanes, two to each head.
    ReportedCapabilities reported;
    reported.material_units.push_back({4, {0, 1}, {0, 0, 1, 1}});
    reported.takes_filament_mapping = true;
    Print print;
    const std::string gcode = slice_fixture(fixture, print, &reported);
    CHECK(print.get_filament_maps() == std::vector<int>{head, head});
    // Both filaments use the same physical nozzle, even when it is the larger one.
    CHECK_FALSE(print.objects().front()->slicing_parameters().use_extruder_layer_heights);

    std::set<long> wall_widths;
    bool           in_wall = false;
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);) {
        if (boost::starts_with(line, ";TYPE:"))
            in_wall = line.substr(6) == "Outer wall";
        else if (in_wall && boost::starts_with(line, ";WIDTH:"))
            wall_widths.insert(std::lround(std::stod(line.substr(7)) * 100.));
    }
    CHECK(wall_widths == std::set<long>{std::lround(diameter * 100.)});
}

TEST_CASE("The automatic modes move a filament to a nozzle of another diameter when the objects bar the others", "[FilamentGrouping]")
{
    if (!boost::filesystem::exists(std::string(PROFILES_DIR)))
        SKIP("shipped profiles not present: " << PROFILES_DIR);
    // Both filaments start on the 0.4 head, which can't reach the tops of the cubes.
    const GroupingFixture fixture{"idex_auto_height", "Vivedino", "Xplorer IDEX 0.4 nozzle", 2, 4,
                                  {{"filament_map_mode", "Auto For Flush"}, {"filament_map", "1,1"}, {"nozzle_diameter", "0.4,0.6"},
                                   {"layer_height", "0.16"}, {"extruder_printable_height", "2,100"}},
                                  {}, false};
    // Four lanes, two to each head.
    ReportedCapabilities reported;
    reported.material_units.push_back({4, {0, 1}, {0, 0, 1, 1}});
    reported.takes_filament_mapping = true;
    Print print;
    slice_fixture(fixture, print, &reported);
    CHECK(print.get_filament_maps() == std::vector<int>{2, 2});
}

TEST_CASE("Manual mode stops a filament the map puts on a head its filament_printable bars", "[FilamentGrouping]")
{
    if (!boost::filesystem::exists(std::string(PROFILES_DIR)))
        SKIP("shipped profiles not present: " << PROFILES_DIR);
    const GroupingFixture fixture{"idex_manual", "Vivedino", "Xplorer IDEX 0.4 nozzle", 2, 4,
                                  {{"filament_map_mode", "Manual"}, {"filament_map", "2,2"}, {"nozzle_diameter", "0.4,0.6"},
                                   {"filament_printable", "1,3"}},
                                  {}, false};
    // Four lanes, two to each head.
    ReportedCapabilities reported;
    reported.material_units.push_back({4, {0, 1}, {0, 0, 1, 1}});
    reported.takes_filament_mapping = true;
    Print print;
    CHECK_THROWS_WITH(slice_fixture(fixture, print, &reported), Catch::Matchers::ContainsSubstring("cannot be placed in the right nozzle"));
}
