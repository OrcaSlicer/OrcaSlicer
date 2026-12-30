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

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <wx/timer.h>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevFilaBlackList.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevMapping.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/Utils/BBLPrinterAgent.hpp"

#include <nlohmann/json.hpp>

using json = nlohmann::json;
using namespace Slic3r;

namespace {

std::vector<DevAmsTray> ext_spools_with_ids(MachineObject& obj, const std::vector<std::string>& ids)
{
    std::vector<DevAmsTray> spools;
    for (const auto& id : ids)
        spools.push_back(obj.parse_vt_tray(json{{"id", id}}));
    return spools;
}

FilamentInfo mapped_to(int id, const std::string& ams_id, const std::string& slot_id)
{
    FilamentInfo fila;
    fila.id      = id;
    fila.tray_id = 0;
    fila.ams_id  = ams_id;
    fila.slot_id = slot_id;
    return fila;
}

// A Bambu Lab H3C as it reported itself on Dec 27, 2026, trimmed to the fields the parsers read: nine hotends,
// the AMS 3H (id 32) with nine slots, and an external spool per hotend (247 to 255). `snow` is each hotend's
// current feed: AMS 32 slots 0 and 2 to 6 for hotends 1 and 3 to 7, nothing for hotends 2 and 9, and spool 248
// (the bypass of dock 8) for the 2.85 mm TPU hotend at rack address 7. The printer also reports TPU on spools
// 247 and 249, which feed no hotend; Bambu Studio shows only 248 as Ext.
void load_h3c_report(MachineObject& obj, int hotend_8_snow = 63488)
{
    const std::vector<int> snow = {8192, 65279, 8194, 8195, 8196, 8197, 8198, hotend_8_snow, 63487};
    json device = json::parse(R"({
        "holder": { "info": 1, "info2": 16355, "pos": 2, "stat": 0 },
        "nozzle": { "exist": 33488896, "hc": 511, "info": [] }
    })");
    for (int addr = 0; addr < 9; ++addr) {
        device["nozzle"]["info"].push_back(json{{"addr_id", addr},
                                                {"id", 16 + addr},
                                                {"diameter", 0.4},
                                                {"type", addr == 7 ? "HT01" : "HS01"},
                                                {"stat", (addr == 1 || addr == 8) ? 0 : 160},
                                                {"snow", snow[addr]}});
    }
    device["nozzle"]["info"][0]["bind_ams"] = json::array();

    json print = json::parse(R"({ "ams": { "ams_exist_bits": "0", "tray_exist_bits": "0", "ams": [ {"id": "32", "info": "240002006", "tray": []} ] } })");
    for (int slot = 0; slot < 9; ++slot)
        print["ams"]["ams"][0]["tray"].push_back(json{{"id", std::to_string(slot)}});

    device["extruder"] = {
        {"state", 1},
        {"info", json::array({json{
            {"id", 0}, {"temp", 0}, {"info", 0}, {"hnow", 0},
            {"snow", 65535}, {"star", 65535}, {"spre", 65535}
        }})}
    };
    print.update({{"command", "push_status"}, {"msg", 0},
                  {"sequence_id", "1"}, {"device", device}});
    print["vir_slot"] = json::array();
    for (int id = 255; id >= 247; --id) {
        json tray{{"id", std::to_string(id)}};
        if (id >= 247 && id <= 249) {
            tray["tray_type"] = "TPU";
            tray["tray_info_idx"] = id == 248 ? "OFdcTYDD" : "OFgbpcy9";
            tray["tray_color"] = "112233FF";
        }
        print["vir_slot"].push_back(tray);
    }

    BBLPrinterAgent agent;
    obj.printer_agent_id = agent.get_agent_info().id;
    const auto result = agent.ingest_opcp(
        obj.get_dev_id(), "lan", json{{"print", print}}.dump());
    REQUIRE(result.status == 0);
    REQUIRE(result.accepted);
    REQUIRE_FALSE(result.envelopes.empty());
    for (const auto& envelope : result.envelopes)
        REQUIRE(obj.parse_json("lan", envelope) == 0);
}

} // namespace

TEST_CASE("Only the external spool a rack hotend is fed from is offered for mapping", "[DevFilaSystem][H3C]")
{
    AppConfig config;
    DeviceManager manager(nullptr, false, &config);
    MachineObject obj(&manager, nullptr, "test", "test_dev", "127.0.0.1");
    load_h3c_report(obj);

    const DevNozzleSystem& system = *obj.GetNozzleSystem();
    REQUIRE(system.GetNozzleRack()->IsDirectConnectedRack());
    REQUIRE(obj.GetFilaSystem()->GetAmsById("32") != nullptr);

    const auto ids = obj.GetFilaSystem()->GetMappableExtSpoolIds();
    REQUIRE(ids.has_value());
    CHECK(*ids == std::vector<std::string>{"248"}); // not the TPU the printer also reports on 247 and 249

    // the feeds behind that: dock 8 from its bypass, dock 9 (nothing loaded) from AMS slot 9, dock 1 from AMS slot 1
    const auto hotend = [&system](int addr) { return system.GetNozzleByAddrId(addr); };
    REQUIRE(hotend(7).has_value());
    CHECK(system.GetBindAmsSlot(*hotend(7)) == DevAmsSlotId{248, 0});
    REQUIRE(hotend(8).has_value());
    CHECK(system.GetBindAmsSlot(*hotend(8)) == DevAmsSlotId{32, 8});
    REQUIRE(hotend(0).has_value());
    CHECK(system.GetBindAmsSlot(*hotend(0)) == DevAmsSlotId{32, 0});

    // the bypass spool can be mapped like any tray: the Send dialog sends it as ams_id 248, slot 0
    REQUIRE(obj.is_vt_slot_id("248"));
    CHECK(obj.get_tray("248", "0").setting_id == "OFdcTYDD");
    CHECK(system.GetAddrIdByBindSlot({248, 0}) == 7);
}

TEST_CASE("A rack printer whose hotends are all fed from the AMS offers no external spool", "[DevFilaSystem][H3C]")
{
    AppConfig config;
    DeviceManager manager(nullptr, false, &config);
    MachineObject obj(&manager, nullptr, "test", "test_dev", "127.0.0.1");
    load_h3c_report(obj, 0x2007); // hotend 8 fed from AMS 32 slot 7 instead of its bypass

    const auto ids = obj.GetFilaSystem()->GetMappableExtSpoolIds();
    REQUIRE(ids.has_value()); // still a printer with an external spool per hotend: no single main spool either
    CHECK(ids->empty());
}

TEST_CASE("A printer with only main and deputy external spools keeps its single external slots", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    obj.vt_slot.clear();
    CHECK_FALSE(obj.GetFilaSystem()->GetMappableExtSpoolIds().has_value());
    obj.vt_slot = ext_spools_with_ids(obj, {"255"});
    CHECK_FALSE(obj.GetFilaSystem()->GetMappableExtSpoolIds().has_value());
    obj.vt_slot = ext_spools_with_ids(obj, {"255", "254"});
    CHECK_FALSE(obj.GetFilaSystem()->GetMappableExtSpoolIds().has_value());
    obj.vt_slot = ext_spools_with_ids(obj, {"", "not a number", "254"});
    CHECK_FALSE(obj.GetFilaSystem()->GetMappableExtSpoolIds().has_value());
}

TEST_CASE("Without a direct-connected rack, every reported external spool is offered, highest id first, each once", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    obj.vt_slot = ext_spools_with_ids(obj, {"248", "255", "248", "bad"});
    const auto ids = obj.GetFilaSystem()->GetMappableExtSpoolIds();
    REQUIRE(ids.has_value());
    CHECK(*ids == std::vector<std::string>{"255", "248"});
}

// What the Send dialog checks once a filament is mapped to the bypass spool of dock 8 (ams_id 248, slot 0).
TEST_CASE("A filament mapped to a rack hotend's external spool passes the Send dialog's checks as external", "[DevFilaSystem][H3C]")
{
    AppConfig config;
    DeviceManager manager(nullptr, false, &config);
    MachineObject obj(&manager, nullptr, "test", "test_dev", "127.0.0.1");
    load_h3c_report(obj);
    const DevNozzleSystem& system = *obj.GetNozzleSystem();

    // the filament blacklist's "slot" rules ("TPU is not supported by AMS" is slot "ams") see it as external,
    // as Bambu Studio's DevFilaSystem::IsVirtualTrayId does; the AMS slots stay AMS
    CHECK(obj.is_vt_slot_id("248"));
    CHECK(obj.is_vt_slot_id("255"));
    CHECK_FALSE(obj.is_vt_slot_id("32"));
    CHECK_FALSE(obj.is_vt_slot_id("99"));
    CHECK(devPrinterUtil::IsVirtualSlot(255)); // main spool, without a printer
    CHECK_FALSE(devPrinterUtil::IsVirtualSlot(248));

    // the mapping counts as valid and keeps its tray, as Studio's _is_mapping_slot_on_machine
    FilamentInfo bypass;
    bypass.id      = 5;
    bypass.tray_id = 248;
    bypass.ams_id  = "248";
    bypass.slot_id = "0";
    std::vector<FilamentInfo> mapping{bypass};
    CHECK(DevMappingUtil::is_valid_mapping_result(&obj, mapping));
    CHECK(mapping[0].tray_id == 248);

    FilamentInfo unknown = bypass;
    unknown.tray_id = 99;
    unknown.ams_id  = "99";
    std::vector<FilamentInfo> bad_mapping{unknown};
    CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, bad_mapping));

    // the slot-to-hotend check: spool 248 feeds rack position 7, which holds a 0.4 mm hotend
    CHECK(system.GetRackPositionByBindSlot({248, 0}) == 7);
    REQUIRE(system.GetNozzleByAddrId(7).has_value());
    const NozzleFlowType flow = system.GetNozzleByAddrId(7)->GetNozzleFlowType();
    CHECK(flow == NozzleFlowType::T_FLOW);
    CHECK(DevNozzle::ToNozzleVolumeType(flow) == NozzleVolumeType::nvtTPU285);
    CHECK(DevNozzle::ToNozzleFlowType(NozzleVolumeType::nvtTPU285) == flow);
    CHECK(DevNozzle::GetNozzleFlowTypeString(flow) == "TPU285");
    CHECK(DevNozzle::ToNozzleFlowString(flow) == "TPU285");
    CHECK(system.IsMatchingHotendAt(7, flow, 0.4f));
    CHECK_FALSE(system.IsMatchingHotendAt(7, flow, 0.6f));
    CHECK(system.GetNozzleGroups().size() == 2);
}

// Send warns when one hotend prints from both an external spool and an AMS slot. On a direct-connected rack each slot
// feeds one rack position: AMS slot n and external spool 255 - n feed hotend n + 1.
TEST_CASE("The external and AMS mix warning is per hotend on a direct-connected rack", "[DevMapping][H3C]")
{
    AppConfig config;
    DeviceManager manager(nullptr, false, &config);
    MachineObject obj(&manager, nullptr, "test", "test_dev", "127.0.0.1");
    load_h3c_report(obj);

    const FilamentInfo ext_3  = mapped_to(1, "253", "0"); // 3-Ext
    const FilamentInfo ext_1  = mapped_to(2, "255", "0"); // 1-Ext
    const FilamentInfo lane_3 = mapped_to(3, "32", "2");  // AMS slot 3

    CHECK(DevMappingUtil::has_ext_and_ams_on_one_hotend(&obj, {ext_3, lane_3}));       // both feed hotend 3
    CHECK_FALSE(DevMappingUtil::has_ext_and_ams_on_one_hotend(&obj, {ext_1, lane_3})); // hotends 1 and 3
    CHECK_FALSE(DevMappingUtil::has_ext_and_ams_on_one_hotend(&obj, {ext_1, ext_3}));
    CHECK_FALSE(DevMappingUtil::has_ext_and_ams_on_one_hotend(&obj, {lane_3}));
    CHECK_FALSE(DevMappingUtil::has_ext_and_ams_on_one_hotend(&obj, {}));
}

TEST_CASE("Without a rack, the external and AMS mix warning stays per extruder", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    obj.vt_slot = ext_spools_with_ids(obj, {"255"});

    CHECK(DevMappingUtil::has_ext_and_ams_on_one_hotend(&obj, {mapped_to(1, "255", "0"), mapped_to(2, "0", "2")}));
    CHECK_FALSE(DevMappingUtil::has_ext_and_ams_on_one_hotend(&obj, {mapped_to(1, "0", "0"), mapped_to(2, "0", "2")}));
    CHECK(DevMappingUtil::has_ext_and_ams_on_one_hotend(nullptr, {mapped_to(1, "255", "0"), mapped_to(2, "0", "2")}));
}
