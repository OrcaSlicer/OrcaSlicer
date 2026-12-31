// Same include order as test_dev_extruder_system.cpp: Windows.h first on Windows, and wx/timer.h before
// DeviceManager.hpp.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <wx/string.h>
#include <wx/timer.h>

#include "libslic3r/Config.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/calib.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/Utils/CalibUtils.hpp"

#include <nlohmann/json.hpp>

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

// An H3C with two rack hotends of the same size and flow type, the second pulled from its dock: "info" still
// lists both, and only "exist" (bit 16 + n for dock n) tells them apart.
TEST_CASE("A calibration is refused for a hotend pulled from its dock", "[CalibUtils][H3C]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    DevNozzleSystemParser::ParseV2_0(nlohmann::json::parse(R"({
        "holder": { "info": 1, "info2": 16355, "pos": 2, "stat": 0 },
        "nozzle": {
            "exist": 65536, "hc": 511,
            "info": [
                {"addr_id": 0, "id": 16, "diameter": 0.4, "type": "HS01", "stat": 160},
                {"addr_id": 1, "id": 17, "diameter": 0.4, "type": "HS01", "stat": 160}
            ]
        }
    })"), obj.GetNozzleSystem());
    REQUIRE(obj.GetNozzleSystem()->GetNozzleRack()->IsDirectConnectedRack());

    CalibInfo info;
    info.nozzle_diameter    = 0.4f;
    info.nozzle_volume_type = NozzleVolumeType::nvtStandard;
    wxString error;

    info.nozzle_pos_id = RACK_NOZZLE_POS_BASE;
    CHECK(CalibUtils::check_printable_status_before_cali(&obj, info, error));
    CHECK(error.empty());

    info.nozzle_pos_id = RACK_NOZZLE_POS_BASE + 1;
    CHECK_FALSE(CalibUtils::check_printable_status_before_cali(&obj, info, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("A rack hotend is offered the saved profiles of its size and flow type, and the one in use", "[CalibUtils][H3C]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    DevNozzleSystemParser::ParseV2_0(nlohmann::json::parse(R"({
        "holder": { "info": 1, "info2": 16355, "pos": 2, "stat": 0 },
        "nozzle": {
            "exist": 196608, "hc": 511,
            "info": [
                {"addr_id": 0, "id": 16, "diameter": 0.6, "type": "HH01", "stat": 160},
                {"addr_id": 1, "id": 17, "diameter": 0.0, "type": "N/A", "stat": 160}
            ]
        }
    })"), obj.GetNozzleSystem());
    const auto hotend = obj.GetNozzleSystem()->GetNozzleByAddrId(0);
    const auto unread = obj.GetNozzleSystem()->GetNozzleByAddrId(1);
    REQUIRE(hotend.has_value());
    REQUIRE(unread.has_value());

    const auto profile = [](int cali_idx, float diameter, NozzleVolumeType volume_type) {
        PACalibResult result;
        result.cali_idx           = cali_idx;
        result.nozzle_diameter    = diameter;
        result.nozzle_volume_type = volume_type;
        return result;
    };
    const std::vector<PACalibResult> saved = {profile(1, 0.4f, NozzleVolumeType::nvtHighFlow), profile(2, 0.6f, NozzleVolumeType::nvtHighFlow),
                                              profile(3, 0.6f, NozzleVolumeType::nvtStandard)};
    const auto offered = [&saved](const DevNozzle& nozzle, int used_cali_idx) {
        std::vector<int> indices;
        for (const PACalibResult& result : CalibUtils::get_pa_calib_results_for_hotend(saved, nozzle, used_cali_idx))
            indices.push_back(result.cali_idx);
        return indices;
    };

    CHECK(offered(*hotend, -1) == std::vector<int>{2});
    CHECK(offered(*hotend, 2) == std::vector<int>{2});
    CHECK(offered(*hotend, 3) == std::vector<int>{2, 3});
    CHECK(offered(*hotend, 9) == std::vector<int>{2});
    CHECK(offered(*unread, -1) == std::vector<int>{1, 2, 3});
}

TEST_CASE("The auto Flow Dynamics template has an object for each slot of a rack AMS", "[CalibUtils][H3C]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    auto          object_count = [&obj] {
        return Model::read_from_file(CalibUtils::get_auto_pa_template_path(obj), nullptr, nullptr,
                                     LoadStrategy::LoadModel | LoadStrategy::AddDefaultInstances).objects.size();
    };
    CHECK(CalibUtils::get_auto_pa_object_num(obj) == 4);
    CHECK(object_count() == 4);

    DevNozzleSystemParser::ParseV2_0(nlohmann::json::parse(R"({
        "holder": { "info": 1, "info2": 16355, "pos": 2, "stat": 0 },
        "nozzle": { "exist": 65536, "hc": 511, "info": [ {"addr_id": 0, "id": 16, "diameter": 0.4, "type": "HS01", "stat": 160} ] }
    })"), obj.GetNozzleSystem());
    REQUIRE(obj.GetNozzleSystem()->GetNozzleRack()->IsDirectConnectedRack());
    CHECK(CalibUtils::get_auto_pa_object_num(obj) == 34);
    CHECK(object_count() == 34);
}
