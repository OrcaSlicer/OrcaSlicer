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

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>

#include <wx/timer.h>

#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"

#include <nlohmann/json.hpp>

using json = nlohmann::json;
using namespace Slic3r;

namespace {

// The rack hotend at a rack address, or nullptr.
const DevNozzle* rack_nozzle_at(const DevNozzleSystem& system, int addr_id)
{
    for (const auto& [id, nozzle] : system.GetRackNozzles())
        if (nozzle.GetAddrId() == addr_id)
            return &nozzle;
    return nullptr;
}

} // namespace

// A Bambu Lab H3C report with the 0.2 mm hotend pulled out of dock 9 (rack address 8), trimmed to the
// fields the parser reads. Every holder bit in "hc" is set, while "exist" has bits 16 to 23 only, so the
// hotend with id 24 is gone from a holder that is still connected.
TEST_CASE("A hotend pulled from its dock is the only tool reported lost", "[DevNozzleSystem][H3C]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json device = json::parse(R"({
        "holder": { "info": 1, "info2": 16355, "pos": 2, "stat": 0 },
        "nozzle": {
            "exist": 1099528339456, "hc": 511,
            "info": [
                {"addr_id": 0, "id": 16, "diameter": 0.4, "type": "HS01", "stat": 160},
                {"addr_id": 1, "id": 17, "diameter": 0.6, "type": "HH01", "stat": 160},
                {"addr_id": 2, "id": 18, "diameter": 0.4, "type": "HS01", "stat": 160},
                {"addr_id": 3, "id": 19, "diameter": 0.6, "type": "HH01", "stat": 0},
                {"addr_id": 4, "id": 20, "diameter": 0.4, "type": "HS01", "stat": 160},
                {"addr_id": 5, "id": 21, "diameter": 0.4, "type": "HS01", "stat": 160},
                {"addr_id": 6, "id": 22, "diameter": 0.4, "type": "HS01", "stat": 161},
                {"addr_id": 7, "id": 23, "diameter": 0.4, "type": "HT01", "stat": 1},
                {"addr_id": 8, "id": 24, "diameter": 0.2, "type": "HS01", "stat": 1}
            ]
        }
    })");
    DevNozzleSystemParser::ParseV2_0(device, obj.GetNozzleSystem());

    const DevNozzleSystem& system = *obj.GetNozzleSystem();
    REQUIRE(system.GetNozzleRack()->IsDirectConnectedRack());
    for (int addr_id = 0; addr_id < 9; ++addr_id) {
        const DevNozzle* nozzle = rack_nozzle_at(system, addr_id);
        INFO("rack address " << addr_id);
        REQUIRE(nozzle != nullptr);
        CHECK(nozzle->IsToolLostInHolder() == (addr_id == 8));
        CHECK(nozzle->IsHotend());
    }
}

TEST_CASE("The reported tool type names a hotend, a cutter or a pen", "[DevNozzleSystem][H3C]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    // Bambu Studio's rule: "H..." is a hotend, "C..." a cutter unless its second letter is 'E' for a pen.
    const json device = json::parse(R"({
        "holder": { "info2": 2, "stat": 0 },
        "nozzle": {
            "hc": 15,
            "info": [
                {"addr_id": 0, "id": 16, "diameter": 0.4, "type": "HS01"},
                {"addr_id": 1, "id": 17, "diameter": 0.4, "type": "CK01"},
                {"addr_id": 2, "id": 18, "diameter": 0.4, "type": "CE01"},
                {"addr_id": 3, "id": 19, "diameter": 0.4, "type": "XX01"}
            ]
        }
    })");
    DevNozzleSystemParser::ParseV2_0(device, obj.GetNozzleSystem());

    const DevNozzleSystem& system = *obj.GetNozzleSystem();
    const DevNozzle::ToolKind expected[] = {DevNozzle::ToolKind::Hotend, DevNozzle::ToolKind::Cutter, DevNozzle::ToolKind::Pen,
                                            DevNozzle::ToolKind::Unknown};
    for (int addr_id = 0; addr_id < 4; ++addr_id) {
        const DevNozzle* nozzle = rack_nozzle_at(system, addr_id);
        INFO("rack address " << addr_id);
        REQUIRE(nozzle != nullptr);
        CHECK(nozzle->GetToolKind() == expected[addr_id]);
    }
}

TEST_CASE("Docking calibration is read per rack position from holder info2", "[DevNozzleSystem][H3C]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    // info2: bit 1 is the direct-connected rack type, bits 5 + n mark position n calibrated. 162 = bits 1, 5 and 7:
    // positions 0 and 2 calibrated, position 1 not.
    DevNozzleSystemParser::ParseV2_0(json::parse(R"({ "holder": { "info2": 162, "stat": 0 } })"), obj.GetNozzleSystem());

    const auto rack = obj.GetNozzleSystem()->GetNozzleRack();
    REQUIRE(rack->IsDirectConnectedRack());
    CHECK(rack->IsHotendDockingCalibrated(0));
    CHECK_FALSE(rack->IsHotendDockingCalibrated(1));
    CHECK(rack->IsHotendDockingCalibrated(2));
    CHECK_FALSE(rack->IsHotendDockingCalibrated(-1));
}

// The AMS 3H's "info" is as an H3C sends it: type 6, extruder 0. Hotend 2 has nothing loaded, so its
// "snow" names an external spool and only the slot number ties AMS slot 2 to it.
TEST_CASE("Each AMS 3H slot and external spool finds the hotend it feeds", "[DevNozzleSystem][H3C]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json device = json::parse(R"({
        "holder": { "info": 1, "info2": 16355, "pos": 2, "stat": 0 },
        "nozzle": {
            "exist": 196608, "hc": 511,
            "info": [
                {"addr_id": 0, "id": 16, "diameter": 0.4, "type": "HS01", "stat": 160, "snow": 8192, "bind_ams": []},
                {"addr_id": 1, "id": 17, "diameter": 0.6, "type": "HH01", "stat": 0, "snow": 65279}
            ]
        }
    })");
    const json print = json::parse(R"({
        "ams": {
            "ams_exist_bits": "100000000",
            "tray_exist_bits": "0",
            "ams": [ {"id": "32", "info": "240002006", "tray": [ {"id": "0"}, {"id": "1"} ]} ]
        }
    })");
    DevNozzleSystemParser::ParseV2_0(device, obj.GetNozzleSystem());
    DevFilaSystemParser::ParseV1_0(print, &obj, obj.GetFilaSystem().get(), false);
    // one external spool per rack position; the rack's size comes from their count
    obj.vt_slot = {obj.parse_vt_tray(json{{"id", "255"}}), obj.parse_vt_tray(json{{"id", "254"}})};

    const DevNozzleSystem& system = *obj.GetNozzleSystem();
    REQUIRE(system.GetNozzleRack()->IsDirectConnectedRack());
    REQUIRE(obj.GetFilaSystem()->GetAmsById("32") != nullptr);

    CHECK(system.GetAddrIdByBindSlot({32, 0}) == 0);
    CHECK(system.GetAddrIdByBindSlot({32, 1}) == 1);
    CHECK_FALSE(system.GetAddrIdByBindSlot({32, 5}).has_value()); // no hotend 6 on this rack
    CHECK(system.GetAddrIdByBindSlot({254, 0}) == 1);             // external spool of hotend 2
}
