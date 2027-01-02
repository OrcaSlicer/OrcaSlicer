#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "catch2/catch_approx.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/PrintConfigConstants.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/LocalesUtils.hpp"

#include "test_utils.hpp"

#include <cereal/types/polymorphic.hpp>
#include <cereal/types/string.hpp>
#include <cereal/types/vector.hpp>
#include <cereal/archives/binary.hpp>

#include <boost/nowide/fstream.hpp>
#include "libslic3r/Config.hpp"
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <map>
#include <iterator>
#include <nlohmann/json.hpp>

#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <utility>
#include <catch2/matchers/catch_matchers_vector.hpp>

using namespace Slic3r;

SCENARIO("Generic config validation performs as expected.", "[Config]") {
    GIVEN("A config generated from default options") {
        Slic3r::DynamicPrintConfig config = Slic3r::DynamicPrintConfig::full_print_config();
        WHEN( "outer_wall_line_width is set to 250%, a valid value") {
            config.set_deserialize_strict("outer_wall_line_width", "250%");
            THEN( "The config is read as valid.") {
                REQUIRE(config.validate().empty());
            }
        }
        WHEN( "outer_wall_line_width is set to -10, an invalid value") {
            config.set("outer_wall_line_width", -10);
            THEN( "Validate returns error") {
                REQUIRE_FALSE(config.validate().empty());
            }
        }

        WHEN( "wall_loops is set to -10, an invalid value") {
            config.set("wall_loops", -10);
            THEN( "Validate returns error") {
                REQUIRE_FALSE(config.validate().empty());
            }
        }
    }
}

SCENARIO("Config accessor functions perform as expected.", "[Config]") {
    GIVEN("A config generated from default options") {
        Slic3r::DynamicPrintConfig config = Slic3r::DynamicPrintConfig::full_print_config();
        WHEN("A boolean option is set to a boolean value") {
            REQUIRE_NOTHROW(config.set("gcode_comments", true));
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionBool>("gcode_comments")->getBool() == true);
            }
        }
        WHEN("A boolean option is set to a string value representing a 0 or 1") {
            CHECK_NOTHROW(config.set_deserialize_strict("gcode_comments", "1"));
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionBool>("gcode_comments")->getBool() == true);
            }
        }
        WHEN("A boolean option is set to a string value representing something other than 0 or 1") {
            THEN("A BadOptionTypeException exception is thrown.") {
                REQUIRE_THROWS_AS(config.set("gcode_comments", "Z"), BadOptionTypeException);
            }
            AND_THEN("Value is unchanged.") {
                REQUIRE(config.opt<ConfigOptionBool>("gcode_comments")->getBool() == false);
            }
        }
        WHEN("A boolean option is set to an int value") {
            THEN("A BadOptionTypeException exception is thrown.") {
                REQUIRE_THROWS_AS(config.set("gcode_comments", 1), BadOptionTypeException);
            }
        }
        WHEN("A numeric option is set from serialized string") {
            config.set_deserialize_strict("raft_layers", "20");
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionInt>("raft_layers")->getInt() == 20);
            }
        }
	WHEN("An integer-based option is set through the integer interface") {
	    config.set("raft_layers", 100);
	    THEN("The underlying value is set correctly.") {
		REQUIRE(config.opt<ConfigOptionInt>("raft_layers")->getInt() == 100);
	    }
        }
        WHEN("An floating-point option is set through the integer interface") {
            config.set("max_bridge_length", 10);
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionFloat>("max_bridge_length")->getFloat() == 10.0);
            }
        }
        WHEN("A floating-point option is set through the double interface") {
            config.set("max_bridge_length", 5.5);
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionFloat>("max_bridge_length")->getFloat() == 5.5);
            }
        }
        WHEN("An integer-based option is set through the double interface") {
            THEN("A BadOptionTypeException exception is thrown.") {
                REQUIRE_THROWS_AS(config.set("top_shell_layers", 5.5), BadOptionTypeException);
            }
        }
        WHEN("A numeric option is set to a non-numeric value.") {
	    auto prev_value = config.opt<ConfigOptionFloat>("max_bridge_length")->getFloat();
            THEN("A BadOptionTypeException exception is thrown.") {
                REQUIRE_THROWS_AS(config.set_deserialize_strict("max_bridge_length", "zzzz"), BadOptionValueException);
            }
            THEN("The value does not change.") {
                REQUIRE(config.opt<ConfigOptionFloat>("max_bridge_length")->getFloat() == prev_value);
            }
        }
        WHEN("A string option is set through the string interface") {
            config.set("machine_end_gcode", "100");
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionString>("machine_end_gcode")->value == "100");
            }
        }
        WHEN("A string option is set through the integer interface") {
            config.set("machine_end_gcode", 100);
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionString>("machine_end_gcode")->value == "100");
            }
        }
        WHEN("A string option is set through the double interface") {
            config.set("machine_end_gcode", 100.5);
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionString>("machine_end_gcode")->value == float_to_string_decimal_point(100.5));
            }
        }
        WHEN("A float or percent is set as a percent through the string interface.") {
            config.set_deserialize_strict("initial_layer_line_width", "100%");
            THEN("Value and percent flag are 100/true") {
                auto tmp = config.opt<ConfigOptionFloatOrPercent>("initial_layer_line_width");
                REQUIRE(tmp->percent == true);
                REQUIRE(tmp->value == 100);
            }
        }
        WHEN("A float or percent is set as a float through the string interface.") {
            config.set_deserialize_strict("initial_layer_line_width", "100");
            THEN("Value and percent flag are 100/false") {
                auto tmp = config.opt<ConfigOptionFloatOrPercent>("initial_layer_line_width");
                REQUIRE(tmp->percent == false);
                REQUIRE(tmp->value == 100);
            }
        }
        WHEN("A float or percent is set as a float through the int interface.") {
            config.set("initial_layer_line_width", 100);
            THEN("Value and percent flag are 100/false") {
                auto tmp = config.opt<ConfigOptionFloatOrPercent>("initial_layer_line_width");
                REQUIRE(tmp->percent == false);
                REQUIRE(tmp->value == 100);
            }
        }
        WHEN("A float or percent is set as a float through the double interface.") {
            config.set("initial_layer_line_width", 100.5);
            THEN("Value and percent flag are 100.5/false") {
                auto tmp = config.opt<ConfigOptionFloatOrPercent>("initial_layer_line_width");
                REQUIRE(tmp->percent == false);
                REQUIRE(tmp->value == 100.5);
            }
        }
        WHEN("A numeric vector is set from serialized string") {
	    config.set_deserialize_strict("temperature_vitrification", "10,20");
            THEN("The underlying value is set correctly.") {
                CHECK(config.opt<ConfigOptionInts>("temperature_vitrification")->get_at(0) == 10);
                CHECK(config.opt<ConfigOptionInts>("temperature_vitrification")->get_at(1) == 20);
            }
        }
	// FIXME: Design better accessors for vector elements
	// The following isn't supported and probably shouldn't be:
	// WHEN("An integer-based vector option is set through the integer interface") {
	//     config.set("temperature_vitrification", 100);
	//     THEN("The underlying value is set correctly.") {
	// 	REQUIRE(config.opt<ConfigOptionInts>("temperature_vitrification")->get_at(0) == 100);
	//     }
        // }
	WHEN("An integer-based vector option is set through the set_key_value interface") {
	    config.set_key_value("temperature_vitrification", new ConfigOptionInts{10,20});
	    THEN("The underlying value is set correctly.") {
                CHECK(config.opt<ConfigOptionInts>("temperature_vitrification")->get_at(0) == 10);
                CHECK(config.opt<ConfigOptionInts>("temperature_vitrification")->get_at(1) == 20);
	    }
        }
        WHEN("An invalid option is requested during set.") {
            THEN("A BadOptionTypeException exception is thrown.") {
                REQUIRE_THROWS_AS(config.set("deadbeef_invalid_option", 1), UnknownOptionException);
                REQUIRE_THROWS_AS(config.set("deadbeef_invalid_option", 1.0), UnknownOptionException);
                REQUIRE_THROWS_AS(config.set("deadbeef_invalid_option", "1"), UnknownOptionException);
                REQUIRE_THROWS_AS(config.set("deadbeef_invalid_option", true), UnknownOptionException);
            }
        }

        WHEN("An invalid option is requested during get.") {
            THEN("A UnknownOptionException exception is thrown.") {
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionString>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionFloat>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionInt>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionBool>("deadbeef_invalid_option", false), UnknownOptionException);
            }
        }
        WHEN("An invalid option is requested during opt.") {
            THEN("A UnknownOptionException exception is thrown.") {
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionString>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionFloat>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionInt>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionBool>("deadbeef_invalid_option", false), UnknownOptionException);
            }
        }

        WHEN("getX called on an unset option.") {
            THEN("The default is returned.") {
                REQUIRE(config.opt_float("layer_height") == INITIAL_LAYER_HEIGHT);
                REQUIRE(config.opt_int("raft_layers") == INITIAL_RAFT_LAYERS);
                REQUIRE(config.opt_bool("reduce_crossing_wall") == INITIAL_REDUCE_CROSSING_WALL);
            }
        }

        WHEN("opt_float called on an option that has been set.") {
            config.set("layer_height", INITIAL_LAYER_HEIGHT*2);
            THEN("The set value is returned.") {
                REQUIRE(config.opt_float("layer_height") == INITIAL_LAYER_HEIGHT*2);
            }
        }
    }
}

SCENARIO("Config ini load/save interface", "[Config]") {
    WHEN("new_from_ini is called") {
		Slic3r::DynamicPrintConfig config;
		std::string path = std::string(TEST_DATA_DIR) + "/test_config/new_from_ini.ini";
		config.load_from_ini(path, ForwardCompatibilitySubstitutionRule::Disable);
        THEN("Config object contains ini file options.") {
			REQUIRE(config.option_throw<ConfigOptionStrings>("filament_colour", false)->values.size() == 1);
			REQUIRE(config.option_throw<ConfigOptionStrings>("filament_colour", false)->values.front() == "#ABCD");
        }
    }
}

TEST_CASE("A percentage bridge line width is checked against the nozzle its limit uses", "[Config]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionFloats>("nozzle_diameter", true)->values = {0.2, 0.6};

    // 100% of any nozzle fits that nozzle.
    config.set_deserialize_strict("bridge_line_width", "100%");
    CHECK(config.validate().count("bridge_line_width") == 0);

    // Over 100% is still refused.
    config.set_deserialize_strict("bridge_line_width", "150%");
    CHECK(config.validate().count("bridge_line_width") == 1);

    // An absolute width keeps its limit: the smallest nozzle.
    config.set_deserialize_strict("bridge_line_width", "0.6");
    CHECK(config.validate().count("bridge_line_width") == 1);
}

TEST_CASE("Flush-volume warning predicate respects used filament transitions", "[Config][Regression]")
{
    const std::vector<double> multipliers = {1.0};

    SECTION("Single used filament does not trigger warning with zero transition entries")
    {
        const std::vector<double> matrix = {
            0.0, 0.0,
            0.0, 0.0
        };
        const std::vector<int> used_filaments = {1};

        REQUIRE_FALSE(has_zero_flush_volume_for_used_filaments(matrix, multipliers, used_filaments));
    }

    SECTION("Two used filaments trigger warning when transition flush entry is zero")
    {
        const std::vector<double> matrix = {
            0.0, 0.0,
            0.0, 0.0
        };
        const std::vector<int> used_filaments = {1, 2};

        REQUIRE(has_zero_flush_volume_for_used_filaments(matrix, multipliers, used_filaments));
    }

    SECTION("Two used filaments do not trigger warning when transitions are non-zero")
    {
        const std::vector<double> matrix = {
            0.0, 280.0,
            280.0, 0.0
        };
        const std::vector<int> used_filaments = {1, 2};

        REQUIRE_FALSE(has_zero_flush_volume_for_used_filaments(matrix, multipliers, used_filaments));
    }

    SECTION("Zero multiplier still triggers warning when multiple filaments are used")
    {
        const std::vector<double> matrix = {
            0.0, 280.0,
            280.0, 0.0
        };
        const std::vector<double> zero_multiplier = {0.0};
        const std::vector<int> used_filaments = {1, 2};

        REQUIRE(has_zero_flush_volume_for_used_filaments(matrix, zero_multiplier, used_filaments));
    }
}

TEST_CASE("Enum list options copied from the print config defaults read and write their names", "[Config]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    // z_hop_types defaults to Slope Lift.
    CHECK(config.opt_serialize("z_hop_types") == "Slope Lift");
    config.set_deserialize_strict("z_hop_types", "Normal Lift");
    CHECK(config.opt_serialize("z_hop_types") == "Normal Lift");
}

// TODO: https://github.com/SoftFever/OrcaSlicer/issues/11269 - Is this test still relevant? Delete if not.
// It was failing so at least "nozzle_type" and "extruder_printable_area" could not be serialized
// and an exception was thrown, but "nozzle_type" has been around for at least 3 months now.
// So maybe this test and the serialization logic in Config.?pp should be deleted if it doesn't get used.
SCENARIO("DynamicPrintConfig serialization", "[Config]") {
    WHEN("DynamicPrintConfig is serialized and deserialized") {
        FullPrintConfig full_print_config;
        DynamicPrintConfig cfg;
        cfg.apply(full_print_config, false);

        std::string serialized;
        // try {
            std::ostringstream ss;
            cereal::BinaryOutputArchive oarchive(ss);
            oarchive(cfg);
            serialized = ss.str();
        // } catch (const std::runtime_error & /* e */) {
        //     // e.what();
        // }
	CAPTURE(serialized.length());

        THEN("Config object contains ini file options.") {
            DynamicPrintConfig cfg2;
            // try {
                std::stringstream ss(serialized);
                cereal::BinaryInputArchive iarchive(ss);
                iarchive(cfg2);
            // } catch (const std::runtime_error & /* e */) {
            //     // e.what();
            // }
	    CAPTURE(cfg.diff_report(cfg2));
            REQUIRE(cfg == cfg2);
        }
    }
}

SCENARIO("update_non_diff_values_to_base_config preserves child vectors when child has more extruders than parent",
         "[Config][Variant]") {
    GIVEN("A 2-extruder child printer config inheriting from a 1-extruder parent") {
        Slic3r::DynamicPrintConfig child;
        Slic3r::DynamicPrintConfig parent;

        child.set_key_value("nozzle_diameter",           new Slic3r::ConfigOptionFloats({0.4, 0.4}));
        child.set_key_value("printer_extruder_id",       new Slic3r::ConfigOptionInts({1, 2}));
        child.set_key_value("printer_extruder_variant",  new Slic3r::ConfigOptionStrings({"Direct Drive Standard", "Direct Drive Standard"}));
        child.set_key_value("retraction_length",         new Slic3r::ConfigOptionFloats({1.5, 1.5}));

        parent.set_key_value("nozzle_diameter",          new Slic3r::ConfigOptionFloats({0.4}));
        parent.set_key_value("printer_extruder_id",      new Slic3r::ConfigOptionInts({1}));
        parent.set_key_value("printer_extruder_variant", new Slic3r::ConfigOptionStrings({"Direct Drive Standard"}));
        parent.set_key_value("retraction_length",        new Slic3r::ConfigOptionFloats({0.8}));

        const Slic3r::t_config_option_keys keys = {
            "retraction_length", "printer_extruder_id", "printer_extruder_variant"
        };
        const std::set<std::string> different_keys = {
            "retraction_length", "printer_extruder_id", "printer_extruder_variant"
        };

        WHEN("update_non_diff_values_to_base_config is called") {
            std::string id_name  = "printer_extruder_id";
            std::string var_name = "printer_extruder_variant";
            child.update_non_diff_values_to_base_config(
                parent, keys, different_keys, id_name, var_name,
                Slic3r::printer_options_with_variant_1,
                Slic3r::printer_options_with_variant_2);

            THEN("printer_extruder_id retains size 2") {
                REQUIRE(child.option<Slic3r::ConfigOptionInts>("printer_extruder_id")->values.size() == 2);
            }
            THEN("printer_extruder_variant retains size 2") {
                REQUIRE(child.option<Slic3r::ConfigOptionStrings>("printer_extruder_variant")->values.size() == 2);
            }
            THEN("retraction_length retains size 2") {
                REQUIRE(child.option<Slic3r::ConfigOptionFloats>("retraction_length")->values.size() == 2);
            }
            THEN("printer_extruder_id values are preserved for both extruders") {
                auto* pe_id = child.option<Slic3r::ConfigOptionInts>("printer_extruder_id");
                REQUIRE(pe_id->values.size() == 2);
                REQUIRE(pe_id->values[0] == 1);
                REQUIRE(pe_id->values[1] == 2);
            }
        }
    }
}

SCENARIO("update_diff_values_to_child_config tolerates legacy machine-limit vector sizes",
         "[Config][Variant]") {
    // Regression: loading a user printer preset that inherits a non-BBL multi-extruder base and
    // overrides stride-2 machine limits used to throw in ConfigOptionVector::set_only_diff
    // ("invalid diff_index size"). The base's machine-limit vectors get length-extended by the
    // nozzle count while it carries no printer_extruder_variant, so the base length (nozzles*2)
    // no longer matches variant_index.size()*2. The throw was caught upstream and DELETED the
    // user's preset file. The merge must instead degrade gracefully.
    GIVEN("A 4-nozzle parent with stride-2 limits extended to nozzles*2 but no printer_extruder_variant") {
        Slic3r::DynamicPrintConfig parent;
        Slic3r::DynamicPrintConfig child;

        parent.set_key_value("nozzle_diameter",
            new Slic3r::ConfigOptionFloats({0.4, 0.4, 0.4, 0.4}));
        parent.set_key_value("machine_max_acceleration_x",
            new Slic3r::ConfigOptionFloats({25000, 25000, 25000, 25000, 25000, 25000, 25000, 25000}));

        // Child user preset declares 4 extruder variants and overrides the machine limit.
        child.set_key_value("printer_extruder_id",
            new Slic3r::ConfigOptionInts({1, 2, 3, 4}));
        child.set_key_value("printer_extruder_variant",
            new Slic3r::ConfigOptionStrings({"Direct Drive Standard", "Direct Drive Standard",
                                             "Direct Drive Standard", "Direct Drive Standard"}));
        child.set_key_value("machine_max_acceleration_x",
            new Slic3r::ConfigOptionFloats({8000, 8000, 8000, 8000, 8000, 8000, 8000, 8000}));

        WHEN("update_diff_values_to_child_config merges the child overrides") {
            std::string id_name  = "printer_extruder_id";
            std::string var_name = "printer_extruder_variant";

            THEN("it does not throw on the legacy size mismatch") {
                REQUIRE_NOTHROW(parent.update_diff_values_to_child_config(
                    child, id_name, var_name,
                    Slic3r::printer_options_with_variant_1,
                    Slic3r::printer_options_with_variant_2));

                AND_THEN("the child's overridden machine limit is preserved") {
                    auto* mx = parent.option<Slic3r::ConfigOptionFloats>("machine_max_acceleration_x");
                    REQUIRE(mx != nullptr);
                    REQUIRE(mx->values.size() >= 2);
                    REQUIRE_THAT(mx->values[0], Catch::Matchers::WithinAbs(8000.0, 1e-6));
                    REQUIRE_THAT(mx->values[1], Catch::Matchers::WithinAbs(8000.0, 1e-6));
                }
            }
        }
    }
}

TEST_CASE("A variant index comes from the same variant and id, else the id's first variant", "[Config][Variant]") {
    const std::vector<std::string> variant_list{"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard"};
    const std::vector<int>         variant_ids{1, 1, 2};

    SECTION("same variant and id") {
        CHECK(Slic3r::find_variant_index("Direct Drive High Flow", 1, variant_list, variant_ids) == 1);
        CHECK(Slic3r::find_variant_index("Direct Drive Standard", 2, variant_list, variant_ids) == 2);
    }
    SECTION("a variant the id lacks falls back to the id's first variant") {
        CHECK(Slic3r::find_variant_index("Bowden Standard", 1, variant_list, variant_ids) == 0);
        CHECK(Slic3r::find_variant_index("Direct Drive High Flow", 2, variant_list, variant_ids) == 2);
    }
    SECTION("an id with no variants matches none") {
        CHECK(Slic3r::find_variant_index("Direct Drive Standard", 3, variant_list, variant_ids) == -1);
    }
    SECTION("a negative id or a list without ids matches any id") {
        CHECK(Slic3r::find_variant_index("Direct Drive High Flow", -1, variant_list, variant_ids) == 1);
        CHECK(Slic3r::find_variant_index("Direct Drive High Flow", 2, variant_list, {}) == 1);
    }
    SECTION("a variant past a shorter id list gets no variant index") {
        CHECK(Slic3r::map_variant_indices(variant_list, {1}, variant_list, variant_ids) == std::vector<int>{0, -1, -1});
    }
    SECTION("a list without variant strings has one variant per id, and an empty one a single variant") {
        CHECK(Slic3r::map_variant_indices(variant_list, variant_ids, {}, {1, 2}) == std::vector<int>{0, 0, 1});
        CHECK(Slic3r::map_variant_indices(variant_list, variant_ids, {}, {}) == std::vector<int>{0, 0, 0});
    }
}

SCENARIO("update_diff_values_to_child_config keeps a child's values on variants it does not list",
         "[Config][Variant]") {
    std::set<std::string> no_keys;
    auto variants = [](std::initializer_list<std::string> names) { return new Slic3r::ConfigOptionStrings(names); };

    GIVEN("A filament parent with three variants") {
        Slic3r::DynamicPrintConfig parent;
        parent.set_key_value("filament_extruder_variant",
            variants({"Direct Drive Standard", "Bowden Standard", "Direct Drive High Flow"}));
        parent.set_deserialize_strict("nozzle_temperature", "220,220,220");

        WHEN("the child was saved when the parent had only its first variant") {
            Slic3r::DynamicPrintConfig child;
            child.set_key_value("filament_extruder_variant", variants({"Direct Drive Standard"}));
            child.set_deserialize_strict("nozzle_temperature", "199");
            parent.update_diff_values_to_child_config(child, "", "filament_extruder_variant",
                                                      Slic3r::filament_options_with_variant, no_keys);
            THEN("the child's value applies to every variant") {
                REQUIRE(parent.opt_serialize("nozzle_temperature") == "199,199,199");
            }
        }
        WHEN("the child lists every variant, in another order") {
            Slic3r::DynamicPrintConfig child;
            child.set_key_value("filament_extruder_variant",
                variants({"Bowden Standard", "Direct Drive High Flow", "Direct Drive Standard"}));
            child.set_deserialize_strict("nozzle_temperature", "190,205,199");
            parent.update_diff_values_to_child_config(child, "", "filament_extruder_variant",
                                                      Slic3r::filament_options_with_variant, no_keys);
            THEN("each variant keeps its own value") {
                REQUIRE(parent.opt_serialize("nozzle_temperature") == "199,190,205");
            }
        }
        WHEN("the child lists no variants") {
            Slic3r::DynamicPrintConfig child;
            child.set_deserialize_strict("nozzle_temperature", "199");
            parent.update_diff_values_to_child_config(child, "", "filament_extruder_variant",
                                                      Slic3r::filament_options_with_variant, no_keys);
            THEN("the child's value applies to every variant") {
                REQUIRE(parent.opt_serialize("nozzle_temperature") == "199,199,199");
            }
        }
    }

    GIVEN("A two-extruder printer parent with two variants per extruder") {
        Slic3r::DynamicPrintConfig parent;
        parent.set_key_value("printer_extruder_variant",
            variants({"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"}));
        parent.set_key_value("printer_extruder_id", new Slic3r::ConfigOptionInts({1, 1, 2, 2}));
        parent.set_deserialize_strict("retraction_length", "0.8,0.8,0.8,0.8");

        WHEN("the child lists only the Standard variant of each extruder") {
            Slic3r::DynamicPrintConfig child;
            child.set_key_value("printer_extruder_variant", variants({"Direct Drive Standard", "Direct Drive Standard"}));
            child.set_key_value("printer_extruder_id", new Slic3r::ConfigOptionInts({1, 2}));
            child.set_deserialize_strict("retraction_length", "1.1,2.2");
            parent.update_diff_values_to_child_config(child, "printer_extruder_id", "printer_extruder_variant",
                                                      Slic3r::printer_options_with_variant_1,
                                                      Slic3r::printer_options_with_variant_2);
            THEN("each extruder's High Flow variant takes that extruder's value") {
                REQUIRE(parent.opt_serialize("retraction_length") == "1.1,1.1,2.2,2.2");
            }
        }
        WHEN("the child lists no variants") {
            Slic3r::DynamicPrintConfig child;
            child.set_deserialize_strict("retraction_length", "1.1");
            parent.update_diff_values_to_child_config(child, "printer_extruder_id", "printer_extruder_variant",
                                                      Slic3r::printer_options_with_variant_1,
                                                      Slic3r::printer_options_with_variant_2);
            THEN("only the first extruder's variants take the child's value") {
                REQUIRE(parent.opt_serialize("retraction_length") == "1.1,1.1,0.8,0.8");
            }
        }
    }
}

SCENARIO("update_non_diff_values_to_base_config keeps a project's changed values on variants it does not list",
         "[Config][Variant]") {
    std::set<std::string> no_keys;
    auto variants = [](std::initializer_list<std::string> names) { return new Slic3r::ConfigOptionStrings(names); };

    GIVEN("A filament base with three variants") {
        Slic3r::DynamicPrintConfig base;
        base.set_key_value("filament_extruder_variant",
            variants({"Direct Drive Standard", "Bowden Standard", "Direct Drive High Flow"}));
        base.set_deserialize_strict("nozzle_temperature", "220,220,220");

        WHEN("the project was saved when the base had only its first variant") {
            Slic3r::DynamicPrintConfig project;
            project.set_key_value("filament_extruder_variant", variants({"Direct Drive Standard"}));
            project.set_deserialize_strict("nozzle_temperature", "199");

            AND_WHEN("the project lists the value as changed") {
                project.update_non_diff_values_to_base_config(base, project.keys(), {"nozzle_temperature"}, "", "filament_extruder_variant",
                                                              Slic3r::filament_options_with_variant, no_keys);
                THEN("the project's value applies to every variant") {
                    REQUIRE(project.opt_serialize("nozzle_temperature") == "199,199,199");
                }
            }
            AND_WHEN("the project does not list the value as changed") {
                project.update_non_diff_values_to_base_config(base, project.keys(), {}, "", "filament_extruder_variant",
                                                              Slic3r::filament_options_with_variant, no_keys);
                THEN("the base's values replace it") {
                    REQUIRE(project.opt_serialize("nozzle_temperature") == "220,220,220");
                }
            }
        }
        WHEN("the project lists every variant, in another order") {
            Slic3r::DynamicPrintConfig project;
            project.set_key_value("filament_extruder_variant",
                variants({"Bowden Standard", "Direct Drive High Flow", "Direct Drive Standard"}));
            project.set_deserialize_strict("nozzle_temperature", "190,205,199");
            project.update_non_diff_values_to_base_config(base, project.keys(), {"nozzle_temperature"}, "", "filament_extruder_variant",
                                                          Slic3r::filament_options_with_variant, no_keys);
            THEN("each variant keeps its own value") {
                REQUIRE(project.opt_serialize("nozzle_temperature") == "199,190,205");
            }
        }
        WHEN("the project lists no variants") {
            Slic3r::DynamicPrintConfig project;
            project.set_deserialize_strict("nozzle_temperature", "199");
            project.update_non_diff_values_to_base_config(base, project.keys(), {"nozzle_temperature"}, "", "filament_extruder_variant",
                                                          Slic3r::filament_options_with_variant, no_keys);
            THEN("the project's value applies to every variant") {
                REQUIRE(project.opt_serialize("nozzle_temperature") == "199,199,199");
            }
        }
    }

    GIVEN("A two-extruder printer base with two variants per extruder") {
        Slic3r::DynamicPrintConfig base;
        base.set_key_value("printer_extruder_variant",
            variants({"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Standard", "Direct Drive High Flow"}));
        base.set_key_value("printer_extruder_id", new Slic3r::ConfigOptionInts({1, 1, 2, 2}));
        base.set_deserialize_strict("retraction_length", "0.8,0.8,0.8,0.8");

        WHEN("the project lists only the Standard variant of each extruder") {
            Slic3r::DynamicPrintConfig project;
            project.set_key_value("printer_extruder_variant", variants({"Direct Drive Standard", "Direct Drive Standard"}));
            project.set_key_value("printer_extruder_id", new Slic3r::ConfigOptionInts({1, 2}));
            project.set_deserialize_strict("retraction_length", "1.1,2.2");
            project.update_non_diff_values_to_base_config(base, project.keys(), {"retraction_length"}, "printer_extruder_id", "printer_extruder_variant",
                                                          Slic3r::printer_options_with_variant_1,
                                                          Slic3r::printer_options_with_variant_2);
            THEN("each extruder's High Flow variant takes that extruder's value") {
                REQUIRE(project.opt_serialize("retraction_length") == "1.1,1.1,2.2,2.2");
            }
        }
        WHEN("the project lists only the Standard variant of each extruder, and the variant lists as changed") {
            Slic3r::DynamicPrintConfig project;
            project.set_key_value("printer_extruder_variant", variants({"Direct Drive Standard", "Direct Drive Standard"}));
            project.set_key_value("printer_extruder_id", new Slic3r::ConfigOptionInts({1, 2}));
            project.set_deserialize_strict("machine_max_speed_x", "300,100,400,150");
            base.set_deserialize_strict("machine_max_speed_x", "500,200,500,200,500,200,500,200");
            project.update_non_diff_values_to_base_config(base, project.keys(),
                                                          {"machine_max_speed_x", "printer_extruder_id", "printer_extruder_variant"},
                                                          "printer_extruder_id", "printer_extruder_variant",
                                                          Slic3r::printer_options_with_variant_1,
                                                          Slic3r::printer_options_with_variant_2);
            THEN("the variant lists are the base's") {
                REQUIRE(project.opt_serialize("printer_extruder_variant") == base.opt_serialize("printer_extruder_variant"));
                REQUIRE(project.opt_serialize("printer_extruder_id") == "1,1,2,2");
            }
            THEN("each extruder's High Flow variant takes that extruder's pair of limits") {
                REQUIRE(project.opt_serialize("machine_max_speed_x") == "300,100,300,100,400,150,400,150");
            }
        }
        WHEN("the project lists no variants") {
            Slic3r::DynamicPrintConfig project;
            project.set_deserialize_strict("retraction_length", "1.1");
            project.update_non_diff_values_to_base_config(base, project.keys(), {"retraction_length"}, "printer_extruder_id", "printer_extruder_variant",
                                                          Slic3r::printer_options_with_variant_1,
                                                          Slic3r::printer_options_with_variant_2);
            THEN("only the first extruder's variants take the project's value") {
                REQUIRE(project.opt_serialize("retraction_length") == "1.1,1.1,0.8,0.8");
            }
        }
    }
}

// SCENARIO("DynamicPrintConfig JSON serialization", "[Config]") {
//     WHEN("DynamicPrintConfig is serialized and deserialized") {
// 	auto now = std::chrono::high_resolution_clock::now();
// 	auto timestamp = now.time_since_epoch().count();
// 	std::stringstream ss;
// 	ss << "catch_test_serialization_" << timestamp << ".json";
// 	std::string filename = (fs::temp_directory_path() / ss.str()).string();

// TODO: Finish making a unit test for JSON serialization
//         FullPrintConfig full_print_config;
//         DynamicPrintConfig cfg;
//         cfg.apply(full_print_config, false);

//         std::string serialized;
//         try {
//             std::ostringstream ss;
//             cereal::BinaryOutputArchive oarchive(ss);
//             oarchive(cfg);
//             serialized = ss.str();
//         } catch (const std::runtime_error & /* e */) {
//             // e.what();
//         }
// 	CAPTURE(serialized.length());

//         THEN("Config object contains ini file options.") {
//             DynamicPrintConfig cfg2;
//             try {
//                 std::stringstream ss(serialized);
//                 cereal::BinaryInputArchive iarchive(ss);
//                 iarchive(cfg2);
//             } catch (const std::runtime_error & /* e */) {
//                 // e.what();
//             }
// 	    CAPTURE(cfg.diff_report(cfg2));
//             REQUIRE(cfg == cfg2);
//         }
//     }
// }

TEST_CASE("save_to_json round-trips plugin capability references as strings", "[Config][plugins]") {
    ScopedTemporaryFile tmp(".json");
    const std::vector<std::string> refs = {
        "local_plugin;;inset",
        "cloud_plugin;550e8400-e29b-41d4-a716-446655440000;inset"
    };

    std::unique_ptr<DynamicPrintConfig> config_ptr(
        DynamicPrintConfig::new_from_defaults_keys({"slicing_pipeline_plugin"}));
    DynamicPrintConfig config = std::move(*config_ptr);
    config.option<ConfigOptionStrings>("slicing_pipeline_plugin", true)->values = refs;
    config.save_to_json(tmp.string(), "test_preset", "User", "1.0.0.0");

    nlohmann::json j;
    {
        boost::nowide::ifstream ifs(tmp.string());
        ifs >> j;
    }
    REQUIRE(j["slicing_pipeline_plugin"] == nlohmann::json(refs));
    CHECK_FALSE(j.contains("plugins"));

    DynamicPrintConfig reloaded = DynamicPrintConfig::full_print_config();
    ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Disable);
    std::map<std::string, std::string> key_values;
    std::string reason;
    REQUIRE(reloaded.load_from_json(tmp.string(), substitutions, true, key_values, reason) == 0);
    CHECK(reason.empty());
    CHECK(reloaded.option<ConfigOptionStrings>("slicing_pipeline_plugin")->values == refs);
}

TEST_CASE("an empty hotend rack list stays empty through save_to_json and load_from_json", "[Config][MultiNozzle]") {
    // A project saved on a printer without a hotend rack writes these lists as []. Reading [] back
    // must not make a one-element list (a float list used to come back as {0}).
    ScopedTemporaryFile tmp(".json");
    const std::vector<std::string> keys = {"extruder_nozzle_diameter", "extruder_nozzle_slot", "ams_nozzle_idx", "filament_diameter_map"};

    std::unique_ptr<DynamicPrintConfig> config_ptr(DynamicPrintConfig::new_from_defaults_keys(keys));
    DynamicPrintConfig config = std::move(*config_ptr);
    config.option<ConfigOptionFloats>("extruder_nozzle_diameter", true)->values.clear();
    config.option<ConfigOptionInts>("extruder_nozzle_slot", true)->values.clear();
    config.option<ConfigOptionInts>("ams_nozzle_idx", true)->values.clear();
    config.option<ConfigOptionStrings>("filament_diameter_map", true)->values.clear();
    config.save_to_json(tmp.string(), "project_settings", "project", "1.0.0.0");

    nlohmann::json j;
    {
        boost::nowide::ifstream ifs(tmp.string());
        ifs >> j;
    }
    for (const std::string &key : keys)
        REQUIRE(j[key] == nlohmann::json::array());

    // Start from non-empty lists so the load has to clear them.
    DynamicPrintConfig reloaded = DynamicPrintConfig::full_print_config();
    reloaded.option<ConfigOptionFloats>("extruder_nozzle_diameter", true)->values = {0.4, 0.2};
    reloaded.option<ConfigOptionInts>("extruder_nozzle_slot", true)->values = {0, 1};
    reloaded.option<ConfigOptionInts>("ams_nozzle_idx", true)->values = {0};
    reloaded.option<ConfigOptionStrings>("filament_diameter_map", true)->values = {"0.4"};

    ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Disable);
    std::map<std::string, std::string> key_values;
    std::string reason;
    REQUIRE(reloaded.load_from_json(tmp.string(), substitutions, true, key_values, reason) == 0);
    CHECK(reason.empty());
    CHECK(reloaded.option<ConfigOptionFloats>("extruder_nozzle_diameter")->values.empty());
    CHECK(reloaded.option<ConfigOptionInts>("extruder_nozzle_slot")->values.empty());
    CHECK(reloaded.option<ConfigOptionInts>("ams_nozzle_idx")->values.empty());
    CHECK(reloaded.option<ConfigOptionStrings>("filament_diameter_map")->values.empty());
}

TEST_CASE("a filled hotend rack list keeps its values through save_to_json and load_from_json", "[Config][MultiNozzle]") {
    ScopedTemporaryFile tmp(".json");
    std::unique_ptr<DynamicPrintConfig> config_ptr(DynamicPrintConfig::new_from_defaults_keys({"extruder_nozzle_diameter", "extruder_nozzle_slot"}));
    DynamicPrintConfig config = std::move(*config_ptr);
    config.option<ConfigOptionFloats>("extruder_nozzle_diameter", true)->values = {0.4, 0.2};
    config.option<ConfigOptionInts>("extruder_nozzle_slot", true)->values = {0, 3};
    config.save_to_json(tmp.string(), "project_settings", "project", "1.0.0.0");

    DynamicPrintConfig reloaded = DynamicPrintConfig::full_print_config();
    ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Disable);
    std::map<std::string, std::string> key_values;
    std::string reason;
    REQUIRE(reloaded.load_from_json(tmp.string(), substitutions, true, key_values, reason) == 0);
    CHECK(reloaded.option<ConfigOptionFloats>("extruder_nozzle_diameter")->values == std::vector<double>{0.4, 0.2});
    CHECK(reloaded.option<ConfigOptionInts>("extruder_nozzle_slot")->values == std::vector<int>{0, 3});
}

TEST_CASE("load_from_json hands a preset's include list to the caller instead of the config", "[Config]") {
    ScopedTemporaryFile tmp(".json");
    {
        boost::nowide::ofstream ofs(tmp.string());
        ofs << R"({"type":"machine","name":"P","instantiation":"true","include":["T start","T end"],"machine_end_gcode":"M84"})";
    }
    DynamicPrintConfig config;
    ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Disable);
    std::map<std::string, std::string> key_values;
    std::string reason;
    REQUIRE(config.load_from_json(tmp.string(), substitutions, false, key_values, reason) == 0);
    CHECK(reason.empty());
    CHECK(key_values["include"] == R"(["T start","T end"])");
    CHECK_FALSE(config.has("include"));
    CHECK(substitutions.unrecogized_keys.empty());
    CHECK(config.opt_string("machine_end_gcode") == "M84");
}

TEST_CASE("the command line has one run option and no MCP-named one", "[Config]") {
    CHECK(cli_misc_config_def.has("run"));
    CHECK(cli_misc_config_def.has("unrestricted_scripts"));
    CHECK(cli_misc_config_def.has("cad"));
    CHECK(cli_misc_config_def.has("outputdir"));
    CHECK_FALSE(cli_misc_config_def.has("mcp_run"));
    CHECK_FALSE(cli_misc_config_def.has("mcp_run_out"));
    CHECK_FALSE(cli_misc_config_def.has("mcp_token"));
    CHECK(cli_misc_config_def.has("mcp"));
    CHECK(cli_misc_config_def.has("mcp_port"));
    CHECK(cli_misc_config_def.has("mcp_stdio"));
}

TEST_CASE("save_to_json writes the same document to a stream as to a file", "[Config]") {
    DynamicPrintConfig config;
    config.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    config.set_key_value("wall_loops", new ConfigOptionInt(3));
    config.set_key_value("filament_type", new ConfigOptionStrings({ "PLA", "PETG" }));
    config.set_key_value("machine_start_gcode", new ConfigOptionString("G28\nG1 Z5"));

    ScopedTemporaryFile tmp(".json");
    config.save_to_json(tmp.string(), "test_preset", "User", "1.0.0.0");
    std::string file_contents;
    {
        boost::nowide::ifstream ifs(tmp.string());
        file_contents.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    // The file format: one tab per nesting level and a trailing newline.
    REQUIRE_FALSE(file_contents.empty());
    CHECK(file_contents.rfind("{\n\t\"", 0) == 0);
    CHECK(file_contents.back() == '\n');

    std::ostringstream strict, replaced;
    config.save_to_json(strict, "test_preset", "User", "1.0.0.0");
    config.save_to_json(replaced, "test_preset", "User", "1.0.0.0", true);
    CHECK(strict.str() == file_contents);
    CHECK(replaced.str() == file_contents);
    CHECK(nlohmann::json::parse(strict.str())["machine_start_gcode"] == "G28\nG1 Z5");
}

TEST_CASE("text settings keep their backslashes and line breaks through save_to_json and load_from_json", "[Config][Regression]") {
    const std::map<std::string, std::string> texts = {
        {"sparse_infill_rotate_template", R"(0D50%D-40%\100%)"},
        {"machine_start_gcode", "M117 a\\b\nM118 \"\\n\"\r\n\tG28\n\\"},
        {"bed_custom_texture", R"(C:\new\root\bed.svg)"},
    };
    DynamicPrintConfig config;
    for (const auto &[key, text] : texts)
        config.set_key_value(key, new ConfigOptionString(text));

    ScopedTemporaryFile tmp(".json");
    config.save_to_json(tmp.string(), "test_preset", "User", "1.0.0.0");

    DynamicPrintConfig reloaded;
    ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Disable);
    std::map<std::string, std::string> key_values;
    std::string reason;
    REQUIRE(reloaded.load_from_json(tmp.string(), substitutions, true, key_values, reason) == 0);
    CHECK(reason.empty());
    for (const auto &[key, text] : texts) {
        CAPTURE(key);
        CHECK(reloaded.opt_string(key) == text);
    }
}

TEST_CASE("save_to_json replaces invalid UTF-8 in a stream only when asked", "[Config]") {
    DynamicPrintConfig config;
    config.set_key_value("machine_start_gcode", new ConfigOptionString("G28 ; \xff"));

    std::ostringstream strict, replaced;
    CHECK_THROWS_AS(config.save_to_json(strict, "test_preset", "User", "1.0.0.0"), nlohmann::json::type_error);
    REQUIRE_NOTHROW(config.save_to_json(replaced, "test_preset", "User", "1.0.0.0", true));
    CHECK(nlohmann::json::parse(replaced.str())["machine_start_gcode"] == "G28 ; \xEF\xBF\xBD");
}

TEST_CASE("save_to_json leaves an existing file untouched when the config cannot be serialized", "[Config]") {
    DynamicPrintConfig config;
    config.set_key_value("machine_start_gcode", new ConfigOptionString("G28 ; \xff"));

    ScopedTemporaryFile tmp(".json");
    {
        boost::nowide::ofstream ofs(tmp.string());
        ofs << "previous";
    }
    CHECK_THROWS_AS(config.save_to_json(tmp.string(), "test_preset", "User", "1.0.0.0"), nlohmann::json::type_error);

    boost::nowide::ifstream ifs(tmp.string());
    const std::string contents((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    CHECK(contents == "previous");
}

TEST_CASE("plugin capability references survive string-map serialization", "[Config][plugins]") {
    const std::vector<std::string> refs = {
        "master_plugin;;header-stamp",
        "Sample Plugin;1f998ea9-0183-4cc5-957f-4eef659ba4e6;G-code Benchmark (.py)"
    };

    DynamicPrintConfig original = DynamicPrintConfig::full_print_config();
    original.option<ConfigOptionStrings>("slicing_pipeline_plugin", true)->values = refs;

    std::map<std::string, std::string> serialized{
        {"slicing_pipeline_plugin", original.option<ConfigOptionStrings>("slicing_pipeline_plugin")->serialize()}
    };
    CHECK(serialized["slicing_pipeline_plugin"].find("\"master_plugin;;header-stamp\"") != std::string::npos);

    DynamicPrintConfig reloaded = DynamicPrintConfig::full_print_config();
    reloaded.load_string_map(serialized, ForwardCompatibilitySubstitutionRule::Disable);

    CHECK(reloaded.option<ConfigOptionStrings>("slicing_pipeline_plugin")->values == refs);
}

TEST_CASE("parse_capability_ref parses local and cloud references", "[Config][plugin]") {
    const auto local = Slic3r::parse_capability_ref("local_plugin;;post_process");
    REQUIRE(local.has_value());
    CHECK(local->name == "local_plugin");
    CHECK(local->capability_name == "post_process");
    CHECK(local->uuid.empty());

    const auto cloud = Slic3r::parse_capability_ref(
        "cloud_plugin;550e8400-e29b-41d4-a716-446655440000;post_process");
    REQUIRE(cloud.has_value());
    CHECK(cloud->name == "cloud_plugin");
    CHECK(cloud->capability_name == "post_process");
    CHECK(cloud->uuid == "550e8400-e29b-41d4-a716-446655440000");
}

TEST_CASE("parse_capability_ref rejects malformed input", "[Config][plugin]") {
    CHECK_FALSE(Slic3r::parse_capability_ref("").has_value());
    CHECK_FALSE(Slic3r::parse_capability_ref("plugin").has_value());
    CHECK_FALSE(Slic3r::parse_capability_ref("plugin;uuid").has_value());
    CHECK_FALSE(Slic3r::parse_capability_ref(";;capability").has_value());
    CHECK_FALSE(Slic3r::parse_capability_ref(";uuid;capability").has_value());
    CHECK_FALSE(Slic3r::parse_capability_ref("plugin;;").has_value());
    CHECK_FALSE(Slic3r::parse_capability_ref("plugin;uuid;").has_value());
}

namespace {
// Installs a stub capability resolver that echoes the capability type into the reference, so tests
// can assert each plugin-backed option resolved with its own ConfigOptionDef::plugin_type. Resets
// the global resolver on teardown -- tests run in random order and other cases assert the
// no-resolver behavior (an absent "plugins" manifest).
struct PluginResolverFixture {
    PluginResolverFixture() {
        ConfigBase::set_resolve_capability_fn([](const std::string& name, const std::string& type) {
            return name.empty() ? std::string() : name + ";;" + type;
        });
    }
    ~PluginResolverFixture() { ConfigBase::set_resolve_capability_fn(nullptr); }
};
} // namespace

TEST_CASE_METHOD(PluginResolverFixture,
    "update_plugin_manifest derives references generically from plugin-backed options",
    "[Config][plugins]") {
    // Both scalar (printer_agent) and vector (slicing_pipeline_plugin) options opt in via a non-empty
    // ConfigOptionDef::plugin_type (is_plugin_backed) and are resolved with it -- there is no hardcoded
    // per-option switch. printer_agent in particular relies on its plugin_type metadata being wired up
    // (it is edited via a dedicated widget, not the plugin_picker).
    std::unique_ptr<DynamicPrintConfig> config_ptr(DynamicPrintConfig::new_from_defaults_keys(
        {"slicing_pipeline_plugin", "printer_agent"}));
    DynamicPrintConfig config = std::move(*config_ptr);
    config.option<ConfigOptionStrings>("slicing_pipeline_plugin", true)->values = {"sp"};
    config.option<ConfigOptionString>("printer_agent", true)->value            = "agent";

    config.update_plugin_manifest();
    const std::vector<std::string> manifest = config.option<ConfigOptionStrings>("plugins")->values;

    using Catch::Matchers::VectorContains;
    REQUIRE_THAT(manifest, VectorContains(std::string("sp;;slicing-pipeline")));
    REQUIRE_THAT(manifest, VectorContains(std::string("agent;;printer-connection")));
    CHECK(manifest.size() == 2);
}

TEST_CASE_METHOD(PluginResolverFixture,
    "update_plugin_manifest de-duplicates references and skips unset options",
    "[Config][plugins]") {
    std::unique_ptr<DynamicPrintConfig> config_ptr(DynamicPrintConfig::new_from_defaults_keys(
        {"slicing_pipeline_plugin", "printer_agent"}));
    DynamicPrintConfig config = std::move(*config_ptr);
    config.option<ConfigOptionStrings>("slicing_pipeline_plugin", true)->values = {"x", "x"};  // duplicate
    // printer_agent stays at its default empty value -> contributes nothing to the manifest.

    config.update_plugin_manifest();
    const std::vector<std::string> manifest = config.option<ConfigOptionStrings>("plugins")->values;

    CHECK(manifest == std::vector<std::string>{"x;;slicing-pipeline"});
}

TEST_CASE_METHOD(PluginResolverFixture,
    "a printer preset config keeps its manifest in printer_plugins",
    "[Config][plugins]") {
    // The full print config applies the printer preset after the process preset, so a printer manifest
    // stored in "plugins" would replace the process preset's.
    std::unique_ptr<DynamicPrintConfig> printer(DynamicPrintConfig::new_from_defaults_keys(
        {"printer_agent", "printer_plugins"}));
    printer->option<ConfigOptionString>("printer_agent", true)->value = "agent";

    printer->update_plugin_manifest();
    CHECK(printer->option("plugins") == nullptr);
    CHECK(printer->option<ConfigOptionStrings>("printer_plugins")->values == std::vector<std::string>{"agent;;printer-connection"});

    // A full config holds both keys and keeps the combined manifest in "plugins".
    std::unique_ptr<DynamicPrintConfig> full(DynamicPrintConfig::new_from_defaults_keys(
        {"printer_agent", "printer_plugins", "plugins"}));
    full->option<ConfigOptionString>("printer_agent", true)->value = "agent";
    full->update_plugin_manifest();
    CHECK(full->option<ConfigOptionStrings>("plugins")->values == std::vector<std::string>{"agent;;printer-connection"});
    CHECK(full->option<ConfigOptionStrings>("printer_plugins")->values.empty());
}

TEST_CASE("update_plugin_manifest keeps the entry of a capability that is not loaded here", "[Config][plugins]") {
    // Saving a preset on a machine that lacks one of its plugins must not drop that plugin from the
    // manifest other machines read.
    ConfigBase::set_resolve_capability_fn([](const std::string& name, const std::string& type) {
        return name == "offline" || name == "gone" ? std::string() : name + ";;" + type;
    });
    std::unique_ptr<DynamicPrintConfig> config(DynamicPrintConfig::new_from_defaults_keys(
        {"slicing_pipeline_plugin", "plugins"}));
    config->option<ConfigOptionStrings>("slicing_pipeline_plugin", true)->values = {"offline", "here", "gone"};
    config->option<ConfigOptionStrings>("plugins", true)->values = {"Pack;3f2a6c1e;offline", "Other;9b1d;stale"};

    config->update_plugin_manifest();
    ConfigBase::set_resolve_capability_fn(nullptr);
    // "gone" resolves nowhere and has no previous entry; the stale entry nobody references is dropped.
    CHECK(config->option<ConfigOptionStrings>("plugins")->values ==
          std::vector<std::string>{"Pack;3f2a6c1e;offline", "here;;slicing-pipeline"});
}

TEST_CASE("unresolved_plugin_capabilities reports exactly the values the manifest drops", "[Config][plugins]") {
    // GUI save entry points use this query to warn before a preset loses a plugin reference, so it
    // must match the serializer's notion of "unresolved" -- same options, same resolver calls.
    ConfigBase::set_resolve_capability_fn([](const std::string& name, const std::string& type) {
        return name == "offline" ? std::string() : name + ";;" + type;
    });
    std::unique_ptr<DynamicPrintConfig> config(DynamicPrintConfig::new_from_defaults_keys(
        {"slicing_pipeline_plugin", "printer_agent", "plugins"}));
    config->option<ConfigOptionStrings>("slicing_pipeline_plugin", true)->values = {"offline", "here"};
    config->option<ConfigOptionString>("printer_agent", true)->value              = "agent";

    const std::vector<UnresolvedPluginCapability> unresolved = config->unresolved_plugin_capabilities();
    config->update_plugin_manifest();
    const std::vector<std::string> manifest = config->option<ConfigOptionStrings>("plugins")->values;
    ConfigBase::set_resolve_capability_fn(nullptr);

    // Only the value no plugin can provide is reported; the resolved ones are not.
    REQUIRE(unresolved.size() == 1);
    CHECK(unresolved.front().opt_key == "slicing_pipeline_plugin");
    CHECK(unresolved.front().capability_name == "offline");
    // ... and the manifest holds the complementary set of references (keys() is in sorted order,
    // so printer_agent comes first).
    CHECK(manifest == std::vector<std::string>{"agent;;printer-connection", "here;;slicing-pipeline"});
}

TEST_CASE("unresolved_plugin_capabilities is empty without a resolver", "[Config][plugins]") {
    // CLI/headless leaves the loaded manifest untouched when it serializes, so nothing is lost and
    // there is nothing to prompt about.
    ConfigBase::set_resolve_capability_fn(nullptr);
    std::unique_ptr<DynamicPrintConfig> config(DynamicPrintConfig::new_from_defaults_keys(
        {"slicing_pipeline_plugin", "plugins"}));
    config->option<ConfigOptionStrings>("slicing_pipeline_plugin", true)->values = {"offline"};
    CHECK(config->unresolved_plugin_capabilities().empty());
}

TEST_CASE("unresolved_plugin_capabilities skips a value whose manifest entry is kept", "[Config][plugins]") {
    // A save on a machine without the plugin keeps the entry the manifest already holds, so no
    // reference is lost and there is nothing to prompt about.
    ConfigBase::set_resolve_capability_fn([](const std::string& name, const std::string& type) {
        return name == "offline" ? std::string() : name + ";;" + type;
    });
    std::unique_ptr<DynamicPrintConfig> config(DynamicPrintConfig::new_from_defaults_keys(
        {"slicing_pipeline_plugin", "plugins"}));
    config->option<ConfigOptionStrings>("slicing_pipeline_plugin", true)->values = {"offline"};
    config->option<ConfigOptionStrings>("plugins", true)->values = {"Pack;3f2a6c1e;offline"};

    const std::vector<UnresolvedPluginCapability> unresolved = config->unresolved_plugin_capabilities();
    config->update_plugin_manifest();
    const std::vector<std::string> manifest = config->option<ConfigOptionStrings>("plugins")->values;
    ConfigBase::set_resolve_capability_fn(nullptr);

    CHECK(unresolved.empty());
    CHECK(manifest == std::vector<std::string>{"Pack;3f2a6c1e;offline"});
}

TEST_CASE("A printer preset keeps the printer_plugins entry of a capability not loaded here", "[Config][plugins]") {
    ConfigBase::set_resolve_capability_fn([](const std::string& name, const std::string& type) {
        return name == "gone" ? std::string() : name + ";;" + type;
    });
    std::unique_ptr<DynamicPrintConfig> config(DynamicPrintConfig::new_from_defaults_keys(
        {"printer_agent", "printer_plugins"}));
    config->option<ConfigOptionString>("printer_agent", true)->value = "gone";
    config->option<ConfigOptionStrings>("printer_plugins", true)->values = {"Pack;3f2a6c1e;gone"};

    const std::vector<UnresolvedPluginCapability> unresolved = config->unresolved_plugin_capabilities();
    config->update_plugin_manifest();
    const std::vector<std::string> manifest = config->option<ConfigOptionStrings>("printer_plugins")->values;
    ConfigBase::set_resolve_capability_fn(nullptr);

    CHECK(unresolved.empty());
    CHECK(manifest == std::vector<std::string>{"Pack;3f2a6c1e;gone"});
    CHECK(config->option("plugins") == nullptr);
}

TEST_CASE("Legacy printer plugin references move into printer_plugins on load", "[Config][plugins]") {
    // A printer preset written before "printer_plugins" existed carries its references under the
    // process preset's key, which is not a printer option; remove_invalid_keys would report and drop
    // them, and the notice for a plugin this machine lacks would go with them.
    std::unique_ptr<DynamicPrintConfig> defaults(DynamicPrintConfig::new_from_defaults_keys(Preset::printer_options()));
    DynamicPrintConfig                  child(*defaults);
    child.option<ConfigOptionStrings>("printer_plugins")->values = {"Parent Agent;1111;agent"};
    child.set_key_value("plugins", new ConfigOptionStrings{"Child Agent;2222;agent"});

    // Merged, not replaced: the child file holds only its own references, the parent's manifest is
    // already in the config the child was built from.
    CHECK(Preset::remove_invalid_keys(child, *defaults).empty());
    CHECK(child.option("plugins") == nullptr);
    CHECK(child.option<ConfigOptionStrings>("printer_plugins")->values ==
          std::vector<std::string>{"Parent Agent;1111;agent", "Child Agent;2222;agent"});

    // A process preset keeps its own manifest: "plugins" is one of its keys.
    std::unique_ptr<DynamicPrintConfig> print_defaults(DynamicPrintConfig::new_from_defaults_keys(
        {"slicing_pipeline_plugin", "plugins"}));
    DynamicPrintConfig print(*print_defaults);
    print.option<ConfigOptionStrings>("plugins")->values = {"Pack;3333;pipeline"};
    CHECK(Preset::remove_invalid_keys(print, *print_defaults).empty());
    CHECK(print.option<ConfigOptionStrings>("plugins")->values == std::vector<std::string>{"Pack;3333;pipeline"});

    // A print preset that somehow holds both keys must still keep its own manifest: the migration only
    // runs for a printer config, else "plugins" would move into a key the same check then strips.
    DynamicPrintConfig both(*print_defaults);
    both.option<ConfigOptionStrings>("plugins")->values = {"Pack;3333;pipeline"};
    both.set_key_value("printer_plugins", new ConfigOptionStrings{"Pack;4444;asset"});
    CHECK(Preset::remove_invalid_keys(both, *print_defaults) == "printer_plugins");
    CHECK(both.option<ConfigOptionStrings>("plugins")->values == std::vector<std::string>{"Pack;3333;pipeline"});
    CHECK(both.option("printer_plugins") == nullptr);
}
TEST_CASE("H2C/A2L-era multi-nozzle and pre-heat config keys exist", "[config]") {
    // Foundation keys backing H2C 6-nozzle cluster grouping, the pre-heat/pre-cool time
    // model, and wipe-tower nozzle-change handling. Defaults must keep existing
    // single-nozzle printers behaving identically.
    Slic3r::DynamicPrintConfig config = Slic3r::DynamicPrintConfig::full_print_config();

    // Printer / per-extruder options
    REQUIRE(config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count") != nullptr);
    REQUIRE(config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count")->values == std::vector<int>{1});
    REQUIRE(config.option<ConfigOptionBool>("enable_pre_heating") != nullptr);
    REQUIRE(config.option<ConfigOptionBool>("enable_pre_heating")->value == false);
    REQUIRE(config.option<ConfigOptionFloatsNullable>("hotend_cooling_rate") != nullptr);
    REQUIRE(config.option<ConfigOptionFloatsNullable>("hotend_heating_rate") != nullptr);
    REQUIRE(config.option<ConfigOptionFloat>("machine_hotend_change_time") != nullptr);
    REQUIRE(config.option<ConfigOptionFloat>("machine_prepare_compensation_time") != nullptr);

    // Filament pre-cooling / ramming / nozzle-change (nc) options
    REQUIRE(config.option<ConfigOptionIntsNullable>("filament_pre_cooling_temperature") != nullptr);
    REQUIRE(config.option<ConfigOptionIntsNullable>("filament_pre_cooling_temperature_nc") != nullptr);
    REQUIRE(config.option<ConfigOptionFloatsNullable>("filament_preheat_temperature_delta") != nullptr);
    REQUIRE(config.option<ConfigOptionFloatsNullable>("filament_retract_length_nc") != nullptr);
    REQUIRE(config.option<ConfigOptionFloats>("filament_change_length_nc") != nullptr);
    REQUIRE(config.option<ConfigOptionFloats>("filament_prime_volume_nc") != nullptr);
    REQUIRE(config.option<ConfigOptionFloatsNullable>("filament_ramming_travel_time") != nullptr);
    REQUIRE(config.option<ConfigOptionFloatsNullable>("filament_ramming_travel_time_nc") != nullptr);
    REQUIRE(config.option<ConfigOptionFloatsNullable>("filament_ramming_volumetric_speed") != nullptr);
    REQUIRE(config.option<ConfigOptionFloatsNullable>("filament_ramming_volumetric_speed_nc") != nullptr);

    // Spot-check defaults that must not alter existing behavior.
    REQUIRE(config.option<ConfigOptionFloatsNullable>("filament_retract_length_nc")->values == std::vector<double>{10.});
    REQUIRE(config.option<ConfigOptionFloats>("filament_prime_volume_nc")->values == std::vector<double>{60.});
    REQUIRE(config.option<ConfigOptionIntsNullable>("filament_pre_cooling_temperature_nc")->values == std::vector<int>{0});
    REQUIRE(config.option<ConfigOptionFloatsNullable>("filament_ramming_volumetric_speed")->values == std::vector<double>{-1});
}

SCENARIO("ConfigOptionVector::set_to_index with stride=1 copies values correctly", "[Config][set_to_index]") {
    GIVEN("A destination vector and a source vector with 3 values") {
        Slic3r::ConfigOptionFloats dest({0.0});
        Slic3r::ConfigOptionFloats src({10.0, 20.0, 30.0});
        std::vector<int> variant_index = {0, 1, 2};
        int stride = 1;

        WHEN("set_to_index is called with stride=1") {
            dest.set_to_index(&src, variant_index, stride);

            THEN("The destination contains the source values") {
                REQUIRE(dest.values.size() == 3);
                REQUIRE(dest.values[0] == 10.0);
                REQUIRE(dest.values[1] == 20.0);
                REQUIRE(dest.values[2] == 30.0);
            }
        }
    }

    GIVEN("A destination vector and a source vector with subset mapping") {
        Slic3r::ConfigOptionFloats dest({0.0});
        Slic3r::ConfigOptionFloats src({100.0, 200.0, 300.0});
        std::vector<int> variant_index = {1, 2};
        int stride = 1;

        WHEN("set_to_index maps only indices 1 and 2") {
            dest.set_to_index(&src, variant_index, stride);

            THEN("Only the mapped values are copied, default fills the others") {
                REQUIRE(dest.values.size() == 2);
                REQUIRE(dest.values[0] == 200.0);
                REQUIRE(dest.values[1] == 300.0);
            }
        }
    }
}

SCENARIO("ConfigOptionVector::set_to_index with stride=2 copies grouped values correctly", "[Config][set_to_index]") {
    GIVEN("A destination vector and a source vector with stride=2 (e.g., nozzle groups)") {
        // Source has 4 groups of 2 values each: (10,11), (20,21), (30,31), (40,41)
        Slic3r::ConfigOptionFloats dest({0.0});
        Slic3r::ConfigOptionFloats src({10.0, 11.0, 20.0, 21.0, 30.0, 31.0, 40.0, 41.0});
        int stride = 2;

        WHEN("set_to_index maps groups 0, 1, 3") {
            std::vector<int> variant_index = {0, 1, 3};
            dest.set_to_index(&src, variant_index, stride);

            THEN("The destination has 3 groups (6 values) mapped correctly") {
                REQUIRE(dest.values.size() == 6);
                // Group 0: (10, 11)
                REQUIRE(dest.values[0] == 10.0);
                REQUIRE(dest.values[1] == 11.0);
                // Group 1: (20, 21)
                REQUIRE(dest.values[2] == 20.0);
                REQUIRE(dest.values[3] == 21.0);
                // Group 3: (40, 41)
                REQUIRE(dest.values[4] == 40.0);
                REQUIRE(dest.values[5] == 41.0);
            }
        }
    }

    GIVEN("A destination and a single-group source") {
        Slic3r::ConfigOptionFloats dest({0.0});
        // Source has 1 group of 2 values
        Slic3r::ConfigOptionFloats src({50.0, 60.0});
        int stride = 2;

        WHEN("set_to_index maps group 0 from a single-group source") {
            std::vector<int> variant_index = {0};
            dest.set_to_index(&src, variant_index, stride);

            THEN("The destination contains the single group correctly") {
                REQUIRE(dest.values.size() == 2);
                REQUIRE(dest.values[0] == 50.0);
                REQUIRE(dest.values[1] == 60.0);
            }
        }
    }
}

SCENARIO("ConfigOptionVector::set_to_index handles empty dest_index", "[Config][set_to_index]") {
    GIVEN("A destination and source with stride=2") {
        Slic3r::ConfigOptionFloats dest({0.0});
        Slic3r::ConfigOptionFloats src({10.0, 11.0, 20.0, 21.0});
        std::vector<int> variant_index = {};
        int stride = 2;

        WHEN("set_to_index is called with an empty index vector") {
            dest.set_to_index(&src, variant_index, stride);

            THEN("The destination is resized to 0") {
                REQUIRE(dest.values.size() == 0);
            }
        }
    }
}

SCENARIO("ConfigOptionVector::set_to_index handles nil values in source", "[Config][set_to_index]") {
    GIVEN("A source with a nil group (stride=2)") {
        Slic3r::ConfigOptionFloatsNullable dest({0.0});
        Slic3r::ConfigOptionFloatsNullable src({10.0, 11.0,
            Slic3r::ConfigOptionFloatsNullable::nil_value(), Slic3r::ConfigOptionFloatsNullable::nil_value(),
            30.0, 31.0});
        int stride = 2;

        WHEN("set_to_index maps all groups including the nil one") {
            std::vector<int> variant_index = {0, 1, 2};
            dest.set_to_index(&src, variant_index, stride);

            THEN("Non-nil groups are copied and the nil group keeps the default") {
                REQUIRE(dest.values.size() == 6);
                // Group 0: (10, 11) — copied
                REQUIRE(dest.values[0] == 10.0);
                REQUIRE(dest.values[1] == 11.0);
                // Group 1: nil — keeps default (the front value = 10.0)
                REQUIRE(dest.values[2] == 10.0);
                REQUIRE(dest.values[3] == 10.0);
                // Group 2: (30, 31) — copied
                REQUIRE(dest.values[4] == 30.0);
                REQUIRE(dest.values[5] == 31.0);
            }
        }
    }
}

SCENARIO("ConfigOptionVector::set_to_index handles out-of-bounds dest_index", "[Config][set_to_index]") {
    GIVEN("A source with only 2 groups (4 values) but dest_index references group 3") {
        Slic3r::ConfigOptionFloats dest({0.0});
        Slic3r::ConfigOptionFloats src({10.0, 11.0, 20.0, 21.0}); // 2 groups of stride 2
        int stride = 2;

        WHEN("set_to_index maps group 3 which is out of bounds") {
            std::vector<int> variant_index = {0, 3}; // group 3 is out of range
            dest.set_to_index(&src, variant_index, stride);

            THEN("Group 0 is copied, group 3 falls back to default without crashing") {
                REQUIRE(dest.values.size() == 4);
                // Group 0: (10, 11) — copied
                REQUIRE(dest.values[0] == 10.0);
                REQUIRE(dest.values[1] == 11.0);
                // Group 3: out of bounds — keeps default (10.0 = src.values.front())
                REQUIRE(dest.values[2] == 10.0);
                REQUIRE(dest.values[3] == 10.0);
            }
        }
    }
}

SCENARIO("ConfigOptionVector::set_to_index handles negative dest_index values", "[Config][set_to_index]") {
    GIVEN("A destination and source with a negative entry in dest_index") {
        // The dest is initially empty, so resize fills all slots with src.values.front().
        Slic3r::ConfigOptionFloats dest;
        Slic3r::ConfigOptionFloats src({100.0, 101.0, 200.0, 201.0});
        int stride = 2;

        WHEN("set_to_index maps group 0 and a negative index") {
            std::vector<int> variant_index = {-1, 0};
            dest.set_to_index(&src, variant_index, stride);

            THEN("The negative index is skipped, the valid group is copied") {
                REQUIRE(dest.values.size() == 4);
                // Position 0 (variant_index[0] = -1): skipped, keeps default fill
                // from resize (src.values.front() = 100.0, applied to all new elements)
                REQUIRE(dest.values[0] == 100.0);
                REQUIRE(dest.values[1] == 100.0);
                // Position 1 (variant_index[1] = 0): copied from group 0 of src
                REQUIRE(dest.values[2] == 100.0);
                REQUIRE(dest.values[3] == 101.0);
            }
        }
    }
}

SCENARIO("ConfigOptionVector::set_to_index handles single-element groups with stride=1", "[Config][set_to_index]") {
    GIVEN("A destination re-mapping one variant index with a stride=1 source") {
        // Simulates the PrintObject.cpp code path: stride=1, variant_index={1}
        Slic3r::ConfigOptionFloats dest({99.0, 99.0, 99.0, 99.0}); // pre-sized for 4 extruders
        Slic3r::ConfigOptionFloats src({0.5, 0.6, 0.7, 0.8});      // 4 extruder values
        std::vector<int> variant_index = {1}; // only extruder 1 is active
        int stride = 1;

        WHEN("set_to_index is called") {
            dest.set_to_index(&src, variant_index, stride);

            THEN("Only the mapped value is copied, rest are defaulted") {
                REQUIRE(dest.values.size() == 1);
                REQUIRE(dest.values[0] == 0.6);
            }
        }
    }
}

SCENARIO("ConfigOptionVector::set_to_index throws on incompatible type", "[Config][set_to_index]") {
    GIVEN("A Floats destination and an Ints source") {
        Slic3r::ConfigOptionFloats dest({0.0});
        Slic3r::ConfigOptionInts src({1, 2, 3});
        std::vector<int> variant_index = {0};
        int stride = 1;

        WHEN("set_to_index is called with mismatched types") {
            THEN("A ConfigurationError is thrown") {
                REQUIRE_THROWS_AS(dest.set_to_index(&src, variant_index, stride), Slic3r::ConfigurationError);
            }
        }
    }
}

TEST_CASE("read_cli applies valid values and collects non-option arguments", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--nozzle-temperature", "210,190", "--reduce-crossing-wall=1", "model.3mf"};
    REQUIRE(config.read_cli(5, argv, &extra, &keys));
    REQUIRE(config.opt<ConfigOptionInts>("nozzle_temperature")->values == std::vector<int>{210, 190});
    REQUIRE(config.opt<ConfigOptionBool>("reduce_crossing_wall")->value);
    REQUIRE(extra == t_config_option_keys{"model.3mf"});
    REQUIRE(keys == t_config_option_keys{"nozzle_temperature", "reduce_crossing_wall"});
}

TEST_CASE("read_cli rejects nil for a non-nullable vector option", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--nozzle-temperature", "nil"};
    REQUIRE_FALSE(config.read_cli(3, argv, &extra, &keys));
}

TEST_CASE("read_cli rejects an invalid boolean value", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--reduce-crossing-wall=maybe"};
    REQUIRE_FALSE(config.read_cli(2, argv, &extra, &keys));
}

TEST_CASE("read_cli accepts the common spellings of a boolean value", "[Config]") {
    const auto [text, expected] = GENERATE(table<const char*, bool>({
        {"--reduce-crossing-wall=1", true},
        {"--reduce-crossing-wall=true", true},
        {"--reduce-crossing-wall=Yes", true},
        {"--reduce-crossing-wall=on", true},
        {"--reduce-crossing-wall=enabled", true},
        {"--reduce-crossing-wall=TRUE", true},
        {"--reduce-crossing-wall=oN", true},
        {"--reduce-crossing-wall=0", false},
        {"--reduce-crossing-wall=false", false},
        {"--reduce-crossing-wall=No", false},
        {"--reduce-crossing-wall=off", false},
        {"--reduce-crossing-wall=disabled", false},
        {"--reduce-crossing-wall=FALSE", false},
        {"--reduce-crossing-wall=DiSaBlEd", false},
    }));

    DYNAMIC_SECTION(text) {
        Slic3r::DynamicPrintConfig config;
        t_config_option_keys extra, keys;
        const char* argv[] = {"orca-slicer", text};
        REQUIRE(config.read_cli(2, argv, &extra, &keys));
        REQUIRE(config.opt<ConfigOptionBool>("reduce_crossing_wall")->value == expected);
    }
}

TEST_CASE("read_cli accepts the common boolean spellings inside a bools vector", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-soluble=true,no,1"};
    REQUIRE(config.read_cli(2, argv, &extra, &keys));
    REQUIRE(config.opt<ConfigOptionBools>("filament_soluble")->values == std::vector<unsigned char>{1, 0, 1});
}

TEST_CASE("read_cli trims whitespace around boolean spellings", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--reduce-crossing-wall= true ", "--filament-soluble= true , no ,1"};
    REQUIRE(config.read_cli(3, argv, &extra, &keys));
    REQUIRE(config.opt<ConfigOptionBool>("reduce_crossing_wall")->value);
    REQUIRE(config.opt<ConfigOptionBools>("filament_soluble")->values == std::vector<unsigned char>{1, 0, 1});
}

TEST_CASE("read_cli normalizes boolean spellings when a bools vector is repeated", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-soluble=true", "--filament-soluble=off"};
    REQUIRE(config.read_cli(3, argv, &extra, &keys));
    REQUIRE(config.opt<ConfigOptionBools>("filament_soluble")->values == std::vector<unsigned char>{1, 0});
}

TEST_CASE("read_cli keeps nil alongside boolean spellings in a nullable bools vector", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--enable-overhang-speed=nil,yes,off"};
    REQUIRE(config.read_cli(2, argv, &extra, &keys));
    auto* opt = config.opt<ConfigOptionBoolsNullable>("enable_overhang_speed");
    REQUIRE(opt != nullptr);
    REQUIRE(opt->values.size() == 3);
    REQUIRE(opt->is_nil(0));
    REQUIRE(opt->values[1] == 1);
    REQUIRE(opt->values[2] == 0);
}

TEST_CASE("read_cli rejects an empty item inside a bools vector", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-soluble=true,,1"};
    REQUIRE_FALSE(config.read_cli(2, argv, &extra, &keys));
}

TEST_CASE("read_cli rejects an unknown spelling next to a valid one in a bools vector", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-soluble=true,affirmative"};
    REQUIRE_FALSE(config.read_cli(2, argv, &extra, &keys));
}

// The normalization lives in read_cli's boolean branches, so options of other types keep the
// value verbatim - a path named "on" or a colour named "true" must not turn into "1".
TEST_CASE("read_cli leaves boolean spellings alone for non-boolean options", "[Config]") {
    SECTION("string option") {
        Slic3r::DynamicPrintAndCLIConfig config;
        t_config_option_keys extra, keys;
        const char* argv[] = {"orca-slicer", "--logfile=true"};
        REQUIRE(config.read_cli(2, argv, &extra, &keys));
        REQUIRE(config.opt<ConfigOptionString>("logfile")->value == "true");
    }
    SECTION("strings vector option") {
        Slic3r::DynamicPrintConfig config;
        t_config_option_keys extra, keys;
        const char* argv[] = {"orca-slicer", "--filament-colour=on;off"};
        REQUIRE(config.read_cli(2, argv, &extra, &keys));
        REQUIRE(config.opt<ConfigOptionStrings>("filament_colour")->values == std::vector<std::string>{"on", "off"});
    }
}

TEST_CASE("read_cli treats a bare boolean flag as true without consuming the next argument", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--reduce-crossing-wall", "model.3mf"};
    REQUIRE(config.read_cli(3, argv, &extra, &keys));
    REQUIRE(config.opt<ConfigOptionBool>("reduce_crossing_wall")->value);
    REQUIRE(extra == t_config_option_keys{"model.3mf"});
}

TEST_CASE("read_cli rejects an invalid scalar numeric value", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--top-shell-layers", "several"};
    REQUIRE_FALSE(config.read_cli(3, argv, &extra, &keys));
}

TEST_CASE("A scalar option keeps its value when deserializing fails", "[Config]") {
    using Catch::Matchers::WithinAbs;

    SECTION("float") {
        ConfigOptionFloat opt(7.5);
        REQUIRE_FALSE(opt.deserialize("abc"));
        CHECK_THAT(opt.value, WithinAbs(7.5, 1e-9));
    }
    SECTION("int") {
        ConfigOptionInt opt(3);
        REQUIRE_FALSE(opt.deserialize("abc"));
        CHECK(opt.value == 3);
    }
    SECTION("percent") {
        ConfigOptionPercent opt(40.);
        REQUIRE_FALSE(opt.deserialize("abc%"));
        CHECK_THAT(opt.value, WithinAbs(40., 1e-9));
    }
    SECTION("float or percent") {
        ConfigOptionFloatOrPercent opt(0.4, false);
        REQUIRE_FALSE(opt.deserialize("abc%"));
        CHECK_THAT(opt.value, WithinAbs(0.4, 1e-9));
        CHECK_FALSE(opt.percent);
    }
    SECTION("point") {
        ConfigOptionPoint opt(Vec2d(1., 2.));
        REQUIRE_FALSE(opt.deserialize("5,abc"));
        CHECK(opt.value == Vec2d(1., 2.));
    }
    SECTION("point3") {
        ConfigOptionPoint3 opt(Vec3d(1., 2., 3.));
        REQUIRE_FALSE(opt.deserialize("5,6,abc"));
        CHECK(opt.value == Vec3d(1., 2., 3.));
    }
}

TEST_CASE("A scalar option still takes a valid value", "[Config]") {
    using Catch::Matchers::WithinAbs;

    ConfigOptionFloatOrPercent opt(0.4, false);
    REQUIRE(opt.deserialize("50%"));
    CHECK_THAT(opt.value, WithinAbs(50., 1e-9));
    CHECK(opt.percent);

    ConfigOptionPoint point;
    REQUIRE(point.deserialize("3x4"));
    CHECK(point.value == Vec2d(3., 4.));
}

TEST_CASE("read_cli appends values when a vector option is repeated", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--nozzle-temperature", "210", "--nozzle-temperature", "190,200"};
    REQUIRE(config.read_cli(5, argv, &extra, &keys));
    REQUIRE(config.opt<ConfigOptionInts>("nozzle_temperature")->values == std::vector<int>{210, 190, 200});
    // the key is recorded once, on first use
    REQUIRE(keys == t_config_option_keys{"nozzle_temperature"});
}

TEST_CASE("read_cli parses a bools vector given in the --flag=values form", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-soluble=1,0,1"};
    REQUIRE(config.read_cli(2, argv, &extra, &keys));
    REQUIRE(config.opt<ConfigOptionBools>("filament_soluble")->values == std::vector<unsigned char>{1, 0, 1});
}

TEST_CASE("read_cli rejects an invalid value inside a bools vector", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-soluble=1,maybe"};
    REQUIRE_FALSE(config.read_cli(2, argv, &extra, &keys));
}

TEST_CASE("read_cli appends true for a bare bools vector flag", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-soluble"};
    REQUIRE(config.read_cli(2, argv, &extra, &keys));
    REQUIRE(config.opt<ConfigOptionBools>("filament_soluble")->values == std::vector<unsigned char>{1});
}

TEST_CASE("read_cli splits a strings vector on semicolons and unescapes quoted items", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-colour", "#FF0000;\"a\\nb\";#00FF00"};
    REQUIRE(config.read_cli(3, argv, &extra, &keys));
    auto& values = config.opt<ConfigOptionStrings>("filament_colour")->values;
    REQUIRE(values == std::vector<std::string>{"#FF0000", "a\nb", "#00FF00"});
}

TEST_CASE("read_cli rejects a strings vector with an unterminated quote", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-colour", "\"oops"};
    REQUIRE_FALSE(config.read_cli(3, argv, &extra, &keys));
}

TEST_CASE("read_cli parses a points vector in the NxM coordinate form", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--printable-area", "0x0,200x0,200x200,0x200"};
    REQUIRE(config.read_cli(3, argv, &extra, &keys));
    auto& points = config.opt<ConfigOptionPoints>("printable_area")->values;
    REQUIRE(points.size() == 4);
    REQUIRE_THAT(points[1].x(), Catch::Matchers::WithinAbs(200.0, 1e-9));
    REQUIRE_THAT(points[1].y(), Catch::Matchers::WithinAbs(0.0, 1e-9));
    REQUIRE_THAT(points[3].x(), Catch::Matchers::WithinAbs(0.0, 1e-9));
    REQUIRE_THAT(points[3].y(), Catch::Matchers::WithinAbs(200.0, 1e-9));
}

// logfile is a CLI-only option, so it needs the config type whose def pulls in cli_misc_config_def.
TEST_CASE("read_cli stores the log file path as a string", "[Config]") {
    Slic3r::DynamicPrintAndCLIConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--logfile", "orca.log"};
    REQUIRE(config.read_cli(3, argv, &extra, &keys));
    REQUIRE(config.opt<ConfigOptionString>("logfile")->value == "orca.log");
}

TEST_CASE("read_cli accepts nil entries for a nullable vector option", "[Config]") {
    Slic3r::DynamicPrintConfig config;
    t_config_option_keys extra, keys;
    const char* argv[] = {"orca-slicer", "--filament-retraction-length", "nil,2.5"};
    REQUIRE(config.read_cli(3, argv, &extra, &keys));
    auto* opt = config.opt<ConfigOptionFloatsNullable>("filament_retraction_length");
    REQUIRE(opt != nullptr);
    REQUIRE(opt->values.size() == 2);
    REQUIRE(opt->is_nil(0));
    REQUIRE_FALSE(opt->is_nil(1));
    REQUIRE_THAT(opt->values[1], Catch::Matchers::WithinAbs(2.5, 1e-9));
}

// get_at() returns values.front() for an out-of-range index, so calling it on an empty vector
// option is UB. filament_id and filament_is_support are unpopulated on a CLI from-scratch slice.
TEST_CASE("get_filament_type treats empty vector options as absent", "[Config][Filament]")
{
    DynamicPrintConfig config;
    std::string displayed;

    SECTION("an empty filament_type yields no type at all")
    {
        config.set_key_value("filament_type", new ConfigOptionStrings());
        REQUIRE(config.get_filament_type(displayed, 0) == "");
    }

    SECTION("an empty filament_is_support falls back to the plain filament type")
    {
        config.set_key_value("filament_type", new ConfigOptionStrings({"PETG"}));
        config.set_key_value("filament_is_support", new ConfigOptionBools());
        REQUIRE(config.get_filament_type(displayed, 0) == "PETG");
        REQUIRE(displayed == "PETG");
    }

    SECTION("a support filament with an empty filament_id resolves from the type alone")
    {
        config.set_key_value("filament_type", new ConfigOptionStrings({"PLA"}));
        config.set_key_value("filament_is_support", new ConfigOptionBools({true}));
        config.set_key_value("filament_id", new ConfigOptionStrings());
        REQUIRE(config.get_filament_type(displayed, 0) == "PLA-S");
        REQUIRE(displayed == "Sup.PLA");
    }

    SECTION("a populated filament_id still selects the support type by id")
    {
        config.set_key_value("filament_type", new ConfigOptionStrings({"PETG"}));
        config.set_key_value("filament_is_support", new ConfigOptionBools({true}));
        config.set_key_value("filament_id", new ConfigOptionStrings({"GFS00"}));
        REQUIRE(config.get_filament_type(displayed, 0) == "PLA-S");
        REQUIRE(displayed == "Sup.PLA");
    }
}

namespace {

// min_object_distance reads exactly these three options.
DynamicPrintConfig spacing_config(PrinterTechnology tech, PrintSequence seq, double clearance_radius)
{
    DynamicPrintConfig c;
    c.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(tech));
    c.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(seq));
    c.set_key_value("extruder_clearance_radius", new ConfigOptionFloat(clearance_radius));
    return c;
}

} // namespace

TEST_CASE("min_object_distance floors object spacing per print sequence", "[Config]")
{
    struct Case
    {
        std::string       description;
        PrinterTechnology tech;
        PrintSequence     sequence;
        double            clearance_radius;
        double            expected;
    };

    auto c = GENERATE(values<Case>({
        {"sequential FFF takes a clearance radius above the floor", ptFFF, PrintSequence::ByObject, 12., 12.},
        {"sequential FFF holds the floor at the radius",            ptFFF, PrintSequence::ByObject,  6.,  6.},
        {"sequential FFF holds the floor below the radius",         ptFFF, PrintSequence::ByObject,  4.,  6.},
        {"layered FFF ignores the clearance radius",                ptFFF, PrintSequence::ByLayer,  12.,  6.},
        {"SLA is a flat 6mm",                                       ptSLA, PrintSequence::ByObject, 12.,  6.},
        {"SLA ignores the print sequence too",                      ptSLA, PrintSequence::ByLayer,  12.,  6.},
    }));

    DYNAMIC_SECTION(c.description)
    {
        CHECK_THAT(min_object_distance(spacing_config(c.tech, c.sequence, c.clearance_radius)),
                   Catch::Matchers::WithinAbs(c.expected, 1e-9));
    }
}

TEST_CASE("min_object_distance yields no floor when an FFF config lacks the options", "[Config]")
{
    // Missing options yield 0 rather than an error, so a caller gets no floor at all.
    SECTION("no clearance radius") {
        DynamicPrintConfig c;
        c.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptFFF));
        c.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(PrintSequence::ByObject));
        CHECK_THAT(min_object_distance(c), Catch::Matchers::WithinAbs(0., 1e-9));
    }

    SECTION("no print sequence") {
        DynamicPrintConfig c;
        c.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptFFF));
        c.set_key_value("extruder_clearance_radius", new ConfigOptionFloat(12.));
        CHECK_THAT(min_object_distance(c), Catch::Matchers::WithinAbs(0., 1e-9));
    }

    SECTION("nothing at all") {
        CHECK_THAT(min_object_distance(DynamicPrintConfig{}), Catch::Matchers::WithinAbs(0., 1e-9));
    }

    SECTION("an unset printer technology is treated as FFF") {
        DynamicPrintConfig c;
        c.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(PrintSequence::ByObject));
        c.set_key_value("extruder_clearance_radius", new ConfigOptionFloat(12.));
        CHECK_THAT(min_object_distance(c), Catch::Matchers::WithinAbs(12., 1e-9));
    }
}

TEST_CASE("handle_legacy maps the boolean arc fitting values to modes", "[Config]") {
    const auto [value, mode] = GENERATE(table<std::string, ArcFittingMode>({
        { "0",             ArcFittingMode::Disabled },
        { "false",         ArcFittingMode::Disabled },
        { "1",             ArcFittingMode::Enabled },
        { "true",          ArcFittingMode::Enabled },
        { "sparse_infill", ArcFittingMode::SparseInfill },
    }));
    INFO(value);
    ConfigSubstitutionContext ctxt(ForwardCompatibilitySubstitutionRule::Disable);
    DynamicPrintConfig config;
    config.set_deserialize("enable_arc_fitting", value, ctxt);
    CHECK(config.opt_enum<ArcFittingMode>("enable_arc_fitting") == mode);
}

TEST_CASE("handle_legacy migrates the adaptive TPMS keys", "[Config]") {
    ConfigSubstitutionContext ctxt(ForwardCompatibilitySubstitutionRule::Enable);
    DynamicPrintConfig config;
    config.set_deserialize("tpms_adaptive", "stepped_shells", ctxt);
    config.set_deserialize("tpms_interior_density", "12%", ctxt);
    config.set_deserialize("tpms_adaptive_gradient", "quadratic", ctxt);

    CHECK(config.opt_enum<AdaptiveInfillMode>("adaptive_infill_mode") == AdaptiveInfillMode::SteppedShells);
    CHECK(config.option<ConfigOptionPercent>("adaptive_infill_interior_density")->value == Catch::Approx(12.));
    CHECK(config.opt_enum<AdaptiveInfillGradient>("adaptive_infill_gradient") == AdaptiveInfillGradient::Quadratic);
    CHECK(ctxt.substitutions.empty());
}

TEST_CASE("normalize_fdm leaves feature filaments on Default", "[Config]") {
    DynamicPrintConfig config;
    config.set_key_value("sparse_infill_filament_id", new ConfigOptionInt(2));
    config.set_key_value("internal_solid_filament_id", new ConfigOptionInt(0));
    config.set_key_value("top_surface_filament_id", new ConfigOptionInt(3));
    config.normalize_fdm();
    CHECK(config.opt_int("internal_solid_filament_id") == 0);
    CHECK_FALSE(config.has("bottom_surface_filament_id"));
}

TEST_CASE("silent_mode is no longer saved and is dropped on load", "[Config]") {
    DynamicPrintConfig full;
    full.apply(FullPrintConfig::defaults());
    CHECK_FALSE(full.has("silent_mode"));

    // Projects saved before its removal still carry it.
    ConfigSubstitutionContext ctxt(ForwardCompatibilitySubstitutionRule::Enable);
    DynamicPrintConfig        config;
    config.set_deserialize("silent_mode", "0", ctxt);
    CHECK_FALSE(config.has("silent_mode"));
    CHECK(ctxt.unrecogized_keys == std::vector<std::string>{"silent_mode"});
}

TEST_CASE("handle_legacy migrates every IDEX/IQEX key testers already have", "[Config]") {
    // Three eras of saved profiles: the feature shipped as iXex (is_ixex + ixex_*), the clearance
    // pair was renamed to say what it measures, then the whole prefix became imex_. Driven from the
    // full era-1 key list, because the gap this test was rewritten to catch was a key the earlier
    // hand-picked version simply did not mention.
    ConfigSubstitutionContext ctxt(ForwardCompatibilitySubstitutionRule::Enable);

    DynamicPrintConfig era1;
    era1.set_deserialize("is_ixex", "1", ctxt);
    era1.set_deserialize("ixex_gantry_count", "2", ctxt);
    era1.set_deserialize("ixex_tools_per_gantry", "2", ctxt);
    era1.set_deserialize("ixex_carriage_width_x", "12.5", ctxt);
    era1.set_deserialize("ixex_carriage_width_y", "7.25", ctxt);
    era1.set_deserialize("ixex_carriage_margin", "1.5", ctxt);
    era1.set_deserialize("ixex_tool_layout", "front-right", ctxt);
    era1.set_deserialize("ixex_viz_theme", "deuteranopia", ctxt);
    era1.set_deserialize("ixex_parallel_mode", "copy", ctxt);
    era1.set_deserialize("ixex_mode_names", "\"Duplicate\";\"Mirror\"", ctxt);
    era1.set_deserialize("ixex_mode_active_tools", "\"0:P,1:C\";\"0:P,1:M\"", ctxt);
    era1.set_deserialize("ixex_mode_gcodes", "\"M118 copy\";\"M118 mirror\"", ctxt);

    // The gate first: every other value is inert without it, and a populated but disabled config is
    // worse than an empty one because it looks configured.
    REQUIRE(era1.option("is_imex") != nullptr);
    CHECK(era1.opt_bool("is_imex"));

    CHECK(era1.opt_int("imex_gantry_count") == 2);
    CHECK(era1.opt_int("imex_tools_per_gantry") == 2);
    CHECK(era1.opt_float("imex_nozzle_clearance_x") == Catch::Approx(12.5));
    CHECK(era1.opt_float("imex_nozzle_clearance_y") == Catch::Approx(7.25));
    CHECK(era1.opt_float("imex_carriage_margin") == Catch::Approx(1.5));
    CHECK(era1.opt_string("imex_parallel_mode") == "copy");

    // Both enums changed type from coString, and a forward-compatible substitution would hand back
    // a default rather than fail, so assert the value and not merely that the option exists.
    CHECK(era1.opt_enum<ImexToolLayout>("imex_tool_layout") == ImexToolLayout::FrontRight);
    CHECK(era1.opt_enum<ImexVizTheme>("imex_viz_theme") == ImexVizTheme::Deuteranopia);

    // The three lists carry escaped, semicolon-separated values - the likeliest place for a silent
    // change - so check both elements survive in order.
    CHECK(era1.opt_string("imex_mode_names", 0u) == "Duplicate");
    CHECK(era1.opt_string("imex_mode_names", 1u) == "Mirror");
    CHECK(era1.opt_string("imex_mode_active_tools", 0u) == "0:P,1:C");
    CHECK(era1.opt_string("imex_mode_gcodes", 1u) == "M118 mirror");

    // Era 2: renamed clearance keys, still under the old prefix.
    DynamicPrintConfig era2;
    era2.set_deserialize("ixex_nozzle_clearance_x", "3.5", ctxt);
    CHECK(era2.opt_float("imex_nozzle_clearance_x") == Catch::Approx(3.5));

    // Era 3 (current) is untouched by the branch.
    DynamicPrintConfig era3;
    era3.set_deserialize("imex_nozzle_clearance_x", "9.0", ctxt);
    CHECK(era3.opt_float("imex_nozzle_clearance_x") == Catch::Approx(9.0));

    // The two keys with no modern counterpart are dropped and reported, not mapped onto a key that
    // does not exist.
    ConfigSubstitutionContext obsolete_ctxt(ForwardCompatibilitySubstitutionRule::Enable);
    DynamicPrintConfig        obsolete;
    obsolete.set_deserialize("ixex_primary_col", "1", obsolete_ctxt);
    obsolete.set_deserialize("ixex_primary_row", "0", obsolete_ctxt);
    CHECK(obsolete.option("imex_primary_col") == nullptr);
    CHECK(obsolete.option("imex_primary_row") == nullptr);
    CHECK(obsolete_ctxt.unrecogized_keys.size() == 2);
}

TEST_CASE("Static print configs compare, order and hash by their option values", "[Config]")
{
    // PrintObjectConfig comes from PRINT_CONFIG_CLASS_DEFINE; PrintConfig combines MachineEnvelopeConfig
    // and GCodeConfig through PRINT_CONFIG_CLASS_DERIVED_DEFINE. Both generate hash(), operator==,
    // operator< and the option registration from the same option list. The hash inequalities use fixed
    // inputs, so they are deterministic; they check that hash() covers the changed option.
    SECTION("default-constructed configs are equal and find their options by key")
    {
        PrintObjectConfig a, b;
        REQUIRE(a == b);
        REQUIRE(a.hash() == b.hash());
        REQUIRE_FALSE(a < b);
        REQUIRE_FALSE(b < a);
        REQUIRE(a.optptr("layer_height") == &a.layer_height);
        REQUIRE(a.optptr("brim_object_gap") == &a.brim_object_gap);
    }

    SECTION("one differing option makes the configs unequal and orders them")
    {
        PrintObjectConfig a, b;
        b.layer_height.value = a.layer_height.value + 0.05;
        REQUIRE(a != b);
        REQUIRE(a.hash() != b.hash());
        REQUIRE(a < b);
        REQUIRE_FALSE(b < a);
    }

    SECTION("ordering is decided by the first option in declaration order that differs")
    {
        PrintObjectConfig a, b;
        a.brim_object_gap.value = b.brim_object_gap.value + 1.0;  // declared first
        a.layer_height.value    = b.layer_height.value - 0.05;    // declared later, points the other way
        REQUIRE(b < a);
        REQUIRE_FALSE(a < b);
    }

    SECTION("a derived config sees differences in its parents and in its own options")
    {
        PrintConfig a, b;
        REQUIRE(a == b);
        REQUIRE(a.hash() == b.hash());

        b.gcode_flavor.value = b.gcode_flavor.value == gcfMarlinLegacy ? gcfKlipper : gcfMarlinLegacy;  // GCodeConfig parent
        REQUIRE(a != b);
        REQUIRE(a.hash() != b.hash());

        PrintConfig c, d;
        d.skirt_distance.value = c.skirt_distance.value + 1.0;  // PrintConfig's own list
        REQUIRE(c != d);
        REQUIRE(c.hash() != d.hash());
        REQUIRE(c.optptr("skirt_distance") == &c.skirt_distance);
        REQUIRE(c.optptr("gcode_flavor") == &c.gcode_flavor);
    }
}

namespace {

// Keys whose values differ between two full configs, compared as text so enum names count too.
std::vector<std::string> differing_keys(const FullPrintConfig &a, const FullPrintConfig &b)
{
    std::vector<std::string> keys;
    for (const std::string &key : a.keys())
        if (a.opt_serialize(key) != b.opt_serialize(key))
            keys.push_back(key);
    return keys;
}

// Applies source to one full config member by member and to another key by key, as apply() did before
// static configs could apply themselves.
template<class Source> void check_member_apply_matches_key_apply(const Source &source)
{
    FullPrintConfig by_member;
    FullPrintConfig by_key;
    by_member.apply(source);
    by_key.apply_only(source, source.keys());
    CHECK(differing_keys(by_member, by_key).empty());
    CHECK_FALSE(differing_keys(by_member, FullPrintConfig()).empty());
}

} // namespace

TEST_CASE("A static config applies itself onto a config of its type as a lookup by name would", "[Config]")
{
    SECTION("region config")
    {
        PrintRegionConfig region;
        region.sparse_infill_pattern.value = ipGyroid;
        region.outer_wall_speed.values     = {37.};
        region.sparse_infill_density.value = 35.;
        FullPrintConfig full;
        REQUIRE(region.apply_to(full));
        check_member_apply_matches_key_apply(region);
    }
    SECTION("object config")
    {
        PrintObjectConfig object;
        object.seam_position.value  = spRear;
        object.wall_generator.value = PerimeterGeneratorType::Arachne;
        object.support_speed.values = {33.};
        object.enable_support.value = true;
        FullPrintConfig full;
        REQUIRE(object.apply_to(full));
        check_member_apply_matches_key_apply(object);
    }
    SECTION("G-code config, whose enum lists carry their names through a keys map")
    {
        GCodeConfig gcode;
        gcode.z_hop_types.values       = {int(zhtSpiral)};
        gcode.retraction_length.values = {1.5};
        FullPrintConfig full;
        REQUIRE(gcode.apply_to(full));
        check_member_apply_matches_key_apply(gcode);
    }
}

TEST_CASE("A static config applied onto a config of another type falls back to a lookup by name", "[Config]")
{
    PrintRegionConfig region;
    region.sparse_infill_pattern.value = ipGyroid;
    DynamicPrintConfig dynamic;
    REQUIRE_FALSE(region.apply_to(dynamic));
    dynamic.apply(region);
    CHECK(dynamic.opt_serialize("sparse_infill_pattern") == "gyroid");
}

TEST_CASE("Default options of enum lists get their definition's keys map", "[Config]")
{
    size_t enum_lists = 0;
    for (const auto &[key, def] : print_config_def.options) {
        if (def.type != coEnums || !def.default_value)
            continue;
        INFO(key);
        const std::unique_ptr<ConfigOption> opt(def.create_default_option());
        CHECK(*opt == *def.default_value);
        const auto *nullable_enums = dynamic_cast<const ConfigOptionEnumsGenericNullable *>(opt.get());
        const auto *enums          = dynamic_cast<const ConfigOptionEnumsGeneric *>(opt.get());
        REQUIRE((nullable_enums != nullptr) != (enums != nullptr));
        CHECK((nullable_enums != nullptr ? nullable_enums->keys_map : enums->keys_map) == def.enum_keys_map);
        ++enum_lists;
    }
    CHECK(enum_lists > 0);
}

TEST_CASE("Custom G-code placeholder lists are keyed by option keys", "[Config]")
{
    const auto &placeholders = custom_gcode_specific_placeholders();
    REQUIRE_FALSE(placeholders.empty());
    for (const auto &[gcode_key, keys] : placeholders) {
        INFO(gcode_key);
        CHECK(print_config_def.has(gcode_key));
    }

    // Multiline text options that aren't custom G-code; add any new one that isn't G-code here.
    const std::set<std::string> not_gcode = { "notes", "filament_notes", "printer_notes", "post_process",
                                              "adaptive_pressure_advance_model", "small_area_infill_flow_compensation_model" };
    size_t gcode_options = 0;
    for (const auto &[key, def] : print_config_def.options) {
        if (!def.multiline || not_gcode.count(key) > 0)
            continue;
        INFO(key);
        CHECK(placeholders.count(key) == 1);
        ++gcode_options;
    }
    CHECK(gcode_options == placeholders.size());
}

TEST_CASE("A disabled filament override survives the merge with a parent that sets it", "[Config][Variant]")
{
    std::set<std::string>      no_keys;
    Slic3r::DynamicPrintConfig parent;
    parent.set_deserialize_strict("filament_retract_before_wipe", "100%");
    parent.set_deserialize_strict("filament_ironing_flow", "15%");
    Slic3r::DynamicPrintConfig child;
    child.set_deserialize_strict("filament_retract_before_wipe", "nil");
    child.set_deserialize_strict("filament_ironing_flow", "nil");
    parent.update_diff_values_to_child_config(child, "", "filament_extruder_variant",
                                              Slic3r::filament_options_with_variant, no_keys);
    CHECK(parent.opt_serialize("filament_retract_before_wipe") == "nil");
    CHECK(parent.opt_serialize("filament_ironing_flow") == "nil");
}

SCENARIO("A two-variant child's disabled override column is matched to the parent's variant by name", "[Config][Variant]")
{
    std::set<std::string> no_keys;
    GIVEN("A two-variant filament parent") {
        Slic3r::DynamicPrintConfig parent;
        parent.set_deserialize_strict("filament_extruder_variant", "Direct Drive Standard;Direct Drive High Flow");
        parent.set_deserialize_strict("filament_retract_before_wipe", "100%,100%");
        parent.set_deserialize_strict("filament_flow_ratio", "1,1");
        WHEN("the child disables the override on one variant and leaves a plain option nil on it") {
            Slic3r::DynamicPrintConfig child;
            child.set_deserialize_strict("filament_extruder_variant", "Direct Drive Standard;Direct Drive High Flow");
            child.set_deserialize_strict("filament_retract_before_wipe", "nil,100%");
            child.set_deserialize_strict("filament_flow_ratio", "nil,1.1");
            parent.update_diff_values_to_child_config(child, "", "filament_extruder_variant",
                                                      Slic3r::filament_options_with_variant, no_keys);
            THEN("the override column is disabled while the plain option's nil column inherits") {
                CHECK(parent.opt_serialize("filament_retract_before_wipe") == "nil,100%");
                CHECK(parent.opt_serialize("filament_flow_ratio") == "1,1.1");
            }
        }
        WHEN("the child lists the same variants in the other order") {
            Slic3r::DynamicPrintConfig child;
            child.set_deserialize_strict("filament_extruder_variant", "Direct Drive High Flow;Direct Drive Standard");
            child.set_deserialize_strict("filament_retract_before_wipe", "70%,nil");
            child.set_deserialize_strict("filament_flow_ratio", "1.1,nil");
            parent.update_diff_values_to_child_config(child, "", "filament_extruder_variant",
                                                      Slic3r::filament_options_with_variant, no_keys);
            THEN("columns are matched by variant name, the disabled one included") {
                CHECK(parent.opt_serialize("filament_retract_before_wipe") == "nil,70%");
                CHECK(parent.opt_serialize("filament_flow_ratio") == "1,1.1");
            }
        }
        WHEN("the child was saved with a single variant") {
            Slic3r::DynamicPrintConfig child;
            child.set_deserialize_strict("filament_extruder_variant", "Direct Drive Standard");
            child.set_deserialize_strict("filament_retract_before_wipe", "nil");
            parent.update_diff_values_to_child_config(child, "", "filament_extruder_variant",
                                                      Slic3r::filament_options_with_variant, no_keys);
            THEN("its one value applies to every variant of that extruder, as slicing does") {
                CHECK(parent.opt_serialize("filament_retract_before_wipe") == "nil,nil");
            }
        }
    }
}

TEST_CASE("Every listed filament override is nullable", "[Config]")
{
    std::set<std::string> overrides(Slic3r::filament_extruder_override_keys.begin(), Slic3r::filament_extruder_override_keys.end());
    overrides.insert({ "filament_retract_length_nc", "filament_ironing_flow", "filament_ironing_spacing", "filament_ironing_inset", "filament_ironing_speed" });
    for (const auto &[key, def] : Slic3r::print_config_def.options) {
        INFO(key);
        CHECK(Slic3r::is_filament_extruder_override_key(key) == (overrides.count(key) == 1));
        if (overrides.count(key) == 1)
            CHECK(def.nullable);
    }
}

TEST_CASE("Entries of a list applied by index onto an empty list are copied", "[Config][Regression]")
{
    const std::vector<std::string> ids = GENERATE(std::vector<std::string>{"GFA00"}, std::vector<std::string>{"GFA00", "GFA01"});
    DynamicPrintConfig edited;
    edited.set_key_value("filament_ids", new ConfigOptionStrings(ids));
    std::vector<std::string> keys;
    for (size_t i = 0; i < ids.size(); ++i)
        keys.push_back("filament_ids#" + std::to_string(i));

    DynamicPrintConfig saved;
    saved.set_key_value("filament_ids", new ConfigOptionStrings());
    saved.apply_only(edited, keys);
    CHECK(saved.option<ConfigOptionStrings>("filament_ids")->values == ids);
}

TEST_CASE("An empty list applied by index replaces the target list", "[Config][Regression]")
{
    DynamicPrintConfig saved;
    saved.set_key_value("filament_ids", new ConfigOptionStrings());
    DynamicPrintConfig edited;
    const bool target_has_entries = GENERATE(false, true);
    CAPTURE(target_has_entries);
    if (target_has_entries)
        edited.set_key_value("filament_ids", new ConfigOptionStrings({"GFA00"}));

    edited.apply_only(saved, {"filament_ids#0"});
    CHECK(edited.option<ConfigOptionStrings>("filament_ids")->values.empty());
}

namespace {

const Pointfs shared_area_bed = { { 0., 0. }, { 350., 0. }, { 350., 350. }, { 0., 350. } };

// A full-depth strip of the 350 mm bed from x = `left` to x = `right`.
Pointfs bed_strip(double left, double right) { return { { left, 0. }, { right, 0. }, { right, 350. }, { left, 350. } }; }

DynamicPrintConfig shared_area_config(const std::vector<Pointfs> &extruder_areas)
{
    DynamicPrintConfig config;
    config.set_key_value("printable_area", new ConfigOptionPoints(shared_area_bed));
    config.set_key_value("extruder_printable_area", new ConfigOptionPointsGroups(extruder_areas));
    return config;
}

} // namespace

TEST_CASE("Overlapping extruder printable areas share their intersection", "[Config][BedShape]")
{
    const std::vector<Pointfs> areas  = { bed_strip(0., 200.), bed_strip(150., 350.) };
    const DynamicPrintConfig   config = shared_area_config(areas);

    const BoundingBox shared(get_shared_poly(areas, shared_area_bed).points);
    CHECK(shared.min == Point(scaled(150.), 0));
    CHECK(shared.max == Point(scaled(200.), scaled(350.)));
    // Objects are placed on that area.
    CHECK(get_bed_shape(config, true) == get_shared_poly(areas, shared_area_bed).points);
}

TEST_CASE("Extruder printable areas that do not overlap share no area", "[Config][BedShape]")
{
    const std::vector<Pointfs> areas = GENERATE(
        std::vector<Pointfs>{ bed_strip(0., 175.), bed_strip(175., 350.) },                       // touching
        std::vector<Pointfs>{ bed_strip(0., 100.), bed_strip(250., 350.) },                       // apart
        std::vector<Pointfs>{ bed_strip(0., 200.), bed_strip(150., 350.), bed_strip(300., 350.) } // only the third is apart
    );
    CHECK(get_shared_poly(areas, shared_area_bed).points.empty());
}

TEST_CASE("An extruder printable area that is not a shape does not limit the shared area", "[Config][BedShape]")
{
    const Points whole_bed = get_bed_shape(shared_area_config({}), false);
    REQUIRE(whole_bed.size() == shared_area_bed.size());

    SECTION("no areas at all")
    {
        CHECK(get_shared_poly({}, shared_area_bed).points == whole_bed);
    }
    SECTION("a lone area with too few points")
    {
        const size_t points = GENERATE(size_t(0), size_t(1), size_t(2));
        const Pointfs area(points, Vec2d(10., 10.));
        CHECK(get_shared_poly({ area }, shared_area_bed).points == whole_bed);
    }
    SECTION("such an area next to a real one leaves the real one")
    {
        const bool    malformed_first = GENERATE(false, true);
        const Pointfs left            = bed_strip(0., 200.);
        const std::vector<Pointfs> areas = malformed_first ? std::vector<Pointfs>{ Pointfs{}, left } : std::vector<Pointfs>{ left, Pointfs{} };
        const BoundingBox shared(get_shared_poly(areas, shared_area_bed).points);
        CHECK(shared.min == Point(0, 0));
        CHECK(shared.max == Point(scaled(200.), scaled(350.)));
    }
}

TEST_CASE("Objects are placed on the whole bed when the extruders share no area", "[Config][BedShape]")
{
    const DynamicPrintConfig config = shared_area_config({ bed_strip(0., 175.), bed_strip(175., 350.) });
    const Points whole_bed = get_bed_shape(config, false);
    REQUIRE(whole_bed.size() == shared_area_bed.size());

    CHECK(get_bed_shape(config, true) == whole_bed);

    PrintConfig print_config;
    print_config.apply(config, true);
    CHECK(get_bed_shape(print_config, true) == whole_bed);
}

TEST_CASE("The print speed table keeps a bed outline when the extruders share no area", "[Config][BedShape]")
{
    // The outline is the placement bed less the exclusion areas, and its first piece is read.
    DynamicPrintConfig config = shared_area_config({ bed_strip(0., 175.), bed_strip(175., 350.) });
    config.set_key_value("bed_exclude_area", new ConfigOptionPoints({ { 0., 0. }, { 20., 0. }, { 20., 20. }, { 0., 20. } }));
    PrintConfig print_config;
    print_config.apply(config, true);

    Model::setPrintSpeedTable(config, print_config);
    const BoundingBox outline(Model::getBedPolygon().points);
    CHECK(outline.min == Point(0, 0));
    CHECK(outline.max == Point(scaled(350.), scaled(350.)));
}

static ConfigOptionInts make_pem(std::vector<int> v) {
    ConfigOptionInts o;
    o.values = std::move(v);
    return o;
}

TEST_CASE("effective_physical_extruder_map - authored map wins", "[Config][PhysicalExtruderMap]") {
    // An AFC manifold on a 7-extruder machine: logical 0-3 all feed physical 0. Not derivable,
    // so it must be honoured verbatim.
    auto explicit_pem = make_pem({0, 0, 0, 0, 1, 2, 3});
    auto out = effective_physical_extruder_map(&explicit_pem, 7);
    REQUIRE(out.values == std::vector<int>{0, 0, 0, 0, 1, 2, 3});
}

TEST_CASE("effective_physical_extruder_map - a permutation is honoured", "[Config][PhysicalExtruderMap]") {
    // Shipping BBL dual-nozzle profiles author {1,0}: a slicer/firmware numbering swap, not a
    // sharing map. Deriving over it would silently renumber both extruders.
    auto explicit_pem = make_pem({1, 0});
    auto out = effective_physical_extruder_map(&explicit_pem, 2);
    REQUIRE(out.values == std::vector<int>{1, 0});
}

TEST_CASE("effective_physical_extruder_map - unauthored derives the identity", "[Config][PhysicalExtruderMap]") {
    // The PrintConfig default is a single element, which is not an authored map on a 2-extruder
    // machine. Identity is what upstream itself falls back to.
    auto default_pem = make_pem({0});
    auto out = effective_physical_extruder_map(&default_pem, 2);
    REQUIRE(out.values == std::vector<int>{0, 1});
}

TEST_CASE("effective_physical_extruder_map - result is always one entry per extruder", "[Config][PhysicalExtruderMap]") {
    // The defining property: consumers index this map by logical extruder and size their own
    // arrays from nozzle_diameter, so a shorter map is an out-of-bounds read in several of them.
    for (int n : { 1, 2, 4, 7 }) {
        DYNAMIC_SECTION("nozzle count " << n) {
            REQUIRE((int) effective_physical_extruder_map(nullptr, n).values.size() == n);
            auto stale = make_pem({0});   // wrong length: must not be mistaken for authored
            REQUIRE((int) effective_physical_extruder_map(&stale, n).values.size() == n);
        }
    }
}

TEST_CASE("effective_physical_extruder_map - degenerate nozzle count still yields a usable map", "[Config][PhysicalExtruderMap]") {
    // Never hand back an empty map: several consumers index it as a raw vector.
    REQUIRE(effective_physical_extruder_map(nullptr, 0).values == std::vector<int>{0});
}

TEST_CASE("The automatic modes start a filament on an extruder its filament_printable allows", "[Config]")
{
    PrintConfig config;
    config.nozzle_diameter.values = {0.4, 0.6};
    config.filament_map.values    = {2, 1};
    // Filament 1 may print only on the first extruder, filament 2 only on the second.
    config.filament_printable.values = {1, 2};

    SECTION("an automatic mode moves each filament to the extruder it allows") {
        config.filament_map_mode.value = fmmAutoForFlush;
        CHECK(starting_filament_map(config) == std::vector<int>{1, 2});
        CHECK_THAT(nozzle_diameter_for_filament(config, 1, true), Catch::Matchers::WithinAbs(0.4, 1e-9));
        CHECK_THAT(nozzle_diameter_for_filament(config, 2, true), Catch::Matchers::WithinAbs(0.6, 1e-9));
    }
    SECTION("Manual keeps the map") {
        config.filament_map_mode.value = fmmManual;
        CHECK(starting_filament_map(config) == std::vector<int>{2, 1});
        CHECK_THAT(nozzle_diameter_for_filament(config, 1, true), Catch::Matchers::WithinAbs(0.6, 1e-9));
    }
}

TEST_CASE("A filament moved off a barred extruder starts on one with its nozzle diameter when there is one", "[Config]")
{
    PrintConfig config;
    config.filament_map_mode.value = fmmAutoForFlush;
    config.filament_map.values     = {1};

    SECTION("an allowed extruder with the same diameter") {
        config.nozzle_diameter.values = {0.6, 0.4, 0.6, 0.6};
        // Extruders 2 to 4.
        config.filament_printable.values = {0b1110};
        CHECK(starting_extruder_for_filament(config, 1) == 3);
    }
    SECTION("none with the same diameter") {
        config.nozzle_diameter.values = {0.6, 0.4};
        // Extruder 2.
        config.filament_printable.values = {0b10};
        CHECK(starting_extruder_for_filament(config, 1) == 2);
    }
}

TEST_CASE("resize_flush_volumes_matrix keeps the pairs and nozzles the old layout had", "[Config][FlushMatrix]")
{
    DynamicPrintConfig config;
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = { 0, 11, 12, 0 };
    config.option<ConfigOptionFloats>("flush_multiplier", true)->values     = { 1 };
    config.option<ConfigOptionFloats>("flush_volumes_vector", true)->values = { 100, 200, 300, 400 };
    const auto matrix = [&config] { return config.option<ConfigOptionFloats>("flush_volumes_matrix")->values; };

    SECTION("a matrix of the right size is left alone") {
        resize_flush_volumes_matrix(config, 2, 1);
        CHECK(matrix() == std::vector<double>{ 0, 11, 12, 0 });
    }
    SECTION("a matrix of the right size laid out for another nozzle count is rebuilt") {
        // One filament on four nozzles is also four values.
        config.option<ConfigOptionFloats>("flush_multiplier")->values = { 1, 1, 1, 1 };
        resize_flush_volumes_matrix(config, 2, 1);
        CHECK(matrix() == std::vector<double>{ 0, 100 + 400, 300 + 200, 0 });
        CHECK(config.option<ConfigOptionFloats>("flush_multiplier")->values == std::vector<double>{ 1 });
    }
    SECTION("a third filament keeps the first two and sums the new pairs from the vector") {
        resize_flush_volumes_matrix(config, 3, 1);
        // Row i, column j: flush from i to j is vector[2 i] + vector[2 j + 1]; the new filament copies the first.
        CHECK(matrix() == std::vector<double>{ 0, 11, 100 + 200, 12, 0, 300 + 200, 100 + 200, 100 + 400, 0 });
        CHECK(config.option<ConfigOptionFloats>("flush_volumes_vector")->values == std::vector<double>{ 100, 200, 300, 400, 100, 200 });
    }
    SECTION("a second nozzle gets its own block, seeded from the vector") {
        resize_flush_volumes_matrix(config, 2, 2);
        CHECK(matrix() == std::vector<double>{ 0, 11, 12, 0, 0, 100 + 400, 300 + 200, 0 });
        CHECK(config.option<ConfigOptionFloats>("flush_multiplier")->values == std::vector<double>{ 1, 1 });
    }
    SECTION("deleting the first filament keeps the pairs of the second") {
        config.option<ConfigOptionFloats>("flush_volumes_matrix")->values = { 0, 11, 12, 0 };
        resize_flush_volumes_matrix(config, 1, 1, 0);
        CHECK(matrix() == std::vector<double>{ 0 });
        config.option<ConfigOptionFloats>("flush_volumes_matrix")->values = { 0, 11, 13, 12, 0, 23, 31, 32, 0 };
        config.option<ConfigOptionFloats>("flush_volumes_vector")->values = { 1, 2, 3, 4, 5, 6 };
        resize_flush_volumes_matrix(config, 2, 1, 1);
        CHECK(matrix() == std::vector<double>{ 0, 13, 31, 0 });
    }
    SECTION("a matrix that is not one block per multiplier entry is read as one block for the first nozzle") {
        // Sixteen cells for four filaments, with two multiplier entries: not two 2 x 2 blocks.
        std::vector<double> four(16);
        for (size_t i = 0; i < four.size(); ++i)
            four[i] = i % 5 == 0 ? 0. : 100. + static_cast<double>(i);
        config.option<ConfigOptionFloats>("flush_volumes_matrix")->values = four;
        config.option<ConfigOptionFloats>("flush_multiplier")->values     = { 0.3, 0.3 };

        resize_flush_volumes_matrix(config, 4, 2);

        const std::vector<double> resized = matrix();
        REQUIRE(resized.size() == 32);
        CHECK(std::vector<double>(resized.begin(), resized.begin() + 16) == four);
        CHECK(config.option<ConfigOptionFloats>("flush_multiplier")->values == std::vector<double>{ 0.3, 0.3 });
    }
    SECTION("a vector with a value missing its pair ends at two values per filament") {
        const size_t filaments = GENERATE(size_t(2), size_t(3));
        config.option<ConfigOptionFloats>("flush_volumes_matrix")->values = { 0 };
        config.option<ConfigOptionFloats>("flush_volumes_vector")->values = { 100, 200, 300, 400, 500 };
        resize_flush_volumes_matrix(config, filaments, 1);
        CHECK(config.option<ConfigOptionFloats>("flush_volumes_vector")->values.size() == 2 * filaments);
        CHECK(matrix()[1] == 100 + 400);
    }
    SECTION("a matrix written for more filaments than the project has is cut to the pairs it keeps") {
        config.option<ConfigOptionFloats>("flush_volumes_matrix")->values = { 0, 123, 999, 456, 0, 999, 999, 999, 0 };
        resize_flush_volumes_matrix(config, 2, 1);
        CHECK(matrix() == std::vector<double>{ 0, 123, 456, 0 });
    }
}

TEST_CASE("Filaments are decoupled from tools on a toolchanger", "[Config]") {
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.4}));
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(false));
    REQUIRE(decouples_filaments_from_tools(config));

    SECTION("a single tool") {
        config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));
        CHECK_FALSE(decouples_filaments_from_tools(config));
    }
    SECTION("single extruder multi material") {
        config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(true));
        CHECK_FALSE(decouples_filaments_from_tools(config));
    }
    SECTION("a Bambu printer") {
        config.set_key_value("printer_model", new ConfigOptionString("Bambu Lab H2D"));
        CHECK_FALSE(decouples_filaments_from_tools(config));
    }
    SECTION("lanes that pick the tools") {
        config.set_key_value("lane_feeds", new ConfigOptionString("1,1,2"));
        CHECK_FALSE(decouples_filaments_from_tools(config));
    }
    SECTION("a filament map that assigns the tools") {
        CHECK_FALSE(decouples_filaments_from_tools(config, /*filament_map_assigns_tools=*/true));
    }
}

TEST_CASE("The settings say whether a toolchanger takes a filament mapping", "[Config]") {
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.4, 0.4, 0.4}));
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(false));
    REQUIRE_FALSE(takes_filament_mapping(config));

    SECTION("the Snapmaker protocol") {
        config.set_deserialize_strict({{"filament_mapping_protocol", "snapmaker"}});
        CHECK(takes_filament_mapping(config));
        CHECK_FALSE(decouples_filaments_from_tools(config));
        CHECK(filament_namespace_size(config, 4) == 32);
        CHECK(filament_capacity(config, 4) == 4);
        config.set_key_value("device_tool_count", new ConfigOptionInt(28));
        CHECK(filament_namespace_size(config, 4) == 28);
        config.set_key_value("device_changer", new ConfigOptionString("afc"));
        CHECK(filament_capacity(config, 4) == 28);
    }
    SECTION("the WonderMaker protocol, whose firmware only permutes its tools") {
        config.set_deserialize_strict({{"filament_mapping_protocol", "wondermaker"}});
        CHECK_FALSE(takes_filament_mapping(config));
        CHECK(decouples_filaments_from_tools(config));
        CHECK(filament_namespace_size(config, 4) == 4);
    }
    SECTION("a reported changer") {
        config.set_key_value("device_changer", new ConfigOptionString("happy_hare"));
        CHECK(takes_filament_mapping(config));
        // Its wiring is the plan.
        config.set_key_value("lane_feeds", new ConfigOptionString("1,1,2,3,4"));
        CHECK_FALSE(takes_filament_mapping(config));
    }
    SECTION("a changer that feeds one hotend") {
        config.set_key_value("device_changer", new ConfigOptionString("afc"));
        config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(true));
        CHECK_FALSE(takes_filament_mapping(config));
    }
}

TEST_CASE("A sync caches the reported changer and tool count beside the vendor protocol", "[Config]") {
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"filament_mapping_protocol", "wondermaker"}});
    CHECK(seed_printer_from_report(config, "afc", 32));
    CHECK(filament_mapping_protocol_of(config) == FilamentMappingProtocol::fmpWonderMaker);
    CHECK(reported_changer_of(config) == "afc");
    CHECK(config.opt_int("device_tool_count") == 32);
    CHECK_FALSE(seed_printer_from_report(config, "afc", 32));
    // A count of 0 was not read; no changer means the printer has none any more.
    CHECK(seed_printer_from_report(config, "", 0));
    CHECK(reported_changer_of(config).empty());
    CHECK(config.opt_int("device_tool_count") == 32);
}

TEST_CASE("A printer has viewable filaments with one per nozzle or a reported changer", "[Config]") {
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(false));
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));
    CHECK_FALSE(printer_has_viewable_filaments(config, ""));     // plain single-nozzle printer
    CHECK(printer_has_viewable_filaments(config, "afc"));
    CHECK(printer_has_viewable_filaments(config, "happy_hare"));

    // A multi-head toolchanger such as the Snapmaker U1 qualifies on its own nozzles.
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.4, 0.4, 0.4}));
    CHECK(printer_has_viewable_filaments(config, ""));

    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(true));
    CHECK_FALSE(printer_has_viewable_filaments(config, ""));     // nozzles share one hotend
    CHECK(printer_has_viewable_filaments(config, "afc"));
}
