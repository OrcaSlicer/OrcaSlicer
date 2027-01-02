#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/file_status.hpp>
#include <catch2/catch_all.hpp>

#include <algorithm>
#include <chrono>
#include <boost/filesystem.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>
#include <cstddef>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <new>
#include <nlohmann/json.hpp>
#include <shared_mutex>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/IMEXHelpers.hpp"
#include "libslic3r/ParallelResolve.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "libslic3r/PrinterBedAssets.hpp"

#include "test_utils.hpp"

#include <iostream>
#include <initializer_list>
#include <vector>
#include <string>
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Preset.hpp"
#include <utility>
#include "libslic3r/Config.hpp"
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include "libslic3r/libslic3r.h"
#include "libslic3r/PublishSettings.hpp"
#include <set>
#include "libslic3r/TriangleSelector.hpp"
#include <iterator>
#include <miniz.h>

#ifndef _WIN32
#include <unistd.h> // geteuid
#endif

using namespace Slic3r;

namespace {

namespace fs = boost::filesystem;

// Whether a key is listed in a vector of keys (published_keys / skipped_keys).
bool contains_key(const std::vector<std::string> &keys, const std::string &key)
{
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

void check_double_vector(const std::vector<double> &actual, std::initializer_list<double> expected)
{
    REQUIRE(actual.size() == expected.size());
    size_t index = 0;
    for (double value : expected)
        REQUIRE_THAT(actual[index++], Catch::Matchers::WithinAbs(value, 1e-6));
}

void write_print_preset(const DynamicPrintConfig &default_config, const fs::path &file, const std::string &name, const std::string &inherits = {})
{
    DynamicPrintConfig config(default_config);
    config.option<ConfigOptionString>("print_settings_id", true)->value = name;
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = inherits;

    fs::create_directories(file.parent_path());
    config.save_to_json(file.string(), name, "User", "1.0.0");
}

// Write a preset json carrying a name and an "inherits" value, using the given collection's
// default config so it loads back into that collection. Works for any preset type.
void write_preset_with_inherits(const DynamicPrintConfig &default_config, const fs::path &file,
                                const std::string &name, const std::string &inherits)
{
    DynamicPrintConfig config(default_config);
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = inherits;

    fs::create_directories(file.parent_path());
    config.save_to_json(file.string(), name, "User", "1.0.0");
}

// A user preset file stating nothing but the preset it inherits, so every value it
// ends up with came from resolving that parent.
void write_minimal_child(const fs::path &file, const std::string &name, const std::string &inherits)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file.string())
        << R"({"type":"process","name":")" << name << R"(","from":"User","version":"1.0.0","inherits":")"
        << inherits << R"("})";
}

// Add an in-memory preset (no file) with the given inherits value (empty => root preset).
Preset &add_inmemory_preset(PresetCollection &coll, const std::string &name, const std::string &inherits = {})
{
    DynamicPrintConfig config(coll.default_preset().config);
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = inherits;
    return coll.load_preset(std::string(), name, config, /*select=*/false);
}

// Mark an already-loaded preset as renamed from one or more former names.
void set_renamed_from(PresetCollection &coll, const std::string &preset_name, std::vector<std::string> old_names)
{
    for (auto it = coll.begin(); it != coll.end(); ++it)
        if (it->name == preset_name)
            it->renamed_from = std::move(old_names);
}

// A single-slot PLA file config for the published-material load tests (mirrors what the GUI
// builds from a 3mf's project settings before load_config_model).
DynamicPrintConfig published_pla_file_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75 };
    config.opt<ConfigOptionInts>("filament_self_index")->values = { 1 };
    config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard" };
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
    config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA" };
    config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic" };
    config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99" };
    config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9 };
    return config;
}

// A standalone print preset collection that exposes the protected rename-map builder, so a
// renamed_from scenario can be set up without the full system-profile load pipeline.
// (PresetCollection is non-copyable - it holds a mutex - so it is constructed directly with
// the same type/keys/defaults PresetBundle uses for its print collection.)
struct RenameTestCollection : public PresetCollection
{
    RenameTestCollection()
        : PresetCollection(Preset::TYPE_PRINT, Preset::print_options(),
                           static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()))
    {}
    using PresetCollection::update_map_system_profile_renamed;
};

struct ScopedPresetDataDir
{
    ScopedTemporaryDir tmp{"orca-local-bundle-reload"};
    std::string        previous{data_dir()};

    ScopedPresetDataDir() { set_data_dir(tmp.path().string()); }
    ~ScopedPresetDataDir() { set_data_dir(previous); }

    fs::path bundle_dir(const std::string& id) const
    {
        return tmp.path() / PRESET_USER_DIR / DEFAULT_USER_FOLDER_NAME / PRESET_LOCAL_DIR / id;
    }
};

void write_bundle_metadata(const fs::path& bundle_dir, const std::string& id)
{
    fs::create_directories(bundle_dir);
    std::ofstream((bundle_dir / PRESET_BUNDLE_METADATA).string()) << "{\"id\":\"" << id << "\"}";
}

void write_print_preset_with_layer_height(const DynamicPrintConfig& default_config, const fs::path& file,
                                          const std::string& name, double layer_height)
{
    DynamicPrintConfig config(default_config);
    config.option<ConfigOptionString>("print_settings_id", true)->value = name;
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value.clear();
    config.option<ConfigOptionFloat>("layer_height", true)->value = layer_height;
    fs::create_directories(file.parent_path());
    config.save_to_json(file.string(), name, "User", "1.0.0");
}

double layer_height(const Preset& preset)
{
    return preset.config.option<ConfigOptionFloat>("layer_height")->value;
}

// The first copy snapshots the dirty edit; cloning that snapshot replays the edit after source loading.
// This exercises late failures and concurrent metadata updates without a production test hook.
struct ReloadEdit : ConfigOptionString
{
    std::function<void()> on_restore;
    bool copied = false;

    explicit ReloadEdit(std::function<void()> on_restore) : ConfigOptionString("dirty start gcode"), on_restore(std::move(on_restore)) {}

    ConfigOption* clone() const override
    {
        if (copied)
            on_restore();
        auto* copy   = new ReloadEdit(*this);
        copy->copied = true;
        return copy;
    }
};

void check_reload_state(const PresetBundle& bundle, const PresetBundle& before)
{
    const PresetCollection* actual[]   = {&bundle.prints, &bundle.filaments, &bundle.printers};
    const PresetCollection* expected[] = {&before.prints, &before.filaments, &before.printers};
    for (size_t i = 0; i < 3; ++i) {
        CAPTURE(i);
        CHECK(actual[i]->get_selected_preset_name() == expected[i]->get_selected_preset_name());
        CHECK(actual[i]->get_edited_preset().config == expected[i]->get_edited_preset().config);
        CHECK(actual[i]->get_edited_preset().is_dirty == expected[i]->get_edited_preset().is_dirty);
        REQUIRE(actual[i]->size() == expected[i]->size());
        for (size_t j = 0; j < actual[i]->size(); ++j) {
            const Preset& preset = actual[i]->get_presets()[j];
            const Preset& old    = expected[i]->get_presets()[j];
            CHECK(preset.name == old.name);
            CHECK(preset.config == old.config);
            CHECK(preset.bundle_id == old.bundle_id);
            CHECK(preset.is_compatible == old.is_compatible);
            CHECK(preset.is_visible == old.is_visible);
            CHECK(preset.is_dirty == old.is_dirty);
            CHECK(actual[i]->get_preset_name_by_alias(preset.alias) == expected[i]->get_preset_name_by_alias(old.alias));
        }
    }
    CHECK(bundle.filament_presets == before.filament_presets);
    CHECK(bundle.project_config == before.project_config);
}

struct LocalReloadFixture
{
    ScopedPresetDataDir data_dir;
    PresetBundle bundle;
    const std::string id     = "reload-target";
    const fs::path directory = data_dir.bundle_dir(id);
    const std::string prefix = std::string(PRESET_LOCAL_DIR) + "/" + id + "/";
    std::string error;

    LocalReloadFixture()
    {
        write_bundle_metadata(directory, id);
        write_print_preset_with_layer_height(bundle.prints.default_preset().config, directory / PRESET_PRINT_NAME / "Print.json", "Print",
                                             0.20);
        write_preset_with_inherits(bundle.filaments.default_preset().config, directory / PRESET_FILAMENT_NAME / "Filament.json", "Filament",
                                   "");
        write_preset_with_inherits(bundle.printers.default_preset().config, directory / PRESET_PRINTER_NAME / "Printer.json", "Printer", "");
        REQUIRE(bundle.reload_local_bundle("", id, &error));
        bundle.prints.select_preset_by_name(prefix + "Print", true);
        bundle.filaments.select_preset_by_name(prefix + "Filament", true);
        bundle.printers.select_preset_by_name(prefix + "Printer", true);
        bundle.filament_presets = {prefix + "Filament"};
        bundle.update_compatible(PresetSelectCompatibleType::Never);
    }

    void change_sources()
    {
        write_print_preset_with_layer_height(bundle.prints.default_preset().config, directory / PRESET_PRINT_NAME / "Print.json", "Print",
                                             0.30);
        write_preset_with_inherits(bundle.filaments.default_preset().config, directory / PRESET_FILAMENT_NAME / "Added Filament.json",
                                   "Added Filament", "");
        write_preset_with_inherits(bundle.printers.default_preset().config, directory / PRESET_PRINTER_NAME / "Added Printer.json",
                                   "Added Printer", "");
        std::ofstream((directory / PRESET_BUNDLE_METADATA).string()) << "{\"id\":\"" << id << "\",\"version\":\"2.0.0\"}";
    }
};

} // namespace

TEST_CASE("Preset identity is canonicalized from load path", "[Preset][Identity]")
{
    ScopedTemporaryDir         temp_dir;
    PresetBundle               bundle;
    PresetsConfigSubstitutions substitutions;

    write_print_preset(bundle.prints.default_preset().config, temp_dir.path() / PRESET_PRINT_NAME / "User.json", "User");
    write_print_preset(bundle.prints.default_preset().config, temp_dir.path() / PRESET_LOCAL_DIR / "bundle-1" / PRESET_PRINT_NAME / "LocalBundle.json", "LocalBundle");
    write_print_preset(bundle.prints.default_preset().config, temp_dir.path() / PRESET_SUBSCRIBED_DIR / "remote-1" / PRESET_PRINT_NAME / "Subscribed.json", "Subscribed");

    bundle.prints.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    bundle.prints.load_presets((temp_dir.path() / PRESET_LOCAL_DIR / "bundle-1").string(), PRESET_PRINT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    bundle.prints.load_presets((temp_dir.path() / PRESET_SUBSCRIBED_DIR / "remote-1").string(), PRESET_PRINT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);

    const Preset *root_user = bundle.prints.find_preset("User");
    REQUIRE(root_user != nullptr);
    CHECK(root_user->name == "User");
    CHECK_FALSE(root_user->is_from_bundle());

    const Preset *local_bundle = bundle.prints.find_preset("_local/bundle-1/LocalBundle");
    REQUIRE(local_bundle != nullptr);
    CHECK(local_bundle->name == "_local/bundle-1/LocalBundle");
    CHECK(local_bundle->is_from_bundle());

    const Preset *subscribed = bundle.prints.find_preset("_subscribed/remote-1/Subscribed");
    REQUIRE(subscribed != nullptr);
    CHECK(subscribed->name == "_subscribed/remote-1/Subscribed");
    CHECK(subscribed->is_from_bundle());
}

TEST_CASE("Legacy bundle import without bundle metadata stays in the user preset directory", "[Preset][Identity]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle  bundle;

    PresetsConfigSubstitutions substitutions;
    std::vector<std::string>   result;
    int                        overwrite = 0;
    std::string                file      = (temp_dir.path() / "legacy-bundle" / "Imported.json").string();
    const fs::path             user_root = temp_dir.path() / "user";

    write_print_preset(bundle.prints.default_preset().config, file, "Imported");
    fs::create_directories(user_root);
    bundle.prints.update_user_presets_directory(user_root.string(), PRESET_PRINT_NAME);

    REQUIRE(bundle.import_json_presets(
        substitutions,
        file,
        [](std::string const &) { return 1; },
        ForwardCompatibilitySubstitutionRule::Disable,
        overwrite,
        result));

    const Preset *imported = bundle.prints.find_preset("Imported");
    REQUIRE(imported != nullptr);
    CHECK(imported->name == "Imported");
    CHECK(imported->bundle_id.empty());
    CHECK_FALSE(imported->is_from_bundle());
    // Detached user presets (no inherits) are saved in the "base" subfolder of the user preset root.
    CHECK(fs::equivalent(fs::path(imported->file).parent_path().parent_path(), user_root / PRESET_PRINT_NAME));
}

TEST_CASE("Current vendor type tolerates missing printer model", "[Preset][Bundle]")
{
    PresetBundle bundle;

    VendorProfile orca_vendor; orca_vendor.id = "ORCA";
    VendorProfile::PrinterModel model;
    model.name = "Orca Test";
    orca_vendor.models.emplace_back(model);
    bundle.vendors.emplace("ORCA", std::move(orca_vendor));

    bundle.printers.get_edited_preset().config.erase("printer_model");

    CHECK(bundle.get_current_vendor_type() == VendorType::Unknown);
}

TEST_CASE("A malformed entry in a vendor's preset list is counted, not thrown", "[Preset][Bundle]")
{
    ScopedTemporaryDir dir;

    // A bare number where the list wants an object. An array element has no key,
    // so reporting one as if it did throws nlohmann's invalid_iterator - which is
    // not a parse_error, and escapes the catch around the vendor profile parse.
    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","process_list":[123,)"
        << R"({"name":"0.20mm Standard @Acme","sub_path":"process/standard.json"}]})";
    fs::create_directories(dir.path() / "Acme" / "process");
    std::ofstream((dir.path() / "Acme" / "process" / "standard.json").string())
        << R"({"type":"process","name":"0.20mm Standard @Acme","from":"system",)"
        << R"("instantiation":"true","layer_height":"0.2"})";

    PresetBundle bundle;
    size_t       loaded = 0;
    REQUIRE_NOTHROW(loaded = bundle.load_vendor_configs_from_json(
                        dir.path().string(), "Acme", PresetBundle::LoadSystem,
                        ForwardCompatibilitySubstitutionRule::EnableSilent).second);

    CHECK(bundle.error_count() > 0);   // the malformed element was counted
    CHECK(loaded == 1);                // the well-formed one beside it still loaded
}

TEST_CASE("Printer extruder count tolerates missing nozzle diameter", "[Preset][Bundle]")
{
    PresetBundle bundle;
    DynamicPrintConfig& config = bundle.printers.get_edited_preset().config;

    config.erase("nozzle_diameter");
    CHECK(bundle.get_printer_extruder_count() == 1);

    config.set_key_value("nozzle_diameter", new ConfigOptionFloats());
    CHECK(bundle.get_printer_extruder_count() == 1);

    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({ 0.4, 0.6 }));
    CHECK(bundle.get_printer_extruder_count() == 2);
}

// A filament slot is not a tool: a printer may run fewer materials than it has extruders (an
// unused tool) or more (several materials feeding one path). Only an empty list is seeded, so a
// saved or imported list of any positive length survives a printer change unchanged.
TEST_CASE("Filament slots are independent of the printer's extruder count", "[Preset][Bundle]")
{
    PresetBundle        bundle;
    DynamicPrintConfig &printer_config = bundle.printers.get_edited_preset().config;
    printer_config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.4, 0.4, 0.4};
    printer_config.option<ConfigOptionBool>("single_extruder_multi_material", true)->value = false;
    add_inmemory_preset(bundle.filaments, "My PLA");

    SECTION("fewer slots than extruders are kept") {
        bundle.filament_presets.assign(2, "My PLA");
        bundle.update_filament_count();
        bundle.update_multi_material_filament_presets();
        CHECK(bundle.filament_presets.size() == 2);
    }
    SECTION("more slots than extruders are kept") {
        bundle.filament_presets.assign(5, "My PLA");
        bundle.update_filament_count();
        bundle.update_multi_material_filament_presets();
        CHECK(bundle.filament_presets.size() == 5);
    }
    SECTION("an empty list is seeded with one usable slot") {
        bundle.filament_presets.clear();
        bundle.update_filament_count();
        REQUIRE(bundle.filament_presets.size() == 1);
        CHECK(bundle.filaments.find_preset(bundle.filament_presets.front(), false) != nullptr);
    }
}

// Mixed filament slots sit after the physical ones, and their preset is whatever was last when the mix was made.
TEST_CASE("A new filament slot copies the last physical filament, not a mixed one", "[Preset][Bundle][Regression]")
{
    PresetBundle bundle;
    add_inmemory_preset(bundle.filaments, "PLA A");
    add_inmemory_preset(bundle.filaments, "PLA B");
    bundle.filament_presets = {"PLA A", "PLA B", "PLA A"};
    bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values = {"#FF0000", "#00FF00", "#808000"};
    bundle.project_config.option<ConfigOptionBools>("filament_is_mixed", true)->values = {false, false, true};

    bundle.set_num_filaments(4);

    REQUIRE(bundle.filament_presets.size() == 4);
    CHECK(bundle.filament_presets[3] == "PLA B");
}

TEST_CASE("A preset bundle builds its full config before its presets load", "[Preset][Bundle][Regression]")
{
    PresetBundle bundle;
    REQUIRE(bundle.filament_presets.empty());
    bundle.filaments.get_edited_preset().config.set_key_value("filament_type", new ConfigOptionStrings({ "PETG" }));

    const DynamicPrintConfig config = bundle.full_config();

    REQUIRE(config.has("filament_type"));
    CHECK(config.option<ConfigOptionStrings>("filament_type")->values == std::vector<std::string>{ "PETG" });
}

TEST_CASE("The full config of a printer with lane_feeds sets the filament map and keeps the project's map mode", "[Preset][Bundle][LaneFeeds]")
{
    PresetBundle bundle;
    add_inmemory_preset(bundle.filaments, "PLA A");
    bundle.filament_presets.assign(5, "PLA A");
    bundle.printers.get_edited_preset().config.set_deserialize_strict(
        {{"nozzle_diameter", "0.4,0.4,0.4,0.4"}, {"single_extruder_multi_material", "0"}, {"lane_feeds", "1,1,2,3,4"}});
    bundle.project_config.set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmAutoForFlush));

    std::vector<Preset> filaments(5, *bundle.filaments.find_preset("PLA A"));
    const bool calibration = GENERATE(false, true);
    CAPTURE(calibration);
    const DynamicPrintConfig config = calibration
        ? PresetBundle::construct_full_config(bundle.printers.get_edited_preset(), bundle.prints.get_edited_preset(),
                                              bundle.project_config, filaments, false, std::nullopt)
        : bundle.full_config_secure();

    CHECK(config.option<ConfigOptionInts>("filament_map")->values == std::vector<int>{1, 1, 2, 3, 4});
    CHECK(config.option("filament_map_mode")->getInt() == int(fmmAutoForFlush));
}

// A per-variant key that no profile in the chain sets keeps the length of the one-nozzle root. The
// inherited printer must still have a value for every variant in its own variant list.
TEST_CASE("An inherited printer's per-variant values cover every variant it lists", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path     root    = dir.path() / "profiles";
    const fs::path     machine = root / "Acme" / "machine";
    fs::create_directories(machine);
    std::ofstream((root / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme",)"
        << R"("machine_model_list":[{"name":"Acme One","sub_path":"machine/model.json"}],"machine_list":[)"
        << R"({"name":"fdm_acme_root","sub_path":"machine/root.json"},)"
        << R"({"name":"fdm_acme_common","sub_path":"machine/common.json"},)"
        << R"({"name":"Acme Printer","sub_path":"machine/printer.json"}]})";
    std::ofstream((machine / "model.json").string())
        << R"({"type":"machine_model","name":"Acme One","nozzle_diameter":"0.4"})";
    std::ofstream((machine / "root.json").string())
        << R"({"type":"machine","name":"fdm_acme_root","from":"system","instantiation":"false","nozzle_diameter":["0.4"]})";
    std::ofstream((machine / "common.json").string())
        << R"({"type":"machine","name":"fdm_acme_common","from":"system","instantiation":"false","inherits":"fdm_acme_root",)"
        << R"("nozzle_diameter":["0.4","0.4"],"extruder_type":["Direct Drive","Direct Drive"],)"
        << R"("extruder_variant_list":["Direct Drive Standard,Direct Drive High Flow","Direct Drive Standard,Direct Drive High Flow"],)"
        << R"("printer_extruder_id":["1","1","2","2"],)"
        << R"("printer_extruder_variant":["Direct Drive Standard","Direct Drive High Flow","Direct Drive Standard","Direct Drive High Flow"]})";
    std::ofstream((machine / "printer.json").string())
        << R"({"type":"machine","name":"Acme Printer","from":"system","instantiation":"true","inherits":"fdm_acme_common",)"
        << R"("printer_model":"Acme One","printer_variant":"0.4"})";

    PresetBundle bundle;
    REQUIRE_NOTHROW(bundle.load_vendor_configs_from_json(root.string(), "Acme", PresetBundle::LoadSystem,
                                                         ForwardCompatibilitySubstitutionRule::EnableSilent));

    const Preset *printer = bundle.printers.find_preset("Acme Printer");
    REQUIRE(printer != nullptr);
    const size_t variant_count = printer->config.option<ConfigOptionStrings>("printer_extruder_variant")->values.size();
    REQUIRE(variant_count > 1);
    CHECK(printer->config.option<ConfigOptionFloats>("travel_slope")->values.size() == variant_count);
}

namespace {
// A receiver with the given extruder numbers and variant list. nozzles holds the NozzleVolumeType in use on each extruder.
void set_receiver_layout(DynamicPrintConfig &printer, DynamicPrintConfig &project, const std::vector<int> &ids,
                         const std::vector<std::string> &variants, const std::vector<int> &nozzles)
{
    printer.set_key_value("nozzle_diameter", new ConfigOptionFloats(std::vector<double>(nozzles.size(), 0.4)));
    printer.set_key_value("extruder_type", new ConfigOptionEnumsGeneric(std::vector<int>(nozzles.size(), etDirectDrive)));
    printer.set_key_value("printer_extruder_id", new ConfigOptionInts(ids));
    printer.set_key_value("printer_extruder_variant", new ConfigOptionStrings(variants));
    project.set_key_value("nozzle_volume_type", new ConfigOptionEnumsGeneric(nozzles));
}

const std::vector<std::string> h2c_variants = {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive E3D High Flow",
                                               "Direct Drive Standard", "Direct Drive High Flow"};
const std::vector<int> h2c_ids = {1, 1, 1, 2, 2};
} // namespace

// The author's right Standard nozzle (index 3) lands on the receiver's extruder 2, whichever index that
// extruder has in the receiver's own layout.
TEST_CASE("A published printer key lands on the receiver's extruder with the same number", "[Preset][Bundle]")
{
    DynamicPrintConfig printer, project;
    set_receiver_layout(printer, project, {1, 1, 2, 2, 3, 3, 4, 4},
                        {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow",
                         "Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"},
                        {nvtStandard, nvtStandard, nvtStandard, nvtStandard});
    const PublishedExtruderLayout author{h2c_ids, h2c_variants};

    CHECK(resolve_published_extruder_slot(author, 0, printer, project) == 0);
    CHECK(resolve_published_extruder_slot(author, 3, printer, project) == 2);
}

TEST_CASE("A published printer key skips when the receiver's extruder runs the other nozzle type", "[Preset][Bundle]")
{
    DynamicPrintConfig printer, project;
    set_receiver_layout(printer, project, {1, 1, 2, 2, 3, 3, 4, 4},
                        {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow",
                         "Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"},
                        {nvtStandard, nvtHighFlow, nvtStandard, nvtStandard});
    const PublishedExtruderLayout author{h2c_ids, h2c_variants};

    CHECK(resolve_published_extruder_slot(author, 3, printer, project) == -1);
    CHECK(resolve_published_extruder_slot(author, 4, printer, project) == 3);
}

TEST_CASE("A published printer key lands on the extruder with its own number on a one-variant-per-extruder receiver", "[Preset][Bundle]")
{
    DynamicPrintConfig printer, project;
    set_receiver_layout(printer, project, {1, 2, 3, 4},
                        {"Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"},
                        {nvtStandard, nvtStandard, nvtStandard, nvtStandard});
    const PublishedExtruderLayout author{h2c_ids, h2c_variants};

    CHECK(resolve_published_extruder_slot(author, 0, printer, project) == 0);
    CHECK(resolve_published_extruder_slot(author, 3, printer, project) == 1);
}

TEST_CASE("A published printer key is skipped when the receiver has no extruder with its number", "[Preset][Bundle]")
{
    DynamicPrintConfig printer, project;
    set_receiver_layout(printer, project, {1}, {"Direct Drive Standard"}, {nvtStandard});
    const PublishedExtruderLayout author{h2c_ids, h2c_variants};

    CHECK(resolve_published_extruder_slot(author, 0, printer, project) == 0);
    CHECK(resolve_published_extruder_slot(author, 3, printer, project) == -1);
}

TEST_CASE("A published printer key is skipped when the receiver's extruder does not offer its nozzle type", "[Preset][Bundle]")
{
    DynamicPrintConfig printer, project;
    set_receiver_layout(printer, project, {1, 1, 2, 2},
                        {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"},
                        {nvtStandard, nvtStandard});
    const PublishedExtruderLayout author{h2c_ids, h2c_variants};

    CHECK(resolve_published_extruder_slot(author, 2, printer, project) == -1);
}

// The process layout is resolved against the receiver's print_extruder_id / print_extruder_variant.
TEST_CASE("A published process key lands on the receiver's extruder with the same number", "[Preset][Bundle]")
{
    DynamicPrintConfig printer, project, process;
    set_receiver_layout(printer, project, {1, 2}, {"Direct Drive Standard", "Direct Drive Standard"}, {nvtStandard, nvtStandard});
    process.set_key_value("print_extruder_id", new ConfigOptionInts({1, 1, 2, 2}));
    process.set_key_value("print_extruder_variant",
                          new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"}));
    const PublishedExtruderLayout author{{1, 1, 2, 2},
                                         {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"}};

    CHECK(resolve_published_extruder_slot(author, 2, printer, project, process, "print_extruder_id", "print_extruder_variant") == 2);
    CHECK(resolve_published_extruder_slot(author, 1, printer, project, process, "print_extruder_id", "print_extruder_variant") == -1);
}

TEST_CASE("A published process key is skipped when the receiver has no extruder with its number", "[Preset][Bundle]")
{
    DynamicPrintConfig printer, project, process;
    set_receiver_layout(printer, project, {1}, {"Direct Drive Standard"}, {nvtStandard});
    process.set_key_value("print_extruder_id", new ConfigOptionInts({1, 1, 2, 2}));
    process.set_key_value("print_extruder_variant",
                          new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"}));
    const PublishedExtruderLayout author{{1, 1, 2, 2},
                                         {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"}};

    CHECK(resolve_published_extruder_slot(author, 2, printer, project, process, "print_extruder_id", "print_extruder_variant") == -1);
}

TEST_CASE("Reloading one local bundle preserves unrelated and modified presets", "[Preset][Bundle]")
{
    using Catch::Matchers::WithinAbs;

    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;
    const std::string   id = "reload-target";
    const fs::path      bundle_dir = data_dir.bundle_dir(id);
    const fs::path      process_file = bundle_dir / PRESET_PRINT_NAME / "Managed Print.json";
    const std::string   target_name = std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Print";
    std::string         error;

    write_bundle_metadata(bundle_dir, id);
    write_print_preset_with_layer_height(bundle.prints.default_preset().config, process_file, "Managed Print", 0.20);
    write_preset_with_inherits(bundle.filaments.default_preset().config,
                               bundle_dir / PRESET_FILAMENT_NAME / "Managed Filament.json", "Managed Filament", "");
    write_preset_with_inherits(bundle.printers.default_preset().config,
                               bundle_dir / PRESET_PRINTER_NAME / "Managed Printer.json", "Managed Printer", "");

    REQUIRE(bundle.reload_local_bundle("", id, &error));
    const Preset* target = bundle.prints.find_preset(target_name, false, true);
    REQUIRE(target != nullptr);
    CHECK(target->bundle_id == id);
    CHECK_FALSE(target->is_user());
    REQUIRE(bundle.filaments.find_preset(std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Filament") != nullptr);
    REQUIRE(bundle.printers.find_preset(std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Printer") != nullptr);
    CHECK(bundle.prints.get_preset_name_by_alias("Managed Print") == target_name);
    CHECK(bundle.filaments.get_preset_name_by_alias("Managed Filament") ==
          std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Filament");
    CHECK(bundle.printers.get_preset_name_by_alias("Managed Printer") ==
          std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Printer");

    const std::string unrelated_name = add_inmemory_preset(bundle.prints, "Unrelated Process").name;
    bundle.prints.select_preset_by_name(unrelated_name, true);
    write_print_preset_with_layer_height(bundle.prints.default_preset().config, process_file, "Managed Print", 0.25);
    REQUIRE(bundle.reload_local_bundle("", id, &error));
    CHECK(bundle.prints.get_selected_preset_name() == unrelated_name);
    target = bundle.prints.find_preset(target_name, false, true);
    REQUIRE(target != nullptr);
    CHECK_THAT(layer_height(*target), WithinAbs(0.25, 1e-6));

    bundle.prints.select_preset_by_name(target_name, true);
    bundle.prints.get_edited_preset().config.option<ConfigOptionFloat>("layer_height", true)->value = 0.33;
    REQUIRE(bundle.prints.update_dirty());
    write_print_preset_with_layer_height(bundle.prints.default_preset().config, process_file, "Managed Print", 0.28);
    REQUIRE(bundle.reload_local_bundle("", id, &error));
    CHECK(bundle.prints.get_selected_preset_name() == target_name);
    CHECK_THAT(layer_height(bundle.prints.get_selected_preset()), WithinAbs(0.28, 1e-6));
    CHECK_THAT(layer_height(bundle.prints.get_edited_preset()), WithinAbs(0.33, 1e-6));
    CHECK(bundle.prints.current_is_dirty());

    std::ofstream(process_file.string()) << "not json";
    CHECK_FALSE(bundle.reload_local_bundle("", id, &error));
    CHECK(fs::exists(process_file));
    CHECK_THAT(layer_height(bundle.prints.get_selected_preset()), WithinAbs(0.28, 1e-6));
    CHECK_THAT(layer_height(bundle.prints.get_edited_preset()), WithinAbs(0.33, 1e-6));

    bundle.prints.discard_current_changes();
    REQUIRE(fs::remove_all(process_file.parent_path()) > 0);
    REQUIRE(bundle.reload_local_bundle("", id, &error));
    CHECK(bundle.prints.find_preset(target_name, false, true) == nullptr);
    CHECK(bundle.prints.get_selected_preset_name() != target_name);
    CHECK(bundle.filaments.find_preset(std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Filament") != nullptr);
    CHECK(bundle.printers.find_preset(std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Printer") != nullptr);

    const std::string filament_name = std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Filament";
    const std::string printer_name  = std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Printer";
    bundle.filaments.select_preset_by_name(filament_name, true);
    bundle.printers.select_preset_by_name(printer_name, true);
    bundle.filament_presets = { filament_name };
    REQUIRE(fs::remove_all(bundle_dir / PRESET_FILAMENT_NAME) > 0);
    REQUIRE(fs::remove_all(bundle_dir / PRESET_PRINTER_NAME) > 0);
    REQUIRE(bundle.reload_local_bundle("", id, &error));
    CHECK(bundle.filaments.get_selected_preset_name() != filament_name);
    CHECK(bundle.printers.get_selected_preset_name() != printer_name);
    REQUIRE(bundle.filament_presets.size() == 1);
    CHECK(bundle.filament_presets.front() != filament_name);
    CHECK(bundle.filaments.find_preset(bundle.filament_presets.front(), false) != nullptr);
}

TEST_CASE("Reloading a local bundle resolves a loaded parent preset", "[Preset][Bundle]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;
    const std::string   id = "inherited-target";
    const fs::path      bundle_dir = data_dir.bundle_dir(id);
    const std::string   parent_name = "Generic ABS @System";
    const std::string   target_name = std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Filament";
    std::string         error;

    add_inmemory_preset(bundle.filaments, parent_name);
    write_bundle_metadata(bundle_dir, id);
    write_preset_with_inherits(bundle.filaments.default_preset().config,
                               bundle_dir / PRESET_FILAMENT_NAME / "Managed Filament.json", "Managed Filament", parent_name);

    REQUIRE(bundle.reload_local_bundle("", id, &error));
    const Preset* target = bundle.filaments.find_preset(target_name, false, true);
    REQUIRE(target != nullptr);
    CHECK(target->inherits() == parent_name);
}

TEST_CASE("Reloading a local bundle rejects unsafe source and inheritance changes", "[Preset][Bundle]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;
    const std::string   id = "guarded-target";
    const fs::path      bundle_dir = data_dir.bundle_dir(id);
    const std::string   target_name = std::string(PRESET_LOCAL_DIR) + "/" + id + "/Managed Print";
    std::string         error;

    write_bundle_metadata(bundle_dir, id);
    write_print_preset_with_layer_height(bundle.prints.default_preset().config,
                                         bundle_dir / PRESET_PRINT_NAME / "Managed Print.json", "Managed Print", 0.20);
    REQUIRE(bundle.reload_local_bundle("", id, &error));

    add_inmemory_preset(bundle.prints, "External Child", target_name);
    CHECK_FALSE(bundle.reload_local_bundle("", id, &error));
    CHECK(error.find("External Child") != std::string::npos);
    CHECK(bundle.prints.find_preset(target_name, false, true) != nullptr);

    for (auto it = bundle.prints.begin(); it != bundle.prints.end(); ++it) {
        if (it->name == "External Child") {
            bundle.prints.erase(it);
            break;
        }
    }
    fs::remove_all(bundle_dir);
    CHECK_FALSE(bundle.reload_local_bundle("", id, &error));
    CHECK(bundle.prints.find_preset(target_name, false, true) != nullptr);
    CHECK_FALSE(bundle.reload_local_bundle("", "../outside", &error));
    CHECK(error == "Local bundle id must be a single path component");
    CHECK_FALSE(bundle.reload_local_bundle("../outside", id, &error));
    CHECK(error == "Preset folder must be a single path component");
#ifdef _WIN32
    CHECK_FALSE(bundle.reload_local_bundle("", "C:", &error));
    CHECK(error == "Local bundle id must be a single path component");
#endif
}

TEST_CASE("A failure while restoring dirty edits leaves the whole local bundle unchanged", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    bool restored = false;
    f.bundle.printers.get_edited_preset().config.set_key_value("machine_start_gcode", new ReloadEdit([&] {
                                                                   restored = true;
                                                                   throw std::bad_alloc();
                                                               }));
    f.bundle.printers.update_dirty();
    const PresetBundle before(f.bundle);
    const BundleMetadata metadata = f.bundle.bundles.m_bundles.at(f.id);
    const fs::path local_dir      = f.bundle.dir_user_presets_local;
    f.change_sources();

    CHECK_FALSE(f.bundle.reload_local_bundle("", f.id, &f.error));
    REQUIRE(restored);
    CHECK_THAT(f.error, Catch::Matchers::ContainsSubstring("Failed to reload"));
    check_reload_state(f.bundle, before);
    CHECK(f.bundle.dir_user_presets_local == local_dir);
    const auto& after = f.bundle.bundles.m_bundles.at(f.id);
    CHECK(after.version == metadata.version);
    CHECK(after.path == metadata.path);
    CHECK(after.bundle_type == metadata.bundle_type);
    CHECK(after.print_presets == metadata.print_presets);
    CHECK(after.filament_presets == metadata.filament_presets);
    CHECK(after.printer_presets == metadata.printer_presets);
    CHECK(fs::exists(f.directory / PRESET_FILAMENT_NAME / "Added Filament.json"));

    // The rejected staging state does not poison the next reload or leave locks held.
    f.bundle.printers.discard_current_changes();
    REQUIRE(f.bundle.reload_local_bundle("", f.id, &f.error));
    CHECK_THAT(layer_height(f.bundle.prints.get_selected_preset()), Catch::Matchers::WithinAbs(0.30, 1e-6));
}

TEST_CASE("A subscribed bundle registered during staging wins over the local reload", "[Preset][Bundle][Regression]")
{
    const bool replace_local_entry = GENERATE(false, true);
    LocalReloadFixture f;
    if (!replace_local_entry)
        f.bundle.bundles.m_bundles.erase(f.id);
    bool registered = false;
    f.bundle.printers.get_edited_preset().config.set_key_value("machine_start_gcode", new ReloadEdit([&] {
                                                                   // Finish a background metadata write after the initial local-source
                                                                   // check, before live commit.
                                                                   std::async(std::launch::async, [&] {
                                                                       BundleMetadata subscribed;
                                                                       subscribed.id            = f.id;
                                                                       subscribed.bundle_type   = BundleType::Subscribed;
                                                                       subscribed.is_subscribed = true;
                                                                       subscribed.version       = "9.0.0";
                                                                       std::unique_lock<std::shared_mutex> lock(f.bundle.bundles.RWMtx);
                                                                       f.bundle.bundles.m_bundles.insert_or_assign(f.id,
                                                                                                                   std::move(subscribed));
                                                                   }).get();
                                                                   registered = true;
                                                               }));
    f.bundle.printers.update_dirty();
    const PresetBundle before(f.bundle);
    f.change_sources();

    CHECK_FALSE(f.bundle.reload_local_bundle("", f.id, &f.error));
    REQUIRE(registered);
    CHECK_THAT(f.error, Catch::Matchers::ContainsSubstring("subscribed"));
    check_reload_state(f.bundle, before);
    const auto& metadata = f.bundle.bundles.m_bundles.at(f.id);
    CHECK(metadata.bundle_type == BundleType::Subscribed);
    CHECK(metadata.is_subscribed);
    CHECK(metadata.version == "9.0.0");
}

TEST_CASE("External compatible process references prevent local bundle replacement and removal", "[Preset][Bundle][Regression]")
{
    const bool edited_only = GENERATE(false, true);
    const bool remove      = GENERATE(false, true);
    LocalReloadFixture f;
    const std::string external_name = "External Filament";
    add_inmemory_preset(f.bundle.filaments, external_name);
    f.bundle.filaments.select_preset_by_name(external_name, true);
    Preset& dependent = edited_only ? f.bundle.filaments.get_edited_preset() : *f.bundle.filaments.find_preset(external_name, false, true);
    dependent.config.set_key_value("compatible_prints", new ConfigOptionStrings({f.prefix + "Print"}));
    if (!edited_only)
        f.bundle.filaments.select_preset_by_name(external_name, true);
    f.bundle.filaments.update_dirty();
    f.bundle.filament_presets = {external_name};
    f.bundle.update_compatible(PresetSelectCompatibleType::Never);
    REQUIRE(f.bundle.filaments.get_edited_preset().is_compatible);
    const PresetBundle before(f.bundle);
    if (remove)
        REQUIRE(fs::remove(f.directory / PRESET_PRINT_NAME / "Print.json"));
    else
        f.change_sources();

    CHECK_FALSE(f.bundle.reload_local_bundle("", f.id, &f.error));
    CHECK_THAT(f.error, Catch::Matchers::ContainsSubstring(external_name));
    check_reload_state(f.bundle, before);
    CHECK(f.bundle.bundles.m_bundles.at(f.id).print_presets == std::vector<std::string>{f.prefix + "Print"});
}

TEST_CASE("External compatible printer references prevent local bundle replacement and removal", "[Preset][Bundle][Regression]")
{
    const bool filament    = GENERATE(false, true);
    const bool edited_only = GENERATE(false, true);
    const bool remove      = GENERATE(false, true);
    LocalReloadFixture f;
    PresetCollection& collection    = filament ? f.bundle.filaments : f.bundle.prints;
    const std::string external_name = filament ? "External Filament" : "External Print";
    add_inmemory_preset(collection, external_name);
    collection.select_preset_by_name(external_name, true);
    Preset& dependent = edited_only ? collection.get_edited_preset() : *collection.find_preset(external_name, false, true);
    dependent.config.set_key_value("compatible_printers", new ConfigOptionStrings({f.prefix + "Printer"}));
    if (!edited_only)
        collection.select_preset_by_name(external_name, true);
    collection.update_dirty();
    if (filament)
        f.bundle.filament_presets = {external_name};
    f.bundle.update_compatible(PresetSelectCompatibleType::Never);
    REQUIRE(collection.get_edited_preset().is_compatible);
    const PresetBundle before(f.bundle);
    if (remove)
        REQUIRE(fs::remove(f.directory / PRESET_PRINTER_NAME / "Printer.json"));
    else
        f.change_sources();

    CHECK_FALSE(f.bundle.reload_local_bundle("", f.id, &f.error));
    CHECK_THAT(f.error, Catch::Matchers::ContainsSubstring(external_name));
    check_reload_state(f.bundle, before);
}

TEST_CASE("Local reload retains internal compatibility references and live vendor and calibration pointers", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    VendorProfile& vendor = f.bundle.vendors["TestVendor"];
    vendor.id             = "TestVendor";
    Preset& external      = add_inmemory_preset(f.bundle.filaments, "Vendor Filament");
    external.is_system    = true;
    external.vendor       = &vendor;
    f.bundle.set_calibrate_printer(f.prefix + "Printer");

    DynamicPrintConfig config(f.bundle.filaments.default_preset().config);
    config.set_key_value("compatible_prints", new ConfigOptionStrings({f.prefix + "Print"}));
    config.set_key_value("compatible_printers", new ConfigOptionStrings({f.prefix + "Printer"}));
    write_preset_with_inherits(config, f.directory / PRESET_FILAMENT_NAME / "Filament.json", "Filament", "");
    f.change_sources();
    REQUIRE(f.bundle.reload_local_bundle("", f.id, &f.error));
    CHECK(f.bundle.filaments.get_selected_preset_name() == f.prefix + "Filament");
    CHECK(f.bundle.filaments.get_edited_preset().is_compatible);
    CHECK(f.bundle.vendors.at("TestVendor").id == vendor.id);
    CHECK(f.bundle.filaments.find_preset("Vendor Filament")->vendor == &vendor);
    CHECK(f.bundle.calibrate_printer == f.bundle.printers.find_preset(f.prefix + "Printer"));
    CHECK(f.bundle.calibrate_filaments.count(f.bundle.filaments.find_preset("Vendor Filament")) == 1);
    CHECK(f.bundle.calibrate_filaments.count(f.bundle.filaments.find_preset(f.prefix + "Filament", false, true)) == 1);
}

TEST_CASE("Local reload preserves dirty filament and printer options over new source values", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    f.bundle.filaments.get_edited_preset().config.option<ConfigOptionFloats>("filament_flow_ratio")->values = {1.13};
    f.bundle.printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter")->values      = {0.6};
    f.bundle.filaments.update_dirty();
    f.bundle.printers.update_dirty();
    DynamicPrintConfig filament_config(f.bundle.filaments.get_selected_preset().config);
    filament_config.option<ConfigOptionFloats>("filament_flow_ratio")->values = {0.98};
    write_preset_with_inherits(filament_config, f.directory / PRESET_FILAMENT_NAME / "Filament.json", "Filament", "");
    DynamicPrintConfig printer_config(f.bundle.printers.get_selected_preset().config);
    printer_config.option<ConfigOptionFloats>("nozzle_diameter")->values = {0.8};
    write_preset_with_inherits(printer_config, f.directory / PRESET_PRINTER_NAME / "Printer.json", "Printer", "");

    REQUIRE(f.bundle.reload_local_bundle("", f.id, &f.error));
    check_double_vector(f.bundle.filaments.get_selected_preset().config.option<ConfigOptionFloats>("filament_flow_ratio")->values, {0.98});
    check_double_vector(f.bundle.filaments.get_edited_preset().config.option<ConfigOptionFloats>("filament_flow_ratio")->values, {1.13});
    check_double_vector(f.bundle.printers.get_selected_preset().config.option<ConfigOptionFloats>("nozzle_diameter")->values, {0.8});
    check_double_vector(f.bundle.printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter")->values, {0.6});
    CHECK(f.bundle.filaments.current_is_dirty());
    CHECK(f.bundle.printers.current_is_dirty());
}

TEST_CASE("Local reload rejects removal or rename of a dirty selected preset in every collection", "[Preset][Bundle][Regression]")
{
    const auto type   = GENERATE(Preset::TYPE_PRINT, Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER);
    const bool rename = GENERATE(false, true);
    LocalReloadFixture f;
    PresetCollection& collection = type == Preset::TYPE_PRINT    ? f.bundle.prints :
                                   type == Preset::TYPE_FILAMENT ? f.bundle.filaments :
                                                                   f.bundle.printers;
    const char* directory        = type == Preset::TYPE_PRINT    ? PRESET_PRINT_NAME :
                                   type == Preset::TYPE_FILAMENT ? PRESET_FILAMENT_NAME :
                                                                   PRESET_PRINTER_NAME;
    const std::string name       = type == Preset::TYPE_PRINT ? "Print" : type == Preset::TYPE_FILAMENT ? "Filament" : "Printer";
    const char* key              = type == Preset::TYPE_PRINT    ? "layer_height" :
                                   type == Preset::TYPE_FILAMENT ? "filament_flow_ratio" :
                                                                   "nozzle_diameter";
    collection.get_edited_preset().config.set_deserialize_strict(key, "0.37");
    collection.update_dirty();
    REQUIRE(collection.current_is_dirty());
    const PresetBundle before(f.bundle);
    REQUIRE(fs::remove(f.directory / directory / (name + ".json")));
    if (rename)
        write_preset_with_inherits(collection.default_preset().config, f.directory / directory / "Renamed.json", "Renamed", "");

    CHECK_FALSE(f.bundle.reload_local_bundle("", f.id, &f.error));
    CHECK_THAT(f.error, Catch::Matchers::ContainsSubstring("modified selected preset"));
    check_reload_state(f.bundle, before);
}

TEST_CASE("Local reload reconciles filament slots and purge volumes while retaining unrelated project options",
          "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    DynamicPrintConfig printer_config(f.bundle.printers.get_selected_preset().config);
    // A two-nozzle tool changer that carries a single material slot: the slot count is
    // independent of the nozzle count, so reloading must not pad the list to two.
    printer_config.option<ConfigOptionFloats>("nozzle_diameter")->values = {0.4, 0.4};
    printer_config.option<ConfigOptionBool>("single_extruder_multi_material", true)->value = false;
    write_preset_with_inherits(printer_config, f.directory / PRESET_PRINTER_NAME / "Printer.json", "Printer", "");
    f.bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values = {0.};
    f.bundle.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values = {111., 222.};
    f.bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values     = {0.75};
    f.bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values     = {"#123456"};
    const ConfigOption* colour                                                         = f.bundle.project_config.option("filament_colour");

    REQUIRE(f.bundle.reload_local_bundle("", f.id, &f.error));
    CHECK(f.bundle.filament_presets == std::vector<std::string>{f.prefix + "Filament"});
    check_double_vector(f.bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values, {0.75, 1.});
    check_double_vector(f.bundle.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values, {111., 222.});
    // One material across two nozzles: a 1x1 purge matrix per nozzle.
    check_double_vector(f.bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values, {0., 0.});
    CHECK(f.bundle.project_config.option("filament_colour") == colour);
    CHECK(f.bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{"#123456"});
}

TEST_CASE("Local reload rejects a non-FFF printer selection without changing live presets", "[Preset][Bundle][Regression]")
{
    const bool from_source = GENERATE(false, true);
    LocalReloadFixture f;
    DynamicPrintConfig printer_config(f.bundle.printers.get_selected_preset().config);
    printer_config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    if (from_source)
        write_preset_with_inherits(printer_config, f.directory / PRESET_PRINTER_NAME / "Printer.json", "Printer", "");
    else
        f.bundle.printers.load_preset("", "Non-FFF Printer", printer_config, true);
    const PresetBundle before(f.bundle);

    CHECK_FALSE(f.bundle.reload_local_bundle("", f.id, &f.error));
    CHECK_THAT(f.error, Catch::Matchers::ContainsSubstring(from_source ? "invalid preset" : "FFF printer selection"));
    check_reload_state(f.bundle, before);
    CHECK(f.bundle.bundles.m_bundles.at(f.id).printer_presets == std::vector<std::string>{f.prefix + "Printer"});
}

TEST_CASE("Listing local bundles returns only ids that reload accepts", "[Preset][Bundle]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;
    const fs::path      local_dir = data_dir.bundle_dir("unused").parent_path();
    std::string         error;

    CHECK(bundle.list_local_bundle_ids("").empty());
    CHECK_FALSE(fs::exists(local_dir));
    CHECK(bundle.list_local_bundle_ids("../outside").empty());

    write_bundle_metadata(data_dir.bundle_dir("valid-b"), "valid-b");
    write_print_preset_with_layer_height(bundle.prints.default_preset().config,
                                         data_dir.bundle_dir("valid-b") / PRESET_PRINT_NAME / "Listed Print.json",
                                         "Listed Print", 0.20);
    write_bundle_metadata(data_dir.bundle_dir("valid-a"), "valid-a");
    fs::create_directories(data_dir.bundle_dir("no-metadata"));
    write_bundle_metadata(data_dir.bundle_dir("wrong-id"), "other-id");
    write_bundle_metadata(data_dir.bundle_dir("subscribed-folder"), "subscribed-folder");
    fs::create_directories(data_dir.tmp.path() / PRESET_USER_DIR / DEFAULT_USER_FOLDER_NAME / PRESET_SUBSCRIBED_DIR /
                           "subscribed-folder");
    write_bundle_metadata(data_dir.bundle_dir("subscribed-registry"), "subscribed-registry");
    BundleMetadata subscribed;
    subscribed.id          = "subscribed-registry";
    subscribed.bundle_type = BundleType::Subscribed;
    bundle.bundles.m_bundles.emplace(subscribed.id, subscribed);
    std::ofstream((local_dir / "stray-file.json").string()) << "{}";

    const size_t print_count = bundle.prints.size();
    const std::vector<std::string> expected{"valid-a", "valid-b"};
    CHECK(bundle.list_local_bundle_ids("") == expected);
    CHECK(bundle.prints.size() == print_count);
    CHECK_FALSE(fs::exists(data_dir.bundle_dir("no-metadata") / PRESET_BUNDLE_METADATA));

    for (const std::string& rejected : {"no-metadata", "wrong-id", "subscribed-folder", "subscribed-registry"})
        CHECK_FALSE(bundle.reload_local_bundle("", rejected, &error));

    REQUIRE(bundle.reload_local_bundle("", "valid-b", &error));
    CHECK(bundle.prints.find_preset(std::string(PRESET_LOCAL_DIR) + "/valid-b/Listed Print", false, true) != nullptr);
}

TEST_CASE("A printer's default bed type comes from that printer and not the selected one", "[Preset][Bundle][Regression]")
{
    // get_default_bed_type() falls back to the printer's model id when the preset declares no
    // default_bed_type. Reading that id off the *edited* preset answers for whichever printer
    // happens to be selected, which is not the one being asked about: the CLI loads a printer
    // without selecting it, so it would inherit the bed type of whatever a GUI session left behind.
    PresetBundle bundle;
    auto &vendor = bundle.vendors["Acme"];
    vendor.id = vendor.name = "Acme";
    vendor.models.emplace_back();
    vendor.models.back().name     = "Bambu-like Printer";
    vendor.models.back().model_id = "BL-P001";   // one of the ids the fallback maps to btPC
    vendor.models.emplace_back();
    vendor.models.back().name     = "Acme Printer";
    vendor.models.back().model_id = "ACME-X";    // no special case, so it falls through to btPEI

    for (const char *model : { "Bambu-like Printer", "Acme Printer" }) {
        Preset &printer = add_inmemory_preset(bundle.printers, std::string(model) + " 0.4");
        printer.is_system = true;
        printer.vendor    = &vendor;
        printer.config.option<ConfigOptionString>("printer_model", true)->value = model;
        printer.config.option<ConfigOptionString>("default_bed_type", true)->value.clear();
    }

    // Ask each printer while the *other* one is selected, so a reply that followed the selection
    // would be visibly wrong both ways round.
    const bool select_bambu = GENERATE(false, true);
    bundle.printers.select_preset_by_name(select_bambu ? "Bambu-like Printer 0.4" : "Acme Printer 0.4", true);

    Preset *bambu = bundle.printers.find_preset("Bambu-like Printer 0.4");
    Preset *acme  = bundle.printers.find_preset("Acme Printer 0.4");
    REQUIRE(bambu != nullptr);
    REQUIRE(acme != nullptr);
    CHECK(bambu->get_default_bed_type(&bundle) == btPC);
    CHECK(acme->get_default_bed_type(&bundle) == btPEI);
}

TEST_CASE("A printer uses its model's default bed type unless its preset names one", "[Preset][Bundle][Regression]")
{
    const auto [model_value, model_bed_type] = GENERATE(table<std::string, BedType>({
        {R"("Textured PEI Plate")", btPTE},
        {"4", btPTE},
        {"null", btPEI},
    }));
    CAPTURE(model_value);

    ScopedTemporaryDir dir;
    const fs::path     machine = dir.path() / "Acme" / "machine";
    fs::create_directories(machine);
    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme",)"
        << R"("machine_model_list":[{"name":"Acme One","sub_path":"machine/model.json"}],"machine_list":[)"
        << R"({"name":"Acme One 0.4 nozzle","sub_path":"machine/0.4.json"},)"
        << R"({"name":"Acme One 0.6 nozzle","sub_path":"machine/0.6.json"}]})";
    std::ofstream((machine / "model.json").string())
        << R"({"type":"machine_model","name":"Acme One","nozzle_diameter":"0.4;0.6","default_bed_type":)" << model_value << "}";
    std::ofstream((machine / "0.4.json").string())
        << R"({"type":"machine","name":"Acme One 0.4 nozzle","from":"system","instantiation":"true",)"
        << R"("printer_model":"Acme One","printer_variant":"0.4"})";
    std::ofstream((machine / "0.6.json").string())
        << R"({"type":"machine","name":"Acme One 0.6 nozzle","from":"system","instantiation":"true",)"
        << R"("printer_model":"Acme One","printer_variant":"0.6","default_bed_type":"Engineering Plate"})";

    PresetBundle bundle;
    REQUIRE_NOTHROW(bundle.load_vendor_configs_from_json(dir.path().string(), "Acme", PresetBundle::LoadSystem,
                                                         ForwardCompatibilitySubstitutionRule::EnableSilent));

    Preset *model_default  = bundle.printers.find_preset("Acme One 0.4 nozzle");
    Preset *preset_default = bundle.printers.find_preset("Acme One 0.6 nozzle");
    REQUIRE(model_default != nullptr);
    REQUIRE(preset_default != nullptr);
    CHECK(model_default->get_default_bed_type(&bundle) == model_bed_type);
    CHECK(preset_default->get_default_bed_type(&bundle) == btEP);
}

TEST_CASE("A printer model leaves out the bed type its profile names, whichever name it uses", "[Preset][Regression]")
{
    const auto [name, unsupported] = GENERATE(table<std::string, BedType>({
        {"Cool Plate", btPC},
        {"Smooth Cool Plate", btPC},
        {"Engineering Plate", btEP},
        {"High Temp Plate", btPEI},
        {"Smooth High Temp Plate", btPEI},
        {"Smooth PEI Plate", btPEI},
        {"Smooth PEI Plate / High Temp Plate", btPEI},
        {"Textured PEI Plate", btPTE},
        {"Textured Cool Plate", btPCT},
        {"Supertack Plate", btSuperTack},
        {"Cool Plate (SuperTack)", btSuperTack},
        {"Bambu Cool Plate SuperTack", btSuperTack},
        {"3D Effect Plate", btDefault}, // a Bambu Studio plate that OrcaSlicer doesn't have
    }));
    VendorProfile::PrinterModel model;
    model.not_support_bed_types = {name};

    CAPTURE(name);
    for (int i = btDefault + 1; i < btCount; ++i) {
        CAPTURE(i);
        CHECK(model.supports_bed_type(BedType(i)) == (i != unsupported));
    }
}

TEST_CASE("Selected printer uses its default or saved bed type", "[Preset][Bundle]")
{
    PresetBundle bundle;
    Preset& printer = add_inmemory_preset(bundle.printers, "Test Printer");
    printer.is_system = true;
    printer.config.option<ConfigOptionString>("printer_model")->value = "TEST-MODEL";
    printer.config.option<ConfigOptionString>("printer_variant")->value = "0.4";
    printer.config.option<ConfigOptionString>("default_bed_type")->value = "Engineering Plate";

    AppConfig app_config;
    app_config.set("curr_bed_type", std::to_string(static_cast<int>(btPTE)));
    PresetBundle::PresetPreferences preferred_selection;
    BedType expected_bed_type;
    const auto check_bed_type = [&]() {
        bundle.load_selections(app_config, preferred_selection);
        bundle.export_selections(app_config);

        CHECK(bundle.project_config.opt_enum<BedType>("curr_bed_type") == expected_bed_type);
        CHECK(app_config.get_printer_setting("Test Printer", "curr_bed_type") == std::to_string(static_cast<int>(expected_bed_type)));
    };

    SECTION("New printer uses its symbolic default") {
        expected_bed_type = btEP;
        preferred_selection = {"TEST-MODEL", "0.4"};
        check_bed_type();
    }
    SECTION("Re-enabled printer uses its saved selection") {
        expected_bed_type = btPC;
        preferred_selection = {"TEST-MODEL", "0.4"};
        app_config.set_printer_setting("Test Printer", "curr_bed_type",
                                       std::to_string(static_cast<int>(expected_bed_type)));
        check_bed_type();
    }
    SECTION("Existing printer keeps its saved selection after presets reload") {
        expected_bed_type = btPCT;
        app_config.set("presets", PRESET_PRINTER_NAME, "Test Printer");
        app_config.set_printer_setting("Test Printer", "curr_bed_type",
                                       std::to_string(static_cast<int>(expected_bed_type)));
        check_bed_type();
    }
}

TEST_CASE("Picking a nozzle variant switches a user printer preset to a preset of that variant", "[Preset][Bundle][Regression]")
{
    // A user preset read from disk has its name for an alias, one saved in this session has none.
    const bool   user_alias = GENERATE(true, false);
    PresetBundle bundle;
    // A preset without a parent is a system preset, or with `custom` a preset a custom printer is made of. It has
    // the nozzle its variant names unless `nozzles` gives others.
    const auto add_printer = [&bundle, user_alias](const std::string& model, const std::string& name, const std::string& variant,
                                                   const std::string& inherits = {}, bool custom = false,
                                                   std::vector<double> nozzles = {}) {
        Preset& printer   = add_inmemory_preset(bundle.printers, name, inherits);
        printer.is_system = inherits.empty() && !custom;
        printer.alias     = printer.is_system || user_alias ? name : std::string();
        printer.config.option<ConfigOptionString>("printer_model")->value   = model;
        printer.config.option<ConfigOptionString>("printer_variant")->value = variant;
        if (nozzles.empty() && !variant.empty())
            nozzles = {std::stod(variant)};
        if (!nozzles.empty())
            printer.config.option<ConfigOptionFloats>("nozzle_diameter")->values = nozzles;
    };
    for (const char* variant : {"0.4", "0.6", "0.8", "1.0"})
        add_printer("Test Printer", std::string("Test Printer ") + variant + " nozzle", variant);
    // A second system preset of a variant, as the presets of a printer's left and right extruder are.
    add_printer("Test Printer", "Alt Printer 0.6 nozzle", "0.6");
    add_printer("Test Printer", "Alt Printer 1.0 nozzle", "1.0");
    add_printer("Test Printer", "Alt Draft", "0.6", "Alt Printer 0.6 nozzle");
    add_printer("Test Printer", "Alt Wide", "1.0", "Alt Printer 1.0 nozzle");
    add_printer("Test Printer", "Changed Variant", "0.5", "Test Printer 0.6 nozzle");
    add_printer("Test Printer", "Custom", "0.4", "Test Printer 0.4 nozzle");
    add_printer("Test Printer", "Draft 0.4", "0.4", "Test Printer 0.4 nozzle");
    add_printer("Test Printer", "Draft 0.6", "0.6", "Test Printer 0.6 nozzle");
    add_printer("Test Printer", "No Variant", "", "Test Printer 0.4 nozzle");
    // Copies of the 0.4 preset that changed the nozzle and kept its variant: every nozzle, and one of two.
    add_printer("Test Printer", "Big Nozzle", "0.4", "Test Printer 0.4 nozzle", false, {1.2});
    add_printer("Test Printer", "Mixed", "0.4", "Test Printer 0.4 nozzle", false, {0.6, 0.4});
    add_printer("Chain Printer", "Chain Printer 0.4 nozzle", "0.4");
    add_printer("Chain Printer", "Chain Printer 0.6 nozzle", "0.6");
    add_printer("Chain Printer", "Mine", "0.4", "Chain Printer 0.4 nozzle");
    add_printer("Chain Printer", "Tuned", "0.6", "Chain Printer 0.6 nozzle");
    add_printer("Chain Printer", "Second", "0.6", "Tuned");
    for (const char* variant : {"0.4", "0.6", "0.8"})
        add_printer("My Printer", std::string("My Printer ") + variant + " nozzle", variant, {}, true);
    add_printer("My Printer", "Tweak", "0.4", "My Printer 0.4 nozzle");
    add_printer("My Printer", "Wide", "0.6", "My Printer 0.6 nozzle");
    // "0.8 HF nozzle" is not the variant "0.8HF": no name leads from one of these presets to the other.
    add_printer("HF Printer", "HF Printer 0.4 nozzle", "0.4");
    add_printer("HF Printer", "HF Printer 0.8 HF nozzle", "0.8HF");
    add_printer("HF Printer", "AA User", "0.4", "HF Printer 0.4 nozzle");
    add_printer("HF Printer", "ZZ User", "0.8HF", "HF Printer 0.8 HF nozzle");

    // The preset a pick of the variant switches to from `selected`.
    const auto similar = [&bundle](const std::string& selected, const std::string& variant) {
        REQUIRE(bundle.printers.select_preset_by_name(selected, true));
        REQUIRE(bundle.printers.get_selected_preset_name() == selected);
        const Preset* preset = bundle.get_printer_preset_of_variant(variant);
        REQUIRE(preset != nullptr);
        return preset->name;
    };

    // A user preset named after its variant has its own counterpart.
    CHECK(similar("Draft 0.4", "0.6") == "Draft 0.6");
    CHECK(similar("Draft 0.6", "0.4") == "Draft 0.4");
    // Otherwise a user preset of the variant is selected, one based on the system preset next to its parent first.
    CHECK(similar("Custom", "0.6") == "Draft 0.6");
    CHECK(similar("No Variant", "0.6") == "Draft 0.6");
    CHECK(similar("Mine", "0.6") == "Second");
    CHECK(similar("Second", "0.4") == "Mine");
    CHECK(similar("Custom", "1.0") == "Alt Wide");
    CHECK(similar("Alt Draft", "0.4") == "Custom");
    CHECK(similar("Custom", "0.5") == "Changed Variant");
    // Without a user preset of the variant, the system preset next to its parent is selected.
    CHECK(similar("Custom", "0.8") == "Test Printer 0.8 nozzle");
    CHECK(similar("No Variant", "0.8") == "Test Printer 0.8 nozzle");
    // A system preset switches to a system preset, the one named after it.
    CHECK(similar("Test Printer 0.4 nozzle", "0.6") == "Test Printer 0.6 nozzle");
    CHECK(similar("Test Printer 0.4 nozzle", "1.0") == "Test Printer 1.0 nozzle");
    CHECK(similar("Alt Printer 0.6 nozzle", "1.0") == "Alt Printer 1.0 nozzle");
    // The preset's own variant is the preset itself.
    CHECK(similar("Custom", "0.4") == "Custom");
    CHECK(similar("Test Printer 0.4 nozzle", "0.4") == "Test Printer 0.4 nozzle");
    // The presets of a custom printer stand for its system presets.
    CHECK(similar("Tweak", "0.6") == "Wide");
    CHECK(similar("Tweak", "0.8") == "My Printer 0.8 nozzle");
    CHECK(similar("My Printer 0.4 nozzle", "0.6") == "My Printer 0.6 nozzle");
    // Presets not named after their variant are found by the variant alone, each among its kind.
    CHECK(similar("HF Printer 0.8 HF nozzle", "0.4") == "HF Printer 0.4 nozzle");
    CHECK(similar("HF Printer 0.4 nozzle", "0.8HF") == "HF Printer 0.8 HF nozzle");
    CHECK(similar("AA User", "0.8HF") == "ZZ User");
    CHECK(similar("ZZ User", "0.4") == "AA User");
    // A user preset that changed its nozzle stands for that nozzle, not for the variant it inherited.
    const auto variant_of = [&bundle](const std::string& name) {
        const Preset* preset = bundle.printers.find_preset(name);
        REQUIRE(preset != nullptr);
        return PresetBundle::printer_preset_variant(*preset);
    };
    CHECK(variant_of("Big Nozzle") == "1.2");
    CHECK(variant_of("Custom") == "0.4");
    CHECK(variant_of("ZZ User") == "0.8HF");
    CHECK(variant_of("No Variant") == "");
    // Nozzles of several diameters are no variant's, and a system preset has the nozzle it names.
    CHECK(variant_of("Mixed") == "0.4");
    Preset system_preset = *bundle.printers.find_preset("Big Nozzle");
    system_preset.is_system = true;
    CHECK(PresetBundle::printer_preset_variant(system_preset) == "0.4");
    // The sidebar asks for the preset with its unsaved changes: a nozzle changed there counts as well.
    Preset edited = *bundle.printers.find_preset("Custom");
    edited.config.option<ConfigOptionFloats>("nozzle_diameter")->values = {0.8};
    CHECK(PresetBundle::printer_preset_variant(edited) == "0.8");
    // Picking its nozzle keeps the preset, and picking the variant it inherited leaves it for a preset of that
    // variant. It is the user preset of its nozzle, and not one of the variant: "Alt Draft" above skips it.
    CHECK(similar("Big Nozzle", "1.2") == "Big Nozzle");
    CHECK(similar("Big Nozzle", "0.4") == "Custom");
    CHECK(similar("Big Nozzle", "0.6") == "Draft 0.6");
    CHECK(similar("Custom", "1.2") == "Big Nozzle");
    CHECK(similar("Test Printer 0.4 nozzle", "1.2") == "Big Nozzle");
    // A variant no preset has is left to get_similar_printer_preset(), which the device sync goes by.
    for (const char* selected : {"Custom", "Draft 0.4", "Test Printer 0.4 nozzle"}) {
        // `similar` selects the preset: it has to run before the other lookup, which goes by the selection.
        const std::string picked = similar(selected, "0.3");
        CHECK(picked == bundle.get_similar_printer_preset({}, "0.3")->name);
    }
}

TEST_CASE("Installed slot filaments keep their slots when selections reload", "[Preset][Bundle]")
{
    VendorProfile vendor("TestVendor");
    // A printer and two system filaments, as the vendor profiles load them.
    auto add_presets = [&vendor](PresetBundle& bundle) {
        add_inmemory_preset(bundle.printers, "Test Printer");
        for (const char* name : {"Filament A", "Filament B"}) {
            Preset& filament   = add_inmemory_preset(bundle.filaments, name);
            filament.is_system = true;
            filament.vendor    = &vendor;
        }
    };

    // Only A is installed, and the printer's slots hold A and B, as an AMS sync leaves them.
    AppConfig app_config;
    app_config.set(AppConfig::SECTION_FILAMENTS, "Filament A", "true");
    app_config.set("presets", PRESET_PRINTER_NAME, "Test Printer");
    app_config.set_printer_setting("Test Printer", PRESET_FILAMENT_NAME, "Filament A");
    app_config.set_printer_setting("Test Printer", "filament_01", "Filament B");
    const std::vector<std::string> slots{"Filament A", "Filament B"};

    PresetBundle uninstalled;
    add_presets(uninstalled);
    uninstalled.load_selections(app_config);
    CHECK(uninstalled.filament_presets == std::vector<std::string>{"Filament A", "Filament A"});

    PresetBundle synced;
    add_presets(synced);
    synced.load_selections(app_config);
    synced.filament_presets = slots;
    synced.install_slot_filaments(app_config);
    CHECK(app_config.get(AppConfig::SECTION_FILAMENTS, "Filament B") == "true");
    synced.export_selections(app_config);

    // A restart knows only what the config holds.
    PresetBundle restarted;
    add_presets(restarted);
    restarted.load_selections(app_config);
    CHECK(restarted.filament_presets == slots);
}

TEST_CASE("A directory of user presets loads with each one resolved against its parent", "[Preset][Bundle]")
{
    ScopedTemporaryDir   temp_dir;
    RenameTestCollection coll;

    Preset &parent = add_inmemory_preset(coll, "Parent Process");
    parent.config.option<ConfigOptionFloat>("layer_height", true)->value = 0.24;
    parent.is_system = true;

    constexpr int children = 400;
    for (int i = 0; i < children; ++ i)
        write_minimal_child(temp_dir.path() / PRESET_PRINT_NAME / ("Child " + std::to_string(i) + ".json"),
                            "Child " + std::to_string(i), "Parent Process");

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable);

    CHECK(coll.size() == size_t(children) + 2); // the children, the default preset and the parent
    CHECK(coll.error_count() == 0);
    for (int i = 0; i < children; ++ i) {
        const Preset *child = coll.find_preset("Child " + std::to_string(i));
        REQUIRE(child != nullptr);
        CHECK(child->inherits() == "Parent Process");
        CHECK(child->alias == "Child " + std::to_string(i));
        CHECK(child->loaded);
        REQUIRE(child->config.option<ConfigOptionFloat>("layer_height") != nullptr);
        CHECK_THAT(child->config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.24, 1e-9));
    }
}

TEST_CASE("A user printer with more extruders than its parent keeps every extruder's values on load", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetCollection   printers(Preset::TYPE_PRINTER, Preset::printer_options(),
                                static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));

    // A system printer with four extruders.
    Preset &parent = add_inmemory_preset(printers, "Parent Printer");
    parent.config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(false));
    parent.config.set_deserialize_strict("nozzle_diameter", "0.4,0.4,0.4,0.4");
    parent.config.set_num_extruders(4);
    parent.config.set_deserialize_strict("retract_length_toolchange", "10,10,10,10");
    parent.config.set_deserialize_strict("nozzle_volume", "107,107,107,107");
    parent.is_system = true;

    const auto check_child = [&printers]() {
        const Preset *child = printers.find_preset("User Printer");
        REQUIRE(child != nullptr);
        CHECK(child->config.opt_serialize("retract_length_toolchange") == "1,2,3,4,5");
        CHECK(child->config.opt_serialize("nozzle_volume") == "107,107,107,107,143");
    };

    // A user printer adding a fifth extruder. The four it shares with the parent leave
    // nozzle_volume unset, as a saved user preset does for values equal to its parent's.
    PresetsConfigSubstitutions substitutions;
    SECTION("from its file") {
        const fs::path file = temp_dir.path() / PRESET_PRINTER_NAME / "User Printer.json";
        fs::create_directories(file.parent_path());
        std::ofstream(file.string()) << R"({
            "type": "machine", "name": "User Printer", "from": "User", "version": "1.0.0",
            "inherits": "Parent Printer", "printer_settings_id": "User Printer",
            "nozzle_diameter": ["0.4", "0.4", "0.4", "0.4", "0.4"],
            "extruder_variant_list": ["Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"],
            "printer_extruder_id": ["1", "2", "3", "4", "5"],
            "printer_extruder_variant": ["Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"],
            "retract_length_toolchange": ["1", "2", "3", "4", "5"],
            "nozzle_volume": ["nil", "nil", "nil", "nil", "143"]
        })";
        printers.load_presets(temp_dir.path().string(), PRESET_PRINTER_NAME, substitutions,
                              ForwardCompatibilitySubstitutionRule::Disable);
        check_child();
    }
    SECTION("from the cloud") {
        const std::map<std::string, std::string> values = {
            {BBL_JSON_KEY_VERSION, "1.0.0"}, {BBL_JSON_KEY_SETTING_ID, "child-id"}, {BBL_JSON_KEY_USER_ID, "user"},
            {BBL_JSON_KEY_INHERITS, "Parent Printer"}, {"printer_settings_id", "User Printer"},
            {"nozzle_diameter", "0.4,0.4,0.4,0.4,0.4"},
            {"extruder_variant_list", "Direct Drive Standard;Direct Drive Standard;Direct Drive Standard;Direct Drive Standard;Direct Drive Standard"},
            {"printer_extruder_id", "1,2,3,4,5"},
            {"printer_extruder_variant", "Direct Drive Standard;Direct Drive Standard;Direct Drive Standard;Direct Drive Standard;Direct Drive Standard"},
            {"retract_length_toolchange", "1,2,3,4,5"},
            {"nozzle_volume", "nil,nil,nil,nil,143"}};
        REQUIRE(printers.load_user_preset("User Printer", values, substitutions, ForwardCompatibilitySubstitutionRule::Disable));
        check_child();
    }
}

TEST_CASE("A user preset synced to the cloud and back keeps its values on every nozzle variant", "[Preset][Bundle]")
{
    // Two extruders with a Standard and a High Flow variant each, as on a dual-nozzle printer.
    auto add_parent = [](PresetCollection &coll) {
        Preset &parent = add_inmemory_preset(coll, "Parent Process");
        parent.config.set_key_value("print_extruder_variant",
            new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"}));
        parent.config.set_key_value("print_extruder_id", new ConfigOptionInts({1, 1, 2, 2}));
        parent.config.set_deserialize_strict("outer_wall_speed", "50,50,50,50");
        parent.is_system  = true;
        parent.setting_id = "parent-id";
        return parent.config;
    };

    RenameTestCollection local;
    const DynamicPrintConfig parent_config = add_parent(local);
    Preset &child = add_inmemory_preset(local, "User Process", "Parent Process");
    child.config.apply_only(parent_config, {"print_extruder_variant", "print_extruder_id"});
    child.config.set_deserialize_strict("outer_wall_speed", "11,12,21,22");
    child.version = Semver(1, 0, 0);

    std::map<std::string, std::string> uploaded;
    REQUIRE(local.get_differed_values_to_update(child, uploaded) == 0);
    uploaded[BBL_JSON_KEY_SETTING_ID] = "child-id";
    uploaded[BBL_JSON_KEY_USER_ID]    = "user";

    // A cloud copy stored before uploads carried the variant layout holds the values alone.
    std::map<std::string, std::string> stored_without_layout = uploaded;
    stored_without_layout.erase("print_extruder_variant");
    stored_without_layout.erase("print_extruder_id");
    // One saved while the parent had a single variant covers the first extruder only.
    std::map<std::string, std::string> stored_single_value = stored_without_layout;
    stored_single_value["outer_wall_speed"] = "11";

    struct Case { const char *label; std::map<std::string, std::string> values; const char *expected; };
    for (const Case &c : {Case{"current upload", uploaded, "11,12,21,22"},
                          Case{"stored without layout", stored_without_layout, "11,12,21,22"},
                          Case{"stored with a single value", stored_single_value, "11,11,50,50"}}) {
        DYNAMIC_SECTION(c.label) {
            RenameTestCollection       downloaded;
            PresetsConfigSubstitutions substitutions;
            add_parent(downloaded);
            REQUIRE(downloaded.load_user_preset("User Process", c.values, substitutions, ForwardCompatibilitySubstitutionRule::Disable));

            const Preset *synced = downloaded.find_preset("User Process");
            REQUIRE(synced != nullptr);
            CHECK(synced->config.opt_serialize("outer_wall_speed") == c.expected);
        }
    }
}

TEST_CASE("A user filament synced to the cloud and back keeps its values and unset overrides on every variant", "[Preset][Bundle]")
{
    auto add_parent = [](PresetCollection &coll) {
        Preset &parent = add_inmemory_preset(coll, "Parent Filament");
        parent.config.set_key_value("filament_extruder_variant",
            new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive High Flow"}));
        parent.config.set_deserialize_strict("nozzle_temperature", "220,220");
        parent.config.set_deserialize_strict("filament_retraction_length", "nil,nil");
        parent.is_system  = true;
        parent.setting_id = "parent-id";
        return parent.config;
    };
    auto make_collection = [] {
        return std::make_unique<PresetCollection>(Preset::TYPE_FILAMENT, Preset::filament_options(),
                                                  static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    };

    auto local = make_collection();
    add_parent(*local);
    Preset &child = add_inmemory_preset(*local, "User Filament", "Parent Filament");
    child.config.apply_only(add_parent(*make_collection()), {"filament_extruder_variant"});
    child.config.set_deserialize_strict("nozzle_temperature", "200,210");
    child.config.set_deserialize_strict("filament_retraction_length", "1.2,nil");
    child.version = Semver(1, 0, 0);

    std::map<std::string, std::string> uploaded;
    REQUIRE(local->get_differed_values_to_update(child, uploaded) == 0);
    uploaded[BBL_JSON_KEY_SETTING_ID] = "child-id";
    uploaded[BBL_JSON_KEY_USER_ID]    = "user";
    std::map<std::string, std::string> stored_without_layout = uploaded;
    stored_without_layout.erase("filament_extruder_variant");

    for (const auto &[label, values] : {std::make_pair("current upload", uploaded),
                                        std::make_pair("stored without layout", stored_without_layout)}) {
        DYNAMIC_SECTION(label) {
            auto                       downloaded = make_collection();
            PresetsConfigSubstitutions substitutions;
            add_parent(*downloaded);
            REQUIRE(downloaded->load_user_preset("User Filament", values, substitutions, ForwardCompatibilitySubstitutionRule::Disable));

            const Preset *synced = downloaded->find_preset("User Filament");
            REQUIRE(synced != nullptr);
            CHECK(synced->config.opt_serialize("nozzle_temperature") == "200,210");
            CHECK(synced->config.opt_serialize("filament_retraction_length") == "1.2,nil");
        }
    }
}

TEST_CASE("A project filament storing one value for a per-variant key applies it to every variant", "[Preset][Bundle][Regression]")
{
    PresetCollection filaments(Preset::TYPE_FILAMENT, Preset::filament_options(),
                               static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    Preset &parent = add_inmemory_preset(filaments, "Parent Filament");
    parent.config.set_key_value("filament_extruder_variant", new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive High Flow"}));
    parent.config.set_key_value("adaptive_pressure_advance_model", new ConfigOptionStrings({"parent standard", "parent high flow"}));
    parent.config.set_deserialize_strict("pressure_advance", "0.02,0.03");
    parent.is_system = true;

    // A filament saved before these keys became per-variant lists both variants but stores each key once.
    const std::string model = "0.025,15.6,5000";
    DynamicPrintConfig config;
    config.set_key_value(BBL_JSON_KEY_INHERITS, new ConfigOptionString("Parent Filament"));
    config.set_key_value("filament_extruder_variant", new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive High Flow"}));
    config.set_key_value("adaptive_pressure_advance_model", new ConfigOptionStrings({model}));
    config.set_deserialize_strict("pressure_advance", "0.016");
    auto embedded                 = std::make_unique<Preset>(Preset::TYPE_FILAMENT, "Project Filament", false);
    embedded->config              = std::move(config);
    embedded->is_project_embedded = true;

    std::vector<Preset *>      project_presets{embedded.get()};
    PresetsConfigSubstitutions substitutions;
    filaments.load_project_embedded_presets(project_presets, PRESET_FILAMENT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);

    const Preset *loaded = filaments.find_preset("Project Filament");
    REQUIRE(loaded != nullptr);
    CHECK(loaded->config.option<ConfigOptionStrings>("adaptive_pressure_advance_model")->values == std::vector<std::string>{model, model});
    check_double_vector(loaded->config.option<ConfigOptionFloats>("pressure_advance")->values, {0.016, 0.016});
}

TEST_CASE("A project's edited process keeps the preset's compatible printers unless the project stores a list", "[Preset][Bundle][Regression]")
{
    enum class Project { NoList, CompatiblePrintersKey, StoredList };
    const Project     project        = GENERATE(Project::NoList, Project::CompatiblePrintersKey, Project::StoredList);
    const bool        inherits_system = GENERATE(false, true);
    const std::string local_printer  = GENERATE(as<std::string>{}, "My Printer", "Other Printer");
    CAPTURE(project, inherits_system, local_printer);
    PresetBundle bundle;
    add_inmemory_preset(bundle.printers, "My Printer");
    if (inherits_system) {
        Preset &parent   = add_inmemory_preset(bundle.prints, "System Process");
        parent.is_system = true;
        parent.config.option<ConfigOptionStrings>("compatible_printers", true)->values = {"System Printer"};
    }
    Preset &user = add_inmemory_preset(bundle.prints, "My Process", inherits_system ? "System Process" : "");
    user.config.option<ConfigOptionStrings>("compatible_printers", true)->values = {local_printer};
    user.config.option<ConfigOptionFloat>("layer_height", true)->value          = 0.2;

    DynamicPrintConfig config = published_pla_file_config();
    config.opt_string("print_settings_id", true)        = "My Process";
    config.opt_string("printer_settings_id", true)      = "My Printer";
    config.opt<ConfigOptionFloat>("layer_height")->value = 0.28;
    if (project == Project::CompatiblePrintersKey)
        config.option<ConfigOptionStrings>("compatible_printers", true)->values = {"Other Printer"};
    if (project == Project::StoredList)
        config.option<ConfigOptionStrings>("print_compatible_printers", true)->values = {"Project Printer"};
    if (inherits_system) {
        config.set_key_value("inherits_group", new ConfigOptionStrings({"System Process", "", ""}));
        config.set_key_value("different_settings_to_system",
                             new ConfigOptionStrings({project == Project::StoredList ? "compatible_printers;layer_height" : "layer_height", "", ""}));
    }
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config));

    const Preset &edited = bundle.prints.get_edited_preset();
    REQUIRE(edited.name == "My Process");
    CHECK_THAT(edited.config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.28, 1e-6));
    const std::vector<std::string> expected = project == Project::StoredList     ? std::vector<std::string>{"Project Printer"} :
                                              local_printer == "My Printer"      ? std::vector<std::string>{local_printer} :
                                                                                   std::vector<std::string>{};
    CHECK(edited.config.option<ConfigOptionStrings>("compatible_printers")->values == expected);
}

TEST_CASE("A project's edited process missing locally loads over its system parent with the project's empty compatible printers", "[Preset][Bundle][Regression]")
{
    PresetBundle bundle;
    Preset      &parent = add_inmemory_preset(bundle.prints, "System Process");
    parent.is_system    = true;
    parent.config.option<ConfigOptionStrings>("compatible_printers", true)->values = {"System Printer"};
    parent.config.option<ConfigOptionFloat>("layer_height", true)->value          = 0.2;

    DynamicPrintConfig config = published_pla_file_config();
    config.opt_string("print_settings_id", true)        = "Their Process";
    config.opt<ConfigOptionFloat>("layer_height")->value = 0.28;
    config.set_key_value("inherits_group", new ConfigOptionStrings({"System Process", "", ""}));
    config.set_key_value("different_settings_to_system", new ConfigOptionStrings({"compatible_printers;layer_height", "", ""}));
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config));

    const Preset &edited = bundle.prints.get_edited_preset();
    REQUIRE(edited.name == "System Process");
    CHECK_THAT(edited.config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.28, 1e-6));
    CHECK(edited.config.option<ConfigOptionStrings>("compatible_printers")->values.empty());
}

TEST_CASE("A Bambu Studio project's Global monotonic line loads as Monotonic line with global fill", "[Preset][Bundle]")
{
    const bool top = GENERATE(true, false);
    CAPTURE(top);
    const std::string side  = top ? "top" : "bottom";
    const std::string other = top ? "bottom" : "top";

    PresetBundle bundle;
    Preset      &parent = add_inmemory_preset(bundle.prints, "System Process");
    parent.is_system    = true;

    DynamicPrintConfig config = published_pla_file_config();
    config.set_deserialize_strict(side + "_surface_pattern", "globalmonotonicline");
    config.opt_string("print_settings_id", true) = "Their Process";
    config.set_key_value("inherits_group", new ConfigOptionStrings({"System Process", "", ""}));
    config.set_key_value("different_settings_to_system", new ConfigOptionStrings({side + "_surface_pattern", "", ""}));
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config));

    const Preset &edited = bundle.prints.get_edited_preset();
    REQUIRE(edited.name == "System Process");
    CHECK(edited.config.opt_enum<InfillPattern>(side + "_surface_pattern") == ipMonotonicLine);
    CHECK(edited.config.opt_bool(side + "_surface_global_fill"));
    CHECK_FALSE(edited.config.opt_bool(other + "_surface_global_fill"));
}

TEST_CASE("A project's edited filament keeps the preset's compatible printers and processes", "[Preset][Bundle][Regression]")
{
    enum class Load { FirstSlotSelected, FirstSlotParentSelected, LaterSlotEmbedded, LaterSlotCopied };
    const Load load = GENERATE(Load::FirstSlotSelected, Load::FirstSlotParentSelected, Load::LaterSlotEmbedded, Load::LaterSlotCopied);
    CAPTURE(load);
    const bool first_slot = load == Load::FirstSlotSelected || load == Load::FirstSlotParentSelected;
    // For FirstSlotParentSelected only the parent the project inherits from is loaded, so it is the one selected.
    const std::string preset_name = load == Load::FirstSlotParentSelected ? "Parent PLA" : "My PLA";
    PresetCollection filaments(Preset::TYPE_FILAMENT, Preset::filament_options(),
                               static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    Preset &user = add_inmemory_preset(filaments, preset_name);
    user.is_project_embedded = load == Load::LaterSlotEmbedded;
    user.config.option<ConfigOptionStrings>("compatible_printers", true)->values = {"My Printer"};
    user.config.option<ConfigOptionStrings>("compatible_prints", true)->values   = {"My Process"};
    user.config.option<ConfigOptionInts>("nozzle_temperature", true)->values     = {210};

    DynamicPrintConfig project(user.config);
    project.option<ConfigOptionStrings>("compatible_printers")->values.clear();
    project.option<ConfigOptionStrings>("compatible_prints")->values.clear();
    project.option<ConfigOptionInts>("nozzle_temperature")->values = {225};
    if (load == Load::FirstSlotParentSelected)
        project.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS)->value = preset_name;

    const Preset *loaded = filaments.load_external_preset("test.3mf", "test.3mf", "My PLA", project, {},
                                                          first_slot ? PresetCollection::LoadAndSelect::Always :
                                                                       PresetCollection::LoadAndSelect::OnlyIfModified).first;
    REQUIRE(loaded != nullptr);

    const Preset &result = first_slot ? filaments.get_edited_preset() : *loaded;
    REQUIRE(result.name == (load == Load::LaterSlotCopied ? "My PLA(test.3mf)" : preset_name));
    CHECK(result.config.option<ConfigOptionInts>("nozzle_temperature")->values == std::vector<int>{225});
    CHECK(result.config.option<ConfigOptionStrings>("compatible_printers")->values == std::vector<std::string>{"My Printer"});
    CHECK(result.config.option<ConfigOptionStrings>("compatible_prints")->values == std::vector<std::string>{"My Process"});
}

TEST_CASE("Repeated loads of a user preset directory produce the same presets", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;

    auto seed_directory = [&]() {
        for (int i = 0; i < 200; ++ i)
            write_minimal_child(temp_dir.path() / PRESET_PRINT_NAME / ("Child " + std::to_string(i) + ".json"),
                                "Child " + std::to_string(i), "Parent Process");
    };

    std::vector<std::vector<std::string>> names_per_run;
    for (int run = 0; run < 3; ++ run) {
        RenameTestCollection coll;
        Preset &parent = add_inmemory_preset(coll, "Parent Process");
        parent.is_system = true;
        if (run == 0)
            seed_directory();

        PresetsConfigSubstitutions substitutions;
        coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                          ForwardCompatibilitySubstitutionRule::Disable);

        std::vector<std::string> names;
        for (auto it = coll.begin(); it != coll.end(); ++ it)
            names.push_back(it->name + "|" + it->alias + "|" + it->inherits());
        names_per_run.push_back(std::move(names));
    }

    REQUIRE(names_per_run[0].size() > 200);
    CHECK(names_per_run[1] == names_per_run[0]);
    CHECK(names_per_run[2] == names_per_run[0]);
}

TEST_CASE("An unreadable user preset is counted and preserved while the rest still load", "[Preset][Bundle]")
{
    ScopedTemporaryDir   temp_dir;
    RenameTestCollection coll;
    const fs::path       dir = temp_dir.path() / PRESET_PRINT_NAME;

    for (int i = 0; i < 20; ++ i)
        write_preset_with_inherits(coll.default_preset().config, dir / ("Good " + std::to_string(i) + ".json"),
                                   "Good " + std::to_string(i), std::string());
    fs::create_directories(dir);
    const fs::path broken_json = dir / "Broken.json";
    const fs::path broken_info = dir / "Broken.info";
    std::ofstream(broken_json.string(), std::ios::binary) << "{not-json";
    std::ofstream(broken_info.string(), std::ios::binary) << "sync_info = update\n";

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::EnableSilent);

    CHECK(coll.error_count() == 1);
    CHECK(coll.find_preset("Broken") == nullptr);
    auto read_bytes = [](const fs::path &path) {
        std::ifstream in(path.string(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    CHECK(read_bytes(broken_json) == "{not-json");
    CHECK(read_bytes(broken_info) == "sync_info = update\n");
    for (int i = 0; i < 20; ++ i)
        CHECK(coll.find_preset("Good " + std::to_string(i)) != nullptr);
}

TEST_CASE("A user filament naming no compatible printer gets the one after its @, in memory and on disk", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    const fs::path     file = temp_dir.path() / PRESET_FILAMENT_NAME / "My PLA @Test Printer.json";
    REQUIRE(bundle.filaments.default_preset().config.option<ConfigOptionStrings>("compatible_printers")->values.empty());
    write_preset_with_inherits(bundle.filaments.default_preset().config, file, "My PLA @Test Printer", std::string());

    PresetsConfigSubstitutions substitutions;
    bundle.filaments.load_presets(temp_dir.path().string(), PRESET_FILAMENT_NAME, substitutions,
                                  ForwardCompatibilitySubstitutionRule::EnableSilent);

    const std::vector<std::string> expected { "Test Printer" };
    const Preset *preset = bundle.filaments.find_preset("My PLA @Test Printer");
    REQUIRE(preset != nullptr);
    CHECK(preset->config.option<ConfigOptionStrings>("compatible_printers")->values == expected);

    DynamicPrintConfig                 saved;
    std::map<std::string, std::string> key_values;
    std::string                        reason;
    saved.load_from_json(file.string(), ForwardCompatibilitySubstitutionRule::EnableSilent, key_values, reason);
    REQUIRE(reason.empty());
    REQUIRE(saved.option<ConfigOptionStrings>("compatible_printers") != nullptr);
    CHECK(saved.option<ConfigOptionStrings>("compatible_printers")->values == expected);
}

TEST_CASE("A user preset's setting id equal to its base id is dropped in memory, not in the .info written back", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    const fs::path     file = temp_dir.path() / PRESET_FILAMENT_NAME / "My PLA @Test Printer.json";
    write_preset_with_inherits(bundle.filaments.default_preset().config, file, "My PLA @Test Printer", std::string());
    fs::path info = file;
    info.replace_extension(".info");
    std::ofstream(info.string()) << "sync_info = \nuser_id = \nsetting_id = PFUS1\nbase_id = PFUS1\nupdated_time = 0\n";

    PresetsConfigSubstitutions substitutions;
    bundle.filaments.load_presets(temp_dir.path().string(), PRESET_FILAMENT_NAME, substitutions,
                                  ForwardCompatibilitySubstitutionRule::EnableSilent);

    const Preset *preset = bundle.filaments.find_preset("My PLA @Test Printer");
    REQUIRE(preset != nullptr);
    CHECK(preset->setting_id.empty());
    CHECK(preset->base_id == "PFUS1");
    Preset reloaded(Preset::TYPE_FILAMENT, "My PLA @Test Printer");
    reloaded.load_info(info.string());
    CHECK(reloaded.setting_id == "PFUS1");
}

TEST_CASE("A user preset that is not loaded still reports its substituted values", "[Preset][Bundle]")
{
    ScopedTemporaryDir   temp_dir;
    RenameTestCollection coll;
    const fs::path       dir = temp_dir.path() / PRESET_PRINT_NAME;
    fs::create_directories(dir);
    std::ofstream((dir / "Orphan.json").string())
        << R"({"type":"process","name":"Orphan","from":"User","version":"1.0.0","inherits":"No Such Parent",)"
        << R"("wall_generator":"no_such_generator"})";

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Enable);

    CHECK(coll.find_preset("Orphan") == nullptr);
    CHECK(coll.error_count() == 1);
    REQUIRE(substitutions.size() == 1);
    CHECK(substitutions.front().preset_name == "Orphan");
}

TEST_CASE("find_preset resolves a system preset's renamed_from", "[Preset][Rename]")
{
    RenameTestCollection coll;

    // "New Process" is the current preset; it was renamed from "Old Process".
    add_inmemory_preset(coll, "New Process");
    set_renamed_from(coll, "New Process", { "Old Process" });
    coll.update_map_system_profile_renamed();

    // The rename map knows the old name...
    const std::string *renamed = coll.get_preset_name_renamed("Old Process");
    REQUIRE(renamed != nullptr);
    CHECK(*renamed == "New Process");

    // ...and plain find_preset() now follows it (the core of this PR; previously this
    // resolution lived only in find_preset2 and a few call sites).
    const Preset *resolved = coll.find_preset("Old Process");
    REQUIRE(resolved != nullptr);
    CHECK(resolved->name == "New Process");

    // A genuinely unknown name still returns null (no spurious match).
    CHECK(coll.find_preset("Totally Unknown") == nullptr);

    // A child that still inherits the OLD name resolves through the runtime walker,
    // which uses plain find_preset().
    Preset       &child  = add_inmemory_preset(coll, "Child Process", "Old Process");
    const Preset *parent = coll.get_preset_parent(child);
    REQUIRE(parent != nullptr);
    CHECK(parent->name == "New Process");
}

TEST_CASE("find_preset resolves a preset renamed more than once", "[Preset][Rename]")
{
    RenameTestCollection coll;

    // "New Process" was renamed twice, so it carries both former names in renamed_from.
    add_inmemory_preset(coll, "New Process");
    set_renamed_from(coll, "New Process", { "Original Process", "Old Process" });
    coll.update_map_system_profile_renamed();

    // Each historical name resolves to the current preset.
    for (const char *old_name : { "Original Process", "Old Process" }) {
        INFO("resolving old name: " << old_name);
        const std::string *renamed = coll.get_preset_name_renamed(old_name);
        REQUIRE(renamed != nullptr);
        CHECK(*renamed == "New Process");

        const Preset *resolved = coll.find_preset(old_name);
        REQUIRE(resolved != nullptr);
        CHECK(resolved->name == "New Process");
    }

    // A child inheriting either former name resolves through the runtime walker.
    Preset &child = add_inmemory_preset(coll, "Child Process", "Original Process");
    REQUIRE(coll.get_preset_parent(child) != nullptr);
    CHECK(coll.get_preset_parent(child)->name == "New Process");
}

TEST_CASE("find_preset2 auto-matches removed Generic vendor profiles to the library", "[Preset][Rename]")
{
    PresetBundle bundle;

    // The OrcaFilamentLibrary replacement that removed empty "<vendor> Generic" profiles map to.
    add_inmemory_preset(bundle.filaments, "Generic PLA @System");

    // Plain lookups do NOT fuzzy-match a removed vendor profile.
    CHECK(bundle.filaments.find_preset("Voron Generic PLA") == nullptr);
    CHECK(bundle.filaments.find_preset2("Voron Generic PLA", /*auto_match=*/false) == nullptr);

    // With auto_match, the removed "Voron Generic PLA" resolves to "Generic PLA @System".
    const Preset *matched = bundle.filaments.find_preset2("Voron Generic PLA", /*auto_match=*/true);
    REQUIRE(matched != nullptr);
    CHECK(matched->name == "Generic PLA @System");

    // No library preset exists for an unrelated material => still no match.
    CHECK(bundle.filaments.find_preset2("BrandX Generic PETG", /*auto_match=*/true) == nullptr);
}

TEST_CASE("The selected preset is its own base when its parent is not loaded", "[Preset]")
{
    PresetCollection printers(Preset::TYPE_PRINTER, Preset::printer_options(),
                              static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    add_inmemory_preset(printers, "Printer");
    add_inmemory_preset(printers, "User Printer", "Printer");
    add_inmemory_preset(printers, "Orphan Printer", "Uninstalled Vendor Printer");

    printers.select_preset_by_name("User Printer", true);
    REQUIRE(printers.get_selected_preset_name() == "User Printer");
    CHECK(printers.get_selected_preset_base().name == "Printer");

    printers.select_preset_by_name("Orphan Printer", true);
    REQUIRE(printers.get_selected_preset_name() == "Orphan Printer");
    REQUIRE(printers.get_preset_base(printers.get_selected_preset()) == nullptr);
    CHECK(printers.get_selected_preset_base().name == "Orphan Printer");
}

TEST_CASE("A printer's own presets are the user presets made for it alone", "[Preset]")
{
    PresetCollection filaments(Preset::TYPE_FILAMENT, Preset::filament_options(),
                               static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    // load_preset() inserts in name order, so each preset is adjusted before the next one is added.
    auto add = [&filaments](const std::string &name, std::vector<std::string> compatible_printers) -> Preset & {
        Preset &preset = add_inmemory_preset(filaments, name);
        preset.config.option<ConfigOptionStrings>("compatible_printers", true)->values = std::move(compatible_printers);
        return preset;
    };
    add("Made For It", {"My Printer"});
    add("Also For Other", {"My Printer", "Other Printer"});
    add("For Other", {"Other Printer"});
    add("Unrestricted", {});
    add("By Condition", {}).config.option<ConfigOptionString>("compatible_printers_condition", true)->value = "nozzle_diameter[0]==0.4";
    add("System For It", {"My Printer"}).is_system = true;
    add("Bundle For It", {"My Printer"}).bundle_id = "bundle";
    add("Project For It", {"My Printer"}).is_project_embedded = true;

    auto names_for = [&filaments](const std::string &printer) {
        std::vector<std::string> names;
        for (const Preset *preset : filaments.get_user_presets_for_printer(printer))
            names.push_back(preset->name);
        return names;
    };
    CHECK(names_for("My Printer") == std::vector<std::string>{"Made For It"});
    CHECK(names_for("Other Printer") == std::vector<std::string>{"For Other"});
    CHECK(names_for("Unknown Printer").empty());
}

TEST_CASE("A printer's own preset stays while a kept preset inherits from it", "[Preset]")
{
    PresetCollection filaments(Preset::TYPE_FILAMENT, Preset::filament_options(),
                               static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    auto add = [&filaments](const std::string &name, const std::string &inherits, std::vector<std::string> compatible_printers) {
        add_inmemory_preset(filaments, name, inherits).config.option<ConfigOptionStrings>("compatible_printers", true)->values =
            std::move(compatible_printers);
    };
    // Root <- Middle <- Shared: Shared also lists another printer, so it is kept along with its parents.
    add("Root", "", {"My Printer"});
    add("Middle", "Root", {"My Printer"});
    add("Shared", "Middle", {"My Printer", "Other Printer"});
    // Alone <- Child: both are made for the printer alone, so both go with it.
    add("Alone", "", {"My Printer"});
    add("Child", "Alone", {"My Printer"});

    std::vector<std::string> names;
    for (const Preset *preset : filaments.get_user_presets_for_printer("My Printer"))
        names.push_back(preset->name);
    CHECK(names == std::vector<std::string>{"Alone", "Child"});
}

TEST_CASE("A preset cloned from a bundle's for a new printer is the user's own", "[Preset]")
{
    ScopedTemporaryDir temp_dir;
    PresetCollection   filaments(Preset::TYPE_FILAMENT, Preset::filament_options(),
                                 static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    PresetsConfigSubstitutions substitutions;
    filaments.load_presets(temp_dir.path().string(), PRESET_FILAMENT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    boost::filesystem::create_directories(temp_dir.path() / PRESET_FILAMENT_NAME / "base");
    add_inmemory_preset(filaments, "Bundle PLA @Template").bundle_id = "bundle";

    std::vector<std::string> failures;
    REQUIRE(filaments.clone_presets_for_printer({filaments.find_preset("Bundle PLA @Template")}, failures, "My Printer",
                                                [](const std::string &) { return std::string("GFU01"); }));

    const std::vector<Preset const *> own = filaments.get_user_presets_for_printer("My Printer");
    REQUIRE(own.size() == 1);
    CHECK(own[0]->name == "Bundle PLA @My Printer");
    CHECK(own[0]->is_user());
}

TEST_CASE("Saving another preset over a synced user preset keeps its cloud profile", "[Preset]")
{
    ScopedTemporaryDir temp_dir;
    PresetCollection   filaments(Preset::TYPE_FILAMENT, Preset::filament_options(),
                                 static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    PresetsConfigSubstitutions substitutions;
    filaments.load_presets(temp_dir.path().string(), PRESET_FILAMENT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    const boost::filesystem::path base_dir = temp_dir.path() / PRESET_FILAMENT_NAME / "base";
    boost::filesystem::create_directories(base_dir);
    add_inmemory_preset(filaments, "Base PLA").is_system = true;

    // The user's synced root preset, which is replaced by one made from "Base PLA".
    Preset &mine    = add_inmemory_preset(filaments, "Mine");
    mine.file       = (base_dir / "Mine.json").string();
    mine.setting_id = "cloud-1";
    mine.user_id    = "u1";
    mine.save(nullptr);
    mine.save_info();

    filaments.select_preset_by_name("Base PLA", true);
    filaments.save_current_preset("Mine");

    const Preset *saved = filaments.find_preset("Mine", false, true);
    REQUIRE(saved != nullptr);
    // It is made from the saved settings ...
    CHECK(saved->inherits() == "Base PLA");
    CHECK(saved->file == (temp_dir.path() / PRESET_FILAMENT_NAME / "Mine.json").make_preferred().string());
    // ... and takes over the cloud profile of the preset it replaces, to update it with those settings.
    CHECK(saved->setting_id == "cloud-1");
    CHECK(saved->user_id == "u1");
    CHECK(saved->sync_info == "update");
    // The replaced preset leaves no .info for the startup scan to turn into a delete of that profile.
    CHECK_FALSE(boost::filesystem::exists(base_dir / "Mine.json"));
    CHECK_FALSE(boost::filesystem::exists(base_dir / "Mine.info"));
}

TEST_CASE("A cloud update that gives a root user preset a parent leaves no copy of it in base", "[Preset]")
{
    auto make_collection = [] {
        auto coll = std::make_unique<PresetCollection>(Preset::TYPE_FILAMENT, Preset::filament_options(),
                                                       static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
        Preset &parent    = add_inmemory_preset(*coll, "Base PLA");
        parent.is_system  = true;
        parent.setting_id = "base-id";
        return coll;
    };

    // Another device saved a preset made from "Base PLA" over the root preset "Mine".
    auto  other   = make_collection();
    Preset &saved = add_inmemory_preset(*other, "Mine", "Base PLA");
    saved.version = Semver(1, 0, 0);
    std::map<std::string, std::string> values;
    REQUIRE(other->get_differed_values_to_update(saved, values) == 0);
    values[BBL_JSON_KEY_SETTING_ID]  = "cloud-1";
    values[BBL_JSON_KEY_USER_ID]     = "u1";
    values[ORCA_JSON_KEY_UPDATE_TIME] = "200";

    // This device still has "Mine" as the root preset it was, in base.
    ScopedTemporaryDir         temp_dir;
    auto                       filaments = make_collection();
    PresetsConfigSubstitutions substitutions;
    filaments->load_presets(temp_dir.path().string(), PRESET_FILAMENT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    const boost::filesystem::path filament_dir = temp_dir.path() / PRESET_FILAMENT_NAME;
    boost::filesystem::create_directories(filament_dir / "base");
    Preset &mine      = add_inmemory_preset(*filaments, "Mine");
    mine.file         = (filament_dir / "base" / "Mine.json").string();
    mine.setting_id   = "cloud-1";
    mine.user_id      = "u1";
    mine.updated_time = 100;
    REQUIRE(mine.save(nullptr));

    filaments->load_user_preset("Mine", values, substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    std::map<std::string, std::string> unused_delete_list;
    filaments->save_user_presets(temp_dir.path().string(), PRESET_FILAMENT_NAME, unused_delete_list);

    const Preset *updated = filaments->find_preset("Mine", false, true);
    REQUIRE(updated != nullptr);
    CHECK(updated->inherits() == "Base PLA");
    CHECK(boost::filesystem::exists(filament_dir / "Mine.json"));
    CHECK(boost::filesystem::exists(filament_dir / "Mine.info"));
    // A copy left in base would load as a second "Mine".
    CHECK_FALSE(boost::filesystem::exists(filament_dir / "base" / "Mine.json"));
    CHECK_FALSE(boost::filesystem::exists(filament_dir / "base" / "Mine.info"));
}

TEST_CASE("Renamed parent is normalized into a loaded preset's inherits", "[Preset][Rename]")
{
    ScopedTemporaryDir   temp_dir;
    RenameTestCollection coll;

    // Current parent, renamed from "Old Process".
    add_inmemory_preset(coll, "New Process");
    set_renamed_from(coll, "New Process", { "Old Process" });
    coll.update_map_system_profile_renamed();

    // A user preset on disk that still inherits the OLD name.
    write_preset_with_inherits(coll.default_preset().config,
                               temp_dir.path() / PRESET_PRINT_NAME / "Child.json", "Child", "Old Process");

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable);

    const Preset *child = coll.find_preset("Child");
    REQUIRE(child != nullptr);
    // The dangling "Old Process" was rewritten to the resolved parent name at load time,
    // so the runtime walker (plain find_preset) can resolve the chain.
    CHECK(child->inherits() == "New Process");
    REQUIRE(coll.get_preset_parent(*child) != nullptr);
    CHECK(coll.get_preset_parent(*child)->name == "New Process");
}

TEST_CASE("Removed Generic parent is normalized into a loaded filament's inherits", "[Preset][Rename]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle  bundle;

    add_inmemory_preset(bundle.filaments, "Generic PLA @System");

    // A user filament that still inherits a removed "<vendor> Generic PLA" profile.
    write_preset_with_inherits(bundle.filaments.default_preset().config,
                               temp_dir.path() / PRESET_FILAMENT_NAME / "MyPLA.json", "MyPLA", "Voron Generic PLA");

    PresetsConfigSubstitutions substitutions;
    bundle.filaments.load_presets(temp_dir.path().string(), PRESET_FILAMENT_NAME, substitutions,
                                  ForwardCompatibilitySubstitutionRule::Disable);

    const Preset *child = bundle.filaments.find_preset("MyPLA");
    REQUIRE(child != nullptr);
    CHECK(child->inherits() == "Generic PLA @System");
    REQUIRE(bundle.filaments.get_preset_parent(*child) != nullptr);
    CHECK(bundle.filaments.get_preset_parent(*child)->name == "Generic PLA @System");
}

namespace {

// A live reference to a preset's compatible_printers / compatible_prints list. Fetches the *stored*
// preset (real=true) so writes and reads hit the same object; creates the option if absent.
std::vector<std::string> &compatible_list(PresetCollection &coll, const std::string &preset_name, const char *field_key)
{
    Preset *preset = coll.find_preset(preset_name, /*first_visible_if_not_found=*/false, /*real=*/true);
    REQUIRE(preset != nullptr);
    return preset->config.option<ConfigOptionStrings>(field_key, true)->values;
}

} // namespace

TEST_CASE("Renamed printer/process names are normalized into compatible lists on load", "[Preset][Rename]")
{
    PresetBundle bundle;

    // Current printer + process, each renamed from an older name.
    add_inmemory_preset(bundle.printers, "New Printer");
    set_renamed_from(bundle.printers, "New Printer", { "Old Printer" });
    add_inmemory_preset(bundle.prints, "New Process");
    set_renamed_from(bundle.prints, "New Process", { "Old Process" });

    // A user process still compatible with the OLD printer name.
    add_inmemory_preset(bundle.prints, "My Process");
    compatible_list(bundle.prints, "My Process", "compatible_printers") = { "Old Printer" };

    // A user filament referencing the OLD printer AND OLD process names, plus an unknown printer.
    add_inmemory_preset(bundle.filaments, "My Filament");
    compatible_list(bundle.filaments, "My Filament", "compatible_printers") = { "Old Printer", "Unknown Printer" };
    compatible_list(bundle.filaments, "My Filament", "compatible_prints")   = { "Old Process" };

    // Build the rename maps (done during system load in the real pipeline), then normalize.
    AppConfig app_config;
    bundle.load_installed_printers(app_config); // rebuilds every collection's rename map
    bundle.normalize_compatible_presets();

    // The stale printer name in a process' compatible_printers is rewritten to the current name.
    CHECK(compatible_list(bundle.prints, "My Process", "compatible_printers") == std::vector<std::string>{ "New Printer" });

    // The stale process name in a filament's compatible_prints is rewritten (this field has no
    // runtime rename fallback, so load-time normalization is the only fix).
    CHECK(compatible_list(bundle.filaments, "My Filament", "compatible_prints") == std::vector<std::string>{ "New Process" });

    // The renamed printer is rewritten while the unknown/deleted name is preserved as-is.
    CHECK(compatible_list(bundle.filaments, "My Filament", "compatible_printers") ==
          (std::vector<std::string>{ "New Printer", "Unknown Printer" }));

    // Normalizing rewrites config in place without flagging the preset dirty.
    CHECK_FALSE(bundle.prints.find_preset("My Process", false, true)->is_dirty);

    // A system preset that already references the current name is left untouched (idempotent no-op).
    bundle.normalize_compatible_presets();
    CHECK(compatible_list(bundle.prints, "My Process", "compatible_printers") == std::vector<std::string>{ "New Printer" });
}

TEST_CASE("Renamed names are normalized into a SYSTEM preset's compatible lists", "[Preset][Rename]")
{
    PresetBundle bundle;

    // Current printer + process, each renamed from an older name.
    add_inmemory_preset(bundle.printers, "New Printer");
    set_renamed_from(bundle.printers, "New Printer", { "Old Printer" });
    add_inmemory_preset(bundle.prints, "New Process");
    set_renamed_from(bundle.prints, "New Process", { "Old Process" });

    // A *system* (vendor) filament whose own compatible lists still reference the OLD names. A vendor
    // profile can point at a sibling preset that was later renamed, so system presets must be
    // normalized too (they are skipped by neither collection walk).
    add_inmemory_preset(bundle.filaments, "System Filament").is_system = true;
    compatible_list(bundle.filaments, "System Filament", "compatible_printers") = { "Old Printer" };
    compatible_list(bundle.filaments, "System Filament", "compatible_prints")   = { "Old Process" };

    AppConfig app_config;
    bundle.load_installed_printers(app_config); // build the rename maps
    bundle.normalize_compatible_presets();

    // The stale references in the system preset are rewritten to the current names.
    CHECK(compatible_list(bundle.filaments, "System Filament", "compatible_printers") ==
          std::vector<std::string>{ "New Printer" });
    CHECK(compatible_list(bundle.filaments, "System Filament", "compatible_prints") ==
          std::vector<std::string>{ "New Process" });

    // The rewrite does not flag the system preset dirty, and is idempotent.
    CHECK_FALSE(bundle.filaments.find_preset("System Filament", false, true)->is_dirty);
    bundle.normalize_compatible_presets();
    CHECK(compatible_list(bundle.filaments, "System Filament", "compatible_printers") ==
          std::vector<std::string>{ "New Printer" });
}

TEST_CASE("compatible_prints on SLA materials resolves against sla_prints, not prints", "[Preset][Rename]")
{
    PresetBundle bundle;

    // A renamed SLA process, and a same-named FFF process that must NOT be picked up: resolving the
    // SLA material's compatible_prints against `prints` would wrongly rewrite to "Wrong FFF Process".
    add_inmemory_preset(bundle.sla_prints, "New SLA Process");
    set_renamed_from(bundle.sla_prints, "New SLA Process", { "Old SLA Process" });
    add_inmemory_preset(bundle.prints, "Wrong FFF Process");
    set_renamed_from(bundle.prints, "Wrong FFF Process", { "Old SLA Process" });

    add_inmemory_preset(bundle.sla_materials, "My SLA Material");
    compatible_list(bundle.sla_materials, "My SLA Material", "compatible_prints") = { "Old SLA Process" };

    AppConfig app_config;
    bundle.load_installed_printers(app_config);
    bundle.normalize_compatible_presets();

    CHECK(compatible_list(bundle.sla_materials, "My SLA Material", "compatible_prints") ==
          std::vector<std::string>{ "New SLA Process" });
}

TEST_CASE("Profile validator flags dangling and renamed preset references", "[Preset][Validate]")
{
    PresetBundle bundle;

    // Current printers: a real one, and a renamed one (its old name resolves via renamed_from).
    add_inmemory_preset(bundle.printers, "Real Printer");
    add_inmemory_preset(bundle.printers, "New Printer");
    set_renamed_from(bundle.printers, "New Printer", { "Old Printer" });

    // A real process, referenced from a filament's compatible_prints.
    add_inmemory_preset(bundle.prints, "Real Process").is_system = true;

    // A fully valid system filament: references only current names.
    add_inmemory_preset(bundle.filaments, "Good Filament").is_system = true;
    compatible_list(bundle.filaments, "Good Filament", "compatible_printers") = { "Real Printer" };
    compatible_list(bundle.filaments, "Good Filament", "compatible_prints")   = { "Real Process" };

    AppConfig app_config;
    bundle.load_installed_printers(app_config); // build the rename maps

    // With only valid references, the validator is clean.
    CHECK_FALSE(bundle.check_preset_references());

    SECTION("deleted compatible_printers is flagged") {
        add_inmemory_preset(bundle.filaments, "Ghost Ref Filament").is_system = true;
        compatible_list(bundle.filaments, "Ghost Ref Filament", "compatible_printers") = { "Ghost Printer" };
        CHECK(bundle.check_preset_references());
    }

    SECTION("renamed compatible_printers (old name) is flagged") {
        add_inmemory_preset(bundle.filaments, "Old Ref Filament").is_system = true;
        compatible_list(bundle.filaments, "Old Ref Filament", "compatible_printers") = { "Old Printer" };
        CHECK(bundle.check_preset_references());
    }

    SECTION("deleted compatible_prints is flagged") {
        add_inmemory_preset(bundle.filaments, "Bad Process Ref").is_system = true;
        compatible_list(bundle.filaments, "Bad Process Ref", "compatible_prints") = { "Ghost Process" };
        CHECK(bundle.check_preset_references());
    }

    SECTION("deleted inherits parent is flagged") {
        add_inmemory_preset(bundle.filaments, "Orphan Filament", "Ghost Parent").is_system = true;
        CHECK(bundle.check_preset_references());
    }

    SECTION("non-system preset with a dangling reference is ignored") {
        add_inmemory_preset(bundle.filaments, "User Filament"); // is_system stays false
        compatible_list(bundle.filaments, "User Filament", "compatible_printers") = { "Ghost Printer" };
        CHECK_FALSE(bundle.check_preset_references());
    }
}

TEST_CASE("Every printer variant has a compatible default material", "[Preset][Validate][DefaultMaterials]")
{
    PresetBundle bundle;
    auto &vendor = bundle.vendors["Acme"];
    vendor.id = vendor.name = "Acme";
    vendor.models.emplace_back();
    auto &model = vendor.models.back();
    model.id = model.name = "Acme Printer";
    model.default_materials = {"Acme PLA @0.4", "Acme PLA @0.6"};

    for (const std::string variant : {"0.4", "0.6"}) {
        model.variants.emplace_back(variant);
        const std::string printer_name = "Acme Printer " + variant;
        Preset &printer = add_inmemory_preset(bundle.printers, printer_name);
        printer.is_system = true;
        printer.is_visible = false; // Validation covers uninstalled variants too.
        printer.vendor = &vendor;
        printer.config.option<ConfigOptionString>("printer_model")->value = model.id;
        printer.config.option<ConfigOptionString>("printer_variant")->value = variant;
        printer.config.option<ConfigOptionFloats>("nozzle_diameter")->values = {std::stod(variant)};

        Preset &filament = add_inmemory_preset(bundle.filaments, "Acme PLA @" + variant);
        filament.is_system = true;
        filament.vendor = &vendor;
        filament.alias = "Acme PLA";
        filament.config.option<ConfigOptionStrings>("compatible_printers")->values = {printer_name};
    }

    // A second system filament, compatible with a user printer this model does not have, so a
    // section can list a known-but-incompatible name without tripping the existence check.
    Preset &other_printer = add_inmemory_preset(bundle.printers, "Acme Printer 0.2");
    other_printer.vendor = &vendor;
    Preset &other_filament = add_inmemory_preset(bundle.filaments, "Acme PLA @0.2");
    other_filament.is_system = true;
    other_filament.vendor = &vendor;
    other_filament.alias = "Acme PLA";
    other_filament.config.option<ConfigOptionStrings>("compatible_printers")->values = {"Acme Printer 0.2"};

    CHECK_FALSE(bundle.has_errors());
    bool expected_errors = true;
    const auto check_errors = [&]() {
        CHECK(bundle.check_printer_default_materials() == expected_errors);
        CHECK(bundle.has_errors() == expected_errors);
    };

    SECTION("A model default for one nozzle does not cover another nozzle") {
        model.default_materials = {"Acme PLA @0.4"};
        check_errors();
    }
    SECTION("An empty default list leaves every variant uncovered") {
        model.default_materials.clear();
        check_errors();
    }
    SECTION("An unknown filament cannot be a default") {
        model.default_materials = {"Missing PLA"};
        check_errors();
    }
    SECTION("An unknown name is an error even when a compatible default covers the variant") {
        model.default_materials.insert(model.default_materials.begin(), "Missing PLA");
        check_errors();
    }
    SECTION("An unknown default_filament_profile name is an error") {
        bundle.printers.find_preset("Acme Printer 0.6", false, true)
            ->config.option<ConfigOptionStrings>("default_filament_profile", true)->values = {"Missing PLA"};
        check_errors();
    }
    SECTION("A known default_filament_profile name is not an error") {
        bundle.printers.find_preset("Acme Printer 0.6", false, true)
            ->config.option<ConfigOptionStrings>("default_filament_profile", true)->values = {"Acme PLA @0.6"};
        expected_errors = false;
        check_errors();
    }
    SECTION("A short alias does not resolve as an installed default") {
        model.default_materials = {"Acme PLA"};
        check_errors();
    }
    SECTION("A user filament cannot satisfy a shipped default") {
        bundle.filaments.find_preset("Acme PLA @0.6", false, true)->is_system = false;
        check_errors();
    }
    SECTION("One compatible default per variant is sufficient") {
        model.default_materials.insert(model.default_materials.begin(), "Acme PLA @0.2");
        expected_errors = false;
        check_errors();
    }
    SECTION("Compatibility conditions apply to each nozzle") {
        model.default_materials = {"Acme PLA @0.4"};
        Preset *filament = bundle.filaments.find_preset("Acme PLA @0.4", false, true);
        auto &library = bundle.vendors[PresetBundle::ORCA_FILAMENT_LIBRARY];
        library.id = library.name = PresetBundle::ORCA_FILAMENT_LIBRARY;
        filament->vendor = &library;
        filament->config.option<ConfigOptionStrings>("compatible_printers")->values.clear();
        filament->config.option<ConfigOptionString>("compatible_printers_condition")->value = "nozzle_diameter[0] == 0.4";
        check_errors();
    }
    SECTION("Library defaults respect printer exclusions") {
        model.default_materials = {"Acme PLA @0.4"};
        Preset *filament = bundle.filaments.find_preset("Acme PLA @0.4", false, true);
        auto &library = bundle.vendors[PresetBundle::ORCA_FILAMENT_LIBRARY];
        library.id = library.name = PresetBundle::ORCA_FILAMENT_LIBRARY;
        filament->vendor = &library;
        filament->config.option<ConfigOptionStrings>("compatible_printers")->values.clear();
        CHECK_FALSE(bundle.check_printer_default_materials());
        filament->m_excluded_from.insert("Acme Printer 0.6");
        check_errors();
    }
    SECTION("User printers do not need model defaults") {
        model.default_materials = {"Acme PLA @0.4"};
        bundle.printers.find_preset("Acme Printer 0.6", false, true)->is_system = false;
        expected_errors = false;
        check_errors();
    }
}

// Under a shared override key, the last preset merged into the full config overwrote the others', so an
// edited slicing-pipeline override never reached Print::apply's diff and re-configuring a plugin never
// re-sliced. Per-type keys make that collision impossible; guard the scoping here.
TEST_CASE("Plugin capability override keys are scoped per preset type", "[Preset][Plugin]")
{
    // Pin the key names: presets and 3mf files store them verbatim, so a rename is a format change.
    CHECK(Preset::plugin_overrides_key(Preset::TYPE_PRINT)    == std::string("print_plugin_config_overrides"));
    CHECK(Preset::plugin_overrides_key(Preset::TYPE_PRINTER)  == std::string("printer_plugin_config_overrides"));
    CHECK(Preset::plugin_overrides_key(Preset::TYPE_FILAMENT) == std::string("filament_plugin_config_overrides"));

    // ...and each key lives on exactly its own preset type's option list, so no two ever share a slot.
    const std::pair<Preset::Type, const std::vector<std::string>*> scopes[] = {
        {Preset::TYPE_PRINT,    &Preset::print_options()},
        {Preset::TYPE_PRINTER,  &Preset::printer_options()},
        {Preset::TYPE_FILAMENT, &Preset::filament_options()},
    };
    for (const auto &owner : scopes)
        for (const auto &scoped : scopes) {
            const std::string key = Preset::plugin_overrides_key(scoped.first);
            CAPTURE(owner.first, key);
            CHECK(contains(*owner.second, key) == (owner.first == scoped.first));
        }
}

TEST_CASE("G-code precision and reduced cyclic purging belong only to print presets", "[Preset]")
{
    const std::string key = GENERATE(as<std::string>{}, "high_precision_gcode", "toolchange_cyclic_reduce_purge");
    CAPTURE(key);
    CHECK(contains(Preset::print_options(), key));
    CHECK_FALSE(contains(Preset::printer_options(), key));
    CHECK_FALSE(contains(Preset::filament_options(), key));
}

// Orca: Overhang preview metadata is a slicing-process choice. Keep it in print presets so the
// opt-in survives preset changes without leaking into printer or filament preset schemas.
TEST_CASE("Overhang metadata belongs only to print presets", "[Preset][Overhang]")
{
    const std::string key = "gcode_overhangs";
    CHECK(contains(Preset::print_options(), key));
    CHECK_FALSE(contains(Preset::printer_options(), key));
    CHECK_FALSE(contains(Preset::filament_options(), key));
}

namespace {

// A standalone filament collection that exposes the protected library masking builder, so the Orca
// Filament Library scenario can be set up without the full system-profile load pipeline.
struct LibraryFilamentTestCollection : public PresetCollection
{
    LibraryFilamentTestCollection()
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(),
                           static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()))
    {}
    using PresetCollection::update_library_profile_excluded_from;
};

} // namespace

TEST_CASE("Missing app config is accepted as default CLI state", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    AppConfig app_config;
    app_config.set_loading_path((dir.path() / "missing.conf").string());
    CHECK(app_config.load_if_exists().empty());
}

TEST_CASE("Read-only user preset loading does not create or delete files", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    PresetBundle       bundle;
    PresetsConfigSubstitutions substitutions;

    const fs::path missing_root = dir.path() / "missing-user";
    bundle.prints.load_presets(missing_root.string(), PRESET_PRINT_NAME, substitutions,
                               ForwardCompatibilitySubstitutionRule::EnableSilent, nullptr,
                               PresetOrigin(), true);
    CHECK_FALSE(fs::exists(missing_root / PRESET_PRINT_NAME));

    const fs::path malformed = dir.path() / "existing-user" / PRESET_PRINT_NAME / "malformed.json";
    fs::create_directories(malformed.parent_path());
    std::ofstream(malformed.string()) << "{not-json";
    bundle.prints.load_presets((dir.path() / "existing-user").string(), PRESET_PRINT_NAME, substitutions,
                               ForwardCompatibilitySubstitutionRule::EnableSilent, nullptr,
                               PresetOrigin(), true);
    CHECK(fs::exists(malformed));
}

TEST_CASE("Typeless preset resolution probes loaded FFF collections", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      source_file = dir.path() / "typeless-process.json";
    std::ofstream(source_file.string()) << R"({"name":"Typeless Process","from":"User"})";

    PresetBundle bundle;
    Preset      &process = add_inmemory_preset(bundle.prints, "Typeless Process");
    process.file = source_file.string();
    process.config.option<ConfigOptionFloats>("travel_speed", true)->values = {321.0};

    DynamicPrintConfig raw;
    Preset::Type       resolved_type = Preset::TYPE_INVALID;
    std::string        error;
    REQUIRE(bundle.resolve_preset_config_type(raw, resolved_type, source_file.string(),
                                              ForwardCompatibilitySubstitutionRule::EnableSilent, error, false));
    CHECK(error.empty());
    CHECK(resolved_type == Preset::TYPE_PRINT);
    REQUIRE(raw.option<ConfigOptionFloats>("travel_speed")->values.size() == 1);
    CHECK_THAT(raw.option<ConfigOptionFloats>("travel_speed")->values.front(), Catch::Matchers::WithinAbs(321.0, 1e-6));
}

TEST_CASE("Typeless preset resolution preserves duplicate identity ambiguity", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      source_file = dir.path() / "duplicate-process.json";
    std::ofstream(source_file.string()) << "{}";

    PresetBundle bundle;
    add_inmemory_preset(bundle.prints, "First Process Identity").file  = source_file.string();
    add_inmemory_preset(bundle.prints, "Second Process Identity").file = source_file.string();

    DynamicPrintConfig raw;
    Preset::Type       resolved_type = Preset::TYPE_INVALID;
    std::string        error;
    CHECK_FALSE(bundle.resolve_preset_config_type(raw, resolved_type, source_file.string(),
                                                  ForwardCompatibilitySubstitutionRule::EnableSilent, error, false));
    CHECK(error == "Preset identity is ambiguous");
    CHECK(resolved_type == Preset::TYPE_INVALID);
}

TEST_CASE("Typeless preset resolution rejects cross-type ambiguity", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      source_file = dir.path() / "ambiguous.json";
    std::ofstream(source_file.string()) << "{}";

    PresetBundle bundle;
    add_inmemory_preset(bundle.prints, "Process Identity").file       = source_file.string();
    add_inmemory_preset(bundle.filaments, "Filament Identity").file = source_file.string();

    DynamicPrintConfig raw;
    Preset::Type       resolved_type = Preset::TYPE_INVALID;
    std::string        error;
    CHECK_FALSE(bundle.resolve_preset_config_type(raw, resolved_type, source_file.string(),
                                                  ForwardCompatibilitySubstitutionRule::EnableSilent, error, false));
    CHECK(error == "Preset type is ambiguous");
    CHECK(resolved_type == Preset::TYPE_INVALID);
}

TEST_CASE("Typeless preset resolution rejects a missing type candidate", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      source_file = dir.path() / "unknown.json";
    std::ofstream(source_file.string()) << "{}";

    PresetBundle       bundle;
    DynamicPrintConfig raw;
    Preset::Type       resolved_type = Preset::TYPE_INVALID;
    std::string        error;
    CHECK_FALSE(bundle.resolve_preset_config_type(raw, resolved_type, source_file.string(),
                                                  ForwardCompatibilitySubstitutionRule::EnableSilent, error, false));
    CHECK(error == "Preset type could not be resolved");
    CHECK(resolved_type == Preset::TYPE_INVALID);
}

TEST_CASE("Exact file resolution rejects multiple preset identities", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      source_file = dir.path() / "duplicate.json";
    std::ofstream(source_file.string()) << "{}";

    PresetBundle bundle;
    Preset &first = add_inmemory_preset(bundle.prints, "First Identity");
    first.file = source_file.string();
    Preset &second = add_inmemory_preset(bundle.prints, "Second Identity");
    second.file = source_file.string();

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "Parent";

    std::string error;
    CHECK_FALSE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, source_file.string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error, false));
    CHECK(error == "Preset identity is ambiguous");
}

TEST_CASE("System preset resolution returns the canonical vendor configuration", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir source_dir;
    PresetBundle bundle;

    VendorProfile vendor("VendorB");
    vendor.name = "Vendor B";
    auto [vendor_it, inserted] = bundle.vendors.emplace(vendor.id, std::move(vendor));
    REQUIRE(inserted);

    Preset &resolved = add_inmemory_preset(bundle.prints, "Vendor B Process", "fdm_process_common");
    resolved.is_system = true;
    resolved.vendor    = &vendor_it->second;
    resolved.file      = (source_dir.path() / "vendor-b-process.json").string();
    std::ofstream(resolved.file) << "{}";
    resolved.config.option<ConfigOptionFloats>("travel_speed", true)->values = {321.0};
    resolved.config.option<ConfigOptionInt>("wall_loops", true)->value       = 2;

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_process_common";
    raw.option<ConfigOptionInt>("wall_loops", true)->value             = 5;

    std::string error;
    REQUIRE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, resolved.file,
                                         ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK(error.empty());
    REQUIRE(raw.option<ConfigOptionFloats>("travel_speed")->values.size() == 1);
    CHECK_THAT(raw.option<ConfigOptionFloats>("travel_speed")->values.front(), Catch::Matchers::WithinAbs(321.0, 1e-6));
    CHECK(raw.option<ConfigOptionInt>("wall_loops")->value == 2);
}

TEST_CASE("Manifest-backed preset resolution loads the source vendor tree", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      vendor_dir = dir.path() / "Acme";
    const fs::path      child_file = vendor_dir / "process" / "nested" / "child.json";

    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","process_list":[)"
        << R"({"name":"fdm_process_common","sub_path":"process/base.json"},)"
        << R"({"name":"Acme Process","sub_path":"process/nested/child.json"}]})";
    fs::create_directories(child_file.parent_path());
    std::ofstream((vendor_dir / "process" / "base.json").string())
        << R"({"type":"process","name":"fdm_process_common","from":"system",)"
        << R"("instantiation":"false","travel_speed":["321"]})";
    std::ofstream(child_file.string())
        << R"({"type":"process","name":"Acme Process","from":"system",)"
        << R"("instantiation":"true","inherits":"fdm_process_common","wall_loops":"5"})";

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_process_common";
    raw.option<ConfigOptionInt>("wall_loops", true)->value             = 5;

    PresetBundle bundle;
    std::string  error;
    REQUIRE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, child_file.string(),
                                         ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK(error.empty());
    REQUIRE(raw.option<ConfigOptionFloats>("travel_speed")->values.size() == 1);
    CHECK_THAT(raw.option<ConfigOptionFloats>("travel_speed")->values.front(), Catch::Matchers::WithinAbs(321.0, 1e-6));
    CHECK(raw.option<ConfigOptionInt>("wall_loops")->value == 5);
}

TEST_CASE("Manifest-backed resolution is scoped to the explicit source root", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    auto write_vendor = [&](const std::string &root_name, double travel_speed) {
        const fs::path root       = dir.path() / root_name;
        const fs::path child_file = root / "Acme" / "process" / "child.json";
        fs::create_directories(child_file.parent_path());
        std::ofstream((root / "Acme.json").string())
            << R"({"version":"1.0.0","name":"Acme","process_list":[)"
            << R"({"name":"fdm_process_common","sub_path":"process/base.json"},)"
            << R"({"name":"Acme Process","sub_path":"process/child.json"}]})";
        std::ofstream((root / "Acme" / "process" / "base.json").string())
            << R"({"type":"process","name":"fdm_process_common","from":"system",)"
            << R"("instantiation":"false","travel_speed":[")" << travel_speed << R"("]})";
        std::ofstream(child_file.string())
            << R"({"type":"process","name":"Acme Process","from":"system",)"
            << R"("instantiation":"true","inherits":"fdm_process_common"})";
        return child_file;
    };

    const fs::path source_a = write_vendor("root-a", 111.0);
    const fs::path source_b = write_vendor("root-b", 222.0);
    REQUIRE(fs::exists(source_a));

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "synthetic-parent-marker";

    PresetBundle bundle;
    std::string  error;
    REQUIRE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, source_b.string(),
                                         ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    REQUIRE(raw.option<ConfigOptionFloats>("travel_speed")->values.size() == 1);
    CHECK_THAT(raw.option<ConfigOptionFloats>("travel_speed")->values.front(), Catch::Matchers::WithinAbs(222.0, 1e-6));
}

TEST_CASE("Exact-only resolution rejects an unconfigured manifest-backed file", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      source_file = dir.path() / "Acme" / "process" / "child.json";
    fs::create_directories(source_file.parent_path());
    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","process_list":[)"
        << R"({"name":"Acme Process","sub_path":"process/child.json"}]})";
    std::ofstream(source_file.string())
        << R"({"type":"process","name":"Acme Process","from":"system",)"
        << R"("instantiation":"true","layer_height":"0.2"})";

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "Some Parent";

    PresetBundle bundle;
    std::string  error;
    CHECK_FALSE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, source_file.string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error, false));
    CHECK(error == "Preset was not found in the loaded bundle");
}

TEST_CASE("Vendor filament resolution uses the shared Orca library base", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      library_dir = dir.path() / PresetBundle::ORCA_FILAMENT_LIBRARY;
    const fs::path      vendor_dir  = dir.path() / "Acme";
    const fs::path      child_file  = vendor_dir / "filament" / "nested" / "petg.json";

    std::ofstream((dir.path() / (std::string(PresetBundle::ORCA_FILAMENT_LIBRARY) + ".json")).string())
        << R"({"version":"1.0.0","name":"OrcaFilamentLibrary","filament_list":[)"
        << R"({"name":"fdm_filament_pet","sub_path":"filament/pet.json","filament_id":"GFL99"}]})";
    fs::create_directories(library_dir / "filament");
    std::ofstream((library_dir / "filament" / "pet.json").string())
        << R"({"type":"filament","name":"fdm_filament_pet","from":"system",)"
        << R"("filament_id":"GFL99","instantiation":"false",)"
        << R"("filament_type":["PETG"],"filament_density":["1.27"]})";

    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","filament_list":[)"
        << R"({"name":"Acme PETG","sub_path":"filament/nested/petg.json","filament_id":"GFA00"}]})";
    fs::create_directories(child_file.parent_path());
    std::ofstream(child_file.string())
        << R"({"type":"filament","name":"Acme PETG","from":"system",)"
        << R"("filament_id":"GFA00","instantiation":"true","inherits":"fdm_filament_pet"})";

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_filament_pet";

    PresetBundle bundle;
    std::string  error;
    REQUIRE(bundle.resolve_preset_config(raw, Preset::TYPE_FILAMENT, child_file.string(),
                                         ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK(error.empty());
    CHECK(raw.opt_string("filament_type", 0u) == "PETG");
    REQUIRE(raw.option<ConfigOptionFloats>("filament_density")->values.size() == 1);
    CHECK_THAT(raw.option<ConfigOptionFloats>("filament_density")->values.front(), Catch::Matchers::WithinAbs(1.27, 1e-6));
}

TEST_CASE("Manifest-backed resolution rejects a missing parent", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      child_file = dir.path() / "Acme" / "process" / "child.json";

    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","process_list":[)"
        << R"({"name":"Acme Process","sub_path":"process/child.json"}]})";
    fs::create_directories(child_file.parent_path());
    std::ofstream(child_file.string())
        << R"({"type":"process","name":"Acme Process","from":"system",)"
        << R"("instantiation":"true","inherits":"Missing Parent","layer_height":"0.2"})";

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "Missing Parent";

    PresetBundle bundle;
    std::string  error;
    CHECK_FALSE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, child_file.string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("Manifest-backed resolution rejects a vendor load with malformed entries", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      child_file = dir.path() / "Acme" / "process" / "child.json";

    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","process_list":[123,)"
        << R"({"name":"Acme Process","sub_path":"process/child.json"}]})";
    fs::create_directories(child_file.parent_path());
    std::ofstream(child_file.string())
        << R"({"type":"process","name":"Acme Process","from":"system",)"
        << R"("instantiation":"true","layer_height":"0.2"})";

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_process_common";

    PresetBundle bundle;
    std::string  error;
    CHECK_FALSE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, child_file.string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("Manifest-backed resolution rejects files absent from the vendor manifest", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      listed_file   = dir.path() / "Acme" / "process" / "listed.json";
    const fs::path      unlisted_file = dir.path() / "Acme" / "process" / "unlisted.json";

    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","process_list":[)"
        << R"({"name":"Listed Process","sub_path":"process/listed.json"}]})";
    fs::create_directories(listed_file.parent_path());
    std::ofstream(listed_file.string())
        << R"({"type":"process","name":"Listed Process","from":"system",)"
        << R"("instantiation":"true","layer_height":"0.2"})";
    std::ofstream(unlisted_file.string())
        << R"({"type":"process","name":"Unlisted Process","from":"system",)"
        << R"("instantiation":"true","inherits":"fdm_process_common"})";

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_process_common";

    PresetBundle bundle;
    std::string  error;
    CHECK_FALSE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, unlisted_file.string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK(error == "Source file is not an instantiated preset in its vendor manifest");
}

TEST_CASE("Manifest-backed resolution rejects a mismatched preset type", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      process_file = dir.path() / "Acme" / "process" / "child.json";

    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","process_list":[)"
        << R"({"name":"Acme Process","sub_path":"process/child.json"}]})";
    fs::create_directories(process_file.parent_path());
    std::ofstream(process_file.string())
        << R"({"type":"process","name":"Acme Process","from":"system",)"
        << R"("instantiation":"true","layer_height":"0.2"})";

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_filament_common";

    PresetBundle bundle;
    std::string  error;
    CHECK_FALSE(bundle.resolve_preset_config(raw, Preset::TYPE_FILAMENT, process_file.string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK(error == "Source file is not an instantiated preset in its vendor manifest");
}

TEST_CASE("Resolution terminates when no vendor manifest exists", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      detached_file = dir.path() / "detached.json";
    std::ofstream(detached_file.string()) << "{}";

    DynamicPrintConfig raw;
    raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "Missing Parent";

    PresetBundle bundle;
    std::string  error;
    CHECK_FALSE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, detached_file.string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK(error == "Preset was not found in the loaded bundle");
}

TEST_CASE("Manifest-backed resolution reuses the vendor tree it already loaded", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      process_dir = dir.path() / "Acme" / "process";
    fs::create_directories(process_dir);
    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","process_list":[)"
        << R"({"name":"fdm_process_common","sub_path":"process/base.json"},)"
        << R"({"name":"Acme First","sub_path":"process/first.json"},)"
        << R"({"name":"Acme Second","sub_path":"process/second.json"}]})";
    auto write_base = [&](double travel_speed) {
        std::ofstream((process_dir / "base.json").string())
            << R"({"type":"process","name":"fdm_process_common","from":"system",)"
            << R"("instantiation":"false","travel_speed":[")" << travel_speed << R"("]})";
    };
    auto write_child = [&](const std::string &file, const std::string &name) {
        std::ofstream((process_dir / file).string())
            << R"({"type":"process","name":")" << name << R"(","from":"system",)"
            << R"("instantiation":"true","inherits":"fdm_process_common"})";
    };
    write_base(111.0);
    write_child("first.json", "Acme First");
    write_child("second.json", "Acme Second");

    auto travel_speed = [&](PresetBundle &bundle, const std::string &file) {
        DynamicPrintConfig raw;
        raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_process_common";
        std::string error;
        REQUIRE(bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, (process_dir / file).string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
        return raw.option<ConfigOptionFloats>("travel_speed")->values.front();
    };

    PresetBundle bundle;
    CHECK_THAT(travel_speed(bundle, "first.json"), Catch::Matchers::WithinAbs(111.0, 1e-6));

    // Only a reload would see this change.
    write_base(222.0);
    CHECK_THAT(travel_speed(bundle, "second.json"), Catch::Matchers::WithinAbs(111.0, 1e-6));

    PresetBundle fresh;
    CHECK_THAT(travel_speed(fresh, "second.json"), Catch::Matchers::WithinAbs(222.0, 1e-6));
}

TEST_CASE("Manifest-backed resolution does not keep a vendor tree that failed to load", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      child_file = dir.path() / "Acme" / "process" / "child.json";
    auto write_manifest = [&](const std::string &leading_entry) {
        std::ofstream((dir.path() / "Acme.json").string())
            << R"({"version":"1.0.0","name":"Acme","process_list":[)" << leading_entry
            << R"({"name":"Acme Process","sub_path":"process/child.json"}]})";
    };
    write_manifest("123,");
    fs::create_directories(child_file.parent_path());
    std::ofstream(child_file.string())
        << R"({"type":"process","name":"Acme Process","from":"system",)"
        << R"("instantiation":"true","layer_height":"0.2"})";

    PresetBundle bundle;
    auto resolve = [&](std::string &error) {
        DynamicPrintConfig raw;
        raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_process_common";
        return bundle.resolve_preset_config(raw, Preset::TYPE_PRINT, child_file.string(),
                                            ForwardCompatibilitySubstitutionRule::EnableSilent, error);
    };

    std::string error;
    CHECK_FALSE(resolve(error));
    CHECK_FALSE(error.empty());

    write_manifest("");
    error.clear();
    CHECK(resolve(error));
    CHECK(error.empty());
}

TEST_CASE("Manifest-backed resolution reuses the library base for type-probed files", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      library_pet  = dir.path() / PresetBundle::ORCA_FILAMENT_LIBRARY / "filament" / "pet.json";
    const fs::path      filament_dir = dir.path() / "Acme" / "filament";

    std::ofstream((dir.path() / (std::string(PresetBundle::ORCA_FILAMENT_LIBRARY) + ".json")).string())
        << R"({"version":"1.0.0","name":"OrcaFilamentLibrary","filament_list":[)"
        << R"({"name":"fdm_filament_pet","sub_path":"filament/pet.json","filament_id":"GFL99"}]})";
    fs::create_directories(library_pet.parent_path());
    auto write_library_pet = [&](double density) {
        std::ofstream(library_pet.string())
            << R"({"type":"filament","name":"fdm_filament_pet","from":"system",)"
            << R"("filament_id":"GFL99","instantiation":"false",)"
            << R"("filament_type":["PETG"],"filament_density":[")" << density << R"("]})";
    };
    write_library_pet(1.27);

    std::ofstream((dir.path() / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","filament_list":[)"
        << R"({"name":"Acme PETG","sub_path":"filament/petg.json","filament_id":"GFA00"},)"
        << R"({"name":"Acme PETG Matte","sub_path":"filament/petg_matte.json","filament_id":"GFA01"}]})";
    fs::create_directories(filament_dir);
    auto write_child = [&](const std::string &file, const std::string &name, const std::string &filament_id) {
        std::ofstream((filament_dir / file).string())
            << R"({"type":"filament","name":")" << name << R"(","from":"system",)"
            << R"("filament_id":")" << filament_id << R"(","instantiation":"true","inherits":"fdm_filament_pet"})";
    };
    write_child("petg.json", "Acme PETG", "GFA00");
    write_child("petg_matte.json", "Acme PETG Matte", "GFA01");

    auto density = [](const DynamicPrintConfig &config) {
        return config.option<ConfigOptionFloats>("filament_density")->values.front();
    };

    PresetBundle       bundle;
    DynamicPrintConfig first;
    first.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_filament_pet";
    std::string error;
    REQUIRE(bundle.resolve_preset_config(first, Preset::TYPE_FILAMENT, (filament_dir / "petg.json").string(),
                                         ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK_THAT(density(first), Catch::Matchers::WithinAbs(1.27, 1e-6));

    // Only a reload would see this change.
    write_library_pet(1.5);

    DynamicPrintConfig second;
    Preset::Type       type = Preset::TYPE_INVALID;
    REQUIRE(bundle.resolve_preset_config_type(second, type, (filament_dir / "petg_matte.json").string(),
                                              ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK(type == Preset::TYPE_FILAMENT);
    CHECK_THAT(density(second), Catch::Matchers::WithinAbs(1.27, 1e-6));
}

TEST_CASE("Manifest-backed resolution shares the library between vendors under one root", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir dir;
    const fs::path      library_dir = dir.path() / PresetBundle::ORCA_FILAMENT_LIBRARY / "filament";

    std::ofstream((dir.path() / (std::string(PresetBundle::ORCA_FILAMENT_LIBRARY) + ".json")).string())
        << R"({"version":"1.0.0","name":"OrcaFilamentLibrary","filament_list":[)"
        << R"({"name":"fdm_filament_pet","sub_path":"filament/pet.json","filament_id":"GFL99"},)"
        << R"({"name":"Generic PETG","sub_path":"filament/generic_petg.json","filament_id":"GFL98"}]})";
    fs::create_directories(library_dir);
    auto write_library_pet = [&](double density) {
        std::ofstream((library_dir / "pet.json").string())
            << R"({"type":"filament","name":"fdm_filament_pet","from":"system",)"
            << R"("filament_id":"GFL99","instantiation":"false",)"
            << R"("filament_type":["PETG"],"filament_density":[")" << density << R"("]})";
    };
    write_library_pet(1.27);
    std::ofstream((library_dir / "generic_petg.json").string())
        << R"({"type":"filament","name":"Generic PETG","from":"system",)"
        << R"("filament_id":"GFL98","instantiation":"true","inherits":"fdm_filament_pet"})";

    auto write_vendor = [&](const std::string &vendor, const std::string &filament_id) {
        const fs::path filament_dir = dir.path() / vendor / "filament";
        fs::create_directories(filament_dir);
        std::ofstream((dir.path() / (vendor + ".json")).string())
            << R"({"version":"1.0.0","name":")" << vendor << R"(","filament_list":[)"
            << R"({"name":")" << vendor << R"( PETG","sub_path":"filament/petg.json","filament_id":")" << filament_id << R"("}]})";
        std::ofstream((filament_dir / "petg.json").string())
            << R"({"type":"filament","name":")" << vendor << R"( PETG","from":"system",)"
            << R"("filament_id":")" << filament_id << R"(","instantiation":"true","inherits":"fdm_filament_pet"})";
        return filament_dir / "petg.json";
    };
    const fs::path acme_petg = write_vendor("Acme", "GFA00");
    const fs::path beta_petg = write_vendor("Beta", "GFB00");

    auto density = [&](PresetBundle &bundle, const fs::path &file) {
        DynamicPrintConfig raw;
        raw.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "fdm_filament_pet";
        std::string error;
        REQUIRE(bundle.resolve_preset_config(raw, Preset::TYPE_FILAMENT, file.string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
        return raw.option<ConfigOptionFloats>("filament_density")->values.front();
    };

    PresetBundle bundle;
    CHECK_THAT(density(bundle, acme_petg), Catch::Matchers::WithinAbs(1.27, 1e-6));

    // Only a reload would see this change.
    write_library_pet(1.5);
    CHECK_THAT(density(bundle, beta_petg), Catch::Matchers::WithinAbs(1.27, 1e-6));
    CHECK_THAT(density(bundle, library_dir / "generic_petg.json"), Catch::Matchers::WithinAbs(1.27, 1e-6));

    PresetBundle fresh;
    CHECK_THAT(density(fresh, beta_petg), Catch::Matchers::WithinAbs(1.5, 1e-6));
}

// Orca: a filament in the Orca Filament Library that names its compatible printers has to hide the generic
// library filament sharing its alias, the same way a vendor owned filament does. Otherwise both are compatible
// with that printer and the plater combo box lists the shared alias twice.
TEST_CASE("A printer specific filament supersedes the generic library filament with the same alias", "[Preset][Bundle]")
{
    LibraryFilamentTestCollection filaments;
    PresetCollection              printers(Preset::TYPE_PRINTER, Preset::printer_options(),
                                           static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    // The masking keys off the vendor name, which VendorProfile's constructor does not derive from the id.
    VendorProfile                 library(PresetBundle::ORCA_FILAMENT_LIBRARY);
    VendorProfile                 vendor("Vendor");
    library.name = PresetBundle::ORCA_FILAMENT_LIBRARY;
    vendor.name  = "Vendor";

    auto add_filament = [&filaments](const VendorProfile &owner, const std::string &name, std::vector<std::string> compatible_printers) {
        Preset &preset = add_inmemory_preset(filaments, name);
        preset.alias   = "Generic ABS";
        preset.vendor  = &owner;
        preset.config.option<ConfigOptionStrings>("compatible_printers", true)->values = std::move(compatible_printers);
    };

    add_filament(library, "Generic ABS @System", {});
    add_filament(library, "Generic ABS @Printer A", { "Printer A" });
    add_filament(vendor,  "Generic ABS @Printer B", { "Printer B" });

    filaments.update_library_profile_excluded_from();

    const Preset *generic = filaments.find_preset("Generic ABS @System");
    REQUIRE(generic != nullptr);
    CHECK(generic->m_excluded_from.count("Printer A") == 1);
    CHECK(generic->m_excluded_from.count("Printer B") == 1);
    CHECK(generic->m_excluded_from.size() == 2);

    // A printer specific profile names printers, so it is never the one being hidden - not even by itself.
    const Preset *specific = filaments.find_preset("Generic ABS @Printer A");
    REQUIRE(specific != nullptr);
    CHECK(specific->m_excluded_from.empty());

    // ...and the generic profile really drops out of the compatible set on the printer it is hidden from.
    add_inmemory_preset(printers, "Printer A");
    add_inmemory_preset(printers, "Printer C");
    const Preset *printer_a = printers.find_preset("Printer A");
    const Preset *printer_c = printers.find_preset("Printer C");
    REQUIRE(printer_a != nullptr);
    REQUIRE(printer_c != nullptr);

    const PresetWithVendorProfile generic_lib(*generic, &library);
    CHECK_FALSE(is_compatible_with_printer(generic_lib, PresetWithVendorProfile(*printer_a, nullptr)));
    CHECK(is_compatible_with_printer(generic_lib, PresetWithVendorProfile(*printer_c, nullptr)));
}

namespace {

// One system printer plus the filament presets a machine facing dialog has to choose between:
// an Orca Filament Library generic with no compatible_printers, a same alias vendor filament
// that names the printer, a library filament with no vendor twin, and a vendor filament that
// belongs to a different printer.
struct MachineFilaments
{
    PresetBundle  bundle;
    VendorProfile library{PresetBundle::ORCA_FILAMENT_LIBRARY};
    VendorProfile vendor{"Vendor"};

    MachineFilaments()
    {
        // VendorProfile's constructor takes an id; the library rule keys off the name.
        library.name = PresetBundle::ORCA_FILAMENT_LIBRARY;
        vendor.name  = "Vendor";

        Preset &printer = add_inmemory_preset(bundle.printers, "Printer A 0.4 nozzle");
        printer.is_system = true;
        printer.vendor    = &vendor;
        printer.config.option<ConfigOptionString>("printer_model", true)->value = "Printer A";

        add_filament(library, "Generic ABS @System",    "Generic ABS", {});
        add_filament(vendor,  "Generic ABS @Printer A", "Generic ABS", { "Printer A 0.4 nozzle" });
        add_filament(library, "FilAr ABS @System",      "FilAr ABS",   {});
        add_filament(vendor,  "Vendor PLA @Printer B",  "Vendor PLA",  { "Printer B 0.4 nozzle" });

        // update_library_profile_excluded_from() is protected and has its own test above; record
        // the exclusion it derives from the same alias vendor filament.
        Preset *shadowed = bundle.filaments.find_preset("Generic ABS @System");
        REQUIRE(shadowed != nullptr);
        shadowed->m_excluded_from.insert("Printer A 0.4 nozzle");
    }

    void add_filament(const VendorProfile &owner, const std::string &name, const std::string &alias,
                      std::vector<std::string> compatible_printers)
    {
        Preset &preset = add_inmemory_preset(bundle.filaments, name);
        preset.is_system = true;
        preset.alias     = alias;
        preset.vendor    = &owner;
        compatible_list(bundle.filaments, name, "compatible_printers") = std::move(compatible_printers);
    }

    bool offers(const std::string &preset_name, bool include_user_presets = false)
    {
        const std::vector<Preset *> offered =
            bundle.get_filament_presets_for_machine("Printer A", "0.4", include_user_presets);
        return std::any_of(offered.begin(), offered.end(),
                           [&preset_name](const Preset *p) { return p->name == preset_name; });
    }
};

} // namespace

TEST_CASE("Filaments offered for a machine follow the app's compatibility rule", "[Preset][Bundle]")
{
    MachineFilaments f;

    SECTION("a library filament with no compatible_printers is offered") {
        CHECK(f.offers("FilAr ABS @System"));
    }

    SECTION("a same alias vendor filament shadows the library generic") {
        CHECK(f.offers("Generic ABS @Printer A"));
        CHECK_FALSE(f.offers("Generic ABS @System"));
    }

    SECTION("a filament naming a different printer is not offered") {
        CHECK_FALSE(f.offers("Vendor PLA @Printer B"));
    }

    SECTION("a user filament is offered only when the printer supports user presets") {
        add_inmemory_preset(f.bundle.filaments, "My PLA");

        CHECK_FALSE(f.offers("My PLA", /*include_user_presets=*/false));
        CHECK(f.offers("My PLA", /*include_user_presets=*/true));
    }
}


namespace {

const char *kMixedKeys[] = {
    "filament_is_mixed",
    "filament_mixed_components",
    "filament_mixed_sublayer_ratios",
    "filament_mixed_gradient",
    "filament_mixed_gradient_range",
    "filament_mixed_gradient_curve",
    "filament_mixed_gradient_per_part",
};

} // namespace

// Mixed-color filament metadata lives in project_config as parallel per-filament arrays.
// set_num_filaments() grows them alongside filament_colour; if it
// misses them, creating a mixed slot writes past the end of the short arrays.
TEST_CASE("set_num_filaments keeps mixed-color arrays in step with the filament count", "[Preset][Bundle][FilamentMixer]")
{
    auto mixed_array_size = [](const DynamicPrintConfig &cfg, const std::string &key) -> size_t {
        if (const auto *b = cfg.option<ConfigOptionBools>(key))
            return b->values.size();
        if (const auto *s = cfg.option<ConfigOptionStrings>(key))
            return s->values.size();
        return size_t(-1);   // key missing entirely
    };

    PresetBundle bundle;

    const unsigned int n = GENERATE(2u, 4u, 8u);
    bundle.set_num_filaments(n, std::string("#FF0000"));

    REQUIRE(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == n);
    for (const char *key : kMixedKeys) {
        DYNAMIC_SECTION("grown: " << key) {
            CHECK(mixed_array_size(bundle.project_config, key) == n);
        }
    }

    SECTION("shrinking keeps them in step too") {
        bundle.set_num_filaments(1, std::string("#00FF00"));
        REQUIRE(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == 1);
        for (const char *key : kMixedKeys)
            CHECK(mixed_array_size(bundle.project_config, key) == 1);
    }
}

// A mix is described by 1-based indices into the project's filament list, which Orca rebuilds
// from the selected printer's snapshot (filament_%02u / filament_colors) at startup and on every
// printer selection. Held anywhere but that same per-printer snapshot, the mixed arrays end up
// indexing a filament list they were never saved against.
TEST_CASE("Mixed-color filament metadata is snapshotted per printer, with its filament list", "[Preset][Bundle][FilamentMixer]")
{
    PresetBundle bundle;
    // export_selections skips the built-in "Default Printer" placeholder entirely.
    add_inmemory_preset(bundle.printers, "Test Printer");
    bundle.printers.select_preset_by_name("Test Printer", true);
    bundle.set_num_filaments(2u, std::string("#FF0000"));
    bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values          = { false, true };
    bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values = { "", "1,2" };
    bundle.project_config.option<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values = { "", "0.5,0.5" };

    AppConfig app_config;
    bundle.export_selections(app_config);

    const std::string printer_name = bundle.printers.get_selected_preset_name();
    for (const char *key : kMixedKeys) {
        DYNAMIC_SECTION("per printer, not global: " << key) {
            CHECK(app_config.has_printer_setting(printer_name, key));
            CHECK_FALSE(app_config.has("presets", key));
        }
    }

    SECTION("with the encoding load_selections reads back") {
        CHECK(app_config.get_printer_setting(printer_name, "filament_is_mixed") == "0,1");
        CHECK(app_config.get_printer_setting(printer_name, "filament_mixed_components") == "|1,2");
        CHECK(app_config.get_printer_setting(printer_name, "filament_mixed_sublayer_ratios") == "|0.5,0.5");
    }
}

// The gradient curve is the one mixed array whose values contain '|' themselves — it separates the
// control points — so it cannot be '|'-joined into the app config like its siblings without a
// multi-point curve being split across filament slots on the way back in.
TEST_CASE("A multi-point gradient curve survives the app-config snapshot", "[Preset][Bundle][FilamentMixer]")
{
    const std::vector<std::string> curves = { "", "", "0,0|0.5,0.3|1,1" };

    PresetBundle bundle;
    add_inmemory_preset(bundle.printers, "Test Printer");
    bundle.printers.select_preset_by_name("Test Printer", true);
    bundle.set_num_filaments(3u, std::string("#FF0000"));
    bundle.project_config.option<ConfigOptionStrings>("filament_mixed_gradient_curve")->values = curves;

    AppConfig app_config;
    bundle.export_selections(app_config);

    // Decoding the stored form returns the three slots intact, curve delimiters and all. A plain
    // '|' join would decode as five slots here instead of three.
    std::vector<std::string> decoded;
    REQUIRE(unescape_strings_cstyle(
        app_config.get_printer_setting(bundle.printers.get_selected_preset_name(), "filament_mixed_gradient_curve"), decoded));
    CHECK(decoded == curves);
}

// set_num_filaments() is a raw resize, not a floor. Mixed-color slots are virtual filaments at
// the tail with no nozzle of their own, so a target that still covers them keeps the mixes, while
// a target at the physical slot count truncates them (and strips every painted facet above the
// new count). Filament slots are independent of the nozzle count, so callers must not derive that
// target from it.
TEST_CASE("Resizing the filament list below a mixed tail drops it", "[Preset][Bundle][FilamentMixer]")
{
    // The 5-slot layout of a 4-tool project carrying one mix of filaments 2 and 3.
    const size_t nozzle_count = 4;
    PresetBundle bundle;
    bundle.set_num_filaments(5u, std::string("#FF0000"));
    bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values =
        { false, false, false, false, true };
    bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values =
        { "", "", "", "", "2,3" };

    REQUIRE(bundle.num_mixed_filaments() == 1);

    SECTION("nozzle count plus the mixed slots preserves the mix") {
        bundle.set_num_filaments(nozzle_count + bundle.num_mixed_filaments(), std::string("#00FF00"));

        CHECK(bundle.filament_presets.size() == 5);
        CHECK(bundle.num_mixed_filaments() == 1);
        CHECK(bundle.is_mixed_filament(4));
        CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values[4] == "2,3");
    }

    SECTION("the nozzle count alone is what truncated it away") {
        bundle.set_num_filaments(nozzle_count, std::string("#00FF00"));

        CHECK(bundle.filament_presets.size() == nozzle_count);
        CHECK(bundle.num_mixed_filaments() == 0);
    }
}

// Select an in-memory printer with the given nozzle count, either feeding every filament through
// shared nozzles (single_extruder_multi_material, as on a Bambu Lab H2D) or giving each nozzle a
// filament of its own (a tool changer).
namespace {
void select_multi_nozzle_printer(PresetBundle &bundle, size_t nozzle_count, bool single_extruder_multi_material)
{
    Preset &printer = add_inmemory_preset(bundle.printers, single_extruder_multi_material ? "Shared Nozzle Printer" : "Tool Changer");
    printer.config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = std::vector<double>(nozzle_count, 0.4);
    printer.config.option<ConfigOptionBool>("single_extruder_multi_material", true)->value = single_extruder_multi_material;
    bundle.printers.select_preset_by_name(printer.name, true);
}
} // namespace

// A printer that maps filaments onto shared nozzles can run fewer filaments than it has nozzles,
// so the sidebar lets the user delete down to one. The deleted slot must not come back in the
// preset list alone, or the project saves a filament with no colour that returns on reload.
TEST_CASE("Deleting a filament on a shared-nozzle printer keeps it deleted", "[Preset][Bundle]")
{
    PresetBundle bundle;
    select_multi_nozzle_printer(bundle, 2, true);
    bundle.set_num_filaments(2u, std::string("#FF0000"));
    REQUIRE(bundle.filament_presets.size() == 2);

    bundle.update_num_filaments(1);

    CHECK(bundle.filament_presets.size() == 1);
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == 1);
}

// A tool changer does not need one filament per tool: an unused tool can carry no material, so a
// shorter list is left alone.
TEST_CASE("A tool changer keeps a shorter filament list", "[Preset][Bundle]")
{
    PresetBundle bundle;
    select_multi_nozzle_printer(bundle, 4, false);
    bundle.filament_presets = { bundle.filaments.get_selected_preset_name() };

    bundle.update_multi_material_filament_presets();

    CHECK(bundle.filament_presets.size() == 1);
}

TEST_CASE("A new toolhead gets the first one's flush multiplier only where the lanes pick the toolheads", "[Preset][Bundle][LaneFeeds]")
{
    const auto [lane_feeds, single_extruder_multi_material, added_multiplier] = GENERATE(table<std::string, bool, double>({
        { "1,1,2,3,4", false, 0.3 },
        { "", false, 1. },
        { "1,1,2,3,4", true, 1. },
    }));
    const bool in_project = GENERATE(true, false);
    CAPTURE(lane_feeds, single_extruder_multi_material, in_project);

    PresetBundle bundle;
    select_multi_nozzle_printer(bundle, 4, single_extruder_multi_material);
    DynamicPrintConfig &printer_config = bundle.printers.get_edited_preset().config;
    printer_config.set_deserialize_strict("lane_feeds", lane_feeds);
    bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values = {0.3};

    // The project settings do not hold lane_feeds, the full config of a print does.
    DynamicPrintConfig full_config = printer_config;
    full_config.apply(bundle.project_config);
    if (in_project)
        bundle.update_multi_material_filament_presets();
    else
        resize_flush_volumes_matrix(full_config, 1, 4);

    check_double_vector((in_project ? bundle.project_config : full_config).option<ConfigOptionFloats>("flush_multiplier")->values,
                        {0.3, added_multiplier, added_multiplier, added_multiplier});
}

TEST_CASE("Toolheads share the first flush multiplier only while the lanes pick them unless another one was set", "[Preset][Bundle][LaneFeeds]")
{
    const std::vector<double> added{0.3, 1., 1.};
    const std::vector<double> shared{0.3, 0.3, 0.3};
    const auto [previous_lane_feeds, lane_feeds, multipliers, expected] =
        GENERATE_COPY(table<std::vector<int>, std::string, std::vector<double>, std::vector<double>>({
            { {}, "1,1,2,3", added, shared },
            { {}, "1,1,2,3", {0.3, 1., 0.8}, {0.3, 1., 0.8} },
            // The lanes picked the toolheads before, so the user can have set these multipliers.
            { {1, 2, 2, 3}, "1,1,2,3", added, added },
            { {1, 1, 2, 3}, "", shared, added },
            { {1, 1, 2, 3}, "", {0.3, 0.3, 0.8}, {0.3, 0.3, 0.8} },
            { {}, "", added, added },
            { {}, "", shared, shared },
        }));
    CAPTURE(previous_lane_feeds, lane_feeds, multipliers);

    PresetBundle bundle;
    select_multi_nozzle_printer(bundle, 3, false);
    bundle.printers.get_edited_preset().config.set_deserialize_strict("lane_feeds", lane_feeds);
    bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values = multipliers;

    bundle.update_flush_multipliers_on_lane_change(previous_lane_feeds);

    CHECK(bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values == expected);
}

TEST_CASE("A printer without lanes does not take over the flush multiplier the lanes of the previous printer shared", "[Preset][Bundle][LaneFeeds]")
{
    PresetBundle bundle;
    select_multi_nozzle_printer(bundle, 4, false);
    DynamicPrintConfig &printer_config = bundle.printers.get_edited_preset().config;
    printer_config.set_deserialize_strict("lane_feeds", "1,1,2,3,4");
    bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values = {0.3, 0.3, 0.3, 0.3};
    const std::vector<int> previous_lane_feeds = configured_lane_feeds(printer_config);
    REQUIRE(previous_lane_feeds == std::vector<int>{1, 1, 2, 3, 4});

    // The steps of a printer switch in the GUI, to a printer the app config remembers nothing for.
    select_multi_nozzle_printer(bundle, 2, true);
    bundle.update_flush_multipliers_on_lane_change(previous_lane_feeds);
    AppConfig app_config;
    bundle.update_selections(app_config);

    check_double_vector(bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values, {0.3, 1.});
}

TEST_CASE("A project opens with its own flush multipliers on a printer whose lanes pick the toolheads", "[Preset][Bundle][LaneFeeds]")
{
    DynamicPrintConfig config = published_pla_file_config();
    config.set_deserialize_strict({{"nozzle_diameter", "0.4,0.4,0.4"},
                                   {"single_extruder_multi_material", "0"},
                                   {"lane_feeds", "1,1,2,3"},
                                   {"flush_multiplier", "0.3,1,1"},
                                   {"flush_volumes_matrix", "0,0,0"}});
    // The GUI normalizes the config before load; mirror that so only the production path runs.
    Preset::normalize(config);

    PresetBundle bundle;
    bundle.load_config_model("test.3mf", std::move(config));

    REQUIRE(bundle.printers.get_edited_preset().config.opt_string("lane_feeds") == "1,1,2,3");
    check_double_vector(bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values, {0.3, 1., 1.});
}

// Slot count is managed independently of the tools on a non-SEMM multi-tool printer: the same
// add/delete APIs the sidebar uses must keep every per-slot array aligned whether the list sits
// below or above the extruder count.
TEST_CASE("A non-SEMM multi-tool printer adds and deletes filament slots independently of its extruders",
          "[Preset][Bundle]")
{
    constexpr size_t extruder_count = 4;
    PresetBundle     bundle;
    select_multi_nozzle_printer(bundle, extruder_count, false);
    add_inmemory_preset(bundle.filaments, "My PLA");

    auto check_slot_arrays = [&bundle](size_t slots) {
        CAPTURE(slots);
        REQUIRE(bundle.filament_presets.size() == slots);
        CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == slots);
        CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_multi_colour")->values.size() == slots);
        CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_colour_type")->values.size() == slots);
        CHECK(bundle.project_config.option<ConfigOptionInts>("filament_map")->values.size() == slots);
        CHECK(bundle.project_config.option<ConfigOptionInts>("filament_nozzle_map")->values.size() == slots);
        CHECK(bundle.project_config.option<ConfigOptionInts>("filament_volume_map")->values.size() == slots);
        CHECK(bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values.size() == slots);
        CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values.size() == slots);
        // Purge data keeps one block per nozzle for the slots that exist.
        CHECK(bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values.size() == extruder_count);
        CHECK(bundle.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values.size() == 2 * slots);
        CHECK(bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values.size() ==
              slots * slots * extruder_count);
    };

    // One material on a four-tool printer (below the extruder count), then a second one.
    bundle.set_num_filaments(1, "#FF0000");
    check_slot_arrays(1);
    bundle.set_num_filaments(2, "#00FF00");
    check_slot_arrays(2);

    // More materials than tools.
    bundle.set_num_filaments(extruder_count + 2, "#0000FF");
    check_slot_arrays(extruder_count + 2);
    // A regular update neither pads nor trims the list.
    bundle.update_multi_material_filament_presets();
    check_slot_arrays(extruder_count + 2);

    // Deleting a middle slot removes exactly that slot from every array.
    bundle.update_num_filaments(1);
    check_slot_arrays(extruder_count + 1);
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values[1] == "#0000FF");

    // Deleting back down to and below the extruder count keeps the arrays aligned.
    while (bundle.filament_presets.size() > 2)
        bundle.update_num_filaments(static_cast<unsigned>(bundle.filament_presets.size() - 1));
    check_slot_arrays(2);
    bundle.update_num_filaments(0);
    check_slot_arrays(1);
}

// The app config keeps each printer's filament list. The next start (load_selections) and a switch
// back to the printer with remember_printer_config on (update_selections) restore it unchanged; the
// list is not padded to the nozzle count on either printer shape.
TEST_CASE("A remembered one-filament list comes back with one filament", "[Preset][Bundle]")
{
    const bool   shared_nozzles = GENERATE(true, false);
    const bool   on_startup     = GENERATE(true, false);
    const size_t nozzle_count   = shared_nozzles ? 2 : 4;
    CAPTURE(shared_nozzles, on_startup);

    AppConfig app_config;
    {
        PresetBundle bundle;
        select_multi_nozzle_printer(bundle, nozzle_count, shared_nozzles);
        add_inmemory_preset(bundle.filaments, "Test Filament");
        bundle.filaments.select_preset_by_name("Test Filament", true);
        // Seed one slot and its colour, then snapshot them as the app does on exit.
        bundle.filament_presets = { "Test Filament" };
        bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values = { "#123456" };
        bundle.export_selections(app_config);
    }

    PresetBundle bundle;
    select_multi_nozzle_printer(bundle, nozzle_count, shared_nozzles);
    add_inmemory_preset(bundle.filaments, "Test Filament");
    if (on_startup)
        bundle.load_selections(app_config);
    else
        bundle.update_selections(app_config);

    CHECK(bundle.filament_presets.size() == 1);
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == 1);
}

static void add_presets_of_one_base(PresetBundle &bundle)
{
    add_inmemory_preset(bundle.printers, "Base 0.4 nozzle").config.set_deserialize_strict("default_nozzle_volume_type", "Standard");
    for (const char *name : {"Modded", "Stock"})
        add_inmemory_preset(bundle.printers, name, "Base 0.4 nozzle").config.set_deserialize_strict("default_nozzle_volume_type", "Standard");
}

TEST_CASE("The app starts with the nozzle flow type saved for the selected printer preset, else for its base", "[Preset][Bundle]")
{
    const bool has_own_entry = GENERATE(false, true);
    CAPTURE(has_own_entry);

    AppConfig app_config;
    app_config.save_nozzle_volume_types_to_config("Base 0.4 nozzle", "High Flow");
    if (has_own_entry)
        app_config.save_nozzle_volume_types_to_config("Stock", "Standard");
    app_config.set("presets", PRESET_PRINTER_NAME, "Stock");

    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    bundle.load_selections(app_config);

    REQUIRE(bundle.printers.get_selected_preset_name() == "Stock");
    CHECK(bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values == std::vector<int>{has_own_entry ? nvtStandard : nvtHighFlow});
}

TEST_CASE("A nozzle flow type is remembered for the selected printer preset only", "[Preset][Bundle]")
{
    AppConfig    app_config;
    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    bundle.printers.select_preset_by_name("Modded", true);
    auto      &types      = bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values;
    const auto remembered = [&](const char *name) {
        return bundle.remembered_nozzle_volume_types(app_config, *bundle.printers.find_preset(name));
    };

    types = {nvtHighFlow};
    bundle.remember_nozzle_volume_types(app_config);
    CHECK(remembered("Modded") == std::vector<int>{nvtHighFlow});
    CHECK(remembered("Stock") == std::vector<int>{nvtStandard});
    CHECK(remembered("Base 0.4 nozzle") == std::vector<int>{nvtStandard});
}

TEST_CASE("A Hybrid nozzle flow type is remembered until the app closes, then as the printer's default", "[Preset][Bundle]")
{
    AppConfig app_config;
    const auto remembered = [&app_config](const PresetBundle &bundle) {
        return bundle.remembered_nozzle_volume_types(app_config, *bundle.printers.find_preset("Modded"));
    };
    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    bundle.printers.select_preset_by_name("Modded", true);
    bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values = {nvtHybrid};
    bundle.remember_nozzle_volume_types(app_config);
    CHECK(remembered(bundle) == std::vector<int>{nvtHybrid});

    PresetBundle next_session;
    add_presets_of_one_base(next_session);
    CHECK(remembered(next_session) == std::vector<int>{nvtStandard});
}

TEST_CASE("A rack with different default nozzles is Hybrid again in the next session", "[Preset][Bundle]")
{
    AppConfig  app_config;
    const auto add_rack = [](PresetBundle &bundle) {
        Preset &rack = add_inmemory_preset(bundle.printers, "Rack 0.4 nozzle");
        rack.config.set_deserialize_strict("extruder_max_nozzle_count", "3");
        rack.config.set_deserialize_strict("default_nozzle_volume_type", "Standard,TPU285,Standard");
        bundle.printers.select_preset_by_name("Rack 0.4 nozzle", true);
    };
    const auto flow_types = [](PresetBundle &bundle) {
        return bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values;
    };
    PresetBundle bundle;
    add_rack(bundle);
    bundle.load_remembered_nozzle_volume_types(app_config);
    CHECK(flow_types(bundle) == std::vector<int>{nvtHybrid});
    bundle.remember_nozzle_volume_types(app_config);

    PresetBundle next_session;
    add_rack(next_session);
    next_session.load_remembered_nozzle_volume_types(app_config);
    CHECK(flow_types(next_session) == std::vector<int>{nvtHybrid});
}

static ConfigOptionStrings *nozzle_counts(Preset &preset) { return preset.config.option<ConfigOptionStrings>("extruder_nozzle_stats", true); }

TEST_CASE("The nozzle counts of a Hybrid extruder come back after a preset switch and after discarding changes", "[Preset][Bundle]")
{
    const bool switch_preset = GENERATE(false, true);
    CAPTURE(switch_preset);

    const std::vector<std::string> mixed_counts{"Standard#3|High Flow#3"};
    AppConfig                      app_config;
    PresetBundle                   bundle;
    add_presets_of_one_base(bundle);
    nozzle_counts(*bundle.printers.find_preset("Modded"))->values = {"Standard#6"};
    bundle.printers.select_preset_by_name("Modded", true);
    bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values = {nvtHybrid};
    nozzle_counts(bundle.printers.get_edited_preset())->values = mixed_counts;
    bundle.remember_nozzle_volume_types(app_config);
    CHECK_FALSE(bundle.printers.current_is_dirty());

    if (switch_preset)
        for (const char *name : {"Stock", "Modded"}) {
            bundle.printers.select_preset_by_name(name, true);
            bundle.load_remembered_nozzle_volume_types(app_config);
        }
    else
        bundle.printers.discard_current_changes();
    CHECK_FALSE(bundle.printers.get_edited_preset().config.has("extruder_nozzle_stats"));

    REQUIRE(bundle.restore_nozzle_counts());
    CHECK(nozzle_counts(bundle.printers.get_edited_preset())->values == mixed_counts);
    CHECK_FALSE(bundle.printers.current_is_dirty());
}

TEST_CASE("Remembering nozzle counts keeps the flow types remembered for the printer preset", "[Preset][Bundle]")
{
    AppConfig    app_config;
    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    bundle.printers.select_preset_by_name("Modded", true);
    auto &types = bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values;
    types       = {nvtHighFlow};
    bundle.remember_nozzle_volume_types(app_config);

    types = {nvtStandard};
    nozzle_counts(bundle.printers.get_edited_preset())->values = {"Standard#4"};
    bundle.remember_nozzle_counts();
    bundle.load_remembered_nozzle_volume_types(app_config);

    CHECK(types == std::vector<int>{nvtHighFlow});
    CHECK(app_config.get_nozzle_volume_types_from_config("Modded") == "High Flow");
    CHECK_FALSE(bundle.restore_nozzle_counts());
}

TEST_CASE("A printer preset takes the nozzle counts of its base only with the base's flow types", "[Preset][Bundle]")
{
    const bool has_own_entry = GENERATE(false, true);
    CAPTURE(has_own_entry);

    AppConfig app_config;
    if (has_own_entry)
        app_config.save_nozzle_volume_types_to_config("Modded", "High Flow");
    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    bundle.printers.select_preset_by_name("Base 0.4 nozzle", true);
    auto &types = bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values;
    types       = {nvtHighFlow};
    nozzle_counts(bundle.printers.get_edited_preset())->values = {"High Flow#4"};
    bundle.remember_nozzle_volume_types(app_config);

    bundle.printers.select_preset_by_name("Modded", true);
    bundle.load_remembered_nozzle_volume_types(app_config);

    CHECK(types == std::vector<int>{nvtHighFlow});
    CHECK(bundle.restore_nozzle_counts() == !has_own_entry);
}

TEST_CASE("Selecting a printer preset saved with other nozzle counts does not show it as modified", "[Preset][Bundle]")
{
    AppConfig    app_config;
    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    nozzle_counts(*bundle.printers.find_preset("Modded"))->values = {"High Flow#1"};
    bundle.printers.select_preset_by_name("Modded", true);

    bundle.load_remembered_nozzle_volume_types(app_config);
    nozzle_counts(bundle.printers.get_edited_preset())->values = {"Standard#1"};

    CHECK_FALSE(bundle.printers.current_is_dirty());
}

TEST_CASE("Nozzle counts leave the saved printer preset only while preset sync is not copying it", "[Preset][Bundle]")
{
    const bool load = GENERATE(false, true);
    CAPTURE(load);

    AppConfig    app_config;
    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    nozzle_counts(*bundle.printers.find_preset("Modded"))->values = {"Standard#1"};
    bundle.printers.select_preset_by_name("Modded", true);
    const DynamicPrintConfig &saved = bundle.printers.get_selected_preset().config;

    bundle.printers.lock();
    auto change = std::async(std::launch::async, [&] {
        if (load)
            bundle.load_remembered_nozzle_volume_types(app_config);
        else
            bundle.remember_nozzle_counts();
    });
    const bool waited = change.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout;
    const bool kept   = saved.has("extruder_nozzle_stats");
    bundle.printers.unlock();
    change.get();

    CHECK(waited);
    CHECK(kept);
    CHECK_FALSE(saved.has("extruder_nozzle_stats"));
}

TEST_CASE("The project gets a nozzle flow type for each extruder of the edited printer preset", "[Preset][Bundle]")
{
    AppConfig    app_config;
    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    bundle.printers.select_preset_by_name("Modded", true);
    bundle.printers.get_edited_preset().config.set_deserialize_strict("nozzle_diameter", "0.4,0.4,0.4,0.4");

    bundle.load_remembered_nozzle_volume_types(app_config);

    CHECK(bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values == std::vector<int>(4, nvtStandard));
}

TEST_CASE("The flushing volumes saved for a printer preset name the nozzle flow types in use", "[Preset][Bundle]")
{
    AppConfig    app_config;
    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    bundle.printers.select_preset_by_name("Modded", true);
    bundle.filament_presets = {bundle.filaments.get_selected_preset_name()};
    auto &types = bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values;
    types       = {nvtHighFlow};

    bundle.export_selections(app_config);
    types = {nvtStandard};

    CHECK(bundle.remembered_flushing_volume_types(app_config, "Modded") == std::vector<int>{nvtHighFlow});
    CHECK(bundle.remembered_flushing_volume_types(app_config, "Stock").empty());
}

TEST_CASE("A Hybrid extruder's flushing volumes are for the first flow type in its nozzle counts", "[Preset][Bundle]")
{
    const auto [counts, type] = GENERATE(table<std::string, NozzleVolumeType>({{"", nvtStandard},
                                                                               {"High Flow#6", nvtHighFlow},
                                                                               {"Standard#3|High Flow#3", nvtStandard}}));
    CAPTURE(counts);

    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    bundle.printers.select_preset_by_name("Modded", true);
    bundle.printers.get_edited_preset().config.set_deserialize_strict("nozzle_diameter", "0.4,0.4");
    nozzle_counts(bundle.printers.get_edited_preset())->values = {"High Flow#1", counts};
    bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values = {nvtHighFlow, nvtHybrid};

    CHECK(bundle.flushing_volume_types() == std::vector<int>{nvtHighFlow, type});
}

TEST_CASE("Saving printer changes remembers the project's nozzle flow type for a new preset, not for the selected one", "[Preset][Bundle]")
{
    const std::string name = GENERATE("Modded", "Copy");
    CAPTURE(name);

    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;
    fs::create_directories(data_dir.tmp.path() / PRESET_PRINTER_NAME);
    PresetsConfigSubstitutions substitutions;
    bundle.printers.load_presets(data_dir.tmp.path().string(), PRESET_PRINTER_NAME, substitutions,
                                 ForwardCompatibilitySubstitutionRule::EnableSilent);
    add_presets_of_one_base(bundle);
    AppConfig app_config;
    app_config.save_nozzle_volume_types_to_config("Modded", "Standard");
    bundle.printers.find_preset("Modded")->file = (data_dir.tmp.path() / PRESET_PRINTER_NAME / "Modded.json").string();
    REQUIRE(bundle.printers.select_preset_by_name("Modded", true));
    bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values = {nvtHighFlow};

    bundle.save_changes_for_preset(app_config, name, Preset::TYPE_PRINTER, {});

    REQUIRE(bundle.printers.get_selected_preset_name() == name);
    CHECK(app_config.get_nozzle_volume_types_from_config("Modded") == "Standard");
    CHECK(app_config.get_nozzle_volume_types_from_config("Copy") == (name == "Copy" ? "High Flow" : ""));
}

TEST_CASE("Deleting a preset leaves another one selected with its changes", "[Preset][Bundle]")
{
    const std::string deleted = GENERATE("Modded", "Stock");
    const std::string kept    = deleted == "Modded" ? "Stock" : "Modded";
    CAPTURE(deleted);

    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    bundle.printers.select_preset_by_name(kept, true);
    bundle.printers.get_edited_preset().config.set_deserialize_strict("printable_height", "123");

    REQUIRE(bundle.printers.delete_preset(deleted, true));
    bundle.replace_deleted_selections();

    CHECK(bundle.printers.get_selected_preset_name() == kept);
    CHECK(bundle.printers.get_edited_preset().config.opt_float("printable_height") == 123);
}

TEST_CASE("A deleted selected preset is replaced by the one it inherits from, else by the first visible one", "[Preset][Bundle]")
{
    const std::string base = GENERATE("Base 0.4 nozzle", "");
    CAPTURE(base);

    PresetBundle bundle;
    for (PresetCollection *presets : {static_cast<PresetCollection *>(&bundle.printers), &bundle.filaments}) {
        add_inmemory_preset(*presets, "Base 0.4 nozzle");
        add_inmemory_preset(*presets, "Another");
        add_inmemory_preset(*presets, "Zero", base);
        presets->select_preset_by_name("Zero", true);
    }
    bundle.filament_presets = {"Another", "Zero"};

    REQUIRE(bundle.printers.delete_preset("Zero", true));
    REQUIRE(bundle.filaments.delete_preset("Zero", true));
    bundle.replace_deleted_selections();

    const std::string replacement = base.empty() ? "Another" : base;
    CHECK(bundle.printers.get_selected_preset_name() == replacement);
    CHECK(bundle.printers.get_edited_preset().name == replacement);
    CHECK(bundle.filament_presets == std::vector<std::string>{"Another", bundle.filaments.get_selected_preset_name()});
    CHECK(bundle.filaments.get_selected_preset_name() == replacement);
}

TEST_CASE("Dropping a project's own printer preset brings back the nozzle flow type of the preset that replaces it", "[Preset][Bundle]")
{
    AppConfig    app_config;
    PresetBundle bundle;
    add_presets_of_one_base(bundle);
    add_inmemory_preset(bundle.printers, "In Project", "Base 0.4 nozzle").is_project_embedded = true;
    bundle.printers.select_preset_by_name("In Project", true);
    auto &types = bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values;
    types       = {nvtHighFlow};

    bundle.reset_project_embedded_presets(app_config);

    REQUIRE(bundle.printers.get_selected_preset_name() == "Base 0.4 nozzle");
    CHECK(types == std::vector<int>{nvtStandard});
}

// A saved list with more slots than the printer has extruders must come back at its saved size:
// the extra slots are materials sharing a path, not surplus tools to discard.
TEST_CASE("A saved filament list longer than the extruder count is restored unchanged", "[Preset][Bundle]")
{
    AppConfig app_config;
    {
        PresetBundle bundle;
        select_multi_nozzle_printer(bundle, 2, false);
        add_inmemory_preset(bundle.filaments, "Test Filament");
        bundle.filaments.select_preset_by_name("Test Filament", true);
        bundle.filament_presets = { "Test Filament" };
        bundle.set_num_filaments(4u, "#123456");
        bundle.export_selections(app_config);
    }

    PresetBundle bundle;
    select_multi_nozzle_printer(bundle, 2, false);
    add_inmemory_preset(bundle.filaments, "Test Filament");
    bundle.load_selections(app_config);

    CHECK(bundle.filament_presets.size() == 4);
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == 4);
}

// A one-colour project opens with that one filament rather than one per nozzle, on shared-nozzle
// printers (as Bambu Studio saves for an H2D or X2D) and on tool changers alike.
TEST_CASE("A one-filament project opens with one filament", "[Preset][Bundle]")
{
    const bool shared_nozzles = GENERATE(true, false);
    CAPTURE(shared_nozzles);
    DynamicPrintConfig config = published_pla_file_config();
    config.opt<ConfigOptionFloats>("nozzle_diameter")->values = { 0.4, 0.4 };
    config.option<ConfigOptionBool>("single_extruder_multi_material", true)->value = shared_nozzles;
    // The GUI normalizes the config before load; mirror that so only the production path runs.
    Preset::normalize(config);

    PresetBundle bundle;
    bundle.load_config_model("test.3mf", std::move(config));

    CHECK(bundle.filament_presets.size() == 1);
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == 1);
}

// A "published" 3MF keeps the user's currently-selected presets and overlays only the
// author-selected process keys onto the edited preset (mirrors the GUI load path: normalize
// before load_config_model, then the overlay in load_config_file_config).
TEST_CASE("Published 3MF overlays only the author-selected process keys onto the edited preset", "[Preset][Bundle][Published]")
{
    // The file config the GUI builds from a .3mf's project settings.
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        // The loader derives the filament count from filament_colour and throws when it is
        // empty; a 3mf always carries it.
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
        config.opt_float("layer_height") = 0.28;                       // process scalar
        config.opt<ConfigOptionFloats>("wiping_volumes_extruders")->values = { 140., 150. }; // matching-size vector
        config.opt<ConfigOptionStrings>("post_process")->values = { "script-a", "script-b" }; // mismatched vector
        config.opt<ConfigOptionInts>("nozzle_temperature")->values = { 220 }; // filament key (not applied anywhere)
        // Structural (denylisted) key: must be silently ignored. full_print_config() omits the
        // *_settings_id keys, so create one explicitly.
        config.opt_string("print_settings_id", true) = "file process";
        config.opt<ConfigOptionFloats>("flush_multiplier")->values = { 2., 2. }; // must NOT cross over
        config.opt<ConfigOptionFloats>("wipe_tower_x")->values = { 100. };       // plate geometry, does cross over
        config.opt<ConfigOptionFloat>("wipe_tower_rotation_angle")->value = 45.; // published-only plate geometry, crosses over
        config.option("curr_bed_type")->setInt(BedType::btPC);                   // must NOT cross over
        return config;
    };

    const std::vector<std::string> published_keys = {
        "layer_height", "wiping_volumes_extruders", "post_process", "nozzle_temperature", "print_settings_id"
    };

    PresetBundle bundle;
    const std::string pre_load_name = bundle.prints.get_edited_preset().name;
    const size_t      pre_load_size = bundle.prints.size();

    // The edited presets are the overlay targets: recognizable pre-load values.
    bundle.prints.get_edited_preset().config.opt_float("layer_height") = 0.1;
    bundle.prints.get_edited_preset().config.opt<ConfigOptionFloats>("wiping_volumes_extruders")->values = { 10., 20. };
    bundle.prints.get_edited_preset().config.opt<ConfigOptionStrings>("post_process")->values = { "existing-script" };
    bundle.prints.get_edited_preset().config.opt_string("print_settings_id") = "user process";
    // Capture the ctor-seeded project_config values so the assertions below check the load
    // leaves them untouched rather than hardcoding the defaults.
    const std::vector<std::string> seed_filament_colour  = bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;
    const std::vector<double>      seed_flush_multiplier = bundle.project_config.opt<ConfigOptionFloats>("flush_multiplier")->values;
    const int                      seed_bed_type         = bundle.project_config.option("curr_bed_type")->getInt();

    DynamicPrintConfig config = make_file_config();
    // The GUI normalizes the config before load; mirror that so only the production path runs.
    Preset::normalize(config);

    PublishedConfig pub;
    pub.published      = true;
    pub.published_keys = published_keys;
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // a) Process scalar overlaid; matching-size vector applied, mismatched one lands in
    // skipped_keys; applied keys are not reported.
    CHECK_THAT(bundle.prints.get_edited_preset().config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.28, 0.000001));
    check_double_vector(bundle.prints.get_edited_preset().config.opt<ConfigOptionFloats>("wiping_volumes_extruders")->values, { 140., 150. });
    CHECK(bundle.prints.get_edited_preset().config.opt<ConfigOptionStrings>("post_process")->values == std::vector<std::string>{ "existing-script" });
    CHECK(contains_key(pub.skipped_keys, "post_process"));
    CHECK_FALSE(contains_key(pub.skipped_keys, "layer_height"));
    CHECK_FALSE(contains_key(pub.skipped_keys, "wiping_volumes_extruders"));

    // b) A filament key is never applied anywhere and is reported as skipped.
    CHECK(bundle.prints.get_edited_preset().config.option("nozzle_temperature") == nullptr);
    CHECK(contains_key(pub.skipped_keys, "nozzle_temperature"));

    // c) A structural key is silently ignored: neither applied nor reported as skipped.
    CHECK(bundle.prints.get_edited_preset().config.opt_string("print_settings_id") == "user process");
    CHECK_FALSE(contains_key(pub.skipped_keys, "print_settings_id"));

    // d) Only plate/bed geometry crosses in published mode: filament/purge data and bed type
    // stay at the ctor seeds.
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values == seed_filament_colour);
    CHECK(bundle.project_config.opt<ConfigOptionFloats>("flush_multiplier")->values == seed_flush_multiplier);
    CHECK(bundle.project_config.option("curr_bed_type")->getInt() == seed_bed_type);
    check_double_vector(bundle.project_config.opt<ConfigOptionFloats>("wipe_tower_x")->values, { 100. });
    CHECK_THAT(bundle.project_config.opt<ConfigOptionFloat>("wipe_tower_rotation_angle")->value, Catch::Matchers::WithinAbs(45., 0.000001));

    // e) The published path keeps the user's currently-selected presets: same preset, same size.
    CHECK(bundle.prints.get_edited_preset().name == pre_load_name);
    CHECK(bundle.prints.size() == pre_load_size);

    // f) Non-published control: the overlay is disabled, the file's presets are imported
    // instead, and no skipped_keys are produced.
    PresetBundle     control_bundle;
    const size_t     control_pre_size = control_bundle.prints.size();
    PublishedConfig  control_pub;
    control_pub.published      = false;
    control_pub.published_keys = published_keys;
    DynamicPrintConfig control_config = make_file_config();
    Preset::normalize(control_config);
    control_bundle.load_config_model("test.3mf", std::move(control_config), Semver(), &control_pub);

    CHECK(control_pub.skipped_keys.empty());
    CHECK(control_bundle.prints.size() > control_pre_size);
    // The file's layer_height reached the edited preset via the normal import, not the overlay.
    CHECK_THAT(control_bundle.prints.get_edited_preset().config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.28, 0.000001));
}

// The published printer overlay is restricted to the publishable retraction/z-hop allowlist:
// matching-size vectors apply, mismatched vectors are reported as skipped, and any other
// printer-class key (e.g. machine_start_gcode) is contract-excluded (never applied, never
// reported).
TEST_CASE("Published 3MF overlays only the allowlisted retraction and z-hop keys onto the edited printer preset", "[Preset][Bundle][Published]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
    Preset::normalize(config);
    config.opt<ConfigOptionFloats>("retraction_length")->values = { 1.4 };         // matching size (1 extruder)
    config.opt<ConfigOptionFloats>("retraction_speed")->values = { 45., 55. };     // size 2: mismatched
    config.opt_string("machine_start_gcode") = "G28 ; from file";                  // outside the allowlist

    PresetBundle bundle;
    bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.8 };
    // A recognizable non-default value: the skipped mismatch below must leave it untouched
    // (asserting the default instead would silently test PrintConfig's retraction_speed).
    bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_speed")->values = { 33. };
    bundle.printers.get_edited_preset().config.opt_string("machine_start_gcode") = "G28 ; user";

    PublishedConfig pub;
    pub.published      = true;
    pub.published_keys = { "retraction_length", "retraction_speed", "machine_start_gcode" };
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // Matching-size retraction vector applied; mismatched vector reported as skipped and the
    // receiver's own value survives.
    check_double_vector(bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values, { 1.4 });
    check_double_vector(bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_speed")->values, { 33. });
    CHECK(contains_key(pub.skipped_keys, "retraction_speed"));
    // Contract-excluded printer key: silently ignored, absent from skipped_keys.
    CHECK(bundle.printers.get_edited_preset().config.opt_string("machine_start_gcode") == "G28 ; user");
    CHECK_FALSE(contains_key(pub.skipped_keys, "machine_start_gcode"));
}

// A published 3MF carries per-slot material keys; on load they are applied positionally to the
// receiver's slot N (a key-only entry has no type gate), written onto the slot's stored preset
// in place.
TEST_CASE("Published 3MF applies positional material keys onto the receiver's material presets", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        // Two filament slots; filament_diameter drives the normalized per-slot vector sizes.
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
        // Keep the multi-extruder consistency validation happy for a 2-slot config.
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PETG" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFT99" };
        // Author per-slot retraction values. These are per-filament override keys that are not
        // members of the static PrintRegionConfig, so full_print_config() omits them and they
        // must be created explicitly (as nullable, matching the real 3MF project config).
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9, 1.2 };
        config.option<ConfigOptionFloatsNullable>("filament_z_hop", true)->values = { 0.2, 0.3 };
        return config;
    };

    PresetBundle bundle;
    Preset &pla  = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.filament_id = "GFL99";
    pla.config.opt_string("filament_type", 0u)   = "PLA";
    pla.config.opt_string("filament_vendor", 0u) = "Generic";
    pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    pla.config.opt<ConfigOptionStrings>("filament_settings_id")->values = { "receiver-pla" };
    Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
    petg.filament_id = "GFT99";
    petg.config.opt_string("filament_type", 0u)   = "PETG";
    petg.config.opt_string("filament_vendor", 0u) = "Generic";
    petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
    petg.config.opt<ConfigOptionFloatsNullable>("filament_z_hop", true)->values = { 0.1 };
    bundle.filament_presets = { "My PLA", "My PETG" };

    PublishedMaterialEntry pla_entry;
    pla_entry.filament_id = "GFL99";
    pla_entry.slot        = 0; // the author's PLA slot
    pla_entry.keys        = { "filament_retraction_length", "filament_settings_id" };
    PublishedMaterialEntry petg_entry;
    petg_entry.filament_id = "GFT99";
    petg_entry.slot        = 1; // the author's PETG slot
    petg_entry.keys        = { "filament_retraction_length", "filament_z_hop" };
    // A slot-less entry (no slot field, only possible in hand-crafted files): silently skipped.
    PublishedMaterialEntry noslot_entry;
    noslot_entry.filament_type = "ABS";
    noslot_entry.keys          = { "filament_retraction_length" };

    PublishedConfig pub;
    pub.published      = true;
    pub.material_keys  = { pla_entry, petg_entry, noslot_entry };
    DynamicPrintConfig config = make_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The author's slot values are written onto the receiver's stored presets in place.
    check_double_vector(bundle.filaments.find_preset("My PLA")->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
    check_double_vector(bundle.filaments.find_preset("My PETG")->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 1.2 });
    check_double_vector(bundle.filaments.find_preset("My PETG")->config.opt<ConfigOptionFloatsNullable>("filament_z_hop")->values, { 0.3 });
    // Structural keys inside a material entry are silently ignored: the receiver's own
    // filament_settings_id is untouched and nothing is reported for it.
    CHECK(bundle.filaments.find_preset("My PLA")->config.opt<ConfigOptionStrings>("filament_settings_id")->values == std::vector<std::string>{ "receiver-pla" });
    CHECK_FALSE(contains_key(pub.skipped_keys, "material:GFL99 (filament_settings_id)"));
    // Everything applied; the slot-less entry produced no skipped entry.
    CHECK(pub.skipped_keys.empty());
}

// An enabled slot with no key rows publishes its identity only: its colour and type. On load the
// type gate passes, the author's colour reaches the slot, and no key is written or reported.
TEST_CASE("Published 3MF applies an identity-only material entry", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.filament_id = "GFL99";
    pla.config.opt_string("filament_type", 0u)   = "PLA";
    pla.config.opt_string("filament_vendor", 0u) = "Generic";
    pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    bundle.filament_presets = { "My PLA" };

    PublishedMaterialEntry entry;
    entry.slot               = 0;
    entry.publish_type       = true;
    entry.publish_type_value = "PLA";
    entry.publish_color      = true;
    entry.color              = "#00FF00";

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    DynamicPrintConfig config = published_pla_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The slot keeps its own material: nothing was replaced and no key was skipped.
    CHECK(bundle.filament_presets[0] == "My PLA");
    CHECK(pub.material_replacements.empty());
    CHECK(pub.skipped_keys.empty());
    check_double_vector(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
    // The published colour is the slot's colour.
    CHECK(bundle.project_config.opt_string("filament_colour", 0u) == "#00FF00");
}

// A "full publish" slot serializes the whole filament. On load the slot always receives a
// standalone detached copy of the author's material - created even when the receiver's own
// material matches the published type - and no receiver library preset is ever mutated.
TEST_CASE("Published 3MF full-published slots are imported as standalone detached copies", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        // Two author slots; filament_diameter drives the normalized per-slot vector sizes.
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PETG" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFT99" };
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9, 1.2 };
        return config;
    };
    // The full dump of slot 0, publishing the whole filament as type "ABS".
    auto make_full_abs_entry = [] {
        PublishedMaterialEntry entry;
        entry.slot                = 0;
        entry.full                = true;
        entry.publish_type        = true;
        entry.publish_type_value  = "ABS";
        entry.full_keys           = { "filament_retraction_length" };
        return entry;
    };

    SECTION("type match still creates a detached copy instead of mutating the receiver material") {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        bundle.filament_presets = { "My PLA", "My PLA" };

        PublishedMaterialEntry full = make_full_abs_entry();
        full.publish_type_value     = "PLA"; // author requires PLA, receiver slot is PLA

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { full };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // The type matches, but the import still detaches: the slot lands on a fresh copy
        // named from the published type (no identity fields in this entry), carrying the
        // author's values; the receiver's own material is untouched.
        CHECK(bundle.filament_presets[0] == "PLA");
        Preset *copy = bundle.filaments.find_preset("PLA", false, true);
        REQUIRE(copy != nullptr);
        check_double_vector(copy->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
        check_double_vector(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
        CHECK(pub.skipped_keys.empty());
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 0: My PLA -> PLA");
    }

    SECTION("type mismatch also detaches: a fresh same-type copy replaces the slot") {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        Preset &abs = add_inmemory_preset(bundle.filaments, "My ABS");
        abs.config.opt_string("filament_type", 0u) = "ABS";
        abs.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.3 };
        bundle.filament_presets = { "My PLA" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_full_abs_entry() };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 1);
        // No substitution search runs: a brand-new copy named after the published type is
        // created and both pre-existing presets stay exactly as they were.
        CHECK(bundle.filament_presets[0] == "ABS");
        Preset *copy = bundle.filaments.find_preset("ABS", false, true);
        REQUIRE(copy != nullptr);
        check_double_vector(copy->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
        check_double_vector(bundle.filaments.find_preset("My ABS", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.3 });
        check_double_vector(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
        CHECK(pub.skipped_keys.empty());
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 0: My PLA -> ABS");
    }

    SECTION("the author's identity rides on the copy when the type has no library match") {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        Preset &other = add_inmemory_preset(bundle.filaments, "Other PLA");
        other.config.opt_string("filament_type", 0u) = "PLA";
        other.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.7 };
        bundle.filament_presets = { "My PLA" };

        PublishedMaterialEntry full = make_full_abs_entry();
        // The dump carries the identity too, so the created copy takes the author's type
        // and vendor instead of the baseline clone's.
        full.full_keys = { "filament_retraction_length", "filament_type", "filament_vendor" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { full };
        DynamicPrintConfig config = make_file_config();
        // The author's slot 0 really is ABS.
        config.opt<ConfigOptionStrings>("filament_type")->values = { "ABS", "PETG" };
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // No ABS preset needs to exist in the library: the copy carries the author's values,
        // type and vendor included. Neither receiver preset was touched.
        CHECK(bundle.filament_presets[0] == "ABS");
        Preset *copy = bundle.filaments.find_preset("ABS", false, true);
        REQUIRE(copy != nullptr);
        check_double_vector(copy->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
        CHECK(copy->config.opt_string("filament_type", 0u) == "ABS");
        CHECK(copy->config.opt_string("filament_vendor", 0u) == "Generic");
        check_double_vector(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
        CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt_string("filament_type", 0u) == "PLA");
        check_double_vector(bundle.filaments.find_preset("Other PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.7 });
        CHECK(pub.skipped_keys.empty());
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 0: My PLA -> ABS");
    }
}

// The author's preset name travels in the file and names the created standalone copy (variant
// tail stripped), regardless of what the receiver's library holds: an exact-name library preset
// is never reused nor mutated.
TEST_CASE("Published 3MF imports a full material under the author's stripped name", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "OGFL99" };
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9 };
        return config;
    };

    auto add_pla = [](PresetBundle &bundle, const char *name, const char *id, const char *vendor, const char *setting_id) {
        Preset &preset = add_inmemory_preset(bundle.filaments, name);
        preset.filament_id = id;
        preset.setting_id  = setting_id;
        preset.config.opt_string("filament_type", 0u) = "PLA";
        preset.config.opt_string("filament_vendor", 0u) = vendor;
        preset.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        return &preset;
    };

    SECTION("an exact-name library preset exists: a detached copy is created beside it") {
        PresetBundle bundle;
        Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
        petg.config.opt_string("filament_type", 0u) = "PETG";
        petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
        add_pla(bundle, "Generic PLA @System", "OGFL99", "Generic", "RcBNzytWgwRrwXXz");
        add_pla(bundle, "Bambu PLA Basic @System", "OGFA00", "Bambu Lab", "zkc85XTKi4cb6cOw");
        bundle.filament_presets = { "My PETG" };

        PublishedMaterialEntry entry;
        entry.slot               = 0;
        entry.full               = true;
        entry.publish_type       = true;
        entry.publish_type_value = "PLA";
        entry.filament_id        = "OGFL99";
        entry.filament_vendor    = "Generic";
        entry.setting_id         = "RcBNzytWgwRrwXXz";
        entry.preset_name        = "Generic PLA @System";
        entry.full_keys          = { "filament_retraction_length" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // The copy is named after the stripped author name; the receiver's exact-name preset
        // keeps its own values.
        CHECK(bundle.filament_presets[0] == "Generic PLA");
        check_double_vector(bundle.filaments.find_preset("Generic PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
        check_double_vector(bundle.filaments.find_preset("Generic PLA @System", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
        check_double_vector(bundle.filaments.find_preset("My PETG", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.6 });
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 0: My PETG -> Generic PLA");
        CHECK(pub.skipped_keys.empty());
    }

    SECTION("only the name is present (broken/stale ids): the copy is still created") {
        PresetBundle bundle;
        Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
        petg.config.opt_string("filament_type", 0u) = "PETG";
        petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
        add_pla(bundle, "Generic PLA @System", "OGFL99", "Generic", "RcBNzytWgwRrwXXz");
        add_pla(bundle, "Bambu PLA Basic @System", "OGFA00", "Bambu Lab", "zkc85XTKi4cb6cOw");
        bundle.filament_presets = { "My PETG" };

        PublishedMaterialEntry entry;
        entry.slot               = 0;
        entry.full               = true;
        entry.publish_type       = true;
        entry.publish_type_value = "PLA";
        entry.preset_name        = "Generic PLA @System";
        entry.full_keys          = { "filament_retraction_length" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        CHECK(bundle.filament_presets[0] == "Generic PLA");
        check_double_vector(bundle.filaments.find_preset("Bambu PLA Basic @System", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 0: My PETG -> Generic PLA");
        CHECK(pub.skipped_keys.empty());
    }

    SECTION("grown slot (author slot 1) receives its own detached copy") {
        auto two_slot_config = [] {
            DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
            config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
            config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2 };
            config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard" };
            config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#FFFF00" };
            config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA" };
            config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic" };
            config.opt<ConfigOptionStrings>("filament_ids")->values = { "OGFL99", "OGFL99" };
            config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9, 0.8 };
            return config;
        };

        PresetBundle bundle;
        Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
        petg.config.opt_string("filament_type", 0u) = "PETG";
        petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
        add_pla(bundle, "Generic PLA @System", "OGFL99", "Generic", "RcBNzytWgwRrwXXz");
        add_pla(bundle, "Bambu PLA Basic @System", "OGFA00", "Bambu Lab", "zkc85XTKi4cb6cOw");
        bundle.filament_presets = { "My PETG" };

        PublishedMaterialEntry entry;
        entry.slot               = 1;
        entry.full               = true;
        entry.publish_type       = true;
        entry.publish_type_value = "PLA";
        entry.preset_name        = "Generic PLA @System";
        entry.full_keys          = { "filament_retraction_length" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = two_slot_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 2);
        CHECK(bundle.filament_presets[0] == "My PETG");
        // The grown slot seeds the receiver's last preset ("My PETG"), then the full material
        // detaches onto a copy carrying the author's slot-1 value; "Generic PLA @System" is
        // left untouched.
        CHECK(bundle.filament_presets[1] == "Generic PLA");
        check_double_vector(bundle.filaments.find_preset("Generic PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.8 });
        check_double_vector(bundle.filaments.find_preset("Generic PLA @System", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 1: My PETG -> Generic PLA");
        CHECK(pub.skipped_keys.empty());
    }
}

// The stripped author name can collide with an existing library preset ("Generic PLA"): the
// created copy must uniquify with the "(Published)" suffix rather than overwrite, reuse or
// mutate any of the receiver's own presets.
TEST_CASE("Published 3MF uniquifies an imported full material name on collision", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
    petg.config.opt_string("filament_type", 0u) = "PETG";
    petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
    // A legacy bundle preset literally named "Generic PLA" - collides with the stripped name.
    Preset &bare = add_inmemory_preset(bundle.filaments, "Generic PLA");
    bare.config.opt_string("filament_type", 0u) = "PLA";
    bare.config.opt_string("filament_vendor", 0u) = "Generic";
    bare.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    // The author's exact preset.
    Preset &qidi = add_inmemory_preset(bundle.filaments, "Generic PLA @Qidi Q2 0.4 nozzle");
    qidi.config.opt_string("filament_type", 0u) = "PLA";
    qidi.config.opt_string("filament_vendor", 0u) = "Generic";
    qidi.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    // The Orca library preset.
    Preset &sys = add_inmemory_preset(bundle.filaments, "Generic PLA @System");
    sys.config.opt_string("filament_type", 0u) = "PLA";
    sys.config.opt_string("filament_vendor", 0u) = "Generic";
    sys.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    bundle.filament_presets = { "My PETG" };

    PublishedMaterialEntry entry;
    entry.slot               = 0;
    entry.full               = true;
    entry.publish_type       = true;
    entry.publish_type_value = "PLA";
    entry.preset_name        = "Generic PLA @Qidi Q2 0.4 nozzle";
    entry.full_keys          = { "filament_retraction_length" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    DynamicPrintConfig config = published_pla_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The copy lands beside the collision, suffixed; every pre-existing preset keeps its own
    // values.
    CHECK(bundle.filament_presets[0] == "Generic PLA (Published)");
    check_double_vector(bundle.filaments.find_preset("Generic PLA (Published)", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
    check_double_vector(bundle.filaments.find_preset("Generic PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
    check_double_vector(bundle.filaments.find_preset("Generic PLA @Qidi Q2 0.4 nozzle", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
    check_double_vector(bundle.filaments.find_preset("Generic PLA @System", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
    REQUIRE(pub.material_replacements.size() == 1);
    CHECK(pub.material_replacements[0] == "slot 0: My PETG -> Generic PLA (Published)");
    CHECK(pub.skipped_keys.empty());
}

// The overlay writes onto the edited layer only when that layer survives the load (slot 0's
// preset still matches the edited preset). When the user views a non-first slot's material and
// the published entry targets that slot, the final re-select would destroy the edited layer -
// so the values must land on the stored preset instead and survive.
TEST_CASE("Published 3MF writes to the stored preset when the edited layer is re-selected away", "[Preset][Bundle][Published]")
{
    // Two-slot author config: slot 1 carries the published retraction value.
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PETG", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFT99", "GFL99" };
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6, 0.9 };
        return config;
    };

    PresetBundle bundle;
    Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
    petg.config.opt_string("filament_type", 0u) = "PETG";
    petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
    pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    bundle.filament_presets = { "My PETG", "My PLA" };
    // The user is viewing slot 1's material.
    REQUIRE(bundle.filaments.select_preset_by_name("My PLA", false));

    PublishedMaterialEntry entry;
    entry.slot                = 1;
    entry.publish_type        = true;
    entry.publish_type_value  = "PLA";
    entry.publish_color       = true;
    entry.color               = "#ABCDEF";
    entry.keys                = { "filament_retraction_length" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    DynamicPrintConfig config = make_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The published values survived on the stored preset (the edited layer was re-selected to
    // slot 0's material and must not have been the only copy).
    Preset *stored = bundle.filaments.find_preset("My PLA", false, true);
    REQUIRE(stored != nullptr);
    CHECK(stored->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
    check_double_vector(stored->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
    // The load re-selected slot 0's material, mirroring a normal project load.
    CHECK(bundle.filaments.get_edited_preset().name == "My PETG");
    // Selecting the slot's material afterwards surfaces the applied values.
    REQUIRE(bundle.filaments.select_preset_by_name("My PLA", false));
    CHECK(bundle.filaments.get_edited_preset().config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
    check_double_vector(bundle.filaments.get_edited_preset().config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
    CHECK(pub.skipped_keys.empty());
}

// The created copy is named after the author's preset with the "@variant" tail stripped;
// trailing whitespace left behind by the truncation must be trimmed away, and names without
// a tail pass through unchanged.
TEST_CASE("publish_material_base_name strips the variant tail from a published preset name", "[Preset][Bundle][Published]")
{
    CHECK(publish_material_base_name("Generic PLA @System") == "Generic PLA");
    CHECK(publish_material_base_name("Generic PLA @Qidi Q2 0.4 nozzle") == "Generic PLA");
    // Truncation at '@' leaves the space before the tail; it must not survive.
    CHECK(publish_material_base_name("Generic PLA  @System") == "Generic PLA");
    CHECK(publish_material_base_name("Voron Generic PLA") == "Voron Generic PLA");
    CHECK(publish_material_base_name("") == "");
    // A tail-only name strips to nothing; the caller falls back to identity fields.
    CHECK(publish_material_base_name("@System").empty());
}

// A full-published material arrives as a brand-new standalone preset: parentless, visible,
// project-embedded ("Preset Inside Project"), carrying the author's values and colour - and
// never touching any of the receiver's own presets.
TEST_CASE("Published 3MF imports a full material as a detached project-embedded preset", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
    petg.config.opt_string("filament_type", 0u) = "PETG";
    petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
    Preset &spare = add_inmemory_preset(bundle.filaments, "Spare PLA");
    spare.config.opt_string("filament_type", 0u) = "PLA";
    spare.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.4 };
    bundle.filament_presets = { "My PETG" };

    PublishedMaterialEntry entry;
    entry.slot                = 0;
    entry.full                = true;
    entry.publish_type        = true;
    entry.publish_type_value  = "PLA";
    entry.publish_color       = true;
    entry.color               = "#ABCDEF";
    entry.filament_id         = "AFL01";
    entry.setting_id          = "Sid000111222";
    entry.preset_name         = "Author PLA @Vendor";
    entry.full_keys           = { "filament_retraction_length" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    DynamicPrintConfig config = published_pla_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The slot lands on the freshly created copy, named after the stripped author name.
    CHECK(bundle.filament_presets[0] == "Author PLA");
    Preset *copy = bundle.filaments.find_preset("Author PLA", false, true);
    REQUIRE(copy != nullptr);
    // Detached + project-embedded contract.
    CHECK(copy->is_project_embedded);
    CHECK(copy->inherits().empty());
    CHECK(copy->setting_id.empty());
    CHECK(copy->vendor == nullptr);
    CHECK_FALSE(copy->is_system);
    CHECK_FALSE(copy->is_default);
    CHECK_FALSE(copy->is_external);
    CHECK(copy->is_visible);
    CHECK(copy->filament_id == "AFL01");
    CHECK(copy->config.opt<ConfigOptionStrings>("filament_settings_id")->values == std::vector<std::string>{ "Author PLA" });
    // The published values and colour live on the copy.
    check_double_vector(copy->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
    CHECK(copy->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
    // Universally compatible: no printer/print restrictions survive the import.
    CHECK(copy->config.opt<ConfigOptionStrings>("compatible_printers")->values.empty());
    CHECK(copy->config.opt<ConfigOptionStrings>("compatible_prints")->values.empty());
    CHECK(copy->config.opt<ConfigOptionString>("compatible_printers_condition")->value.empty());
    CHECK(copy->config.opt<ConfigOptionString>("compatible_prints_condition")->value.empty());
    // Nothing pre-existing was touched.
    check_double_vector(bundle.filaments.find_preset("My PETG", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.6 });
    check_double_vector(bundle.filaments.find_preset("Spare PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.4 });
    CHECK(pub.skipped_keys.empty());
    REQUIRE(pub.material_replacements.size() == 1);
    CHECK(pub.material_replacements[0] == "slot 0: My PETG -> Author PLA");
}

// Compatibility restrictions riding on the receiver's baseline preset must not leak onto the
// imported copy: a detached full material is usable with every printer and print profile.
TEST_CASE("Published 3MF clears printer restrictions on the imported full material", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &restricted = add_inmemory_preset(bundle.filaments, "Restricted PLA");
    restricted.config.opt_string("filament_type", 0u) = "PLA";
    restricted.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    restricted.config.set_key_value("compatible_printers", new ConfigOptionStrings({ "Unrelated Printer" }));
    restricted.config.set_key_value("compatible_prints", new ConfigOptionStrings({ "Unrelated Print" }));
    restricted.config.option<ConfigOptionString>("compatible_printers_condition", true)->value = "printer_settings_id==\"Nope\"";
    restricted.config.option<ConfigOptionString>("compatible_prints_condition", true)->value = "print_settings_id==\"Nope\"";
    bundle.filament_presets = { "Restricted PLA" };

    PublishedMaterialEntry entry;
    entry.slot                = 0;
    entry.full                = true;
    entry.publish_type        = true;
    entry.publish_type_value  = "PLA";
    entry.full_keys           = { "filament_retraction_length" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    DynamicPrintConfig config = published_pla_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The copy (named from the published type; no identity fields) has no restrictions left.
    CHECK(bundle.filament_presets[0] == "PLA");
    Preset *copy = bundle.filaments.find_preset("PLA", false, true);
    REQUIRE(copy != nullptr);
    CHECK(copy->config.opt<ConfigOptionStrings>("compatible_printers")->values.empty());
    CHECK(copy->config.opt<ConfigOptionStrings>("compatible_prints")->values.empty());
    CHECK(copy->config.opt<ConfigOptionString>("compatible_printers_condition")->value.empty());
    CHECK(copy->config.opt<ConfigOptionString>("compatible_prints_condition")->value.empty());
    // The receiver's own restricted preset keeps its restrictions.
    const Preset *original = bundle.filaments.find_preset("Restricted PLA", false, true);
    REQUIRE(original != nullptr);
    CHECK(original->config.opt<ConfigOptionStrings>("compatible_printers")->values == std::vector<std::string>{ "Unrelated Printer" });
    CHECK(original->config.opt<ConfigOptionString>("compatible_printers_condition")->value == "printer_settings_id==\"Nope\"");
    CHECK(pub.skipped_keys.empty());
}

// Identical Full materials (same setting_id + preset_name identity) share one created
// instance: an author who pointed several slots at one material gets one standalone copy,
// and the first entry's slot values win.
TEST_CASE("Published 3MF shares one imported copy between identical full slots", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "AFL01", "AFL01" };
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9, 0.8 };
        return config;
    };
    auto make_entry = [](int slot) {
        PublishedMaterialEntry entry;
        entry.slot                = slot;
        entry.full                = true;
        entry.publish_type        = true;
        entry.publish_type_value  = "PLA";
        entry.filament_id         = "AFL01";
        entry.setting_id          = "Sid000111222";
        entry.preset_name         = "Author PLA @Vendor";
        entry.full_keys           = { "filament_retraction_length" };
        return entry;
    };

    PresetBundle bundle;
    Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
    petg.config.opt_string("filament_type", 0u) = "PETG";
    petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
    Preset &other = add_inmemory_preset(bundle.filaments, "Other PETG");
    other.config.opt_string("filament_type", 0u) = "PETG";
    other.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.65 };
    bundle.filament_presets = { "My PETG", "Other PETG" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { make_entry(0), make_entry(1) };
    DynamicPrintConfig config = make_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // Both slots point at the single shared copy; no second "(Published)" instance exists.
    REQUIRE(bundle.filament_presets.size() == 2);
    CHECK(bundle.filament_presets[0] == "Author PLA");
    CHECK(bundle.filament_presets[1] == "Author PLA");
    CHECK(bundle.filaments.find_preset("Author PLA", false, true) != nullptr);
    CHECK(bundle.filaments.find_preset("Author PLA (Published)", false, true) == nullptr);
    // The first entry's slot values won.
    check_double_vector(bundle.filaments.find_preset("Author PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
    // Both slots reported, same target; originals untouched.
    REQUIRE(pub.material_replacements.size() == 2);
    CHECK(pub.material_replacements[0] == "slot 0: My PETG -> Author PLA");
    CHECK(pub.material_replacements[1] == "slot 1: Other PETG -> Author PLA");
    check_double_vector(bundle.filaments.find_preset("My PETG", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.6 });
    check_double_vector(bundle.filaments.find_preset("Other PETG", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.65 });
    CHECK(pub.skipped_keys.empty());
}

// Without a preset name the copy falls back to the stable material id; fully anonymous
// hand-crafted entries never share instances between slots (their dedup key is slot-scoped).
TEST_CASE("Published 3MF names unidentified full materials from their fallback fields", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFT99" };
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9, 1.2 };
        return config;
    };

    SECTION("empty preset_name falls back to the filament_id") {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        bundle.filament_presets = { "My PLA" };

        PublishedMaterialEntry entry;
        entry.slot                = 0;
        entry.full                = true;
        entry.publish_type        = true;
        entry.publish_type_value  = "PLA";
        entry.filament_id         = "AFL01";
        entry.full_keys           = { "filament_retraction_length" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = published_pla_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        CHECK(bundle.filament_presets[0] == "AFL01");
        CHECK(bundle.filaments.find_preset("AFL01", false, true) != nullptr);
        CHECK(pub.skipped_keys.empty());
    }

    SECTION("fully anonymous entries get slot-scoped copies") {
        PresetBundle bundle;
        Preset &first = add_inmemory_preset(bundle.filaments, "First PLA");
        first.config.opt_string("filament_type", 0u) = "PLA";
        first.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        Preset &second = add_inmemory_preset(bundle.filaments, "Second PLA");
        second.config.opt_string("filament_type", 0u) = "PLA";
        second.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.55 };
        bundle.filament_presets = { "First PLA", "Second PLA" };

        PublishedMaterialEntry entry0;
        entry0.slot                = 0;
        entry0.full                = true;
        entry0.publish_type        = true;
        entry0.publish_type_value  = "ABS"; // the only naming field present
        entry0.full_keys           = { "filament_retraction_length" };
        PublishedMaterialEntry entry1 = entry0;
        entry1.slot                = 1;

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry0, entry1 };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // No shared identity: each slot gets its own uniquified copy.
        CHECK(bundle.filament_presets[0] == "ABS");
        CHECK(bundle.filament_presets[1] == "ABS (Published)");
        CHECK(bundle.filaments.find_preset("ABS", false, true) != nullptr);
        CHECK(bundle.filaments.find_preset("ABS (Published)", false, true) != nullptr);
        CHECK(pub.skipped_keys.empty());
    }
}

// Within-load dedup does not span loads: importing the same published file again into the same
// session creates a second, uniquified copy instead of mutating or reusing the first.
TEST_CASE("Re-importing a published full material uniquifies the second copy", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
    petg.config.opt_string("filament_type", 0u) = "PETG";
    petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
    bundle.filament_presets = { "My PETG" };

    auto make_entry = [] {
        PublishedMaterialEntry entry;
        entry.slot                = 0;
        entry.full                = true;
        entry.publish_type        = true;
        entry.publish_type_value  = "PLA";
        entry.filament_id         = "AFL01";
        entry.setting_id          = "Sid000111222";
        entry.preset_name         = "Author PLA @Vendor";
        entry.full_keys           = { "filament_retraction_length" };
        return entry;
    };

    for (int round = 0; round < 2; ++round) {
        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_entry() };
        DynamicPrintConfig config = published_pla_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        if (round == 0) {
            CHECK(bundle.filament_presets[0] == "Author PLA");
            CHECK(bundle.filaments.find_preset("Author PLA (Published)", false, true) == nullptr);
        } else {
            // The second import uniquifies beside the first instead of touching it.
            CHECK(bundle.filament_presets[0] == "Author PLA (Published)");
            check_double_vector(bundle.filaments.find_preset("Author PLA (Published)", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
            check_double_vector(bundle.filaments.find_preset("Author PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
            REQUIRE(pub.material_replacements.size() == 1);
            CHECK(pub.material_replacements[0] == "slot 0: Author PLA -> Author PLA (Published)");
        }
        CHECK(pub.skipped_keys.empty());
    }
}

// A partially-published slot can carry a curated type and/or colour. The colour is applied
// regardless of the type match; a type mismatch with no same-type replacement keeps the
// receiver's material and reports the slot's keys as skipped. The receiver's slot count grows
// only as far as the highest slot with published content.
TEST_CASE("Published 3MF partial slots apply colour and gate keys by the published type", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PETG" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFT99" };
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9, 1.2 };
        return config;
    };

    SECTION("matching type applies the keys and the colour") {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
        bundle.filament_presets = { "My PLA" };

        PublishedMaterialEntry entry;
        entry.slot                = 0;
        entry.publish_type        = true;
        entry.publish_type_value  = "PLA";
        entry.publish_color       = true;
        entry.color               = "#ABCDEF";
        entry.keys                = { "filament_retraction_length" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // Type matched: keys and colour applied onto the receiver's preset in place.
        Preset *pla_preset = bundle.filaments.find_preset("My PLA", false, true);
        REQUIRE(pla_preset != nullptr);
        check_double_vector(pla_preset->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
        CHECK(pla_preset->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
        CHECK(pub.skipped_keys.empty());
        CHECK(pub.material_replacements.empty());
    }

    SECTION("type mismatch without a replacement keeps the material and skips the keys") {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
        bundle.filament_presets = { "My PLA" };

        PublishedMaterialEntry entry;
        entry.slot                = 0;
        entry.publish_type        = true;
        entry.publish_type_value  = "ABS"; // no ABS in the receiver library
        entry.publish_color       = true;
        entry.color               = "#ABCDEF";
        entry.keys                = { "filament_retraction_length" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // The slot keeps the receiver's material: the colour applies in place, the keys are
        // skipped.
        CHECK(bundle.filament_presets[0] == "My PLA");
        Preset *pla_preset = bundle.filaments.find_preset("My PLA", false, true);
        REQUIRE(pla_preset != nullptr);
        check_double_vector(pla_preset->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
        CHECK(pla_preset->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
        CHECK(contains_key(pub.skipped_keys, "material:ABS (filament_retraction_length)"));
        CHECK(pub.material_replacements.empty());
    }

    SECTION("receiver slot count grows to fit the highest published slot and assigns matching type preset") {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
        Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
        petg.config.opt_string("filament_type", 0u) = "PETG";
        petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.8 };
        // The receiver has a single slot; the file carries two, only slot 1 is published.
        bundle.filament_presets = { "My PLA" };

        PublishedMaterialEntry entry;
        entry.slot                = 1;
        entry.publish_type        = true;
        entry.publish_type_value  = "PETG";
        entry.keys                = { "filament_retraction_length" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // The slot list was grown so author slot 1 has a material (the PETG preset), which
        // then receives the author's values in place.
        REQUIRE(bundle.filament_presets.size() == 2);
        CHECK(bundle.filament_presets[1] == "My PETG");
        check_double_vector(bundle.filaments.find_preset("My PETG", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 1.2 });
        check_double_vector(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
    }
}

// The receiver's slot list grows only as far as the highest published slot: a file whose author
// published nothing (or only a low slot) must not pull filler materials into the receiver's
// setup, and the receiver never grows to the file's count.
TEST_CASE("Published 3MF grows the receiver's slots only as far as the published slots", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        // Four author slots (a 4-filament model).
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3, 4 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00", "#0000FF", "#FFFF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA", "PLA", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFL99", "GFL99", "GFL99" };
        return config;
    };
    auto add_pla_preset = [](PresetBundle &bundle) {
        Preset &preset = add_inmemory_preset(bundle.filaments, "My PLA");
        preset.config.opt_string("filament_type", 0u) = "PLA";
        preset.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
        return &preset;
    };
    auto make_color_entry = [](int slot) {
        PublishedMaterialEntry entry;
        entry.slot          = slot;
        entry.publish_color = true;
        entry.color         = "#ABCDEF";
        return entry;
    };

    // A file whose author published nothing for any slot: the receiver's setup is untouched.
    {
        PresetBundle bundle;
        add_pla_preset(bundle);
        bundle.filament_presets = { "My PLA" };

        PublishedConfig pub;
        pub.published = true; // no material entries at all
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        CHECK(bundle.filament_presets.size() == 1);
        CHECK(bundle.filaments.find_preset("My PLA")->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#123456" });
        CHECK(pub.skipped_keys.empty());
    }

    // Only slot 0 published: a single-slot receiver keeps its single slot; the file's other
    // three slots pull nothing in.
    {
        PresetBundle bundle;
        add_pla_preset(bundle);
        bundle.filament_presets = { "My PLA" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_color_entry(0) };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        CHECK(bundle.filament_presets.size() == 1);
        // The published colour lands on the slot's preset in place.
        CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
    }

    // Slot 3 published: the receiver grows to 4 so the published slot exists. Unpublished
    // filler slots repeat the receiver's last preset ("Add one filament" behaviour).
    {
        PresetBundle bundle;
        add_pla_preset(bundle);
        bundle.filament_presets = { "My PLA" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_color_entry(3) };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 4);
        CHECK(bundle.filament_presets[1] == "My PLA");
        CHECK(bundle.filament_presets[2] == "My PLA");
        // Only "My PLA" exists in the library, so the published slot keeps the aliasing and the
        // colour is written onto the shared preset (every slot references it).
        CHECK(bundle.filament_presets[3] == "My PLA");
        CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
        // The project-level per-slot vectors were grown and seeded: fillers take their preset's
        // colour, the published slot its published colour.
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values.size() == 4);
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[1] == "#123456");
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[3] == "#ABCDEF");
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_multi_colour")->values.size() == 4);
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour_type")->values.size() == 4);
        CHECK(bundle.project_config.opt<ConfigOptionInts>("filament_map")->values.size() == 4);
        CHECK(bundle.project_config.opt<ConfigOptionFloats>("flush_volumes_matrix")->values.size() == 16);
    }

    // Slots 0 and 2 published: the receiver grows to 3, never to the file's 4.
    {
        PresetBundle bundle;
        add_pla_preset(bundle);
        bundle.filament_presets = { "My PLA" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_color_entry(0), make_color_entry(2) };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        CHECK(bundle.filament_presets[1] == "My PLA");
    }

    // A receiver with more slots than the file's filament count keeps its setup: neither the
    // preset list nor the project-level vectors are shrunk to the file's smaller size.
    {
        PresetBundle bundle;
        add_pla_preset(bundle);
        bundle.filament_presets = { "My PLA", "My PLA", "My PLA" };
        // Distinct project colours make a shrink observable.
        bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values       = { "#111111", "#222222", "#333333" };
        bundle.project_config.opt<ConfigOptionStrings>("filament_multi_colour")->values = { "#111111", "#222222", "#333333" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_color_entry(0) }; // highest published slot: 0
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        // A one-filament file: num_filaments (1) is below the receiver's slot count (3).
        config.opt<ConfigOptionFloats>("filament_diameter")->values          = { 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values          = { 1 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values           = { "#FF0000" };
        config.opt<ConfigOptionStrings>("filament_type")->values             = { "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values           = { "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values              = { "GFL99" };
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        // No shrink: all three project entries survive, with slot 0 synced to the published
        // colour at its unshifted index and slots 1-2 untouched.
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF", "#222222", "#333333" });
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_multi_colour")->values == std::vector<std::string>{ "#ABCDEF", "#222222", "#333333" });
        CHECK(bundle.project_config.opt<ConfigOptionInts>("filament_map")->values.size() == 3);
        // The published colour still reached slot 0's preset in place.
        CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
    }
}

// A published slot is seeded from an unused library preset and the values are written onto it
// in place, so the receiver's own material (slot 0) is never overwritten.
TEST_CASE("Published 3MF grows published slots to the receiver's last preset and recolors it in place", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3, 4 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00", "#0000FF", "#FFFF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA", "PLA", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFL99", "GFL99", "GFL99" };
        return config;
    };

    // Receiver with its own material plus one more library preset; author publishes only slot 4
    // (Red). Growth always repeats the receiver's last filament ("Add one filament"), so the
    // grown slot references the shared "My PLA" preset and the published red recolors it in
    // place; the unused "Other PLA" preset is left untouched.
    PresetBundle bundle;
    Preset &mine = add_inmemory_preset(bundle.filaments, "My PLA");
    mine.config.opt_string("filament_type", 0u) = "PLA";
    mine.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
    Preset &other = add_inmemory_preset(bundle.filaments, "Other PLA");
    other.config.opt_string("filament_type", 0u) = "PLA";
    other.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#654321" };
    bundle.filament_presets = { "My PLA" };

    PublishedMaterialEntry entry;
    entry.slot          = 3;
    entry.publish_color = true;
    entry.color         = "#ABCDEF";
    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    DynamicPrintConfig config = make_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    REQUIRE(bundle.filament_presets.size() == 4);
    // Every grown slot (published or filler) repeats the receiver's last preset.
    CHECK(bundle.filament_presets[1] == "My PLA");
    CHECK(bundle.filament_presets[2] == "My PLA");
    // The published red recolors the shared "My PLA" preset in place; the unused "Other PLA"
    // preset is left untouched.
    CHECK(bundle.filament_presets[3] == "My PLA");
    CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
    CHECK(bundle.filaments.find_preset("Other PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#654321" });
    // The project-level colours are sized and seeded for every grown slot.
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values.size() == 4);
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[1] == "#123456");
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[3] == "#ABCDEF");
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_multi_colour")->values.size() == 4);
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour_type")->values.size() == 4);
    CHECK(bundle.project_config.opt<ConfigOptionInts>("filament_map")->values.size() == 4);
}

// Growth always repeats the receiver's last preset; a published slot only lands on its
// material identity when the aliased grown slot is re-pointed (de-alias fires on a preset
// key). Lock the identity priority there: an exact filament_id outranks an arbitrary unused
// preset, and an entry carrying only a family constrains the pick to that family.
TEST_CASE("Published 3MF re-points an aliased grown slot by published identity or family without a type requirement", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3, 4 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00", "#0000FF", "#FFFF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA", "PLA", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFL99", "GFL99", "GFL99" };
        return config;
    };

    PublishedMaterialEntry entry;
    entry.slot            = 2;
    entry.filament_type   = "PLA";
    entry.filament_vendor = "Generic";
    entry.keys            = { "filament_retraction_length" };
    // An unused preset sorting before everything else: an unconstrained pick would take it.
    PresetBundle bundle;
    Preset &mine     = add_inmemory_preset(bundle.filaments, "My PLA");
    mine.config.opt_string("filament_type", 0u) = "PLA";
    Preset &arbitrary = add_inmemory_preset(bundle.filaments, "Aaa PLA");
    arbitrary.config.opt_string("filament_type", 0u) = "PLA";
    bundle.filament_presets = { "My PLA" };

    SECTION("an exact filament_id outranks the first unused preset") {
        Preset &authored = add_inmemory_preset(bundle.filaments, "Zzz PLA");
        authored.config.opt_string("filament_type", 0u) = "PLA";
        authored.filament_id = "GFA00";
        entry.filament_id    = "GFA00";

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        CHECK(bundle.filament_presets[1] == "My PLA");
        CHECK(bundle.filament_presets[2] == "Zzz PLA");
        // The exact-id preset outranks the type-only "Aaa PLA"; the re-point is reported.
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 2: My PLA -> Zzz PLA");
    }

    SECTION("a family-only entry picks an unused preset of that family") {
        Preset &petg = add_inmemory_preset(bundle.filaments, "Bbb PETG");
        petg.config.opt_string("filament_type", 0u) = "PETG";
        entry.filament_type = "PETG";

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        // The family pick lands on the only PETG preset (the PLA presets and the receiver's own
        // material lose), and the re-point is reported.
        CHECK(bundle.filament_presets[2] == "Bbb PETG");
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 2: My PLA -> Bbb PETG");
    }
}

// The GUI displays the edited preset, a snapshot of the selected collection preset taken at
// selection time. Since the overlay mutates the collection presets in place, the load must
// re-select the first slot's filament so the applied values - and slot replacements - surface
// in the GUI.
TEST_CASE("Published 3MF refreshes the edited preset so the applied material values surface", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99" };
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9 };
        return config;
    };
    auto make_entry = [] {
        PublishedMaterialEntry entry;
        entry.slot                = 0;
        entry.publish_type        = true;
        entry.publish_type_value  = "PLA";
        entry.publish_color       = true;
        entry.color               = "#ABCDEF";
        entry.keys                = { "filament_retraction_length" };
        return entry;
    };

    SECTION("the edited preset carries the applied colour and keys") {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
        pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        bundle.filament_presets = { "My PLA" };
        // Mirror the GUI: the displayed preset is the collection's edited preset.
        REQUIRE(bundle.filaments.select_preset_by_name("My PLA", false));

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_entry() };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        const Preset &edited = bundle.filaments.get_edited_preset();
        // The slot references the edited preset, so the overlay lands on the edited layer:
        // visible as a modification while the stored preset stays untouched.
        CHECK(edited.name == "My PLA");
        CHECK(edited.config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
        check_double_vector(edited.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
        CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#123456" });
        check_double_vector(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
        // The overlay is a visible, revertible modification of the edited preset.
        CHECK(bundle.filaments.current_is_dirty());
        CHECK(pub.skipped_keys.empty());
    }

    SECTION("a slot replacement is reflected in the edited preset") {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
        pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
        Preset &abs = add_inmemory_preset(bundle.filaments, "My ABS");
        abs.config.opt_string("filament_type", 0u) = "ABS";
        abs.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.3 };
        bundle.filament_presets = { "My PLA" };
        REQUIRE(bundle.filaments.select_preset_by_name("My PLA", false));

        PublishedMaterialEntry entry = make_entry();
        entry.publish_type_value     = "ABS"; // mismatch: replaced by the library's ABS
        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets[0] == "My ABS");
        // The edited preset now displays the replacement with the author's values on top.
        const Preset &edited = bundle.filaments.get_edited_preset();
        CHECK(edited.name == "My ABS");
        CHECK(edited.config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
        check_double_vector(edited.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
    }
}

// The overlay lands on the edited layer when the slot references the collection's edited
// preset, so the user's unsaved in-memory edits on it survive a published load (only the
// published keys are touched) and the change shows as a visible, revertible modification.
TEST_CASE("Published 3MF preserves unsaved edits on the edited filament preset", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
    pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    pla.config.opt<ConfigOptionFloatsNullable>("filament_z_hop", true)->values = { 0.1 };
    bundle.filament_presets = { "My PLA" };
    REQUIRE(bundle.filaments.select_preset_by_name("My PLA", false));

    // The user has unsaved in-memory edits on the preset being shown.
    bundle.filaments.get_edited_preset().config.opt<ConfigOptionFloatsNullable>("filament_z_hop")->values = { 0.7 };

    PublishedMaterialEntry entry;
    entry.slot                = 0;
    entry.publish_type        = true;
    entry.publish_type_value  = "PLA";
    entry.publish_color       = true;
    entry.color               = "#ABCDEF";
    entry.keys                = { "filament_retraction_length" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    DynamicPrintConfig config = published_pla_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // Published values land on the edited layer...
    const Preset &edited = bundle.filaments.get_edited_preset();
    CHECK(edited.name == "My PLA");
    CHECK(edited.config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
    check_double_vector(edited.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
    // ...the user's unsaved edit on a non-published key survives...
    check_double_vector(edited.config.opt<ConfigOptionFloatsNullable>("filament_z_hop")->values, { 0.7 });
    // ...and the stored preset is untouched.
    Preset *stored = bundle.filaments.find_preset("My PLA", false, true);
    REQUIRE(stored != nullptr);
    CHECK(stored->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#123456" });
    check_double_vector(stored->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.5 });
    check_double_vector(stored->config.opt<ConfigOptionFloatsNullable>("filament_z_hop")->values, { 0.1 });
    // The overlay is a visible, revertible modification of the edited preset.
    CHECK(bundle.filaments.current_is_dirty());
    CHECK(pub.skipped_keys.empty());
    CHECK(pub.material_replacements.empty());
}

// The published overlay must validate '#' variant indices: an out-of-range index is reported as
// skipped and must NOT resize/corrupt the receiver's vector, and a variant suffix on a scalar
// key is rejected instead of silently no-op'd.
TEST_CASE("Published 3MF rejects out-of-range vector variants and variant-suffixed scalar keys", "[Preset][Bundle][Published]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
    // Vector key, size 2 (matches the receiver's resized vector); distinct values make the
    // applied element observable.
    config.opt<ConfigOptionFloats>("wiping_volumes_extruders")->values = { 140., 150. };
    config.opt_float("layer_height") = 0.28;
    Preset::normalize(config);

    PresetBundle bundle;
    bundle.prints.get_edited_preset().config.opt<ConfigOptionFloats>("wiping_volumes_extruders")->values = { 10., 20. };
    bundle.prints.get_edited_preset().config.opt_float("layer_height") = 0.1;

    PublishedConfig pub;
    pub.published      = true;
    pub.published_keys = { "wiping_volumes_extruders#5", "wiping_volumes_extruders#1", "wiping_volumes_extruders#abc", "layer_height#0" };
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // In-range variant applied element-wise; the out-of-range one did not resize the vector.
    check_double_vector(bundle.prints.get_edited_preset().config.opt<ConfigOptionFloats>("wiping_volumes_extruders")->values, { 10., 150. });
    CHECK(bundle.prints.get_edited_preset().config.opt<ConfigOptionFloats>("wiping_volumes_extruders")->values.size() == 2);
    // Out-of-range variant, malformed variant and variant-suffixed scalar are reported as
    // skipped; the malformed one must not fall back to element 0.
    CHECK(contains_key(pub.skipped_keys, "wiping_volumes_extruders#5"));
    CHECK(contains_key(pub.skipped_keys, "wiping_volumes_extruders#abc"));
    CHECK(contains_key(pub.skipped_keys, "layer_height#0"));
    CHECK_FALSE(contains_key(pub.skipped_keys, "wiping_volumes_extruders#1"));
    // The scalar was never applied.
    CHECK_THAT(bundle.prints.get_edited_preset().config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.1, 0.000001));
}

// The print/printer overlay guards option types like the material pass does: a published key
// whose file-side option kind differs from the receiver's is reported as skipped instead of
// throwing ConfigurationError out of load_config_model, which would abort the whole project
// load. (Nullable variants share the type() of their non-nullable base, so this covers
// genuinely different option kinds - e.g. a string where a float vector is expected.)
TEST_CASE("Published 3MF reports type-mismatched keys as skipped instead of aborting", "[Preset][Bundle][Published]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
    // The file carries the vector key as a string option (equal size to the receiver's)...
    config.set_key_value("wiping_volumes_extruders", new ConfigOptionStrings({ "140", "150" }));
    config.opt_float("layer_height") = 0.28;

    PresetBundle bundle;
    // ...while the receiver's edited print preset holds the float variant of the same key:
    // without the type guard, ConfigOptionVector::set() throws ConfigurationError out of
    // load_config_model.
    bundle.prints.get_edited_preset().config.set_key_value("wiping_volumes_extruders", new ConfigOptionFloats({ 10., 20. }));
    bundle.prints.get_edited_preset().config.opt_float("layer_height") = 0.1;

    PublishedConfig pub;
    pub.published      = true;
    pub.published_keys = { "wiping_volumes_extruders", "layer_height" };
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The load completes; the type-mismatched key is reported as skipped and the receiver's
    // value is untouched; the matching scalar key still applies.
    CHECK(contains_key(pub.skipped_keys, "wiping_volumes_extruders"));
    check_double_vector(bundle.prints.get_edited_preset().config.opt<ConfigOptionFloats>("wiping_volumes_extruders")->values, { 10., 20. });
    CHECK_THAT(bundle.prints.get_edited_preset().config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.28, 0.000001));
    CHECK_FALSE(contains_key(pub.skipped_keys, "layer_height"));
}

// A receiver filament preset missing its material identity (hand-edited file) must not crash
// the type gate: the gate reads it as a type mismatch, and the slot falls back to the
// "no replacement" path (keys skipped, colour still applied to the slot's preset).
TEST_CASE("Published 3MF survives a receiver preset missing its material identity", "[Preset][Bundle][Published]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75 };
    config.opt<ConfigOptionInts>("filament_self_index")->values = { 1 };
    config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard" };
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
    config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA" };
    config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic" };
    config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99" };
    config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9 };
    Preset::normalize(config);

    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    // Malformed receiver preset: the identity options are missing entirely.
    pla.config.erase("filament_type");
    pla.config.erase("filament_vendor");
    pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
    pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    bundle.filament_presets = { "My PLA" };

    PublishedMaterialEntry entry;
    entry.filament_type        = "PLA";
    entry.filament_vendor      = "Generic";
    entry.filament_id          = "GFL99";
    entry.slot                 = 0;
    entry.publish_type         = true; // exercises the type gate against the missing identity
    // Require ABS: the receiver library (PLA-typed default preset, typeless slot preset) has no
    // ABS candidate, so the gate falls into the "no replacement" path (a PLA requirement would
    // legitimately replace the slot with the visible PLA default).
    entry.publish_type_value   = "ABS";
    entry.publish_color        = true;
    entry.color                = "#ABCDEF";
    entry.keys                 = { "filament_retraction_length" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The gate reads the missing identity as a type mismatch; no same-type replacement exists,
    // so the keys are skipped while the colour applies to the slot's preset in place. No crash.
    CHECK(contains_key(pub.skipped_keys, "material:GFL99 (filament_retraction_length)"));
    CHECK(bundle.filament_presets[0] == "My PLA");
    Preset *mine_preset = bundle.filaments.find_preset("My PLA", false, true);
    REQUIRE(mine_preset != nullptr);
    CHECK(mine_preset->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
}

// Lock the exact contents and order of the printer allowlist (the union of the tab's
// "Retraction" and "Z-Hop" optgroup lists, Tab.cpp).
TEST_CASE("Printer publishable allowlist matches the printer tab's Retraction and Z-Hop optgroups", "[Preset][Bundle][Published]")
{
    auto keys_of = [](const std::vector<PublishablePrinterOption>& opts) {
        std::vector<std::string> keys;
        keys.reserve(opts.size());
        for (const PublishablePrinterOption& opt : opts)
            keys.emplace_back(opt.key);
        return keys;
    };

    const std::vector<std::string> expected_retraction = {
        "retraction_length", "retract_restart_extra", "retraction_speed", "deretraction_speed",
        "retraction_minimum_travel", "retract_when_changing_layer", "wipe", "wipe_distance",
        "retract_before_wipe", "retract_after_wipe"
    };
    const std::vector<std::string> expected_z_hop = {
        "retract_lift_enforce", "z_hop_types", "z_hop", "travel_slope", "retract_lift_above",
        "retract_lift_below"
    };

    CHECK(keys_of(publishable_printer_retraction_options()) == expected_retraction);
    CHECK(keys_of(publishable_printer_z_hop_options()) == expected_z_hop);

    std::set<std::string> expected_union(expected_retraction.begin(), expected_retraction.end());
    expected_union.insert(expected_z_hop.begin(), expected_z_hop.end());
    CHECK(publishable_printer_keys() == expected_union);
}

// Loading the same published file twice must not compound values on the receiver's presets:
// each load re-applies the same absolute values, so the result is idempotent.
TEST_CASE("Published 3MF reloading does not compound values on the receiver's presets", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99" };
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.9 };
        return config;
    };
    auto make_entry = [] {
        PublishedMaterialEntry entry;
        entry.slot          = 0;
        entry.publish_color = true;
        entry.color         = "#ABCDEF";
        entry.keys          = { "filament_retraction_length" };
        return entry;
    };

    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
    pla.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    bundle.filament_presets = { "My PLA" };

    auto load = [&] {
        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_entry() };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);
    };
    load();
    // First load: the receiver's preset carries the published values (mutated in place).
    CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
    load();
    // Each load re-applies the same values onto the (already mutated) preset: no accumulation.
    CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{ "#ABCDEF" });
    check_double_vector(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
}

// A receiver with several slots aliasing the same preset (multi-extruder profile with one
// filament) and an author publishing keys on several slots: each published slot is re-pointed
// at its own distinct preset so values never leak between slots.
TEST_CASE("Published 3MF gives each published slot its own preset on an aliased receiver", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3, 4 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard" };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00", "#0000FF", "#FFFF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA", "PLA", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFL99", "GFL99", "GFL99" };
        config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6, 0.9, 1.2, 1.5 };
        return config;
    };
    auto make_key_entry = [](int slot) {
        PublishedMaterialEntry entry;
        entry.slot = slot;
        entry.keys = { "filament_retraction_length" };
        return entry;
    };

    // A 4-extruder receiver with a single filament preset: the slots alias [A, A, A, A] before
    // the published pass.
    PresetBundle bundle;
    Preset &mine = add_inmemory_preset(bundle.filaments, "My PLA");
    mine.config.opt_string("filament_type", 0u) = "PLA";
    mine.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    // Spare library presets for the re-pointing to fall back on.
    for (const char *name : { "Extra PLA A", "Extra PLA B", "Extra PLA C" }) {
        Preset &extra = add_inmemory_preset(bundle.filaments, name);
        extra.config.opt_string("filament_type", 0u) = "PLA";
        extra.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    }
    bundle.filament_presets = { "My PLA", "My PLA", "My PLA", "My PLA" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { make_key_entry(0), make_key_entry(1), make_key_entry(2), make_key_entry(3) };
    DynamicPrintConfig config = make_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    REQUIRE(bundle.filament_presets.size() == 4);
    // Every published slot references its own distinct preset: slot 0 keeps the receiver's
    // material, slots 1-3 are re-pointed at the spare library presets.
    CHECK(bundle.filament_presets[0] == "My PLA");
    CHECK(bundle.filament_presets[1] != bundle.filament_presets[0]);
    CHECK(bundle.filament_presets[2] != bundle.filament_presets[0]);
    CHECK(bundle.filament_presets[2] != bundle.filament_presets[1]);
    CHECK(bundle.filament_presets[3] != bundle.filament_presets[0]);
    CHECK(bundle.filament_presets[3] != bundle.filament_presets[1]);
    CHECK(bundle.filament_presets[3] != bundle.filament_presets[2]);
    // Each slot's stored preset carries its own slot's retraction (mutated in place).
    const std::vector<double> expected = { 0.6, 0.9, 1.2, 1.5 };
    for (size_t slot = 0; slot < 4; ++slot) {
        Preset *preset = bundle.filaments.find_preset(bundle.filament_presets[slot], false, true);
        REQUIRE(preset != nullptr);
        check_double_vector(preset->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { expected[slot] });
    }
    CHECK(pub.skipped_keys.empty());
}

// De-aliasing runs on the exported identity even without a checked Type row: the re-pointed
// slot lands on the exact published material (by filament_id) rather than an arbitrary spare,
// and the formerly silent re-point is surfaced through the replacements notification list.
TEST_CASE("Published 3MF de-aliases an aliased slot by published identity without a type requirement", "[Preset][Bundle][Published]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
    config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2 };
    config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive Standard" };
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
    config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA" };
    config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic" };
    config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFL99" };
    config.option<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6, 0.9 };

    PresetBundle bundle;
    Preset &mine = add_inmemory_preset(bundle.filaments, "My PLA");
    mine.config.opt_string("filament_type", 0u) = "PLA";
    mine.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    // A spare sorting before the exact match: an unconstrained pick would take it.
    Preset &spare = add_inmemory_preset(bundle.filaments, "Aaa PLA");
    spare.config.opt_string("filament_type", 0u) = "PLA";
    spare.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    Preset &match = add_inmemory_preset(bundle.filaments, "Zzz PLA");
    match.config.opt_string("filament_type", 0u) = "PLA";
    match.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    match.filament_id = "GFA00";
    bundle.filament_presets = { "My PLA", "My PLA" };

    PublishedMaterialEntry entry;
    entry.slot            = 1;
    entry.filament_type   = "PLA";
    entry.filament_vendor = "Generic";
    entry.filament_id     = "GFA00";
    entry.keys            = { "filament_retraction_length" };
    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    REQUIRE(bundle.filament_presets.size() == 2);
    CHECK(bundle.filament_presets[0] == "My PLA");
    CHECK(bundle.filament_presets[1] == "Zzz PLA");
    // The published key was written onto the re-pointed slot's own preset.
    Preset *target = bundle.filaments.find_preset("Zzz PLA", false, true);
    REQUIRE(target != nullptr);
    check_double_vector(target->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values, { 0.9 });
    REQUIRE(pub.material_replacements.size() == 1);
    CHECK(pub.material_replacements[0] == "slot 1: My PLA -> Zzz PLA");
    CHECK(pub.skipped_keys.empty());
}

// Printer retraction keys are published per-extruder ("#N"): a receiver with a different
// extruder count still receives the in-range elements; out-of-range variants are reported as
// skipped instead of corrupting the receiver's vector.
TEST_CASE("Published 3MF applies per-extruder printer keys across extruder-count mismatches", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
        // Author has 4 extruders.
        config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.6, 0.9, 1.2, 1.5 };
        Preset::normalize(config);
        return config;
    };

    // Receiver with a single extruder: only "#0" is in range; "#1..#3" are skipped.
    {
        PresetBundle bundle;
        bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.8 };
        PublishedConfig pub;
        pub.published      = true;
        pub.published_keys = { "retraction_length#0", "retraction_length#1", "retraction_length#2", "retraction_length#3" };
        DynamicPrintConfig config = make_file_config();
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        check_double_vector(bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values, { 0.6 });
        CHECK(contains_key(pub.skipped_keys, "retraction_length#1"));
        CHECK(contains_key(pub.skipped_keys, "retraction_length#2"));
        CHECK(contains_key(pub.skipped_keys, "retraction_length#3"));
        CHECK_FALSE(contains_key(pub.skipped_keys, "retraction_length#0"));
    }

    // Receiver with four extruders and a 1-extruder author: only "#0" is published; the
    // receiver's other extruders keep their own values.
    {
        PresetBundle bundle;
        bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.8, 0.8, 0.8, 0.8 };
        PublishedConfig pub;
        pub.published      = true;
        pub.published_keys = { "retraction_length#0" };
        DynamicPrintConfig config = make_file_config();
        // The author's file carries a single-extruder value.
        config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.7 };
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        check_double_vector(bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values, { 0.7, 0.8, 0.8, 0.8 });
        CHECK(pub.skipped_keys.empty());
    }
}

// A published mixed filament serializes its definition (components, ratios, gradient) into the
// receiver's project_config - the project-level parallel arrays, not a filament preset. The
// mix's own blended colour is carried as publish_color so the receiver renders the swatch.
TEST_CASE("Published 3MF applies a mixed filament definition onto the receiver's project config", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        // Three author slots: two physical PLA/PETG plus one virtual mixed slot (index 2)
        // blending slots 1 and 2 at 60/40 with a gradient.
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = {
            "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"
        };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#0000FF", "#800080" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PETG", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFT99", "GFL99" };
        // The mixed slot's definition. These keys are project-level arrays in the full config;
        // on export they are masked so only the published slot's entry survives.
        config.opt<ConfigOptionBools>("filament_is_mixed")->values = { 0, 0, 1 };
        config.opt<ConfigOptionStrings>("filament_mixed_components")->values = { "", "", "1,2" };
        config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values = { "", "", "0.6,0.4" };
        config.opt<ConfigOptionBools>("filament_mixed_gradient")->values = { 0, 0, 1 };
        config.opt<ConfigOptionStrings>("filament_mixed_gradient_range")->values = { "", "", "0.9,0.1" };
        config.opt<ConfigOptionStrings>("filament_mixed_gradient_curve")->values = { "", "", "0,0.1|1,0.9" };
        config.opt<ConfigOptionBools>("filament_mixed_gradient_per_part")->values = { 0, 0, 1 };
        return config;
    };

    // A receiver that already carries the mix slot at index 2 as an actual mixed slot (e.g. a
    // two-physical-plus-one-mix project with the same layout): the incoming definition is a
    // like-for-like override of the virtual slot and applies in place without relocation.
    {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
        petg.config.opt_string("filament_type", 0u) = "PETG";
        bundle.filament_presets = { "My PLA", "My PETG", "My PLA" };

        // Grow the receiver's project arrays to 3 slots first, as set_num_filaments would,
        // then mark the third slot as the receiver's own mixed filament.
        bundle.set_num_filaments(3);
        bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values[2]                = 1;
        bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[2]      = "1,1";
        bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[2] = "0.5,0.5";

        PublishedMaterialEntry mix;
        mix.filament_type   = "PLA";
        mix.filament_vendor = "Generic";
        mix.filament_id     = "GFL99";
        mix.slot            = 2;
        mix.publish_color   = true;
        mix.color           = "#800080";
        mix.keys            = { "filament_is_mixed",       "filament_mixed_components",
                                "filament_mixed_sublayer_ratios", "filament_mixed_gradient",
                                "filament_mixed_gradient_range",  "filament_mixed_gradient_curve",
                                "filament_mixed_gradient_per_part" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { mix };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // The definition landed in project_config's parallel arrays at the author slot.
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 3);
        CHECK(is_mixed[2]);
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 3);
        CHECK(components[2] == "1,2");
        const auto &ratios = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values;
        REQUIRE(ratios.size() == 3);
        CHECK(ratios[2] == "0.6,0.4");
        const auto &gradient = bundle.project_config.opt<ConfigOptionBools>("filament_mixed_gradient")->values;
        CHECK(gradient[2]);
        const auto &range = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_gradient_range")->values;
        CHECK(range[2] == "0.9,0.1");
        const auto &curve = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_gradient_curve")->values;
        CHECK(curve[2] == "0,0.1|1,0.9");
        const auto &per_part = bundle.project_config.opt<ConfigOptionBools>("filament_mixed_gradient_per_part")->values;
        CHECK(per_part[2]);
        // The mix's blended colour crossed into project_config for the swatch.
        const auto &colour = bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;
        REQUIRE(colour.size() == 3);
        CHECK(colour[2] == "#800080");
        // The other slots were not overwritten by the mask.
        CHECK_FALSE(is_mixed[0]);
        CHECK_FALSE(is_mixed[1]);
        // Nothing skipped: every serialized mixed key was applied.
        CHECK(pub.skipped_keys.empty());
        // Like-for-like override: no slot was relocated.
        CHECK(pub.material_replacements.empty());
    }

    // A receiver with fewer slots: the slot is grown and seeded before the definition applies.
    {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        bundle.filament_presets = { "My PLA" };

        PublishedMaterialEntry mix;
        mix.slot = 2;
        mix.keys = { "filament_is_mixed", "filament_mixed_components", "filament_mixed_sublayer_ratios" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { mix };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 3);
        CHECK(is_mixed[2]);
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 3);
        CHECK(components[2] == "1,2");
        CHECK(pub.skipped_keys.empty());
    }
}

// A published mixed filament whose definition cannot be applied is reported as skipped instead
// of aborting the load: the entry lists a mixed key that the file's payload does not carry.
TEST_CASE("Published 3MF reports an unappliable mixed filament definition as skipped", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    bundle.filament_presets = { "My PLA" };

    // Two author slots (so slot 1 is in range) but the payload omits the mixed arrays: the
    // entry lists them, the file config does not.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
    config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA" };
    config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic" };

    PublishedMaterialEntry mix;
    mix.slot = 1;
    mix.keys = { "filament_mixed_components", "filament_mixed_sublayer_ratios" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { mix };
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The receiver grows to two slots; the missing payload keys are reported as skipped rather
    // than dropped silently (material_label is empty for this entry).
    REQUIRE(bundle.filament_presets.size() == 2);
    CHECK(contains_key(pub.skipped_keys, "material: (filament_mixed_components)"));
    CHECK(contains_key(pub.skipped_keys, "material: (filament_mixed_sublayer_ratios)"));
}

// A published mixed filament must never convert one of the receiver's real, physical slots
// into a virtual mix: definitions that collide with a physical slot are relocated past every
// positional (real-filament) destination, while ones colliding with an existing mixed slot
// override it in place.
TEST_CASE("Published 3MF relocates a mixed filament instead of overwriting a physical slot", "[Preset][Bundle][Published]")
{
    // An author project with <num_author_slots> slots whose last slot is a mixed filament.
    auto make_file_config = [](size_t num_author_slots, size_t num_tail_mixes = 1) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        std::vector<double> diameters(num_author_slots, 1.75);
        std::vector<int> self_index;
        std::vector<std::string> variants;
        std::vector<std::string> types;
        for (size_t i = 0; i < num_author_slots; ++i) {
            self_index.push_back(int(i + 1));
            variants.emplace_back("Direct Drive Standard");
            types.push_back(i % 2 == 0 ? "PLA" : "PETG");
        }
        config.opt<ConfigOptionFloats>("filament_diameter")->values          = diameters;
        config.opt<ConfigOptionInts>("filament_self_index")->values          = self_index;
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = variants;
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00AA00", "#0000FF", "#FFFF00", "#800080" };
        config.opt<ConfigOptionStrings>("filament_colour")->values.resize(num_author_slots, "#808080");
        config.opt<ConfigOptionStrings>("filament_type")->values     = types;
        config.opt<ConfigOptionStrings>("filament_vendor")->values.assign(num_author_slots, "Generic");
        config.opt<ConfigOptionStrings>("filament_ids")->values.resize(num_author_slots);
        // The last <num_tail_mixes> author slots are mixed ones (components differ per slot so
        // the definitions are distinguishable after relocation).
        const size_t first_mix_slot                                        = num_author_slots - num_tail_mixes;
        config.opt<ConfigOptionBools>("filament_is_mixed")->values.assign(num_author_slots, 0);
        config.opt<ConfigOptionStrings>("filament_mixed_components")->values.assign(num_author_slots, "");
        config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values.assign(num_author_slots, "");
        for (size_t i = first_mix_slot; i < num_author_slots; ++i) {
            config.opt<ConfigOptionBools>("filament_is_mixed")->values[i]       = 1;
            config.opt<ConfigOptionStrings>("filament_mixed_components")->values[i] =
                i % 2 == 0 ? std::string("1,2") : std::string("1,3");
            config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[i] =
                i % 2 == 0 ? std::string("0.6,0.4") : std::string("0.3,0.7");
        }
        return config;
    };

    // The reported bug: an author publishes with physical filaments on slots 1-2 and a mixed
    // filament on slot 5; the receiver runs five real filaments of his own. Slot 5 must stay
    // untouched and the mix lands as a newly appended virtual slot 6.
    {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        bundle.filament_presets = { "My PLA", "My PLA", "My PLA", "My PLA", "My PLA" };
        bundle.set_num_filaments(5, "#123456");
        const std::vector<std::string> receiver_colours =
            bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;

        PublishedMaterialEntry mix;
        mix.filament_type   = "PLA";
        mix.filament_vendor = "Generic";
        mix.slot            = 4;
        mix.publish_color   = true;
        mix.color           = "#800080";
        mix.keys            = { "filament_is_mixed",       "filament_mixed_components",
                                "filament_mixed_sublayer_ratios", "filament_mixed_gradient",
                                "filament_mixed_gradient_range",  "filament_mixed_gradient_curve",
                                "filament_mixed_gradient_per_part" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { mix };
        DynamicPrintConfig config = make_file_config(5);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // The receiver grew by exactly one extra virtual slot.
        REQUIRE(bundle.filament_presets.size() == 6);
        // All five physical slots kept their meaning: no mixed flag, untouched names/colours.
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 6);
        CHECK_FALSE(is_mixed[0]);
        CHECK_FALSE(is_mixed[1]);
        CHECK_FALSE(is_mixed[2]);
        CHECK_FALSE(is_mixed[3]);
        CHECK_FALSE(is_mixed[4]);
        CHECK(is_mixed[5]);
        CHECK(std::equal(receiver_colours.begin(), receiver_colours.end(),
                         bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values.begin()));
        CHECK(bundle.filament_presets[0] == "My PLA");
        CHECK(bundle.filament_presets[4] == "My PLA");
        // The definition itself is readable at the new index.
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 6);
        CHECK(components[5] == "1,2");
        const auto &ratios = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values;
        REQUIRE(ratios.size() == 6);
        CHECK(ratios[5] == "0.6,0.4");
        // The blended colour seeds the swatch of the new slot only.
        const auto &colour = bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;
        REQUIRE(colour.size() == 6);
        CHECK(colour[5] == "#800080");
        // The relocation is surfaced to the user through the post-import notice (the de-alias
        // pass may contribute further messages, so presence is asserted, not the count).
        bool relocated_reported = false;
        for (const std::string &message : pub.material_replacements)
            if (message.find("slot 4 -> slot 5") != std::string::npos)
                relocated_reported = true;
        CHECK(relocated_reported);
        CHECK(pub.skipped_keys.empty());
    }

    // A definition colliding with the receiver's own mixed filament is overridden in place:
    // nothing grows, nothing is reported as moved.
    {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        bundle.filament_presets = { "My PLA", "My PLA", "My PLA" };
        bundle.set_num_filaments(3);
        bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values[2]                = 1;
        bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[2]      = "1,1";
        bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[2] = "0.9,0.1";

        PublishedMaterialEntry mix;
        mix.slot            = 2;
        mix.publish_color   = true;
        mix.color           = "#800080";
        mix.keys            = { "filament_is_mixed",       "filament_mixed_components",
                                "filament_mixed_sublayer_ratios" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { mix };
        DynamicPrintConfig config = make_file_config(3);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        CHECK(bundle.filament_presets.size() == 3);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 3);
        CHECK_FALSE(is_mixed[0]);
        CHECK_FALSE(is_mixed[1]);
        CHECK(is_mixed[2]);
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 3);
        CHECK(components[2] == "1,2");
        const auto &ratios = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values;
        REQUIRE(ratios.size() == 3);
        CHECK(ratios[2] == "0.6,0.4");
        CHECK(pub.skipped_keys.empty());
        CHECK(pub.material_replacements.empty());
    }

    // Author publishes four physical filaments plus two mixed ones on slots 5 and 6; the
    // receiver runs five real filaments. Both mixes relocate onto consecutive fresh slots,
    // preserving their author order (slot 5 -> slot 6, slot 6 -> slot 7); no receiver slot is
    // converted into a virtual mix.
    {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        bundle.filament_presets = { "My PLA", "My PLA", "My PLA", "My PLA", "My PLA" };
        bundle.set_num_filaments(5, "#123456");
        const std::vector<std::string> receiver_colours =
            bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;

        auto make_mix_entry = [](int authored_slot, const char *color) {
            PublishedMaterialEntry entry;
            entry.slot          = authored_slot;
            entry.publish_color = true;
            entry.color         = color;
            entry.keys          = { "filament_is_mixed", "filament_mixed_components", "filament_mixed_sublayer_ratios" };
            return entry;
        };
        PublishedMaterialEntry mix_a = make_mix_entry(4, "#800080");
        PublishedMaterialEntry mix_b = make_mix_entry(5, "#FF69B4");

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { mix_a, mix_b };
        DynamicPrintConfig config = make_file_config(6, 2);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // Two fresh virtual slots were appended.
        REQUIRE(bundle.filament_presets.size() == 7);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 7);
        for (size_t i = 0; i < 5; ++i)
            CHECK_FALSE(is_mixed[i]);
        CHECK(is_mixed[5]);
        CHECK(is_mixed[6]);
        // The definitions follow their author order.
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 7);
        CHECK(components[5] == "1,2");
        CHECK(components[6] == "1,3");
        const auto &ratios = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values;
        REQUIRE(ratios.size() == 7);
        CHECK(ratios[5] == "0.6,0.4");
        CHECK(ratios[6] == "0.3,0.7");
        // The five real slots kept their colours; each mix's blended colour seeded its new slot.
        const auto &colour = bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;
        REQUIRE(colour.size() == 7);
        CHECK(std::equal(receiver_colours.begin(), receiver_colours.end(), colour.begin()));
        CHECK(colour[5] == "#800080");
        CHECK(colour[6] == "#FF69B4");
        // Both relocations are reported with the correct mapping.
        bool a_reported = false, b_reported = false;
        for (const std::string &message : pub.material_replacements) {
            if (message.find("slot 4 -> slot 5") != std::string::npos)
                a_reported = true;
            if (message.find("slot 5 -> slot 6") != std::string::npos)
                b_reported = true;
        }
        CHECK(a_reported);
        CHECK(b_reported);
        CHECK(pub.skipped_keys.empty());
        // The relocation table is exposed for the model-reference remapping.
        REQUIRE(pub.mixed_slot_relocations.size() == 2);
        CHECK(pub.mixed_slot_relocations.at(4) == 5);
        CHECK(pub.mixed_slot_relocations.at(5) == 6);
    }
}

// A receiver that already owns a MIXED filament must keep the physical-first invariant after a
// published-3MF import: when incoming physical filaments would land on (or ahead of) the
// receiver's mixed slot, that mix is displaced to a fresh tail slot instead of being left
// interleaved with them (the R,M,R bug).
TEST_CASE("Published 3MF relocates the receiver's mixed filament past the incoming physical slots", "[Preset][Bundle][Published]")
{
    // Build a receiver with three slots, the third being the receiver's own mixed filament. The
    // slot list is independent of the nozzle count, so this layout is preserved on load.
    auto make_receiver = [](PresetBundle &bundle, const std::string &components, const std::string &ratios) {
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        bundle.filament_presets = { "My PLA", "My PLA", "My PLA" };
        bundle.set_num_filaments(3, "#123456");
        bundle.printers.get_edited_preset().config.opt<ConfigOptionBool>("single_extruder_multi_material", true)->value = true;
        bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values[2]          = 1;
        bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[2] = components;
        bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[2] = ratios;
        bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[2]        = "#800080";
        bundle.project_config.opt<ConfigOptionStrings>("filament_multi_colour")->values[2] = "#800080";
    };
    auto make_real_entry = [](int slot, const char *color) {
        PublishedMaterialEntry entry;
        entry.slot            = slot;
        entry.filament_type   = "PLA";
        entry.filament_vendor = "Generic";
        entry.publish_color   = true;
        entry.color           = color;
        return entry;
    };
    // A four-physical author project with no mixed slots (colour publish only), as in the
    // reported Ferrari reference file.
    auto make_config_4_real = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3, 4 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = {
            "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"
        };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#000000", "#FFFFFF", "#FFFF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values   = { "PLA", "PLA", "PLA", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values    = { "GFL99", "GFL99", "GFL99", "GFL99" };
        return config;
    };

    // [R, R, M] + four colour-only physical slots at authored 0..3 -> [R, R, R, R, M].
    {
        PresetBundle bundle;
        make_receiver(bundle, "1,2", "0.5,0.5");

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_real_entry(0, "#FF0000"), make_real_entry(1, "#000000"),
                              make_real_entry(2, "#FFFFFF"), make_real_entry(3, "#FFFF00") };
        DynamicPrintConfig config = make_config_4_real();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // The receiver grows by one extra virtual slot; the mix lands at the tail.
        REQUIRE(bundle.filament_presets.size() == 5);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 5);
        for (size_t i = 0; i < 4; ++i)
            CHECK_FALSE(is_mixed[i]);
        CHECK(is_mixed[4]);
        // The definition travelled with its swatch colour; the vacated slot 2 became physical.
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 5);
        CHECK(components[4] == "1,2");
        CHECK(components[2].empty());
        const auto &colour = bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;
        REQUIRE(colour.size() == 5);
        CHECK(colour[4] == "#800080");
        CHECK(colour[2] == "#FFFFFF");
        CHECK(pub.mixed_slot_relocations.empty());
        bool relocated_reported = false;
        for (const std::string &message : pub.material_replacements)
            if (message.find("slot 2 -> slot 4") != std::string::npos &&
                message.find("mixed filament") != std::string::npos)
                relocated_reported = true;
        CHECK(relocated_reported);
        CHECK(pub.skipped_keys.empty());
    }

    // [R, R, M] plus a payload mix authored at slot 3: the receiver mix (displaced to slot 3) sits
    // ahead of the appended payload mix (slot 4), preserving physical-first tail ordering.
    {
        PresetBundle bundle;
        make_receiver(bundle, "1,2", "0.5,0.5");

        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values         = { 1.75, 1.75, 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values         = { 1, 2, 3, 4 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = {
            "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"
        };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#000000", "#0000FF", "#800080" };
        config.opt<ConfigOptionStrings>("filament_type")->values   = { "PLA", "PLA", "PLA", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values    = { "GFL99", "GFL99", "GFL99", "GFL99" };
        // Authored slot 3 is a payload mixed definition blending slots 1 and 3.
        config.opt<ConfigOptionBools>("filament_is_mixed")->values                     = { 0, 0, 0, 1 };
        config.opt<ConfigOptionStrings>("filament_mixed_components")->values           = { "", "", "", "1,3" };
        config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values      = { "", "", "", "0.6,0.4" };
        config.opt<ConfigOptionBools>("filament_mixed_gradient")->values               = { 0, 0, 0, 1 };
        config.opt<ConfigOptionStrings>("filament_mixed_gradient_range")->values       = { "", "", "", "0.9,0.1" };
        config.opt<ConfigOptionStrings>("filament_mixed_gradient_curve")->values       = { "", "", "", "0,0.1|1,0.9" };
        config.opt<ConfigOptionBools>("filament_mixed_gradient_per_part")->values      = { 0, 0, 0, 1 };

        PublishedMaterialEntry mix;
        mix.slot          = 3;
        mix.filament_type = "PLA";
        mix.publish_color = true;
        mix.color         = "#800080";
        mix.keys          = { "filament_is_mixed", "filament_mixed_components", "filament_mixed_sublayer_ratios",
                              "filament_mixed_gradient", "filament_mixed_gradient_range", "filament_mixed_gradient_curve",
                              "filament_mixed_gradient_per_part" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_real_entry(0, "#FF0000"), make_real_entry(1, "#000000"),
                              make_real_entry(2, "#0000FF"), mix };
        auto &process = bundle.prints.get_edited_preset().config;
        process.set("inner_wall_filament_id", 3);
        config.set("outer_wall_filament_id", 4);
        config.set("bottom_surface_filament_id", 3);
        pub.published_keys = {"outer_wall_filament_id", "bottom_surface_filament_id"};
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 5);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 5);
        CHECK_FALSE(is_mixed[0]);
        CHECK_FALSE(is_mixed[1]);
        CHECK_FALSE(is_mixed[2]);
        CHECK(is_mixed[3]); // receiver's mix, displaced to slot 3 first
        CHECK(is_mixed[4]); // payload's mix, appended after
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 5);
        CHECK(components[3] == "1,2");
        CHECK(components[4] == "1,3");
        CHECK(process.opt_int("inner_wall_filament_id") == 4);      // Receiver's mix
        CHECK(process.opt_int("outer_wall_filament_id") == 5);      // Author's mix
        CHECK(process.opt_int("bottom_surface_filament_id") == 3);  // Author's physical filament
        REQUIRE(pub.mixed_slot_relocations.size() == 1);
        CHECK(pub.mixed_slot_relocations.at(3) == 4);
        CHECK(pub.skipped_keys.empty());
    }
}

// Multiple receiver mixed slots interleaved with multiple incoming physical slots all rebalance
// onto consecutive tail slots in index order (no cascade/overlap).
TEST_CASE("Published 3MF rebalances several receiver mixed slots past the physical region", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    bundle.filament_presets = { "My PLA", "My PLA", "My PLA" };
    bundle.set_num_filaments(3, "#123456");
    bundle.printers.get_edited_preset().config.opt<ConfigOptionBool>("single_extruder_multi_material", true)->value = true;
    // Receiver: slot 1 and slot 2 are mixed.
    bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values[1]             = 1;
    bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values[2]             = 1;
    bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[1]   = "1,2";
    bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[2]   = "1,3";
    bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[1] = "0.5,0.5";
    bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[2] = "0.4,0.6";

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionFloats>("filament_diameter")->values         = { 1.75, 1.75, 1.75 };
    config.opt<ConfigOptionInts>("filament_self_index")->values         = { 1, 2, 3 };
    config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = {
        "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"
    };
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00AA00", "#0000FF" };
    config.opt<ConfigOptionStrings>("filament_type")->values   = { "PLA", "PLA", "PLA" };
    config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic" };
    config.opt<ConfigOptionStrings>("filament_ids")->values    = { "GFL99", "GFL99", "GFL99" };

    auto make_real_entry = [](int slot, const char *color) {
        PublishedMaterialEntry entry;
        entry.slot            = slot;
        entry.filament_type   = "PLA";
        entry.filament_vendor = "Generic";
        entry.publish_color   = true;
        entry.color           = color;
        return entry;
    };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { make_real_entry(0, "#FF0000"), make_real_entry(1, "#00AA00"), make_real_entry(2, "#0000FF") };
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    REQUIRE(bundle.filament_presets.size() == 5);
    const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
    REQUIRE(is_mixed.size() == 5);
    for (size_t i = 0; i < 3; ++i)
        CHECK_FALSE(is_mixed[i]);
    CHECK(is_mixed[3]);
    CHECK(is_mixed[4]);
    const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
    REQUIRE(components.size() == 5);
    CHECK(components[3] == "1,2");
    CHECK(components[4] == "1,3");
    CHECK(pub.mixed_slot_relocations.empty());
    CHECK(pub.skipped_keys.empty());
}

// The receiver's printer gates how many PHYSICAL filament slots a published 3MF may add: a
// non-SEMM tool-changer feeds filament N from nozzle N, so a published slot past the nozzle
// count cannot become a physical filament. It becomes an empty mixed-filament placeholder
// instead - a virtual tail slot the GUI flags (broken mix) and the user fills with components
// from their own filaments. SEMM receivers keep the ungated behaviour.
TEST_CASE("Published 3MF turns a surplus slot past the printer's filament capacity into an empty mixed placeholder", "[Preset][Bundle][Published]")
{
    // An author project with <num_author_slots> physical slots, no mixed ones.
    auto make_file_config = [](size_t num_author_slots) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        std::vector<double> diameters(num_author_slots, 1.75);
        std::vector<int> self_index;
        std::vector<std::string> variants;
        for (size_t i = 0; i < num_author_slots; ++i) {
            self_index.push_back(int(i + 1));
            variants.emplace_back("Direct Drive Standard");
        }
        config.opt<ConfigOptionFloats>("filament_diameter")->values          = diameters;
        config.opt<ConfigOptionInts>("filament_self_index")->values          = self_index;
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = variants;
        config.opt<ConfigOptionStrings>("filament_colour")->values.resize(num_author_slots, "#808080");
        config.opt<ConfigOptionStrings>("filament_type")->values.assign(num_author_slots, "PLA");
        config.opt<ConfigOptionStrings>("filament_vendor")->values.assign(num_author_slots, "Generic");
        config.opt<ConfigOptionStrings>("filament_ids")->values.resize(num_author_slots);
        return config;
    };
    // A non-SEMM receiver with <nozzles> nozzles running <slots> copies of one preset.
    auto make_receiver = [](PresetBundle &bundle, size_t nozzles, size_t slots) {
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        bundle.filament_presets.assign(slots, "My PLA");
        bundle.set_num_filaments(slots, "#123456");
        auto &printer_config                                    = bundle.printers.get_edited_preset().config;
        printer_config.opt<ConfigOptionBool>("single_extruder_multi_material", true)->value = false;
        printer_config.opt<ConfigOptionFloats>("nozzle_diameter", true)->values.assign(nozzles, 0.4);
    };
    auto make_physical_entry = [](int slot, const char *color) {
        PublishedMaterialEntry entry;
        entry.slot            = slot;
        entry.filament_type   = "PLA";
        entry.filament_vendor = "Generic";
        entry.publish_color   = true;
        entry.color           = color;
        return entry;
    };

    // The reported case: an author publishes with a filament on slot 5; the receiver is a
    // 4-filament tool-changer. The receiver keeps its four physical slots and the surplus
    // material lands as an empty mixed placeholder at the tail.
    {
        PresetBundle bundle;
        make_receiver(bundle, 4, 4);
        const std::vector<std::string> receiver_colours =
            bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_physical_entry(4, "#ABCDEF") };
        DynamicPrintConfig config = make_file_config(5);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // The receiver grew by exactly one virtual slot, not a fifth physical one.
        REQUIRE(bundle.filament_presets.size() == 5);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 5);
        for (size_t i = 0; i < 4; ++i)
            CHECK_FALSE(is_mixed[i]);
        CHECK(is_mixed[4]);
        // The placeholder carries no definition: the GUI's integrity check flags it and
        // blocks slicing until the user assigns components.
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 5);
        CHECK(components[4].empty());
        // The four physical slots kept their meaning and colours.
        CHECK(std::equal(receiver_colours.begin(), receiver_colours.end(),
                         bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values.begin()));
        CHECK(bundle.filament_presets[0] == "My PLA");
        CHECK(bundle.filament_presets[3] == "My PLA");
        // The published colour seeds the placeholder's swatch.
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[4] == "#ABCDEF");
        // The conversion is surfaced through the post-import notice.
        bool placeholder_reported = false;
        for (const std::string &message : pub.material_replacements)
            if (message.find("unassigned mixed filament") != std::string::npos)
                placeholder_reported = true;
        CHECK(placeholder_reported);
        CHECK(pub.skipped_keys.empty());
        CHECK(pub.mixed_slot_relocations.empty());
    }

    // Two surplus slots (5 and 6) become two consecutive empty placeholders.
    {
        PresetBundle bundle;
        make_receiver(bundle, 4, 4);

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_physical_entry(4, "#ABCDEF"), make_physical_entry(5, "#F0F0F0") };
        DynamicPrintConfig config = make_file_config(6);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 6);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 6);
        for (size_t i = 0; i < 4; ++i)
            CHECK_FALSE(is_mixed[i]);
        CHECK(is_mixed[4]);
        CHECK(is_mixed[5]);
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 6);
        CHECK(components[4].empty());
        CHECK(components[5].empty());
        const auto &colour = bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;
        REQUIRE(colour.size() == 6);
        CHECK(colour[4] == "#ABCDEF");
        CHECK(colour[5] == "#F0F0F0");
        CHECK(pub.skipped_keys.empty());
        CHECK(pub.mixed_slot_relocations.empty());
    }

    // A surplus slot past both the receiver's list and the capacity packs onto the next free
    // tail slot (never max(authored, next_free), which would grow filler physical slots past
    // the capacity), and the relocation is recorded for the model-reference remapping.
    {
        PresetBundle bundle;
        make_receiver(bundle, 2, 2);

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_physical_entry(3, "#ABCDEF") };
        DynamicPrintConfig config = make_file_config(4);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 3);
        CHECK_FALSE(is_mixed[0]);
        CHECK_FALSE(is_mixed[1]);
        CHECK(is_mixed[2]);
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 3);
        CHECK(components[2].empty());
        REQUIRE(pub.mixed_slot_relocations.size() == 1);
        CHECK(pub.mixed_slot_relocations.at(3) == 2);
        bool relocation_reported = false;
        for (const std::string &message : pub.material_replacements)
            if (message.find("slot 3 -> slot 2") != std::string::npos &&
                message.find("unassigned mixed filament") != std::string::npos)
                relocation_reported = true;
        CHECK(relocation_reported);
        CHECK(pub.skipped_keys.empty());
    }

    // A Full Publish entry past the capacity becomes a placeholder too: no standalone
    // detached copy is created for a material that got no physical slot.
    {
        PresetBundle bundle;
        make_receiver(bundle, 4, 4);

        PublishedMaterialEntry entry = make_physical_entry(4, "#ABCDEF");
        entry.full                   = true;
        entry.preset_name            = "Generic PLA @System";
        entry.filament_id            = "GFL99";
        entry.full_keys              = { "filament_retraction_length" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config(5);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 5);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 5);
        CHECK(is_mixed[4]);
        // No detached copy under the stripped name or its uniquified forms.
        CHECK(bundle.filaments.find_preset("Generic PLA", false, true) == nullptr);
        CHECK(bundle.filaments.find_preset("Generic PLA (Published)", false, true) == nullptr);
        CHECK(pub.skipped_keys.empty());
    }

    // A SEMM receiver (the default printer preset) sizes its slot list by hand: the published
    // slot past the nozzle count still grows physically, as before the capacity gate.
    {
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        bundle.filament_presets = { "My PLA", "My PLA", "My PLA", "My PLA" };
        bundle.set_num_filaments(4, "#123456");

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_physical_entry(4, "#ABCDEF") };
        DynamicPrintConfig config = make_file_config(5);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 5);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 5);
        for (size_t i = 0; i < 5; ++i)
            CHECK_FALSE(is_mixed[i]);
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[4] == "#ABCDEF");
        CHECK(pub.skipped_keys.empty());
    }

    // A pre-existing oversized slot list is never shrunk: a published entry pointing at one
    // of its slots is applied positionally even though the list exceeds the nozzle count.
    {
        PresetBundle bundle;
        make_receiver(bundle, 4, 5);

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_physical_entry(4, "#ABCDEF") };
        DynamicPrintConfig config = make_file_config(5);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 5);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 5);
        for (size_t i = 0; i < 5; ++i)
            CHECK_FALSE(is_mixed[i]);
        // The published colour reached the addressed slot's (shared) preset in place.
        CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values ==
              std::vector<std::string>{ "#ABCDEF" });
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[4] == "#ABCDEF");
        CHECK(pub.skipped_keys.empty());
    }

    // On a single-physical-slot receiver an empty mix could never be edited (the sidebar's
    // mixed section needs two physical filaments), so the surplus entry is dropped and
    // reported instead of becoming an unfixable placeholder.
    {
        PresetBundle bundle;
        make_receiver(bundle, 1, 1);

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { make_physical_entry(1, "#ABCDEF") };
        DynamicPrintConfig config = make_file_config(2);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        CHECK(bundle.filament_presets.size() == 1);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 1);
        CHECK_FALSE(is_mixed[0]);
        REQUIRE(pub.skipped_keys.size() == 1);
        CHECK(pub.skipped_keys.front().find("the printer's filament limit is 1") != std::string::npos);
    }

    // A payload mixed definition is exempt from the capacity gate: mixes are virtual slots
    // that consume no nozzle, so a published mix past the nozzle count still lands.
    {
        PresetBundle bundle;
        make_receiver(bundle, 4, 4);

        PublishedMaterialEntry mix;
        mix.slot          = 4;
        mix.publish_color = true;
        mix.color         = "#800080";
        mix.keys          = { "filament_is_mixed", "filament_mixed_components", "filament_mixed_sublayer_ratios" };

        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { mix };
        DynamicPrintConfig config = make_file_config(5);
        config.opt<ConfigOptionBools>("filament_is_mixed")->values.assign(5, 0);
        config.opt<ConfigOptionStrings>("filament_mixed_components")->values.assign(5, "");
        config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values.assign(5, "");
        config.opt<ConfigOptionBools>("filament_is_mixed")->values[4]                = 1;
        config.opt<ConfigOptionStrings>("filament_mixed_components")->values[4]      = "1,2";
        config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[4] = "0.6,0.4";
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 5);
        const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
        REQUIRE(is_mixed.size() == 5);
        CHECK(is_mixed[4]);
        const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
        REQUIRE(components.size() == 5);
        CHECK(components[4] == "1,2");
        const auto &ratios = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values;
        REQUIRE(ratios.size() == 5);
        CHECK(ratios[4] == "0.6,0.4");
        CHECK(pub.skipped_keys.empty());
    }
}

// A single-extruder receiver collapses the author's per-extruder printer slots onto its single
// slot: the first serialized variant of a base key is applied, the remaining variants of that
// base key are reported as skipped.
TEST_CASE("Published 3MF collapses a multi-extruder publish onto a single-extruder receiver", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
        // Author has two extruders.
        config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.6, 0.9 };
        config.opt<ConfigOptionFloats>("retraction_speed")->values  = { 30.0, 40.0 };
        Preset::normalize(config);
        return config;
    };

    // Both extruders published: the first serialized variant (#0, left) lands on the receiver's
    // single slot; the second variant (#1) is reported as skipped.
    {
        PresetBundle bundle;
        bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.8 };
        bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_speed")->values  = { 25.0 };
        PublishedConfig pub;
        pub.published      = true;
        pub.published_keys = { "retraction_length#0", "retraction_length#1", "retraction_speed#0", "retraction_speed#1" };
        DynamicPrintConfig config = make_file_config();
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        check_double_vector(bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values, { 0.6 });
        check_double_vector(bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_speed")->values, { 30.0 });
        CHECK(contains_key(pub.skipped_keys, "retraction_length#1"));
        CHECK(contains_key(pub.skipped_keys, "retraction_speed#1"));
        CHECK_FALSE(contains_key(pub.skipped_keys, "retraction_length#0"));
        CHECK_FALSE(contains_key(pub.skipped_keys, "retraction_speed#0"));
    }

    // Only the second extruder published: the single-extruder receiver still applies it (the
    // author's "right" is the only serialized slot) and reports nothing skipped.
    {
        PresetBundle bundle;
        bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.8 };
        PublishedConfig pub;
        pub.published      = true;
        pub.published_keys = { "retraction_length#1" };
        DynamicPrintConfig config = make_file_config();
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        check_double_vector(bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values, { 0.9 });
        CHECK(pub.skipped_keys.empty());
    }
}

// A multi-extruder "similar setup" receiver overrides each published extruder slot element-wise
// (no collapsing): each '#N' variant applies to the matching receiver slot, out-of-range ones are
// reported as skipped.
TEST_CASE("Published 3MF overrides each extruder slot on a similar multi-extruder receiver", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
        // Author has two extruders.
        config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.6, 0.9 };
        Preset::normalize(config);
        return config;
    };

    // Receiver with two extruders: both published slots override element-wise.
    {
        PresetBundle bundle;
        bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.8, 0.8 };
        PublishedConfig pub;
        pub.published      = true;
        pub.published_keys = { "retraction_length#0", "retraction_length#1" };
        DynamicPrintConfig config = make_file_config();
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        check_double_vector(bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values, { 0.6, 0.9 });
        CHECK(pub.skipped_keys.empty());
    }

    // Receiver with three extruders: slots 0 and 1 override, slot 2 keeps its own value.
    {
        PresetBundle bundle;
        bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values = { 0.8, 0.8, 0.7 };
        PublishedConfig pub;
        pub.published      = true;
        pub.published_keys = { "retraction_length#0", "retraction_length#1" };
        DynamicPrintConfig config = make_file_config();
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        check_double_vector(bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("retraction_length")->values, { 0.6, 0.9, 0.7 });
        CHECK(pub.skipped_keys.empty());
    }
}

// Trays from printers that report a single colour per slot (Creality CFS via Moonraker) carry an
// empty filament_multi_colour. An empty slot between loaded ones used to cut the multi-colour list
// short, which crashed the filament combo; each loaded slot must instead fall back to its own colour.
TEST_CASE("An empty AMS slot between loaded single-colour slots keeps every slot's colour", "[Preset][Bundle][AMS]")
{
    PresetBundle bundle;
    bundle.set_num_filaments(4u, std::string("#111111"));
    auto add_ams_slot = [&](int slot, const std::string& id, const std::string& colour, bool placeholder) {
        DynamicPrintConfig config;
        config.set_key_value("filament_id", new ConfigOptionStrings{id});
        config.set_key_value("filament_colour", new ConfigOptionStrings{colour});
        config.set_key_value("filament_colour_type", new ConfigOptionStrings{"1"});
        config.set_key_value("filament_multi_colour", new ConfigOptionStrings{});
        config.set_key_value("ams_id", new ConfigOptionStrings{"0"});
        config.set_key_value("slot_id", new ConfigOptionStrings{std::to_string(slot)});
        config.set_key_value("filament_type", new ConfigOptionStrings{placeholder ? "" : "PETG"});
        config.set_key_value("filament_slot_placeholder", new ConfigOptionBools{placeholder});
        bundle.filament_ams_list.emplace(slot, std::move(config));
    };
    add_ams_slot(0, "CFS-PETG", "#000000", false);
    add_ams_slot(1, "CFS-PETG", "#FF1E1E", false);
    add_ams_slot(2, "", "", true);
    add_ams_slot(3, "CFS-PETG", "#FFFFFF", false);
    std::vector<std::pair<DynamicPrintConfig *,std::string>> unknowns;
    std::map<int, AMSMapInfo> maps;
    MergeFilamentInfo merge_info;
    REQUIRE(bundle.sync_ams_list(unknowns, false, maps, true, merge_info, false) == 4);

    const auto& colours = bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values;
    const auto& multi   = bundle.project_config.option<ConfigOptionStrings>("filament_multi_colour")->values;
    REQUIRE(colours.size() == 4);
    REQUIRE(multi.size() == colours.size());
    CHECK(colours[0] == "#000000");
    CHECK(colours[1] == "#FF1E1E");
    CHECK(colours[3] == "#FFFFFF");
    for (size_t i = 0; i < colours.size(); ++i)
        CHECK(multi[i] == colours[i]);
}

// A user preset carries its system parent's filament_id, so a slot holding one for the filament a
// tray reports keeps it through a sync; a slot whose tray holds another filament takes that filament.
TEST_CASE("Syncing the AMS keeps a slot's user preset for the tray's filament", "[Preset][Bundle][AMS]")
{
    PresetBundle bundle;
    auto add_filament = [&](const std::string &name, const std::string &inherits, const std::string &filament_id, bool is_system) {
        Preset &preset     = add_inmemory_preset(bundle.filaments, name, inherits);
        preset.is_system   = is_system;
        preset.filament_id = filament_id;
    };
    add_filament("System PLA", "", "GFA00", true);
    add_filament("System PETG", "", "GFG00", true);
    add_filament("My PLA", "System PLA", "GFA00", false);
    bundle.set_num_filaments(2u, std::string("#111111"));

    auto add_tray = [&](int slot, const std::string &filament_id, const std::string &type, const std::string &colour) {
        DynamicPrintConfig config;
        config.set_key_value("filament_id", new ConfigOptionStrings{filament_id});
        config.set_key_value("filament_colour", new ConfigOptionStrings{colour});
        config.set_key_value("filament_colour_type", new ConfigOptionStrings{"1"});
        config.set_key_value("filament_multi_colour", new ConfigOptionStrings{});
        config.set_key_value("ams_id", new ConfigOptionStrings{"0"});
        config.set_key_value("slot_id", new ConfigOptionStrings{std::to_string(slot)});
        config.set_key_value("filament_type", new ConfigOptionStrings{type});
        bundle.filament_ams_list.emplace(slot, std::move(config));
    };
    std::vector<std::pair<DynamicPrintConfig *, std::string>> unknowns;
    MergeFilamentInfo merge_info;

    SECTION("overriding the project, with an empty tray among the loaded ones") {
        bundle.filament_presets = {"My PLA", "My PLA"};
        add_tray(0, "GFA00", "PLA", "#FF0000");
        add_tray(1, "GFG00", "PETG", "#00FF00");
        add_tray(2, "", "", "");
        std::map<int, AMSMapInfo> maps;
        REQUIRE(bundle.sync_ams_list(unknowns, false, maps, true, merge_info) == 2);
        CHECK(bundle.filament_presets == std::vector<std::string>{"My PLA", "System PETG"});
    }

    // Slots pair with trays through the map, not by position: slot 1 holds the PLA in tray 0.
    // Tray 2 is an unmapped backup spool of the same PLA and colour, so it is not appended.
    SECTION("mapping project slots to trays") {
        bundle.filament_presets = {"System PETG", "My PLA"};
        add_tray(0, "GFA00", "PLA", "#FF0000");
        add_tray(1, "GFG00", "PETG", "#00FF00");
        add_tray(2, "GFA00", "PLA", "#FF0000");
        std::map<int, AMSMapInfo> maps{{0, {"0", "1"}}, {1, {"0", "0"}}};
        REQUIRE(bundle.sync_ams_list(unknowns, true, maps, true, merge_info) == 2);
        CHECK(bundle.filament_presets == std::vector<std::string>{"System PETG", "My PLA"});
    }
}

// A spool the printer cannot name is published as a tray that exists, shows its colour, and is
// flagged a placeholder because it resolved to no preset. An overwrite sync must treat it like an
// empty slot: keep the project filament there and leave every other slot's colour in place.
TEST_CASE("An unnamed spool between loaded AMS slots keeps the project filament in an overwrite sync", "[Preset][Bundle][AMS]")
{
    PresetBundle bundle;
    bundle.set_num_filaments(4u, std::string("#111111"));
    auto add_ams_slot = [&](int slot, const std::string& id, const std::string& type, const std::string& colour, bool placeholder) {
        DynamicPrintConfig config;
        config.set_key_value("filament_id", new ConfigOptionStrings{id});
        config.set_key_value("filament_colour", new ConfigOptionStrings{colour});
        config.set_key_value("filament_colour_type", new ConfigOptionStrings{"1"});
        config.set_key_value("filament_multi_colour", new ConfigOptionStrings{});
        config.set_key_value("ams_id", new ConfigOptionStrings{"0"});
        config.set_key_value("slot_id", new ConfigOptionStrings{std::to_string(slot)});
        config.set_key_value("filament_type", new ConfigOptionStrings{type});
        config.set_key_value("filament_exist", new ConfigOptionBools{!colour.empty()});
        config.set_key_value("filament_slot_placeholder", new ConfigOptionBools{placeholder});
        bundle.filament_ams_list.emplace(slot, std::move(config));
    };
    add_ams_slot(0, "", "", "#592D31", true);            // unknown RFID tag: colour only
    add_ams_slot(1, "CFS-PETG", "PETG", "#FF1E1E", false);
    add_ams_slot(2, "", "", "", true);                   // empty slot
    add_ams_slot(3, "CFS-PETG", "PETG", "#FFFFFF", false);
    const std::vector<std::string> before = bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values;
    REQUIRE(before.size() == 4);
    std::vector<std::pair<DynamicPrintConfig *,std::string>> unknowns;
    std::map<int, AMSMapInfo> maps;
    MergeFilamentInfo merge_info;
    REQUIRE(bundle.sync_ams_list(unknowns, false, maps, true, merge_info, false) == 4);

    const auto& colours = bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values;
    REQUIRE(colours.size() == 4);
    CHECK(colours[0] == before[0]);
    CHECK(colours[1] == "#FF1E1E");
    CHECK(colours[2] == before[2]);
    CHECK(colours[3] == "#FFFFFF");
}

TEST_CASE("Loading incomplete mixed metadata normalizes slots before adding a filament", "[Preset][Bundle][FilamentMixer]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    const std::vector<std::string> colors = { "#000000", "#FFFFFF", "#5E5C64" };
    config.option<ConfigOptionStrings>("filament_colour")->values = colors;
    config.option<ConfigOptionBool>("single_extruder_multi_material")->value = true;
    config.option<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75 };
    config.option<ConfigOptionStrings>("filament_settings_id", true)->values = { "Test PETG", "Test PLA", "Test TPU" };
    const std::vector<std::string> bool_keys = {
        "filament_is_mixed", "filament_mixed_gradient", "filament_mixed_gradient_per_part"
    };
    const std::vector<std::string> string_keys = {
        "filament_mixed_components", "filament_mixed_sublayer_ratios",
        "filament_mixed_gradient_range", "filament_mixed_gradient_curve"
    };
    const size_t metadata_size = GENERATE(0u, 1u, 4u);
    for (const auto &key : bool_keys) {
        if (metadata_size == 0)
            config.erase(key);
        else {
            auto &values = config.option<ConfigOptionBools>(key)->values;
            values.assign(metadata_size, false);
            if (metadata_size > colors.size())
                values.back() = true;
        }
    }
    for (const auto &key : string_keys) {
        if (metadata_size == 0)
            config.erase(key);
        else {
            auto &values = config.option<ConfigOptionStrings>(key)->values;
            values.assign(metadata_size, "");
            if (metadata_size > colors.size())
                values.back() = "stale";
        }
    }
    Preset::normalize(config);

    PresetBundle bundle;
    bundle.load_config_model("test.3mf", std::move(config), Semver());
    const auto presets = bundle.filament_presets;
    REQUIRE(presets.size() == colors.size());
    REQUIRE(presets[0] != presets[1]);
    REQUIRE(presets[1] != presets[2]);
    REQUIRE(presets[0] != presets[2]);
    for (const auto &key : bool_keys) {
        CAPTURE(key, metadata_size);
        CHECK(bundle.project_config.option<ConfigOptionBools>(key)->values ==
              std::vector<unsigned char>(colors.size(), false));
    }
    for (const auto &key : string_keys) {
        CAPTURE(key, metadata_size);
        CHECK(bundle.project_config.option<ConfigOptionStrings>(key)->values ==
              std::vector<std::string>(colors.size(), ""));
    }
    REQUIRE(bundle.num_physical_filaments() == colors.size());
    REQUIRE(bundle.num_mixed_filaments() == 0);

    bundle.set_num_filaments(bundle.num_physical_filaments() + bundle.num_mixed_filaments() + 1, "#FF0000");
    REQUIRE(bundle.filament_presets.size() == presets.size() + 1);
    const auto &actual_colors = bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values;
    REQUIRE(actual_colors.size() == colors.size() + 1);
    for (size_t i = 0; i < presets.size(); ++i) {
        CHECK(bundle.filament_presets[i] == presets[i]);
        CHECK(actual_colors[i] == colors[i]);
    }
    CHECK(bundle.num_physical_filaments() == colors.size() + 1);
    CHECK_FALSE(bundle.is_mixed_filament(colors.size()));
}

TEST_CASE("Loading a project preserves existing mixed filament definitions", "[Preset][Bundle][FilamentMixer]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionBool>("single_extruder_multi_material")->value = true;
    config.option<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75 };
    config.option<ConfigOptionStrings>("filament_colour")->values = { "#000000", "#FFFFFF", "#808080" };
    config.option<ConfigOptionBools>("filament_is_mixed")->values = { false, false, true };
    config.option<ConfigOptionStrings>("filament_mixed_components")->values = { "", "", "1,2" };
    config.option<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values = { "", "", "1,2" };
    config.option<ConfigOptionBools>("filament_mixed_gradient")->values = { false, false, true };
    config.option<ConfigOptionStrings>("filament_mixed_gradient_range")->values = { "", "", "0,100" };
    config.option<ConfigOptionStrings>("filament_mixed_gradient_curve")->values = { "", "", "0,0.1|1,0.9" };
    config.option<ConfigOptionBools>("filament_mixed_gradient_per_part")->values = { false, false, true };
    Preset::normalize(config);
    const auto original = config;

    PresetBundle bundle;
    bundle.load_config_model("test.3mf", std::move(config), Semver());
    for (const auto *key : kMixedKeys) {
        CAPTURE(key);
        CHECK(*bundle.project_config.option(key) == *original.option(key));
    }
    CHECK(bundle.num_physical_filaments() == 2);
    CHECK(bundle.num_mixed_filaments() == 1);
}

TEST_CASE("Adding a filament preserves slots with incomplete mixed metadata", "[Preset][Bundle][FilamentMixer]")
{
    PresetBundle bundle;
    bundle.set_num_filaments(3u, std::string("#000000"));
    auto *colors = bundle.project_config.option<ConfigOptionStrings>("filament_colour");
    colors->values = { "#000000", "#FFFFFF", "#5E5C64" };
    bundle.filament_presets = { "Test PETG", "Test PLA", "Test TPU" };
    const auto original_presets = bundle.filament_presets;
    const auto original_colors = colors->values;
    auto *flags = bundle.project_config.option<ConfigOptionBools>("filament_is_mixed");
    flags->values = GENERATE(std::vector<unsigned char>{}, std::vector<unsigned char>{ false },
                            std::vector<unsigned char>{ false, false, false, true });
    const std::vector<std::string> string_keys = {
        "filament_mixed_components", "filament_mixed_sublayer_ratios",
        "filament_mixed_gradient_range", "filament_mixed_gradient_curve"
    };
    const std::vector<std::string> bool_keys = {
        "filament_mixed_gradient", "filament_mixed_gradient_per_part"
    };
    for (const auto &key : string_keys)
        bundle.project_config.option<ConfigOptionStrings>(key)->values = { "", "", "", "stale" };
    for (const auto &key : bool_keys)
        bundle.project_config.option<ConfigOptionBools>(key)->values = { false, false, false, true };

    REQUIRE(bundle.num_physical_filaments() == original_colors.size());
    REQUIRE(bundle.num_mixed_filaments() == 0);
    bundle.set_num_filaments(bundle.num_physical_filaments() + bundle.num_mixed_filaments() + 1, "#FF0000");

    REQUIRE(bundle.filament_presets.size() == original_presets.size() + 1);
    REQUIRE(colors->values.size() == original_colors.size() + 1);
    for (size_t i = 0; i < original_presets.size(); ++i) {
        CHECK(bundle.filament_presets[i] == original_presets[i]);
        CHECK(colors->values[i] == original_colors[i]);
    }
    CHECK(colors->values.back() == "#FF0000");
    CHECK(bundle.num_physical_filaments() == 4);
    CHECK(bundle.num_mixed_filaments() == 0);
    REQUIRE(flags->values.size() == 4);
    CHECK_FALSE(bundle.is_mixed_filament(3));
    for (const auto &key : string_keys) {
        CAPTURE(key);
        CHECK(bundle.project_config.option<ConfigOptionStrings>(key)->values ==
              std::vector<std::string>{ "", "", "", "" });
    }
    for (const auto &key : bool_keys) {
        CAPTURE(key);
        CHECK(bundle.project_config.option<ConfigOptionBools>(key)->values ==
              std::vector<unsigned char>{ false, false, false, false });
    }
}

// The physical filament count follows the per-filament arrays, not filament_presets: a list that
// is longer than the arrays must not report a slot no array has yet.
TEST_CASE("The physical filament count follows the per-filament arrays", "[Preset][Bundle][FilamentMixer]")
{
    PresetBundle bundle;

    SECTION("no mixed slots") {
        bundle.set_num_filaments(4u, std::string("#FF0000"));
        // A preset-list top-up on its own (as an extruder-count change used to leave behind).
        bundle.filament_presets.emplace_back(bundle.filament_presets.back());

        REQUIRE(bundle.filament_presets.size() == 5);
        REQUIRE(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == 4);
        CHECK(bundle.num_physical_filaments() == 4);
    }

    SECTION("behind a mixed tail") {
        bundle.set_num_filaments(5u, std::string("#FF0000"));
        bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values =
            { false, false, false, false, true };
        bundle.filament_presets.emplace_back(bundle.filament_presets.back());

        REQUIRE(bundle.filament_presets.size() == 6);
        REQUIRE(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == 5);
        CHECK(bundle.num_physical_filaments() == 4);
        CHECK(bundle.num_mixed_filaments() == 1);
    }
}

// Which slots are new is a fact about the per-filament arrays, not about filament_presets, for the
// same reason. Keyed off the wrong one, a freshly opened slot silently keeps filament 1's colour.
TEST_CASE("New filament colours are placed by array position", "[Preset][Bundle][FilamentMixer]")
{
    PresetBundle bundle;
    bundle.printers.get_edited_preset().config.option<ConfigOptionBool>("single_extruder_multi_material", true)->value = false;
    bundle.set_num_filaments(4u, std::string("#FF0000"));
    bundle.printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter", true)->values =
        { 0.4, 0.4, 0.4, 0.4, 0.4 };
    bundle.update_multi_material_filament_presets();
    // The list is not padded to the nozzle count: four slots, four colours.
    REQUIRE(bundle.filament_presets.size() == 4);
    REQUIRE(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.size() == 4);

    // The call Sidebar::add_custom_filament makes when the user adds a slot.
    bundle.set_num_filaments(5u, std::string("#00FF00"));

    const auto &colours = bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values;
    REQUIRE(colours.size() == 5);
    CHECK(colours[4] == "#00FF00");   // not colours[0], which resize() would have padded with
}

// The mixed-slot flags are written into the app config on exit and read back on the next start.
// If the read side loses them the slots survive as filaments but stop being mixes, so the project
// comes back with the mix showing as an ordinary physical filament.
TEST_CASE("A saved mix is still a mix after an app restart", "[Preset][Bundle][FilamentMixer]")
{
    AppConfig app_config;

    // Last session: a 4-tool project carrying one mix of filaments 2 and 3 at the tail.
    {
        PresetBundle bundle;
        add_inmemory_preset(bundle.printers, "Test Printer");
        bundle.printers.select_preset_by_name("Test Printer", true);
        add_inmemory_preset(bundle.filaments, "Test Filament");
        bundle.filaments.select_preset_by_name("Test Filament", true);
        bundle.set_num_filaments(5u, std::string("#FF0000"));
        bundle.filament_presets.assign(5, "Test Filament");
        bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values =
            { false, false, false, false, true };
        bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values =
            { "", "", "", "", "2,3" };
        bundle.export_selections(app_config);

        REQUIRE(app_config.get_printer_setting("Test Printer", "filament_is_mixed") == "0,0,0,0,1");
    }

    // This session.
    PresetBundle bundle;
    add_inmemory_preset(bundle.printers, "Test Printer");
    add_inmemory_preset(bundle.filaments, "Test Filament");
    bundle.load_selections(app_config);

    CHECK(bundle.filament_presets.size() == 5);
    CHECK(bundle.num_mixed_filaments() == 1);
    CHECK(bundle.is_mixed_filament(4));
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values[4] == "2,3");
}

// The same restart, on the printer shape that actually shows the bug: a 4-tool changer whose
// saved filament list is one longer than its nozzle count, because the extra slot is the mix.
TEST_CASE("A saved mix survives a restart on a multi-tool printer", "[Preset][Bundle][FilamentMixer]")
{
    auto make_toolchanger = [](PresetBundle &bundle) -> Preset & {
        Preset &p = add_inmemory_preset(bundle.printers, "Tool Changer");
        p.config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = { 0.4, 0.4, 0.4, 0.4 };
        p.config.option<ConfigOptionBool>("single_extruder_multi_material", true)->value = false;
        return p;
    };

    AppConfig app_config;
    {
        PresetBundle bundle;
        make_toolchanger(bundle);
        bundle.printers.select_preset_by_name("Tool Changer", true);
        add_inmemory_preset(bundle.filaments, "Test Filament");
        bundle.filaments.select_preset_by_name("Test Filament", true);
        bundle.set_num_filaments(5u, std::string("#FF0000"));
        bundle.filament_presets.assign(5, "Test Filament");
        bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values =
            { false, false, false, false, true };
        bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values =
            { "", "", "", "", "1,2" };
        bundle.export_selections(app_config);
        REQUIRE(app_config.get_printer_setting("Tool Changer", "filament_is_mixed") == "0,0,0,0,1");
    }

    PresetBundle bundle;
    make_toolchanger(bundle);
    add_inmemory_preset(bundle.filaments, "Test Filament");
    bundle.load_selections(app_config);

    CHECK(bundle.filament_presets.size() == 5);
    CHECK(bundle.num_mixed_filaments() == 1);
    CHECK(bundle.is_mixed_filament(4));

    SECTION("and through the GUI startup calls that follow it") {
        // GUI_App::load_current_presets only ensures a slot exists; it never resizes the list
        // to the nozzle count.
        bundle.update_filament_count();
        CHECK(bundle.filament_presets.size() == 5);
        CHECK(bundle.num_mixed_filaments() == 1);

        // TabPrinter::extruders_count_changed.
        bundle.on_extruders_count_changed(4);
        CHECK(bundle.num_mixed_filaments() == 1);

        // Tab::select_preset re-reads the snapshot when remember_printer_config is on.
        bundle.update_selections(app_config);
        CHECK(bundle.filament_presets.size() == 5);
        CHECK(bundle.num_mixed_filaments() == 1);
        CHECK(bundle.is_mixed_filament(4));
    }
}

// set_num_filaments() trims at the raw tail, which is exactly where the mixes live, so applying a
// shorter target to a longer list deletes them. A target derived from the nozzle count is
// therefore a floor at best, never an exact size.
TEST_CASE("Sizing down to a physical slot count is what eats the mixed tail", "[Preset][Bundle][FilamentMixer]")
{
    // 5 physical + 1 mix, on a printer preset still reporting 4 nozzles.
    const size_t nozzle_count = 4;
    PresetBundle bundle;
    bundle.set_num_filaments(6u, std::string("#FF0000"));
    bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values =
        { false, false, false, false, false, true };
    bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values =
        { "", "", "", "", "", "1,2" };
    REQUIRE(bundle.num_physical_filaments() == 5);

    const size_t target = nozzle_count + bundle.num_mixed_filaments();
    REQUIRE(target < bundle.filament_presets.size());

    SECTION("applied as written, the mix is gone and every slot reads physical") {
        bundle.set_num_filaments(target);

        CHECK(bundle.filament_presets.size() == target);
        CHECK(bundle.num_mixed_filaments() == 0);
        CHECK(bundle.num_physical_filaments() == target);
    }

    SECTION("applied as a floor, the mix is left alone") {
        if (target > bundle.filament_presets.size())
            bundle.set_num_filaments(target);

        CHECK(bundle.filament_presets.size() == 6);
        CHECK(bundle.num_mixed_filaments() == 1);
        CHECK(bundle.is_mixed_filament(5));
        CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values[5] == "1,2");
    }
}

// After a published-3MF import relocated mixed-filament definitions, the freshly loaded
// model's slot references must follow: object/volume "extruder" configs and multi-material
// color-painting states (which store the one-based slot number) are re-pointed to where each
// definition landed; everything else keeps its state.
TEST_CASE("remap_model_filament_slots repoints extruder configs and color painting", "[Preset][Bundle][Published]")
{
    auto make_model = [] {
        Model model;
        ModelObject *object_a = model.add_object();
        object_a->name        = "relocated mix";
        ModelVolume *vol_a    = object_a->add_volume(make_cube(10., 10., 10.));
        vol_a->config.set_key_value("extruder", new ConfigOptionInt(5)); // author slot 5 (0-based 4)
        // Author painted one facet with the mix (slot 5) and another with a physical (slot 2).
        {
            TriangleSelector selector(vol_a->mesh());
            selector.set_facet(0, EnforcerBlockerType(5));
            selector.set_facet(1, EnforcerBlockerType(2));
            vol_a->mmu_segmentation_facets.set_data(selector.serialize());
        }
        // A second object that does not reference the relocated slot at all. Painted with a
        // real, non-relocated state (NONE is never serialized: an unsplit triangle without a
        // state is the unpainted default and is skipped by TriangleSelector::serialize()).
        ModelObject *object_b = model.add_object();
        object_b->name        = "untouched";
        object_b->config.set_key_value("extruder", new ConfigOptionInt(1));
        ModelVolume *vol_b = object_b->add_volume(make_cube(5., 5., 5.));
        vol_b->config.set_key_value("extruder", new ConfigOptionInt(2));
        {
            TriangleSelector selector(vol_b->mesh());
            selector.set_facet(0, EnforcerBlockerType(2));
            vol_b->mmu_segmentation_facets.set_data(selector.serialize());
        }
        return model;
    };

    const std::map<int, int> relocations = {{4, 5}};

    Model model = make_model();
    Slic3r::remap_model_filament_slots(model, relocations);

    const ModelVolume *vol_a = model.objects[0]->volumes.front();
    CHECK(vol_a->config.extruder() == 6); // author slot 5 -> final slot 6
    // Painted states follow: the mix facet moved 5 -> 6, the physical one is untouched.
    REQUIRE(TriangleSelector::has_facets(vol_a->mmu_segmentation_facets.get_data(), EnforcerBlockerType(6)));
    REQUIRE_FALSE(TriangleSelector::has_facets(vol_a->mmu_segmentation_facets.get_data(), EnforcerBlockerType(5)));
    CHECK(TriangleSelector::has_facets(vol_a->mmu_segmentation_facets.get_data(), EnforcerBlockerType(2)));

    const ModelVolume *vol_b = model.objects[1]->volumes.front();
    CHECK(vol_b->config.extruder() == 2);
    // The untouched volume's paint (a non-relocated state) survives as-is.
    CHECK(TriangleSelector::has_facets(vol_b->mmu_segmentation_facets.get_data(), EnforcerBlockerType(2)));

    // The mapping is applied simultaneously: each entry reads the original slot number, so
    // relocating onto another relocated-from slot number must not chase chains. With the
    // 0-based relocations {3->4, 4->6} the 1-based config map is {4->5, 5->7}: a volume on
    // 1-based slot 4 lands on 5 and does NOT continue to 7.
    Model chained = make_model();
    chained.objects[0]->volumes.front()->config.set_key_value("extruder", new ConfigOptionInt(4));
    auto &ranges = chained.objects[0]->layer_config_ranges;
    auto &first_mix = ranges[{0., 2.}];
    auto &second_mix = ranges[{2., 4.}];
    auto &physical = ranges[{4., 6.}];
    auto &use_default = ranges[{6., 8.}];
    auto &height_only = ranges[{8., 10.}];
    first_mix.set("extruder", 4);
    second_mix.set("extruder", 5);
    physical.set("extruder", 2);
    use_default.set("extruder", 0);
    height_only.set("layer_height", 0.2);
    Slic3r::remap_model_filament_slots(chained, std::map<int, int>{{3, 4}, {4, 6}});
    CHECK(chained.objects[0]->volumes.front()->config.extruder() == 5);
    CHECK(first_mix.extruder() == 5);
    CHECK(second_mix.extruder() == 7);
    CHECK(physical.extruder() == 2);
    CHECK(use_default.extruder() == 0);
    CHECK_FALSE(height_only.has("extruder"));
    // The chained model's paint follows its own single-step mapping: painted state 5 -> 7,
    // and nothing lands back on 5.
    CHECK(TriangleSelector::has_facets(chained.objects[0]->volumes.front()->mmu_segmentation_facets.get_data(),
                                       EnforcerBlockerType(7)));
    CHECK_FALSE(TriangleSelector::has_facets(chained.objects[0]->volumes.front()->mmu_segmentation_facets.get_data(),
                                             EnforcerBlockerType(5)));
}

// The slot ceiling (EnforcerBlockerType::ExtruderMax) is what the color-painting encoding can
// address, so a mixed filament that does not fit must be dropped and reported instead of being
// forced onto one of the receiver's physical filaments.
TEST_CASE("Published 3MF drops a mixed filament that does not fit the slot limit and reports it", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    bundle.filament_presets = { "My PLA" };
    // A receiver already at the format's slot ceiling.
    bundle.set_num_filaments(unsigned(EnforcerBlockerType::ExtruderMax), "#123456");
    const std::vector<std::string> receiver_colours =
        bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;

    PublishedMaterialEntry mix;
    mix.filament_type   = "PLA";
    mix.filament_vendor = "Generic";
    mix.slot            = int(EnforcerBlockerType::ExtruderMax) + 6; // beyond the ceiling
    mix.publish_color   = true;
    mix.color           = "#800080";
    mix.keys            = { "filament_is_mixed",       "filament_mixed_components",
                            "filament_mixed_sublayer_ratios", "filament_mixed_gradient",
                            "filament_mixed_gradient_range",  "filament_mixed_gradient_curve",
                            "filament_mixed_gradient_per_part" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { mix };
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // Nothing grew and no slot became a virtual mix.
    REQUIRE(bundle.filament_presets.size() == size_t(EnforcerBlockerType::ExtruderMax));
    for (size_t i = 0; i < bundle.filament_presets.size(); ++i)
        CHECK_FALSE(bundle.is_mixed_filament(i));
    // The receiver's colours were not touched.
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values == receiver_colours);
    // The mix was reported instead of being applied.
    REQUIRE(contains_key(pub.skipped_keys, "material:PLA (mixed filament definition: filament slot limit reached)"));
    CHECK(pub.material_replacements.empty());
}

// The publish dialog can only produce definitions whose components reference existing physical
// slots, so a payload whose components point at slots that do not exist (or at another mixed
// slot) or that carries fewer than two components is broken. The load reports it through the
// same channel as every other rejected input instead of shipping a mix the GUI integrity check
// would only flag later.
TEST_CASE("Published 3MF rejects a mixed filament definition with impossible components", "[Preset][Bundle][Published]")
{
    // A two-physical-plus-one-mix author file; the definition under test sits on slot 2.
    auto make_file_config = [](const std::string &components) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = {
            "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"
        };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#0000FF", "#800080" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PETG", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic" };
        config.opt<ConfigOptionBools>("filament_is_mixed")->values = { 0, 0, 1 };
        config.opt<ConfigOptionStrings>("filament_mixed_components")->values = { "", "", components };
        config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values = { "", "", "0.6,0.4" };
        return config;
    };

    PublishedMaterialEntry mix;
    mix.filament_type   = "PLA";
    mix.filament_vendor = "Generic";
    mix.filament_id     = "GFL99";
    mix.slot            = 2;
    mix.publish_color   = true;
    mix.color           = "#800080";
    mix.keys            = { "filament_is_mixed", "filament_mixed_components", "filament_mixed_sublayer_ratios" };

    for (const char *components : { "1,4", "1,3", "1" }) {
        // The claimed components: "1,4" names a slot past the final count, "1,3" names the mix
        // slot itself (1-based), "1" is not enough components to blend.
        INFO("components = " << components);
        PresetBundle bundle;
        Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
        pla.config.opt_string("filament_type", 0u) = "PLA";
        pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
        bundle.filament_presets = { "My PLA" };

        mix.keys = { "filament_is_mixed", "filament_mixed_components", "filament_mixed_sublayer_ratios" };
        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { mix };
        DynamicPrintConfig config = make_file_config(components);
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        // The definition was rejected, not applied: the grown slot is finalized as an empty
        // mixed placeholder instead of keeping the seeded preset and masquerading as a real
        // filament.
        REQUIRE(bundle.filament_presets.size() == 3);
        CHECK(bundle.is_mixed_filament(2));
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[2].empty());
        CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[2].empty());
        // Reported through the shared rejection channel.
        if (std::string(components) == "1")
            CHECK(contains_key(pub.skipped_keys, "material:GFL99 (mixed filament definition: needs at least two components)"));
        else
            CHECK(contains_key(pub.skipped_keys, "material:GFL99 (mixed filament definition: components reference missing slots)"));
        // The slot change was surfaced like the other slot adaptations.
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0].find("slot 2: mixed filament definition could not be imported") != std::string::npos);
        // The blended colour was not written into the (shared) slot preset either.
        CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values ==
              std::vector<std::string>{ "#123456" });
    }
}

// The reported scenario: an author publishes two mixed filaments whose components are
// full-published physical slots; the receiver is a smaller tool-changer, so some of those
// component slots become empty mixed placeholders. A mix whose component turned into a
// placeholder can never be valid (mixes cannot reference mixes): it is rejected, and its
// grown slot must be finalized as an empty mixed placeholder too - not keep the seeded
// preset and masquerade as a real filament carrying the mix identity.
TEST_CASE("Published 3MF finalizes a mixed filament rejected over a placeholder component as an empty placeholder", "[Preset][Bundle][Published]")
{
    // An author project: six physical slots plus two tail mixes, the second referencing the
    // sixth physical slot (H2C-style: slot 7 = 1+2, slot 8 = 2+6).
    auto make_file_config = [] {
        DynamicPrintConfig config                                              = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values            = std::vector<double>(8, 1.75);
        config.opt<ConfigOptionInts>("filament_self_index")->values            = { 1, 2, 3, 4, 5, 6, 7, 8 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values   = std::vector<std::string>(8, "Direct Drive Standard");
        config.opt<ConfigOptionStrings>("filament_colour")->values             = { "#FF0000", "#00FF00", "#0000FF", "#FFFF00",
                                                                                   "#FF00FF", "#00FFFF", "#800080", "#804000" };
        config.opt<ConfigOptionStrings>("filament_type")->values.assign(8, "PLA");
        config.opt<ConfigOptionStrings>("filament_vendor")->values.assign(8, "Generic");
        config.opt<ConfigOptionBools>("filament_is_mixed")->values             = { 0, 0, 0, 0, 0, 0, 1, 1 };
        config.opt<ConfigOptionStrings>("filament_mixed_components")->values   = { "", "", "", "", "", "", "1,2", "2,6" };
        config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values = { "", "", "", "", "", "", "0.6,0.4", "0.5,0.5" };
        // The export always serializes all seven masked mixed arrays, not just the ones in
        // use; the unused gradient arrays ride along as defaults.
        config.opt<ConfigOptionBools>("filament_mixed_gradient")->values       = { 0, 0, 0, 0, 0, 0, 0, 0 };
        config.opt<ConfigOptionStrings>("filament_mixed_gradient_range")->values.assign(8, "");
        config.opt<ConfigOptionStrings>("filament_mixed_gradient_curve")->values.assign(8, "");
        config.opt<ConfigOptionBools>("filament_mixed_gradient_per_part")->values = { 0, 0, 0, 0, 0, 0, 0, 0 };
        return config;
    };
    // A non-SEMM receiver with four nozzles and four slots (tool-changer style).
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    bundle.filament_presets.assign(4, "My PLA");
    bundle.set_num_filaments(4, "#123456");
    auto &printer_config = bundle.printers.get_edited_preset().config;
    printer_config.opt<ConfigOptionBool>("single_extruder_multi_material", true)->value = false;
    printer_config.opt<ConfigOptionFloats>("nozzle_diameter", true)->values.assign(4, 0.4);

    auto make_full_entry = [](int slot) {
        PublishedMaterialEntry entry;
        entry.slot            = slot;
        entry.filament_type   = "PLA";
        entry.filament_vendor = "Generic";
        entry.full            = true;
        entry.full_keys       = { "filament_retraction_length" };
        return entry;
    };
    auto make_mix_entry = [](int slot, const char *color) {
        PublishedMaterialEntry entry;
        entry.slot            = slot;
        entry.filament_type   = "PLA";
        entry.filament_vendor = "Generic";
        entry.publish_color   = true;
        entry.color           = color;
        entry.keys            = { "filament_is_mixed",       "filament_mixed_components",
                                  "filament_mixed_sublayer_ratios", "filament_mixed_gradient",
                                  "filament_mixed_gradient_range",  "filament_mixed_gradient_curve",
                                  "filament_mixed_gradient_per_part" };
        return entry;
    };

    // The dialog's emit order: the full-published physical slots (1, 2, 5, 6) and both mixes.
    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { make_full_entry(0), make_full_entry(1), make_full_entry(4), make_full_entry(5),
                          make_mix_entry(6, "#800080"), make_mix_entry(7, "#804000") };
    DynamicPrintConfig config = make_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The receiver grew to the author's slot count, all virtual territory at the tail.
    REQUIRE(bundle.filament_presets.size() == 8);
    const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
    REQUIRE(is_mixed.size() == 8);
    // Slots 0-3 stayed physical; authored slots 5 and 6 (0-based 4 and 5) became capacity
    // placeholders.
    for (size_t i = 0; i < 4; ++i)
        CHECK_FALSE(is_mixed[i]);
    CHECK(is_mixed[4]);
    CHECK(is_mixed[5]);
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[4].empty());
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[5].empty());
    // The first mix applied onto its uncontended tail slot.
    CHECK(is_mixed[6]);
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[6] == "1,2");
    // The second mix was rejected - its second component (authored slot 6) turned into a
    // placeholder - and its slot was finalized as an empty mixed placeholder instead of
    // keeping the seeded preset as a phantom real filament.
    CHECK(is_mixed[7]);
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[7].empty());
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[7].empty());
    REQUIRE(pub.skipped_keys.size() == 1);
    CHECK(pub.skipped_keys[0] == "material:PLA (mixed filament definition: components reference missing slots)");
    // Two Full Publish detach lines (slots 0-1), two capacity placeholder lines (slots 4-5),
    // and the rejected mix's finalization line (slot 7).
    REQUIRE(pub.material_replacements.size() == 5);
    CHECK(std::any_of(pub.material_replacements.begin(), pub.material_replacements.end(),
                      [](const std::string &line) {
                          return line.find("slot 7: mixed filament definition could not be imported") != std::string::npos;
                      }));
}

// The receiver must not overflow its physical capacity when it grows slots to reach a published
// mixed definition: an unpublished mixed slot that lands as a gap past the nozzle count becomes
// an empty mixed placeholder, not a physical filament. An author with six physical slots (0-5)
// and two tail mixes (slots 6 and 7) publishes only 0-5 and 7; the receiver has four nozzles.
// Slots 4 and 5 become surplus placeholders, slot 7 keeps its authored mix position, and the
// unpublished gap slot 6 is finalized as a virtual placeholder - never a fifth physical slot.
TEST_CASE("Published 3MF turns an unpublished gap slot past the printer's capacity into an empty mixed placeholder", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    bundle.filament_presets.assign(4, "My PLA");
    bundle.set_num_filaments(4, "#123456");
    auto &printer_config                                    = bundle.printers.get_edited_preset().config;
    printer_config.opt<ConfigOptionBool>("single_extruder_multi_material", true)->value = false;
    printer_config.opt<ConfigOptionFloats>("nozzle_diameter", true)->values.assign(4, 0.4);

    // 8 authored slots: 0-5 physical, 6 unpublished mixed, 7 published mixed. The payload masks
    // the unpublished slot's mixed flag (filter_published_config), so slot 6 reads as physical.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionFloats>("filament_diameter")->values = std::vector<double>(8, 1.75);
    config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3, 4, 5, 6, 7, 8 };
    config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = std::vector<std::string>(8, "Direct Drive Standard");
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00", "#0000FF", "#FFFF00",
                                                                   "#FF00FF", "#00FFFF", "#800080", "#804000" };
    config.opt<ConfigOptionStrings>("filament_type")->values.assign(8, "PLA");
    config.opt<ConfigOptionStrings>("filament_vendor")->values.assign(8, "Generic");
    config.opt<ConfigOptionBools>("filament_is_mixed")->values             = { 0, 0, 0, 0, 0, 0, 0, 1 };
    config.opt<ConfigOptionStrings>("filament_mixed_components")->values   = { "", "", "", "", "", "", "", "1,2" };
    config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values = { "", "", "", "", "", "", "", "0.5,0.5" };
    config.opt<ConfigOptionBools>("filament_mixed_gradient")->values       = std::vector<unsigned char>(8, 0);
    config.opt<ConfigOptionStrings>("filament_mixed_gradient_range")->values.assign(8, "");
    config.opt<ConfigOptionStrings>("filament_mixed_gradient_curve")->values.assign(8, "");
    config.opt<ConfigOptionBools>("filament_mixed_gradient_per_part")->values = std::vector<unsigned char>(8, 0);

    auto make_full_entry = [](int slot) {
        PublishedMaterialEntry entry;
        entry.slot          = slot;
        entry.filament_type = "PLA";
        entry.full          = true;
        entry.full_keys     = { "filament_retraction_length" };
        return entry;
    };
    auto make_mix_entry = [](int slot, const char *color) {
        PublishedMaterialEntry entry;
        entry.slot            = slot;
        entry.filament_type   = "PLA";
        entry.publish_color   = true;
        entry.color           = color;
        entry.keys            = { "filament_is_mixed",       "filament_mixed_components",
                                  "filament_mixed_sublayer_ratios", "filament_mixed_gradient",
                                  "filament_mixed_gradient_range",  "filament_mixed_gradient_curve",
                                  "filament_mixed_gradient_per_part" };
        return entry;
    };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { make_full_entry(0), make_full_entry(1), make_full_entry(2), make_full_entry(3),
                          make_full_entry(4), make_full_entry(5), make_mix_entry(7, "#804000") };
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    REQUIRE(bundle.filament_presets.size() == 8);
    const auto &is_mixed = bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values;
    REQUIRE(is_mixed.size() == 8);
    // Slots 0-3 stay physical; 4 and 5 are surplus placeholders; 6 is the unpublished gap; 7 is
    // the published mix. All four tail slots are virtual.
    for (size_t i = 0; i < 4; ++i)
        CHECK_FALSE(is_mixed[i]);
    CHECK(is_mixed[4]);
    CHECK(is_mixed[5]);
    CHECK(is_mixed[6]);
    CHECK(is_mixed[7]);
    // Surplus physical slots (4,5) and the unpublished gap (6) carry no definition; the
    // published mix on slot 7 keeps its own.
    const auto &components = bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values;
    REQUIRE(components.size() == 8);
    CHECK(components[4].empty());
    CHECK(components[5].empty());
    CHECK(components[6].empty());
    CHECK(components[7] == "1,2");
    // Exactly four physical slots remain (never a fifth past the nozzle count).
    size_t physical_count = 0;
    for (bool mixed : is_mixed)
        if (!mixed)
            ++physical_count;
    CHECK(physical_count == 4);
    // The unpublished gap's conversion is surfaced through the post-import notice.
    bool gap_reported = false;
    for (const std::string &message : pub.material_replacements)
        if (message.find("slot 6: unassigned mixed filament") != std::string::npos)
            gap_reported = true;
    CHECK(gap_reported);
    CHECK(pub.skipped_keys.empty());
}

// The relocation shifts cells inside the file's per-slot mixed arrays; a payload too short to
// actually carry the definition degrades to empty cells, which the definition validation then
// reports - an empty mix must not ship as a virtual slot.
TEST_CASE("Published 3MF reports a relocated mixed filament whose payload cells are missing", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    bundle.filament_presets = { "My PLA", "My PLA", "My PLA", "My PLA", "My PLA" };
    bundle.set_num_filaments(5, "#123456");
    const std::vector<std::string> receiver_colours =
        bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;

    PublishedMaterialEntry mix;
    mix.filament_type   = "PLA";
    mix.filament_vendor = "Generic";
    mix.filament_id     = "GFL99";
    mix.slot            = 3; // authored slot 3; the receiver's five real slots occupy 0-4
    mix.publish_color   = true;
    mix.color           = "#800080";
    mix.keys            = { "filament_is_mixed",       "filament_mixed_components",
                            "filament_mixed_sublayer_ratios", "filament_mixed_gradient",
                            "filament_mixed_gradient_range",  "filament_mixed_gradient_curve",
                            "filament_mixed_gradient_per_part" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { mix };
    // The file's mixed arrays only cover its single physical slot: the definition data for
    // slot 3 does not exist in the payload.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75 };
    config.opt<ConfigOptionInts>("filament_self_index")->values = { 1 };
    config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard" };
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
    config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA" };
    config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic" };
    config.opt<ConfigOptionBools>("filament_is_mixed")->values = { 0 };
    config.opt<ConfigOptionStrings>("filament_mixed_components")->values = { "" };
    config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values = { "" };
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The mix was relocated past the physical territory...
    REQUIRE(pub.mixed_slot_relocations.size() == 1);
    CHECK(pub.mixed_slot_relocations.at(3) == 5);
    REQUIRE(pub.material_replacements.size() == 2);
    CHECK(pub.material_replacements[0].find("slot 3 -> slot 5") != std::string::npos);
    // ...and the receiver grew to hold the destination slot, but the definition itself was
    // rejected: the relocated cells degraded to empty defaults, the slot was finalized as an
    // empty mixed placeholder (not a real filament), and both facts were reported.
    REQUIRE(bundle.filament_presets.size() == 6);
    CHECK(bundle.is_mixed_filament(5));
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[5].empty());
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[5].empty());
    CHECK(contains_key(pub.skipped_keys, "material:GFL99 (mixed filament definition: needs at least two components)"));
    CHECK(pub.material_replacements[1].find("slot 5: mixed filament definition could not be imported") != std::string::npos);
    // The five real slots kept their colours.
    CHECK(std::equal(receiver_colours.begin(), receiver_colours.end(),
                     bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values.begin()));
}

// A grown published slot always repeats the receiver's last preset; it can only move to the
// published material's identity when a replacement is warranted (an aliased slot that would
// otherwise leak keys, or a type mismatch). The tier priority candidate_score uses is locked
// here: exact preset name > bare name > exact setting_id > exact filament_id > vendor+type,
// with the lower tiers reported as a substitute.
TEST_CASE("Published 3MF re-points an aliased grown slot's material by identity tiers", "[Preset][Bundle][Published]")
{
    auto make_file_config = [] {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75, 1.75 };
        config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3, 4 };
        config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = {
            "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"
        };
        config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00", "#0000FF", "#FFFF00" };
        config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PLA", "PLA", "PLA" };
        config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic", "Generic" };
        config.opt<ConfigOptionStrings>("filament_ids")->values = { "GFL99", "GFL99", "GFL99", "GFL99" };
        return config;
    };

    PublishedMaterialEntry entry;
    entry.slot          = 2;
    entry.filament_type = "PLA";

    SECTION("an exact preset name outranks the bare-name form")
    {
        PresetBundle bundle;
        Preset &mine  = add_inmemory_preset(bundle.filaments, "My PLA");
        mine.config.opt_string("filament_type", 0u) = "PLA";
        Preset &bare  = add_inmemory_preset(bundle.filaments, "Authored PLA");
        bare.config.opt_string("filament_type", 0u) = "PLA";
        Preset &exact = add_inmemory_preset(bundle.filaments, "Authored PLA @Vendor");
        exact.config.opt_string("filament_type", 0u) = "PLA";
        bundle.filament_presets = { "My PLA" };

        entry.preset_name = "Authored PLA @Vendor";
        entry.keys        = { "filament_retraction_length" };
        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        CHECK(bundle.filament_presets[1] == "My PLA");
        // The aliased grown slot is re-pointed at the exact-name preset; the bare-name and the
        // receiver's own preset lose.
        CHECK(bundle.filament_presets[2] == "Authored PLA @Vendor");
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 2: My PLA -> Authored PLA @Vendor");
    }

    SECTION("a bare name outranks an exact setting_id")
    {
        PresetBundle bundle;
        Preset &mine = add_inmemory_preset(bundle.filaments, "My PLA");
        mine.config.opt_string("filament_type", 0u) = "PLA";
        Preset &bare = add_inmemory_preset(bundle.filaments, "Authored PLA");
        bare.config.opt_string("filament_type", 0u) = "PLA";
        Preset &sid  = add_inmemory_preset(bundle.filaments, "Bbb PLA");
        sid.config.opt_string("filament_type", 0u) = "PLA";
        sid.setting_id = "SID123";
        bundle.filament_presets = { "My PLA" };

        entry.preset_name = "Authored PLA @Vendor"; // no library preset carries this name
        entry.setting_id  = "SID123";
        entry.keys        = { "filament_retraction_length" };
        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        CHECK(bundle.filament_presets[1] == "My PLA");
        CHECK(bundle.filament_presets[2] == "Authored PLA");
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 2: My PLA -> Authored PLA");
    }

    SECTION("an exact setting_id outranks an exact filament_id")
    {
        PresetBundle bundle;
        Preset &mine = add_inmemory_preset(bundle.filaments, "My PLA");
        mine.config.opt_string("filament_type", 0u) = "PLA";
        Preset &sid  = add_inmemory_preset(bundle.filaments, "Bbb PLA");
        sid.config.opt_string("filament_type", 0u) = "PLA";
        sid.setting_id = "SID123";
        Preset &fid  = add_inmemory_preset(bundle.filaments, "Ccc PLA");
        fid.config.opt_string("filament_type", 0u) = "PLA";
        fid.filament_id = "GFA00";
        bundle.filament_presets = { "My PLA" };

        entry.preset_name = "Authored PLA @Vendor"; // no library preset carries this name
        entry.setting_id  = "SID123";
        entry.filament_id = "GFA00";
        entry.keys        = { "filament_retraction_length" };
        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        CHECK(bundle.filament_presets[1] == "My PLA");
        CHECK(bundle.filament_presets[2] == "Bbb PLA");
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 2: My PLA -> Bbb PLA");
    }

    SECTION("a vendor+type match is reported as a substitute")
    {
        PresetBundle bundle;
        Preset &mine  = add_inmemory_preset(bundle.filaments, "My PETG");
        mine.config.opt_string("filament_type", 0u) = "PETG";
        Preset &exact_vendor = add_inmemory_preset(bundle.filaments, "Aaa PLA");
        exact_vendor.config.opt_string("filament_type", 0u) = "PLA";
        exact_vendor.config.opt_string("filament_vendor", 0u) = "Generic";
        Preset &other_vendor = add_inmemory_preset(bundle.filaments, "Zzz PLA");
        other_vendor.config.opt_string("filament_type", 0u) = "PLA";
        other_vendor.config.opt_string("filament_vendor", 0u) = "Other";
        bundle.filament_presets = { "My PETG" };

        entry.filament_vendor = "Generic"; // no name or id identity: the family tiers decide
        entry.publish_type    = true;
        entry.publish_type_value = "PLA"; // the grown slot seeds "My PETG" -> the gate reads a mismatch
        PublishedConfig pub;
        pub.published     = true;
        pub.material_keys = { entry };
        DynamicPrintConfig config = make_file_config();
        Preset::normalize(config);
        bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

        REQUIRE(bundle.filament_presets.size() == 3);
        CHECK(bundle.filament_presets[1] == "My PETG");
        // The same-vendor PLA outranks the type-only candidate...
        CHECK(bundle.filament_presets[2] == "Aaa PLA");
        // ...and since it is not an exact material match, the load says so.
        REQUIRE(pub.material_replacements.size() == 1);
        CHECK(pub.material_replacements[0] == "slot 2: My PETG -> Aaa PLA (substitute)");
    }
}

// Structural keys (identity links like filament_ids / inherits / printer_settings_id) are
// never applied onto the receiver and never reported: a hand-crafted file listing them must
// not trigger the "could not be applied" warning, while unknown keys still do.
TEST_CASE("Published 3MF silently ignores structural keys in published_keys", "[Preset][Bundle][Published]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
    config.opt_float("layer_height") = 0.28;
    Preset::normalize(config);

    PresetBundle bundle;
    bundle.prints.get_edited_preset().config.opt_float("layer_height") = 0.1;
    const std::vector<std::string> ids_before =
        bundle.filaments.get_edited_preset().config.opt<ConfigOptionStrings>("filament_settings_id")->values;

    PublishedConfig pub;
    pub.published      = true;
    pub.published_keys = { "filament_ids", "inherits", "printer_settings_id", "layer_height", "not_a_setting" };
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The real setting applied...
    CHECK_THAT(bundle.prints.get_edited_preset().config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.28, 1e-6));
    CHECK_FALSE(contains_key(pub.skipped_keys, "layer_height"));
    // ...the structural keys were neither applied nor reported...
    CHECK_FALSE(contains_key(pub.skipped_keys, "filament_ids"));
    CHECK_FALSE(contains_key(pub.skipped_keys, "inherits"));
    CHECK_FALSE(contains_key(pub.skipped_keys, "printer_settings_id"));
    CHECK(bundle.filaments.get_edited_preset().config.opt<ConfigOptionStrings>("filament_settings_id")->values == ids_before);
    // ...while an unknown key still reports.
    CHECK(contains_key(pub.skipped_keys, "not_a_setting"));
}

// A whole-vector key requires the receiver's vector to have the same number of elements as the
// author's: pasting a 3-extruder list into a 2-extruder machine would overwrite the wrong
// elements, so the key is reported as skipped and the receiver keeps its own values.
TEST_CASE("Published 3MF skips a whole-vector key whose size does not match the receiver", "[Preset][Bundle][Published]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000" };
    config.opt_float("layer_height") = 0.28;
    // Author's wiping matrix sized for three extruders.
    config.set_key_value("wiping_volumes_extruders", new ConfigOptionFloats({ 10., 20., 30. }));
    Preset::normalize(config);

    PresetBundle bundle;
    // Receiver sized for two extruders.
    bundle.prints.get_edited_preset().config.set_key_value("wiping_volumes_extruders", new ConfigOptionFloats({ 40., 50. }));
    bundle.prints.get_edited_preset().config.opt_float("layer_height") = 0.1;

    PublishedConfig pub;
    pub.published      = true;
    pub.published_keys = { "wiping_volumes_extruders", "layer_height" };
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    check_double_vector(bundle.prints.get_edited_preset().config.opt<ConfigOptionFloats>("wiping_volumes_extruders")->values,
                        { 40., 50. });
    CHECK(contains_key(pub.skipped_keys, "wiping_volumes_extruders"));
    // The matching scalar key still applied.
    CHECK_FALSE(contains_key(pub.skipped_keys, "layer_height"));
    CHECK_THAT(bundle.prints.get_edited_preset().config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.28, 1e-6));
}

// The uniquify chain continues past the first suffix: with both "X" and "X (Published)" already
// present, the next imported copy of "X" lands as "X (Published 2)" and leaves the others alone.
TEST_CASE("Published 3MF uniquifies a second imported full material as (Published 2)", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
    petg.config.opt_string("filament_type", 0u) = "PETG";
    petg.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.6 };
    Preset &bare = add_inmemory_preset(bundle.filaments, "Generic PLA");
    bare.config.opt_string("filament_type", 0u) = "PLA";
    bare.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    Preset &pub1 = add_inmemory_preset(bundle.filaments, "Generic PLA (Published)");
    pub1.config.opt_string("filament_type", 0u) = "PLA";
    pub1.config.opt<ConfigOptionFloatsNullable>("filament_retraction_length", true)->values = { 0.5 };
    bundle.filament_presets = { "My PETG" };

    PublishedMaterialEntry entry;
    entry.slot               = 0;
    entry.full               = true;
    entry.publish_type       = true;
    entry.publish_type_value = "PLA";
    entry.preset_name        = "Generic PLA @Qidi Q2 0.4 nozzle";
    entry.full_keys          = { "filament_retraction_length" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { entry };
    DynamicPrintConfig config = published_pla_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    CHECK(bundle.filament_presets[0] == "Generic PLA (Published 2)");
    check_double_vector(bundle.filaments.find_preset("Generic PLA (Published 2)", false, true)
                            ->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values,
                        { 0.9 });
    check_double_vector(bundle.filaments.find_preset("Generic PLA", false, true)
                            ->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values,
                        { 0.5 });
    check_double_vector(bundle.filaments.find_preset("Generic PLA (Published)", false, true)
                            ->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values,
                        { 0.5 });
    REQUIRE(pub.material_replacements.size() == 1);
    CHECK(pub.material_replacements[0] == "slot 0: My PETG -> Generic PLA (Published 2)");
    CHECK(pub.skipped_keys.empty());
}

// A mixed filament's blended colour is a swatch for the project's colour strip only: it must
// never be written into the slot's (possibly shared) preset config, or every slot referencing
// that preset would turn into the blend colour.
TEST_CASE("Published 3MF never writes a mixed filament's blended colour into the slot's preset", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#123456" };
    Preset &petg = add_inmemory_preset(bundle.filaments, "My PETG");
    petg.config.opt_string("filament_type", 0u) = "PETG";
    bundle.filament_presets = { "My PLA", "My PLA", "My PLA" };
    bundle.set_num_filaments(3);
    bundle.project_config.opt<ConfigOptionBools>("filament_is_mixed")->values[2]                = 1;
    bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[2]      = "1,1";
    bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[2] = "0.5,0.5";

    PublishedMaterialEntry mix;
    mix.filament_type   = "PLA";
    mix.filament_vendor = "Generic";
    mix.filament_id     = "GFL99";
    mix.slot            = 2;
    mix.publish_color   = true;
    mix.color           = "#800080";
    mix.keys            = { "filament_is_mixed",       "filament_mixed_components",
                            "filament_mixed_sublayer_ratios", "filament_mixed_gradient",
                            "filament_mixed_gradient_range",  "filament_mixed_gradient_curve",
                            "filament_mixed_gradient_per_part" };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { mix };
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75, 1.75 };
    config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 2, 3 };
    config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = {
        "Direct Drive Standard", "Direct Drive Standard", "Direct Drive Standard"
    };
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#0000FF", "#800080" };
    config.opt<ConfigOptionStrings>("filament_type")->values = { "PLA", "PETG", "PLA" };
    config.opt<ConfigOptionStrings>("filament_vendor")->values = { "Generic", "Generic", "Generic" };
    config.opt<ConfigOptionBools>("filament_is_mixed")->values = { 0, 0, 1 };
    config.opt<ConfigOptionStrings>("filament_mixed_components")->values = { "", "", "1,2" };
    config.opt<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values = { "", "", "0.6,0.4" };
    config.opt<ConfigOptionBools>("filament_mixed_gradient")->values = { 0, 0, 1 };
    config.opt<ConfigOptionStrings>("filament_mixed_gradient_range")->values = { "", "", "0.9,0.1" };
    config.opt<ConfigOptionStrings>("filament_mixed_gradient_curve")->values = { "", "", "0,0.1|1,0.9" };
    config.opt<ConfigOptionBools>("filament_mixed_gradient_per_part")->values = { 0, 0, 1 };
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The definition applied like-for-like onto the virtual slot...
    CHECK(bundle.filament_presets.size() == 3);
    CHECK(bundle.is_mixed_filament(2));
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_mixed_components")->values[2] == "1,2");
    // ...the blend colour landed in the project strip only...
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[2] == "#800080");
    // ...and the shared preset kept its own colour: slots 0 and 1 render unchanged.
    CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values ==
          std::vector<std::string>{ "#123456" });
    CHECK(bundle.filament_presets[0] == "My PLA");
    CHECK(bundle.filament_presets[1] == "My PLA");
    CHECK(pub.skipped_keys.empty());
    CHECK(pub.material_replacements.empty());
}

// Duplicate entries for the same authored slot only occur in hand-crafted files (the dialog
// emits one entry per slot); the load's contract under that input is deterministic last-wins,
// not corruption.
TEST_CASE("Published 3MF applies duplicate entries for one slot last-wins", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    Preset &pla = add_inmemory_preset(bundle.filaments, "My PLA");
    pla.config.opt_string("filament_type", 0u) = "PLA";
    pla.config.opt<ConfigOptionStrings>("filament_colour", true)->values = { "#000000" };
    bundle.filament_presets = { "My PLA" };

    auto make_entry = [](const char *color) {
        PublishedMaterialEntry entry;
        entry.slot          = 0;
        entry.publish_color = true;
        entry.color         = color;
        entry.keys          = { "filament_retraction_length" };
        return entry;
    };

    PublishedConfig pub;
    pub.published     = true;
    pub.material_keys = { make_entry("#AA0000"), make_entry("#BB0000") };
    DynamicPrintConfig config = published_pla_file_config();
    Preset::normalize(config);
    bundle.load_config_model("test.3mf", std::move(config), Semver(), &pub);

    // The second entry won both the project strip and the slot's preset.
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values[0] == "#BB0000");
    CHECK(bundle.filaments.find_preset("My PLA", false, true)->config.opt<ConfigOptionStrings>("filament_colour")->values ==
          std::vector<std::string>{ "#BB0000" });
    check_double_vector(bundle.filaments.find_preset("My PLA", false, true)
                            ->config.opt<ConfigOptionFloatsNullable>("filament_retraction_length")->values,
                        { 0.9 });
    CHECK(pub.skipped_keys.empty());
    CHECK(pub.material_replacements.empty());
}

// normalize_filament_type maps "PLA High Speed" onto the canonical family "PLA" (a space-
// separated modifier is dropped) but leaves dash-separated composite types like "PA-CF" intact,
// and passes through unknown types and the empty string unchanged.
TEST_CASE("normalize_filament_type strips a space modifier but keeps dash types", "[Preset][Bundle][Published]")
{
    CHECK(normalize_filament_type("PLA High Speed") == "PLA");
    CHECK(normalize_filament_type("PA-CF") == "PA-CF");
    CHECK(normalize_filament_type("PETG-CF") == "PETG-CF");
    CHECK(normalize_filament_type("PLA") == "PLA");
    CHECK(normalize_filament_type("ABC") == "ABC");
    CHECK(normalize_filament_type("") == "");
}

// collect_dirty_settings_keys feeds the Publish dialog's pre-check: it must be the set union of
// the dirty options across the edited print, printer and filament presets.
TEST_CASE("collect_dirty_settings_keys unions the dirty settings from all three presets", "[Preset][Bundle][Published]")
{
    PresetBundle bundle;
    // The edited preset is initialised as a copy of the selected (default) preset, so a single
    // edit makes exactly that option dirty. deep_diff reports scalar keys by name but per-element
    // vector keys as "key#<index>", so a vector edit surfaces as "key#0".
    bundle.prints.get_edited_preset().config.opt_float("layer_height") = 0.28;
    bundle.filaments.get_edited_preset().config.opt<ConfigOptionStrings>("filament_type", true)->values = { "ABS" };
    bundle.printers.get_edited_preset().config.opt<ConfigOptionFloats>("nozzle_diameter", true)->values = { 0.6 };

    const std::vector<std::string> dirty = collect_dirty_settings_keys(bundle);
    for (const char *key : { "layer_height", "filament_type#0", "nozzle_diameter#0" })
        CHECK(contains_key(dirty, key));
}

// The publish denylist and the mixed-key list are single sources of truth for the import path:
// lock their members so a silent edit to either cannot drift away from the contract the import
// and export masks rely on.
TEST_CASE("Published 3MF denylist and mixed-key sets match the import/export contract", "[Preset][Bundle][Published]")
{
    const std::set<std::string>& structural = publish_structural_keys();
    // Structural / inheritance keys must never be applied onto a receiver's presets.
    for (const char *key : { "printer_settings_id", "filament_settings_id", "print_settings_id",
                             "compatible_printers", "compatible_prints", "compatible_printers_condition",
                             "compatible_prints_condition", "default_filament_profile", "default_print_profile",
                             "inherits", "extruder_count", "printer_model", "filament_ids" })
        CHECK(structural.count(key) == 1);
    // ...but a per-slot publishable material key is not structural.
    CHECK(structural.count("filament_retraction_length") == 0);
    CHECK(structural.count("filament_colour") == 0);

    const std::set<std::string>& mixed = publish_mixed_keys();
    CHECK(mixed == std::set<std::string>{
        "filament_is_mixed", "filament_mixed_components", "filament_mixed_sublayer_ratios",
        "filament_mixed_gradient", "filament_mixed_gradient_range", "filament_mixed_gradient_curve",
        "filament_mixed_gradient_per_part" });
    // Mixed keys are project-level arrays, not material-preset keys, so none is structural.
    for (const std::string &key : mixed)
        CHECK(structural.count(key) == 0);
}

namespace {

// data_dir() is a process-wide global that import_presets extracts into; scope it to the test.
struct ScopedDataDir
{
    std::string previous = data_dir();
    explicit ScopedDataDir(const fs::path &dir) { set_data_dir(dir.string()); }
    ~ScopedDataDir() { set_data_dir(previous); }
};

// resources_dir() is process-wide too; system preset lookups scan its profiles directory.
struct ScopedResourcesDir
{
    std::string previous = resources_dir();
    explicit ScopedResourcesDir(const fs::path &dir) { set_resources_dir(dir.string()); }
    ~ScopedResourcesDir() { set_resources_dir(previous); }
};

// An "Acme" vendor under root whose "Acme Printer", formerly "Acme Classic", inherits
// extruder_clearance_dist_to_rod from an abstract base, with the printer in a nested sub_path so the
// name cannot be derived from the file.
void write_acme_printer_vendor(const fs::path &root, double dist_to_rod)
{
    const fs::path machine_dir = root / "Acme" / "machine";
    fs::create_directories(machine_dir / "nested");
    std::ofstream((root / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme",)"
        << R"("machine_model_list":[{"name":"Acme One","sub_path":"machine/model.json"}],"machine_list":[)"
        << R"({"name":"fdm_acme_common","sub_path":"machine/base.json"},)"
        << R"({"name":"Acme Printer","sub_path":"machine/nested/printer.json"}]})";
    std::ofstream((machine_dir / "model.json").string())
        << R"({"type":"machine_model","name":"Acme One","nozzle_diameter":"0.4"})";
    std::ofstream((machine_dir / "base.json").string())
        << R"({"type":"machine","name":"fdm_acme_common","from":"system","instantiation":"false",)"
        << R"("extruder_clearance_dist_to_rod":")" << dist_to_rod << R"("})";
    std::ofstream((machine_dir / "nested" / "printer.json").string())
        << R"({"type":"machine","name":"Acme Printer","renamed_from":"Acme Classic","from":"system","instantiation":"true",)"
        << R"("inherits":"fdm_acme_common","printer_model":"Acme One","printer_variant":"0.4"})";
}

std::string read_file(const fs::path &file)
{
    std::ifstream in(file.string(), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void write_zip(const fs::path &zip_file, const std::vector<std::pair<std::string, std::string>> &entries)
{
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    REQUIRE(open_zip_writer(&zip, zip_file.string()));
    for (const auto &[name, content] : entries)
        REQUIRE(mz_zip_writer_add_mem(&zip, name.c_str(), content.data(), content.size(), MZ_DEFAULT_COMPRESSION));
    REQUIRE(mz_zip_writer_finalize_archive(&zip));
    REQUIRE(close_zip_writer(&zip));
}

bool any_filename_contains(const fs::path &root, const std::string &needle)
{
    for (fs::recursive_directory_iterator it(root), end; it != end; ++it)
        if (it->path().filename().string().find(needle) != std::string::npos)
            return true;
    return false;
}

} // namespace

TEST_CASE("Config import confines zip entries, preset names and bundle ids to the preset directory", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir temp_dir;
    const fs::path     data_root = temp_dir.path() / "datadir";
    const fs::path     src_dir   = temp_dir.path() / "src";
    fs::create_directories(src_dir);
    ScopedDataDir scoped_data_dir(data_root);

    PresetBundle bundle;
    AppConfig    app_config;
    const auto   confirm = [](std::string const &) { return 1; };
    const auto   import  = [&](const fs::path &file) {
        std::vector<std::string> files{file.string()};
        bundle.import_presets(files, confirm, ForwardCompatibilitySubstitutionRule::Disable, app_config);
        return files;
    };

    const fs::path good_file = src_dir / "Good.json";
    write_print_preset(bundle.prints.default_preset().config, good_file, "Good");
    const std::string good_json = read_file(good_file);

    // Four levels up from where import_presets writes (<datadir>/user/default/temp) is temp_dir
    // itself, so anything that escapes lands where the scan below can see it.
    const std::string up     = "../../../../";
    const std::string up_win = "..\\..\\..\\..\\";

    SECTION("zip entry names with either separator are reduced to a basename") {
        const fs::path zip = src_dir / "bundle.zip";
        write_zip(zip, {{up + "zip-escape.json", "{}"}, {up_win + "zip-escape.json", "{}"}, {"presets/Good.json", good_json}});
        import(zip);
        CHECK(bundle.prints.find_preset("Good") != nullptr);
        CHECK_FALSE(any_filename_contains(temp_dir.path(), "zip-escape"));
    }

    SECTION("a preset name that walks out of the preset directory is rejected") {
        for (const std::string &name : {up + "name-escape", up_win + "name-escape"}) {
            const fs::path file = src_dir / "escape.json";
            write_print_preset(bundle.prints.default_preset().config, file, name);
            CHECK(import(file).empty());
            CHECK_FALSE(any_filename_contains(temp_dir.path(), "name-escape"));
        }
    }

    SECTION("a bundle id that walks out of the bundle directory is rejected") {
        const fs::path zip = src_dir / "bundle.zip";
        write_zip(zip, {{BUNDLE_STRUCTURE_JSON_NAME, "{\"id\": \"" + up + "bundle-escape\"}"}, {"Good.json", good_json}});
        CHECK(import(zip).empty());
        CHECK_FALSE(any_filename_contains(temp_dir.path(), "bundle-escape"));
    }
}

namespace {
void change_json_value(const fs::path& path, const std::string& key, const std::string& value)
{
    nlohmann::json document;
    {
        std::ifstream input(path.string());
        input >> document;
    }
    document[key] = value;
    std::ofstream(path.string()) << document.dump(2);
}
} // namespace

TEST_CASE("Shrinking an edited vector survives local reload", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    DynamicPrintConfig config(f.bundle.printers.get_selected_preset().config);
    config.option<ConfigOptionFloats>("nozzle_diameter")->values = {0.4, 0.4};
    write_preset_with_inherits(config, f.directory / PRESET_PRINTER_NAME / "Printer.json", "Printer", "");
    REQUIRE(f.bundle.reload_local_bundle("", f.id, &f.error));
    f.bundle.printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter")->values = {0.4};
    f.bundle.printers.update_dirty();
    REQUIRE(f.bundle.printers.current_is_dirty());
    REQUIRE(f.bundle.reload_local_bundle("", f.id, &f.error));
    CHECK(f.bundle.printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter")->values.size() == 1);
    CHECK(f.bundle.printers.current_is_dirty());
}

TEST_CASE("Removing a selected printer preserves external dirty process edits", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    DynamicPrintConfig printer_config(f.bundle.printers.get_selected_preset().config);
    printer_config.option<ConfigOptionFloats>("nozzle_diameter")->values = {0.6};
    write_preset_with_inherits(printer_config, f.directory / PRESET_PRINTER_NAME / "Printer.json", "Printer", "");
    REQUIRE(f.bundle.reload_local_bundle("", f.id, &f.error));
    Preset& external = add_inmemory_preset(f.bundle.prints, "External Process");
    external.config.set_key_value("compatible_printers_condition", new ConfigOptionString("nozzle_diameter[0] == 0.6"));
    f.bundle.prints.select_preset_by_name("External Process", true);
    f.bundle.update_compatible(PresetSelectCompatibleType::Never);
    REQUIRE(f.bundle.prints.get_edited_preset().is_compatible);
    f.bundle.prints.get_edited_preset().config.option<ConfigOptionFloat>("layer_height")->value = 0.27;
    f.bundle.prints.update_dirty();
    REQUIRE(f.bundle.prints.current_is_dirty());
    REQUIRE(fs::remove(f.directory / PRESET_PRINTER_NAME / "Printer.json"));
    const PresetBundle before(f.bundle);
    const bool reloaded = f.bundle.reload_local_bundle("", f.id, &f.error);
    CAPTURE(f.error);
    CHECK_FALSE(reloaded);
    check_reload_state(f.bundle, before);
    CHECK(f.bundle.prints.get_selected_preset_name() == "External Process");
    CHECK_THAT(layer_height(f.bundle.prints.get_edited_preset()), Catch::Matchers::WithinAbs(0.27, 1e-6));
    CHECK(f.bundle.prints.current_is_dirty());
}

TEST_CASE("A preset with an invalid version does not silently disappear on reload", "[Preset][Bundle][Regression]")
{
    const auto type = GENERATE(Preset::TYPE_PRINT, Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER);
    LocalReloadFixture f;
    const char* directory = type == Preset::TYPE_PRINT    ? PRESET_PRINT_NAME :
                            type == Preset::TYPE_FILAMENT ? PRESET_FILAMENT_NAME :
                                                            PRESET_PRINTER_NAME;
    const char* name      = type == Preset::TYPE_PRINT ? "Print.json" : type == Preset::TYPE_FILAMENT ? "Filament.json" : "Printer.json";
    change_json_value(f.directory / directory / name, "version", "broken-version");
    const PresetBundle before(f.bundle);
    const bool reloaded = f.bundle.reload_local_bundle("", f.id, &f.error);
    CAPTURE(f.error);
    CHECK_FALSE(reloaded);
    check_reload_state(f.bundle, before);
    CHECK(f.bundle.prints.find_preset(f.prefix + "Print", false, true) != nullptr);
}

TEST_CASE("Hiding a selected source preset does not replay its edits onto another preset", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    add_inmemory_preset(f.bundle.prints, "External Process");
    f.bundle.prints.get_edited_preset().config.option<ConfigOptionFloat>("layer_height")->value = 0.27;
    f.bundle.prints.update_dirty();
    REQUIRE(f.bundle.prints.current_is_dirty());
    change_json_value(f.directory / PRESET_PRINT_NAME / "Print.json", "instantiation", "false");
    const PresetBundle before(f.bundle);
    const bool reloaded = f.bundle.reload_local_bundle("", f.id, &f.error);
    CAPTURE(f.error);
    CHECK_FALSE(reloaded);
    check_reload_state(f.bundle, before);
    CHECK(f.bundle.prints.get_selected_preset_name() == f.prefix + "Print");
    CHECK_THAT(layer_height(f.bundle.prints.get_edited_preset()), Catch::Matchers::WithinAbs(0.27, 1e-6));
    CHECK(f.bundle.prints.current_is_dirty());
}

TEST_CASE("Background subscription flags are retained at the reload commit", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    bool registered = false;
    f.bundle.printers.get_edited_preset().config.set_key_value("machine_start_gcode", new ReloadEdit([&] {
                                                                   std::async(std::launch::async, [&] {
                                                                       std::unique_lock<std::shared_mutex> lock(f.bundle.bundles.RWMtx);
                                                                       auto& metadata            = f.bundle.bundles.m_bundles.at(f.id);
                                                                       metadata.is_subscribed    = true;
                                                                       metadata.update_available = true;
                                                                   }).get();
                                                                   registered = true;
                                                               }));
    f.bundle.printers.update_dirty();
    const PresetBundle before(f.bundle);
    const bool reloaded = f.bundle.reload_local_bundle("", f.id, &f.error);
    REQUIRE(registered);
    CAPTURE(f.error);
    CHECK_FALSE(reloaded);
    check_reload_state(f.bundle, before);
    CHECK(f.bundle.bundles.m_bundles.at(f.id).is_subscribed);
    CHECK(f.bundle.bundles.m_bundles.at(f.id).update_available);
}

TEST_CASE("An unrelated stored preset remains at the address exposed to consumers", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    const std::string name = "External Process";
    const Preset* external = &add_inmemory_preset(f.bundle.prints, name);
    const Preset* selected = &f.bundle.prints.get_selected_preset();
    const Preset* edited   = &f.bundle.prints.get_edited_preset();
    REQUIRE(f.bundle.prints.get_selected_preset_name() != name);
    write_print_preset_with_layer_height(f.bundle.prints.default_preset().config, f.directory / PRESET_PRINT_NAME / "Print.json", "Print",
                                         0.30);
    REQUIRE(f.bundle.reload_local_bundle("", f.id, &f.error));
    REQUIRE(f.bundle.prints.find_preset(name, false, true) == external);
    REQUIRE(&f.bundle.prints.get_selected_preset() == selected);
    REQUIRE(&f.bundle.prints.get_edited_preset() == edited);
    CHECK(external->name == name);
    CHECK_THAT(layer_height(*selected), Catch::Matchers::WithinAbs(0.30, 1e-6));
    CHECK_THAT(layer_height(*edited), Catch::Matchers::WithinAbs(0.30, 1e-6));
}
TEST_CASE("Calibration compatibility reflects the reloaded printer settings", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    Preset& external = add_inmemory_preset(f.bundle.filaments, "Calibration Filament");
    external.config.set_key_value("compatible_printers_condition", new ConfigOptionString("nozzle_diameter[0] == 0.4"));
    f.bundle.set_calibrate_printer(f.prefix + "Printer");
    REQUIRE(f.bundle.calibrate_filaments.count(&external) == 1);
    DynamicPrintConfig config(f.bundle.printers.get_selected_preset().config);
    config.option<ConfigOptionFloats>("nozzle_diameter")->values = {0.6};
    write_preset_with_inherits(config, f.directory / PRESET_PRINTER_NAME / "Printer.json", "Printer", "");
    REQUIRE(f.bundle.reload_local_bundle("", f.id, &f.error));
    const Preset* filament = f.bundle.filaments.find_preset("Calibration Filament", false, true);
    REQUIRE(filament != nullptr);
    REQUIRE_FALSE(is_compatible_with_printer(f.bundle.filaments.get_preset_with_vendor_profile(*filament),
                                             f.bundle.printers.get_preset_with_vendor_profile(*f.bundle.calibrate_printer)));
    CHECK(f.bundle.calibrate_filaments.count(filament) == 0);
}
TEST_CASE("Local reload rolls back prepared collection growth on a late allocation failure", "[Preset][Bundle][Regression]")
{
    LocalReloadFixture f;
    const size_t original_print_count = f.bundle.prints.size();
    bool failed                       = false;
    Preset& external                  = add_inmemory_preset(f.bundle.printers, "zzzz External Printer");
    external.config.set_key_value("machine_start_gcode", new ReloadEdit([&] {
                                      if (f.bundle.prints.size() > original_print_count) {
                                          failed = true;
                                          throw std::bad_alloc();
                                      }
                                  }));
    const PresetBundle before(f.bundle);
    f.change_sources();
    write_print_preset_with_layer_height(f.bundle.prints.default_preset().config, f.directory / PRESET_PRINT_NAME / "Added Print.json",
                                         "Added Print", 0.25);
    CHECK_FALSE(f.bundle.reload_local_bundle("", f.id, &f.error));
    REQUIRE(failed);
    check_reload_state(f.bundle, before);
    CHECK(f.bundle.bundles.m_bundles.at(f.id).bundle_type == BundleType::Local);
}

namespace {

const std::string kTextureBytes("\x89PNG\x00tex", 8);
const std::string kModelBytes("stl\x00model", 9);
const std::string kOtherBytes("\x89PNG\x00other", 10);

void write_bytes(const std::string &utf8_path, const std::string &bytes)
{
    const auto slash = utf8_path.find_last_of("/\\");
    if (slash != std::string::npos) {
#ifdef _WIN32
        fs::create_directories(fs::path(boost::nowide::widen(utf8_path.substr(0, slash))));
#else
        fs::create_directories(utf8_path.substr(0, slash));
#endif
    }
    boost::nowide::ofstream out(utf8_path, std::ios::binary | std::ios::trunc);
    REQUIRE(out);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(out);
}

fs::path write_printer_json(const DynamicPrintConfig &defaults, const fs::path &file, const std::string &name,
                            const std::string &texture, const std::string &model, const std::string &inherits = {})
{
    DynamicPrintConfig config(defaults);
    config.option<ConfigOptionString>("printer_settings_id", true)->value = name;
    config.option<ConfigOptionString>("inherits", true)->value = inherits;
    if (texture.empty())
        config.erase("bed_custom_texture");
    else
        config.option<ConfigOptionString>("bed_custom_texture", true)->value = texture;
    if (model.empty())
        config.erase("bed_custom_model");
    else
        config.option<ConfigOptionString>("bed_custom_model", true)->value = model;
    fs::create_directories(file.parent_path());
    config.save_to_json(file.string(), name, "User", "1.0.0");
    return file;
}

nlohmann::json bed_manifest(const std::string &bundle_id)
{
    nlohmann::json structure = nlohmann::json::object();
    structure["id"] = bundle_id;
    structure["bundle_type"] = "printer config bundle";
    structure["printer_config"] = nlohmann::json::array({"printer/BedPrinter.json"});
    return structure;
}

void set_printer_bed_asset(nlohmann::json &structure, const std::string &option, const std::string &zip_name,
                           const std::string &printer_entry = "printer/BedPrinter.json")
{
    structure["printer_asset"][printer_entry][option] = zip_name;
}

nlohmann::json pack_bed_zip(const fs::path &zip_file, const fs::path &printer_json, const DynamicPrintConfig &defaults,
                            const std::string &texture, const std::string &model, const std::string &bundle_id,
                            bool include_bed_assets = true)
{
    DynamicPrintConfig config(defaults);
    if (!texture.empty())
        config.option<ConfigOptionString>("bed_custom_texture", true)->value = texture;
    if (!model.empty())
        config.option<ConfigOptionString>("bed_custom_model", true)->value = model;
    nlohmann::json structure = bed_manifest(bundle_id);
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    const std::string printer_bytes = read_file(printer_json);
    REQUIRE(open_zip_writer(&zip, zip_file.string()));
    REQUIRE(mz_zip_writer_add_mem(&zip, "printer/BedPrinter.json", printer_bytes.data(), printer_bytes.size(),
                                  MZ_DEFAULT_COMPRESSION));
    if (include_bed_assets)
        REQUIRE(append_printer_bed_assets(zip, config, structure, "printer/BedPrinter.json", 0));
    const std::string manifest = structure.dump();
    REQUIRE(mz_zip_writer_add_mem(&zip, BUNDLE_STRUCTURE_JSON_NAME, manifest.data(), manifest.size(),
                                  MZ_DEFAULT_COMPRESSION));
    REQUIRE(mz_zip_writer_finalize_archive(&zip));
    REQUIRE(close_zip_writer(&zip));
    return structure;
}

std::vector<std::string> zip_entry_names(const fs::path &zip_file)
{
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    REQUIRE(open_zip_reader(&zip, zip_file.string()));
    std::vector<std::string> names;
    const int n = static_cast<int>(mz_zip_reader_get_num_files(&zip));
    for (int i = 0; i < n; ++i) {
        mz_zip_archive_file_stat st;
        REQUIRE(mz_zip_reader_file_stat(&zip, i, &st));
        names.emplace_back(st.m_filename);
    }
    REQUIRE(close_zip_reader(&zip));
    return names;
}

const Preset *import_named_printer(PresetBundle &bundle, const fs::path &zip_file, const fs::path &data_root,
                                   const std::string &bare_name, int confirm = 1)
{
    ScopedDataDir scoped(data_root);
    AppConfig config;
    std::vector<std::string> files{zip_file.string()};
    bundle.import_presets(files, [confirm](std::string const &) { return confirm; },
                          ForwardCompatibilitySubstitutionRule::Disable, config);
    for (const Preset &preset : bundle.printers.get_presets())
        if (get_preset_bare_name(preset.name) == bare_name && !preset.file.empty())
            return &preset;
    return nullptr;
}

const Preset *import_bed(PresetBundle &bundle, const fs::path &zip_file, const fs::path &data_root, int confirm = 1)
{
    return import_named_printer(bundle, zip_file, data_root, "BedPrinter", confirm);
}

struct BedRoots {
    ScopedTemporaryDir temp_dir;
    fs::path           src;
    fs::path           data_root;
    PresetBundle       bundle;
    BedRoots()
        : src(temp_dir.path() / "src")
        , data_root(temp_dir.path() / "datadir")
    {}
};

} // namespace

TEST_CASE("Printer bundle round trip packs bed texture and model and rewrites both keys", "[Preset][Bundle]")
{
    // tex_rel "*" builds a non-ASCII source path under the temp directory.
    const auto pack_import = [](const std::string &bundle_id, const std::string &tex_rel, const std::string &mod_rel,
                                const std::string &tex_bytes, const std::string &mod_bytes, bool tex_exists,
                                bool mod_exists, int imports) {
        ScopedTemporaryDir temp_dir;
        const fs::path src = temp_dir.path() / "src";
        const fs::path data_root = temp_dir.path() / "datadir";
        std::string texture = tex_rel.empty() ? std::string() : (src / tex_rel).make_preferred().string();
        std::string model = mod_rel.empty() ? std::string() : (src / mod_rel).make_preferred().string();
        if (tex_rel == "*") {
            const fs::path dir = fs::path(src.wstring()) / fs::path(boost::nowide::widen("\xE5\xBA\x8A"));
            texture = boost::nowide::narrow((dir / fs::path(boost::nowide::widen("\xE7\xBA\xB9\xE7\x90\x86.png"))).wstring());
        }
        if (tex_exists)
            write_bytes(texture, tex_bytes);
        if (mod_exists)
            write_bytes(model, mod_bytes);
        PresetBundle bundle;
        const fs::path printer_json = write_printer_json(bundle.printers.default_preset().config, src / "BedPrinter.json",
                                                         "BedPrinter", texture, model);
        const fs::path zip_file = src / "bundle.orca_printer";
        const nlohmann::json structure = pack_bed_zip(zip_file, printer_json, bundle.printers.default_preset().config,
                                                      texture, model, bundle_id);
        const Preset *saved = nullptr;
        for (int i = 0; i < imports; ++i)
            saved = import_bed(bundle, zip_file, data_root);
        REQUIRE(saved != nullptr);
        const std::string got[] = {saved->config.opt_string("bed_custom_texture"), saved->config.opt_string("bed_custom_model")};
        const std::string rel[] = {tex_rel, mod_rel};
        const std::string bytes[] = {tex_bytes, mod_bytes};
        const std::string path[] = {texture, model};
        const bool exists[] = {tex_exists, mod_exists};
        const char *option[] = {"bed_custom_texture", "bed_custom_model"};
        const char *stem[] = {"texture", "model"};
        for (int slot = 0; slot < 2; ++slot) {
            if (exists[slot]) {
                const std::string ext = fs::path(rel[slot] == "*" ? "x.png" : rel[slot]).extension().string();
                const std::string zip_name = std::string("bed/0/") + stem[slot] + ext;
                REQUIRE(structure["printer_asset"]["printer/BedPrinter.json"][option[slot]] == zip_name);
                REQUIRE(fs::path(got[slot]).filename().string() == std::string(stem[slot]) + fs::path(zip_name).extension().string());
                REQUIRE(fs::path(got[slot]).parent_path().filename() == "0");
                REQUIRE(fs::path(got[slot]).parent_path().parent_path().filename() == "bed");
                REQUIRE(got[slot].find(bundle_id) != std::string::npos);
                REQUIRE(read_file(got[slot]) == bytes[slot]);
                REQUIRE(got[slot] != path[slot]);
            } else if (!rel[slot].empty() && rel[slot] != "*") {
                REQUIRE_FALSE(structure.value("printer_asset", nlohmann::json::object())
                                  .value("printer/BedPrinter.json", nlohmann::json::object())
                                  .contains(option[slot]));
                REQUIRE(got[slot] == path[slot]);
            } else if (rel[slot].empty()) {
                REQUIRE(got[slot].empty());
            }
        }
        if (imports > 1) {
            int copies = 0;
            for (fs::recursive_directory_iterator it(data_root), end; it != end; ++it)
                if (it->path().filename() == "texture.png" || it->path().filename() == "model.stl")
                    ++copies;
            REQUIRE(copies == (tex_exists ? 1 : 0) + (mod_exists ? 1 : 0));
        }
    };

    SECTION("both assets are packed from the preset config and rewritten on import") {
        pack_import("bed-roundtrip", "fixture/baseline_bed_texture.png", "fixture/baseline_bed_model.stl",
                    kTextureBytes, kModelBytes, true, true, 1);
    }
    SECTION("texture only") {
        pack_import("texture-only", "only.png", "", kTextureBytes, "", true, false, 1);
    }
    SECTION("model only") {
        pack_import("model-only", "", "only.stl", "", kModelBytes, false, true, 1);
    }
    SECTION("texture and model share a source basename") {
        pack_import("shared-basename", "a/plate.png", "b/plate.stl", kTextureBytes, kOtherBytes, true, true, 1);
    }
    SECTION("importing the same bundle twice keeps one copy of the assets") {
        // First import installs kTextureBytes / kModelBytes. The second pack uses different bytes so
        // the Yes-overwrite path (copy_file overwrite_existing) is actually proven.
        BedRoots bed;
        const std::string texture = (bed.src / "twice.png").make_preferred().string();
        const std::string model = (bed.src / "twice.stl").make_preferred().string();
        write_bytes(texture, kTextureBytes);
        write_bytes(model, kModelBytes);
        const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config,
                                                         bed.src / "BedPrinter.json", "BedPrinter", texture, model);
        const fs::path zip_file = bed.src / "bundle.orca_printer";
        pack_bed_zip(zip_file, printer_json, bed.bundle.printers.default_preset().config, texture, model, "reimport");
        const Preset *saved = import_bed(bed.bundle, zip_file, bed.data_root);
        REQUIRE(saved != nullptr);
        const std::string got_tex = saved->config.opt_string("bed_custom_texture");
        const std::string got_mod = saved->config.opt_string("bed_custom_model");
        REQUIRE(read_file(got_tex) == kTextureBytes);
        REQUIRE(read_file(got_mod) == kModelBytes);
        write_bytes(texture, kOtherBytes);
        write_bytes(model, std::string("stl\x00other", 9));
        pack_bed_zip(zip_file, printer_json, bed.bundle.printers.default_preset().config, texture, model, "reimport");
        saved = import_bed(bed.bundle, zip_file, bed.data_root);
        REQUIRE(saved != nullptr);
        REQUIRE(saved->config.opt_string("bed_custom_texture") == got_tex);
        REQUIRE(saved->config.opt_string("bed_custom_model") == got_mod);
        REQUIRE(read_file(got_tex) == kOtherBytes);
        REQUIRE(read_file(got_mod) == std::string("stl\x00other", 9));
    }
    SECTION("a non-ASCII source path is packed") {
        pack_import("non-ascii", "*", "", kTextureBytes, "", true, false, 1);
    }
}

TEST_CASE("An old printer bundle without printer_asset imports unchanged", "[Preset][Bundle]")
{
    BedRoots bed;
    const std::string texture = (bed.src / "old.png").make_preferred().string();
    const std::string model = (bed.src / "old.stl").make_preferred().string();
    write_bytes(texture, kTextureBytes);
    write_bytes(model, kModelBytes);
    const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                     "BedPrinter", texture, model);
    nlohmann::json structure = bed_manifest("old-bundle");
    REQUIRE_FALSE(structure.contains("printer_asset"));
    const fs::path zip_file = bed.src / "old.orca_printer";
    write_zip(zip_file, {{"printer/BedPrinter.json", read_file(printer_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()}});
    // A bed/ folder left by an earlier import into the same bundle folder must survive an asset-less import.
    const fs::path old_bed = bed.data_root / "user" / "default" / "_local" / "old-bundle" / "bed";
    write_bytes((old_bed / "texture.png").string(), kTextureBytes);
    const Preset *saved = import_bed(bed.bundle, zip_file, bed.data_root);
    REQUIRE(saved != nullptr);
    REQUIRE(saved->config.opt_string("bed_custom_texture") == texture);
    REQUIRE(saved->config.opt_string("bed_custom_model") == model);
    CHECK(fs::exists(old_bed / "texture.png"));
}

TEST_CASE("Printer bundle asset names that escape the bundle directory are rejected", "[Preset][Bundle]")
{
    const char *bad_names[] = {"../../pwned.png", "bed/../../pwned.png", "..\\..\\pwned.png", "C:/Windows/pwned.png",
                               "machine/texture.png", "/bed/texture.png"};
    const std::string marker = "PWNED-BED-ASSET-MARKER";
    for (const char *name : bad_names) {
        DYNAMIC_SECTION("rejects " << name) {
            BedRoots bed;
            const std::string texture = (bed.src / "kept.png").make_preferred().string();
            const std::string model = (bed.src / "kept.stl").make_preferred().string();
            write_bytes(texture, kTextureBytes);
            write_bytes(model, kModelBytes);
            const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config,
                                                             bed.src / "BedPrinter.json", "BedPrinter", texture, model);
            nlohmann::json structure = bed_manifest("traverse");
            set_printer_bed_asset(structure, "bed_custom_texture", name);
            std::vector<std::pair<std::string, std::string>> entries = {
                {"printer/BedPrinter.json", read_file(printer_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()}};
            if (name[0] != '/' && name[0] != '\\')
                entries.emplace_back(name, marker);
            const fs::path zip_file = bed.src / "bad.orca_printer";
            write_zip(zip_file, entries);
            const Preset *saved = import_bed(bed.bundle, zip_file, bed.data_root);
            REQUIRE(saved != nullptr);
            REQUIRE(saved->config.opt_string("bed_custom_texture") == texture);
            REQUIRE(saved->config.opt_string("bed_custom_model") == model);
            CHECK_FALSE(any_filename_contains(bed.data_root, fs::path(name).filename().string()));
            if (fs::exists(bed.data_root))
                for (fs::recursive_directory_iterator it(bed.data_root), end; it != end; ++it)
                    if (fs::is_regular_file(*it))
                        CHECK(read_file(*it).find(marker) == std::string::npos);
        }
    }
}

TEST_CASE("A printer bundle asset that is missing is skipped", "[Preset][Bundle]")
{
    SECTION("a manifest entry with no zip bytes leaves the original path") {
        BedRoots bed;
        const std::string texture = (bed.src / "gone.png").make_preferred().string();
        write_bytes(texture, kTextureBytes);
        const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                         "BedPrinter", texture, {});
        nlohmann::json structure = bed_manifest("missing-zip");
        set_printer_bed_asset(structure, "bed_custom_texture", "bed/0/texture.png");
        const fs::path zip_file = bed.src / "missing.orca_printer";
        write_zip(zip_file, {{"printer/BedPrinter.json", read_file(printer_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()}});
        const Preset *saved = import_bed(bed.bundle, zip_file, bed.data_root);
        REQUIRE(saved != nullptr);
        REQUIRE(saved->config.opt_string("bed_custom_texture") == texture);
        CHECK_FALSE(any_filename_contains(bed.data_root, "texture.png"));
    }

    SECTION("a missing file at export is omitted and the export still succeeds") {
        BedRoots bed;
        const std::string missing = (bed.src / "missing.png").make_preferred().string();
        const std::string model = (bed.src / "present.stl").make_preferred().string();
        write_bytes(model, kModelBytes);
        const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                         "BedPrinter", missing, model);
        const fs::path zip_file = bed.src / "partial.orca_printer";
        const nlohmann::json structure = pack_bed_zip(zip_file, printer_json, bed.bundle.printers.default_preset().config,
                                                      missing, model, "missing-export");
        REQUIRE_FALSE(structure["printer_asset"]["printer/BedPrinter.json"].contains("bed_custom_texture"));
        REQUIRE(structure["printer_asset"]["printer/BedPrinter.json"]["bed_custom_model"] == "bed/0/model.stl");
        const Preset *saved = import_bed(bed.bundle, zip_file, bed.data_root);
        REQUIRE(saved != nullptr);
        REQUIRE(saved->config.opt_string("bed_custom_texture") == missing);
        REQUIRE(read_file(saved->config.opt_string("bed_custom_model")) == kModelBytes);
        REQUIRE(fs::path(saved->config.opt_string("bed_custom_model")).filename() == "model.stl");
        CHECK_FALSE(any_filename_contains(bed.data_root, "texture.png"));
    }
}

TEST_CASE("An inherited printer bundle rewrites bed paths taken from the parent", "[Preset][Bundle]")
{
    BedRoots bed;
    const std::string texture = (bed.src / "parent.png").make_preferred().string();
    const std::string model = (bed.src / "parent.stl").make_preferred().string();
    write_bytes(texture, kTextureBytes);
    write_bytes(model, kModelBytes);
    DynamicPrintConfig parent(bed.bundle.printers.default_preset().config);
    parent.option<ConfigOptionString>("printer_settings_id", true)->value = "ParentPrinter";
    parent.option<ConfigOptionString>("inherits", true)->value.clear();
    parent.option<ConfigOptionString>("bed_custom_texture", true)->value = texture;
    parent.option<ConfigOptionString>("bed_custom_model", true)->value = model;
    bed.bundle.printers.load_preset((bed.src / "ParentPrinter.json").string(), "ParentPrinter", std::move(parent), false);
    const fs::path child_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                   "BedPrinter", {}, {}, "ParentPrinter");
    const nlohmann::json written = nlohmann::json::parse(read_file(child_json));
    REQUIRE_FALSE(written.contains("bed_custom_texture"));
    REQUIRE_FALSE(written.contains("bed_custom_model"));
    nlohmann::json structure = bed_manifest("inherit-bed");
    set_printer_bed_asset(structure, "bed_custom_texture", "bed/0/texture.png");
    set_printer_bed_asset(structure, "bed_custom_model", "bed/0/model.stl");
    const fs::path zip_file = bed.src / "inherit.orca_printer";
    write_zip(zip_file, {{"printer/BedPrinter.json", read_file(child_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()},
                         {"bed/0/texture.png", kTextureBytes}, {"bed/0/model.stl", kModelBytes}});
    const Preset *saved = import_bed(bed.bundle, zip_file, bed.data_root);
    REQUIRE(saved != nullptr);
    REQUIRE(saved->config.opt_string("bed_custom_texture") != texture);
    REQUIRE(saved->config.opt_string("bed_custom_model") != model);
    REQUIRE(read_file(saved->config.opt_string("bed_custom_texture")) == kTextureBytes);
    REQUIRE(read_file(saved->config.opt_string("bed_custom_model")) == kModelBytes);
    REQUIRE(fs::path(saved->config.opt_string("bed_custom_texture")).filename() == "texture.png");
    REQUIRE(fs::path(saved->config.opt_string("bed_custom_model")).filename() == "model.stl");
}

TEST_CASE("A printer bundle rejects bed assets whose extension the bed dialog does not allow", "[Preset][Bundle]")
{
    BedRoots bed;
    const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                     "BedPrinter", {}, {});
    nlohmann::json structure = bed_manifest("bad-ext");
    set_printer_bed_asset(structure, "bed_custom_texture", "bed/0/texture.stl");
    set_printer_bed_asset(structure, "bed_custom_model", "bed/0/model.exe");
    const fs::path zip_file = bed.src / "bad-ext.orca_printer";
    write_zip(zip_file, {{"printer/BedPrinter.json", read_file(printer_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()},
                         {"bed/0/texture.stl", kTextureBytes}, {"bed/0/model.exe", std::string("MZ")}});
    REQUIRE(import_bed(bed.bundle, zip_file, bed.data_root) != nullptr);
    CHECK_FALSE(any_filename_contains(bed.data_root, "model.exe"));
    CHECK_FALSE(any_filename_contains(bed.data_root, "texture.stl"));
}

TEST_CASE("A manifest asset name that points at a preset does not drop that preset", "[Preset][Bundle]")
{
    BedRoots bed;
    const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                     "BedPrinter", {}, {});
    nlohmann::json structure = bed_manifest("name-clash");
    set_printer_bed_asset(structure, "bed_custom_texture", "printer/BedPrinter.json");
    const fs::path zip_file = bed.src / "clash.orca_printer";
    write_zip(zip_file, {{"printer/BedPrinter.json", read_file(printer_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()}});
    REQUIRE(import_bed(bed.bundle, zip_file, bed.data_root) != nullptr);
    CHECK_FALSE(any_filename_contains(bed.data_root, "texture.png"));
}

TEST_CASE("A declined printer bundle import leaves existing bed files alone", "[Preset][Bundle]")
{
    BedRoots bed;
    const fs::path kept = bed.data_root / "user" / "default" / "_local" / "keep-bed" / "bed" / "texture.png";
    const std::string original("kept-texture");
    write_bytes(kept.string(), original);
    DynamicPrintConfig existing(bed.bundle.printers.default_preset().config);
    existing.option<ConfigOptionString>("printer_settings_id", true)->value = "BedPrinter";
    existing.option<ConfigOptionString>("inherits", true)->value.clear();
    bed.bundle.printers.load_preset((bed.src / "existing.json").string(), "_local/keep-bed/BedPrinter", std::move(existing),
                                    false);
    const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                     "BedPrinter", {}, {});
    nlohmann::json structure = bed_manifest("keep-bed");
    set_printer_bed_asset(structure, "bed_custom_texture", "bed/0/texture.png");
    set_printer_bed_asset(structure, "bed_custom_model", "bed/0/model.stl");
    const fs::path zip_file = bed.src / "keep.orca_printer";
    write_zip(zip_file, {{"printer/BedPrinter.json", read_file(printer_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()},
                         {"bed/0/texture.png", kTextureBytes}, {"bed/0/model.stl", kModelBytes}});
    import_bed(bed.bundle, zip_file, bed.data_root, 0);
    // This import wrote nothing: the existing texture is unchanged and model.stl was not added.
    REQUIRE(fs::exists(kept));
    REQUIRE(read_file(kept) == original);
    CHECK_FALSE(fs::exists(kept.parent_path() / "model.stl"));
    CHECK_FALSE(fs::exists(kept.parent_path() / "0" / "model.stl"));
}

TEST_CASE("A declined re-import does not replace bed bytes an earlier import wrote", "[Preset][Bundle]")
{
    BedRoots bed;
    const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                     "BedPrinter", {}, {});
    nlohmann::json structure = bed_manifest("reimport-no");
    set_printer_bed_asset(structure, "bed_custom_texture", "bed/0/texture.png");
    const std::string manifest = structure.dump();
    const std::string printer_bytes = read_file(printer_json);
    const fs::path first_zip = bed.src / "first.orca_printer";
    const fs::path second_zip = bed.src / "second.orca_printer";
    write_zip(first_zip, {{"printer/BedPrinter.json", printer_bytes}, {BUNDLE_STRUCTURE_JSON_NAME, manifest},
                          {"bed/0/texture.png", kTextureBytes}});
    write_zip(second_zip, {{"printer/BedPrinter.json", printer_bytes}, {BUNDLE_STRUCTURE_JSON_NAME, manifest},
                           {"bed/0/texture.png", kOtherBytes}});
    const Preset *saved = import_bed(bed.bundle, first_zip, bed.data_root);
    REQUIRE(saved != nullptr);
    const std::string installed = saved->config.opt_string("bed_custom_texture");
    REQUIRE(read_file(installed) == kTextureBytes);
    import_bed(bed.bundle, second_zip, bed.data_root, 0);
    REQUIRE(fs::exists(installed));
    REQUIRE(read_file(installed) == kTextureBytes);
}

TEST_CASE("Export with bed assets disabled packs no bed files and writes no printer_asset", "[Preset][Bundle]")
{
    BedRoots bed;
    const std::string texture = (bed.src / "off.png").make_preferred().string();
    const std::string model = (bed.src / "off.stl").make_preferred().string();
    write_bytes(texture, kTextureBytes);
    write_bytes(model, kModelBytes);
    const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                     "BedPrinter", texture, model);
    const fs::path zip_file = bed.src / "off.orca_printer";
    const nlohmann::json structure = pack_bed_zip(zip_file, printer_json, bed.bundle.printers.default_preset().config,
                                                  texture, model, "bed-off", false);
    REQUIRE_FALSE(structure.contains("printer_asset"));
    for (const std::string &name : zip_entry_names(zip_file))
        REQUIRE(name.compare(0, 4, "bed/") != 0);
}

TEST_CASE("Two printers in one bundle keep separate bed folders", "[Preset][Bundle]")
{
    BedRoots bed;
    const std::string tex_a = (bed.src / "a.png").make_preferred().string();
    const std::string mod_a = (bed.src / "a.stl").make_preferred().string();
    const std::string tex_b = (bed.src / "b.png").make_preferred().string();
    const std::string mod_b = (bed.src / "b.stl").make_preferred().string();
    write_bytes(tex_a, kTextureBytes);
    write_bytes(mod_a, kModelBytes);
    write_bytes(tex_b, kOtherBytes);
    write_bytes(mod_b, std::string("stl\x00other", 9));
    const fs::path json_a = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "PrinterA.json",
                                               "PrinterA", tex_a, mod_a);
    const fs::path json_b = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "PrinterB.json",
                                               "PrinterB", tex_b, mod_b);
    nlohmann::json structure = nlohmann::json::object();
    structure["id"] = "two-printers";
    structure["bundle_type"] = "printer config bundle";
    structure["printer_config"] = nlohmann::json::array({"printer/PrinterA.json", "printer/PrinterB.json"});
    DynamicPrintConfig config_a(bed.bundle.printers.default_preset().config);
    config_a.option<ConfigOptionString>("bed_custom_texture", true)->value = tex_a;
    config_a.option<ConfigOptionString>("bed_custom_model", true)->value = mod_a;
    DynamicPrintConfig config_b(bed.bundle.printers.default_preset().config);
    config_b.option<ConfigOptionString>("bed_custom_texture", true)->value = tex_b;
    config_b.option<ConfigOptionString>("bed_custom_model", true)->value = mod_b;
    const fs::path zip_file = bed.src / "two.orca_printer";
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    const std::string bytes_a = read_file(json_a);
    const std::string bytes_b = read_file(json_b);
    REQUIRE(open_zip_writer(&zip, zip_file.string()));
    REQUIRE(mz_zip_writer_add_mem(&zip, "printer/PrinterA.json", bytes_a.data(), bytes_a.size(), MZ_DEFAULT_COMPRESSION));
    REQUIRE(mz_zip_writer_add_mem(&zip, "printer/PrinterB.json", bytes_b.data(), bytes_b.size(), MZ_DEFAULT_COMPRESSION));
    REQUIRE(append_printer_bed_assets(zip, config_a, structure, "printer/PrinterA.json", 0));
    REQUIRE(append_printer_bed_assets(zip, config_b, structure, "printer/PrinterB.json", 1));
    const std::string manifest = structure.dump();
    REQUIRE(mz_zip_writer_add_mem(&zip, BUNDLE_STRUCTURE_JSON_NAME, manifest.data(), manifest.size(),
                                  MZ_DEFAULT_COMPRESSION));
    REQUIRE(mz_zip_writer_finalize_archive(&zip));
    REQUIRE(close_zip_writer(&zip));
    REQUIRE(structure["printer_asset"]["printer/PrinterA.json"]["bed_custom_texture"] == "bed/0/texture.png");
    REQUIRE(structure["printer_asset"]["printer/PrinterB.json"]["bed_custom_texture"] == "bed/1/texture.png");
    ScopedDataDir scoped(bed.data_root);
    AppConfig app_config;
    std::vector<std::string> files{zip_file.string()};
    bed.bundle.import_presets(files, [](std::string const &) { return 1; },
                              ForwardCompatibilitySubstitutionRule::Disable, app_config);
    const Preset *saved_a = nullptr;
    const Preset *saved_b = nullptr;
    for (const Preset &preset : bed.bundle.printers.get_presets()) {
        if (preset.file.empty())
            continue;
        if (get_preset_bare_name(preset.name) == "PrinterA")
            saved_a = &preset;
        if (get_preset_bare_name(preset.name) == "PrinterB")
            saved_b = &preset;
    }
    REQUIRE(saved_a != nullptr);
    REQUIRE(saved_b != nullptr);
    const std::string got_tex_a = saved_a->config.opt_string("bed_custom_texture");
    const std::string got_tex_b = saved_b->config.opt_string("bed_custom_texture");
    REQUIRE(fs::path(got_tex_a).parent_path().filename() == "0");
    REQUIRE(fs::path(got_tex_b).parent_path().filename() == "1");
    REQUIRE(got_tex_a != got_tex_b);
    REQUIRE(read_file(got_tex_a) == kTextureBytes);
    REQUIRE(read_file(got_tex_b) == kOtherBytes);
    REQUIRE(read_file(saved_a->config.opt_string("bed_custom_model")) == kModelBytes);
    REQUIRE(read_file(saved_b->config.opt_string("bed_custom_model")) == std::string("stl\x00other", 9));
}

TEST_CASE("A printer_asset entry keyed to a printer not in the zip is ignored", "[Preset][Bundle]")
{
    BedRoots bed;
    const std::string texture = (bed.src / "kept.png").make_preferred().string();
    write_bytes(texture, kTextureBytes);
    const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                     "BedPrinter", texture, {});
    nlohmann::json structure = bed_manifest("ghost-key");
    set_printer_bed_asset(structure, "bed_custom_texture", "bed/0/texture.png", "printer/Ghost.json");
    const fs::path zip_file = bed.src / "ghost.orca_printer";
    write_zip(zip_file, {{"printer/BedPrinter.json", read_file(printer_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()},
                         {"bed/0/texture.png", kOtherBytes}});
    const Preset *saved = import_bed(bed.bundle, zip_file, bed.data_root);
    REQUIRE(saved != nullptr);
    REQUIRE(saved->config.opt_string("bed_custom_texture") == texture);
    CHECK_FALSE(any_filename_contains(bed.data_root, "texture.png"));
}

TEST_CASE("Keyed printer_asset rejects malformed bed paths", "[Preset][Bundle]")
{
    const char *bad_names[] = {"bed/texture.png", "bed/x/texture.png", "bed/0/../texture.png", "bed/0/model.png"};
    const std::string marker = "PWNED-BED-ASSET-MARKER";
    for (const char *name : bad_names) {
        DYNAMIC_SECTION("rejects " << name) {
            BedRoots bed;
            const std::string texture = (bed.src / "kept.png").make_preferred().string();
            write_bytes(texture, kTextureBytes);
            const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config,
                                                             bed.src / "BedPrinter.json", "BedPrinter", texture, {});
            nlohmann::json structure = bed_manifest("bad-keyed");
            set_printer_bed_asset(structure, "bed_custom_texture", name);
            std::vector<std::pair<std::string, std::string>> entries = {
                {"printer/BedPrinter.json", read_file(printer_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()},
                {name, marker}};
            const fs::path zip_file = bed.src / "bad-keyed.orca_printer";
            write_zip(zip_file, entries);
            const Preset *saved = import_bed(bed.bundle, zip_file, bed.data_root);
            REQUIRE(saved != nullptr);
            REQUIRE(saved->config.opt_string("bed_custom_texture") == texture);
            if (fs::exists(bed.data_root))
                for (fs::recursive_directory_iterator it(bed.data_root), end; it != end; ++it)
                    if (fs::is_regular_file(*it))
                        CHECK(read_file(*it).find(marker) == std::string::npos);
        }
    }

    SECTION("field name does not match file kind") {
        BedRoots bed;
        const std::string texture = (bed.src / "kept.png").make_preferred().string();
        write_bytes(texture, kTextureBytes);
        const fs::path printer_json = write_printer_json(bed.bundle.printers.default_preset().config, bed.src / "BedPrinter.json",
                                                         "BedPrinter", texture, {});
        nlohmann::json structure = bed_manifest("kind-mismatch");
        set_printer_bed_asset(structure, "bed_custom_texture", "bed/0/model.stl");
        const fs::path zip_file = bed.src / "kind.orca_printer";
        write_zip(zip_file, {{"printer/BedPrinter.json", read_file(printer_json)}, {BUNDLE_STRUCTURE_JSON_NAME, structure.dump()},
                             {"bed/0/model.stl", kModelBytes}});
        const Preset *saved = import_bed(bed.bundle, zip_file, bed.data_root);
        REQUIRE(saved != nullptr);
        REQUIRE(saved->config.opt_string("bed_custom_texture") == texture);
        CHECK_FALSE(any_filename_contains(bed.data_root, "model.stl"));
    }
}

TEST_CASE("A saved printer preset reloads the tool layout it was saved with", "[Preset][Bundle][IMEX]")
{
    ScopedTemporaryDir         temp_dir;
    PresetBundle               bundle;
    PresetsConfigSubstitutions substitutions;

    DynamicPrintConfig config(bundle.printers.default_preset().config);
    config.set_deserialize_strict("imex_tool_layout", "rear-left");
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "";
    const fs::path file = temp_dir.path() / PRESET_PRINTER_NAME / "ImexPrinter.json";
    fs::create_directories(file.parent_path());
    config.save_to_json(file.string(), "ImexPrinter", "User", "1.0.0");

    bundle.printers.load_presets(temp_dir.path().string(), PRESET_PRINTER_NAME, substitutions,
                                 ForwardCompatibilitySubstitutionRule::Disable);

    const Preset *loaded = bundle.printers.find_preset("ImexPrinter");
    REQUIRE(loaded != nullptr);
    CHECK(int(imex_cfg_enum<ImexToolLayout>(loaded->config, "imex_tool_layout")) == int(ImexToolLayout::RearLeft));
}

TEST_CASE("Reopening a project keeps each filament's drying settings and user preset", "[Preset][Bundle][Regression]")
{
    PresetBundle bundle;
    Preset &first = add_inmemory_preset(bundle.filaments, "Plain PLA");
    first.config.opt<ConfigOptionStrings>("filament_dev_ams_drying_ams_limitations")->values = {"0"};
    first.config.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values = {40.};
    first.config.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values = {6.};

    Preset &second = add_inmemory_preset(bundle.filaments, "Custom PLA");
    second.filament_id = "GFA00";
    second.config.opt<ConfigOptionStrings>("filament_dev_ams_drying_ams_limitations")->values = {"1", "0"};
    second.config.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values = {45., 50., 55., 60.};
    second.config.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values = {8., 10., 12., 14.};
    second.config.opt<ConfigOptionFloatsNullable>("filament_flow_ratio")->values = {0.97};
    second.config.opt<ConfigOptionFloats>("pressure_advance")->values = {0.023};
    bundle.set_num_filaments(2, "#FF0000");
    bundle.filament_presets = {"Plain PLA", "Custom PLA"};

    SECTION("The same two user presets survive repeated saves")
    {
        const ScopedTemporaryFile file(".config");
        for (int cycle = 0; cycle < 3; ++cycle) {
            CAPTURE(cycle);
            bundle.full_config_secure().save_to_json(file.string(), "project_settings", "project", "2.5.3");
            DynamicPrintConfig saved;
            ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Disable);
            std::map<std::string, std::string> metadata;
            std::string reason;
            REQUIRE(saved.load_from_json(file.string(), substitutions, true, metadata, reason) == 0);
            Preset::normalize(saved);
            bundle.load_config_model("sample.3mf", std::move(saved));
            REQUIRE(bundle.filament_presets == std::vector<std::string>{"Plain PLA", "Custom PLA"});
            CHECK(std::none_of(bundle.filaments.begin(), bundle.filaments.end(), [](const Preset &p) { return p.is_project_embedded; }));
            CHECK_FALSE(bundle.filaments.current_is_dirty());
            const auto project = bundle.full_config_secure();
            CHECK(project.opt<ConfigOptionStrings>("filament_ids")->values.at(1) == "GFA00");
            CHECK(project.opt<ConfigOptionStrings>("filament_dev_ams_drying_ams_limitations")->values ==
                  std::vector<std::string>{"0", "1", "0"});
            check_double_vector(project.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values, {40., 45., 50., 55., 60.});
            check_double_vector(project.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values, {6., 8., 10., 12., 14.});
        }
    }

    SECTION("An intentional project edit stays distinct even when the user preset exists")
    {
        auto project = bundle.full_config_secure();
        project.opt<ConfigOptionFloats>("pressure_advance")->values.at(1) = 0.031;
        bundle.load_config_model("edited.3mf", std::move(project));
        const auto *loaded = bundle.filaments.find_preset(bundle.filament_presets.at(1), false, true);
        REQUIRE(loaded != nullptr);
        CHECK(loaded->is_project_embedded);
        check_double_vector(loaded->config.opt<ConfigOptionFloats>("pressure_advance")->values, {0.031});
        check_double_vector(loaded->config.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values, {8., 10., 12., 14.});
    }

    SECTION("Missing or invalid counts use the installed lengths and keep a project's drying override")
    {
        auto project = bundle.full_config_secure();
        const std::string counts = GENERATE("", "1,3", "1,4,1", "0,5", "1,4x", "1,18446744073709551615");
        project.erase("filament_dev_value_count");
        if (!counts.empty())
            project.option<ConfigOptionStrings>("filament_dev_value_count", true)->values = {"filament_dev_ams_drying_temperature:" + counts};
        project.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values.back() = 65.;
        bundle.load_config_model("legacy.3mf", std::move(project));
        const auto *loaded = bundle.filaments.find_preset(bundle.filament_presets.at(1), false, true);
        REQUIRE(loaded != nullptr);
        CHECK(loaded->is_project_embedded);
        check_double_vector(loaded->config.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values, {45., 50., 55., 65.});
    }

    SECTION("A missing preset receives the values left after the installed preset")
    {
        auto project = bundle.full_config_secure();
        project.erase("filament_dev_value_count");
        PresetBundle receiver;
        add_inmemory_preset(receiver.filaments, "Plain PLA").config = bundle.filaments.find_preset("Plain PLA")->config;
        receiver.load_config_model("legacy.3mf", std::move(project));
        const auto *loaded = receiver.filaments.find_preset(receiver.filament_presets.at(1), false, true);
        REQUIRE(loaded != nullptr);
        check_double_vector(loaded->config.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values, {45., 50., 55., 60.});
    }

    SECTION("A legacy slot without a stored name can use its installed parent's length")
    {
        auto project = bundle.full_config_secure();
        project.erase("filament_dev_value_count");
        project.erase("filament_settings_id");
        if (GENERATE(false, true))
            project.option<ConfigOptionStrings>("filament_settings_id", true)->values = {"Unavailable PLA"};
        project.option<ConfigOptionStrings>("inherits_group", true)->values = {"", "", "Custom PLA", ""};
        project.option<ConfigOptionStrings>("different_settings_to_system", true)->values = {"", "", "filament_dev_ams_drying_temperature", ""};
        project.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values.back() = 65.;
        bundle.load_config_model("legacy.3mf", std::move(project));
        const auto *loaded = bundle.filaments.find_preset(bundle.filament_presets.at(1), false, true);
        REQUIRE(loaded != nullptr);
        check_double_vector(loaded->config.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values, {45., 50., 55., 65.});
    }

    SECTION("Without local presets only an evenly divisible array can be recovered")
    {
        auto project = bundle.full_config_secure();
        project.erase("filament_dev_value_count");
        const bool even = GENERATE(false, true);
        if (even)
            project.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values.push_back(65.);
        PresetBundle receiver;
        receiver.load_config_model("legacy.3mf", std::move(project));
        const auto *loaded = receiver.filaments.find_preset(receiver.filament_presets.at(1), false, true);
        REQUIRE(loaded != nullptr);
        if (even)
            check_double_vector(loaded->config.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values, {55., 60., 65.});
        else
            check_double_vector(loaded->config.opt<ConfigOptionFloats>("filament_dev_ams_drying_temperature")->values, {45.});
    }

    SECTION("An empty drying option uses its default without moving the next filament's values")
    {
        Preset &plain = *bundle.filaments.find_preset("Plain PLA", false, true);
        plain.config.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values.clear();
        std::vector<Preset> filaments{plain, second};
        const bool calibration_project = GENERATE(false, true);
        auto project = calibration_project
            ? PresetBundle::construct_full_config(bundle.printers.get_selected_preset(), bundle.prints.get_selected_preset(),
                                                  bundle.project_config, filaments, false, std::nullopt)
            : bundle.full_config_secure();
        check_double_vector(project.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values, {0., 8., 10., 12., 14.});
        const auto *counts = project.opt<ConfigOptionStrings>("filament_dev_value_count");
        REQUIRE(counts != nullptr);
        CHECK(contains_key(counts->values, "filament_dev_ams_drying_time:1,4"));
        bundle.load_config_model("empty.3mf", std::move(project));
        const auto *loaded = bundle.filaments.find_preset(bundle.filament_presets.at(1), false, true);
        REQUIRE(loaded != nullptr);
        check_double_vector(loaded->config.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values, {8., 10., 12., 14.});
    }

    SECTION("A changed or missing user preset keeps the project's values")
    {
        auto project = bundle.full_config_secure();
        PresetBundle receiver;
        if (GENERATE(false, true)) {
            // The installed lengths add up to the same total but imply a different boundary.
            add_inmemory_preset(receiver.filaments, "Plain PLA").config.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values = {6., 8.};
            Preset &local = add_inmemory_preset(receiver.filaments, "Custom PLA");
            local.config = second.config;
            local.config.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values = {10., 12., 16.};
        }
        receiver.load_config_model("sample.3mf", std::move(project));
        const auto *loaded = receiver.filaments.find_preset(receiver.filament_presets.at(1), false, true);
        REQUIRE(loaded != nullptr);
        CHECK(loaded->is_project_embedded);
        CHECK(loaded->filament_id == "GFA00");
        check_double_vector(loaded->config.opt<ConfigOptionFloats>("filament_dev_ams_drying_time")->values, {8., 10., 12., 14.});
        check_double_vector(loaded->config.opt<ConfigOptionFloatsNullable>("filament_flow_ratio")->values, {0.97});
        check_double_vector(loaded->config.opt<ConfigOptionFloats>("pressure_advance")->values, {0.023});
    }
}

// A project saved before a key joined filament_options_with_variant stores it once per filament,
// while the keys that were already per variant store it once per filament variant. Loading such a
// project gives every variant of a filament that filament's value.
TEST_CASE("A project saved with pressure advance per filament applies it to every variant of the filament", "[Preset][Bundle]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
    config.opt<ConfigOptionFloats>("filament_diameter")->values = { 1.75, 1.75 };
    config.option<ConfigOptionStrings>("filament_settings_id", true)->values = { "Project PLA", "Project PETG" };
    // A multi-variant printer: full_print_config() leaves the list out, and the loader splits the
    // variant keys per filament only when the project carries it.
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = { "Direct Drive Standard,Direct Drive High Flow" };
    // filament 1 defines Standard and High Flow, filament 2 Standard
    config.opt<ConfigOptionStrings>("filament_extruder_variant")->values = { "Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard" };
    config.opt<ConfigOptionInts>("filament_self_index")->values = { 1, 1, 2 };
    config.opt<ConfigOptionFloatsNullable>("filament_flow_ratio")->values = { 0.95, 0.96, 0.97 }; // one per filament variant
    // One per filament, read through the loader that project files go through.
    config.load_from_ini_string("pressure_advance = 0.021,0.043", ForwardCompatibilitySubstitutionRule::Disable);
    // The CLI slices the config as loaded.
    check_double_vector(config.opt<ConfigOptionFloats>("pressure_advance")->values, { 0.021, 0.021, 0.043 });
    check_double_vector(config.opt<ConfigOptionFloatsNullable>("filament_flow_ratio")->values, { 0.95, 0.96, 0.97 });
    // The GUI normalizes the config before load; mirror that so only the production path runs.
    Preset::normalize(config);

    PresetBundle bundle;
    bundle.load_config_model("test.3mf", std::move(config));

    REQUIRE(bundle.filament_presets.size() == 2);
    const DynamicPrintConfig &pla  = bundle.filaments.find_preset(bundle.filament_presets[0], false, true)->config;
    const DynamicPrintConfig &petg = bundle.filaments.find_preset(bundle.filament_presets[1], false, true)->config;
    check_double_vector(pla.opt<ConfigOptionFloats>("pressure_advance")->values, { 0.021, 0.021 });
    check_double_vector(petg.opt<ConfigOptionFloats>("pressure_advance")->values, { 0.043 });
    check_double_vector(pla.opt<ConfigOptionFloatsNullable>("filament_flow_ratio")->values, { 0.95, 0.96 });
    check_double_vector(petg.opt<ConfigOptionFloatsNullable>("filament_flow_ratio")->values, { 0.97 });
}

TEST_CASE("A multi-toolhead project saved without filament self indices loads every filament", "[Preset][Bundle]")
{
    const std::vector<std::string> colors = { "#FF0000", "#000000", "#FFFFFF", "#FFFF00" };
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionStrings>("filament_colour")->values = colors;
    config.opt<ConfigOptionFloats>("nozzle_diameter")->values = std::vector<double>(colors.size(), 0.4);
    config.option<ConfigOptionBool>("single_extruder_multi_material")->value = false;
    Preset::normalize(config);

    PresetBundle bundle;
    REQUIRE_NOTHROW(bundle.load_config_model("test.3mf", std::move(config)));
    CHECK(bundle.filament_presets.size() == colors.size());
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values == colors);
}

TEST_CASE("A project with fewer filaments than tools keeps its filament slots", "[Preset][Bundle][Regression]")
{
    const size_t tool_count = 4;
    const size_t material_count = 2;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionStrings>("filament_colour")->values = { "#FF0000", "#00FF00" };
    config.option<ConfigOptionStrings>("filament_colour_type", true)->values = { "1", "1" };
    config.option<ConfigOptionStrings>("filament_multi_colour", true)->values = { "#FF0000", "#00FF00" };
    config.option<ConfigOptionInts>("filament_map", true)->values = { 1, 1 };
    config.opt<ConfigOptionFloats>("nozzle_diameter")->values = std::vector<double>(tool_count, 0.4);
    config.option<ConfigOptionBool>("single_extruder_multi_material")->value = false;
    Preset::normalize(config);

    PresetBundle bundle;
    bundle.load_config_model("test.3mf", std::move(config));

    const auto &colors = bundle.project_config.opt<ConfigOptionStrings>("filament_colour")->values;
    // The unused tools do not invent material slots.
    REQUIRE(bundle.filament_presets.size() == material_count);
    REQUIRE(colors.size() == material_count);
    CHECK(colors[0] == "#FF0000");
    CHECK(colors[1] == "#00FF00");
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_colour_type")->values.size() == material_count);
    CHECK(bundle.project_config.opt<ConfigOptionStrings>("filament_multi_colour")->values.size() == material_count);
    CHECK(bundle.project_config.opt<ConfigOptionInts>("filament_map")->values.size() == material_count);

    // The purge matrix still has one block per nozzle, but only for the materials that exist.
    const size_t head_count = bundle.project_config.opt<ConfigOptionFloats>("flush_multiplier")->values.size();
    CHECK(head_count == tool_count);
    CHECK(bundle.project_config.opt<ConfigOptionFloats>("flush_volumes_matrix")->values.size() == colors.size() * colors.size() * head_count);

    SECTION("an overwriting sync with two empty trays keeps explicitly added slots") {
        // Slots the user added must survive a sync that reports empty trays at those positions.
        bundle.set_num_filaments(static_cast<unsigned>(tool_count), "#00FF00");
        REQUIRE(colors.size() == tool_count);
        const std::string kept_color = colors[2];

        Preset &filament = add_inmemory_preset(bundle.filaments, "Test PLA");
        filament.filament_id = "GFSL00";
        filament.config.option<ConfigOptionStrings>("filament_type", true)->values = { "PLA" };

        auto tray = [](const std::string &filament_id, const std::string &color, const std::string &slot_id, bool placeholder) {
            DynamicPrintConfig tray_config;
            tray_config.set_key_value("filament_id", new ConfigOptionStrings{ filament_id });
            tray_config.set_key_value("filament_colour", new ConfigOptionStrings{ color });
            tray_config.set_key_value("filament_colour_type", new ConfigOptionStrings{ "1" });
            tray_config.set_key_value("filament_multi_colour", new ConfigOptionStrings{ color });
            tray_config.set_key_value("filament_type", new ConfigOptionStrings{ "PLA" });
            tray_config.set_key_value("ams_id", new ConfigOptionStrings{ "0" });
            tray_config.set_key_value("slot_id", new ConfigOptionStrings{ slot_id });
            tray_config.set_key_value("filament_slot_placeholder", new ConfigOptionBools{ placeholder });
            return tray_config;
        };
        bundle.filament_ams_list.emplace(0, tray(filament.filament_id, "#123456", "0", false));
        bundle.filament_ams_list.emplace(1, tray(filament.filament_id, "#654321", "1", false));
        bundle.filament_ams_list.emplace(2, tray("", "", "2", true));
        bundle.filament_ams_list.emplace(3, tray("", "", "3", true));

        std::vector<std::pair<DynamicPrintConfig *, std::string>> unknowns;
        std::map<int, AMSMapInfo> maps;
        MergeFilamentInfo merge_info;
        CHECK(bundle.sync_ams_list(unknowns, false, maps, false, merge_info) == tool_count);

        REQUIRE(colors.size() == tool_count);
        CHECK(colors[0] == "#123456");
        CHECK(colors[1] == "#654321");
        CHECK(colors[2] == kept_color);
        CHECK(colors[3] == kept_color);
    }
}

TEST_CASE("A system preset resolves by name from the bundled profiles", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    ScopedDataDir      data(temp_dir.path() / "data");
    ScopedResourcesDir resources(temp_dir.path() / "resources");
    write_acme_printer_vendor(temp_dir.path() / "resources" / "profiles", 33.);

    PresetBundle       bundle;
    DynamicPrintConfig config;
    std::string        error;
    REQUIRE(bundle.resolve_system_preset(config, Preset::TYPE_PRINTER, "Acme Printer",
                                         ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK(error.empty());
    CHECK_THAT(config.opt_float("extruder_clearance_dist_to_rod"), Catch::Matchers::WithinAbs(33., 1e-6));
}

TEST_CASE("A system preset resolves from the data directory copy of its vendor", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    ScopedDataDir      data(temp_dir.path() / "data");
    ScopedResourcesDir resources(temp_dir.path() / "resources");
    write_acme_printer_vendor(temp_dir.path() / "resources" / "profiles", 33.);
    write_acme_printer_vendor(temp_dir.path() / "data" / PRESET_SYSTEM_DIR, 35.);

    PresetBundle       bundle;
    DynamicPrintConfig config;
    std::string        error;
    REQUIRE(bundle.resolve_system_preset(config, Preset::TYPE_PRINTER, "Acme Printer",
                                         ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK_THAT(config.opt_float("extruder_clearance_dist_to_rod"), Catch::Matchers::WithinAbs(35., 1e-6));
}

TEST_CASE("A system preset resolves from a vendor shipped as its preset cache alone", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    ScopedDataDir      data(temp_dir.path() / "data");
    ScopedResourcesDir resources(temp_dir.path() / "resources");
    const fs::path     profiles = temp_dir.path() / "resources" / "profiles";
    write_acme_printer_vendor(profiles, 33.);

    PresetBundle writer;
    writer.set_generate_vendor_caches(true);
    writer.load_vendor_configs_from_json(profiles.string(), "Acme", PresetBundle::LoadSystem,
                                         ForwardCompatibilitySubstitutionRule::EnableSilent);
    REQUIRE(fs::exists(profiles / "Acme.opc"));
    // Release builds ship the cache and drop the profile JSONs, manifest included.
    fs::remove(profiles / "Acme.json");
    fs::remove_all(profiles / "Acme");

    PresetBundle       bundle;
    DynamicPrintConfig config;
    std::string        error;
    REQUIRE(bundle.resolve_system_preset(config, Preset::TYPE_PRINTER, "Acme Printer",
                                         ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK_THAT(config.opt_float("extruder_clearance_dist_to_rod"), Catch::Matchers::WithinAbs(33., 1e-6));
}

TEST_CASE("A system preset resolves by a name it was renamed from", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    ScopedDataDir      data(temp_dir.path() / "data");
    ScopedResourcesDir resources(temp_dir.path() / "resources");
    const fs::path     profiles = temp_dir.path() / "resources" / "profiles";
    write_acme_printer_vendor(profiles, 33.);

    // From the profile JSONs, or from a vendor shipped as its preset cache alone.
    const bool cache_only = GENERATE(false, true);
    CAPTURE(cache_only);
    if (cache_only) {
        PresetBundle writer;
        writer.set_generate_vendor_caches(true);
        writer.load_vendor_configs_from_json(profiles.string(), "Acme", PresetBundle::LoadSystem,
                                             ForwardCompatibilitySubstitutionRule::EnableSilent);
        REQUIRE(fs::exists(profiles / "Acme.opc"));
        fs::remove(profiles / "Acme.json");
        fs::remove_all(profiles / "Acme");
    }

    CHECK(PresetBundle::find_preset_vendor("Acme Classic", Preset::TYPE_PRINTER) == "Acme");
    PresetBundle       bundle;
    DynamicPrintConfig config;
    std::string        error;
    REQUIRE(bundle.resolve_system_preset(config, Preset::TYPE_PRINTER, "Acme Classic",
                                         ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK(config.opt_string("printer_model") == "Acme One");
    CHECK_THAT(config.opt_float("extruder_clearance_dist_to_rod"), Catch::Matchers::WithinAbs(33., 1e-6));
}

TEST_CASE("A system preset no vendor lists is not resolved", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    ScopedDataDir      data(temp_dir.path() / "data");
    ScopedResourcesDir resources(temp_dir.path() / "resources");
    write_acme_printer_vendor(temp_dir.path() / "resources" / "profiles", 33.);

    PresetBundle       bundle;
    DynamicPrintConfig config;
    std::string        error;
    CHECK_FALSE(bundle.resolve_system_preset(config, Preset::TYPE_PRINTER, "Unknown Printer",
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
    CHECK_FALSE(error.empty());
}

namespace {

// Writes each vendor's preset cache into dir, then deletes its profile JSONs: what a release build installs.
void reduce_vendors_to_caches(const fs::path &dir, const std::vector<std::string> &vendor_ids)
{
    const std::string lib(PresetBundle::ORCA_FILAMENT_LIBRARY);
    PresetBundle      library;
    if (fs::exists(dir / (lib + ".json"))) {
        library.set_generate_vendor_caches(true);
        library.load_vendor_configs_from_json(dir.string(), lib, PresetBundle::LoadSystem,
                                              ForwardCompatibilitySubstitutionRule::EnableSilent);
    }
    for (const std::string &vendor_id : vendor_ids) {
        if (vendor_id == lib)
            continue;
        PresetBundle writer;
        writer.set_generate_vendor_caches(true);
        writer.load_vendor_configs_from_json(dir.string(), vendor_id, PresetBundle::LoadSystem,
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, &library);
    }
    for (const std::string &vendor_id : vendor_ids) {
        REQUIRE(fs::exists(dir / (vendor_id + ".opc")));
        fs::remove(dir / (vendor_id + ".json"));
        fs::remove_all(dir / vendor_id);
    }
}

// The filament library with one abstract base filament, and an "Acme" vendor whose one filament inherits it.
void write_library_and_acme_filament(const fs::path &root)
{
    const std::string lib(PresetBundle::ORCA_FILAMENT_LIBRARY);
    fs::create_directories(root / lib / "filament");
    std::ofstream((root / (lib + ".json")).string())
        << R"({"version":"1.0.0","name":")" << lib << R"(",)"
        << R"("filament_list":[{"name":"Generic PLA","sub_path":"filament/generic_pla.json"}]})";
    std::ofstream((root / lib / "filament" / "generic_pla.json").string())
        << R"({"type":"filament","name":"Generic PLA","from":"system","instantiation":"false","filament_id":"GFL99","filament_cost":"27"})";
    fs::create_directories(root / "Acme" / "filament");
    std::ofstream((root / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme","filament_list":[{"name":"Acme PLA","sub_path":"filament/pla.json"}]})";
    std::ofstream((root / "Acme" / "filament" / "pla.json").string())
        << R"({"type":"filament","name":"Acme PLA","from":"system","instantiation":"true","inherits":"Generic PLA"})";
}

} // namespace

TEST_CASE("A read-only load resolves a user preset against vendors installed as their cache alone", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir temp_dir;
    const fs::path     data   = temp_dir.path() / "data";
    const fs::path     system = data / PRESET_SYSTEM_DIR;
    ScopedDataDir      scoped_data(data);
    ScopedResourcesDir scoped_resources(temp_dir.path() / "resources");
    write_acme_printer_vendor(system, 33.);
    reduce_vendors_to_caches(system, {"Acme"});

    fs::create_directories(data / PRESET_USER_DIR / DEFAULT_USER_FOLDER_NAME / PRESET_PRINTER_NAME);
    std::ofstream((data / PRESET_USER_DIR / DEFAULT_USER_FOLDER_NAME / PRESET_PRINTER_NAME / "My Acme.json").string())
        << R"({"type":"machine","name":"My Acme","from":"User","version":"2.3.0.0","inherits":"Acme Printer","printable_height":"123"})";

    AppConfig    app_config;
    PresetBundle bundle;
    std::string  errors;
    bundle.load_presets(app_config, ForwardCompatibilitySubstitutionRule::EnableSilent, PresetBundle::PresetPreferences(),
                        &errors, true);
    CHECK(errors.empty());
    const Preset *preset = bundle.printers.find_preset("My Acme");
    REQUIRE(preset != nullptr);
    CHECK_THAT(preset->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(123., 1e-6));
    CHECK_THAT(preset->config.opt_float("extruder_clearance_dist_to_rod"), Catch::Matchers::WithinAbs(33., 1e-6));
}

TEST_CASE("A read-only load writes no preset cache", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir temp_dir;
    const fs::path     system = temp_dir.path() / "data" / PRESET_SYSTEM_DIR;
    ScopedDataDir      scoped_data(temp_dir.path() / "data");
    ScopedResourcesDir scoped_resources(temp_dir.path() / "resources");
    write_acme_printer_vendor(system, 33.);

    AppConfig    app_config;
    PresetBundle bundle;
    std::string  errors;
    bundle.load_presets(app_config, ForwardCompatibilitySubstitutionRule::EnableSilent, PresetBundle::PresetPreferences(),
                        &errors, true);
    CHECK(errors.empty());
    CHECK(bundle.printers.find_preset("Acme Printer") != nullptr);
    CHECK_FALSE(fs::exists(system / "Acme.opc"));
}

TEST_CASE("A vendor updated over the air resolves against the library installed as its cache alone", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir temp_dir;
    const fs::path     system = temp_dir.path() / "data" / PRESET_SYSTEM_DIR;
    ScopedDataDir      scoped_data(temp_dir.path() / "data");
    ScopedResourcesDir scoped_resources(temp_dir.path() / "resources");
    // System presets are found by name through the bundled profiles.
    write_library_and_acme_filament(temp_dir.path() / "resources" / PRESET_PROFILES_DIR);
    // The release install, then an update that brings Acme back as JSONs while the library stays a cache.
    write_library_and_acme_filament(system);
    reduce_vendors_to_caches(system, {PresetBundle::ORCA_FILAMENT_LIBRARY, "Acme"});
    write_library_and_acme_filament(temp_dir.path() / "update");
    fs::copy_file(temp_dir.path() / "update" / "Acme.json", system / "Acme.json");
    fs::create_directories(system / "Acme" / "filament");
    fs::copy_file(temp_dir.path() / "update" / "Acme" / "filament" / "pla.json", system / "Acme" / "filament" / "pla.json");

    SECTION("by name") {
        PresetBundle       bundle;
        DynamicPrintConfig config;
        std::string        error;
        REQUIRE(bundle.resolve_system_preset(config, Preset::TYPE_FILAMENT, "Acme PLA",
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
        CHECK_THAT(config.opt<ConfigOptionFloats>("filament_cost")->values.front(), Catch::Matchers::WithinAbs(27., 1e-6));
    }
    SECTION("by its source file") {
        PresetBundle       bundle;
        DynamicPrintConfig config;
        config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = "Generic PLA";
        std::string error;
        REQUIRE(bundle.resolve_preset_config(config, Preset::TYPE_FILAMENT, (system / "Acme" / "filament" / "pla.json").string(),
                                             ForwardCompatibilitySubstitutionRule::EnableSilent, error));
        CHECK_THAT(config.opt<ConfigOptionFloats>("filament_cost")->values.front(), Catch::Matchers::WithinAbs(27., 1e-6));
    }
}

TEST_CASE("The vendor and filament scans read the bundled vendors that ship as their cache alone", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir temp_dir;
    const fs::path     profiles = temp_dir.path() / "resources" / PRESET_PROFILES_DIR;
    ScopedResourcesDir scoped_resources(temp_dir.path() / "resources");
    const std::string  lib(PresetBundle::ORCA_FILAMENT_LIBRARY);
    fs::create_directories(profiles / lib / "filament");
    std::ofstream((profiles / (lib + ".json")).string())
        << R"({"version":"1.0.0","name":")" << lib << R"(",)"
        << R"("filament_list":[{"name":"Generic PLA","sub_path":"filament/generic_pla.json"}]})";
    std::ofstream((profiles / lib / "filament" / "generic_pla.json").string())
        << R"({"type":"filament","name":"Generic PLA","from":"system","instantiation":"false","filament_id":"GFL99"})";
    fs::create_directories(profiles / "Acme" / "machine");
    fs::create_directories(profiles / "Acme" / "filament");
    std::ofstream((profiles / "Acme.json").string())
        << R"({"version":"1.0.0","name":"Acme",)"
        << R"("machine_model_list":[{"name":"Acme One","sub_path":"machine/model.json"}],)"
        << R"("machine_list":[{"name":"Acme Printer","sub_path":"machine/printer.json"}],)"
        << R"("filament_list":[{"name":"Acme PLA","sub_path":"filament/pla.json"}]})";
    std::ofstream((profiles / "Acme" / "machine" / "model.json").string())
        << R"({"type":"machine_model","name":"Acme One","nozzle_diameter":"0.4"})";
    std::ofstream((profiles / "Acme" / "machine" / "printer.json").string())
        << R"({"type":"machine","name":"Acme Printer","from":"system","instantiation":"true","printer_model":"Acme One","printer_variant":"0.4"})";
    std::ofstream((profiles / "Acme" / "filament" / "pla.json").string())
        << R"({"type":"filament","name":"Acme PLA","from":"system","instantiation":"true","inherits":"Generic PLA","filament_id":"P0000001"})";

    auto installed = [](const PresetCollection &presets) {
        return std::count_if(presets.get_presets().begin(), presets.get_presets().end(), [](const Preset &preset) { return !preset.is_default; });
    };
    auto scan = [&installed] {
        std::vector<std::string> found;
        PresetBundle             models;
        models.load_system_models_from_json(ForwardCompatibilitySubstitutionRule::EnableSilent);
        CHECK(installed(models.printers) + installed(models.prints) + installed(models.filaments) == 0);
        for (const auto &[vendor_id, vendor] : models.vendors)
            for (const VendorProfile::PrinterModel &model : vendor.models)
                found.push_back(vendor_id + " model " + model.id);
        PresetBundle filaments;
        filaments.load_system_filaments_json(ForwardCompatibilitySubstitutionRule::EnableSilent);
        CHECK(installed(filaments.printers) + installed(filaments.prints) == 0);
        for (const Preset &preset : filaments.filaments.get_presets())
            if (!preset.is_default)
                found.push_back(preset.name + " " + preset.filament_id);
        return found;
    };
    const std::vector<std::string> expected{"Acme model Acme One", "Acme PLA P0000001"};
    REQUIRE(scan() == expected);
    reduce_vendors_to_caches(profiles, {lib, "Acme"});
    CHECK(scan() == expected);
}

namespace {

// A default preset config for type, built the way PresetBundle builds its default presets.
DynamicPrintConfig external_default_config(Preset::Type type)
{
    DynamicPrintConfig config;
    config.apply_only(static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()),
                      type == Preset::TYPE_PRINTER ? Preset::printer_options() : Preset::print_options());
    Preset::inherits(config);
    return config;
}

// A find_base callback that counts its calls and returns base.
auto base_finder(DynamicPrintConfig *base, int &calls)
{
    return [base, &calls](const std::string &) {
        ++calls;
        return base;
    };
}

} // namespace

TEST_CASE("A key missing from a project takes the default preset value when there is no base", "[Preset][ExternalPreset]")
{
    DynamicPrintConfig defaults = external_default_config(Preset::TYPE_PRINT);
    defaults.set("wall_loops", 7, true);
    const DynamicPrintConfig project;
    int calls = 0;

    const DynamicPrintConfig config = Preset::load_external_config(Preset::TYPE_PRINT, defaults, project, {"sparse_infill_density"},
                                                                   base_finder(nullptr, calls));
    CHECK(calls == 1);
    CHECK(config.opt_int("wall_loops") == 7);
}

TEST_CASE("A key missing from a project takes its base preset value", "[Preset][ExternalPreset]")
{
    DynamicPrintConfig defaults = external_default_config(Preset::TYPE_PRINT);
    defaults.set("wall_loops", 7, true);
    DynamicPrintConfig base = defaults;
    base.set("wall_loops", 5, true);
    const DynamicPrintConfig project;
    int calls = 0;

    const DynamicPrintConfig config = Preset::load_external_config(Preset::TYPE_PRINT, defaults, project, {"sparse_infill_density"},
                                                                   base_finder(&base, calls));
    CHECK(config.opt_int("wall_loops") == 5);
}

TEST_CASE("A project key listed as different keeps the project value", "[Preset][ExternalPreset]")
{
    const DynamicPrintConfig defaults = external_default_config(Preset::TYPE_PRINT);
    DynamicPrintConfig       base     = defaults;
    base.set("wall_loops", 5, true);
    DynamicPrintConfig project;
    project.set("wall_loops", 4, true);
    int calls = 0;

    const DynamicPrintConfig config = Preset::load_external_config(Preset::TYPE_PRINT, defaults, project, {"wall_loops"},
                                                                   base_finder(&base, calls));
    CHECK(config.opt_int("wall_loops") == 4);
}

TEST_CASE("A project key not listed as different is refreshed to the base value", "[Preset][ExternalPreset]")
{
    const DynamicPrintConfig defaults = external_default_config(Preset::TYPE_PRINT);
    DynamicPrintConfig       base     = defaults;
    base.set("wall_loops", 5, true);
    DynamicPrintConfig project;
    project.set("wall_loops", 4, true);
    project.set("inherits", "Base Process", true);
    std::string inherits;

    const DynamicPrintConfig config = Preset::load_external_config(Preset::TYPE_PRINT, defaults, project, {"sparse_infill_density"},
                                                                   [&base, &inherits](const std::string &name) {
                                                                       inherits = name;
                                                                       return &base;
                                                                   });
    CHECK(inherits == "Base Process");
    CHECK(config.opt_int("wall_loops") == 5);
}

TEST_CASE("An empty different settings list keeps the project values without a base", "[Preset][ExternalPreset]")
{
    DynamicPrintConfig defaults = external_default_config(Preset::TYPE_PRINT);
    defaults.set("top_shell_layers", 7, true);
    DynamicPrintConfig base = defaults;
    base.set("wall_loops", 5, true);
    base.set("top_shell_layers", 9, true);
    DynamicPrintConfig project;
    project.set("wall_loops", 4, true);
    int calls = 0;

    const DynamicPrintConfig config = Preset::load_external_config(Preset::TYPE_PRINT, defaults, project, {}, base_finder(&base, calls));
    CHECK(calls == 0);
    CHECK(config.opt_int("wall_loops") == 4);
    CHECK(config.opt_int("top_shell_layers") == 7);
}

TEST_CASE("Print-host keys are never taken from a project", "[Preset][ExternalPreset]")
{
    DynamicPrintConfig defaults = external_default_config(Preset::TYPE_PRINTER);
    defaults.set("print_host", "", true);
    defaults.set("printhost_apikey", "", true);
    DynamicPrintConfig project;
    project.set("print_host", "http://project-host", true);
    project.set("printhost_apikey", "project-key", true);
    project.set("printer_notes", "project notes", true);
    t_config_option_keys keys;
    int calls = 0;

    const DynamicPrintConfig config = Preset::load_external_config(Preset::TYPE_PRINTER, defaults, project, {"printer_notes"},
                                                                   base_finder(nullptr, calls), &keys);
    CHECK(config.opt_string("print_host").empty());
    CHECK(config.opt_string("printhost_apikey").empty());
    CHECK(config.opt_string("printer_notes") == "project notes");
    CHECK_FALSE(contains_key(keys, "print_host"));
    CHECK_FALSE(contains_key(keys, "printhost_apikey"));
    CHECK(contains_key(keys, "printer_notes"));
}

TEST_CASE("A per-variant project value maps onto its base preset's variant layout", "[Preset][ExternalPreset]")
{
    const DynamicPrintConfig defaults = external_default_config(Preset::TYPE_PRINT);
    DynamicPrintConfig       base     = defaults;
    base.set_key_value("print_extruder_id", new ConfigOptionInts({1, 1}));
    base.set_key_value("print_extruder_variant", new ConfigOptionStrings({"Direct Drive Standard", "Direct Drive High Flow"}));
    base.set_key_value("outer_wall_speed", new ConfigOptionFloats({200., 300.}));
    base.set_key_value("inner_wall_speed", new ConfigOptionFloats({250., 350.}));
    // A project saved before its printer had a High Flow variant.
    DynamicPrintConfig project;
    project.set_key_value("print_extruder_id", new ConfigOptionInts({1}));
    project.set_key_value("print_extruder_variant", new ConfigOptionStrings({"Direct Drive Standard"}));
    project.set_key_value("outer_wall_speed", new ConfigOptionFloats({100.}));
    project.set_key_value("inner_wall_speed", new ConfigOptionFloats({150.}));
    int calls = 0;

    const DynamicPrintConfig config = Preset::load_external_config(Preset::TYPE_PRINT, defaults, project, {"outer_wall_speed"},
                                                                   base_finder(&base, calls));
    CHECK(config.option<ConfigOptionStrings>("print_extruder_variant")->values ==
          std::vector<std::string>{"Direct Drive Standard", "Direct Drive High Flow"});
    // The listed key keeps the project's Standard value, and High Flow, which the project does not
    // list, takes it too, as a user preset's value does.
    check_double_vector(config.option<ConfigOptionFloats>("outer_wall_speed")->values, {100., 100.});
    check_double_vector(config.option<ConfigOptionFloats>("inner_wall_speed")->values, {250., 350.});
}

TEST_CASE("A project's different settings always keep the preset bookkeeping keys", "[Preset][ExternalPreset]")
{
    const std::set<std::string> keys = PresetBundle::project_different_keys(escape_strings_cstyle({"wall_loops", "top_shell_layers"}));
    for (const char *key : {"wall_loops", "top_shell_layers", "inherits", "print_settings_id", "filament_settings_id", "printer_settings_id"})
        CHECK(keys.count(key) == 1);
    CHECK(PresetBundle::project_different_keys(std::string()).count("inherits") == 1);
}

// A connected machine's tray is checked against the filament variant of the nozzle it feeds.
TEST_CASE("A filament's variant index follows the extruder type and nozzle volume type", "[Preset]")
{
    DynamicPrintConfig filament;
    filament.option<ConfigOptionStrings>("filament_extruder_variant", true)->values = {"Direct Drive Standard", "Direct Drive High Flow",
                                                                                       "Bowden Standard"};
    DynamicPrintConfig printer;
    printer.option<ConfigOptionEnumsGeneric>("extruder_type", true)->values = {etDirectDrive, etBowden};

    CHECK(PresetBundle::get_filament_variant_index(filament, printer, 0, nvtStandard) == 0);
    CHECK(PresetBundle::get_filament_variant_index(filament, printer, 0, nvtHighFlow) == 1);
    CHECK(PresetBundle::get_filament_variant_index(filament, printer, 1, nvtStandard) == 2);
    // the filament defines no Bowden High Flow variant
    CHECK(PresetBundle::get_filament_variant_index(filament, printer, 1, nvtHighFlow) == 0);
}

TEST_CASE("A user preset saved over by another instance while its directory loads is read again under the lock", "[Preset][Bundle][InstanceLock]")
{
    ScopedTemporaryDir   temp_dir;
    ScopedDataDir        data_dir_scope(temp_dir.path());
    RenameTestCollection coll;

    Preset &parent = add_inmemory_preset(coll, "Parent Process");
    parent.config.option<ConfigOptionFloat>("layer_height", true)->value = 0.24;
    parent.is_system = true;

    // Fewer than one batch, so every file is read before the first one is committed.
    constexpr int  children = 8;
    static_assert(children <= int(resolve_batch_size));
    const fs::path dir      = temp_dir.path() / PRESET_PRINT_NAME;
    for (int i = 0; i < children; ++ i)
        write_minimal_child(dir / ("Child " + std::to_string(i) + ".json"), "Child " + std::to_string(i), "Parent Process");

    // The first commit stands in for another instance saving every other preset after
    // they were read and before they are committed.
    std::string first;
    auto save_the_others = [&](Preset &preset) {
        if (! first.empty())
            return;
        first = preset.name;
        for (int i = 0; i < children; ++ i) {
            const std::string name = "Child " + std::to_string(i);
            if (name != first)
                std::ofstream((dir / (name + ".json")).string())
                    << R"({"type":"process","name":")" << name
                    << R"(","from":"User","version":"1.0.0","inherits":"Parent Process","layer_height":"0.3"})";
        }
    };
    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable, save_the_others);

    REQUIRE_FALSE(first.empty());
    CHECK(coll.error_count() == 0);
    for (int i = 0; i < children; ++ i) {
        const std::string name  = "Child " + std::to_string(i);
        const Preset     *child = coll.find_preset(name);
        REQUIRE(child != nullptr);
        CHECK_THAT(child->config.opt_float("layer_height"), Catch::Matchers::WithinAbs(name == first ? 0.24 : 0.3, 1e-9));
    }
}

TEST_CASE("A user preset removed by another instance while its directory loads is not installed", "[Preset][Bundle][InstanceLock]")
{
    ScopedTemporaryDir   temp_dir;
    ScopedDataDir        data_dir_scope(temp_dir.path());
    RenameTestCollection coll;

    Preset &parent = add_inmemory_preset(coll, "Parent Process");
    parent.is_system = true;

    // Fewer than one batch, so every file is read before the first one is committed.
    constexpr int  children = 8;
    static_assert(children <= int(resolve_batch_size));
    const fs::path dir      = temp_dir.path() / PRESET_PRINT_NAME;
    for (int i = 0; i < children; ++ i)
        write_minimal_child(dir / ("Child " + std::to_string(i) + ".json"), "Child " + std::to_string(i), "Parent Process");

    std::string first;
    auto remove_the_others = [&](Preset &preset) {
        if (! first.empty())
            return;
        first = preset.name;
        for (int i = 0; i < children; ++ i)
            if (const std::string name = "Child " + std::to_string(i); name != first)
                fs::remove(dir / (name + ".json"));
    };
    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable, remove_the_others);

    REQUIRE_FALSE(first.empty());
    CHECK(coll.error_count() == 0);
    CHECK(coll.size() == 3); // the default preset, the parent and the first child
    CHECK(coll.find_preset(first) != nullptr);
}

TEST_CASE("Without the instance lock a user preset loads but its file is not written back", "[Preset][Bundle][InstanceLock]")
{
    ScopedTemporaryDir temp_dir;
    ScopedDataDir      data_dir_scope(temp_dir.path());
    // A directory where the lock file belongs, so the lock cannot be taken.
    fs::create_directories(fs::path(user_presets_lock_path()));
    PresetBundle       bundle;
    const fs::path     file = temp_dir.path() / PRESET_FILAMENT_NAME / "My PLA @Test Printer.json";
    write_preset_with_inherits(bundle.filaments.default_preset().config, file, "My PLA @Test Printer", std::string());
    const std::string before = read_file(file);

    PresetsConfigSubstitutions substitutions;
    bundle.filaments.load_presets(temp_dir.path().string(), PRESET_FILAMENT_NAME, substitutions,
                                  ForwardCompatibilitySubstitutionRule::EnableSilent);

    const Preset *preset = bundle.filaments.find_preset("My PLA @Test Printer");
    REQUIRE(preset != nullptr);
    CHECK(preset->config.option<ConfigOptionStrings>("compatible_printers")->values == std::vector<std::string>{ "Test Printer" });
    CHECK(read_file(file) == before);
}

#ifndef _WIN32
// File permissions stop reading only on POSIX.
TEST_CASE("A user preset that cannot be read under the instance lock is counted and preserved", "[Preset][Bundle][InstanceLock]")
{
    if (::geteuid() == 0)
        SKIP("file permissions do not stop root");
    ScopedTemporaryDir   temp_dir;
    ScopedDataDir        data_dir_scope(temp_dir.path());
    RenameTestCollection coll;

    Preset &parent = add_inmemory_preset(coll, "Parent Process");
    parent.is_system = true;
    const fs::path file = temp_dir.path() / PRESET_PRINT_NAME / "Unreadable.json";
    write_minimal_child(file, "Unreadable", "Parent Process");
    fs::permissions(file, fs::no_perms);

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable);

    CHECK(coll.error_count() == 1);
    CHECK(coll.find_preset("Unreadable") == nullptr);
    CHECK(fs::exists(file));
}
#endif

#ifndef _WIN32
// Creating a symlink needs no privilege only on POSIX.
TEST_CASE("A user preset that is a symlink to itself is counted and preserved while the rest still load", "[Preset][Bundle][InstanceLock]")
{
    ScopedTemporaryDir   temp_dir;
    ScopedDataDir        data_dir_scope(temp_dir.path());
    RenameTestCollection coll;

    Preset &parent = add_inmemory_preset(coll, "Parent Process");
    parent.is_system = true;
    const fs::path dir = temp_dir.path() / PRESET_PRINT_NAME;
    write_minimal_child(dir / "Good A.json", "Good A", "Parent Process");
    write_minimal_child(dir / "Good B.json", "Good B", "Parent Process");
    const fs::path loop = dir / "Loop.json";
    fs::create_symlink(loop.filename(), loop);

    PresetsConfigSubstitutions substitutions;
    REQUIRE_NOTHROW(coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                                      ForwardCompatibilitySubstitutionRule::Disable));

    CHECK(coll.error_count() == 1);
    CHECK(coll.find_preset("Good A") != nullptr);
    CHECK(coll.find_preset("Good B") != nullptr);
    CHECK(coll.find_preset("Loop") == nullptr);
    boost::system::error_code ec;
    CHECK(fs::symlink_status(loop, ec).type() == fs::symlink_file);
}
#endif

#ifndef _WIN32
// Creating a symlink needs no privilege only on POSIX.
TEST_CASE("A user preset symlinked to a missing target is counted but the link is kept", "[Preset][Bundle][InstanceLock]")
{
    ScopedTemporaryDir   temp_dir;
    ScopedDataDir        data_dir_scope(temp_dir.path());
    RenameTestCollection coll;

    const fs::path dir  = temp_dir.path() / PRESET_PRINT_NAME;
    const fs::path link = dir / "Linked.json";
    fs::create_directories(dir);
    fs::create_symlink(temp_dir.path() / "unmounted" / "Linked.json", link);

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable);

    CHECK(coll.error_count() == 1);
    CHECK(coll.find_preset("Linked") == nullptr);
    boost::system::error_code ec;
    CHECK(fs::symlink_status(link, ec).type() == fs::symlink_file);
}
#endif

#ifndef _WIN32
// The read-only bit on a directory stops file creation only on POSIX.
TEST_CASE("A user filament whose derived compatible printer cannot be written back still loads with the failure counted", "[Preset][Bundle]")
{
    if (::geteuid() == 0)
        SKIP("a read-only directory does not stop root");
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    const fs::path     dir  = temp_dir.path() / PRESET_FILAMENT_NAME;
    const fs::path     file = dir / "My PLA @Test Printer.json";
    write_preset_with_inherits(bundle.filaments.default_preset().config, file, "My PLA @Test Printer", std::string());
    const std::string before = read_file(file);

    fs::permissions(file, fs::owner_read);
    fs::permissions(dir, fs::owner_read | fs::owner_exe);
    PresetsConfigSubstitutions substitutions;
    bundle.filaments.load_presets(temp_dir.path().string(), PRESET_FILAMENT_NAME, substitutions,
                                  ForwardCompatibilitySubstitutionRule::EnableSilent);
    // Restored before any assertion, so a failure never leaves an unremovable directory behind.
    fs::permissions(dir, fs::owner_all);
    fs::permissions(file, fs::owner_read | fs::owner_write);

    const Preset *preset = bundle.filaments.find_preset("My PLA @Test Printer");
    REQUIRE(preset != nullptr);
    CHECK(preset->config.option<ConfigOptionStrings>("compatible_printers")->values == std::vector<std::string>{ "Test Printer" });
    CHECK(bundle.filaments.error_count() == 1);
    CHECK(read_file(file) == before);
}
#endif

namespace {

// A filament collection that exposes the rename map update, which PresetBundle runs after loading system presets.
struct RenameTestFilaments : public PresetCollection
{
    RenameTestFilaments()
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(),
                           static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()))
    {}
    using PresetCollection::update_map_system_profile_renamed;
};

// A system filament preset that lists the given printers and is known by the given former names.
void add_system_filament(PresetCollection &filaments, const std::string &name, std::vector<std::string> printers,
                         std::vector<std::string> renamed_from = {})
{
    add_inmemory_preset(filaments, name).is_system = true;
    filaments.find_preset(name)->config.option<ConfigOptionStrings>("compatible_printers", true)->values = std::move(printers);
    set_renamed_from(filaments, name, std::move(renamed_from));
}

// A user filament preset file as the settings tab saves it: only its diff, so unless extra sets
// compatible_printers, the printer list comes from the parent.
fs::path write_user_filament(const fs::path &dir, const std::string &name, const std::string &inherits, const std::string &extra = {})
{
    const fs::path file = dir / PRESET_FILAMENT_NAME / (name + ".json");
    fs::create_directories(file.parent_path());
    std::ofstream(file.string()) << R"({"type":"filament","name":")" << name << R"(","from":"User","version":"1.0.0","inherits":")"
                                 << inherits << '"' << extra << '}';
    return file;
}

void load_user_filaments(PresetCollection &filaments, const fs::path &dir)
{
    PresetsConfigSubstitutions substitutions;
    filaments.load_presets(dir.string(), PRESET_FILAMENT_NAME, substitutions, ForwardCompatibilitySubstitutionRule::EnableSilent);
}

const std::string k1_parent     = "Generic PETG @Creality K1-all";
const std::string k1_old_parent = "Creality Generic PETG @K1-all";

} // namespace

TEST_CASE("User filaments made against an older release that lost printers their narrowed system parent listed are found", "[Preset][Bundle]")
{
    ScopedTemporaryDir  temp_dir;
    RenameTestFilaments filaments;
    add_system_filament(filaments, k1_parent, { "Creality K1C 0.6 nozzle" }, { k1_old_parent });
    filaments.update_map_system_profile_renamed();
    write_user_filament(temp_dir.path(), "Old PETG", k1_old_parent);
    write_user_filament(temp_dir.path(), "New PETG", k1_parent);
    write_user_filament(temp_dir.path(), "Own list PETG", k1_old_parent, R"(,"compatible_printers":["Creality K1C 0.6 nozzle"])");
    write_user_filament(temp_dir.path(), "Narrowed PETG", k1_old_parent, R"(,"compatible_printers":["Creality K1C 0.8 nozzle"])");
    write_user_filament(temp_dir.path(), "Empty list PETG", k1_old_parent, R"(,"compatible_printers":[])");
    load_user_filaments(filaments, temp_dir.path());

    // The map is keyed by the parent's old name, which only the file still holds: a preset made against the
    // parent's current name is left alone, as is one whose file sets compatible_printers at all, whether to the
    // parent's list, to other printers or to an empty list. A printer the parent still lists is not reported again.
    const std::vector<LegacyUserFilamentPreset> legacy_presets =
        filaments.legacy_user_filament_presets({ { k1_old_parent, { "Creality K1C 0.4 nozzle", "Creality K1C 0.6 nozzle" } } });
    REQUIRE(legacy_presets.size() == 1);
    CHECK(legacy_presets[0].preset == "Old PETG");
    CHECK(legacy_presets[0].parent == k1_parent);
    CHECK(legacy_presets[0].inherits == k1_old_parent);
    CHECK(legacy_presets[0].printers == std::vector<std::string>{ "Creality K1C 0.4 nozzle" });
    CHECK(legacy_presets[0].file == (temp_dir.path() / PRESET_FILAMENT_NAME / "Old PETG.json").string());
    CHECK(legacy_presets[0].compatible_printers == std::vector<std::string>{ "Creality K1C 0.6 nozzle", "Creality K1C 0.4 nozzle" });
}

TEST_CASE("Migrating a user filament backs up the user folder to a zip and writes the legacy printers to its file", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    ScopedDataDir      data(temp_dir.path());
    const fs::path     user_dir = temp_dir.path() / PRESET_USER_DIR / "default";
    const fs::path     file     = write_user_filament(user_dir, "My PETG", k1_parent);
    const std::string  original = read_file(file);
    PresetBundle       bundle;
    add_system_filament(bundle.filaments, k1_parent, { "Creality K1C 0.6 nozzle" });
    load_user_filaments(bundle.filaments, user_dir);
    const std::map<std::string, std::vector<std::string>> map{ { k1_parent, { "Creality K1C 0.4 nozzle" } } };
    const std::vector<LegacyUserFilamentPreset> legacy_presets = bundle.filaments.legacy_user_filament_presets(map);
    REQUIRE(legacy_presets.size() == 1);

    const PresetBundle::LegacyUserFilamentPresetMigration migration = bundle.migrate_legacy_user_filament_presets(legacy_presets);
    const std::string &backup = migration.backup;
    CHECK(migration.locked);
    REQUIRE_FALSE(backup.empty());
    CHECK(std::regex_match(fs::path(backup).filename().string(), std::regex("filament_preset_migration_\\d{8}T\\d{6}Z_backup\\.zip")));
    CHECK(migration.failed.empty());
    const fs::path extracted = temp_dir.path() / "extracted";
    REQUIRE(extract_archive_confined(backup, extracted.string()));
    CHECK(read_file(extracted / PRESET_USER_DIR / "default" / PRESET_FILAMENT_NAME / "My PETG.json") == original);

    // Reloaded from disk, the preset carries both printers itself and needs no further migration.
    PresetBundle reloaded;
    add_system_filament(reloaded.filaments, k1_parent, { "Creality K1C 0.6 nozzle" });
    load_user_filaments(reloaded.filaments, user_dir);
    const std::vector<std::string> expected{ "Creality K1C 0.6 nozzle", "Creality K1C 0.4 nozzle" };
    CHECK(reloaded.filaments.find_preset("My PETG")->config.option<ConfigOptionStrings>("compatible_printers")->values == expected);
    CHECK(reloaded.filaments.legacy_user_filament_presets(map).empty());
    // The file now sets its own list, so the migration found earlier no longer applies to it.
    CHECK(reloaded.migrate_legacy_user_filament_presets(legacy_presets).failed == std::vector<std::string>{ "My PETG" });
}

TEST_CASE("Migrating a user filament keeps the old name of its renamed parent", "[Preset][Bundle]")
{
    ScopedTemporaryDir  temp_dir;
    RenameTestFilaments filaments;
    add_system_filament(filaments, k1_parent, { "Creality K1C 0.6 nozzle" }, { k1_old_parent });
    filaments.update_map_system_profile_renamed();
    const fs::path file = write_user_filament(temp_dir.path(), "My PETG", k1_old_parent);
    load_user_filaments(filaments, temp_dir.path());

    const std::vector<LegacyUserFilamentPreset> legacy_presets =
        filaments.legacy_user_filament_presets({ { k1_old_parent, { "Creality K1C 0.4 nozzle" } } });
    REQUIRE(legacy_presets.size() == 1);
    REQUIRE(PresetCollection::write_legacy_user_filament_preset(legacy_presets[0]));
    // An older release knows the parent only by its old name.
    const std::string saved = read_file(file);
    CHECK(saved.find("\"inherits\": \"" + k1_old_parent + "\"") != std::string::npos);
    CHECK(saved.find("Creality K1C 0.4 nozzle") != std::string::npos);
}

TEST_CASE("Migrating a user filament leaves a file another instance changed after it was found", "[Preset][Bundle]")
{
    ScopedTemporaryDir  temp_dir;
    RenameTestFilaments filaments;
    add_system_filament(filaments, k1_parent, { "Creality K1C 0.6 nozzle" });
    const fs::path file = write_user_filament(temp_dir.path(), "My PETG", k1_parent);
    load_user_filaments(filaments, temp_dir.path());
    const std::vector<LegacyUserFilamentPreset> legacy_presets =
        filaments.legacy_user_filament_presets({ { k1_parent, { "Creality K1C 0.4 nozzle" } } });
    REQUIRE(legacy_presets.size() == 1);
    CHECK(legacy_presets[0].inherits == k1_parent);
    const auto check_file_left_alone = [&]() {
        const std::string edited = read_file(file);
        CHECK_FALSE(PresetCollection::write_legacy_user_filament_preset(legacy_presets[0]));
        CHECK(read_file(file) == edited);
    };

    SECTION("to set its own printers") {
        write_user_filament(temp_dir.path(), "My PETG", k1_parent, R"(,"compatible_printers":["Creality K1C 0.8 nozzle"])");
        check_file_left_alone();
    }
    SECTION("to inherit another parent") {
        write_user_filament(temp_dir.path(), "My PETG", "Generic PETG @System");
        check_file_left_alone();
    }
}

TEST_CASE("Migrating user filaments backs up and writes nothing while it can not take the user presets lock", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    ScopedDataDir      data(temp_dir.path());
    const fs::path     user_dir = temp_dir.path() / PRESET_USER_DIR / "default";
    const fs::path     file     = write_user_filament(user_dir, "My PETG", k1_parent);
    const std::string  original = read_file(file);
    PresetBundle       bundle;
    add_system_filament(bundle.filaments, k1_parent, { "Creality K1C 0.6 nozzle" });
    load_user_filaments(bundle.filaments, user_dir);
    const std::vector<LegacyUserFilamentPreset> legacy_presets =
        bundle.filaments.legacy_user_filament_presets({ { k1_parent, { "Creality K1C 0.4 nozzle" } } });
    REQUIRE(legacy_presets.size() == 1);

    // A folder in the lock file's place can not be opened as the lock; a fresh data dir, since loading has
    // already opened the lock file of the first one. The backup is taken before the lock, then one hold covers
    // every write, so a lock held elsewhere is one outcome, not a failure per preset.
    const fs::path other_data = temp_dir.path() / "data";
    fs::create_directories(other_data / PRESET_USER_DIR);
    ScopedDataDir data_for_migration(other_data);
    fs::create_directories(fs::path(user_presets_lock_path()));
    const PresetBundle::LegacyUserFilamentPresetMigration migration = bundle.migrate_legacy_user_filament_presets(legacy_presets);
    CHECK_FALSE(migration.backup.empty());
    CHECK_FALSE(migration.locked);
    CHECK(migration.failed.empty());
    CHECK(read_file(file) == original);
}

TEST_CASE("Applying a migration adds the printers to the list the preset holds now and keeps a pending cloud sync", "[Preset][Bundle]")
{
    ScopedTemporaryDir  temp_dir;
    RenameTestFilaments filaments;
    add_system_filament(filaments, k1_parent, { "Creality K1C 0.6 nozzle" });
    write_user_filament(temp_dir.path(), "My PETG", k1_parent);
    load_user_filaments(filaments, temp_dir.path());
    const std::vector<LegacyUserFilamentPreset> legacy_presets =
        filaments.legacy_user_filament_presets({ { k1_parent, { "Creality K1C 0.4 nozzle" } } });
    REQUIRE(legacy_presets.size() == 1);

    // Between detection and the write, the cloud sync gave the preset a newer list that is still to be saved.
    Preset *preset = filaments.find_preset("My PETG", false, true);
    preset->config.option<ConfigOptionStrings>("compatible_printers", true)->values = { "Creality K1C 0.8 nozzle" };
    preset->setting_id = "GFSA01";
    preset->sync_info  = "save";
    filaments.apply_legacy_user_filament_presets(legacy_presets);
    CHECK(preset->config.option<ConfigOptionStrings>("compatible_printers")->values ==
          std::vector<std::string>{ "Creality K1C 0.8 nozzle", "Creality K1C 0.4 nozzle" });
    CHECK(preset->sync_info == "save");
}

TEST_CASE("Migrating the selected user filament keeps a printer list edit pending in the settings tab", "[Preset][Bundle]")
{
    ScopedTemporaryDir  temp_dir;
    RenameTestFilaments filaments;
    add_system_filament(filaments, k1_parent, { "Creality K1C 0.6 nozzle" });
    write_user_filament(temp_dir.path(), "My PETG", k1_parent);
    load_user_filaments(filaments, temp_dir.path());
    REQUIRE(filaments.select_preset_by_name("My PETG", true));
    const std::vector<LegacyUserFilamentPreset> legacy_presets =
        filaments.legacy_user_filament_presets({ { k1_parent, { "Creality K1C 0.4 nozzle" } } });
    REQUIRE(legacy_presets.size() == 1);
    const std::vector<std::string> migrated{ "Creality K1C 0.6 nozzle", "Creality K1C 0.4 nozzle" };
    auto edited_printers = [&filaments]() -> std::vector<std::string> & {
        return filaments.get_edited_preset().config.option<ConfigOptionStrings>("compatible_printers", true)->values;
    };

    std::vector<std::string> expected_edited = migrated;
    bool                     expected_dirty  = false;
    // An unedited list follows the saved one, an edited list stays as edited.
    const bool edited = GENERATE(false, true);
    CAPTURE(edited);
    if (edited) {
        edited_printers() = { "Creality K1C 0.8 nozzle" };
        expected_edited   = edited_printers();
        expected_dirty    = true;
    }
    REQUIRE(PresetCollection::write_legacy_user_filament_preset(legacy_presets[0]));
    filaments.apply_legacy_user_filament_presets(legacy_presets);
    // find_preset() returns the edited copy of the selected preset unless asked for the real one.
    CHECK(filaments.find_preset("My PETG", false, true)->config.option<ConfigOptionStrings>("compatible_printers")->values == migrated);
    CHECK(edited_printers() == expected_edited);
    // What marks the project as having unsaved preset changes.
    CHECK(filaments.saved_is_dirty() == expected_dirty);
}

namespace {

// The settings a file sliced on another machine carries: print, printer and filament presets this
// bundle does not have installed.
DynamicPrintConfig sender_config(size_t filament_count)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.opt<ConfigOptionFloats>("filament_diameter")->values.assign(filament_count, 1.75);
    config.opt<ConfigOptionStrings>("filament_colour")->values.assign(filament_count, "#FF0000");
    Preset::normalize(config);
    config.opt_string("print_settings_id", true)   = "Sender Process";
    config.opt_string("printer_settings_id", true) = "Sender Printer";
    std::vector<std::string> &filaments = config.option<ConfigOptionStrings>("filament_settings_id", true)->values;
    for (size_t i = 0; i < filament_count; ++i)
        filaments.push_back("Sender Filament " + std::to_string(i + 1));
    return config;
}

size_t project_preset_count(const PresetBundle &bundle)
{
    size_t count = 0;
    for (const PresetCollection *presets : std::initializer_list<const PresetCollection *>{ &bundle.prints, &bundle.filaments, &bundle.printers })
        count += std::count_if(presets->begin(), presets->end(), [](const Preset &preset) { return preset.is_project_embedded; });
    return count;
}

size_t files_under(const fs::path &dir)
{
    size_t count = 0;
    for (const fs::directory_entry &entry : fs::recursive_directory_iterator(dir))
        count += fs::is_regular_file(entry.path());
    return count;
}

} // namespace

TEST_CASE("Presets a G-code names but the receiver lacks load as temporary project presets", "[Preset][Bundle]")
{
    // A G-code's settings select presets the way a .gcode.3mf's do, without adding to the user's library.
    const std::string source = GENERATE("part.gcode", "part.gcode.3mf");
    CAPTURE(source);
    ScopedTemporaryDir dir;
    ScopedDataDir      data(dir.path());
    PresetBundle       bundle;
    bundle.update_user_presets_directory(DEFAULT_USER_FOLDER_NAME);

    bundle.load_config_model(source, sender_config(1));

    for (const PresetCollection *presets : std::initializer_list<const PresetCollection *>{ &bundle.prints, &bundle.filaments, &bundle.printers }) {
        CAPTURE(presets->get_selected_preset_name());
        CHECK(presets->get_selected_preset().is_project_embedded);
    }
    CHECK(files_under(dir.path()) == 0);

    AppConfig app_config;
    bundle.reset_project_embedded_presets(app_config);
    CHECK(project_preset_count(bundle) == 0);
}

TEST_CASE("Restoring a selection undoes an import that failed part-way", "[Preset][Bundle]")
{
    ScopedTemporaryDir dir;
    ScopedDataDir      data(dir.path());
    PresetBundle       bundle;
    bundle.update_user_presets_directory(DEFAULT_USER_FOLDER_NAME);
    add_inmemory_preset(bundle.prints, "My Process");
    add_inmemory_preset(bundle.prints, "Sender Process");
    // The file names an installed but hidden process, which the import makes visible.
    bundle.prints.find_preset("Sender Process", false, true)->is_visible = false;
    REQUIRE(bundle.prints.select_preset_by_name("My Process", true));
    // An unsaved edit that the saved baseline already holds, as new_project leaves it.
    bundle.prints.get_edited_preset().config.opt_float("layer_height") = 0.12;
    bundle.prints.update_dirty();
    bundle.prints.update_saved_preset_from_current_preset();
    REQUIRE(bundle.prints.get_edited_preset().is_dirty);
    REQUIRE_FALSE(bundle.prints.saved_is_dirty());

    const std::string              printer_before   = bundle.printers.get_selected_preset_name();
    const std::vector<std::string> filaments_before = bundle.filament_presets;
    const DynamicPrintConfig       project_before   = bundle.project_config;
    const std::optional<PresetBundle::Selection> previous = bundle.selection();
    REQUIRE(previous);

    // Two filaments, one with a per-filament list the filament split cannot read: the load throws after
    // the print and printer presets are selected.
    DynamicPrintConfig config = sender_config(2);
    config.option<ConfigOptionStrings>("filament_dev_ams_drying_ams_limitations", true)->values.clear();
    REQUIRE_THROWS_AS(bundle.load_config_model("part.gcode", std::move(config)), ConfigurationError);
    REQUIRE(bundle.prints.get_selected_preset_name() == "Sender Process");

    bundle.restore_selection(*previous);

    CHECK(bundle.prints.get_selected_preset_name() == "My Process");
    CHECK_THAT(bundle.prints.get_edited_preset().config.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.12, 1e-9));
    CHECK(bundle.prints.get_edited_preset().is_dirty);
    CHECK_FALSE(bundle.prints.saved_is_dirty());
    CHECK_FALSE(bundle.prints.find_preset("Sender Process", false, true)->is_visible);
    CHECK(bundle.printers.get_selected_preset_name() == printer_before);
    CHECK_FALSE(bundle.printers.saved_is_dirty());
    CHECK(bundle.filament_presets == filaments_before);
    CHECK(bundle.project_config == project_before);
    CHECK(project_preset_count(bundle) == 0);
}

TEST_CASE("A selection is not taken while project presets are loaded", "[Preset][Bundle]")
{
    // Restoring drops every project-embedded preset, which would lose those of the project loaded now.
    ScopedTemporaryDir dir;
    ScopedDataDir      data(dir.path());
    PresetBundle       bundle;
    bundle.update_user_presets_directory(DEFAULT_USER_FOLDER_NAME);
    bundle.load_config_model("project.3mf", sender_config(1));
    REQUIRE(project_preset_count(bundle) > 0);

    CHECK_FALSE(bundle.selection());
}

TEST_CASE("Selections reach the app config only while no export blocker lives", "[Preset][Bundle]")
{
    PresetBundle bundle;
    AppConfig    app_config;
    {
        PresetBundle::SelectionExportBlocker blocker(bundle);
        bundle.export_selections(app_config);
        CHECK(app_config.get("presets", PRESET_PRINTER_NAME).empty());
    }
    bundle.export_selections(app_config);
    CHECK(app_config.get("presets", PRESET_PRINTER_NAME) == bundle.printers.get_selected_preset_name());
}

TEST_CASE("An empty choice list in a G-code's settings keeps the value it had before the file was read", "[Preset][Bundle]")
{
    // A G-code written by a tool rather than from presets can leave nozzle_volume_type empty, and the settings
    // tabs index it per extruder. A blank text list is a value of its own and stays blank.
    const DynamicPrintConfig block = DynamicPrintConfig::full_print_config();
    ScopedTemporaryFile      file(".gcode");
    {
        std::ofstream os(file.string());
        os << "; generated by OrcaSlicer\n; CONFIG_BLOCK_START\n";
        for (const std::string &key : block.keys())
            if (key != "nozzle_volume_type" && key != "filament_multi_colour")
                os << "; " << key << " = " << block.opt_serialize(key) << '\n';
        os << "; nozzle_volume_type = \n; filament_multi_colour = \n; CONFIG_BLOCK_END\n";
        REQUIRE(os.good());
    }

    PresetBundle bundle;
    bundle.project_config.set_deserialize_strict("nozzle_volume_type", "High Flow");
    bundle.project_config.option<ConfigOptionStrings>("filament_multi_colour", true)->values = { "#FF0000 #0000FF" };
    ConfigSubstitutions      substitutions;
    const DynamicPrintConfig config = bundle.config_from_gcode(file.string(), ForwardCompatibilitySubstitutionRule::Enable, substitutions);

    CHECK(config.opt_serialize("nozzle_volume_type") == "High Flow");
    CHECK(config.option<ConfigOptionStrings>("filament_multi_colour")->values.empty());
}

TEST_CASE("A disabled filament override is saved and reloaded column by column", "[Preset][Bundle]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;

    Preset &parent = add_inmemory_preset(bundle.filaments, "Parent PLA @System");
    parent.config.option<ConfigOptionStrings>("filament_extruder_variant", true)->values = { "Direct Drive Standard", "Direct Drive High Flow" };
    parent.config.option<ConfigOptionPercentsNullable>("filament_retract_before_wipe", true)->values = { 100., 100. };
    parent.config.option<ConfigOptionFloatsNullable>("filament_flow_ratio", true)->values = { 1., 1. };

    // The child turns the override off on the first variant and changes a plain option on the second.
    const fs::path file = data_dir.tmp.path() / PRESET_FILAMENT_NAME / "Child PLA.json";
    Preset         child(Preset::TYPE_FILAMENT, "Child PLA");
    child.file    = file.string();
    child.version = *Semver::parse("1.0.0");
    child.config  = parent.config;
    child.config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = parent.name;
    child.config.option<ConfigOptionPercentsNullable>("filament_retract_before_wipe")->set_at_to_nil(0);
    child.config.option<ConfigOptionFloatsNullable>("filament_flow_ratio")->values = { 1., 1.1 };
    REQUIRE(child.save(&parent.config));

    // On disk the override keeps every column, so its nil can only mean "off"; a plain
    // option still stores nil for the columns that match the parent.
    DynamicPrintConfig                 saved;
    std::map<std::string, std::string> key_values;
    std::string                        reason;
    saved.load_from_json(file.string(), ForwardCompatibilitySubstitutionRule::EnableSilent, key_values, reason);
    REQUIRE(reason.empty());
    CHECK(saved.opt_serialize("filament_retract_before_wipe") == "nil,100%");
    CHECK(saved.opt_serialize("filament_flow_ratio") == "nil,1.1");

    PresetsConfigSubstitutions substitutions;
    bundle.filaments.load_presets(data_dir.tmp.path().string(), PRESET_FILAMENT_NAME, substitutions,
                                  ForwardCompatibilitySubstitutionRule::EnableSilent);
    const Preset *loaded = bundle.filaments.find_preset("Child PLA");
    REQUIRE(loaded != nullptr);
    CHECK(loaded->config.opt_serialize("filament_retract_before_wipe") == "nil,100%");
    CHECK(loaded->config.opt_serialize("filament_flow_ratio") == "1,1.1");
}

TEST_CASE("A printer preset saved against its parent keeps its plugin manifest under printer_plugins", "[Preset][Bundle][plugins]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;
    ConfigBase::set_resolve_capability_fn([](const std::string& name, const std::string& type) {
        return name.empty() ? std::string() : name + ";;" + type;
    });

    Preset &parent = add_inmemory_preset(bundle.printers, "Parent Printer @System");

    // The manifest in memory is stale (it matches the parent's), so only the plugin-backed option is in the diff.
    const fs::path file = data_dir.tmp.path() / PRESET_PRINTER_NAME / "Child Printer.json";
    Preset         child(Preset::TYPE_PRINTER, "Child Printer");
    child.file    = file.string();
    child.version = *Semver::parse("1.0.0");
    child.config  = parent.config;
    child.config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = parent.name;
    child.config.option<ConfigOptionString>("printer_agent", true)->value       = "agent";
    const bool saved_ok = child.save(&parent.config);
    ConfigBase::set_resolve_capability_fn(nullptr);
    REQUIRE(saved_ok);

    // "plugins" would be dropped as a key printer presets do not have.
    DynamicPrintConfig                 saved;
    std::map<std::string, std::string> key_values;
    std::string                        reason;
    saved.load_from_json(file.string(), ForwardCompatibilitySubstitutionRule::EnableSilent, key_values, reason);
    REQUIRE(reason.empty());
    CHECK(saved.option("plugins") == nullptr);
    REQUIRE(saved.option<ConfigOptionStrings>("printer_plugins") != nullptr);
    CHECK(saved.option<ConfigOptionStrings>("printer_plugins")->values == std::vector<std::string>{"agent;;printer-connection"});
}

namespace {
// Installs a capability resolver for the duration of a test, cleared on teardown so a failing
// REQUIRE does not leak it into the cases that assert the no-resolver behavior.
struct ScopedPluginResolver {
    explicit ScopedPluginResolver(std::function<std::string(std::string, std::string)> fn)
        { ConfigBase::set_resolve_capability_fn(std::move(fn)); }
    ~ScopedPluginResolver() { ConfigBase::set_resolve_capability_fn(nullptr); }
};
} // namespace

TEST_CASE("A printer preset saved against its parent keeps the plugin manifest it inherits", "[Preset][Bundle][plugins]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;
    // The parent's asset pack resolves to the reference its manifest already holds.
    ScopedPluginResolver resolver([](const std::string& name, const std::string& type) {
        if (name == "PEI Plate")
            return std::string("PackA;8f3c0000-0000-4000-8000-0000000000aa;PEI Plate");
        return name + ";;" + type;
    });

    Preset& parent = add_inmemory_preset(bundle.printers, "Parent Printer @System");
    parent.config.option<ConfigOptionStrings>("printer_asset_plugins", true)->values = {"PEI Plate"};
    parent.config.option<ConfigOptionStrings>("printer_plugins", true)->values = {"PackA;8f3c0000-0000-4000-8000-0000000000aa;PEI Plate"};
    parent.config.option<ConfigOptionString>("bed_custom_model", true)->value =
        "orcacloud-asset/8f3c0000-0000-4000-8000-0000000000aa/plate.stl";

    // The child changes only printer_agent, so the asset pack is not in the diff against the parent.
    const fs::path file = data_dir.tmp.path() / PRESET_PRINTER_NAME / "Child Printer.json";
    Preset         child(Preset::TYPE_PRINTER, "Child Printer");
    child.file    = file.string();
    child.version = *Semver::parse("1.0.0");
    child.config  = parent.config;
    child.config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = parent.name;
    child.config.option<ConfigOptionString>("printer_agent", true)->value       = "agent";
    REQUIRE(child.save(&parent.config));

    DynamicPrintConfig                 saved;
    std::map<std::string, std::string> key_values;
    std::string                        reason;
    saved.load_from_json(file.string(), ForwardCompatibilitySubstitutionRule::EnableSilent, key_values, reason);
    REQUIRE(reason.empty());
    // Both the inherited asset pack and the agent this preset adds; the first alone would be dropped
    // when the file is loaded against its parent.
    REQUIRE(saved.option<ConfigOptionStrings>("printer_plugins") != nullptr);
    CHECK(saved.option<ConfigOptionStrings>("printer_plugins")->values ==
          std::vector<std::string>{"agent;;printer-connection", "PackA;8f3c0000-0000-4000-8000-0000000000aa;PEI Plate"});
}

TEST_CASE("save_current_preset runs the before-save hook on the config it stores", "[Preset][Bundle]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;
    // Gives the collection its folder, where the saved preset is written.
    fs::create_directories(data_dir.tmp.path() / PRESET_PRINTER_NAME);
    PresetsConfigSubstitutions substitutions;
    bundle.printers.load_presets(data_dir.tmp.path().string(), PRESET_PRINTER_NAME, substitutions,
                                 ForwardCompatibilitySubstitutionRule::EnableSilent);
    add_inmemory_preset(bundle.printers, "Parent Printer");
    REQUIRE(bundle.printers.select_preset_by_name("Parent Printer", true));

    std::string selected_name;
    PresetCollection::set_before_save_fn([&selected_name](Preset::Type type, DynamicPrintConfig& config, const DynamicPrintConfig& selected) {
        if (type == Preset::TYPE_PRINTER)
            config.option<ConfigOptionStrings>("printer_asset_plugins", true)->values = {"derived"};
        selected_name = selected.opt_string("printer_settings_id");
    });
    bundle.printers.get_edited_preset().config.option<ConfigOptionString>("printer_settings_id", true)->value = "Parent Printer";
    bundle.printers.get_selected_preset().config.option<ConfigOptionString>("printer_settings_id", true)->value = "Parent Printer";
    bundle.printers.save_current_preset("Child Printer");
    PresetCollection::set_before_save_fn(nullptr);

    const Preset* saved = bundle.printers.find_preset("Child Printer");
    REQUIRE(saved != nullptr);
    CHECK(saved->config.option<ConfigOptionStrings>("printer_asset_plugins")->values == std::vector<std::string>{"derived"});
    // The saved preset is selected again, so the edited copy carries the derived value and is not dirty.
    CHECK(bundle.printers.get_edited_preset().config.option<ConfigOptionStrings>("printer_asset_plugins")->values ==
          std::vector<std::string>{"derived"});
    CHECK_FALSE(bundle.printers.current_is_dirty());
    CHECK(selected_name == "Parent Printer");
}

TEST_CASE("A printer preset written before printer_plugins keeps its legacy plugins manifest", "[Preset][Bundle][plugins]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;

    // What a build before the printer manifest key wrote: the printer's plugin references under the
    // process preset's "plugins", which is not a printer option.
    DynamicPrintConfig legacy(bundle.printers.default_preset().config);
    legacy.option<ConfigOptionString>("printer_settings_id", true)->value = "Legacy Printer";
    legacy.option<ConfigOptionString>("printer_agent", true)->value        = "moonraker";
    legacy.set_key_value("plugins", new ConfigOptionStrings{"Moonraker Agent;8f3c0000-0000-4000-8000-000000000000;moonraker"});
    const fs::path file = data_dir.tmp.path() / PRESET_PRINTER_NAME / "Legacy Printer.json";
    fs::create_directories(file.parent_path());
    legacy.save_to_json(file.string(), "Legacy Printer", "User", "1.0.0");

    PresetsConfigSubstitutions substitutions;
    bundle.printers.load_presets(data_dir.tmp.path().string(), PRESET_PRINTER_NAME, substitutions,
                                 ForwardCompatibilitySubstitutionRule::EnableSilent);

    const Preset* loaded = bundle.printers.find_preset("Legacy Printer");
    REQUIRE(loaded != nullptr);
    // Renamed rather than reported as an incorrect key and dropped, so the notice for a plugin that is
    // not installed here still has the reference it needs.
    CHECK(bundle.printers.error_count() == 0);
    CHECK(loaded->config.option("plugins") == nullptr);
    REQUIRE(loaded->config.option<ConfigOptionStrings>("printer_plugins") != nullptr);
    CHECK(loaded->config.option<ConfigOptionStrings>("printer_plugins")->values ==
          std::vector<std::string>{"Moonraker Agent;8f3c0000-0000-4000-8000-000000000000;moonraker"});
}

TEST_CASE("A printer preset inheriting its parent keeps a legacy plugins manifest", "[Preset][Bundle][plugins]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;

    Preset& parent = add_inmemory_preset(bundle.printers, "Parent Printer");
    parent.is_system = true;
    parent.config.option<ConfigOptionStrings>("printer_plugins", true)->values = {"Parent Agent;1111;agent"};

    // A child written before the printer manifest key existed: its own references sit under the process
    // preset's "plugins", and there is no printer_plugins key to carry them past the parent merge.
    DynamicPrintConfig legacy(bundle.printers.default_preset().config);
    legacy.option<ConfigOptionString>("printer_settings_id", true)->value = "Legacy Child";
    legacy.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value  = parent.name;
    legacy.option<ConfigOptionString>("printer_agent", true)->value        = "agent";
    legacy.erase("printer_plugins");
    legacy.set_key_value("plugins", new ConfigOptionStrings{"Legacy Agent;9a7d0000-0000-4000-8000-000000000000;agent"});
    const fs::path file = data_dir.tmp.path() / PRESET_PRINTER_NAME / "Legacy Child.json";
    fs::create_directories(file.parent_path());
    legacy.save_to_json(file.string(), "Legacy Child", "User", "1.0.0");

    PresetsConfigSubstitutions substitutions;
    bundle.printers.load_presets(data_dir.tmp.path().string(), PRESET_PRINTER_NAME, substitutions,
                                 ForwardCompatibilitySubstitutionRule::EnableSilent);

    const Preset* loaded = bundle.printers.find_preset("Legacy Child");
    REQUIRE(loaded != nullptr);
    CHECK(bundle.printers.error_count() == 0);
    CHECK(loaded->config.option("plugins") == nullptr);
    // Merged with the parent's manifest: the child file only holds the references it added.
    REQUIRE(loaded->config.option<ConfigOptionStrings>("printer_plugins") != nullptr);
    CHECK(loaded->config.option<ConfigOptionStrings>("printer_plugins")->values ==
          std::vector<std::string>{"Parent Agent;1111;agent", "Legacy Agent;9a7d0000-0000-4000-8000-000000000000;agent"});
}

TEST_CASE("Preset::reload keeps a legacy plugins manifest of an inheriting printer preset", "[Preset][Bundle][plugins]")
{
    ScopedPresetDataDir data_dir;
    PresetBundle        bundle;

    Preset& parent = add_inmemory_preset(bundle.printers, "Parent Printer");
    parent.is_system = true;
    parent.config.option<ConfigOptionStrings>("printer_plugins", true)->values = {"Parent Agent;1111;agent"};

    DynamicPrintConfig legacy(bundle.printers.default_preset().config);
    legacy.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = parent.name;
    legacy.option<ConfigOptionString>("printer_agent", true)->value        = "agent";
    legacy.erase("printer_plugins");
    legacy.set_key_value("plugins", new ConfigOptionStrings{"Legacy Agent;9a7d0000-0000-4000-8000-000000000000;agent"});

    Preset child(Preset::TYPE_PRINTER, "Legacy Child");
    child.file = (data_dir.tmp.path() / PRESET_PRINTER_NAME / "Legacy Child.json").string();
    fs::create_directories(fs::path(child.file).parent_path());
    legacy.save_to_json(child.file, "Legacy Child", "User", "1.0.0");

    child.reload(parent);

    CHECK(child.config.option("plugins") == nullptr);
    REQUIRE(child.config.option<ConfigOptionStrings>("printer_plugins") != nullptr);
    CHECK(child.config.option<ConfigOptionStrings>("printer_plugins")->values ==
          std::vector<std::string>{"Parent Agent;1111;agent", "Legacy Agent;9a7d0000-0000-4000-8000-000000000000;agent"});
}

TEST_CASE("The cloud diff force-emits a disabled override only where the cloud would fill a value in", "[Preset][Bundle]")
{
    PresetBundle bundle;
    add_inmemory_preset(bundle.filaments, "Parent PLA @System");
    Preset &child = add_inmemory_preset(bundle.filaments, "Child PLA", "Parent PLA @System");
    // Every override is nil in both parent and child, so none is in the plain diff.
    std::map<std::string, std::string> key_values;
    REQUIRE(bundle.filaments.get_differed_values_to_update(child, key_values) >= 0);
    // Retract Before Wipe defaults to 100%: an absent key would come back as 100%, so nil is sent.
    CHECK(key_values.count("filament_retract_before_wipe") == 1);
    CHECK(key_values["filament_retract_before_wipe"] == "nil");
    // An ironing override defaults to nil: an absent key stays nil, so it is not sent.
    CHECK(key_values.count("filament_ironing_flow") == 0);
}

// A system printer preset, a user printer model, and user presets of that model, as files in a
// user folder. See docs/HLSD/user-printer-presets.md.
namespace {

Preset &add_system_printer(PresetBundle &bundle, const std::string &name, const std::string &variant, const std::string &start_gcode)
{
    Preset &system = add_inmemory_preset(bundle.printers, name);
    system.is_system = true;
    system.config.set_key_value("printer_model", new ConfigOptionString("Test Printer"));
    system.config.set_key_value("printer_variant", new ConfigOptionString(variant));
    system.config.set_key_value("machine_start_gcode", new ConfigOptionString(start_gcode));
    system.config.set_key_value("printable_height", new ConfigOptionFloat(250));
    system.config.set_key_value("nozzle_diameter", new ConfigOptionFloats{std::stod(variant)});
    return system;
}

void write_json(const fs::path &file, const std::string &json)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file.string()) << json;
}

void write_user_printer_model(const fs::path &user_dir, const std::string &name, const std::string &values)
{
    write_json(user_dir / PRESET_PRINTER_NAME / USER_PRINTER_MODEL_DIR / (name + ".json"),
               R"({"type":"machine_model","name":")" + name + R"(","from":"User","version":"1.0.0","inherits":"Test Printer")" + values + "}");
}

void write_user_printer_variant(const fs::path &user_dir, const std::string &name, const std::string &inherits, const std::string &model,
                                const std::string &values = {})
{
    write_json(user_dir / PRESET_PRINTER_NAME / (name + ".json"),
               R"({"type":"machine","name":")" + name + R"(","from":"User","version":"1.0.0","inherits":")" + inherits +
                   R"(","printer_settings_id":")" + name + R"(","user_printer_model":")" + model + "\"" + values + "}");
}

void load_user_printers(PresetBundle &bundle, const fs::path &user_dir)
{
    PresetsConfigSubstitutions substitutions;
    bundle.printers.load_presets(user_dir.string(), PRESET_PRINTER_NAME, substitutions, ForwardCompatibilitySubstitutionRule::Disable);
}

nlohmann::json read_json(const std::string &file)
{
    boost::nowide::ifstream in(file);
    return nlohmann::json::parse(in);
}

} // namespace

TEST_CASE("A user printer preset takes its model's values over its system parent's and its own over both", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");

    write_user_printer_model(temp_dir.path(), "My Printer", R"(,"machine_start_gcode":"MODEL","printable_height":"300")");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.6 nozzle", "Test Printer 0.6 nozzle", "My Printer", R"(,"printable_height":"275")");
    load_user_printers(bundle, temp_dir.path());

    REQUIRE(bundle.printers.find_user_printer_model("My Printer") != nullptr);
    // The model is not a preset: nothing lists or selects it.
    CHECK(bundle.printers.find_preset("My Printer") == nullptr);

    const Preset *small = bundle.printers.find_preset("My Printer 0.4 nozzle");
    const Preset *large = bundle.printers.find_preset("My Printer 0.6 nozzle");
    REQUIRE(small != nullptr);
    REQUIRE(large != nullptr);
    CHECK(small->config.opt_string("machine_start_gcode") == "MODEL");
    CHECK(large->config.opt_string("machine_start_gcode") == "MODEL");
    CHECK_THAT(small->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(300., 1e-9));
    CHECK_THAT(large->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(275., 1e-9));
    // Each keeps its own system parent, and with it the system printer model and nozzle size.
    CHECK(small->inherits() == "Test Printer 0.4 nozzle");
    CHECK(large->config.opt_string("printer_variant") == "0.6");
    CHECK(large->config.opt_string("printer_model") == "Test Printer");
    CHECK(bundle.printers.user_printer_variants("My Printer").size() == 2);
}

TEST_CASE("A user printer preset whose model is missing loads with its parent's values and keeps the link", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    load_user_printers(bundle, temp_dir.path());

    const Preset *preset = bundle.printers.find_preset("My Printer 0.4 nozzle");
    REQUIRE(preset != nullptr);
    CHECK(preset->config.opt_string("machine_start_gcode") == "SYSTEM 0.4");
    CHECK(preset->user_printer_model() == "My Printer");
}

TEST_CASE("Saving a user printer preset writes only what differs from its parent under its model", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    write_user_printer_model(temp_dir.path(), "My Printer", R"(,"machine_start_gcode":"MODEL")");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    load_user_printers(bundle, temp_dir.path());

    REQUIRE(bundle.printers.select_preset_by_name("My Printer 0.4 nozzle", true));
    bundle.printers.get_edited_preset().config.set_key_value("printable_height", new ConfigOptionFloat(280));
    bundle.printers.save_current_preset("My Printer 0.4 nozzle");

    const nlohmann::json saved = read_json(bundle.printers.get_selected_preset().file);
    CHECK(saved.value("printable_height", "") == "280");
    CHECK(saved.value("user_printer_model", "") == "My Printer");
    CHECK(saved.value("inherits", "") == "Test Printer 0.4 nozzle");
    // The start G-code is the model's, so the preset does not repeat it.
    CHECK_FALSE(saved.contains("machine_start_gcode"));

    // Loaded again, the preset has the model's value and its own.
    PresetBundle reloaded;
    add_system_printer(reloaded, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    load_user_printers(reloaded, temp_dir.path());
    const Preset *preset = reloaded.printers.find_preset("My Printer 0.4 nozzle");
    REQUIRE(preset != nullptr);
    CHECK(preset->config.opt_string("machine_start_gcode") == "MODEL");
    CHECK_THAT(preset->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(280., 1e-9));
}

TEST_CASE("A nozzle change on a user printer stays among that printer's own nozzle sizes", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    add_system_printer(bundle, "Test Printer 0.8 nozzle", "0.8", "SYSTEM 0.8");
    write_user_printer_model(temp_dir.path(), "My Printer", "");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    write_user_printer_variant(temp_dir.path(), "Big nozzle", "Test Printer 0.6 nozzle", "My Printer");
    load_user_printers(bundle, temp_dir.path());
    REQUIRE(bundle.printers.select_preset_by_name("My Printer 0.4 nozzle", true));

    CHECK(bundle.printers.diameters_of_selected_printer() == std::vector<std::string>{"0.4", "0.6"});
    const Preset *large = bundle.get_similar_printer_preset({}, "0.6");
    REQUIRE(large != nullptr);
    CHECK(large->name == "Big nozzle");
    // The system printer has a 0.8 nozzle, this user printer does not.
    CHECK(bundle.get_similar_printer_preset({}, "0.8") == nullptr);
}

TEST_CASE("A nozzle picked on a user printer is that printer's, not another user printer's of the same system model", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    add_system_printer(bundle, "Test Printer 0.8 nozzle", "0.8", "SYSTEM 0.8");
    // The other printer's presets come first by name.
    for (const std::string printer : {"A Printer", "My Printer"})
        write_user_printer_model(temp_dir.path(), printer, "");
    write_user_printer_variant(temp_dir.path(), "A Printer 0.6 nozzle", "Test Printer 0.6 nozzle", "A Printer");
    write_user_printer_variant(temp_dir.path(), "A Printer 0.8 nozzle", "Test Printer 0.8 nozzle", "A Printer");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.6 nozzle", "Test Printer 0.6 nozzle", "My Printer");
    load_user_printers(bundle, temp_dir.path());
    REQUIRE(bundle.printers.select_preset_by_name("My Printer 0.4 nozzle", true));

    const Preset *large = bundle.get_printer_preset_of_variant("0.6");
    REQUIRE(large != nullptr);
    CHECK(large->name == "My Printer 0.6 nozzle");
    // The other user printer and the system printer have a 0.8 nozzle, this printer does not.
    CHECK(bundle.get_printer_preset_of_variant("0.8") == nullptr);
}
TEST_CASE("Several presets of one nozzle size of a user printer are listed and picked by their names", "[Preset][Bundle]")
{
    using Nozzles = std::vector<std::pair<std::string, std::string>>;
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    write_user_printer_model(temp_dir.path(), "My Printer", "");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.6 nozzle", "Test Printer 0.6 nozzle", "My Printer");
    load_user_printers(bundle, temp_dir.path());
    REQUIRE(bundle.printers.select_preset_by_name("My Printer 0.4 nozzle", true));

    // One preset per size: the sizes, as a system printer lists them.
    CHECK(bundle.user_printer_nozzles("My Printer") == Nozzles{{"0.4", "My Printer 0.4 nozzle"}, {"0.6", "My Printer 0.6 nozzle"}});

    // The 0.4 nozzle saved under two more names stays in the printer.
    bundle.printers.save_current_preset("My Printer 0.4 hardened");
    bundle.printers.save_current_preset("Steel");
    for (const std::string name : {"My Printer 0.4 hardened", "Steel"}) {
        const Preset *saved = bundle.printers.find_preset(name);
        REQUIRE(saved != nullptr);
        CHECK(saved->user_printer_model() == "My Printer");
        CHECK(saved->inherits() == "Test Printer 0.4 nozzle");
        CHECK(read_json(saved->file).value("user_printer_model", "") == "My Printer");
    }
    CHECK(bundle.printers.diameters_of_selected_printer() == std::vector<std::string>{"0.4", "0.6"});
    CHECK(bundle.user_printer_nozzles("My Printer") == Nozzles{{"0.4 Steel", "Steel"},
                                                                 {"0.4 hardened", "My Printer 0.4 hardened"},
                                                                 {"0.4 nozzle", "My Printer 0.4 nozzle"},
                                                                 {"0.6", "My Printer 0.6 nozzle"}});

    // An entry picks its preset. The size alone picks the selected preset of that size, else the one named after it.
    REQUIRE(bundle.printers.select_preset_by_name("My Printer 0.6 nozzle", true));
    const auto picked = [&bundle](const std::string &entry) {
        const Preset *preset = bundle.get_printer_preset_of_variant(entry);
        return preset != nullptr ? preset->name : std::string();
    };
    CHECK(picked("0.4 hardened") == "My Printer 0.4 hardened");
    CHECK(picked("0.4 Steel") == "Steel");
    CHECK(picked("0.4") == "My Printer 0.4 nozzle");
    REQUIRE(bundle.printers.select_preset_by_name("Steel", true));
    CHECK(picked("0.4") == "Steel");
    CHECK(picked("0.6") == "My Printer 0.6 nozzle");
}

TEST_CASE("A printer-wide change saved to a user printer's model reaches every nozzle size", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    write_user_printer_model(temp_dir.path(), "My Printer", R"(,"machine_start_gcode":"MODEL")");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.6 nozzle", "Test Printer 0.6 nozzle", "My Printer", R"(,"printable_height":"275")");
    load_user_printers(bundle, temp_dir.path());
    const std::string small_file = bundle.printers.find_preset("My Printer 0.4 nozzle")->file;
    const std::string model_file = bundle.printers.find_user_printer_model("My Printer")->file;

    REQUIRE(bundle.printers.select_preset_by_name("My Printer 0.4 nozzle", true));
    bundle.printers.get_edited_preset().config.set_key_value("machine_start_gcode", new ConfigOptionString("NEW"));
    bundle.printers.get_edited_preset().config.set_key_value("printable_height", new ConfigOptionFloat(310));
    REQUIRE(bundle.printers.save_edited_to_user_printer_model());

    const Preset *small = bundle.printers.find_preset("My Printer 0.4 nozzle", false, true);
    const Preset *large = bundle.printers.find_preset("My Printer 0.6 nozzle", false, true);
    CHECK(small->config.opt_string("machine_start_gcode") == "NEW");
    CHECK(large->config.opt_string("machine_start_gcode") == "NEW");
    CHECK_THAT(small->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(310., 1e-9));
    // The larger nozzle set its own height, which the printer-wide value does not replace.
    CHECK_THAT(large->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(275., 1e-9));
    CHECK_FALSE(bundle.printers.current_is_dirty());

    const nlohmann::json model = read_json(model_file);
    CHECK(model.value("machine_start_gcode", "") == "NEW");
    CHECK(model.value("printable_height", "") == "310");
    CHECK(model.value("inherits", "") == "Test Printer");
    // The values are the model's alone: the nozzle size's file does not repeat them.
    CHECK_FALSE(read_json(small_file).contains("machine_start_gcode"));

    // Set back to the system preset's value, a setting is no longer the model's.
    bundle.printers.get_edited_preset().config.set_key_value("machine_start_gcode", new ConfigOptionString("SYSTEM 0.4"));
    REQUIRE(bundle.printers.save_edited_to_user_printer_model());
    CHECK_FALSE(read_json(model_file).contains("machine_start_gcode"));
    CHECK(large->config.opt_string("machine_start_gcode") == "SYSTEM 0.6");
}

TEST_CASE("A printer-wide value of a setting the nozzle size sets itself is saved to the printer and leaves the nozzle size as it is", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    write_user_printer_model(temp_dir.path(), "My Printer", R"(,"printable_height":"300")");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer", R"(,"printable_height":"275")");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.6 nozzle", "Test Printer 0.6 nozzle", "My Printer");
    load_user_printers(bundle, temp_dir.path());
    PresetCollection &printers = bundle.printers;
    REQUIRE(printers.select_preset_by_name("My Printer 0.4 nozzle", true));

    // Edited as one nozzle size, every setting is the preset's.
    CHECK(printers.printer_wide_values("printable_height") == nullptr);

    printers.edit_printer_wide_values(true);
    CHECK(printers.printer_wide_values("machine_start_gcode") == nullptr);
    REQUIRE(printers.printer_wide_values("printable_height") != nullptr);
    CHECK_THAT(printers.printer_wide_values("printable_height")->opt_float("printable_height"), Catch::Matchers::WithinAbs(300., 1e-9));
    CHECK_FALSE(printers.current_is_dirty());

    printers.printer_wide_values("printable_height")->set_key_value("printable_height", new ConfigOptionFloat(320));
    CHECK(printers.current_is_dirty());
    CHECK(printers.current_dirty_options(true) == std::vector<std::string>{"printable_height"});
    // What is sliced keeps the nozzle size's own value.
    CHECK_THAT(printers.get_edited_preset().config.opt_float("printable_height"), Catch::Matchers::WithinAbs(275., 1e-9));

    SECTION("discarded, the printer keeps its value") {
        printers.discard_current_changes();
        CHECK_FALSE(printers.current_is_dirty());
        CHECK_THAT(printers.printer_wide_values("printable_height")->opt_float("printable_height"), Catch::Matchers::WithinAbs(300., 1e-9));
    }
    SECTION("reverted by its key, the printer keeps its value") {
        printers.set_printer_wide_values(printers.selected_config_in_scope(), {"printable_height", "machine_start_gcode"});
        CHECK_FALSE(printers.current_is_dirty());
        CHECK(printers.printer_wide_values("machine_start_gcode") == nullptr);
    }
    SECTION("another preset selected, the edit is gone") {
        REQUIRE(printers.select_preset_by_name("My Printer 0.6 nozzle", true));
        CHECK_FALSE(printers.current_is_dirty());
        CHECK(printers.printer_wide_values("printable_height") == nullptr);
    }
    SECTION("saved, it reaches the nozzle sizes that do not set it") {
        const std::string model_file = bundle.printers.find_user_printer_model("My Printer")->file;
        REQUIRE(bundle.printers.save_edited_to_user_printer_model());
        CHECK_FALSE(printers.current_is_dirty());
        CHECK(read_json(model_file).value("printable_height", "") == "320");
        const Preset *small = printers.find_preset("My Printer 0.4 nozzle", false, true);
        const Preset *large = printers.find_preset("My Printer 0.6 nozzle", false, true);
        CHECK_THAT(small->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(275., 1e-9));
        CHECK_THAT(large->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(320., 1e-9));
        CHECK(read_json(small->file).value("printable_height", "") == "275");
        CHECK_THAT(printers.printer_wide_values("printable_height")->opt_float("printable_height"), Catch::Matchers::WithinAbs(320., 1e-9));
    }
}

TEST_CASE("A user printer made of a system printer keeps the edits in its model or in its nozzle size", "[Preset][Bundle]")
{
    const bool         changes_to_model = GENERATE(true, false);
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    load_user_printers(bundle, temp_dir.path());

    REQUIRE(bundle.printers.select_preset_by_name("Test Printer 0.4 nozzle", true));
    bundle.printers.get_edited_preset().config.set_key_value("machine_start_gcode", new ConfigOptionString("MINE"));
    REQUIRE(bundle.printers.create_user_printer("My Printer", "My Printer 0.4 nozzle", changes_to_model));

    const Preset *model = bundle.printers.find_user_printer_model("My Printer");
    REQUIRE(model != nullptr);
    CHECK(model->inherits() == "Test Printer");
    const Preset &preset = bundle.printers.get_selected_preset();
    CHECK(preset.name == "My Printer 0.4 nozzle");
    CHECK(preset.inherits() == "Test Printer 0.4 nozzle");
    CHECK(preset.user_printer_model() == "My Printer");
    CHECK(preset.config.opt_string("machine_start_gcode") == "MINE");
    CHECK(preset.file == (temp_dir.path() / PRESET_PRINTER_NAME / "My Printer 0.4 nozzle.json").make_preferred().string());
    CHECK(read_json(model->file).contains("machine_start_gcode") == changes_to_model);
    CHECK(read_json(preset.file).contains("machine_start_gcode") == !changes_to_model);
    // A second printer cannot take the name.
    CHECK_FALSE(bundle.printers.create_user_printer("My Printer", "Another 0.4 nozzle", changes_to_model));
}

TEST_CASE("A nozzle size added to a user printer starts from the system preset of that size under the printer's model", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    add_system_printer(bundle, "Test Printer 0.8 nozzle", "0.8", "SYSTEM 0.8");
    write_user_printer_model(temp_dir.path(), "My Printer", R"(,"printable_height":"300")");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    load_user_printers(bundle, temp_dir.path());

    CHECK(bundle.printers.addable_user_printer_variants("My Printer") == std::vector<std::string>{"0.6", "0.8"});

    const Preset *large = bundle.printers.add_user_printer_variant("My Printer", "0.6");
    REQUIRE(large != nullptr);
    CHECK(large->name == "My Printer 0.6 nozzle");
    CHECK(large->inherits() == "Test Printer 0.6 nozzle");
    CHECK(large->config.opt_string("machine_start_gcode") == "SYSTEM 0.6");
    CHECK_THAT(large->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(300., 1e-9));
    // Nothing but the links is its own.
    const nlohmann::json saved = read_json(large->file);
    CHECK_FALSE(saved.contains("printable_height"));
    CHECK_FALSE(saved.contains("machine_start_gcode"));
    CHECK(saved.value("user_printer_model", "") == "My Printer");
    // The size is there now.
    CHECK(bundle.printers.add_user_printer_variant("My Printer", "0.6") == nullptr);

    // A size the system printer does not have: 0.5 is as near to 0.4 as to 0.6, and takes the larger.
    const Preset *custom = bundle.printers.add_user_printer_variant("My Printer", "0.5");
    REQUIRE(custom != nullptr);
    CHECK(custom->inherits() == "Test Printer 0.6 nozzle");
    CHECK(custom->config.opt_string("printer_variant") == "0.5");
    check_double_vector(custom->config.option<ConfigOptionFloats>("nozzle_diameter")->values, {0.5});
    CHECK(bundle.printers.addable_user_printer_variants("My Printer") == std::vector<std::string>{"0.8"});
}

TEST_CASE("Deleting a user printer removes its model and the presets of its nozzle sizes", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    write_user_printer_model(temp_dir.path(), "My Printer", "");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.6 nozzle", "Test Printer 0.6 nozzle", "My Printer");
    load_user_printers(bundle, temp_dir.path());
    const std::string model_file = bundle.printers.find_user_printer_model("My Printer")->file;
    const std::string small_file = bundle.printers.find_preset("My Printer 0.4 nozzle")->file;
    REQUIRE(bundle.printers.select_preset_by_name("Test Printer 0.6 nozzle", true));

    bundle.printers.delete_user_printer("My Printer");

    CHECK(bundle.printers.find_user_printer_model("My Printer") == nullptr);
    CHECK(bundle.printers.find_preset("My Printer 0.4 nozzle") == nullptr);
    CHECK(bundle.printers.find_preset("My Printer 0.6 nozzle") == nullptr);
    CHECK_FALSE(fs::exists(model_file));
    CHECK_FALSE(fs::exists(small_file));
    // The selection is still the preset it was.
    CHECK(bundle.printers.get_selected_preset_name() == "Test Printer 0.6 nozzle");
}

TEST_CASE("Renaming a user printer renames its model and the presets named after it and keeps their values", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    write_user_printer_model(temp_dir.path(), "My Printer", R"(,"machine_start_gcode":"MODEL")");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer");
    write_user_printer_variant(temp_dir.path(), "Big nozzle", "Test Printer 0.6 nozzle", "My Printer", R"(,"printable_height":"310")");
    load_user_printers(bundle, temp_dir.path());
    const std::string old_model_file = bundle.printers.find_user_printer_model("My Printer")->file;
    const std::string old_small_file = bundle.printers.find_preset("My Printer 0.4 nozzle")->file;
    REQUIRE(bundle.printers.select_preset_by_name("My Printer 0.4 nozzle", true));

    std::vector<std::pair<std::string, std::string>> renames;
    REQUIRE(bundle.printers.rename_user_printer_model("My Printer", "Workshop", &renames) == 2);

    // Only the preset named after the printer is renamed.
    REQUIRE(renames.size() == 1);
    CHECK(renames.front().first == "My Printer 0.4 nozzle");
    CHECK(renames.front().second == "Workshop 0.4 nozzle");
    CHECK(bundle.printers.find_user_printer_model("My Printer") == nullptr);
    REQUIRE(bundle.printers.find_user_printer_model("Workshop") != nullptr);
    CHECK_FALSE(fs::exists(old_model_file));
    CHECK_FALSE(fs::exists(old_small_file));
    CHECK(bundle.printers.find_preset("My Printer 0.4 nozzle") == nullptr);
    CHECK(bundle.printers.get_selected_preset_name() == "Workshop 0.4 nozzle");

    // Both nozzle sizes follow the printer and keep its values and their own.
    const Preset *small = bundle.printers.find_preset("Workshop 0.4 nozzle");
    const Preset *big   = bundle.printers.find_preset("Big nozzle");
    REQUIRE(small != nullptr);
    REQUIRE(big != nullptr);
    CHECK(small->user_printer_model() == "Workshop");
    CHECK(big->user_printer_model() == "Workshop");
    CHECK(small->config.opt_string("machine_start_gcode") == "MODEL");
    CHECK(big->config.opt_string("machine_start_gcode") == "MODEL");
    CHECK_THAT(big->config.opt_float("printable_height"), Catch::Matchers::WithinAbs(310., 1e-9));

    // The files say the same after a reload.
    PresetBundle reloaded;
    add_system_printer(reloaded, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(reloaded, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    load_user_printers(reloaded, temp_dir.path());
    REQUIRE(reloaded.printers.find_preset("Workshop 0.4 nozzle") != nullptr);
    CHECK(reloaded.printers.find_preset("Workshop 0.4 nozzle")->config.opt_string("machine_start_gcode") == "MODEL");
    REQUIRE(reloaded.printers.find_preset("Big nozzle") != nullptr);
    CHECK(reloaded.printers.find_preset("Big nozzle")->user_printer_model() == "Workshop");
    CHECK(read_json(reloaded.printers.find_preset("Big nozzle")->file).count("machine_start_gcode") == 0);
}

namespace {

// A user printer preset as it is saved without a user printer model.
void write_flat_user_printer(const fs::path &user_dir, const std::string &name, const std::string &inherits, const std::string &values)
{
    write_json(user_dir / PRESET_PRINTER_NAME / (name + ".json"),
               R"({"type":"machine","name":")" + name + R"(","from":"User","version":"1.0.0","inherits":")" + inherits +
                   R"(","printer_settings_id":")" + name + "\"" + values + "}");
}

} // namespace

TEST_CASE("User printer presets of one name convert to one printer that holds what they set alike", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(bundle, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    write_flat_user_printer(temp_dir.path(), "Workshop 0.4 nozzle", "Test Printer 0.4 nozzle",
                            R"(,"machine_start_gcode":"MINE","printable_height":"280")");
    write_flat_user_printer(temp_dir.path(), "Workshop 0.6 nozzle", "Test Printer 0.6 nozzle",
                            R"(,"machine_start_gcode":"MINE","printable_height":"310")");
    write_flat_user_printer(temp_dir.path(), "Test Printer 0.4 nozzle - Copy", "Test Printer 0.4 nozzle", R"(,"printable_height":"300")");
    load_user_printers(bundle, temp_dir.path());

    const std::vector<FlatUserPrinter> flat_printers = bundle.printers.flat_user_printers("Copy");
    REQUIRE(flat_printers.size() == 2);
    const auto workshop = std::find_if(flat_printers.begin(), flat_printers.end(), [](const FlatUserPrinter &printer) { return printer.name == "Workshop"; });
    const auto copy     = std::find_if(flat_printers.begin(), flat_printers.end(), [](const FlatUserPrinter &printer) { return printer.name == "Test Printer - Copy"; });
    REQUIRE(workshop != flat_printers.end());
    REQUIRE(copy != flat_printers.end());
    CHECK(workshop->system_model == "Test Printer");
    CHECK(workshop->presets.size() == 2);
    CHECK(copy->presets == std::vector<std::string>{"Test Printer 0.4 nozzle - Copy"});

    const DynamicPrintConfig small_before = bundle.printers.find_preset("Workshop 0.4 nozzle")->config;
    const DynamicPrintConfig big_before   = bundle.printers.find_preset("Workshop 0.6 nozzle")->config;
    CHECK(bundle.printers.convert_flat_user_printers(flat_printers).empty());

    // The printer holds the start G-code both nozzle sizes set alike, and not the height they set apart.
    const Preset *model = bundle.printers.find_user_printer_model("Workshop");
    REQUIRE(model != nullptr);
    CHECK(model->inherits() == "Test Printer");
    CHECK(model->config.opt_string("machine_start_gcode") == "MINE");
    CHECK_FALSE(model->config.has("printable_height"));
    const nlohmann::json small_file = read_json(bundle.printers.find_preset("Workshop 0.4 nozzle")->file);
    CHECK(small_file.count("machine_start_gcode") == 0);
    CHECK(small_file.at("user_printer_model") == "Workshop");
    CHECK(small_file.at("inherits") == "Test Printer 0.4 nozzle");
    // A printer of one nozzle size holds what the system presets do not set per nozzle.
    const Preset *copy_model = bundle.printers.find_user_printer_model("Test Printer - Copy");
    REQUIRE(copy_model != nullptr);
    CHECK(copy_model->config.has("printable_height"));

    // Nothing is left to convert, and the presets resolve to what they were.
    CHECK(bundle.printers.flat_user_printers("Copy").empty());
    PresetBundle reloaded;
    add_system_printer(reloaded, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    add_system_printer(reloaded, "Test Printer 0.6 nozzle", "0.6", "SYSTEM 0.6");
    load_user_printers(reloaded, temp_dir.path());
    const Preset *small = reloaded.printers.find_preset("Workshop 0.4 nozzle");
    const Preset *big   = reloaded.printers.find_preset("Workshop 0.6 nozzle");
    REQUIRE(small != nullptr);
    REQUIRE(big != nullptr);
    // Compared as written: a value read back from a file is the nearest one to what was written.
    auto changed_settings = [](const Preset &preset, const DynamicPrintConfig &before) {
        std::vector<std::string> changed;
        for (const std::string &key : preset.config.diff(before))
            if (key != "user_printer_model" && preset.config.opt_serialize(key) != before.opt_serialize(key))
                changed.push_back(key);
        return changed;
    };
    CHECK(changed_settings(*small, small_before).empty());
    CHECK(changed_settings(*big, big_before).empty());
    CHECK(small->user_printer_model() == "Workshop");
    CHECK(big->user_printer_model() == "Workshop");
}

TEST_CASE("What a user printer preset hands out holds its printer's settings and not the link to it", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    ScopedTemporaryDir export_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    write_user_printer_model(temp_dir.path(), "My Printer", R"(,"machine_start_gcode":"MODEL")");
    write_user_printer_variant(temp_dir.path(), "My Printer 0.4 nozzle", "Test Printer 0.4 nozzle", "My Printer", R"(,"printable_height":"310")");
    load_user_printers(bundle, temp_dir.path());
    Preset *preset = bundle.printers.find_preset("My Printer 0.4 nozzle");
    REQUIRE(preset != nullptr);

    // The file to export is a copy that resolves against the system preset alone.
    const std::string exported = bundle.printers.standalone_file(*preset, export_dir.path().string());
    REQUIRE_FALSE(exported.empty());
    CHECK(exported != preset->file);
    const nlohmann::json json = read_json(exported);
    CHECK(json.at("inherits") == "Test Printer 0.4 nozzle");
    CHECK(json.at("machine_start_gcode") == "MODEL");
    CHECK(json.count("printable_height") == 1);
    CHECK(json.count("user_printer_model") == 0);
    // The preset's own file is left as it is.
    CHECK(read_json(preset->file).count("machine_start_gcode") == 0);

    // The values synced hold the printer's settings too.
    std::map<std::string, std::string> synced;
    bundle.printers.get_differed_values_to_update(*preset, synced);
    REQUIRE(synced.count("machine_start_gcode") == 1);
    CHECK(synced.at("machine_start_gcode") == "MODEL");

    // A preset without a user printer is exported by its own file.
    CHECK(bundle.printers.standalone_file(*bundle.printers.find_preset("Test Printer 0.4 nozzle"), export_dir.path().string()) ==
          bundle.printers.find_preset("Test Printer 0.4 nozzle")->file);
}

TEST_CASE("A saved user printer preset joins a user printer and keeps its settings", "[Preset][Bundle]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle       bundle;
    add_system_printer(bundle, "Test Printer 0.4 nozzle", "0.4", "SYSTEM 0.4");
    write_flat_user_printer(temp_dir.path(), "Workshop 0.4 nozzle", "Test Printer 0.4 nozzle", R"(,"machine_start_gcode":"MINE")");
    load_user_printers(bundle, temp_dir.path());

    REQUIRE(bundle.printers.add_preset_to_user_printer("Workshop 0.4 nozzle", "Workshop"));

    // The printer is made for its first nozzle size, from the system printer the preset is based on.
    const Preset *model = bundle.printers.find_user_printer_model("Workshop");
    REQUIRE(model != nullptr);
    CHECK(model->inherits() == "Test Printer");
    CHECK(fs::exists(model->file));
    const Preset *preset = bundle.printers.find_preset("Workshop 0.4 nozzle");
    CHECK(preset->user_printer_model() == "Workshop");
    CHECK(preset->config.opt_string("machine_start_gcode") == "MINE");
    CHECK(read_json(preset->file).at("user_printer_model") == "Workshop");
    CHECK(read_json(preset->file).at("machine_start_gcode") == "MINE");

    // A preset that does not exist joins nothing, and leaves no printer behind.
    CHECK_FALSE(bundle.printers.add_preset_to_user_printer("No such preset", "Other"));
    CHECK(bundle.printers.find_user_printer_model("Other") == nullptr);
}

// Mixed nozzle sizes: filament_diameter_map is a per-filament project array like filament_colour,
// so adding and deleting filaments must keep each size with its filament.
TEST_CASE("Filament nozzle sizes follow their filaments when filaments are added or deleted", "[Preset][Bundle][MultiNozzle]")
{
    PresetBundle bundle;
    bundle.set_num_filaments(3, std::string("#FF0000"));
    bundle.project_config.option<ConfigOptionStrings>("filament_diameter_map", true)->values = {"0.4", "0.8", "0.6"};

    bundle.update_num_filaments(1);
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_diameter_map")->values == std::vector<std::string>{"0.4", "0.6"});

    bundle.set_num_filaments(4, std::string("#00FF00"));
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_diameter_map")->values ==
          std::vector<std::string>{"0.4", "0.6", "", ""});
}

TEST_CASE("Preset::normalize keeps a filament past the printer's nozzle count", "[Preset]")
{
    // Five filaments on a four-nozzle printer: a fifth filament_settings_id cut here comes back as a
    // "(project)" preset when the project loads.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(false));
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.4, 0.4, 0.4}));
    config.set_key_value("filament_diameter", new ConfigOptionFloats({1.75, 1.75, 1.75, 1.75, 1.75}));
    config.set_key_value("filament_settings_id", new ConfigOptionStrings({"F1", "F2", "F3", "F4", "F5"}));
    config.set_key_value("filament_type", new ConfigOptionStrings({"PLA", "PLA", "PLA", "PLA", "PETG"}));

    Preset::normalize(config);

    const auto &ids = config.option<ConfigOptionStrings>("filament_settings_id")->values;
    REQUIRE(ids.size() == 5);
    CHECK(ids[4] == "F5");
    REQUIRE(config.option<ConfigOptionStrings>("filament_type")->values.size() == 5);
    CHECK(config.option<ConfigOptionStrings>("filament_type")->values[4] == "PETG");
    CHECK(config.option<ConfigOptionFloats>("nozzle_diameter")->values.size() == 4);
}

namespace {
// A system printer with `nozzles` tools.
Preset &add_printer(PresetCollection &printers, const std::string &name, size_t nozzles, bool semm)
{
    Preset &printer   = add_inmemory_preset(printers, name);
    printer.is_system = true;
    printer.config.option<ConfigOptionFloats>("nozzle_diameter", true)->values.assign(nozzles, 0.4);
    printer.config.option<ConfigOptionBool>("single_extruder_multi_material", true)->value = semm;
    return printer;
}

// System filament presets "Test Filament 0" .. "Test Filament <count - 1>"; returns their names.
std::vector<std::string> add_filaments(PresetBundle &bundle, size_t count)
{
    std::vector<std::string> names;
    for (size_t i = 0; i < count; ++i) {
        names.push_back("Test Filament " + std::to_string(i));
        add_inmemory_preset(bundle.filaments, names.back()).is_system = true;
    }
    return names;
}
} // namespace

TEST_CASE("A printer switch keeps a project's filaments and gives an empty one the printer's", "[Preset][Bundle]")
{
    struct Case { const char* name; size_t nozzles; bool semm; size_t remembered; };
    const Case c = GENERATE(
        Case{ "a toolchanger remembering four",         4, false, 4 },
        Case{ "a single-nozzle multi-material printer", 1, true,  1 },
        Case{ "a single-nozzle printer",                1, false, 1 },
        Case{ "a toolchanger remembering eight",        4, false, 8 });
    const bool keep_project_filaments = GENERATE(true, false);

    DYNAMIC_SECTION(c.name << (keep_project_filaments ? ", project kept" : ", empty project")) {
        AppConfig    config;
        PresetBundle bundle;
        const std::vector<std::string> filament_names = add_filaments(bundle, 8);
        add_printer(bundle.printers, "Target Printer", c.nozzles, c.semm);
        config.set_printer_setting("Target Printer", PRESET_FILAMENT_NAME, filament_names[0]);
        for (size_t i = 1; i < c.remembered; ++i)
            config.set_printer_setting("Target Printer", "filament_0" + std::to_string(i), filament_names[i]);
        // Purge volumes remembered for the printer's own filaments.
        const auto join = [](size_t n, const char *value) {
            std::string joined;
            for (size_t i = 0; i < n; ++i)
                joined += (i ? "|" : "") + std::string(value);
            return joined;
        };
        config.set_printer_setting("Target Printer", "flush_volumes_matrix", join(c.remembered * c.remembered * c.nozzles, "999"));
        config.set_printer_setting("Target Printer", "flush_volumes_vector", join(2 * c.remembered, "999"));
        config.set_printer_setting("Target Printer", "flush_multiplier", join(c.nozzles, "1"));

        // The project: six filaments, the last a mix of the first two.
        const std::vector<std::string> project_filaments(filament_names.begin(), filament_names.begin() + 6);
        const std::vector<std::string> project_colours{ "#000000", "#000001", "#000002", "#000003", "#000004", "#000005" };
        bundle.filament_presets = project_filaments;
        bundle.project_config.option<ConfigOptionStrings>("filament_colour", true)->values       = project_colours;
        bundle.project_config.option<ConfigOptionStrings>("filament_multi_colour", true)->values = project_colours;
        bundle.project_config.option<ConfigOptionBools>("filament_is_mixed", true)->values       = { 0, 0, 0, 0, 0, 1 };
        bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components", true)->values = { "", "", "", "", "", "1,2" };
        std::vector<double> project_matrix(6 * 6);
        for (size_t i = 0; i < project_matrix.size(); ++i)
            project_matrix[i] = i / 6 == i % 6 ? 0. : double(100 + i);
        bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = project_matrix;
        bundle.project_config.option<ConfigOptionFloats>("flush_volumes_vector", true)->values = std::vector<double>(12, 70.);
        bundle.project_config.option<ConfigOptionFloats>("flush_multiplier", true)->values     = { 1. };

        bundle.printers.select_preset_by_name("Target Printer", true);
        bundle.update_selections(config, keep_project_filaments);

        const auto &colours = bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values;
        if (keep_project_filaments) {
            CHECK(bundle.filament_presets == project_filaments);
            CHECK(colours == project_colours);
            CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_multi_colour")->values == project_colours);
            REQUIRE(bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values.size() == 6);
            CHECK(bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values[5]);
            CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values[5] == "1,2");
            CHECK(bundle.project_config.option<ConfigOptionInts>("filament_map")->values.size() == 6);
            const auto &matrix = bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values;
            REQUIRE(matrix.size() == 36 * c.nozzles);
            CHECK(std::vector<double>(matrix.begin(), matrix.begin() + 36) == project_matrix);
            CHECK(bundle.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values == std::vector<double>(12, 70.));
        } else {
            CHECK(bundle.filament_presets == std::vector<std::string>(filament_names.begin(), filament_names.begin() + c.remembered));
            CHECK(colours.size() == c.remembered);
        }
    }
}

TEST_CASE("A user preset inheriting a sibling in the same directory loads", "[Preset][Bundle][Regression]")
{
    // Both name orders: a pass resolves against m_presets while its own presets wait in
    // presets_loaded, so a sibling parent is invisible within a pass whichever way the
    // directory is enumerated. Each layout fails on a single-pass loader.
    const std::string parent_name = GENERATE("AAA Parent", "ZZZ Parent");
    const std::string child_name  = parent_name == "AAA Parent" ? "ZZZ Child" : "AAA Child";

    ScopedTemporaryDir   temp_dir;
    RenameTestCollection coll;

    const fs::path dir = temp_dir.path() / PRESET_PRINT_NAME;
    DynamicPrintConfig parent_config(coll.default_preset().config);
    parent_config.option<ConfigOptionInt>("top_shell_layers", true)->value = 7;
    parent_config.option<ConfigOptionString>("print_settings_id", true)->value = parent_name;
    parent_config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value.clear();
    fs::create_directories(dir);
    parent_config.save_to_json((dir / (parent_name + ".json")).string(), parent_name, "User", "1.0.0");
    // States nothing but its parent, so a value it has can only have come from resolving it.
    write_minimal_child(dir / (child_name + ".json"), child_name, parent_name);

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable);

    REQUIRE(coll.find_preset(parent_name) != nullptr);
    const Preset *child = coll.find_preset(child_name);
    REQUIRE(child != nullptr);
    CHECK(child->inherits() == parent_name);
    REQUIRE(coll.get_preset_parent(*child) != nullptr);
    CHECK(coll.get_preset_parent(*child)->name == parent_name);
    // The parent's value reached the child, so the preset was resolved and not merely listed.
    CHECK(child->config.opt_int("top_shell_layers") == 7);
}

TEST_CASE("A chain of user presets in one directory resolves to any depth", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir   temp_dir;
    RenameTestCollection coll;

    // Written in the worst order for a single pass: every child precedes its parent.
    const fs::path dir = temp_dir.path() / PRESET_PRINT_NAME;
    write_print_preset(coll.default_preset().config, dir / "A Grandchild.json", "A Grandchild", "B Child");
    write_print_preset(coll.default_preset().config, dir / "B Child.json", "B Child", "C Root");
    write_print_preset(coll.default_preset().config, dir / "C Root.json", "C Root");

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable);

    for (const char *name : { "C Root", "B Child", "A Grandchild" })
        REQUIRE(coll.find_preset(name) != nullptr);

    const Preset *grandchild = coll.find_preset("A Grandchild");
    REQUIRE(coll.get_preset_parent(*grandchild) != nullptr);
    CHECK(coll.get_preset_parent(*grandchild)->name == "B Child");
}

TEST_CASE("A user preset whose parent does not exist is still rejected", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir   temp_dir;
    RenameTestCollection coll;

    // Deferring must not turn a genuinely dangling parent into a silent success.
    write_print_preset(coll.default_preset().config,
                       temp_dir.path() / PRESET_PRINT_NAME / "Orphan.json", "Orphan", "No Such Parent");

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Disable);

    CHECK(coll.find_preset("Orphan") == nullptr);
}

TEST_CASE("An orphan beside a chain is reported exactly once", "[Preset][Bundle][Regression]")
{
    ScopedTemporaryDir   temp_dir;
    RenameTestCollection coll;

    // A directory that needs three passes to settle, with an orphan that never resolves. The
    // orphan is re-offered on every pass, so this is what catches it being counted or its
    // substitutions reported again each time.
    const fs::path dir = temp_dir.path() / PRESET_PRINT_NAME;
    write_print_preset(coll.default_preset().config, dir / "C Root.json", "C Root");
    write_minimal_child(dir / "B Child.json", "B Child", "C Root");
    write_minimal_child(dir / "A Grandchild.json", "A Grandchild", "B Child");
    // Carries a value the parser has to substitute, so its substitutions can be counted too.
    fs::create_directories(dir);
    std::ofstream((dir / "Z Orphan.json").string())
        << R"({"type":"process","name":"Z Orphan","from":"User","version":"1.0.0",)"
        << R"("inherits":"No Such Parent","ironing_type":"every other layer"})";

    PresetsConfigSubstitutions substitutions;
    coll.load_presets(temp_dir.path().string(), PRESET_PRINT_NAME, substitutions,
                      ForwardCompatibilitySubstitutionRule::Enable);

    for (const char *name : { "C Root", "B Child", "A Grandchild" })
        CHECK(coll.find_preset(name) != nullptr);
    CHECK(coll.find_preset("Z Orphan") == nullptr);

    // One for the orphan's missing parent, one for the "incorrect keys" that write_print_preset's
    // print_settings_id puts in a root preset. Counting twice would mean a pass reported again.
    CHECK(coll.error_count() == 2);

    size_t orphan_reports = 0;
    size_t orphan_substitutions = 0;
    for (const PresetConfigSubstitutions &ps : substitutions)
        if (ps.preset_name == "Z Orphan") {
            ++orphan_reports;
            orphan_substitutions += ps.substitutions.size();
        }
    CHECK(orphan_reports == 1);
    CHECK(orphan_substitutions == 1);
}
