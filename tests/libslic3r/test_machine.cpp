#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/FilamentAssignment.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <string>
#include <vector>

using namespace Slic3r;

TEST_CASE("A machine built from the Bambu flag reports that family", "[Machine]")
{
    CHECK(Machine::from_bambu_flag(true).is_bambu());
    CHECK(Machine::from_bambu_flag(true).family == MachineFamily::Bambu);
    CHECK_FALSE(Machine::from_bambu_flag(false).is_bambu());
    CHECK(Machine::from_bambu_flag(false).family == MachineFamily::Generic);
    CHECK(Machine{}.family == MachineFamily::Generic);
    CHECK(Machine::from_bambu_flag(true) == Machine::from_bambu_flag(true));
    CHECK(Machine::from_bambu_flag(true) != Machine{});
}

TEST_CASE("A machine's traits follow its family for now", "[Machine]")
{
    const Machine bambu   = Machine::from_bambu_flag(true);
    const Machine generic = Machine::from_bambu_flag(false);
    CHECK(bambu.groups_filaments_onto_nozzles());
    CHECK_FALSE(generic.groups_filaments_onto_nozzles());
    CHECK(bambu.selects_hotend_by_nozzle_group());
    CHECK_FALSE(generic.selects_hotend_by_nozzle_group());
    CHECK(bambu.always_runs_timelapse_gcode());
    CHECK_FALSE(generic.always_runs_timelapse_gcode());
    CHECK(bambu.has_first_layer_scanner());
    CHECK_FALSE(generic.has_first_layer_scanner());
    CHECK(bambu.has_spaghetti_detector());
    CHECK_FALSE(generic.has_spaghetti_detector());
    CHECK(bambu.always_has_multiple_bed_types());
    CHECK_FALSE(generic.always_has_multiple_bed_types());
    CHECK(bambu.has_left_and_right_nozzles());
    CHECK_FALSE(generic.has_left_and_right_nozzles());
    CHECK(bambu.always_uses_type1_wipe_tower());
    CHECK_FALSE(generic.always_uses_type1_wipe_tower());
    CHECK(bambu.always_labels_objects());
    CHECK_FALSE(generic.always_labels_objects());
    CHECK(bambu.starts_first_filament_after_machine_start());
    CHECK_FALSE(generic.starts_first_filament_after_machine_start());
}

TEST_CASE("A config is a Bambu machine when its printer model starts with Bambu Lab", "[Machine]")
{
    const auto with_model = [](const std::string &model) {
        DynamicConfig config;
        config.set_key_value("printer_model", new ConfigOptionString(model));
        return Machine::resolve(config);
    };
    CHECK(with_model("Bambu Lab X1 Carbon").is_bambu());
    CHECK(with_model("Bambu Lab my custom printer").is_bambu());
    CHECK_FALSE(with_model("MK4").is_bambu());
    CHECK_FALSE(with_model("").is_bambu());
    CHECK_FALSE(with_model("bambu lab X1 Carbon").is_bambu());
    CHECK_FALSE(Machine::resolve(DynamicConfig{}).is_bambu());
}

TEST_CASE("A printer's machine_family decides its family before its model does", "[Machine]")
{
    const auto resolve = [](const std::string &family, const std::string &model) {
        DynamicPrintConfig config;
        config.set_deserialize_strict({{"machine_family", family}, {"printer_model", model}});
        return Machine::resolve(config);
    };
    CHECK(resolve("bambu", "My printer").is_bambu());
    CHECK_FALSE(resolve("generic", "Bambu Lab X1 Carbon").is_bambu());
    CHECK(resolve("auto", "Bambu Lab X1 Carbon").is_bambu());
    CHECK_FALSE(resolve("auto", "MK4").is_bambu());
    CHECK(DynamicPrintConfig::full_print_config().opt_enum<MachineFamilySetting>("machine_family") == MachineFamilySetting::Auto);
}

TEST_CASE("A printer has several bed types by its family or by support_multi_bed_types", "[Machine]")
{
    DynamicPrintConfig config;
    config.set_deserialize_strict("support_multi_bed_types", "0");
    CHECK(Machine::from_bambu_flag(true).has_multiple_bed_types(config));
    CHECK_FALSE(Machine{}.has_multiple_bed_types(config));
    config.set_deserialize_strict("support_multi_bed_types", "1");
    CHECK(Machine{}.has_multiple_bed_types(config));
    CHECK_FALSE(Machine{}.has_multiple_bed_types(DynamicPrintConfig{}));
}

TEST_CASE("A filament prints with the nozzle its machine assigns it", "[Machine]")
{
    struct Row
    {
        bool             bambu;
        std::vector<int> filament_map;
        int              nozzles;
        int              filament_id;
        double           diameter;
    };
    // Nozzle 1 is 0.4 and nozzle 2 is 0.6, so a wrong nozzle shows as a wrong diameter.
    const Row row = GENERATE(values<Row>({
        {false, {1, 2}, 2, 1, 0.4},
        {false, {1, 2}, 2, 2, 0.6},
        {false, {2, 1}, 2, 1, 0.4},
        {false, {2, 1}, 2, 2, 0.6},
        {true,  {2, 1}, 2, 1, 0.6},
        {true,  {2, 1}, 2, 2, 0.4},
        {true,  {2, 1}, 2, 0, 0.4},
        {true,  {2, 1}, 2, 3, 0.4},
        {false, {1, 2}, 2, 3, 0.4},
    }));
    CAPTURE(row.bambu, row.filament_map, row.nozzles, row.filament_id);

    PrintConfig print_config;
    print_config.nozzle_diameter.values = row.nozzles == 2 ? std::vector<double>{0.4, 0.6} : std::vector<double>{0.4};
    print_config.filament_map.values    = row.filament_map;

    // A Bambu machine groups filaments onto nozzles by the filament map; a generic one does not.
    const FilamentAssignment assignment = Machine::from_bambu_flag(row.bambu).filament_assignment();
    CHECK(assignment.groups_onto_nozzles() == row.bambu);
    CHECK_THAT(assignment.nozzle_diameter_for_filament(print_config, row.filament_id), Catch::Matchers::WithinAbs(row.diameter, 1e-9));
}
