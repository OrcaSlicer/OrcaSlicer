#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/FilamentCompaction.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include <cstddef>
#include <string>
#include <vector>
#include "libslic3r/Config.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

namespace {

// One object per 1-based filament. Only instances marked Inside count toward the plate.
Model model_using(const std::vector<int>& filaments_1based)
{
    Model model;
    for (int filament : filaments_1based) {
        ModelObject* object = model.add_object();
        object->add_volume(make_cube(10, 10, 10), ModelVolumeType::MODEL_PART, false);
        object->config.set("extruder", filament);
        ModelInstance* instance = object->add_instance();
        instance->print_volume_state = ModelInstancePVS_Inside;
    }
    return model;
}

// Every feature that could add a filament is off.
DynamicPrintConfig plain_config(size_t filament_count)
{
    DynamicPrintConfig config;
    config.set_key_value("enable_support", new ConfigOptionBool(false));
    config.set_key_value("raft_layers", new ConfigOptionInt(0));
    config.set_key_value("enable_prime_tower", new ConfigOptionBool(false));
    config.set_key_value("filament_colour", new ConfigOptionStrings(std::vector<std::string>(filament_count, "#FFFFFF")));
    config.set_key_value("filament_diameter", new ConfigOptionFloats(std::vector<double>(filament_count, 1.75)));
    return config;
}

FilamentCompaction compaction_of(const Model& model, const DynamicPrintConfig& config_in, size_t tool_count,
                                 const std::vector<int>& demoted = {})
{
    DynamicPrintConfig full = DynamicPrintConfig::full_print_config();
    full.apply(config_in);
    const ModelFilaments filaments = Print::collect_model_filaments(model, full, FeatureGate::Printed, /*with_wipe_tower=*/true);
    return build_filament_compaction(filaments, demoted, config_in, tool_count);
}

// plain_config with project filament `mix_1based` a mix of `components` ("1,3": 1-based).
DynamicPrintConfig mixed_config(size_t filament_count, int mix_1based, const std::string& components)
{
    DynamicPrintConfig config = plain_config(filament_count);
    std::vector<unsigned char> is_mixed(filament_count, 0);
    std::vector<std::string>   comps(filament_count, "");
    is_mixed[mix_1based - 1] = 1;
    comps[mix_1based - 1]    = components;
    config.set_key_value("filament_is_mixed", new ConfigOptionBools(is_mixed));
    config.set_key_value("filament_mixed_components", new ConfigOptionStrings(comps));
    return config;
}

} // namespace

TEST_CASE("An object on another plate contributes no filament", "[FilamentCompaction]")
{
    Model model = model_using({3, 7});
    model.objects[1]->instances[0]->print_volume_state = ModelInstancePVS_Fully_Outside;
    CHECK(compaction_of(model, plain_config(8), 32).used_slots == std::vector<int>{2});
}

TEST_CASE("A plate is renumbered only when its highest filament is past the last tool", "[FilamentCompaction]")
{
    const auto [tools, slot_of_tool] = GENERATE(table<size_t, std::vector<int>>({
        // 4 keeps tool 4 and 7 takes the free tool 1; tools 2 and 3 hold the unused filaments 2 and 3.
        { 4, { 6, 1, 2, 3 } },
        { 7, {} },
        { 32, {} },
    }));
    const FilamentCompaction compaction = compaction_of(model_using({4, 7}), plain_config(8), tools);
    CHECK(compaction.slot_of_tool == slot_of_tool);
    CHECK(compaction.used_slots == std::vector<int>{3, 6});
}

TEST_CASE("A renumbered plate keeps each filament on its own tool while that tool is free", "[FilamentCompaction]")
{
    const auto [used, demoted, slot_of_tool] = GENERATE(table<std::vector<int>, std::vector<int>, std::vector<int>>({
        // Filament 2 stays on tool 2; filament 5 takes the lowest free tool.
        { { 2, 5 }, {}, { 4, 1 } },
        { { 1, 2, 3, 5 }, {}, { 0, 1, 2, 4 } },
        { { 2, 4, 6, 8 }, {}, { 5, 1, 7, 3 } },
        { { 5, 6, 7, 8 }, {}, { 4, 5, 6, 7 } },
        // More filaments than tools, each on its own number: nothing to renumber.
        { { 1, 2, 3, 4, 5 }, {}, {} },
        // Filament 4 did not print last time, so it gives up its tool.
        { { 1, 2, 3, 4, 5 }, { 3 }, { 0, 1, 2, 4, 3 } },
        // Filament 2 did not print, so 5 goes first; 2 then takes the next free tool, its own.
        { { 2, 3, 5 }, { 1 }, { 4, 1, 2 } },
    }));
    CHECK(compaction_of(model_using(used), plain_config(8), 4, demoted).slot_of_tool == slot_of_tool);
}

TEST_CASE("A less sure filament never pushes a surer one past the tools", "[FilamentCompaction]")
{
    // Support with filament 2 is the least sure to print, so it goes past the tools although tool 2 is its own.
    DynamicPrintConfig config = plain_config(8);
    config.set_key_value("enable_support", new ConfigOptionBool(true));
    config.set_key_value("support_filament", new ConfigOptionInt(2));
    config.set_key_value("support_interface_filament", new ConfigOptionInt(2));
    CHECK(compaction_of(model_using({1, 3, 4, 5}), config, 4).slot_of_tool == std::vector<int>{0, 4, 2, 3, 1});
}

TEST_CASE("A g-code tool number maps back to the project filament it prints", "[FilamentCompaction]")
{
    const FilamentCompaction compaction = compaction_of(model_using({4, 7}), plain_config(8), 4);
    CHECK(compaction.tool_of_slot(6) == 0);
    CHECK(compaction.tool_of_slot(3) == 3);
    CHECK(compaction.tool_of_slot(0) == -1);
    CHECK(compaction.project_slot_of_tool(0) == 6);
    CHECK(compaction.project_slot_of_tool(3) == 3);
    // A tool holding an unused filament reports that filament.
    CHECK(compaction.project_slot_of_tool(1) == 1);
    // Tools outside the compaction, and every tool without one, pass through.
    CHECK(compaction.project_slot_of_tool(5) == 5);
    CHECK(compaction.project_slot_of_tool(-1) == -1);
    CHECK(FilamentCompaction().project_slot_of_tool(5) == 5);
    CHECK(FilamentCompaction().tool_of_slot(5) == 5);
}

TEST_CASE("Compaction renumbers the model's filament references", "[FilamentCompaction]")
{
    Model model = model_using({4, 7});
    model.objects[0]->volumes[0]->config.set("extruder", 4);
    model.objects[0]->config.set("support_filament", 6); // support is off, so filament 6 never prints
    model.objects[1]->config.set("support_filament", 7);

    // Filament 4 keeps tool 4; filament 7 takes the free tool 1.
    const FilamentCompaction compaction = compaction_of(model, plain_config(8), 4);
    apply_filament_compaction(model, model, compaction);

    CHECK(model.objects[0]->config.option("extruder")->getInt() == 4);
    CHECK(model.objects[0]->volumes[0]->config.option("extruder")->getInt() == 4);
    CHECK(model.objects[1]->config.option("extruder")->getInt() == 1);
    CHECK(model.objects[1]->config.option("support_filament")->getInt() == 1);
    // An unused filament becomes inherit; "6" would name a tool the printer doesn't have.
    CHECK(model.objects[0]->config.option("support_filament")->getInt() == 0);
}

TEST_CASE("Compaction gathers per-filament config in dense order", "[FilamentCompaction]")
{
    DynamicPrintConfig config = mixed_config(6, 5, "1,3");
    config.set_key_value("nozzle_temperature", new ConfigOptionInts({200, 210, 220, 230, 240, 250}));
    config.set_key_value("support_filament", new ConfigOptionInt(3));
    config.set_key_value("outer_wall_filament_id", new ConfigOptionInt(5));
    // Two heads, one 6x6 block each; entry = 100 * head + 10 * from + to.
    std::vector<double> flush;
    for (int head = 0; head < 2; ++head)
        for (int from = 0; from < 6; ++from)
            for (int to = 0; to < 6; ++to)
                flush.push_back(100 * head + 10 * from + to);
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats(flush));

    FilamentCompaction compaction;
    compaction.slot_of_tool = {0, 2, 4};
    apply_filament_compaction(config, compaction);

    CHECK(config.option<ConfigOptionInts>("nozzle_temperature")->values == std::vector<int>{200, 220, 240});
    CHECK(config.option<ConfigOptionInt>("support_filament")->value == 2);
    CHECK(config.option<ConfigOptionInt>("outer_wall_filament_id")->value == 3);
    CHECK(config.option<ConfigOptionFloats>("flush_volumes_matrix")->values ==
          std::vector<double>{0, 2, 4, 20, 22, 24, 40, 42, 44, 100, 102, 104, 120, 122, 124, 140, 142, 144});
    CHECK(config.option<ConfigOptionBools>("filament_is_mixed")->values == std::vector<unsigned char>{0, 0, 1});
    CHECK(config.option<ConfigOptionStrings>("filament_mixed_components")->values == std::vector<std::string>{"", "", "1,2"});
}

TEST_CASE("A used mix is numbered after its components", "[FilamentCompaction]")
{
    // The printer sees only the components, so the mix's own number never needs a tool.
    const auto [tools, slot_of_tool] = GENERATE(table<size_t, std::vector<int>>({
        { 2, { 0, 2, 4 } },
        { 4, {} },
    }));
    const FilamentCompaction compaction = compaction_of(model_using({5}), mixed_config(6, 5, "1,3"), tools);
    CHECK(compaction.used_slots == std::vector<int>{0, 2});
    CHECK(compaction.slot_of_tool == slot_of_tool);
}

TEST_CASE("A painted mix is renumbered in the copy's painted-filament list", "[FilamentCompaction]")
{
    Model         model  = model_using({1});
    ModelVolume*  volume = model.objects[0]->volumes[0];
    TriangleSelector selector(volume->mesh());
    selector.set_facet(0, EnforcerBlockerType::Extruder8);
    volume->mmu_segmentation_facets.set_data(selector.serialize());
    // Prime the get_extruders cache, which the copy inherits.
    REQUIRE(volume->get_extruders() == std::vector<int>{8, 1});

    // Three tools: 1 keeps tool 1, 4 and 5 take tools 2 and 3, and the mix follows the physical tools.
    const FilamentCompaction compaction = compaction_of(model, mixed_config(8, 8, "4,5"), 3);
    REQUIRE(compaction.slot_of_tool == std::vector<int>{0, 3, 4, 7});

    Model copy = model;
    apply_filament_compaction(copy, model, compaction);
    CHECK(copy.objects[0]->volumes[0]->get_extruders() == std::vector<int>{4, 1});
}
