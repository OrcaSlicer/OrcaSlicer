#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectProcessSettings.hpp"
#include "libslic3r/libslic3r.h"
#include "test_process_plates.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Target = ProcessSettingsTarget;

namespace {
DynamicPrintConfig values(const std::string& key, ConfigOption* value)
{
    DynamicPrintConfig config;
    config.set_key_value(key, value);
    return config;
}

int wall_loops(const Test::ProcessPlates& plates, int plate) { return plates.setups[plate].config.opt_int("wall_loops"); }

bool contains(const std::vector<std::string>& keys, const std::string& key)
{
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

// A plate's own values plus everything it inherits.
DynamicPrintConfig resolved(const ProjectProcessSettings& process, int plate)
{
    auto result = process.inherited(plate);
    result.apply(process.setup(plate).process.overrides());
    return result;
}

// Line widths that stay valid for any nozzle, so only the layer height decides.
DynamicPrintConfig nozzle(double diameter, double max_layer)
{
    DynamicPrintConfig config;
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({diameter}));
    config.set_key_value("min_layer_height", new ConfigOptionFloats({0.05}));
    config.set_key_value("max_layer_height", new ConfigOptionFloats({max_layer}));
    for (const auto* key : {"outer_wall_line_width", "inner_wall_line_width", "sparse_infill_line_width",
                           "internal_solid_infill_line_width", "bridge_line_width", "top_surface_line_width",
                           "support_line_width", "initial_layer_line_width", "skin_infill_line_width", "skeleton_infill_line_width"})
        config.set_key_value(key, new ConfigOptionFloatOrPercent(0., false));
    return config;
}

DynamicPrintConfig on_printer(DynamicPrintConfig config, const std::string& printer)
{
    config.set_key_value("printer_settings_id", new ConfigOptionString(printer));
    return config;
}

// Loading a saved project with existing project or stage settings keeps its plates following them.
void load_catalog(ProjectProcessSettings& process, ProcessSettingsScopes catalog) { process.replace_catalog(std::move(catalog)); }
} // namespace

TEST_CASE("A following plate resolves its preset, then project, stage and plate values", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    auto preset = Test::install_preset(plates, "Normal", values("wall_loops", new ConfigOptionInt(2)));
    auto edited = preset;
    edited.set_key_value("wall_loops", new ConfigOptionInt(4));
    plates.add(edited, "stage-a");
    plates.add(preset, "stage-b");
    plates.add(preset);
    ProjectProcessSettings process{plates};
    ProcessSettingsScopes catalog;
    catalog.project.set_key_value("wall_loops", new ConfigOptionInt(3));
    catalog.stages["stage-a"].set_key_value("wall_loops", new ConfigOptionInt(5));
    load_catalog(process, catalog);

    CHECK(process.inherited(0).opt_int("wall_loops") == 5);
    CHECK(process.inherited(1).opt_int("wall_loops") == 3);
    CHECK(process.inherited(2).opt_int("wall_loops") == 3);
    REQUIRE(process.refresh());
    CHECK(wall_loops(plates, 0) == 4);
    CHECK(wall_loops(plates, 1) == 3);
    CHECK(wall_loops(plates, 2) == 3);
    CHECK(plates.invalidated == std::set<int>{1, 2});

    REQUIRE(process.apply(process.prepare(Target::Plate, 0, "wall_loops", nullptr)));
    CHECK(wall_loops(plates, 0) == 5);
    REQUIRE(process.apply(process.prepare(Target::Stage, 0, "wall_loops", nullptr)));
    CHECK(wall_loops(plates, 0) == 3);
    REQUIRE(process.apply(process.prepare(Target::Project, 0, "wall_loops", nullptr)));
    CHECK(wall_loops(plates, 0) == 2);
    CHECK(wall_loops(plates, 2) == 2);
}

TEST_CASE("An older plate setup derives its cascade on demand without storing it", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    auto edited = Test::install_preset(plates, "Normal", values("wall_loops", new ConfigOptionInt(2)));
    edited.set_key_value("wall_loops", new ConfigOptionInt(7));
    plates.add(edited, {}, values("enable_support", new ConfigOptionBool(true)));
    auto missing = DynamicPrintConfig::full_print_config();
    missing.set_key_value("print_settings_id", new ConfigOptionString("Not installed here"));
    plates.add(missing);
    ProjectProcessSettings process{plates};

    const auto derived = process.setup(0).process;
    CHECK(derived.initialized());
    CHECK(derived.base().opt_int("wall_loops") == 2);
    CHECK(derived.overrides().opt_int("wall_loops") == 7);
    CHECK(derived.overrides().opt_bool("enable_support"));
    CHECK_FALSE(derived.base().has("nozzle_diameter"));
    CHECK_FALSE(derived.base().has("filament_colour"));
    CHECK_FALSE(derived.base().has("machine_start_gcode"));
    // Without existing project or stage settings there is nothing to follow.
    CHECK(derived.source() == ProcessSource::Independent);
    CHECK_FALSE(plates.setups[0].process.initialized());
    // A missing preset cannot establish which values were edits, so all of them are kept.
    const auto unknown = process.setup(1).process;
    CHECK(unknown.overrides().keys() == unknown.base().keys());

    ProcessSettingsScopes catalog;
    catalog.project.set_key_value("top_shell_layers", new ConfigOptionInt(5));
    load_catalog(process, catalog);
    CHECK(process.setup(0).process.source() == ProcessSource::Following);
    load_catalog(process, {});

    REQUIRE(Test::store_cascades(process));
    CHECK(plates.setups[0].process.base().opt_int("wall_loops") == 2);
    CHECK(plates.setups[0].process.source() == ProcessSource::Independent);
}

TEST_CASE("Copied print settings capture plate overrides and apply once to a compatible plate", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    auto coarse = Test::install_preset(plates, "Coarse", on_printer(nozzle(0.6, 0.45), "Large"));
    auto fine = Test::install_preset(plates, "Fine", on_printer(nozzle(0.2, 0.15), "Small"));
    coarse.set_key_value("layer_height", new ConfigOptionFloat(0.3));
    plates.add(coarse, {}, values("wall_loops", new ConfigOptionInt(7)));
    const auto destination = Test::install_preset(plates, "Normal", on_printer(nozzle(0.4, 0.32), "Medium"));
    plates.add(destination, {}, values("wall_loops", new ConfigOptionInt(3)));
    plates.add(fine);
    plates.setups[1].destination = "second-printer";
    ProjectProcessSettings process{plates};
    const auto copied = process.copy_print_settings(0);
    CHECK_FALSE(copied.has("printer_settings_id"));
    CHECK_FALSE(copied.has("filament_colour"));
    CHECK_FALSE(copied.has("machine_start_gcode"));
    plates.options[0].set_key_value("wall_loops", new ConfigOptionInt(9));

    const auto rejected = process.prepare_paste(2, copied);
    CHECK(rejected.status == ProcessSettingsEdit::Status::Rejected);
    CHECK(rejected.key == "layer_height");
    CHECK(plates.invalidated.empty());
    REQUIRE(process.apply(process.prepare_paste(1, copied)));
    CHECK(wall_loops(plates, 1) == 7);
    CHECK(plates.options[1].opt_int("wall_loops") == 7);
    CHECK(plates.setups[1].config.opt_string("printer_settings_id") == "Medium");
    CHECK(plates.setups[1].config.opt_string("print_settings_id") == "Normal");
    CHECK_THAT(plates.setups[1].config.opt_float("layer_height"), WithinAbs(0.3, 1e-9));
    CHECK(plates.setups[1].destination == "second-printer");
    CHECK(plates.invalidated == std::set<int>{1});
    CHECK_FALSE(plates.setups[0].process.initialized());
    CHECK_FALSE(plates.setups[2].process.initialized());
    const auto repeat = process.prepare_paste(1, copied);
    CHECK(repeat.ready());
    CHECK_FALSE(repeat.has_writes());
}

TEST_CASE("A process edit applies to every plate or none and names the first plate that cannot take it", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    const auto coarse = Test::install_preset(plates, "Coarse", nozzle(0.6, 0.45));
    const auto fine = Test::install_preset(plates, "Fine", nozzle(0.2, 0.15));
    REQUIRE_THAT(fine.opt_float("layer_height"), WithinAbs(0.2, 1e-9));
    plates.add(coarse);
    plates.add(fine);
    ProjectProcessSettings process{plates};
    ProcessSettingsScopes catalog;
    catalog.project.set_key_value("wall_loops", new ConfigOptionInt(fine.opt_int("wall_loops")));
    load_catalog(process, catalog);
    const auto before = plates.setups;

    ConfigOptionFloat height(0.3);
    auto edit = process.prepare(Target::Project, 0, "layer_height", &height);
    CHECK(edit.status == ProcessSettingsEdit::Status::Rejected);
    CHECK(edit.plate == 1);
    CHECK(edit.key == "layer_height");
    CHECK_FALSE(process.apply(std::move(edit)));
    CHECK(process.catalog().serialize() == catalog.serialize());
    CHECK(plates.setups[1].config == before[1].config);

    // The fine plate keeps its own height, so only the coarse plate changes.
    ConfigOptionFloat own(0.1);
    REQUIRE(process.apply(process.prepare(Target::Plate, 1, "layer_height", &own)));
    plates.invalidated.clear();
    REQUIRE(process.apply(process.prepare(Target::Project, 0, "layer_height", &height)));
    CHECK_THAT(plates.setups[0].config.opt_float("layer_height"), WithinAbs(0.3, 1e-9));
    CHECK_THAT(plates.setups[1].config.opt_float("layer_height"), WithinAbs(0.1, 1e-9));
    CHECK(plates.invalidated == std::set<int>{0});

    // A failure while showing the result restores every plate and the catalog.
    const auto applied = plates.setups;
    const auto applied_catalog = process.catalog().serialize();
    ConfigOptionInt loops(9);
    CHECK_FALSE(process.apply(process.prepare(Target::Project, 0, "wall_loops", &loops), [&] {
        CHECK(process.writing());
        CHECK(wall_loops(plates, 0) == 9);
        throw std::runtime_error("refresh failed");
    }));
    CHECK_FALSE(process.writing());
    CHECK(process.catalog().serialize() == applied_catalog);
    CHECK(plates.setups[0].config == applied[0].config);
    CHECK(plates.setups[1].process.overrides() == applied[1].process.overrides());
}

TEST_CASE("Existing project, stage and shared editors show mixed values and their baselines", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    plates.add(Test::install_preset(plates, "two", values("wall_loops", new ConfigOptionInt(2))), "stage-a");
    plates.add(Test::install_preset(plates, "four", values("wall_loops", new ConfigOptionInt(4))), "stage-a");
    plates.add(Test::install_preset(plates, "seven", values("wall_loops", new ConfigOptionInt(7))));
    ProjectProcessSettings process{plates};

    auto view = process.view(Target::Project, 0);
    CHECK(contains(view.mixed, "wall_loops"));
    CHECK(contains(view.mixed_inherited, "wall_loops"));
    CHECK_FALSE(contains(view.mixed, "top_shell_layers"));

    ProcessSettingsScopes catalog;
    catalog.project.set_key_value("wall_loops", new ConfigOptionInt(3));
    load_catalog(process, catalog);
    view = process.view(Target::Project, 0);
    CHECK(view.values.opt_int("wall_loops") == 3);
    CHECK(view.inherited.opt_int("wall_loops") == 2);
    CHECK_FALSE(contains(view.mixed, "wall_loops"));
    CHECK(contains(view.mixed_inherited, "wall_loops"));
    CHECK(process.settings(Target::Project, 0).opt_int("wall_loops") == 3);

    // A stage inherits the project value, and plates outside it are not shown.
    catalog.stages["stage-a"].set_key_value("wall_loops", new ConfigOptionInt(5));
    load_catalog(process, catalog);
    view = process.view(Target::Stage, 0);
    CHECK(view.values.opt_int("wall_loops") == 5);
    CHECK(view.inherited.opt_int("wall_loops") == 3);
    CHECK_FALSE(contains(view.mixed_inherited, "wall_loops"));
    CHECK(process.settings(Target::Stage, 0).opt_int("wall_loops") == 5);
    CHECK(process.settings(Target::Stage, 2).empty());
    // The project editor shows project defaults, not a stage's.
    CHECK(process.view(Target::Project, 0).values.opt_int("wall_loops") == 3);
}

TEST_CASE("Each setting reports the layer it is inherited from", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    const auto preset = on_printer(Test::install_preset(plates, "Normal"), "Printer A");
    plates.add(preset, "stage-a");
    plates.add(preset, "stage-a");
    plates.add(preset);
    ProjectProcessSettings process{plates};
    ProcessSettingsScopes catalog;
    catalog.project.set_key_value("wall_loops", new ConfigOptionInt(3));
    catalog.stages["stage-a"].set_key_value("top_shell_layers", new ConfigOptionInt(6));
    load_catalog(process, catalog);
    REQUIRE(process.apply(process.prepare_share(1, "Production")));
    ConfigOptionInt shared_loops(8);
    REQUIRE(process.apply(process.prepare(Target::Shared, 1, "wall_loops", &shared_loops)));
    REQUIRE(process.apply(process.prepare_detach(2)));

    using Layer = ProcessValueSource::Layer;
    // Following: stage, then project, then preset.
    CHECK(process.source_of(0, "top_shell_layers").layer == Layer::Stage);
    CHECK(process.source_of(0, "top_shell_layers").name == "stage-a");
    CHECK(process.source_of(0, "wall_loops").layer == Layer::Project);
    CHECK(process.source_of(0, "bottom_shell_layers").layer == Layer::Preset);
    CHECK(process.source_of(0).layer == Layer::Project);
    // Linked: its shared settings, which hold its resolved values, then its preset.
    CHECK(process.source_of(1, "wall_loops").layer == Layer::Shared);
    CHECK(process.source_of(1, "wall_loops").name == "Production");
    CHECK(process.source_of(1).name == "Production");
    // Independent: only its preset.
    CHECK(process.source_of(2, "wall_loops").layer == Layer::Preset);
    CHECK(process.source_of(2).layer == Layer::Preset);

    // The reported layer supplies the inherited value, and each editor's baseline agrees.
    CHECK(process.inherited(0).opt_int("top_shell_layers") == 6);
    CHECK(process.inherited(0).opt_int("wall_loops") == 3);
    CHECK(process.inherited(1).opt_int("wall_loops") == 8);
    CHECK(process.view(Target::Shared, 1).values.opt_int("wall_loops") == 8);
    CHECK(process.view(Target::Shared, 1).inherited.opt_int("wall_loops") == preset.opt_int("wall_loops"));
    CHECK(process.view(Target::Stage, 0).values.opt_int("top_shell_layers") == 6);
    CHECK(process.view(Target::Stage, 0).inherited.opt_int("wall_loops") == 3);
    const auto batch = process.begin_batch({0, 1});
    CHECK(process.view(batch).inherited.opt_int("wall_loops") == resolved(process, 0).opt_int("wall_loops"));
    CHECK(contains(process.view(batch).mixed, "wall_loops"));
}

TEST_CASE("Named shared settings follow compatible printers and keep plate choices", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    const auto preset = on_printer(Test::install_preset(plates, "Normal @ Printer A"), "Printer A 0.4");
    plates.add(preset);
    plates.add(preset);
    plates.add(on_printer(preset, "Printer B 0.4"));
    ProjectProcessSettings process{plates};
    REQUIRE(process.can_share());

    REQUIRE(process.apply(process.prepare_share(0, "Production")));
    const auto id = plates.setups[0].process.shared();
    CHECK(plates.setups[0].process.source() == ProcessSource::Linked);
    REQUIRE(process.linked(0));
    CHECK(process.linked(0)->name == "Production");
    CHECK(process.linked(0)->preset == "Normal @ Printer A");
    REQUIRE(process.can_link(1, id));
    REQUIRE(process.apply(process.prepare_link(1, id)));
    ConfigOptionInt own(7), shared(4);
    REQUIRE(process.apply(process.prepare(Target::Plate, 1, "wall_loops", &own)));
    REQUIRE(process.apply(process.prepare(Target::Shared, 0, "wall_loops", &shared)));
    CHECK(wall_loops(plates, 0) == 4);
    CHECK(wall_loops(plates, 1) == 7);
    CHECK(process.followers(id) == 2);

    // Resetting the explicit plate value resumes following the named source.
    REQUIRE(process.apply(process.prepare(Target::Plate, 1, "wall_loops", nullptr)));
    CHECK(wall_loops(plates, 1) == 4);
    REQUIRE(process.apply(process.prepare_detach(1)));
    CHECK(plates.setups[1].process.source() == ProcessSource::Independent);
    CHECK(plates.setups[1].process.shared().empty());
    ConfigOptionInt later(5);
    REQUIRE(process.apply(process.prepare(Target::Shared, 0, "wall_loops", &later)));
    CHECK(wall_loops(plates, 0) == 5);
    CHECK(wall_loops(plates, 1) == 4);

    // Another printer profile cannot link.
    CHECK_FALSE(process.can_link(2, id));
    CHECK(process.prepare_link(2, id).status == ProcessSettingsEdit::Status::Unavailable);
    // A plate whose shared settings are missing cannot be resolved.
    process.replace_catalog();
    CHECK_THROWS(process.inherited(0));
    CHECK(process.prepare(Target::Project, 1, "wall_loops", &later).status == ProcessSettingsEdit::Status::Unresolvable);
    CHECK(process.prepare(Target::Shared, 0, "wall_loops", &later).status == ProcessSettingsEdit::Status::Unavailable);
}

TEST_CASE("A plate's source changes only through explicit actions and printer changes", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    const auto preset = on_printer(Test::install_preset(plates, "Normal", values("wall_loops", new ConfigOptionInt(2))), "Printer A");
    plates.add(preset, "stage");
    plates.add(preset, "stage");
    plates.add(preset, "stage");
    ProjectProcessSettings process{plates};
    ProcessSettingsScopes catalog;
    catalog.project.set_key_value("wall_loops", new ConfigOptionInt(3));
    catalog.stages["stage"].set_key_value("wall_loops", new ConfigOptionInt(5));
    load_catalog(process, catalog);
    REQUIRE(process.refresh());
    for (int i = 0; i < 3; ++i) REQUIRE(plates.setups[i].process.source() == ProcessSource::Following);

    // Leaving existing settings keeps the values they gave the plate.
    REQUIRE(process.apply(process.prepare_detach(0)));
    CHECK(plates.setups[0].process.source() == ProcessSource::Independent);
    ConfigOptionInt eight(8);
    REQUIRE(process.apply(process.prepare(Target::Stage, 1, "wall_loops", &eight)));
    CHECK(wall_loops(plates, 0) == 5);
    CHECK(wall_loops(plates, 1) == 8);
    // An explicit pin stays explicit even when edited back to the plate's preset value.
    auto edited = plates.setups[0].config;
    edited.set_key_value("wall_loops", new ConfigOptionInt(9));
    process.record(0, edited, nullptr);
    plates.setups[0].config = edited;
    edited.set_key_value("wall_loops", new ConfigOptionInt(2));
    process.record(0, edited, nullptr);
    CHECK(plates.setups[0].process.overrides().opt_int("wall_loops") == 2);

    // Linking a following plate converts it and keeps its resolved values.
    REQUIRE(process.apply(process.prepare_share(0, "Shared")));
    REQUIRE(process.apply(process.prepare_link(1, plates.setups[0].process.shared())));
    CHECK(plates.setups[1].process.source() == ProcessSource::Linked);
    CHECK(wall_loops(plates, 1) == 8);
    // Another nozzle detaches the plate with its values.
    auto nozzle = plates.setups[1].config;
    nozzle.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.6}));
    CHECK_FALSE(process.record(1, nozzle, nullptr).has_value());
    CHECK(plates.setups[1].process.source() == ProcessSource::Independent);
    CHECK(resolved(process, 1).opt_int("wall_loops") == 8);
    // Choosing another process preset detaches the plate too.
    REQUIRE(process.record(0, plates.setups[0].config, &plates.presets["Normal"]).has_value());
    CHECK(plates.setups[0].process.source() == ProcessSource::Independent);
    // A plate still following keeps doing so.
    CHECK(plates.setups[2].process.source() == ProcessSource::Following);
}

TEST_CASE("Switching a plate's process preset replaces only its fallback", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    DynamicPrintConfig a_values, b_values;
    a_values.set_key_value("wall_loops", new ConfigOptionInt(2));
    a_values.set_key_value("top_shell_layers", new ConfigOptionInt(4));
    b_values.set_key_value("wall_loops", new ConfigOptionInt(6));
    b_values.set_key_value("top_shell_layers", new ConfigOptionInt(5));
    b_values.set_key_value("bottom_shell_layers", new ConfigOptionInt(7));
    plates.add(Test::install_preset(plates, "A", a_values));
    const auto b = Test::install_preset(plates, "B", b_values);
    ProjectProcessSettings process{plates};
    load_catalog(process, [] {
        ProcessSettingsScopes catalog;
        catalog.project.set_key_value("wall_loops", new ConfigOptionInt(3));
        return catalog;
    }());
    // This explicit plate value matches the new preset and must stay explicit.
    ConfigOptionInt top(5);
    REQUIRE(process.apply(process.prepare(Target::Plate, 0, "top_shell_layers", &top)));
    REQUIRE(wall_loops(plates, 0) == 3);
    const auto overrides = plates.setups[0].process.overrides();

    // The editor loads the raw preset; the cascade restores the plate's values.
    const auto shown = process.record(0, b, &plates.presets["B"]);
    REQUIRE(shown.has_value());
    CHECK(shown->errors.empty());
    CHECK(shown->config.opt_int("wall_loops") == 3);
    CHECK(shown->config.opt_int("top_shell_layers") == 5);
    CHECK(shown->config.opt_int("bottom_shell_layers") == 7);
    CHECK(plates.options[0].empty());
    CHECK(plates.setups[0].process.overrides() == overrides);
    CHECK(plates.setups[0].process.base().opt_int("wall_loops") == 6);
    CHECK(plates.setups[0].process.source() == ProcessSource::Following);
}

TEST_CASE("A following plate's edit back to its inherited value stops being its own", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    plates.add(Test::install_preset(plates, "Normal", values("wall_loops", new ConfigOptionInt(2))), "stage-a");
    ProjectProcessSettings process{plates};
    ProcessSettingsScopes catalog;
    catalog.stages["stage-a"].set_key_value("wall_loops", new ConfigOptionInt(3));
    load_catalog(process, catalog);
    REQUIRE(process.refresh());
    REQUIRE(wall_loops(plates, 0) == 3);

    auto edited = plates.setups[0].config;
    edited.set_key_value("wall_loops", new ConfigOptionInt(5));
    CHECK_FALSE(process.record(0, edited, nullptr).has_value());
    CHECK(plates.setups[0].process.overrides().opt_int("wall_loops") == 5);
    plates.setups[0].config = edited;
    edited.set_key_value("wall_loops", new ConfigOptionInt(3));
    process.record(0, edited, nullptr);
    CHECK_FALSE(plates.setups[0].process.overrides().has("wall_loops"));

    // An unchanged value keeps an explicit plate value equal to the inherited one.
    plates.setups[0].config = edited;
    ConfigOptionInt same(3);
    REQUIRE(process.apply(process.prepare(Target::Plate, 0, "wall_loops", &same)));
    process.record(0, plates.setups[0].config, nullptr);
    CHECK(plates.setups[0].process.overrides().opt_int("wall_loops") == 3);
    // A native plate option that is also a process setting stays an explicit value.
    ConfigOptionFloat angle(45.);
    process.record_option(0, "skirt_start_angle", &angle);
    CHECK_THAT(plates.setups[0].process.overrides().opt_float("skirt_start_angle"), WithinAbs(45., 1e-9));
    process.record_option(0, "skirt_start_angle", nullptr);
    CHECK_FALSE(plates.setups[0].process.overrides().has("skirt_start_angle"));
}

TEST_CASE("Batch edits show actual mixed values and patch only the chosen values", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    plates.add(Test::install_preset(plates, "First"), "a");
    plates.add(on_printer(Test::install_preset(plates, "Second", values("layer_height", new ConfigOptionFloat(0.28))),
                          "Another printer"), "b");
    ProjectProcessSettings process{plates};
    REQUIRE(Test::store_cascades(process));
    ConfigOptionInt six(6);
    REQUIRE(process.apply(process.prepare(Target::Plate, 1, "wall_loops", &six)));
    ProcessSettingsScopes catalog;
    catalog.project.set_key_value("wall_loops", new ConfigOptionInt(10));
    load_catalog(process, catalog);

    auto batch = process.begin_batch({0, 1, 5});
    CHECK(batch.plates == std::vector<int>{0, 1});
    auto view = process.view(batch);
    CHECK(contains(view.mixed, "wall_loops"));
    CHECK(contains(view.mixed, "layer_height"));
    batch.draft.set_key_value("wall_loops", new ConfigOptionInt(4));
    view = process.view(batch);
    CHECK(view.values.opt_int("wall_loops") == 4);
    CHECK_FALSE(contains(view.mixed, "wall_loops"));
    CHECK(contains(view.mixed, "layer_height"));

    REQUIRE(process.batch_current(batch));
    // Apply is a plate patch; it does not create another live project default.
    REQUIRE(process.apply(process.prepare(batch)));
    CHECK(wall_loops(plates, 0) == 4);
    CHECK(wall_loops(plates, 1) == 4);
    CHECK(plates.setups[0].process.overrides().opt_int("wall_loops") == 4);
    CHECK_THAT(plates.setups[1].config.opt_float("layer_height"), WithinAbs(0.28, 1e-9));
    CHECK(plates.setups[1].config.opt_string("printer_settings_id") == "Another printer");
    CHECK(process.catalog().serialize() == catalog.serialize());
    // The plates changed, so the same batch cannot apply again.
    CHECK_FALSE(process.batch_current(batch));
}

TEST_CASE("Returning a plate to its inherited values is checked and leaves its cascade and other plates", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    auto edited = Test::install_preset(plates, "Normal", values("wall_loops", new ConfigOptionInt(2)));
    edited.set_key_value("wall_loops", new ConfigOptionInt(6));
    plates.add(edited, {}, values("wall_loops", new ConfigOptionInt(6)));
    plates.add(edited);
    ProjectProcessSettings process{plates};
    const auto other = plates.setups[1].serialize();

    auto reset = process.prepare_reset(0);
    REQUIRE(reset.ready());
    REQUIRE(process.apply(std::move(reset)));
    CHECK(wall_loops(plates, 0) == 2);
    CHECK_FALSE(plates.options[0].has("wall_loops"));
    CHECK(plates.setups[0].process.overrides().empty());
    // Like a native revert, it neither stores the cascade nor touches another plate.
    CHECK_FALSE(plates.setups[0].process.initialized());
    CHECK(plates.setups[1].serialize() == other);
    CHECK(plates.invalidated == std::set<int>{0});

    SECTION("A plate whose inherited values do not fit its printer keeps its own")
    {
        auto fine = Test::install_preset(plates, "Fine", nozzle(0.2, 0.15));
        fine.set_key_value("layer_height", new ConfigOptionFloat(0.1));
        const int plate = plates.add(fine);
        ProcessSettingsScopes catalog;
        catalog.project.set_key_value("layer_height", new ConfigOptionFloat(0.3));
        load_catalog(process, catalog);
        const auto before = plates.setups[plate].serialize();
        const auto refused = process.prepare_reset(plate);
        CHECK(refused.status == ProcessSettingsEdit::Status::Rejected);
        CHECK(refused.plate == plate);
        CHECK(refused.key == "layer_height");
        CHECK(plates.setups[plate].serialize() == before);
    }
}

TEST_CASE("A new job's setup is derived from its source", "[ProjectProcessSettings]")
{
    using Kind = JobSetupSource::Kind;
    Test::ProcessPlates plates;
    const auto preset = Test::install_preset(plates, "Normal", values("wall_loops", new ConfigOptionInt(2)));
    plates.add(preset, "stage-a");
    ProjectProcessSettings process{plates};
    ProcessSettingsScopes catalog;
    catalog.project.set_key_value("wall_loops", new ConfigOptionInt(3));
    catalog.stages["stage-a"].set_key_value("wall_loops", new ConfigOptionInt(5));
    load_catalog(process, catalog);
    REQUIRE(process.refresh());
    REQUIRE(wall_loops(plates, 0) == 5);

    SECTION("A copy is added outside any stage and keeps the source's own values")
    {
        const auto copy = process.derive({Kind::Copy, plates.setups[0]});
        CHECK(copy.config.opt_int("wall_loops") == 3);
        CHECK(copy.process.source() == ProcessSource::Following);
        CHECK(copy.process.overrides() == plates.setups[0].process.overrides());
        // The catalog stays with the project, never with a copied plate.
        CHECK(nlohmann::json::parse(copy.serialize()).at("process_scope_catalog") == "");
        CHECK_FALSE(process.saved_catalog().empty());
    }
    SECTION("A copy that cannot take the values outside its stage keeps its own")
    {
        const int plate = plates.add(Test::install_preset(plates, "Fine", nozzle(0.2, 0.15)), "stage-a");
        catalog.project.set_key_value("layer_height", new ConfigOptionFloat(0.3));
        catalog.stages["stage-a"].set_key_value("layer_height", new ConfigOptionFloat(0.1));
        load_catalog(process, catalog);
        REQUIRE(process.refresh());
        const auto copy = process.derive({Kind::Copy, plates.setups[plate]});
        CHECK_THAT(copy.config.opt_float("layer_height"), WithinAbs(0.1, 1e-9));
        CHECK_THAT(copy.process.overrides().opt_float("layer_height"), WithinAbs(0.1, 1e-9));
        CHECK(copy.process.overrides().keys().size() == plate_process_edit_keys().size());
    }
    SECTION("An imported job keeps its resolved values as its own and leaves foreign links behind")
    {
        auto foreign = plates.setups[0];
        DynamicPrintConfig options;
        options.set_key_value("wall_loops", new ConfigOptionInt(9));
        options.set_key_value("curr_bed_type", new ConfigOptionEnum<BedType>(btPTE));
        const auto imported = process.derive({Kind::Import, foreign, options});
        CHECK(imported.process.source() == ProcessSource::Independent);
        CHECK(imported.process.shared().empty());
        CHECK(imported.process.overrides().opt_int("wall_loops") == 9);
        CHECK(imported.process.overrides().opt_int("top_shell_layers") == foreign.config.opt_int("top_shell_layers"));
        CHECK_FALSE(imported.process.overrides().has("curr_bed_type"));
        CHECK(process.derive({Kind::Import, PlatePrintSetup{}}).empty());
    }
    SECTION("A saved printer's new job starts empty and independent")
    {
        const auto fresh = process.derive({Kind::Printer});
        CHECK(fresh.empty());
        CHECK(fresh.process.source() == ProcessSource::Independent);
        CHECK_FALSE(fresh.process.initialized());
    }
    SECTION("A planned job keeps its cascade unless its printer changes the process preset")
    {
        const auto target = process.derive({Kind::Printer});
        auto job = plates.setups[0];
        JobSetupSource replan{Kind::Replan, job, {}, target};
        auto placed = process.derive(replan);
        CHECK(placed.config == job.config);
        CHECK(placed.process.base() == job.process.base());
        CHECK(placed.process.source() == ProcessSource::Independent);

        auto printer = on_printer(job.config, "Printer B");
        replan.printer = printer;
        placed = process.derive(replan);
        CHECK(placed.config.opt_string("printer_settings_id") == "Printer B");
        CHECK(placed.process.base() == job.process.base());

        auto other = Test::install_preset(plates, "Other", values("wall_loops", new ConfigOptionInt(4)));
        other.set_key_value("wall_loops", new ConfigOptionInt(6));
        replan.printer = other;
        placed = process.derive(replan);
        CHECK(placed.process.base().opt_int("wall_loops") == 4);
        CHECK(placed.process.overrides().opt_int("wall_loops") == 6);
        CHECK_FALSE(placed.process.overrides().has("top_shell_layers"));
    }
}

TEST_CASE("A saved catalog is checked against the project's stages and links", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    plates.add(on_printer(Test::install_preset(plates, "Normal"), "Printer A"));
    ProjectProcessSettings process{plates};
    REQUIRE(process.apply(process.prepare_share(0, "Production")));
    const auto saved = process.saved_catalog();
    const std::vector<const PlatePrintSetup*> setups{&plates.setups[0]};
    CHECK(ProjectProcessSettings::read_catalog(saved, {}, setups).serialize() == process.catalog().serialize());
    CHECK_THROWS_AS(ProjectProcessSettings::read_catalog({}, {}, setups), RuntimeError);

    ProcessSettingsScopes staged;
    staged.stages["missing"].set_key_value("wall_loops", new ConfigOptionInt(3));
    CHECK_THROWS_AS(ProjectProcessSettings::read_catalog(staged.serialize(), {}, {}), RuntimeError);
    WorkspaceStage stage{"missing", "Stage", Vec2d::Zero()};
    CHECK_NOTHROW(ProjectProcessSettings::read_catalog(staged.serialize(), {stage}, {}));
    process.replace_catalog();
    CHECK(process.saved_catalog().empty());
}

namespace {
// A plate's effective settings: its config with every value its cascade resolves to.
DynamicPrintConfig effective(const PlatePrintSetup& setup)
{
    auto result = setup.config;
    result.apply(setup.process.base());
    result.apply(setup.process.overrides());
    return result;
}

// A printer's complete settings, as a preset bundle builds them: every plate setting has its default.
DynamicPrintConfig complete(const std::string& printer)
{
    auto config = on_printer(DynamicPrintConfig::full_print_config(), printer);
    for (const auto& key : plate_process_edit_keys()) config.option(key, true);
    return config;
}

// A printer with the process preset it would select, which matches none of a plate's own values.
DynamicPrintConfig printer_b()
{
    auto config = complete("Printer B");
    config.set_key_value("print_settings_id", new ConfigOptionString("Standard B"));
    return config;
}

std::set<std::string> as_set(const std::vector<std::string>& keys) { return {keys.begin(), keys.end()}; }

bool any_filament(const std::string&) { return true; }
} // namespace

TEST_CASE("Every setting a plate keeps as its own has one rule for moving to another printer", "[ProjectProcessSettings]")
{
    std::map<std::string, int> rows;
    for (const auto& rule : printer_change_rules()) ++rows[rule.first];
    for (const auto& key : plate_process_edit_keys()) {
        INFO(key);
        const auto row = rows.find(key);
        REQUIRE(row != rows.end());
        CHECK(row->second == 1);
    }
    for (const auto& row : rows) {
        INFO(row.first);
        CHECK(contains(plate_process_edit_keys(), row.first));
    }
}

TEST_CASE("An imported plate moved to another printer keeps how the part prints and resets the printer's tuning",
          "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    ProjectProcessSettings process{plates};
    PlatePrintSetup source;
    source.config = complete("Printer A");
    source.config.set_key_value("print_settings_id", new ConfigOptionString("Standard A"));
    // How the part should print.
    source.config.set_key_value("wall_loops", new ConfigOptionInt(4));
    source.config.set_key_value("sparse_infill_density", new ConfigOptionPercent(35));
    source.config.set_key_value("enable_support", new ConfigOptionBool(true));
    source.config.set_key_value("brim_width", new ConfigOptionFloat(6));
    source.config.set_key_value("seam_position", new ConfigOptionEnum<SeamPosition>(spRear));
    source.config.set_key_value("layer_height", new ConfigOptionFloat(0.16));
    // What printer A was tuned for.
    source.config.set_key_value("outer_wall_line_width", new ConfigOptionFloatOrPercent(0.45, false));
    source.config.set_key_value("outer_wall_flow_ratio", new ConfigOptionFloat(0.95));
    source.config.set_key_value("accel_to_decel_factor", new ConfigOptionPercent(30));
    source.config.set_key_value("slow_down_layers", new ConfigOptionInt(3));

    const auto imported = process.derive({JobSetupSource::Kind::Import, source});
    REQUIRE(imported.process.overrides().has("outer_wall_flow_ratio"));
    const auto review = review_printer_change(effective(imported), printer_b(), any_filament);

    CHECK(as_set(review.kept) == std::set<std::string>{"wall_loops", "sparse_infill_density", "enable_support", "brim_width",
                                                        "seam_position", "layer_height"});
    CHECK(as_set(review.reset) ==
          std::set<std::string>{"outer_wall_line_width", "outer_wall_flow_ratio", "accel_to_decel_factor", "slow_down_layers"});
    CHECK(review.invalid.empty());
    CHECK(review.filaments.empty());
}

TEST_CASE("Assigning another printer to an opened plate is reviewed as importing it is", "[ProjectProcessSettings]")
{
    Test::ProcessPlates plates;
    // The project's process preset is installed, so its values are not the plate's edits.
    DynamicPrintConfig preset_values;
    preset_values.set_key_value("sparse_infill_pattern", new ConfigOptionEnum<InfillPattern>(ipGyroid));
    preset_values.set_key_value("outer_wall_line_width", new ConfigOptionFloatOrPercent(0.42, false));
    auto opened = on_printer(Test::install_preset(plates, "Standard A", preset_values), "Printer A");
    opened.set_key_value("wall_loops", new ConfigOptionInt(5));
    opened.set_key_value("print_flow_ratio", new ConfigOptionFloat(0.97));
    plates.add(opened);
    ProjectProcessSettings process{plates};
    const auto own = process.setup(0).process.overrides();
    REQUIRE(own.has("wall_loops"));
    REQUIRE_FALSE(own.has("sparse_infill_pattern"));

    auto open_values = opened;
    open_values.apply(resolved(process, 0));
    const auto imported = process.derive({JobSetupSource::Kind::Import, plates.setups[0]});
    const auto from_open = review_printer_change(open_values, printer_b(), any_filament);
    const auto from_import = review_printer_change(effective(imported), printer_b(), any_filament);

    CHECK(as_set(from_open.kept) == std::set<std::string>{"sparse_infill_pattern", "wall_loops"});
    CHECK(as_set(from_open.reset) == std::set<std::string>{"outer_wall_line_width", "print_flow_ratio"});
    CHECK(from_import.kept == from_open.kept);
    CHECK(from_import.reset == from_open.reset);
    CHECK(from_import.invalid == from_open.invalid);
}

TEST_CASE("A kept value the new printer cannot take is reported without being corrected", "[ProjectProcessSettings]")
{
    // A plate from a 0.6 mm nozzle printer, moved to a 0.4 mm nozzle that prints layers up to 0.28 mm.
    auto plate = complete("Printer A");
    plate.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.6}));
    plate.set_key_value("layer_height", new ConfigOptionFloat(0.32));
    plate.set_key_value("line_width", new ConfigOptionFloatOrPercent(0.62, false));
    auto printer = printer_b();
    printer.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));
    printer.set_key_value("max_layer_height", new ConfigOptionFloats({0.28}));

    const auto review = review_printer_change(plate, printer, any_filament);
    CHECK(contains(review.kept, "layer_height"));
    REQUIRE(review.invalid.count("layer_height") == 1);
    CHECK_FALSE(review.invalid.at("layer_height").empty());
    // A reset value takes the new printer's own, so the plate's old width is no problem.
    CHECK(contains(review.reset, "line_width"));
    CHECK(review.invalid.count("line_width") == 0);
}

TEST_CASE("Assigning a plate's own printer and nozzle again changes nothing", "[ProjectProcessSettings]")
{
    auto plate = complete("Printer A");
    plate.set_key_value("wall_loops", new ConfigOptionInt(6));
    plate.set_key_value("print_flow_ratio", new ConfigOptionFloat(0.9));
    plate.set_key_value("filament_settings_id", new ConfigOptionStrings({"PLA @Printer A"}));
    // The printer's process preset differs from the plate's values.
    auto printer = complete("Printer A");
    bool asked = false;
    const auto unusable = [&asked](const std::string&) {
        asked = true;
        return false;
    };

    CHECK(review_printer_change(plate, printer, unusable).empty());
    CHECK_FALSE(asked);

    // Another nozzle on the same printer profile is another printer.
    printer.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.6}));
    const auto review = review_printer_change(plate, printer, unusable);
    CHECK(contains(review.kept, "wall_loops"));
    CHECK(contains(review.reset, "print_flow_ratio"));
    CHECK(review.filaments == std::vector<size_t>{0});
}

TEST_CASE("Filaments the new printer cannot use are listed by slot", "[ProjectProcessSettings]")
{
    auto plate = complete("Printer A");
    plate.set_key_value("filament_settings_id", new ConfigOptionStrings({"PLA @Printer A", "Generic PETG", "PLA @Printer A"}));

    const auto review = review_printer_change(plate, printer_b(), [](const std::string& name) { return name == "Generic PETG"; });
    CHECK(review.filaments == std::vector<size_t>{0, 2});
    CHECK(review.kept.empty());
    CHECK(review.reset.empty());
}
