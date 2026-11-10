// A real preset bundle and plate list behind a fake workspace port: no wx
// application, GL context, saved printers, device manager or sockets.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/PlateEditingContext.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectProcessSettings.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::GUI;
using Catch::Matchers::WithinAbs;

namespace {
const Pointfs bed{{0., 0.}, {200., 0.}, {200., 200.}, {0., 200.}};
const std::string workshop = "saved-printer:workshop";
const std::string bench = "saved-printer:bench";

// Saved printers are `names`; the printer choice and control selection are recorded.
struct FakeEditingPort final : PlateEditingPort
{
    PresetBundle presets;
    DynamicPrintConfig applied;
    std::map<std::string, std::string> names {{workshop, "Workshop"}, {bench, "Bench"}};
    bool project_loading {false};
    bool can_switch_plates {true};
    std::string choice;
    std::string control;
    int loads {0};
    int preset_switches {0};
    std::function<void()> during_show;

    PresetBundle& bundle() override { return presets; }
    const DynamicPrintConfig& applied_config() const override { return applied; }
    bool loading_project() const override { return project_loading; }
    bool can_switch() override { return can_switch_plates; }
    void print_preset_resolved() override { ++preset_switches; }
    std::string connect(const std::string& destination, DynamicPrintConfig& printer) override
    {
        if (!names.count(destination)) return {};
        printer.set_key_value("print_host", new ConfigOptionString("host of " + destination));
        return "device of " + destination;
    }
    std::optional<std::string> printer_name(const std::string& destination) const override
    {
        if (destination.empty()) return std::string();
        const auto found = names.find(destination);
        return found == names.end() ? std::nullopt : std::optional<std::string>(found->second);
    }
    void select_device(const std::string& device_id, bool selects_control) override
    {
        choice = device_id;
        if (selects_control) control = device_id;
    }
    void show(const std::string&, const std::string& device_id, bool selects_control) override
    {
        select_device(device_id, selects_control);
        if (during_show) during_show();
    }
    void begin_load() override { ++loads; }
    void end_load(const PlatePrintSetup&) override {}
};

PlatePrintSetup plate_setup(double layer_height, const std::string& destination, const std::string& name)
{
    PlatePrintSetup setup;
    auto& config = setup.config;
    config = DynamicPrintConfig::full_print_config();
    config.erase("enable_filament_dynamic_map");
    config.set_key_value("printable_area", new ConfigOptionPoints(bed));
    config.set_key_value("bed_exclude_area", new ConfigOptionPoints());
    config.set_key_value("extruder_printable_area", new ConfigOptionPointsGroups());
    config.set_key_value("extruder_printable_height", new ConfigOptionFloatsNullable());
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));
    for (const char* key : {"extruder_type", "nozzle_type", "nozzle_volume_type"}) config.erase(key);
    config.set_deserialize_strict("extruder_type", "Direct Drive");
    config.set_deserialize_strict("nozzle_type", "undefine");
    config.set_deserialize_strict("nozzle_volume_type", "Standard");
    for (const char* key : {"extruder_variant_list", "printer_extruder_variant", "print_extruder_variant"})
        config.set_key_value(key, new ConfigOptionStrings({"Direct Drive Standard"}));
    for (const char* key : {"printer_extruder_id", "print_extruder_id"}) config.set_key_value(key, new ConfigOptionInts({1}));
    config.set_key_value("filament_nozzle_map", new ConfigOptionInts({0}));
    config.set_key_value("filament_colour", new ConfigOptionStrings({"#FF0000"}));
    config.set_key_value("filament_settings_id", new ConfigOptionStrings({"PLA"}));
    config.set_key_value("filament_ids", new ConfigOptionStrings({"GFL99"}));
    config.set_key_value("filament_type", new ConfigOptionStrings({"PLA"}));
    config.set_key_value("filament_self_index", new ConfigOptionInts({1}));
    config.set_key_value("filament_extruder_variant", new ConfigOptionStrings({"Direct Drive Standard"}));
    config.set_key_value("layer_height", new ConfigOptionFloat(layer_height));
    setup.destination = destination;
    setup.destination_name = name;
    return setup;
}

// Two independent plates, the first targeting the workshop printer and the second the bench.
struct Workspace
{
    Model model;
    FakeEditingPort port;
    Slic3r::GUI::PartPlateList plates {200, 200, 200., nullptr, &model, ptFFF};
    PlateEditingContext editing {plates, port};

    explicit Workspace(std::vector<PlatePrintSetup> setups = {plate_setup(0.12, workshop, "Workshop"),
                                                              plate_setup(0.3, bench, "Bench")})
    {
        std::vector<std::unique_ptr<PlateData>> stored;
        PlateDataPtrs data;
        for (size_t i = 0; i < setups.size(); ++i) {
            auto plate = std::make_unique<PlateData>();
            plate->plate_index = int(i);
            plate->print_setup = std::move(setups[i]);
            plate->has_workspace_position = true;
            plate->workspace_position = Vec2d(300. * double(i), 0.);
            data.push_back(plate.get());
            stored.push_back(std::move(plate));
        }
        plates.set_shapes(bed, {}, {}, {}, {}, "", 0.f, 0.f);
        REQUIRE(plates.load_from_3mf_structure(data) == 0);
        REQUIRE(plates.independent_setups());
        // As a loaded project does, the workspace loads its active plate once it is complete.
        plates.set_editing_context(&editing);
        editing.load();
    }

    const PlatePrintSetup& stored(int index) { return plates.get_plate(index)->print_setup(); }
    double stored_layer(int index) { return stored(index).config.opt_float("layer_height"); }
    double live_layer() { return port.presets.full_config_secure().opt_float("layer_height"); }
    void edit_layer(double value)
    {
        port.presets.prints.get_edited_preset().config.set_key_value("layer_height", new ConfigOptionFloat(value));
    }
    DynamicPrintConfig& live_print() { return port.presets.prints.get_edited_preset().config; }
};
}

TEST_CASE("Switching plates stores the outgoing edits and loads the incoming plate", "[PlateEditingContext]")
{
    Workspace workspace;
    REQUIRE_THAT(workspace.live_layer(), WithinAbs(0.12, 1e-9));
    CHECK(workspace.port.choice == "device of " + workshop);

    workspace.edit_layer(0.16);
    REQUIRE(workspace.plates.select_plate(1) == 0);
    CHECK_THAT(workspace.stored_layer(0), WithinAbs(0.16, 1e-9));
    CHECK_THAT(workspace.live_layer(), WithinAbs(0.3, 1e-9));
    CHECK(workspace.port.choice == "device of " + bench);
    CHECK(workspace.port.control == "device of " + bench);

    REQUIRE(workspace.plates.select_plate(0) == 0);
    CHECK_THAT(workspace.live_layer(), WithinAbs(0.16, 1e-9));
    CHECK_THAT(workspace.stored_layer(1), WithinAbs(0.3, 1e-9));
}

TEST_CASE("A plate switch waits for the active slice and keeps the outgoing plate active", "[PlateEditingContext]")
{
    Workspace workspace;
    workspace.edit_layer(0.2);
    workspace.port.can_switch_plates = false;
    CHECK(workspace.plates.select_plate(1) == -1);
    CHECK(workspace.plates.get_curr_plate_index() == 0);
    CHECK_THAT(workspace.stored_layer(0), WithinAbs(0.12, 1e-9));
    CHECK_THAT(workspace.live_layer(), WithinAbs(0.2, 1e-9));
}

TEST_CASE("Reading the active plate's setup stores its pending edits first", "[PlateEditingContext]")
{
    Workspace workspace;
    workspace.edit_layer(0.2);
    CHECK_THAT(workspace.editing.setup(0).config.opt_float("layer_height"), WithinAbs(0.2, 1e-9));
    CHECK_THAT(workspace.stored_layer(0), WithinAbs(0.2, 1e-9));
    CHECK_THAT(workspace.editing.setup(1).config.opt_float("layer_height"), WithinAbs(0.3, 1e-9));
}

TEST_CASE("Checking a plate's effective setup never stores it", "[PlateEditingContext]")
{
    Workspace workspace;
    workspace.edit_layer(0.2);
    CHECK_THAT(workspace.editing.effective_setup(0).config.opt_float("layer_height"), WithinAbs(0.2, 1e-9));
    CHECK(workspace.editing.effective_setup(0).destination == workshop);
    CHECK_THAT(workspace.stored_layer(0), WithinAbs(0.12, 1e-9));
    CHECK(workspace.editing.effective_setup(1).serialize() == workspace.stored(1).serialize());

    workspace.port.applied.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    CHECK(&workspace.editing.config(0) == &workspace.port.applied);
    CHECK(&workspace.editing.config(1) == &workspace.stored(1).config);
    CHECK_THAT(workspace.stored_layer(0), WithinAbs(0.12, 1e-9));
}

TEST_CASE("A setup written elsewhere is loaded back into the editing context", "[PlateEditingContext]")
{
    Workspace workspace;
    const int loads = workspace.port.loads;
    workspace.plates.get_plate(0)->print_setup().config.set_key_value("layer_height", new ConfigOptionFloat(0.24));
    workspace.editing.load();
    CHECK(workspace.port.loads == loads + 1);
    CHECK_THAT(workspace.live_layer(), WithinAbs(0.24, 1e-9));
}

TEST_CASE("Loading a setup or a project never stores the bundle into a plate", "[PlateEditingContext]")
{
    Workspace workspace;
    bool loading = false;
    int loads = 0;
    workspace.port.during_show = [&] {
        // A preset callback reporting the incoming setup, and a nested reload.
        loading = workspace.editing.loading();
        workspace.edit_layer(0.5);
        workspace.editing.flush();
        loads = workspace.port.loads;
        workspace.editing.load();
        CHECK(workspace.port.loads == loads);
    };
    REQUIRE(workspace.plates.select_plate(1) == 0);
    workspace.port.during_show = nullptr;
    CHECK(loading);
    CHECK_FALSE(workspace.editing.loading());
    CHECK_THAT(workspace.stored_layer(1), WithinAbs(0.3, 1e-9));

    workspace.port.project_loading = true;
    workspace.edit_layer(0.44);
    workspace.editing.flush();
    CHECK(workspace.editing.paused());
    CHECK_THAT(workspace.stored_layer(1), WithinAbs(0.3, 1e-9));
    const int before = workspace.port.loads;
    REQUIRE(workspace.plates.select_plate(0) == 0);
    CHECK(workspace.port.loads == before);
    CHECK_THAT(workspace.stored_layer(1), WithinAbs(0.3, 1e-9));
}

TEST_CASE("A process preset switch replaces the plate's fallback while an edit becomes its own value", "[PlateEditingContext]")
{
    Workspace workspace;
    // Settings created in Porca follow a process preset fallback, stored by any edit.
    workspace.editing.flush();
    auto& process = workspace.plates.process();
    REQUIRE(process.apply(process.prepare(ProcessSettingsTarget::Plate, 0, {}, nullptr)));
    const auto& setup = workspace.plates.get_plate(0)->print_setup();
    REQUIRE(setup.process.initialized());
    REQUIRE(setup.process.source() == ProcessSource::Independent);
    REQUIRE(setup.process.overrides().empty());

    const int loops = setup.config.opt_int("wall_loops");
    workspace.live_print().set_key_value("wall_loops", new ConfigOptionInt(loops + 3));
    workspace.editing.flush();
    CHECK(workspace.port.preset_switches == 0);
    REQUIRE(setup.process.overrides().has("wall_loops"));
    CHECK(setup.process.overrides().opt_int("wall_loops") == loops + 3);

    auto fine = workspace.live_print();
    fine.set_key_value("wall_loops", new ConfigOptionInt(loops + 7));
    fine.set_key_value("top_shell_layers", new ConfigOptionInt(9));
    workspace.port.presets.prints.load_preset("", "Fine", fine, true);
    REQUIRE(workspace.port.presets.full_config_secure().opt_string("print_settings_id") == "Fine");
    workspace.editing.flush();
    CHECK(workspace.port.preset_switches == 1);
    CHECK(setup.process.base().opt_int("wall_loops") == loops + 7);
    CHECK(setup.process.base().opt_int("top_shell_layers") == 9);
    CHECK_FALSE(setup.process.overrides().has("top_shell_layers"));
    // The explicit plate value keeps applying over the new preset.
    CHECK(setup.process.overrides().opt_int("wall_loops") == loops + 3);
    CHECK(workspace.live_print().opt_int("wall_loops") == loops + 3);
    CHECK(setup.config.opt_int("wall_loops") == loops + 3);
    CHECK(setup.config.opt_int("top_shell_layers") == 9);
}

TEST_CASE("Changing the printer nozzle detaches the plate from its shared print settings", "[PlateEditingContext]")
{
    Workspace workspace;
    workspace.editing.flush();
    const auto& setup = workspace.plates.get_plate(0)->print_setup();
    REQUIRE_FALSE(setup.config.opt_string("printer_settings_id").empty());
    auto& process = workspace.plates.process();
    REQUIRE(process.apply(process.prepare_share(0, "production")));
    const auto shared = setup.process.shared();
    REQUIRE(setup.process.source() == ProcessSource::Linked);

    workspace.editing.flush();
    CHECK(setup.process.shared() == shared);

    workspace.port.presets.printers.get_edited_preset().config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.6}));
    workspace.editing.flush();
    CHECK(setup.process.shared().empty());
    CHECK(setup.process.source() == ProcessSource::Independent);
    CHECK_THAT(setup.config.opt_float("nozzle_diameter", 0), WithinAbs(0.6, 1e-9));
}

TEST_CASE("A plate keeps its intended printer when this computer has not saved it", "[PlateEditingContext]")
{
    const std::string elsewhere = "saved-printer:elsewhere";
    Workspace workspace({plate_setup(0.12, workshop, "Workshop"), plate_setup(0.3, elsewhere, "Studio")});
    REQUIRE(workspace.plates.select_plate(1) == 0);
    CHECK(workspace.port.choice.empty());
    workspace.edit_layer(0.2);
    REQUIRE(workspace.plates.select_plate(0) == 0);
    REQUIRE(workspace.plates.select_plate(1) == 0);
    CHECK_THAT(workspace.editing.setup(1).config.opt_float("layer_height"), WithinAbs(0.2, 1e-9));
    CHECK(workspace.stored(1).destination == elsewhere);
    CHECK(workspace.stored(1).destination_name == "Studio");
    CHECK(workspace.editing.effective_setup(1).destination == elsewhere);
}

TEST_CASE("Undo restores the active plate's setup and selects its device only for a changed destination", "[PlateEditingContext]")
{
    Workspace workspace;
    workspace.edit_layer(0.2);
    const int loads = workspace.port.loads;

    // Nothing changed: the bundle keeps its live setup.
    auto live = workspace.editing.setup(0);
    workspace.editing.restore(live);
    CHECK(workspace.port.loads == loads);

    // An undone setting reloads the same printer without selecting it for control.
    workspace.port.control.clear();
    live = workspace.editing.setup(0);
    workspace.plates.get_plate(0)->print_setup().config.set_key_value("layer_height", new ConfigOptionFloat(0.28));
    workspace.editing.restore(live);
    CHECK(workspace.port.loads == loads + 1);
    CHECK_THAT(workspace.live_layer(), WithinAbs(0.28, 1e-9));
    CHECK(workspace.port.choice == "device of " + workshop);
    CHECK(workspace.port.control.empty());

    // An undone printer change follows the restored destination.
    live = workspace.editing.setup(0);
    workspace.plates.get_plate(0)->print_setup().destination = bench;
    workspace.editing.restore(live);
    CHECK(workspace.port.choice == "device of " + bench);
    CHECK(workspace.port.control == "device of " + bench);
}

TEST_CASE("Assigning, clearing and restoring a destination keeps the printer choice in step", "[PlateEditingContext]")
{
    Workspace workspace;
    const auto host = [&] { return workspace.port.presets.printers.get_edited_preset().config.opt_string("print_host"); };
    CHECK(host() == "host of " + workshop);

    workspace.editing.assign_destination(bench, "Bench");
    CHECK(workspace.stored(0).destination == bench);
    CHECK(workspace.stored(0).destination_name == "Bench");
    CHECK(workspace.port.choice == "device of " + bench);
    CHECK(workspace.port.control == "device of " + bench);
    CHECK(host() == "host of " + bench);
    // The connection stays local to the editing context.
    CHECK_FALSE(workspace.stored(0).config.has("print_host"));

    workspace.editing.clear_destination(true);
    CHECK(workspace.stored(0).destination.empty());
    CHECK(workspace.stored(0).destination_name.empty());
    CHECK(workspace.port.choice.empty());
    CHECK(workspace.port.control.empty());
    CHECK(host().empty());

    // A destination written back, as an import or undo does, is routed again on load.
    workspace.plates.get_plate(0)->print_setup().destination = workshop;
    workspace.editing.load();
    CHECK(workspace.port.choice == "device of " + workshop);
    CHECK(host() == "host of " + workshop);

    // A saved printer edit routes the plate again without changing its destination.
    workspace.port.names[workshop] = "Workshop 2";
    workspace.port.presets.printers.get_edited_preset().config.set_key_value("print_host", new ConfigOptionString());
    workspace.port.control.clear();
    workspace.editing.route();
    CHECK(host() == "host of " + workshop);
    CHECK(workspace.port.choice == "device of " + workshop);
    CHECK(workspace.port.control.empty());
    workspace.editing.flush();
    CHECK(workspace.stored(0).destination == workshop);
    CHECK(workspace.stored(0).destination_name == "Workshop 2");
}

TEST_CASE("Adding a printer again finds the plate that already targets it", "[PlateEditingContext]")
{
    Workspace workspace;
    CHECK(workspace.editing.assigned_plates(workshop) == std::vector<int>{0});
    CHECK(workspace.editing.assigned_plates(bench) == std::vector<int>{1});
    REQUIRE(workspace.plates.select_plate(1) == 0);
    workspace.editing.assign_destination(workshop, "Workshop");
    CHECK(workspace.editing.assigned_plates(workshop) == std::vector<int>({0, 1}));
    CHECK(workspace.editing.assigned_plates(bench).empty());
}

TEST_CASE("The printer choice never changes a plate's destination by itself", "[PlateEditingContext]")
{
    Workspace workspace;
    // Another device shown in the printer choice, as a stale control would.
    workspace.port.select_device("device of " + bench, false);
    workspace.edit_layer(0.2);
    workspace.editing.flush();
    CHECK(workspace.stored(0).destination == workshop);
    REQUIRE(workspace.plates.select_plate(1) == 0);
    workspace.port.select_device("", false);
    REQUIRE(workspace.plates.select_plate(0) == 0);
    CHECK(workspace.stored(0).destination == workshop);
    CHECK(workspace.stored(1).destination == bench);
    CHECK(workspace.port.choice == "device of " + workshop);
}
