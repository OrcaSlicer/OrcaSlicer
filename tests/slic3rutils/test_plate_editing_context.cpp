// A real preset bundle and plate list behind a fake workspace port: no wx
// application, GL context, saved printers, device manager or sockets.
// PartPlate.hpp reaches wx/msw/private.h, which needs the Windows headers the GUI
// precompiled header provides.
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
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/PlateEditingContext.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/PlateSliceBatch.hpp"
#include "libslic3r/PlateSliceRunner.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectProcessSettings.hpp"
#include "libslic3r/ProductionLedger.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "test_utils.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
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
    // Devices this computer cannot select for control, such as one without its access code.
    std::set<std::string> unselectable;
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
        if (selects_control) control = unselectable.count(device_id) ? std::string() : device_id;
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

namespace {
// The plates' slice inputs that an undo snapshot holds: settings, objects' places and plate membership.
struct PlateSnapshot
{
    std::vector<PlatePrintSetup> setups;
    std::vector<Vec3d> offsets;
    std::vector<std::set<std::pair<int, int>>> members;
};

PlateSnapshot snapshot_of(Workspace& workspace)
{
    PlateSnapshot snapshot;
    for (int i = 0; i < workspace.plates.get_plate_count(); ++i) {
        auto* plate = workspace.plates.get_plate(i);
        snapshot.setups.push_back(plate->print_setup());
        auto& members = snapshot.members.emplace_back();
        for (int object = 0; object < int(workspace.model.objects.size()); ++object)
            if (plate->contain_instance(object, 0)) members.insert({object, 0});
    }
    for (const auto* object : workspace.model.objects) snapshot.offsets.push_back(object->instances[0]->get_offset());
    return snapshot;
}

void place(Workspace& workspace, int object, int plate, const Vec3d& offset)
{
    for (int i = 0; i < workspace.plates.get_plate_count(); ++i) workspace.plates.get_plate(i)->remove_instance(object, 0);
    workspace.model.objects[size_t(object)]->instances[0]->set_offset(offset);
    REQUIRE(workspace.plates.get_plate(plate)->add_instance(object, 0, false) == 0);
}

// The jump as the undo stack performs it (StackImpl::load_snapshot): the results are
// recorded before the model is replaced, then the model, every plate's membership,
// setup and restored valid flag come from the snapshot while each Print keeps the
// result sliced before the jump. The restored current plate is loaded afterwards.
void jump(Workspace& workspace, const PlateSnapshot& snapshot, int current)
{
    auto& plates = workspace.plates;
    // Plater::priv::undo_redo_to stores the active plate's live settings first.
    workspace.editing.flush();
    std::vector<bool> valid;
    std::vector<std::string> gcode_paths;
    PlateSliceSources sources;
    plates.get_sliced_result(valid, gcode_paths, sources);
    for (size_t i = 0; i < snapshot.offsets.size(); ++i) workspace.model.objects[i]->instances[0]->set_offset(snapshot.offsets[i]);
    for (int i = 0; i < plates.get_plate_count(); ++i) {
        auto* plate = plates.get_plate(i);
        for (int object = 0; object < int(workspace.model.objects.size()); ++object) plate->remove_instance(object, 0);
        for (const auto& member : snapshot.members[size_t(i)]) REQUIRE(plate->add_instance(member.first, member.second, false) == 0);
        plate->print_setup() = snapshot.setups[size_t(i)];
        plate->update_slice_result_valid_state(true);
    }
    REQUIRE(plates.rebuild_plates_after_deserialize(valid, gcode_paths, sources) == 0);
    REQUIRE(plates.select_plate(current, true) == 0);
}

// Slices a project scope through a real runner whose port reads and sets the real
// plates' results, and returns the plates that needed a worker.
struct PlateListSlicer final : PlateSliceRunner::Port
{
    explicit PlateListSlicer(Slic3r::GUI::PartPlateList& plates) : plates(plates) {}
    Slic3r::GUI::PartPlateList& plates;
    PlateSliceRunner runner {*this};
    std::vector<PlateSliceRunner::Job> jobs;
    std::vector<std::function<void()>> deferred;

    PartPlate* plate(ObjectID id) const
    {
        for (auto* candidate : plates.get_plate_list())
            if (candidate->id() == id) return candidate;
        return nullptr;
    }
    bool visible() const override { return true; }
    std::string activate(ObjectID, bool) override { return {}; }
    bool reusable(ObjectID id) const override { return plate(id)->is_slice_result_ready_for_print(); }
    bool confirm(ObjectID, bool) override { return true; }
    std::string start(const PlateSliceRunner::Job& job, bool, bool) override
    {
        jobs.push_back(job);
        return {};
    }
    void defer(std::function<void()> task) override { deferred.push_back(std::move(task)); }
    void changed() override {}
    void failed(ObjectID, PlateSliceRunner::Failure, const std::string&) override {}

    std::vector<ObjectID> slice_project()
    {
        std::vector<PlateSliceCandidate> candidates;
        for (auto* candidate : plates.get_plate_list())
            candidates.push_back({candidate->id(), candidate->stage_id(), !candidate->empty(), candidate->is_slice_result_ready_for_print()});
        runner.begin(candidates, {SliceScope::Project, plates.get_curr_plate()->id(), ""}, false);
        runner.advance();
        for (size_t finished = 0; runner.running();) {
            REQUIRE(finished < jobs.size());
            const auto job = jobs[finished++];
            REQUIRE(runner.finish(job, [&] {
                plate(job.plate)->update_slice_result_valid_state(true);
                return PlateSliceRunner::Outcome::Succeeded;
            }));
            auto tasks = std::move(deferred);
            deferred.clear();
            for (auto& task : tasks) task();
        }
        CHECK(runner.batch().state() == PlateSliceBatch::State::Completed);
        std::vector<ObjectID> started;
        for (const auto& job : jobs) started.push_back(job.plate);
        return started;
    }
};

// Objects Z on plate 0 and Y on plate 1; X on plate 0 unless moved.
void add_objects(Workspace& workspace)
{
    for (const Vec3d& offset : {Vec3d(50., 50., 5.), Vec3d(350., 50., 5.), Vec3d(100., 100., 5.)}) {
        ModelObject* object = workspace.model.add_object();
        object->add_volume(make_cube(10, 10, 10));
        object->add_instance()->set_offset(offset);
    }
    place(workspace, 0, 0, Vec3d(50., 50., 5.));
    place(workspace, 1, 1, Vec3d(350., 50., 5.));
    place(workspace, 2, 0, Vec3d(100., 100., 5.));
}
}

TEST_CASE("A stage is done only while every member plate has met its production targets", "[ProductionCompletion]")
{
    Workspace workspace;
    auto& plates = workspace.plates;
    add_objects(workspace);
    const auto stage = plates.create_stage("Assembly", Vec2d(0., 0.), 0);
    REQUIRE_FALSE(stage.empty());
    REQUIRE(plates.set_plate_stage(1, stage));
    CHECK(plates.production_completion().stages.empty());

    ProductionLedger ledger;
    ledger.project_id = "assembly";
    for (size_t i = 0; i < workspace.model.objects.size(); ++i) {
        const auto key = std::to_string(i);
        workspace.model.objects[i]->instances[0]->production_id = key;
        ledger.parts.push_back({key, key, 1});
    }
    workspace.model.model_info = std::make_shared<ModelInfo>();
    auto status = [&] {
        workspace.model.model_info->metadata_items[ProductionLedger::metadata_key] = ledger.serialize();
        return plates.production_completion();
    };
    const std::vector<ProductionRunPart> first{{"0", 1, 0, ""}, {"2", 1, 0, ""}};
    const std::vector<ProductionRunPart> second{{"1", 1, 0, ""}};
    REQUIRE(ledger.record_plate_done(first, "", "", "first", "now") == "first");
    CHECK(status().plates == std::set<int>{0});
    CHECK(status().stages.empty());
    REQUIRE(ledger.record_plate_done(second, "", "", "second", "now") == "second");
    CHECK(status().stages == std::set<std::string>{stage});

    SECTION("Undo and stage membership change the result immediately") {
        REQUIRE(ledger.undo_mark_done("second", second));
        CHECK(status().stages.empty());
        REQUIRE(plates.set_plate_stage(1, ""));
        CHECK(status().stages.count(stage) == 1);
        REQUIRE(plates.set_plate_stage(0, ""));
        CHECK(status().stages.empty());
    }
    SECTION("An empty member keeps its stage open") {
        plates.get_plate(1)->remove_instance(1, 0);
        CHECK(status().plates == std::set<int>{0});
        CHECK(status().stages.empty());
    }
    SECTION("A copied part on another plate still needs its own print") {
        workspace.model.objects[1]->instances[0]->production_id = "0";
        CHECK(status().plates == std::set<int>{0});
        CHECK(status().stages.empty());
    }
}

TEST_CASE("Undo or redo keeps a plate's slice only when it restores the settings and objects the slice was produced from", "[PlateEditingContext]")
{
    Workspace workspace;
    auto& plates = workspace.plates;
    add_objects(workspace);
    // Setups pass through the bundle whenever plates are switched. The fixture's
    // hand-made setups are not a capture of it: the first pass adds the bundle's
    // other keys and names the unknown filament preset per plate, and the second
    // gives that preset its filament ID. A captured setup is stable from then on.
    for (int pass = 0; pass < 2; ++pass) {
        REQUIRE(plates.select_plate(1) == 0);
        REQUIRE(plates.select_plate(0) == 0);
    }
    // An undo snapshot is taken with plate 0 active.
    const auto snapshot = snapshot_of(workspace);
    // Since then plate 1 became active and its layer height was edited, or X was
    // dragged onto it, or nothing changed. Then the project was sliced.
    enum class Since { Nothing, Settings, Objects };
    const Since since = GENERATE(Since::Nothing, Since::Settings, Since::Objects);
    REQUIRE(plates.select_plate(1) == 0);
    if (since == Since::Settings) workspace.edit_layer(0.2);
    if (since == Since::Objects) place(workspace, 2, 1, Vec3d(400., 100., 5.));
    for (int i = 0; i < 2; ++i) plates.get_plate(i)->update_slice_result_valid_state(true);

    jump(workspace, snapshot, 0);
    // Plate 0 lost X in the undone drag; plate 1 had it or the undone layer height.
    CHECK(plates.get_plate(0)->is_slice_result_ready_for_print() == (since != Since::Objects));
    CHECK(plates.get_plate(1)->is_slice_result_ready_for_print() == (since == Since::Nothing));

    // Slice project re-slices exactly the plates whose results the jump made stale.
    std::vector<ObjectID> stale;
    if (since == Since::Objects) stale.push_back(plates.get_plate(0)->id());
    if (since != Since::Nothing) stale.push_back(plates.get_plate(1)->id());
    PlateListSlicer slicer(plates);
    CHECK(slicer.slice_project() == stale);
    CHECK(slicer.runner.batch().total() == stale.size());
}

TEST_CASE("Undo that takes away plates' own setups keeps only results sliced from the settings the project then shares", "[PlateEditingContext]")
{
    Workspace workspace;
    auto& plates = workspace.plates;
    add_objects(workspace);
    for (int pass = 0; pass < 2; ++pass) {
        REQUIRE(plates.select_plate(1) == 0);
        REQUIRE(plates.select_plate(0) == 0);
    }
    // The snapshot predates the plates' own setups; the bundle keeps plate 0's settings across the jump.
    auto snapshot = snapshot_of(workspace);
    for (auto& setup : snapshot.setups) setup = PlatePrintSetup();
    for (int i = 0; i < 2; ++i) plates.get_plate(i)->update_slice_result_valid_state(true);

    jump(workspace, snapshot, 0);
    CHECK(plates.get_plate(0)->is_slice_result_ready_for_print());
    // Plate 1 was sliced with its own 0.3 mm layers.
    CHECK_FALSE(plates.get_plate(1)->is_slice_result_ready_for_print());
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

TEST_CASE("A plate's filaments sync only from its own printer, never from another selected one", "[PlateEditingContext]")
{
    Workspace workspace;
    REQUIRE(workspace.plates.select_plate(1) == 0);
    // The selection stayed on the workshop printer while the active plate targets the bench.
    workspace.port.control = "device of " + workshop;
    CHECK_FALSE(workspace.editing.accepts_filaments_from(workspace.port.control));
    CHECK_FALSE(workspace.editing.accepts_filaments_from(""));
    CHECK(workspace.editing.accepts_filaments_from("device of " + bench));
    // Checking never changes the edited connection.
    CHECK(workspace.port.presets.printers.get_edited_preset().config.opt_string("print_host") == "host of " + bench);
}

TEST_CASE("After a plate switch the selection follows its printer, or filament sync refuses", "[PlateEditingContext]")
{
    const bool selectable = GENERATE(true, false);
    Workspace workspace;
    CHECK(workspace.editing.accepts_filaments_from(workspace.port.control));
    if (!selectable) workspace.port.unselectable.insert("device of " + bench);
    REQUIRE(workspace.plates.select_plate(1) == 0);
    CHECK(workspace.port.choice == "device of " + bench);
    CHECK(workspace.port.control == (selectable ? "device of " + bench : std::string()));
    CHECK(workspace.editing.accepts_filaments_from(workspace.port.control) == selectable);
    CHECK_FALSE(workspace.editing.accepts_filaments_from("device of " + workshop));
}

TEST_CASE("A plate whose printer is not saved on this computer syncs filaments from no device", "[PlateEditingContext]")
{
    Workspace workspace({plate_setup(0.12, workshop, "Workshop"), plate_setup(0.3, "saved-printer:elsewhere", "Studio")});
    REQUIRE(workspace.plates.select_plate(1) == 0);
    CHECK_FALSE(workspace.editing.accepts_filaments_from(""));
    CHECK_FALSE(workspace.editing.accepts_filaments_from("device of " + workshop));
}

TEST_CASE("A plate without a printer syncs filaments from the selected device", "[PlateEditingContext]")
{
    Workspace workspace;
    workspace.editing.clear_destination(false);
    CHECK(workspace.editing.accepts_filaments_from("device of " + workshop));
    CHECK(workspace.editing.accepts_filaments_from("device of " + bench));
}

namespace {
// Plates A, B and C, each with its own prime tower position.
const std::vector<Vec2d> towers_abc {{10., 40.}, {20., 50.}, {30., 60.}};

// Saves the setups as a project file holds them and opens the file again.
std::vector<PlatePrintSetup> save_and_open(std::vector<PlatePrintSetup> setups)
{
    REQUIRE_FALSE(setups.empty());
    ScopedTemporaryDir backup;
    ScopedTemporaryFile file(".3mf");
    Model model;
    model.set_backup_path(backup.string());
    std::vector<PlateData> plates(setups.size());
    StoreParams params;
    for (size_t i = 0; i < setups.size(); ++i) {
        plates[i].plate_index = int(i);
        plates[i].print_setup = std::move(setups[i]);
        params.plate_data_list.push_back(&plates[i]);
    }
    params.path = file.string();
    params.model = &model;
    params.config = &plates.front().print_setup.config;
    REQUIRE(store_bbs_3mf(params));

    ScopedTemporaryDir opened_backup;
    Model opened;
    opened.set_backup_path(opened_backup.string());
    DynamicPrintConfig project;
    ConfigSubstitutionContext substitutions {ForwardCompatibilitySubstitutionRule::Disable};
    PlateDataPtrs loaded;
    std::vector<Preset*> presets;
    bool bambu = false, orca = false;
    Semver version;
    const bool read = load_bbs_3mf(file.string().c_str(), &project, &substitutions, &opened, &loaded, &presets, &bambu,
                                   &orca, &version, nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig);
    std::vector<PlatePrintSetup> opened_setups;
    for (const PlateData* plate : loaded) opened_setups.push_back(plate->print_setup);
    release_PlateData_list(loaded);
    for (Preset* preset : presets) delete preset;
    REQUIRE(read);
    REQUIRE(opened_setups.size() == plates.size());
    return opened_setups;
}

// A project file saved by a Porca build from before each plate's setup kept only its
// own prime tower position: every saved setup holds index-shaped arrays whose other
// entries are stale.
std::vector<PlatePrintSetup> pre_change_project()
{
    const std::vector<std::vector<double>> xs {{10., 91., 92.}, {95., 20., 96.}, {99., 89., 30.}};
    const std::vector<std::vector<double>> ys {{40., 93., 94.}, {97., 50., 98.}, {88., 87., 60.}};
    std::vector<PlatePrintSetup> setups {plate_setup(0.12, workshop, "Workshop"), plate_setup(0.2, bench, "Bench"),
                                         plate_setup(0.3, "", "")};
    for (size_t i = 0; i < setups.size(); ++i) {
        setups[i].config.set_key_value("wipe_tower_x", new ConfigOptionFloats(xs[i]));
        setups[i].config.set_key_value("wipe_tower_y", new ConfigOptionFloats(ys[i]));
    }
    return save_and_open(std::move(setups));
}

Vec2d tower_at(const DynamicPrintConfig& config, int index)
{
    const auto tower = plate_tower_position(config, index);
    REQUIRE(tower);
    return *tower;
}

// The arrays as Print and upstream code read them: one entry per plate.
std::vector<Vec2d> towers_in(const DynamicPrintConfig& config, int plates)
{
    const auto* x = config.option<ConfigOptionFloats>("wipe_tower_x");
    const auto* y = config.option<ConfigOptionFloats>("wipe_tower_y");
    REQUIRE(x);
    REQUIRE(y);
    REQUIRE(x->values.size() == size_t(plates));
    REQUIRE(y->values.size() == size_t(plates));
    std::vector<Vec2d> towers;
    for (size_t i = 0; i < size_t(plates); ++i) towers.emplace_back(x->values[i], y->values[i]);
    return towers;
}

// Writes the editing bundle's tower arrays, as upstream code does.
void write_bundle_towers(Workspace& workspace, const std::vector<Vec2d>& towers)
{
    auto& config = workspace.port.presets.project_config;
    auto* x = config.option<ConfigOptionFloats>("wipe_tower_x");
    auto* y = config.option<ConfigOptionFloats>("wipe_tower_y");
    REQUIRE(x);
    REQUIRE(y);
    x->values.clear();
    y->values.clear();
    for (const Vec2d& tower : towers) {
        x->values.push_back(tower.x());
        y->values.push_back(tower.y());
    }
}

// What each plate slices with: its setup as it stands, read at its index.
std::vector<Vec2d> sliced_towers(Workspace& workspace)
{
    std::vector<Vec2d> towers;
    for (int i = 0; i < workspace.plates.get_plate_count(); ++i)
        towers.push_back(tower_at(workspace.editing.effective_setup(i).config, i));
    return towers;
}

// What upstream code reads for every plate: the editing bundle at each index.
std::vector<Vec2d> bundle_towers(Workspace& workspace)
{
    return towers_in(workspace.port.presets.project_config, workspace.plates.get_plate_count());
}

// What ordinary Orca reads from the saved project settings: one entry per plate.
std::vector<Vec2d> project_towers(Workspace& workspace)
{
    workspace.editing.flush();
    auto project = workspace.port.presets.full_config_secure();
    workspace.editing.write_tower_positions(project);
    return towers_in(project, workspace.plates.get_plate_count());
}

// Saves every plate's setup as PartPlateList::store_to_3mf_structure hands it to the
// writer, and opens the file in a new workspace, which reads each plate's tower at
// its index as earlier Porca builds do.
std::vector<Vec2d> reopened_towers(Workspace& workspace)
{
    std::vector<PlatePrintSetup> saved;
    for (int i = 0; i < workspace.plates.get_plate_count(); ++i) {
        auto setup = workspace.editing.setup(i);
        workspace.editing.write_tower_positions(setup.config);
        saved.push_back(std::move(setup));
    }
    Workspace reopened(save_and_open(std::move(saved)));
    return sliced_towers(reopened);
}

void check_towers(const std::vector<Vec2d>& actual, const std::vector<Vec2d>& expected)
{
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        CHECK_THAT(actual[i].x(), WithinAbs(expected[i].x(), 1e-9));
        CHECK_THAT(actual[i].y(), WithinAbs(expected[i].y(), 1e-9));
    }
}

// Slicing, the editing bundle, Orca's project settings and a save and reopen all
// read each plate's own tower.
void check_every_reader(Workspace& workspace, const std::vector<Vec2d>& expected)
{
    check_towers(sliced_towers(workspace), expected);
    check_towers(bundle_towers(workspace), expected);
    check_towers(project_towers(workspace), expected);
    check_towers(reopened_towers(workspace), expected);
}
}

TEST_CASE("A project saved before plates kept their own tower positions reopens with each plate's position", "[PlateEditingContext]")
{
    Workspace workspace(pre_change_project());
    check_every_reader(workspace, towers_abc);
    // Switching plates does not hand one plate another's position.
    REQUIRE(workspace.plates.select_plate(2) == 0);
    REQUIRE(workspace.plates.select_plate(1) == 0);
    check_every_reader(workspace, towers_abc);
}

TEST_CASE("Deleting a plate keeps every surviving plate's own tower position", "[PlateEditingContext]")
{
    const int active = GENERATE(0, 2);
    const int deleted = GENERATE(0, 1, 2);
    CAPTURE(active, deleted);
    Workspace workspace(pre_change_project());
    REQUIRE(workspace.plates.select_plate(active) == 0);
    REQUIRE(workspace.plates.delete_plate(deleted) == 0);
    auto expected = towers_abc;
    expected.erase(expected.begin() + deleted);
    check_every_reader(workspace, expected);
}

TEST_CASE("Moving a plate keeps each plate's own tower position", "[PlateEditingContext]")
{
    const auto move = GENERATE(std::make_pair(2, 0), std::make_pair(0, 2), std::make_pair(0, 1));
    CAPTURE(move.first, move.second);
    Workspace workspace(pre_change_project());
    REQUIRE(workspace.plates.move_plate_to_index(move.first, move.second) == 0);
    auto expected = towers_abc;
    const Vec2d moved = expected[size_t(move.first)];
    expected.erase(expected.begin() + move.first);
    expected.insert(expected.begin() + move.second, moved);
    check_every_reader(workspace, expected);
}

TEST_CASE("A new plate takes the tower position placed for its bed, not its source plate's", "[PlateEditingContext]")
{
    Workspace workspace(pre_change_project());
    REQUIRE(workspace.plates.select_plate(1) == 0);
    // In the application, Orca places its default tower for the new bed at the new
    // index just before the plate adopts it. A distinct position stands in for it.
    const Vec2d placed(77., 88.);
    auto bundle = towers_abc;
    bundle.push_back(placed);
    write_bundle_towers(workspace, bundle);
    REQUIRE(workspace.plates.create_plate(false) == 3);
    auto expected = towers_abc;
    expected.push_back(placed);
    check_every_reader(workspace, expected);
    // The source plate keeps its own position.
    REQUIRE(workspace.plates.select_plate(3) == 0);
    check_every_reader(workspace, expected);
}

TEST_CASE("A duplicated plate keeps its source plate's settings and tower position", "[PlateEditingContext]")
{
    // The active plate and an inactive one.
    const int source = GENERATE(1, 2);
    CAPTURE(source);
    Workspace workspace(pre_change_project());
    REQUIRE(workspace.plates.select_plate(1) == 0);
    // As PartPlateList::duplicate_plate does: add the plate, then copy its source.
    REQUIRE(workspace.plates.create_plate(false) == 3);
    workspace.editing.duplicate_setup(source, 3);
    CHECK_THAT(workspace.stored_layer(3), WithinAbs(workspace.stored_layer(source), 1e-9));
    auto expected = towers_abc;
    expected.push_back(towers_abc[size_t(source)]);
    check_every_reader(workspace, expected);
}

TEST_CASE("Undo or redo that leaves the active plate's settings unchanged still restores every plate's tower", "[PlateEditingContext]")
{
    Workspace workspace(pre_change_project());
    REQUIRE(workspace.plates.select_plate(2) == 0);
    const int loads = workspace.port.loads;
    // Plater::priv::undo_redo_to stores the active plate's live settings before the jump.
    const PlatePrintSetup live = workspace.editing.setup(2);
    // The jump rebuilds the bundle's arrays from its own record. Undoing a plate's
    // deletion changes their length, so every entry is reset to a fallback position
    // and only the first entry that differs is restored.
    write_bundle_towers(workspace, {towers_abc[0], Vec2d(40., 200.), Vec2d(40., 200.)});
    workspace.editing.restore(live);
    CHECK(workspace.port.loads == loads);
    check_every_reader(workspace, towers_abc);
}

TEST_CASE("A plate sliced in the background reads the tower its captured setup gives it", "[PlateEditingContext]")
{
    const int plate = GENERATE(0, 1, 2);
    CAPTURE(plate);
    Workspace workspace(pre_change_project());
    // A batch captures each plate's setup when it begins. Give the captured setup a
    // position the stored one does not have, so the two can be told apart.
    PlatePrintSetup captured = workspace.editing.setup(plate);
    const Vec2d moved(33., 66.);
    set_plate_tower_position(captured.config, moved);
    // As Plater::priv::SliceScopePort::start slices a hidden project: the captured
    // setup in a private bundle, whose arrays Print reads at its plate's index.
    PresetBundle bundle;
    captured.activate(bundle, "Slice");
    workspace.editing.write_tower_positions(bundle.project_config, plate);
    auto expected = towers_abc;
    expected[size_t(plate)] = moved;
    check_towers(towers_in(bundle.project_config, workspace.plates.get_plate_count()), expected);
}
