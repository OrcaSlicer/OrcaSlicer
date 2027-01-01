#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/Widgets/MultiNozzleSync.hpp"

#include <map>
#include <vector>

using namespace Slic3r;

namespace {

using Stats = std::vector<std::map<NozzleVolumeType, int>>;

// Sets the printer's nozzle settings and the project's flow types, seeds the stats, and reads them back.
Stats seeded_stats(PresetBundle &bundle, const char *diameters, const char *max_counts, const char *defaults, const char *flow_types)
{
    DynamicPrintConfig &printer = bundle.printers.get_edited_preset().config;
    printer.set_deserialize_strict("nozzle_diameter", diameters);
    printer.set_deserialize_strict("extruder_max_nozzle_count", max_counts);
    printer.set_deserialize_strict("default_nozzle_volume_type", defaults);
    bundle.project_config.set_deserialize_strict("nozzle_volume_type", flow_types);

    GUI::seedExtruderNozzleStats(&bundle);
    return get_extruder_nozzle_stats(printer.option<ConfigOptionStrings>("extruder_nozzle_stats")->values);
}

} // namespace

TEST_CASE("The seed gives a Hybrid tool with mixed profile defaults its per-type counts", "[MultiNozzleSync]")
{
    PresetBundle bundle;
    const Stats  stats = seeded_stats(bundle, "0.4", "9", "Standard,Standard,Standard,Standard,Standard,Standard,Standard,TPU285,Standard", "Hybrid");

    REQUIRE(stats.size() == 1);
    CHECK(stats[0] == std::map<NozzleVolumeType, int>{{nvtStandard, 8}, {nvtTPU285, 1}});
}

TEST_CASE("The seed keeps all-Standard for a Hybrid tool with uniform defaults", "[MultiNozzleSync]")
{
    PresetBundle bundle;
    const Stats  stats = seeded_stats(bundle, "0.4,0.4", "1,6", "Standard,Standard", "Standard,Hybrid");

    REQUIRE(stats.size() == 2);
    CHECK(stats[0] == std::map<NozzleVolumeType, int>{{nvtStandard, 1}});
    CHECK(stats[1] == std::map<NozzleVolumeType, int>{{nvtStandard, 6}});
}

TEST_CASE("The seed gives a non-Hybrid tool its own type", "[MultiNozzleSync]")
{
    PresetBundle bundle;
    const Stats  stats = seeded_stats(bundle, "0.4", "9", "Standard,Standard,Standard,Standard,Standard,Standard,Standard,TPU285,Standard", "High Flow");

    REQUIRE(stats.size() == 1);
    CHECK(stats[0] == std::map<NozzleVolumeType, int>{{nvtHighFlow, 9}});
}

TEST_CASE("A flow type pick moves nozzle counts that were restored after a printer sync", "[MultiNozzleSync]")
{
    PresetBundle        bundle;
    DynamicPrintConfig &printer = bundle.printers.get_edited_preset().config;
    seeded_stats(bundle, "0.4,0.4", "1,6", "Standard,Standard", "Standard,High Flow");
    bundle.remember_nozzle_counts();
    printer.erase("extruder_nozzle_stats");
    GUI::setNozzleStatsFromMachine(true);

    GUI::seedExtruderNozzleStats(&bundle);
    GUI::onNozzleVolumeTypeSwitch(&bundle, 1, nvtStandard);

    const Stats stats = get_extruder_nozzle_stats(printer.option<ConfigOptionStrings>("extruder_nozzle_stats")->values);
    REQUIRE(stats.size() == 2);
    CHECK(stats[1] == std::map<NozzleVolumeType, int>{{nvtStandard, 6}});
}
