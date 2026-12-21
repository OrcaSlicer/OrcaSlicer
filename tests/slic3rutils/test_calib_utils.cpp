#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/CalibUtils.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

TEST_CASE("Auto Flow Dynamics gives each filament the ID of the object it prints", "[CalibUtils]")
{
    // Two filaments sorted by object, as calib_generic_auto_pa_cali() sorts them: filament 1 prints object 0
    // and filament 2 object 2, so each filament's ID must be the one of the preset calibrated on its object.
    Model model = Model::read_from_file(resources_dir() + "/calib/pressure_advance/auto_pa_line_single.3mf", nullptr, nullptr,
                                        LoadStrategy::LoadModel | LoadStrategy::AddDefaultInstances);
    REQUIRE(model.objects.size() >= 3);

    Preset print_preset(Preset::TYPE_PRINT, "print");
    // a print preset holds print settings only; set_for_auto_pa_model_and_config() applies it over the full config
    print_preset.config.apply_only(DynamicPrintConfig::full_print_config(), Preset::print_options(), true);
    Preset filament_on_object_0(Preset::TYPE_FILAMENT, "filament A");
    filament_on_object_0.filament_id = "GFA00";
    Preset filament_on_object_2(Preset::TYPE_FILAMENT, "filament B");
    filament_on_object_2.filament_id = "GFB00";

    std::vector<CalibInfo> calib_infos(2);
    calib_infos[0].index          = 0;
    calib_infos[0].filament_prest = &filament_on_object_0;
    calib_infos[1].index          = 2;
    calib_infos[1].filament_prest = &filament_on_object_2;
    for (CalibInfo& info : calib_infos) {
        info.print_prest        = &print_preset;
        info.extruder_id        = 0;
        info.nozzle_volume_type = NozzleVolumeType::nvtStandard;
    }

    // One entry per filament in every filament setting, as construct_full_config() builds it from two presets.
    DynamicPrintConfig full_config = DynamicPrintConfig::full_print_config();
    for (const std::string& key : Preset::filament_options())
        if (auto* opt = dynamic_cast<ConfigOptionVectorBase*>(full_config.optptr(key)); opt != nullptr && !opt->empty())
            opt->resize(calib_infos.size());
    full_config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FF0000", "#00FF00"};
    full_config.option<ConfigOptionInts>("filament_map", true)->values       = {0, 0};
    CalibUtils::set_for_auto_pa_model_and_config(calib_infos, full_config, model);

    CHECK(full_config.option<ConfigOptionStrings>("filament_ids")->values == std::vector<std::string>{"GFA00", "GFB00"});
    CHECK(model.objects[0]->config.opt_int("extruder") == 1);
    CHECK(model.objects[2]->config.opt_int("extruder") == 2);
    CHECK_FALSE(model.objects[1]->printable);
}
