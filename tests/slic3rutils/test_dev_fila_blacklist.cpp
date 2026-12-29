// Same include order as test_dev_nozzle_system.cpp: Windows.h first on Windows, and wx/timer.h before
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
#include <catch2/generators/catch_generators.hpp>

#include <optional>
#include <string>
#include <vector>

#include <wx/timer.h>

#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevFilaBlackList.h"
#include "slic3r/GUI/DeviceCore/DevFilaSwitch.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"

#include <nlohmann/json.hpp>

using json = nlohmann::json;
using namespace Slic3r;

namespace {

// The X2D's physical_extruder_map: config index 0 is the direct drive main extruder (physical id 1), index 1
// the Bowden auxiliary one (physical id 0).
const std::vector<int> x2d_map = {1, 0};
constexpr int main_idx = 0;
constexpr int aux_idx  = 1;

// AMS 0 with the given info bits: "10001E03" sits behind the Filament Track Switch, "1003" feeds physical
// extruder 0 and "1103" physical extruder 1.
void load_ams(MachineObject& obj, const std::string& info, bool with_switch)
{
    if (with_switch)
        obj.GetFilaSwitch()->ParseFilaSwitchInfo(json{{"aux", "20000000"}});
    json print = json::parse(R"({ "ams": { "ams_exist_bits": "1", "tray_exist_bits": "0", "ams": [ {"id": "0", "tray": []} ] } })");
    print["ams"]["ams"][0]["info"] = info;
    DevFilaSystemParser::ParseV1_0(print, &obj, obj.GetFilaSystem().get(), false);
}

int idx_to_check(const MachineObject& obj, std::optional<int> sliced_extruder, int printable, int compatibility)
{
    DevFilaBlacklist::CheckFilamentInfo info;
    info.ams_id      = 0;
    info.slot_id     = 0;
    info.extruder_id = sliced_extruder;
    FilamentBaseInfo filament;
    filament.filament_printable = printable;
    filament.set_filament_extruder_compatibility(compatibility);
    return DevFilaBlacklist::get_extruder_idx_to_check(info, obj, x2d_map, filament);
}

} // namespace

TEST_CASE("A filament behind the track switch is checked against the extruder it is sliced for", "[DevFilaBlacklist][X2D]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    load_ams(obj, "10001E03", true);
    REQUIRE(obj.GetFilaSystem()->GetAmsById("0")->GetBindedExtruderSet().size() == 2);

    // 24: warning on the auxiliary extruder only, as for ABS.
    CHECK(idx_to_check(obj, DEPUTY_EXTRUDER_ID, 3, 24) == main_idx);
    CHECK(idx_to_check(obj, MAIN_EXTRUDER_ID, 3, 24) == aux_idx);
}

TEST_CASE("A slot behind the track switch is checked against the extruder that suits its filament best", "[DevFilaBlacklist][X2D]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    load_ams(obj, "10001E03", true);

    CHECK(idx_to_check(obj, std::nullopt, 3, 24) == main_idx);         // auxiliary: warning
    CHECK(idx_to_check(obj, std::nullopt, 1, 8) == main_idx);          // auxiliary: not printable
    CHECK(idx_to_check(obj, std::nullopt, 3, 3) == aux_idx);           // main: warning
    CHECK(idx_to_check(obj, std::nullopt, 3, 3 << 3 | 1) == aux_idx);  // main: error, auxiliary: warning
}

TEST_CASE("Without a track switch a slot is checked against the extruder its AMS feeds", "[DevFilaBlacklist][X2D]")
{
    const auto [ams_info, expected] = GENERATE(table<std::string, int>({{"1003", aux_idx}, {"1103", main_idx}}));
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    load_ams(obj, ams_info, false);

    CHECK(idx_to_check(obj, std::nullopt, 3, 24) == expected);
}
