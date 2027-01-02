#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/PrintConfigOverrides.hpp"
#include "libslic3r/Thread.hpp"
#include "libslic3r/Utils.hpp"
#include "test_utils.hpp"

#include <cstddef>
#include <string>

using namespace Slic3r;
using Catch::Approx;

// The configuration the overrides are written into in these tests is a full print configuration,
// the same object Print::apply() hands to the slicing core.
static DynamicPrintConfig full_config()
{
    return DynamicPrintConfig::full_print_config();
}

TEST_CASE("Config overrides are parsed loosely enough to survive a reload", "[ConfigOverrides]")
{
    const ConfigOverrides overrides = parse_config_overrides(" reduce_infill_retraction = off ;\n"
                                                             "z_hop=0.4;;\r\n"
                                                             "broken; "
                                                             "raft_layers = 5  ");
    REQUIRE(overrides.size() == 4);
    CHECK(overrides[0].key == "reduce_infill_retraction");
    CHECK(overrides[0].value == "off");
    CHECK(overrides[1].key == "z_hop");
    CHECK(overrides[1].value == "0.4");
    // An entry without '=' keeps its name and an empty value: it has to be reportable later.
    CHECK(overrides[2].key == "broken");
    CHECK(overrides[2].value.empty());
    CHECK(overrides[3].key == "raft_layers");
    CHECK(overrides[3].value == "5");

    CHECK(parse_config_overrides("").empty());
    CHECK(parse_config_overrides("  ;\n ; ").empty());
    // Only the first '=' splits, so a value may contain one.
    const ConfigOverrides custom_gcode = parse_config_overrides("start_gcode=G28\\; M117 a=b");
    REQUIRE(custom_gcode.size() == 1);
    CHECK(custom_gcode.front().key == "start_gcode");
    CHECK(custom_gcode.front().value == "G28; M117 a=b");

    // A value can carry the separators itself when they are escaped, which is what start_gcode
    // needs: comments and one command per line.
    const ConfigOverrides multiline = parse_config_overrides("start_gcode=G28\\nG1 X10 F3000 \\; go");
    REQUIRE(multiline.size() == 1);
    CHECK(multiline.front().value == "G28\nG1 X10 F3000 ; go");
}

TEST_CASE("Unknown escape sequences keep their backslash", "[ConfigOverrides]")
{
    const ConfigOverrides overrides = parse_config_overrides(R"(start_gcode=C:\Macros\G28)");
    REQUIRE(overrides.size() == 1);
    CHECK(overrides.front().value == R"(C:\Macros\G28)");
}

TEST_CASE("Config overrides survive a round trip through the settings file", "[ConfigOverrides]")
{
    const ConfigOverrides overrides = parse_config_overrides("reduce_infill_retraction=false; z_hop=0.4");
    const ConfigOverrides reloaded  = parse_config_overrides(serialize_config_overrides(overrides));
    REQUIRE(reloaded.size() == overrides.size());
    for (size_t i = 0; i < overrides.size(); ++i) {
        CHECK(reloaded[i].key   == overrides[i].key);
        CHECK(reloaded[i].value == overrides[i].value);
    }
    // A value holding separators keeps them across the round trip, so a g-code override written
    // in the preferences comes back the way it was typed.
    const ConfigOverrides gcode = parse_config_overrides("start_gcode=G28\\nG1 X10 \\; go");
    const ConfigOverrides gcode_reloaded = parse_config_overrides(serialize_config_overrides(gcode));
    REQUIRE(gcode_reloaded.size() == 1);
    CHECK(gcode_reloaded.front().value == "G28\nG1 X10 ; go");
    CHECK(serialize_config_overrides({}).empty());
}

TEST_CASE("Escaped line breaks at the edges of a value survive a round trip", "[ConfigOverrides]")
{
    // The text is trimmed while it is still escaped, so a value whose first and last characters
    // are line breaks keeps both of them instead of coming back stripped.
    const std::string values[] = {
        "\nG28; home\n",
        "\r\nG28\r\n",
        "\n",
        "G28\n\nG1 X10\n",
        "\\n",
    };
    for (const std::string& value : values) {
        const ConfigOverrides overrides{ { "start_gcode", value } };
        const ConfigOverrides reloaded = parse_config_overrides(serialize_config_overrides(overrides));
        REQUIRE(reloaded.size() == 1);
        CHECK(reloaded.front().key == "start_gcode");
        CHECK(reloaded.front().value == value);
    }
    // Everything a value cannot spell still trims the way it did before.
    CHECK(parse_config_overrides("  z_hop =  0.4  ").front().value == "0.4");
}

TEST_CASE("An override wins over the value the profile or the project carries", "[ConfigOverrides]")
{
    DynamicPrintConfig config = full_config();
    // What a preset or a shared project says.
    config.set_key_value("reduce_infill_retraction", new ConfigOptionBool(true));
    REQUIRE(config.opt_bool("reduce_infill_retraction"));
    REQUIRE(config.opt_int("raft_layers") != 7);

    const ConfigOverrideOutcome outcome =
        apply_config_overrides(config, parse_config_overrides("reduce_infill_retraction=false; raft_layers=7; z_hop=0.8"));

    CHECK(outcome.applied.size() == 3);
    CHECK(outcome.skipped.empty());
    CHECK_FALSE(config.opt_bool("reduce_infill_retraction"));
    CHECK(config.opt_int("raft_layers") == 7);
    CHECK(config.opt_float("z_hop", 0) == Approx(0.8));
}

TEST_CASE("Booleans accept the same spellings a profile does", "[ConfigOverrides]")
{
    for (const char* off : { "0", "false", "False", "off", "no" }) {
        DynamicPrintConfig config = full_config();
        config.set_key_value("reduce_infill_retraction", new ConfigOptionBool(true));
        const ConfigOverrideOutcome outcome =
            apply_config_overrides(config, ConfigOverrides{ { "reduce_infill_retraction", off } });
        CHECK(outcome.skipped.empty());
        CHECK_FALSE(config.opt_bool("reduce_infill_retraction"));
    }
    for (const char* on : { "1", "true", "on", "yes" }) {
        DynamicPrintConfig config = full_config();
        config.set_key_value("reduce_infill_retraction", new ConfigOptionBool(false));
        const ConfigOverrideOutcome outcome =
            apply_config_overrides(config, ConfigOverrides{ { "reduce_infill_retraction", on } });
        CHECK(outcome.skipped.empty());
        CHECK(config.opt_bool("reduce_infill_retraction"));
    }
}

TEST_CASE("What cannot be overridden is reported, not silently dropped", "[ConfigOverrides]")
{
    DynamicPrintConfig config = full_config();
    const std::string printer_model = config.opt_string("printer_model");
    config.set_key_value("raft_layers", new ConfigOptionInt(3));

    const ConfigOverrideOutcome outcome = apply_config_overrides(config, parse_config_overrides(
        "no_such_setting=1; "          // unknown name
        "printer_settings_id=other; "  // names a printer, not a way of printing
        "raft_layers=many; "           // not a number
        "z_hop=; "                     // no value
        "reduce_infill_retraction=maybe"));

    CHECK(outcome.applied.empty());
    REQUIRE(outcome.skipped.size() == 5);
    // Each line starts with the key it refused, so the field in the preferences can show it as is.
    for (const std::string& line : outcome.skipped)
        CHECK(line.find(':') != std::string::npos);
    CHECK(outcome.skipped[0].find("no_such_setting") != std::string::npos);
    CHECK(outcome.skipped[1].find("printer_settings_id") != std::string::npos);
    CHECK(outcome.skipped[2].find("raft_layers") != std::string::npos);
    CHECK(outcome.skipped[3].find("z_hop") != std::string::npos);
    CHECK(outcome.skipped[4].find("reduce_infill_retraction") != std::string::npos);
    // The configuration is left exactly as it was.
    CHECK(config.opt_string("printer_model") == printer_model);
    CHECK(config.opt_int("raft_layers") == 3);
}

TEST_CASE("The published overrides reach every configuration exactly once", "[ConfigOverrides]")
{
    set_global_config_overrides({});
    CHECK(global_config_overrides().empty());

    set_global_config_overrides(parse_config_overrides("reduce_infill_retraction=false"));
    CHECK(global_config_overrides().size() == 1);

    DynamicPrintConfig config = full_config();
    config.set_key_value("reduce_infill_retraction", new ConfigOptionBool(true));
    const ConfigOverrideOutcome first = apply_global_config_overrides(config);
    CHECK(first.applied.size() == 1);
    CHECK_FALSE(config.opt_bool("reduce_infill_retraction"));

    // Slicing twice must not accumulate or change anything the second time.
    config.set_key_value("reduce_infill_retraction", new ConfigOptionBool(true));
    const ConfigOverrideOutcome second = apply_global_config_overrides(config);
    CHECK(second.applied.size() == 1);
    CHECK_FALSE(config.opt_bool("reduce_infill_retraction"));

    // Clearing the setting in the preferences stops forcing it.
    set_global_config_overrides({});
    config.set_key_value("reduce_infill_retraction", new ConfigOptionBool(true));
    CHECK(apply_global_config_overrides(config).empty());
    CHECK(config.opt_bool("reduce_infill_retraction"));
}

// What a headless run does before it slices: create an AppConfig on the data dir and load the file.
// No GUI exists to publish the overrides, so this load is the only thing that hands them over, and
// a `--slice` run must obey them because of it.
TEST_CASE("Loading the settings file publishes the overrides a headless slice obeys", "[ConfigOverrides]")
{
    ScopedTemporaryDir tmp("orca-overrides-load");
    const std::string  dir = tmp.path().string();
    save_main_thread_id();
    const std::string  previous_data_dir = data_dir();
    set_data_dir(dir);

    {
        AppConfig config;
        config.set("print_config_overrides", "reduce_infill_retraction=false");
        config.save();
    }

    // A fresh instance, as the CLI creates one: nothing is published until the file is read.
    set_global_config_overrides({});
    {
        AppConfig config;
        CHECK(config.load_if_exists().empty());

        const ConfigOverrides overrides = global_config_overrides();
        REQUIRE(overrides.size() == 1);
        CHECK(overrides.front().key == "reduce_infill_retraction");
        CHECK(overrides.front().value == "false");

        DynamicPrintConfig config_to_slice = full_config();
        config_to_slice.set_key_value("reduce_infill_retraction", new ConfigOptionBool(true));
        CHECK_FALSE(apply_global_config_overrides(config_to_slice).empty());
        CHECK_FALSE(config_to_slice.opt_bool("reduce_infill_retraction"));
    }

    // A transient instance, as the CLI's preset resolution creates on its way to the presets, has
    // no opinion about the overrides and must not wipe the published ones.
    {
        AppConfig transient;
        CHECK(global_config_overrides().size() == 1);
    }

    set_data_dir(previous_data_dir);
    set_global_config_overrides({});
}

// The named switch is a shortcut into the table: whatever the table says, these two keys are
// forced, so interference travel stays off on every slice of the installation.
TEST_CASE("The interference-travel switch forces its keys over the table", "[ConfigOverrides]")
{
    ScopedTemporaryDir tmp("orca-interference-switch");
    const std::string  previous_data_dir = data_dir();
    set_data_dir(tmp.path().string());
    save_main_thread_id();

    {
        AppConfig config;
        config.set_bool("global_disable_interference_travel", true);
        // Even a later duplicate in the table must yield to the switch.
        config.set("print_config_overrides", "reduce_infill_retraction=false; disable_interference_travel=true; z_hop=0.4;"
                                             "reduce_infill_retraction=true; disable_interference_travel=false");
        config.save();
    }

    set_global_config_overrides({});
    {
        AppConfig config;
        REQUIRE(config.load_if_exists().empty());
        const ConfigOverrides overrides = global_config_overrides();
        REQUIRE(overrides.size() == 3);
        auto value_of = [&overrides](const std::string& key) -> std::string {
            for (const ConfigOverride& override : overrides)
                if (override.key == key)
                    return override.value;
            return "<absent>";
        };
        CHECK(value_of("reduce_infill_retraction") == "false");
        CHECK(value_of("disable_interference_travel") == "true");
        // An unrelated entry in the table is untouched by the switch.
        CHECK(value_of("z_hop") == "0.4");

        DynamicPrintConfig config_to_slice = full_config();
        config_to_slice.set_key_value("reduce_infill_retraction", new ConfigOptionBool(true));
        config_to_slice.set_key_value("disable_interference_travel", new ConfigOptionBool(false));
        const ConfigOverrideOutcome outcome = apply_global_config_overrides(config_to_slice);
        CHECK(outcome.applied.size() == 3);
        CHECK_FALSE(config_to_slice.opt_bool("reduce_infill_retraction"));
        CHECK(config_to_slice.opt_bool("disable_interference_travel"));
    }

    // With the switch off, the table alone decides. Load first: a fresh instance that saves
    // without loading would rewrite the file without the table.
    {
        AppConfig config;
        REQUIRE(config.load_if_exists().empty());
        config.set_bool("global_disable_interference_travel", false);
        config.save();
    }
    {
        AppConfig config;
        REQUIRE(config.load_if_exists().empty());
        CHECK_FALSE(config.get_global_disable_interference_travel());
        const ConfigOverrides overrides = global_config_overrides();
        REQUIRE(overrides.size() == 5);
        // The table alone: its value wins over what the configuration carries.
        DynamicPrintConfig config_to_slice = full_config();
        config_to_slice.set_key_value("reduce_infill_retraction", new ConfigOptionBool(false));
        apply_global_config_overrides(config_to_slice);
        CHECK(config_to_slice.opt_bool("reduce_infill_retraction"));
    }

    set_data_dir(previous_data_dir);
    set_global_config_overrides({});
}
