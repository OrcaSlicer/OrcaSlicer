#include "slic3r/Utils/PrintRequest.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include <optional>
#include <utility>
#include <catch2/catch_all.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "catch2/catch_message.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/Utils/BBLPrintRequest.hpp"
#include "slic3r/Utils/BBLPrinterAgent.hpp"
#include "slic3r/Utils/NetworkTypes.hpp"
#include "slic3r/Utils/OrcaPrinterAgent.hpp"
#include "slic3r/Utils/OPCPCommands.hpp"
#include "bambu_reports.hpp"

using json = nlohmann::json;
using namespace Slic3r;

namespace {

// Point resources_dir() at the repo's own tree for the lifetime of a test and restore it
// afterwards, mirroring ScopedResourcesDir (which only ever makes a throwaway directory).
// PROFILES_DIR is <repo>/resources/profiles; the map lives in <repo>/resources/printers.
struct ScopedRepoResourcesDir
{
    std::string previous{resources_dir()};

    ScopedRepoResourcesDir() { set_resources_dir(boost::filesystem::path(PROFILES_DIR).parent_path().string()); }
    ~ScopedRepoResourcesDir() { set_resources_dir(previous); }

    ScopedRepoResourcesDir(const ScopedRepoResourcesDir&)            = delete;
    ScopedRepoResourcesDir& operator=(const ScopedRepoResourcesDir&) = delete;
};

std::string orca_id_of(const std::string& bambu_id)
{
    boost::nowide::ifstream file(resources_dir() + "/printers/bambu_filament_ids.json");
    json doc;
    file >> doc;
    for (const auto& [orca_id, row] : doc["filaments"].items())
        if (row["bambu_id"] == bambu_id)
            return orca_id;
    FAIL("no map row for " << bambu_id);
    return {};
}

void ingest_report(BBLPrinterAgent& bbl, const std::string& dev_id, const std::string& name)
{
    const json report = test::bambu_report(name);
    bbl.set_device_identity(dev_id, report.at("printer_type").get<std::string>());
    const auto result = bbl.ingest_opcp(dev_id, "lan", json{{"print", report.at("print")}}.dump());
    REQUIRE(result.status == 0);
    REQUIRE(result.accepted);
}

json ingest_status_projection(BBLPrinterAgent& bbl, const std::string& dev_id, json print_fields)
{
    print_fields["command"] = "push_status";
    print_fields["msg"]     = 0;
    const auto result = bbl.ingest_opcp(dev_id, "lan", json{{"print", print_fields}}.dump());
    REQUIRE(result.status == 0);
    REQUIRE(result.accepted);
    const auto projection = bbl.opcp_adapter()->projected_status(dev_id);
    REQUIRE(projection.has_value());
    return *projection;
}

json manifest_flags(const BBLPrinterAgent& bbl, const std::string& dev_id)
{
    const auto manifest = bbl.opcp_adapter()->manifest(dev_id);
    REQUIRE(manifest.has_value());
    return manifest->at("capabilities").at("flags");
}

bool flag_is_true(const json& flags, const char* key)
{
    const auto it = flags.find(key);
    return it != flags.end() && it->is_boolean() && it->get<bool>();
}

} // namespace

TEST_CASE("Bambu filament id map is one-to-one and leaves unmapped ids alone", "[BambuFilamentIds]")
{
    const ScopedRepoResourcesDir repo_resources;
    const BBLPrinterAgent bbl;
    const std::string abs = orca_id_of("GFB00");                      // Bambu ABS
    REQUIRE(abs.rfind("OF", 0) == 0);
    CHECK(bbl.from_orca_filament_id(abs) == "GFB00");
    CHECK(bbl.to_orca_filament_id("GFB00") == abs);
    CHECK(bbl.from_orca_filament_id("OFnotarow") == "OFnotarow");
    CHECK(bbl.to_orca_filament_id("GFZZ99") == "GFZZ99");             // Bambu id we do not ship
    CHECK(bbl.to_orca_filament_id("P1234567") == "P1234567");         // user root
    CHECK(bbl.from_orca_filament_id("") == "");

    // An agent whose printers already speak our ids inherits IPrinterAgent's identity default.
    const OrcaPrinterAgent other{""};
    CHECK(other.from_orca_filament_id(abs) == abs);
    CHECK(other.to_orca_filament_id("GFB00") == "GFB00");
}

TEST_CASE("Payload rewrite covers nested trays, calibration lists and mapping info", "[BambuFilamentIds]")
{
    const ScopedRepoResourcesDir repo_resources;
    const std::string abs = orca_id_of("GFB00"), pla = orca_id_of("GFA00");
    const std::string status =
        R"({"print":{"ams":{"ams":[{"tray":[{"tray_info_idx":"GFB00"},{"tray_info_idx":"GFZZ99"}]}]},)"
        R"("vt_tray":{"tray_info_idx":"GFA00"},"filaments":[{"filament_id":"GFA00","setting_id":"GFB00"}]}})";
    json inbound = json::parse(BBLPrinterAgent::to_orca_payload(status));
    CHECK(inbound["print"]["ams"]["ams"][0]["tray"][0]["tray_info_idx"] == abs);
    CHECK(inbound["print"]["ams"]["ams"][0]["tray"][1]["tray_info_idx"] == "GFZZ99");    // no row: untouched
    CHECK(inbound["print"]["vt_tray"]["tray_info_idx"] == pla);
    CHECK(inbound["print"]["filaments"][0]["filament_id"] == pla);
    CHECK(inbound["print"]["filaments"][0]["setting_id"] == "GFB00");                    // not an id key: has a map row but must stay put
    CHECK(json::parse(BBLPrinterAgent::from_orca_payload(inbound.dump())) == json::parse(status));    // round trip

    const std::string mapping = R"([{"ams":0,"filamentId":")" + abs + R"(","filamentType":"ABS"}])";
    CHECK(BBLPrinterAgent::from_orca_payload(mapping) == R"([{"ams":0,"filamentId":"GFB00","filamentType":"ABS"}])");
    CHECK(BBLPrinterAgent::from_orca_payload("not json") == "not json");
    CHECK(BBLPrinterAgent::from_orca_payload(R"({"print":{"command":"pushall"}})") == R"({"print":{"command":"pushall"}})");
}

TEST_CASE("Payload rewrite covers the nozzle rack status and the auto nozzle mapping request", "[BambuFilamentIds]")
{
    const ScopedRepoResourcesDir repo_resources;
    const std::string petg_hf = orca_id_of("GFG96");

    const std::string rack_status =
        R"({"print":{"device":{"nozzle":{"info":[{"id":16,"fila_id":"GFG96","color_m":"FFFFFFFF"},{"id":17,"fila_id":"P22f54c9"}]}}}})";
    json inbound = json::parse(BBLPrinterAgent::to_orca_payload(rack_status));
    CHECK(inbound["print"]["device"]["nozzle"]["info"][0]["fila_id"] == petg_hf);
    CHECK(inbound["print"]["device"]["nozzle"]["info"][1]["fila_id"] == "P22f54c9");    // user id: untouched

    const std::string request = R"({"print":{"command":"get_auto_nozzle_mapping","ams_mapping":[65535,65024],)"
                                R"("fila_info":[{"id":2,"cate":")" + petg_hf + R"(","color":"FFFFFFFF"}],)"
                                R"("nozzle_info":[{"pos":16,"cate":")" + petg_hf + R"(","color":"FFFFFFFF"},{"pos":1,"cate":""}]}})";
    json outbound = json::parse(BBLPrinterAgent::from_orca_payload(request));
    CHECK(outbound["print"]["fila_info"][0]["cate"] == "GFG96");
    CHECK(outbound["print"]["nozzle_info"][0]["cate"] == "GFG96");
    CHECK(outbound["print"]["nozzle_info"][1]["cate"] == "");                         // empty nozzle
    CHECK(outbound["print"]["ams_mapping"] == json::parse("[65535,65024]"));
}

TEST_CASE("Outbound AMS filament changes translate slot pairs into Bambu targets", "[BambuFilamentIds][BambuOutbound]")
{
    const auto [ams_id, slot_id, expected_ams_id, expected_target] =
        GENERATE(table<int, int, int, int>({
            {1, 2, 1, 6},
            {0, 0, 0, 0},
            {254, 0, 255, 255},
            {16, 2, 16, 16},
            {3, 255, 3, 255},
        }));
    INFO("ams_id=" << ams_id << " slot_id=" << slot_id);

    json print{{"command", "ams_change_filament"}, {"sequence_id", "41"}, {"curr_temp", 210},
               {"tar_temp", 230}, {"extruder_id", 1},  {"ams_id", ams_id},     {"slot_id", slot_id}};
    const json translated = json::parse(BBLPrinterAgent::from_orca_payload(json{{"print", print}}.dump()));
    const json& out = translated.at("print");
    CHECK(out.at("ams_id") == expected_ams_id);
    CHECK(out.at("slot_id") == slot_id);
    CHECK(out.at("target") == expected_target);
    CHECK(out.at("sequence_id") == "41");
    CHECK(out.at("curr_temp") == 210);
    CHECK(out.at("tar_temp") == 230);
    CHECK(out.at("extruder_id") == 1);
    CHECK(out.at("command") == "ams_change_filament");
}

TEST_CASE("Outbound AMS filament changes leave existing targets and incomplete pairs untouched",
          "[BambuFilamentIds][BambuOutbound]")
{
    const std::string with_target = R"({"print":{"ams_id":254,"command":"ams_change_filament","sequence_id":"1","slot_id":0,"target":77}})";
    CHECK(BBLPrinterAgent::from_orca_payload(with_target) == with_target);

    const std::string missing_slot = R"({"print":{"ams_id":1,"command":"ams_change_filament","sequence_id":"1"}})";
    CHECK(BBLPrinterAgent::from_orca_payload(missing_slot) == missing_slot);

    const std::string string_slot = R"({"print":{"ams_id":1,"command":"ams_change_filament","sequence_id":"1","slot_id":"2"}})";
    CHECK(BBLPrinterAgent::from_orca_payload(string_slot) == string_slot);

    const std::string bad_slot = R"({"print":{"ams_id":1,"command":"ams_change_filament","sequence_id":"1","slot_id":251}})";
    CHECK(BBLPrinterAgent::from_orca_payload(bad_slot) == bad_slot);

    json print{{"command", "ams_change_filament"}, {"sequence_id", "7"}, {"ams_id", 1}, {"slot_id", 2}};
    const std::string once = BBLPrinterAgent::from_orca_payload(json{{"print", print}}.dump());
    CHECK(BBLPrinterAgent::from_orca_payload(once) == once);
}

TEST_CASE("Outbound AMS filament settings derive the Bambu tray id without renaming ams_id",
          "[BambuFilamentIds][BambuOutbound]")
{
    const auto [ams_id, slot_id, expected_tray_id] = GENERATE(table<int, int, int>({
        {0, 3, 3},
        {1, 2, 2},
        {254, 0, 254},
        {255, 0, 254},
    }));
    INFO("ams_id=" << ams_id << " slot_id=" << slot_id);

    json print{{"command", "ams_filament_setting"}, {"sequence_id", "8"}, {"ams_id", ams_id},
               {"slot_id", slot_id}, {"tray_type", "PLA"}};
    const json out = json::parse(BBLPrinterAgent::from_orca_payload(json{{"print", print}}.dump())).at("print");
    CHECK(out.at("ams_id") == ams_id);
    CHECK(out.at("slot_id") == slot_id);
    CHECK(out.at("tray_id") == expected_tray_id);
    CHECK(out.at("tray_type") == "PLA");
}

TEST_CASE("Outbound AMS filament settings preserve an existing tray id and rewrite nested filament ids",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    const std::string abs = orca_id_of("GFB00");
    json print{{"command", "ams_filament_setting"}, {"sequence_id", "9"}, {"ams_id", 0}, {"slot_id", 3},
               {"tray_id", 7}, {"tray_info_idx", abs}};
    const json out = json::parse(BBLPrinterAgent::from_orca_payload(json{{"print", print}}.dump())).at("print");
    CHECK(out.at("tray_id") == 7);
    CHECK(out.at("tray_info_idx") == "GFB00");
    CHECK(out.at("ams_id") == 0);
    CHECK(out.at("slot_id") == 3);

    const std::string missing_pair = R"({"print":{"command":"ams_filament_setting","sequence_id":"9","ams_id":0}})";
    CHECK(BBLPrinterAgent::from_orca_payload(missing_pair) == missing_pair);

    const std::string bad_slot = R"({"print":{"command":"ams_filament_setting","sequence_id":"9","ams_id":1,"slot_id":251}})";
    CHECK(BBLPrinterAgent::from_orca_payload(bad_slot) == bad_slot);
}

TEST_CASE("Outbound AMS filament settings add the tray id while rewriting Orca filament ids",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    const std::string abs = orca_id_of("GFB00");
    json print{{"command", "ams_filament_setting"}, {"sequence_id", "9"}, {"ams_id", 0}, {"slot_id", 3},
               {"tray_info_idx", abs}};
    const json out = json::parse(BBLPrinterAgent::from_orca_payload(json{{"print", print}}.dump())).at("print");
    CHECK(out.at("tray_id") == 3);
    CHECK(out.at("tray_info_idx") == "GFB00");
    CHECK(out.at("ams_id") == 0);
    CHECK(out.at("slot_id") == 3);
}

TEST_CASE("Outbound extrusion calibration sets strip negative table indices only", "[BambuFilamentIds][BambuOutbound]")
{
    const std::string table =
        R"({"print":{"command":"extrusion_cali_set","sequence_id":"10","nozzle_diameter":"0.4","filaments":[)"
        R"({"cali_idx":-1,"tray_id":-1,"ams_id":1,"slot_id":2,"nozzle_id":"HS00-0.4","nozzle_sn":"SN-1","k_value":"0.040"},)"
        R"({"cali_idx":4,"tray_id":6,"ams_id":0,"slot_id":3,"k_value":"0.050"},)"
        R"({"tray_id":7,"ams_id":0,"slot_id":1,"k_value":"0.060"}]}})";
    const json out = json::parse(BBLPrinterAgent::from_orca_payload(table)).at("print");
    REQUIRE(out.at("filaments").size() == 3);
    CHECK_FALSE(out.at("filaments").at(0).contains("cali_idx"));
    CHECK(out.at("filaments").at(0).at("tray_id") == -1);
    CHECK(out.at("filaments").at(0).at("nozzle_id") == "HS00-0.4");
    CHECK(out.at("filaments").at(0).at("nozzle_sn") == "SN-1");
    CHECK(out.at("filaments").at(1).at("cali_idx") == 4);
    CHECK(out.at("filaments").at(1).at("tray_id") == 6);
    CHECK_FALSE(out.at("filaments").at(2).contains("cali_idx"));
    CHECK(out.at("filaments").at(2).at("tray_id") == 7);

    const std::string direct = R"({"print":{"command":"extrusion_cali_set","sequence_id":"11","tray_id":2,"cali_idx":-1}})";
    CHECK(BBLPrinterAgent::from_orca_payload(direct) == direct);
    const std::string select = R"({"print":{"command":"extrusion_cali_sel","sequence_id":"12","tray_id":2,"cali_idx":-1}})";
    CHECK(BBLPrinterAgent::from_orca_payload(select) == select);

    // Without session context, pair-only rows stay unchanged rather than gaining a tray id.
    const std::string pair_only = R"({"print":{"command":"extrusion_cali","sequence_id":"17","filaments":[{"ams_id":0,"slot_id":2}]}})";
    CHECK(BBLPrinterAgent::from_orca_payload(pair_only) == pair_only);
    const std::string pair_only_set = R"({"print":{"command":"extrusion_cali_set","sequence_id":"18","filaments":[{"ams_id":0,"slot_id":2,"cali_idx":-1}]}})";
    const json pair_only_set_row = json::parse(BBLPrinterAgent::from_orca_payload(pair_only_set)).at("print").at("filaments").at(0);
    CHECK_FALSE(pair_only_set_row.contains("cali_idx"));
    CHECK_FALSE(pair_only_set_row.contains("tray_id"));
}

TEST_CASE("Outbound flow rate calibration restores the top-level tray id from the slot pair",
          "[BambuFilamentIds][BambuOutbound]")
{
    const std::string canonical =
        R"({"print":{"command":"flowrate_cali","sequence_id":"13","ams_id":1,"slot_id":2,"nozzle_diameter":"0.4","filaments":[)"
        R"({"tray_id":6,"ams_id":1,"slot_id":2,"bed_temp":60},)"
        R"({"tray_id":7,"ams_id":1,"slot_id":3,"bed_temp":60}]}})";
    const json out = json::parse(BBLPrinterAgent::from_orca_payload(canonical)).at("print");
    CHECK(out.at("tray_id") == 6);
    CHECK_FALSE(out.contains("ams_id"));
    CHECK_FALSE(out.contains("slot_id"));
    CHECK(out.at("nozzle_diameter") == "0.4");
    REQUIRE(out.at("filaments").size() == 2);
    CHECK(out.at("filaments").at(0).at("tray_id") == 6);
    CHECK(out.at("filaments").at(0).at("ams_id") == 1);
    CHECK(out.at("filaments").at(0).at("slot_id") == 2);
    CHECK(out.at("filaments").at(1).at("tray_id") == 7);
    CHECK(out.at("filaments").at(1).at("slot_id") == 3);

    const std::string mismatch =
        R"({"print":{"command":"flowrate_cali","sequence_id":"14","ams_id":1,"slot_id":2,"filaments":[)"
        R"({"tray_id":6,"ams_id":0,"slot_id":2}]}})";
    CHECK(BBLPrinterAgent::from_orca_payload(mismatch) == mismatch);

    const std::string already =
        R"({"print":{"command":"flowrate_cali","sequence_id":"15","tray_id":6,"ams_id":1,"slot_id":2,"filaments":[{"tray_id":6,"ams_id":1,"slot_id":2}]}})";
    CHECK(BBLPrinterAgent::from_orca_payload(already) == already);

    const std::string missing_pair =
        R"({"print":{"command":"flowrate_cali","sequence_id":"16","ams_id":1,"filaments":[{"tray_id":6,"ams_id":1,"slot_id":2}]}})";
    CHECK(BBLPrinterAgent::from_orca_payload(missing_pair) == missing_pair);
}

TEST_CASE("Outbound payload rewrite leaves unrelated, malformed and wire payloads byte-identical",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    const std::string abs = orca_id_of("GFB00");

    const std::string malformed = R"({"print":{"command":"ams_change_filament","slot_id":2)";
    CHECK(BBLPrinterAgent::from_orca_payload(malformed) == malformed);
    const std::string malformed_id = R"({"tray_info_idx":")" + abs + R"(")";
    CHECK(BBLPrinterAgent::from_orca_payload(malformed_id) == malformed_id);

    const std::string vendor = R"({ "print" : { "command" : "vendor_cmd" , "ams_id" : 1 , "slot_id" : 2 } })";
    CHECK(BBLPrinterAgent::from_orca_payload(vendor) == vendor);
    const std::string wire = R"({"print":{"ams_id":1,"command":"ams_change_filament","sequence_id":"1","slot_id":2,"target":6}})";
    CHECK(BBLPrinterAgent::from_orca_payload(wire) == wire);
    const std::string pushall = R"({ "pushing" : { "command" : "pushall" , "sequence_id" : "1" } })";
    CHECK(BBLPrinterAgent::from_orca_payload(pushall) == pushall);

    const std::string mapping = R"([{"ams":0,"filamentId":")" + abs + R"(","filamentType":"ABS"}])";
    CHECK(BBLPrinterAgent::from_orca_payload(mapping) == R"([{"ams":0,"filamentId":"GFB00","filamentType":"ABS"}])");
}

TEST_CASE("Outgoing calibration rows resolve tray ids from the reported Bambu printer topology",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;

    BBLPrinterAgent a2l;
    ingest_report(a2l, "dev-a2l", "bambu-a2l-ams-lite-and-ht");
    json a2l_print{{"command", "extrusion_cali"}, {"sequence_id", "10"},
                   {"filaments", json::array({
                        {{"ams_id", 128}, {"slot_id", 0}},
                        {{"ams_id", 16}, {"slot_id", 2}},
                        {{"ams_id", 16}, {"slot_id", 3}, {"tray_id", -1}},
                    })}};
    std::string a2l_payload = json{{"print", a2l_print}}.dump();
    REQUIRE(a2l.prepare_outgoing_payload("dev-a2l", a2l_payload) == 0);
    const json a2l_rows = json::parse(a2l_payload).at("print").at("filaments");
    CHECK(a2l_rows.at(0).at("tray_id") == 128);
    CHECK(a2l_rows.at(1).at("tray_id") == 26);
    CHECK(a2l_rows.at(2).at("tray_id") == -1);

    BBLPrinterAgent h2d;
    ingest_report(h2d, "dev-h2d", "bambu-h2d-ams-and-ht");
    json h2d_print{{"command", "extrusion_cali"}, {"sequence_id", "11"},
                   {"filaments", json::array({
                        {{"ams_id", 0}, {"slot_id", 2}},
                        {{"ams_id", 128}, {"slot_id", 0}},
                    })}};
    std::string h2d_payload = json{{"print", h2d_print}}.dump();
    REQUIRE(h2d.prepare_outgoing_payload("dev-h2d", h2d_payload) == 0);
    const json h2d_rows = json::parse(h2d_payload).at("print").at("filaments");
    CHECK(h2d_rows.at(0).at("tray_id") == 2);
    CHECK(h2d_rows.at(1).at("tray_id") == 128);

    BBLPrinterAgent p1s;
    ingest_report(p1s, "dev-p1s", "bambu-p1s-ams");
    json p1s_print{{"command", "extrusion_cali"}, {"sequence_id", "12"},
                   {"filaments", json::array({{{"ams_id", 0}, {"slot_id", 3}}})}};
    std::string p1s_payload = json{{"print", p1s_print}}.dump();
    REQUIRE(p1s.prepare_outgoing_payload("dev-p1s", p1s_payload) == 0);
    CHECK(json::parse(p1s_payload).at("print").at("filaments").at(0).at("tray_id") == 3);
}

TEST_CASE("Outgoing calibration virtual trays follow per-tool capability",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    json print{{"command", "extrusion_cali"}, {"sequence_id", "13"},
               {"filaments", json::array({
                    {{"ams_id", 254}, {"slot_id", 0}},
                    {{"ams_id", 255}, {"slot_id", 0}},
                })}};
    const std::string original = json{{"print", print}}.dump();

    BBLPrinterAgent a2l;
    ingest_report(a2l, "dev-a2l", "bambu-a2l-ams-lite-and-ht");
    std::string a2l_payload = original;
    REQUIRE(a2l.prepare_outgoing_payload("dev-a2l", a2l_payload) == 0);
    const json a2l_rows = json::parse(a2l_payload).at("print").at("filaments");
    CHECK(a2l_rows.at(0).at("tray_id") == 254);
    CHECK(a2l_rows.at(1).at("tray_id") == 255);

    BBLPrinterAgent p1s;
    ingest_report(p1s, "dev-p1s", "bambu-p1s-ams");
    std::string p1s_payload = original;
    REQUIRE(p1s.prepare_outgoing_payload("dev-p1s", p1s_payload) == 0);
    const json p1s_rows = json::parse(p1s_payload).at("print").at("filaments");
    CHECK(p1s_rows.at(0).at("tray_id") == 254);
    CHECK(p1s_rows.at(1).at("tray_id") == 254);
}

TEST_CASE("Outgoing calibration virtual trays reject missing or reset raw context",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    const int ams_id = GENERATE(254, 255);
    INFO("ams_id=" << ams_id);

    json print{{"command", "extrusion_cali"}, {"sequence_id", "13"},
               {"filaments", json::array({{{"ams_id", ams_id}, {"slot_id", 0}}})}};
    const std::string original = json{{"print", print}}.dump();

    BBLPrinterAgent fresh;
    std::string fresh_payload = original;
    CHECK(fresh.prepare_outgoing_payload("dev-no-raw", fresh_payload) < 0);
    CHECK(fresh_payload == original);

    BBLPrinterAgent reset_agent;
    ingest_report(reset_agent, "dev-a2l", "bambu-a2l-ams-lite-and-ht");
    reset_agent.reset_opcp_session("dev-a2l");
    std::string reset_payload = original;
    CHECK(reset_agent.prepare_outgoing_payload("dev-a2l", reset_payload) < 0);
    CHECK(reset_payload == original);
}

TEST_CASE("Fan, nozzle and extrude commands reach each Bambu printer in the form it knows", "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    struct Printer
    {
        std::string report;
        bool        one_tool;
        bool        legacy;
    };
    const Printer printer = GENERATE(Printer{"bambu-p1s-ams", true, true}, Printer{"bambu-a1-ams-lite", true, true},
                                     Printer{"bambu-x1c-three-ams-and-ht", true, false},
                                     Printer{"bambu-a2l-ams-lite-and-ht", true, false},
                                     Printer{"bambu-h2d-ams-and-ht", false, false});
    INFO(printer.report);
    BBLPrinterAgent bbl;
    ingest_report(bbl, "dev", printer.report);
    const auto sent = [&bbl](const json& request) {
        std::string payload = request.dump();
        REQUIRE(bbl.prepare_outgoing_payload("dev", payload) == 0);
        return json::parse(payload);
    };
    const auto gcode = [](const std::string& line) {
        return json{{"print", {{"command", "gcode_line"}, {"sequence_id", "7"}, {"param", line}}}};
    };

    const json nozzle = OPCP::print::set_nozzle_temp(7, 0, 220);
    CHECK(sent(nozzle) == (printer.one_tool ? gcode("M104 S220\n") : nozzle));

    const json extrude = OPCP::print::set_extrusion_length(7, 0, 10);
    CHECK(sent(extrude) == (printer.legacy ? gcode("M83 \nG0 E10.0 F900\n") : extrude));
    const json retract = OPCP::print::set_extrusion_length(7, 0, -10);
    CHECK(sent(retract) == (printer.legacy ? gcode("M83 \nG0 E-10.0 F900\n") : retract));

    // The panel sets a fan in steps of 10 %, G-code in steps of 1/255.
    const std::map<int, std::string> fan_lines{{0, "M106 P2 S0 \n"}, {10, "M106 P2 S25 \n"}, {70, "M106 P2 S178 \n"},
                                               {100, "M106 P2 S255 \n"}};
    for (const auto& [speed, line] : fan_lines) {
        const json fan{{"print", {{"command", "set_fan"}, {"sequence_id", "7"}, {"fan_index", 2}, {"speed", speed}}}};
        CHECK(sent(fan) == (printer.legacy ? gcode(line) : fan));
    }
}

TEST_CASE("Nozzle rack commands translate to Bambu's rack commands", "[BambuFilamentIds][BambuOutbound]")
{
    BBLPrinterAgent bbl;
    const auto send = [&bbl](const json& request) {
        std::string payload = request.dump();
        REQUIRE(bbl.prepare_outgoing_payload("dev", payload) == 0);
        return json::parse(payload);
    };

    CHECK(send(OPCP::print::nozzle_rack_move(7, "rack-a", "center")) ==
          json{{"print", {{"command", "nozzle_holder_ctrl"}, {"sequence_id", "7"}, {"action", 0}}}});
    CHECK(send(OPCP::print::nozzle_rack_move(7, "rack-a", "a_top")) ==
          json{{"print", {{"command", "nozzle_holder_ctrl"}, {"sequence_id", "7"}, {"action", 1}}}});
    CHECK(send(OPCP::print::nozzle_rack_move(7, "rack-a", "b_top")) ==
          json{{"print", {{"command", "nozzle_holder_ctrl"}, {"sequence_id", "7"}, {"action", 2}}}});
    CHECK(send(OPCP::print::nozzle_rack_read(7, "rack-a", 1)) ==
          json{{"print", {{"command", "holder_nozzle_refresh"}, {"sequence_id", "7"}, {"id", 17}}}});
    CHECK(send(OPCP::print::nozzle_rack_read(7, "rack-a")) ==
          json{{"print", {{"command", "holder_nozzle_refresh"}, {"sequence_id", "7"}, {"id", 255}}}});
    CHECK(send(OPCP::print::nozzle_rack_confirm(7, "rack-a", 0)) ==
          json{{"print", {{"command", "nozzle_info_confirm"}, {"sequence_id", "7"}, {"id", 16}}}});
    CHECK(send(OPCP::print::nozzle_rack_confirm(7, "rack-a")) ==
          json{{"print", {{"command", "nozzle_info_confirm"}, {"sequence_id", "7"}, {"id", 255}}}});

    std::string bad_move = OPCP::print::nozzle_rack_move(7, "rack-a", "unknown").dump();
    CHECK(bbl.prepare_outgoing_payload("dev", bad_move) < 0);
    std::string bad_read = OPCP::print::nozzle_rack_read(7, "rack-a", -1).dump();
    CHECK(bbl.prepare_outgoing_payload("dev", bad_read) < 0);
}

TEST_CASE("Fan, nozzle and extrude commands are sent as they are until the printer has reported",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    const json request = GENERATE(OPCP::print::set_nozzle_temp(7, 0, 220), OPCP::print::set_extrusion_length(7, 0, 10),
                                  json{{"print", {{"command", "set_fan"}, {"fan_index", 2}, {"speed", 50}}}});
    std::string payload = request.dump();
    CHECK(bbl.prepare_outgoing_payload("dev-never-seen", payload) == 0);
    CHECK(json::parse(payload) == request);
}

TEST_CASE("Outgoing calibration rows resolve rack unit model bits",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    const json status{{"print", {
        {"command", "push_status"},
        {"msg", 0},
        {"ams", {{"ams", json::array({
                      {{"id", "0"}, {"info", "6"}, {"tray", json::array()}},
                      {{"id", "1"}, {"info", "7"}, {"tray", json::array()}},
                  })}}},
    }}};
    const auto result = bbl.ingest_opcp("dev-rack", "lan", status.dump());
    REQUIRE(result.status == 0);
    REQUIRE(result.accepted);
    const auto ctx = bbl.opcp_adapter()->outgoing_context("dev-rack");
    REQUIRE(ctx.has_topology);
    REQUIRE(ctx.unit_models.count(0) == 1);
    REQUIRE(ctx.unit_models.count(1) == 1);
    CHECK(ctx.unit_models.at(0) == "AMS-3H");
    CHECK(ctx.unit_models.at(1) == "AMS-3P");

    json print{{"command", "extrusion_cali"}, {"sequence_id", "14"},
               {"filaments", json::array({
                    {{"ams_id", 0}, {"slot_id", 2}},
                    {{"ams_id", 1}, {"slot_id", 5}},
                })}};
    std::string payload = json{{"print", print}}.dump();
    REQUIRE(bbl.prepare_outgoing_payload("dev-rack", payload) == 0);
    const json rows = json::parse(payload).at("print").at("filaments");
    CHECK(rows.at(0).at("tray_id") == 30);
    CHECK(rows.at(1).at("tray_id") == 42);
}

TEST_CASE("Raw rack tray exist bits follow the rack unit models", "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    const json projection = ingest_status_projection(bbl, "dev-rack-mask", {
        {"ams", {
            {"ams_exist_bits", "6000"},
            {"tray_exist_bits", "83000000000"},
            {"ams", json::array({
                {{"id", "32"}, {"info", "6"}, {"tray", json::array({
                    {{"id", "4"}, {"tray_type", "PLA"}, {"tray_info_idx", "OFDSrzZ8"}, {"tray_color", "FF0000FF"}},
                    {{"id", "8"}, {"tray_type", "PLA"}, {"tray_info_idx", "OFDSrzZ8"}, {"tray_color", "00FF00FF"}},
                })}},
                {{"id", "33"}, {"info", "7"}, {"tray", json::array({
                    {{"id", "0"}, {"tray_type", "PLA"}, {"tray_info_idx", "OFDSrzZ8"}, {"tray_color", "0000FFFF"}},
                    {{"id", "6"}, {"tray_type", "PLA"}, {"tray_info_idx", "OFDSrzZ8"}, {"tray_color", "FFFF00FF"}},
                })}},
            })},
        }},
    });
    const json& units = projection.at("ams").at("ams");
    REQUIRE(units.size() == 2);
    const auto tray = [](const json& unit, const char* id) {
        for (const json& item : unit.at("tray"))
            if (item.at("id") == id)
                return item;
        return json();
    };
    // AMS-3H (type 6) tray 4 is bit 28 + 4, clear in the mask, so its material is dropped.
    const json absent = tray(units.at(0), "4");
    CHECK_FALSE(absent.contains("tray_type"));
    CHECK_FALSE(absent.contains("tray_color"));
    // Trays 8 (28 + 8 = 36), 0 (37 + 0 = 37) and 6 (37 + 6 = 43) are set and keep their material.
    CHECK(tray(units.at(0), "8").at("tray_type") == "PLA");
    CHECK(tray(units.at(1), "0").at("tray_type") == "PLA");
    CHECK(tray(units.at(1), "6").at("tray_type") == "PLA");
}

namespace {

// A request that prints filament i from slots[i]; a slot without an id is an unmapped filament.
PrintRequest request_from_slots(const std::string& dev_id, const std::vector<std::pair<int, int>>& slots,
                                JobOrigin origin = JobOrigin::SlicedPlate)
{
    PrintRequest request;
    request.dev_id = dev_id;
    request.origin = origin;
    request.options.emplace();
    for (const auto& [ams_id, slot_id] : slots) {
        FilamentAssignment filament;
        if (ams_id >= 0)
            filament.slot = FilamentSlot{ams_id, slot_id, std::nullopt};
        filament.target_color = "FF0000FF";
        request.filaments.push_back(filament);
    }
    return request;
}

std::optional<BBL::PrintParams> convert(const BBLPrinterAgent& bbl, const PrintRequest& request)
{
    return to_bambu(request, bbl.opcp_adapter()->outgoing_context(request.dev_id));
}

json info_trays(const BBL::PrintParams& params)
{
    json trays = json::array();
    for (const json& item : json::parse(params.ams_mapping_info))
        trays.push_back(item.at("ams"));
    return trays;
}

} // namespace

TEST_CASE("A print start names Bambu's tray ids for every kind of AMS", "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    ingest_status_projection(bbl, "dev-units", {{"ams", {{"ams", json::array({
        {{"id", "0"}, {"info", "1"}, {"tray", json::array()}},
        {{"id", "1"}, {"info", "3"}, {"tray", json::array()}},
        {{"id", "2"}, {"info", "2"}, {"tray", json::array()}},
        {{"id", "17"}, {"info", "6"}, {"tray", json::array()}},
        {{"id", "18"}, {"info", "7"}, {"tray", json::array()}},
        {{"id", "128"}, {"info", "4"}, {"tray", json::array()}},
    })}}}});

    const auto params = convert(bbl, request_from_slots("dev-units", {{0, 2}, {1, 3}, {2, 1}, {17, 2}, {18, 5}, {128, 0}, {-1, -1}}));
    REQUIRE(params);
    const json expected = json::array({2, 7, 9, 30, 42, 128, -1});
    CHECK(json::parse(params->ams_mapping) == expected);
    CHECK(info_trays(*params) == expected);
    CHECK(json::parse(params->ams_mapping_info).at(0).at("targetColor") == "FF0000FF");
    CHECK(json::parse(params->ams_mapping2).at(3) == json({{"ams_id", 17}, {"slot_id", 2}}));
    CHECK(json::parse(params->ams_mapping2).at(6) == json({{"ams_id", 255}, {"slot_id", 255}}));
}

TEST_CASE("A print start names a mixed AMS Lite by its own tray ids", "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    ingest_report(bbl, "dev-a2l", "bambu-a2l-ams-lite-and-ht");
    const auto params = convert(bbl, request_from_slots("dev-a2l", {{16, 2}, {128, 0}}));
    REQUIRE(params);
    CHECK(json::parse(params->ams_mapping) == json::array({26, 128}));
}

TEST_CASE("A print start names the external spool the way its kind of print does", "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    ingest_report(bbl, "dev-h2d", "bambu-h2d-ams-and-ht");
    ingest_report(bbl, "dev-p1s", "bambu-p1s-ams");
    const std::vector<std::pair<int, int>> slots{{0, 2}, {254, 0}, {255, 0}};

    SECTION("a sent plate says -1 and keeps the spool in the info")
    {
        const auto params = convert(bbl, request_from_slots("dev-h2d", slots));
        REQUIRE(params);
        CHECK(json::parse(params->ams_mapping) == json::array({2, -1, -1}));
        CHECK(info_trays(*params) == json::array({2, 254, 255}));
        CHECK(params->print_type == "from_normal");
    }
    SECTION("a file on the printer keeps the spool's id")
    {
        const std::string dev_id = GENERATE(as<std::string>{}, "dev-h2d", "dev-p1s");
        const auto params = convert(bbl, request_from_slots(dev_id, slots, JobOrigin::PrinterStorage));
        REQUIRE(params);
        CHECK(json::parse(params->ams_mapping) == json::array({2, 254, 255}));
        CHECK(params->ams_mapping_info.empty());
        CHECK(params->print_type == "from_sdcard_view");
    }
    SECTION("a calibration print keeps the spool's id on a printer with per-tool spools")
    {
        const auto params = convert(bbl, request_from_slots("dev-h2d", slots, JobOrigin::Calibration));
        REQUIRE(params);
        CHECK(json::parse(params->ams_mapping) == json::array({2, 254, 255}));
        CHECK(params->ams_mapping_info.empty());
        CHECK(params->print_type == "from_normal");
    }
    SECTION("a calibration print on an older printer has the one spool id")
    {
        const int  holder = GENERATE(254, 255);
        const auto params = convert(bbl, request_from_slots("dev-p1s", {{holder, 0}}, JobOrigin::Calibration));
        REQUIRE(params);
        CHECK(json::parse(params->ams_mapping) == json::array({254}));
        CHECK(json::parse(params->ams_mapping2) == json::array({{{"ams_id", holder}, {"slot_id", 0}}}));
    }
}

TEST_CASE("The multi-machine page's own slot keys reach the older mapping fields", "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    ingest_report(bbl, "dev-p1s", "bambu-p1s-ams");

    SECTION("the external spool")
    {
        PrintRequest request  = request_from_slots("dev-p1s", {{255, 0}});
        request.slot_keys = {254};
        const auto params = convert(bbl, request);
        REQUIRE(params);
        CHECK(json::parse(params->ams_mapping) == json::array({-1}));
        CHECK(info_trays(*params) == json::array({254}));
        CHECK(json::parse(params->ams_mapping2) == json::array({{{"ams_id", 255}, {"slot_id", 0}}}));
    }
    SECTION("a slot nobody picked")
    {
        PrintRequest request  = request_from_slots("dev-p1s", {{-1, -1}});
        request.slot_keys = {0};
        const auto params = convert(bbl, request);
        REQUIRE(params);
        CHECK(json::parse(params->ams_mapping) == json::array({0}));
        CHECK(info_trays(*params) == json::array({0}));
        CHECK(json::parse(params->ams_mapping2) == json::array({{{"ams_id", 255}, {"slot_id", 255}}}));
    }
    SECTION("a slot picked in its popup")
    {
        PrintRequest request  = request_from_slots("dev-p1s", {{0, 0}});
        request.slot_keys = {2};
        const auto params = convert(bbl, request);
        REQUIRE(params);
        CHECK(json::parse(params->ams_mapping) == json::array({2}));
        CHECK(info_trays(*params) == json::array({2}));
        CHECK(json::parse(params->ams_mapping2) == json::array({{{"ams_id", 0}, {"slot_id", 0}}}));
    }
}

TEST_CASE("A print start from a slot the printer did not report is refused", "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    ingest_report(bbl, "dev-p1s", "bambu-p1s-ams");
    const std::string dev_id = GENERATE(as<std::string>{}, "dev-p1s", "dev-never-seen");
    CHECK_FALSE(convert(bbl, request_from_slots(dev_id, {{0, 1}, {5, 1}})));
}

TEST_CASE("Until the printer reports its units, a print start names only the slots whose tray id is fixed",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    ingest_report(bbl, "dev-h2d", "bambu-h2d-ams-and-ht");
    bbl.reset_opcp_session("dev-h2d");

    SECTION("an AMS and an AMS HT")
    {
        const auto params = convert(bbl, request_from_slots("dev-h2d", {{1, 3}, {128, 0}, {255, 0}}));
        REQUIRE(params);
        CHECK(json::parse(params->ams_mapping) == json::array({7, 128, -1}));
        CHECK(info_trays(*params) == json::array({7, 128, 255}));
    }
    SECTION("not a unit whose type decides the id")
    {
        const int unit = GENERATE(16, 17);
        CHECK_FALSE(convert(bbl, request_from_slots("dev-h2d", {{unit, 2}})));
    }
}

TEST_CASE("A print start without a slot mapping sends none", "[BambuFilamentIds][BambuOutbound]")
{
    BBLPrinterAgent bbl;
    const auto params = convert(bbl, request_from_slots("dev-never-seen", {}));
    REQUIRE(params);
    CHECK(params->ams_mapping.empty());
    CHECK(params->ams_mapping2.empty());
    CHECK(params->ams_mapping_info.empty());

    const auto unmapped = convert(bbl, request_from_slots("dev-never-seen", {{-1, -1}, {-1, -1}}));
    REQUIRE(unmapped);
    CHECK(json::parse(unmapped->ams_mapping) == json::array({-1, -1}));
}

TEST_CASE("Every field of a print job reaches the plug-in's parameter for it", "[BambuFilamentIds][BambuOutbound]")
{
    PrintRequest request;
    request.connection = PrinterConnection::Cloud;
    request.options.emplace();
    request.dev_id = "dev_id";
    request.dev_name = "dev_name";
    request.job_name = "job_name";
    request.local_file = "local_file";
    request.config_file = "config_file";
    request.stored_file = "stored_file";
    request.target_folder = "target_folder";
    request.access.ip = "access.ip";
    request.access.user = "access.user";
    request.access.password = "access.password";
    request.bambu.preset_name = "bambu.preset_name";
    request.bambu.comments = "bambu.comments";
    request.bambu.bed_type = "bambu.bed_type";
    request.bambu.nozzle_mapping = "bambu.nozzle_mapping";
    request.bambu.nozzles_info = "bambu.nozzles_info";
    request.bambu.origin_model_id = "bambu.origin_model_id";
    request.plate = 11;
    request.bambu.origin_profile_id = 12;
    request.bambu.stl_design_id = 13;
    request.options->bed_leveling = 14;
    request.options->flow_calibration = 15;
    request.options->nozzle_offset_calibration = 16;
    request.options->pressure_advance_mode = 17;
    SECTION("texts and numbers")
    {
        const auto params = to_bambu(request, {});
        REQUIRE(params);
        CHECK(params->dev_id == "dev_id");
        CHECK(params->dev_name == "dev_name");
        CHECK(params->project_name == "job_name");
        CHECK(params->filename == "local_file");
        CHECK(params->config_filename == "config_file");
        CHECK(params->dst_file == "stored_file");
        CHECK(params->ftp_folder == "target_folder");
        CHECK(params->dev_ip == "access.ip");
        CHECK(params->username == "access.user");
        CHECK(params->password == "access.password");
        CHECK(params->preset_name == "bambu.preset_name");
        CHECK(params->comments == "bambu.comments");
        CHECK(params->task_bed_type == "bambu.bed_type");
        CHECK(params->nozzle_mapping == "bambu.nozzle_mapping");
        CHECK(params->nozzles_info == "bambu.nozzles_info");
        CHECK(params->origin_model_id == "bambu.origin_model_id");
        CHECK(params->plate_index == 11);
        CHECK(params->origin_profile_id == 12);
        CHECK(params->stl_design_id == 13);
        CHECK(params->auto_bed_leveling == 14);
        CHECK(params->auto_flow_cali == 15);
        CHECK(params->auto_offset_cali == 16);
        CHECK(params->extruder_cali_manual_mode == 17);
        CHECK(params->connection_type == "cloud");
        CHECK(params->print_type == "from_normal");
        request.origin = JobOrigin::PrinterStorage;
        CHECK(to_bambu(request, {}).value().print_type == "from_sdcard_view");
        request.action = JobAction::Store;
        CHECK(to_bambu(request, {}).value().print_type.empty());
    }
    SECTION("each switch sets its own parameter only")
    {
        const std::vector<std::pair<bool*, bool BBL::PrintParams::*>> switches{
            {&request.access.tls_files, &BBL::PrintParams::use_ssl_for_ftp},
            {&request.access.tls_messages, &BBL::PrintParams::use_ssl_for_mqtt},
            {&request.options->timelapse, &BBL::PrintParams::task_record_timelapse},
            {&request.options->timelapse_internal, &BBL::PrintParams::task_timelapse_use_internal},
            {&request.options->external_change_assist, &BBL::PrintParams::task_ext_change_assist},
            {&request.bambu.bed_leveling, &BBL::PrintParams::task_bed_leveling},
            {&request.bambu.flow_cali, &BBL::PrintParams::task_flow_cali},
            {&request.bambu.vibration_cali, &BBL::PrintParams::task_vibration_cali},
            {&request.bambu.layer_inspect, &BBL::PrintParams::task_layer_inspect},
            {&request.bambu.use_ams, &BBL::PrintParams::task_use_ams},
            {&request.bambu.try_emmc, &BBL::PrintParams::try_emmc_print},
        };
        for (const auto& [on, unused] : switches) {
            *on = true;
            const auto params = to_bambu(request, {});
            REQUIRE(params);
            for (const auto& [other, parameter] : switches)
                CHECK((*params).*parameter == (other == on));
            *on = false;
        }
    }
}

TEST_CASE("A start without job options leaves the print type empty", "[BambuFilamentIds][BambuOutbound]")
{
    PrintRequest request;
    request.origin      = JobOrigin::PrinterStorage;
    request.stored_file = "/plate_2.gcode.3mf";
    request.plate       = 2;
    request.connection  = GENERATE(PrinterConnection::Lan, PrinterConnection::Cloud, PrinterConnection::Unknown);
    const auto params = to_bambu(request, {});
    REQUIRE(params);
    CHECK(params->print_type.empty());
    CHECK(params->dst_file == "/plate_2.gcode.3mf");
    CHECK(params->plate_index == 2);
    CHECK(params->extruder_cali_manual_mode == -1);
    const std::string expected = request.connection == PrinterConnection::Lan   ? "lan" :
                                 request.connection == PrinterConnection::Cloud ? "cloud" : "";
    CHECK(params->connection_type == expected);
}

TEST_CASE("A connection check is sent under the name the plug-in knows it by", "[BambuFilamentIds][BambuOutbound]")
{
    PrintRequest request;
    request.action     = JobAction::ConnectionCheck;
    request.local_file = "/tmp/check_access_code.txt";
    const auto params = to_bambu(request, {});
    REQUIRE(params);
    CHECK(params->project_name == "verify_job");
    CHECK(params->filename == "/tmp/check_access_code.txt");
    CHECK(params->print_type.empty());
}

TEST_CASE("Outgoing calibration set, select and flow payloads resolve trays while preserving wire values",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent h2d;
    ingest_report(h2d, "dev-h2d", "bambu-h2d-ams-and-ht");

    json set_print{{"command", "extrusion_cali_set"},
                   {"sequence_id", "20"},
                   {"nozzle_diameter", "0.4"},
                   {"filaments", json::array({
                        {{"ams_id", 0}, {"slot_id", 2}, {"cali_idx", -1}, {"filament_id", "GFA00"}},
                        {{"ams_id", 128}, {"slot_id", 0}, {"cali_idx", 4}, {"filament_id", "GFA00"}},
                        {{"ams_id", 0}, {"slot_id", 1}, {"tray_id", -1}, {"cali_idx", -1}, {"filament_id", "GFA00"}},
                    })}};
    std::string set_payload = json{{"print", set_print}}.dump();
    REQUIRE(h2d.prepare_outgoing_payload("dev-h2d", set_payload) == 0);
    const json set_rows = json::parse(set_payload).at("print").at("filaments");
    CHECK_FALSE(set_rows.at(0).contains("cali_idx"));
    CHECK(set_rows.at(0).at("tray_id") == 2);
    CHECK(set_rows.at(1).at("cali_idx") == 4);
    CHECK(set_rows.at(1).at("tray_id") == 128);
    CHECK_FALSE(set_rows.at(2).contains("cali_idx"));
    CHECK(set_rows.at(2).at("tray_id") == -1);

    json select_print{{"command", "extrusion_cali_sel"},
                      {"sequence_id", "21"},
                      {"ams_id", 0},
                      {"slot_id", 2},
                      {"cali_idx", -1},
                      {"nozzle_id", "HS00-0.4"},
                      {"nozzle_diameter", "0.4"}};
    std::string select_payload = json{{"print", select_print}}.dump();
    REQUIRE(h2d.prepare_outgoing_payload("dev-h2d", select_payload) == 0);
    const json select = json::parse(select_payload).at("print");
    CHECK(select.at("tray_id") == 2);
    CHECK(select.at("cali_idx") == -1);
    CHECK(select.at("ams_id") == 0);
    CHECK(select.at("slot_id") == 2);
    CHECK(select.at("nozzle_id") == "HS00-0.4");
    CHECK(select.at("nozzle_diameter") == "0.4");

    json flow_print{{"command", "flowrate_cali"},
                    {"sequence_id", "22"},
                    {"ams_id", 0},
                    {"slot_id", 2},
                    {"nozzle_diameter", "0.4"},
                    {"filaments", json::array({
                         {{"ams_id", 0}, {"slot_id", 2}, {"bed_temp", 60}},
                         {{"ams_id", 128}, {"slot_id", 0}, {"bed_temp", 60}},
                         {{"ams_id", 0}, {"slot_id", 3}, {"tray_id", 99}, {"bed_temp", 60}},
                     })}};
    std::string flow_payload = json{{"print", flow_print}}.dump();
    REQUIRE(h2d.prepare_outgoing_payload("dev-h2d", flow_payload) == 0);
    const json flow = json::parse(flow_payload).at("print");
    CHECK(flow.at("tray_id") == 2);
    CHECK_FALSE(flow.contains("ams_id"));
    CHECK_FALSE(flow.contains("slot_id"));
    const json flow_rows = flow.at("filaments");
    CHECK(flow_rows.at(0).at("tray_id") == 2);
    CHECK(flow_rows.at(0).at("ams_id") == 0);
    CHECK(flow_rows.at(0).at("slot_id") == 2);
    CHECK(flow_rows.at(1).at("tray_id") == 128);
    CHECK(flow_rows.at(2).at("tray_id") == 99);

    const std::string mismatch =
        R"({"print":{"command":"flowrate_cali","sequence_id":"23","ams_id":0,"slot_id":2,"filaments":[{"ams_id":0,"slot_id":3}]}})";
    std::string mismatch_payload = mismatch;
    CHECK(h2d.prepare_outgoing_payload("dev-h2d", mismatch_payload) < 0);
    CHECK(mismatch_payload == mismatch);

    json optional_print{{"command", "flowrate_cali"},
                        {"sequence_id", "24"},
                        {"nozzle_diameter", "0.4"},
                        {"filaments", json::array({
                             {{"ams_id", 0}, {"slot_id", 2}, {"bed_temp", 60}},
                             {{"ams_id", 128}, {"slot_id", 0}, {"bed_temp", 60}},
                         })}};
    std::string optional_payload = json{{"print", optional_print}}.dump();
    REQUIRE(h2d.prepare_outgoing_payload("dev-h2d", optional_payload) == 0);
    const json optional = json::parse(optional_payload).at("print");
    CHECK(optional.at("tray_id") == 2);
    CHECK_FALSE(optional.contains("ams_id"));
    CHECK_FALSE(optional.contains("slot_id"));
    CHECK(optional.at("filaments").at(0).at("tray_id") == 2);
    CHECK(optional.at("filaments").at(1).at("tray_id") == 128);

    const std::string explicit_conflict =
        R"({"print":{"command":"flowrate_cali","sequence_id":"25","tray_id":6,"ams_id":0,"slot_id":2,"filaments":[{"ams_id":0,"slot_id":2}]}})";
    std::string explicit_conflict_payload = explicit_conflict;
    CHECK(h2d.prepare_outgoing_payload("dev-h2d", explicit_conflict_payload) < 0);
    CHECK(explicit_conflict_payload == explicit_conflict);

    const std::string explicit_match =
        R"({"print":{"command":"flowrate_cali","sequence_id":"26","tray_id":2,"ams_id":0,"slot_id":2,"filaments":[{"ams_id":0,"slot_id":2}]}})";
    std::string explicit_match_payload = explicit_match;
    REQUIRE(h2d.prepare_outgoing_payload("dev-h2d", explicit_match_payload) == 0);
    const json explicit_match_out = json::parse(explicit_match_payload).at("print");
    CHECK(explicit_match_out.at("tray_id") == 2);
    CHECK(explicit_match_out.at("filaments").at(0).at("tray_id") == 2);

    const std::string top_pair_only =
        R"({"print":{"command":"flowrate_cali","sequence_id":"27","ams_id":0,"slot_id":2,"filaments":[{"nozzle_id":"X"}]}})";
    std::string top_pair_only_payload = top_pair_only;
    REQUIRE(h2d.prepare_outgoing_payload("dev-h2d", top_pair_only_payload) == 0);
    const json top_pair_only_out = json::parse(top_pair_only_payload).at("print");
    CHECK(top_pair_only_out.at("tray_id") == 2);
    CHECK_FALSE(top_pair_only_out.contains("ams_id"));
    CHECK_FALSE(top_pair_only_out.contains("slot_id"));
}

TEST_CASE("Outgoing calibration rows reject slots beyond the unit lane count",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent h2c;
    ingest_report(h2c, "dev-h2c", "bambu-h2c-four-ams-and-ht");
    const auto ctx = h2c.opcp_adapter()->outgoing_context("dev-h2c");
    REQUIRE(ctx.unit_lane_counts.count(0) == 1);
    CHECK(ctx.unit_lane_counts.at(0) == 4);

    const std::string out_of_lane =
        R"({"print":{"command":"extrusion_cali","sequence_id":"28","filaments":[{"ams_id":0,"slot_id":4}]}})";
    std::string out_of_lane_payload = out_of_lane;
    CHECK(h2c.prepare_outgoing_payload("dev-h2c", out_of_lane_payload) < 0);
    CHECK(out_of_lane_payload == out_of_lane);

    const std::string valid_lane =
        R"({"print":{"command":"extrusion_cali","sequence_id":"28","filaments":[{"ams_id":0,"slot_id":3}]}})";
    std::string valid_lane_payload = valid_lane;
    REQUIRE(h2c.prepare_outgoing_payload("dev-h2c", valid_lane_payload) == 0);
    CHECK(json::parse(valid_lane_payload).at("print").at("filaments").at(0).at("tray_id") == 3);
}

TEST_CASE("Outgoing calibration rejects malformed partial pairs atomically",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent h2d;
    ingest_report(h2d, "dev-h2d", "bambu-h2d-ams-and-ht");

    const std::string rows_payload =
        R"({"print":{"command":"extrusion_cali_set","sequence_id":"29","filaments":[)"
        R"({"ams_id":0,"slot_id":1,"cali_idx":-1},{"ams_id":0,"cali_idx":-1}]}})";
    std::string rows_text = rows_payload;
    CHECK(h2d.prepare_outgoing_payload("dev-h2d", rows_text) < 0);
    CHECK(rows_text == rows_payload);

    const std::string top_payload =
        R"({"print":{"command":"flowrate_cali","sequence_id":"30","ams_id":0,"filaments":[{"ams_id":0,"slot_id":1}]}})";
    std::string top_text = top_payload;
    CHECK(h2d.prepare_outgoing_payload("dev-h2d", top_text) < 0);
    CHECK(top_text == top_payload);

    const std::string non_integer_pair =
        R"({"print":{"command":"extrusion_cali_sel","sequence_id":"31","ams_id":0,"slot_id":"1","cali_idx":-1}})";
    std::string non_integer_text = non_integer_pair;
    CHECK(h2d.prepare_outgoing_payload("dev-h2d", non_integer_text) < 0);
    CHECK(non_integer_text == non_integer_pair);

    const std::string addressless =
        R"({"print":{"command":"extrusion_cali","sequence_id":"32","filaments":[{"nozzle_id":"HS00-0.4"}]}})";
    std::string addressless_text = addressless;
    REQUIRE(h2d.prepare_outgoing_payload("dev-h2d", addressless_text) == 0);
    CHECK(addressless_text == addressless);

    const std::string null_row_tray =
        R"({"print":{"command":"extrusion_cali","sequence_id":"33","filaments":[{"ams_id":0,"slot_id":1,"tray_id":null}]}})";
    std::string null_row_text = null_row_tray;
    CHECK(h2d.prepare_outgoing_payload("dev-h2d", null_row_text) < 0);
    CHECK(null_row_text == null_row_tray);

    const std::string string_row_tray =
        R"({"print":{"command":"extrusion_cali_set","sequence_id":"34","filaments":[{"ams_id":0,"slot_id":1,"tray_id":"2"}]}})";
    std::string string_row_text = string_row_tray;
    CHECK(h2d.prepare_outgoing_payload("dev-h2d", string_row_text) < 0);
    CHECK(string_row_text == string_row_tray);

    const std::string null_top_tray =
        R"({"print":{"command":"flowrate_cali","sequence_id":"35","tray_id":null,"ams_id":0,"slot_id":1,"filaments":[{"ams_id":0,"slot_id":1}]}})";
    std::string null_top_text = null_top_tray;
    CHECK(h2d.prepare_outgoing_payload("dev-h2d", null_top_text) < 0);
    CHECK(null_top_text == null_top_tray);

    const std::string static_null_tray =
        R"({"print":{"command":"extrusion_cali","filaments":[{"ams_id":0,"slot_id":1,"tray_id":null}]}})";
    CHECK(BBLPrinterAgent::from_orca_payload(static_null_tray) == static_null_tray);
}

TEST_CASE("Outgoing canonical calibration payloads reject missing topology without changing the payload",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;

    const std::string table =
        R"({"print":{"command":"extrusion_cali_set","sequence_id":"24","filaments":[{"ams_id":0,"slot_id":1,"cali_idx":-1}]}})";
    std::string table_payload = table;
    CHECK(bbl.prepare_outgoing_payload("dev-no-topology", table_payload) < 0);
    CHECK(table_payload == table);

    const std::string select =
        R"({"print":{"command":"extrusion_cali_sel","sequence_id":"25","ams_id":0,"slot_id":1,"cali_idx":-1}})";
    std::string select_payload = select;
    CHECK(bbl.prepare_outgoing_payload("dev-no-topology", select_payload) < 0);
    CHECK(select_payload == select);

    const std::string flow =
        R"({"print":{"command":"flowrate_cali","sequence_id":"26","ams_id":0,"slot_id":1,"filaments":[{"ams_id":0,"slot_id":1}]}})";
    std::string flow_payload = flow;
    CHECK(bbl.prepare_outgoing_payload("dev-no-topology", flow_payload) < 0);
    CHECK(flow_payload == flow);
}

TEST_CASE("Outgoing calibration resolution is scoped to the addressed printer",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent bbl;
    ingest_report(bbl, "dev-a2l", "bambu-a2l-ams-lite-and-ht");
    ingest_report(bbl, "dev-p1s", "bambu-p1s-ams");

    json print{{"command", "extrusion_cali"}, {"sequence_id", "27"},
               {"filaments", json::array({{{"ams_id", 16}, {"slot_id", 2}}})}};
    const std::string original = json{{"print", print}}.dump();

    std::string a2l_payload = original;
    REQUIRE(bbl.prepare_outgoing_payload("dev-a2l", a2l_payload) == 0);
    CHECK(json::parse(a2l_payload).at("print").at("filaments").at(0).at("tray_id") == 26);

    std::string p1s_payload = original;
    CHECK(bbl.prepare_outgoing_payload("dev-p1s", p1s_payload) < 0);
    CHECK(p1s_payload == original);
}

TEST_CASE("Outbound airflow commands translate to the legacy air duct form", "[BambuFilamentIds][BambuOutbound]")
{
    const auto [mode, expected_id] = GENERATE(table<std::string, int>({
        {"cooling", 0},
        {"heating", 1},
        {"exhaust", 2},
        {"full_cooling", 3},
    }));
    INFO("mode=" << mode);

    json print{{"command", "set_airflow"}, {"sequence_id", "42"}, {"mode", mode}};
    const json out = json::parse(BBLPrinterAgent::from_orca_payload(json{{"print", print}}.dump())).at("print");
    CHECK(out.at("command") == "set_airduct");
    CHECK(out.at("modeId") == expected_id);
    CHECK(out.at("submode") == -1);
    CHECK(out.at("sequence_id") == "42");
    CHECK_FALSE(out.contains("mode"));
    CHECK_FALSE(out.contains("cooling_filter_enabled"));

    json enabled = print;
    enabled["cooling_filter_enabled"] = true;
    const std::string enabled_text = json{{"print", enabled}}.dump();
    if (mode == "cooling") {
        const json enabled_out = json::parse(BBLPrinterAgent::from_orca_payload(enabled_text)).at("print");
        CHECK(enabled_out.at("command") == "set_airduct");
        CHECK(enabled_out.at("modeId") == 0);
        CHECK(enabled_out.at("submode") == 1);
        CHECK(enabled_out.at("sequence_id") == "42");
        CHECK_FALSE(enabled_out.contains("cooling_filter_enabled"));

        json disabled = print;
        disabled["cooling_filter_enabled"] = false;
        const json disabled_out =
            json::parse(BBLPrinterAgent::from_orca_payload(json{{"print", disabled}}.dump())).at("print");
        CHECK(disabled_out.at("submode") == 0);
    } else {
        // Filter selection is invalid outside cooling mode: leave the request untranslated.
        CHECK(BBLPrinterAgent::from_orca_payload(enabled_text) == enabled_text);
    }

    // A command that cannot name a legacy mode is left untouched.
    const std::string bad_mode = R"({"print":{"command":"set_airflow","mode":"warm","sequence_id":"43"}})";
    CHECK(BBLPrinterAgent::from_orca_payload(bad_mode) == bad_mode);
    const std::string missing_mode = R"({"print":{"command":"set_airflow","sequence_id":"44"}})";
    CHECK(BBLPrinterAgent::from_orca_payload(missing_mode) == missing_mode);
    const std::string bad_filter = R"({"print":{"command":"set_airflow","mode":"cooling","cooling_filter_enabled":"yes","sequence_id":"45"}})";
    CHECK(BBLPrinterAgent::from_orca_payload(bad_filter) == bad_filter);

    // The printer's legacy air-duct ack translates back to the canonical command and keeps the
    // normalized outcome fields, in both the stateless and session reply paths.
    const std::string ack =
        R"({"print":{"command":"set_airduct","sequence_id":46,"modeId":0,"submode":1,"result":0}})";
    const json stateless_ack = json::parse(BBLPrinterAgent::to_orca_payload(ack)).at("print");
    CHECK(stateless_ack.at("command") == "set_airflow");
    CHECK_FALSE(stateless_ack.contains("modeId"));
    CHECK_FALSE(stateless_ack.contains("submode"));
    CHECK(stateless_ack.at("sequence_id") == "46");
    CHECK(stateless_ack.at("result") == 0);

    const std::string failed_ack =
        R"({"print":{"command":"set_airduct","sequence_id":47,"modeId":1,"submode":-1,"result":"fail","reason":"unsupported","err_code":1234}})";
    const json failed_out = json::parse(BBLPrinterAgent::to_orca_payload(failed_ack)).at("print");
    CHECK(failed_out.at("command") == "set_airflow");
    CHECK_FALSE(failed_out.contains("modeId"));
    CHECK_FALSE(failed_out.contains("submode"));
    CHECK(failed_out.at("sequence_id") == "47");
    CHECK(failed_out.at("result") == -1);
    CHECK(failed_out.at("reason") == "unsupported");
    CHECK(failed_out.at("err_code") == 1234);

    BBLPrinterAgent bbl;
    const auto      session_result = bbl.ingest_opcp("dev-ack", "lan", ack);
    REQUIRE(session_result.envelopes.size() == 1);
    const json session_ack = json::parse(session_result.envelopes.front()).at("print");
    CHECK(session_ack == stateless_ack);
}

TEST_CASE("Outgoing airflow preparation rejects invalid and unsupported filter requests",
          "[BambuFilamentIds][BambuOutbound]")
{
    BBLPrinterAgent bbl;

    // A mode change that carries no filter request needs no manifest context.
    std::string heating = R"({"print":{"command":"set_airflow","mode":"heating","sequence_id":"50"}})";
    REQUIRE(bbl.prepare_outgoing_payload("dev-h2c", heating) == 0);
    const json heating_out = json::parse(heating).at("print");
    CHECK(heating_out.at("command") == "set_airduct");
    CHECK(heating_out.at("modeId") == 1);
    CHECK(heating_out.at("submode") == -1);

    // Filter selection outside cooling mode or with a non-boolean value is rejected before sending.
    const std::string non_cooling =
        R"({"print":{"command":"set_airflow","mode":"heating","cooling_filter_enabled":true,"sequence_id":"51"}})";
    std::string payload = non_cooling;
    CHECK(bbl.prepare_outgoing_payload("dev-h2c", payload) < 0);
    CHECK(payload == non_cooling);

    const std::string non_bool =
        R"({"print":{"command":"set_airflow","mode":"cooling","cooling_filter_enabled":"yes","sequence_id":"52"}})";
    payload = non_bool;
    CHECK(bbl.prepare_outgoing_payload("dev-h2c", payload) < 0);
    CHECK(payload == non_bool);

    // Without a manifest flag or translated status fun bit, an explicit filter request is rejected
    // rather than forwarded.
    const std::string cooling_filter =
        R"({"print":{"command":"set_airflow","mode":"cooling","cooling_filter_enabled":true,"sequence_id":"53"}})";
    payload = cooling_filter;
    CHECK(bbl.prepare_outgoing_payload("dev-h2c", payload) < 0);
    CHECK(payload == cooling_filter);

    const auto manifest_reply = bbl.ingest_opcp(
        "dev-h2c", "lan",
        json{{"info",
              {{"command", "get_capabilities"},
               {"result", 0},
               {"capabilities", {{"flags", {{"support_cooling_filter", true}}}}}}}}.dump());
    REQUIRE(manifest_reply.accepted);
    payload = cooling_filter;
    REQUIRE(bbl.prepare_outgoing_payload("dev-h2c", payload) == 0);
    const json enabled_out = json::parse(payload).at("print");
    CHECK(enabled_out.at("command") == "set_airduct");
    CHECK(enabled_out.at("modeId") == 0);
    CHECK(enabled_out.at("submode") == 1);
    CHECK_FALSE(enabled_out.contains("cooling_filter_enabled"));

    const std::string filter_off =
        R"({"print":{"command":"set_airflow","mode":"cooling","cooling_filter_enabled":false,"sequence_id":"54"}})";
    payload = filter_off;
    REQUIRE(bbl.prepare_outgoing_payload("dev-h2c", payload) == 0);
    CHECK(json::parse(payload).at("print").at("submode") == 0);
}

TEST_CASE("Translated H2C cooling filter support sends set_airflow filter changes",
          "[BambuFilamentIds][BambuOutbound]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent               bbl;
    ingest_report(bbl, "dev-h2c", "bambu-h2c-four-ams-and-ht");

    const auto ctx = bbl.opcp_adapter()->outgoing_context("dev-h2c");
    CHECK(ctx.cooling_filter_supported);

    const std::string cooling_filter =
        R"({"print":{"command":"set_airflow","mode":"cooling","cooling_filter_enabled":true,"sequence_id":"60"}})";
    std::string payload = cooling_filter;
    REQUIRE(bbl.prepare_outgoing_payload("dev-h2c", payload) == 0);
    const json enabled_out = json::parse(payload).at("print");
    CHECK(enabled_out.at("command") == "set_airduct");
    CHECK(enabled_out.at("modeId") == 0);
    CHECK(enabled_out.at("submode") == 1);
    CHECK_FALSE(enabled_out.contains("cooling_filter_enabled"));

    const std::string filter_off =
        R"({"print":{"command":"set_airflow","mode":"cooling","cooling_filter_enabled":false,"sequence_id":"61"}})";
    payload = filter_off;
    REQUIRE(bbl.prepare_outgoing_payload("dev-h2c", payload) == 0);
    const json disabled_out = json::parse(payload).at("print");
    CHECK(disabled_out.at("command") == "set_airduct");
    CHECK(disabled_out.at("modeId") == 0);
    CHECK(disabled_out.at("submode") == 0);

    const std::string heating_filter =
        R"({"print":{"command":"set_airflow","mode":"heating","cooling_filter_enabled":true,"sequence_id":"62"}})";
    payload = heating_filter;
    CHECK(bbl.prepare_outgoing_payload("dev-h2c", payload) < 0);
    CHECK(payload == heating_filter);

    const std::string exhaust_filter =
        R"({"print":{"command":"set_airflow","mode":"exhaust","cooling_filter_enabled":false,"sequence_id":"63"}})";
    payload = exhaust_filter;
    CHECK(bbl.prepare_outgoing_payload("dev-h2c", payload) < 0);
    CHECK(payload == exhaust_filter);
}

TEST_CASE("Explicit native manifest flags win over derived BBL capability defaults",
          "[BambuFilamentIds][BambuProjection]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent               bbl;

    const auto manifest_reply = bbl.ingest_opcp(
        "dev-native-flags", "lan",
        json{{"info",
              {{"command", "get_capabilities"},
               {"result", 0},
               {"capabilities",
                {{"flags",
                  {{"support_airflow_control", false},
                   {"support_consistency_recovery", false},
                   {"support_cooling_filter", true},
                   {"support_filament_setting_while_printing", true},
                   {"support_filament_change_abort", false},
                   {"support_filament_32_colors", true}}}}}}}}.dump());
    REQUIRE(manifest_reply.accepted);

    ingest_status_projection(bbl, "dev-native-flags", json::parse(R"({
        "printer_type": "O1D",
        "fun": "400000000000",
        "device": {"airduct": {
            "modeCur": 0,
            "modeList": [{"modeId": 0, "ctrl": [], "off": []}],
            "parts": [{"id": 16, "func": 0, "state": 0, "range": 6553600}]
        }}
    })"));

    const json flags = manifest_flags(bbl, "dev-native-flags");
    CHECK(flags.at("support_airflow_control") == false);
    CHECK(flags.at("support_consistency_recovery") == false);
    CHECK(flags.at("support_cooling_filter") == true);
    CHECK(flags.at("support_filament_setting_while_printing") == true);
    CHECK(flags.at("support_filament_change_abort") == false);
    CHECK(flags.at("support_filament_32_colors") == true);

    // An explicit native false also wins over raw capability fields and the legacy fun bit.
    const auto native_false_reply = bbl.ingest_opcp(
        "dev-native-filter-off", "lan",
        json{{"info",
              {{"command", "get_capabilities"},
               {"result", 0},
               {"capabilities", {{"flags", {{"support_cooling_filter", false}}}}}}}}.dump());
    REQUIRE(native_false_reply.accepted);
    ingest_status_projection(bbl, "dev-native-filter-off", json::parse(R"({
        "printer_type": "O1D",
        "fun": "400000000000",
        "support_cooling_filter": true,
        "device": {"airduct": {
            "modeCur": 0,
            "modeList": [{"modeId": 0, "ctrl": [], "off": []}],
            "parts": [{"id": 16, "func": 0, "state": 0, "range": 6553600}]
        }}
    })"));
    CHECK(manifest_flags(bbl, "dev-native-filter-off").at("support_cooling_filter") == false);

    // Without a native manifest flag, status seeds the derived BBL flags.
    ingest_status_projection(bbl, "dev-status-filter", json{{"printer_type", "O1D"}, {"support_cooling_filter", true}});
    CHECK(flag_is_true(manifest_flags(bbl, "dev-status-filter"), "support_cooling_filter"));
}

TEST_CASE("Legacy air ducts project canonical airflow modes and advertise airflow control",
          "[BambuFilamentIds][BambuProjection]")
{
    const ScopedRepoResourcesDir repo_resources;

    BBLPrinterAgent h2d;
    ingest_report(h2d, "dev-h2d", "bambu-h2d-ams-and-ht");
    const auto h2d_projection = h2d.opcp_adapter()->projected_status("dev-h2d");
    REQUIRE(h2d_projection.has_value());
    const json& h2d_airflow = h2d_projection->at("device").at("airflow");
    CHECK(h2d_airflow.at("mode") == "heating");
    CHECK_FALSE(h2d_airflow.contains("cooling_filter_enabled"));
    REQUIRE(h2d_airflow.contains("modes"));
    // The fixed fans (packed part indices 1-3) stay canonical fan controls, while packed part 6 is
    // the non-fixed recirculation fan and is preserved with its cooling-mode off policy reference.
    REQUIRE(h2d_airflow.contains("parts"));
    REQUIRE(h2d_airflow.at("parts").size() == 1);
    CHECK(h2d_airflow.at("parts").at(0).at("id") == "part-0");
    CHECK(h2d_airflow.at("parts").at(0).at("kind") == "fan");
    CHECK(h2d_airflow.at("parts").at(0).at("function") == "recirculation");
    CHECK(h2d_airflow.at("parts").at(0).at("state_percent") == 100);
    const json& h2d_modes = h2d_airflow.at("modes");
    REQUIRE(h2d_modes.size() == 3);

    std::map<std::string, json> modes_by_name;
    for (const json& mode : h2d_modes) {
        const std::string name = mode.at("mode").get<std::string>();
        CHECK(modes_by_name.emplace(name, mode).second);
        CHECK(mode.at("manual_parts").is_array());
        CHECK(mode.at("off_parts").is_array());
        CHECK(mode.at("manual_parts").empty());
    }
    CHECK(modes_by_name.size() == 3);
    CHECK(modes_by_name.count("cooling") == 1);
    CHECK(modes_by_name.count("heating") == 1);
    CHECK(modes_by_name.count("exhaust") == 1);
    CHECK(modes_by_name.at("cooling").at("off_parts") == json::array({"part-0"}));
    CHECK(modes_by_name.at("heating").at("off_parts").empty());
    CHECK(modes_by_name.at("exhaust").at("off_parts").empty());

    const json h2d_flags = manifest_flags(h2d, "dev-h2d");
    CHECK(h2d_flags.at("support_consistency_recovery") == true);
    CHECK(h2d_flags.at("support_airflow_control") == true);
    CHECK_FALSE(flag_is_true(h2d_flags, "support_cooling_filter"));

    BBLPrinterAgent h2c;
    ingest_report(h2c, "dev-h2c", "bambu-h2c-four-ams-and-ht");
    const auto h2c_projection = h2c.opcp_adapter()->projected_status("dev-h2c");
    REQUIRE(h2c_projection.has_value());
    const json& h2c_airflow = h2c_projection->at("device").at("airflow");
    CHECK(h2c_airflow.at("mode") == "cooling");
    CHECK(h2c_airflow.at("cooling_filter_enabled") == false);
    REQUIRE(h2c_airflow.contains("parts"));
    REQUIRE(h2c_airflow.at("parts").size() == 1);
    CHECK(h2c_airflow.at("parts").at(0).at("id") == "part-0");
    CHECK(h2c_airflow.at("parts").at(0).at("kind") == "fan");
    CHECK(h2c_airflow.at("parts").at(0).at("function") == "recirculation");
    CHECK(h2c_airflow.at("parts").at(0).at("state_percent") == 0);
    REQUIRE(h2c_airflow.contains("modes"));
    REQUIRE(h2c_airflow.at("modes").size() == 3);
    std::map<std::string, json> h2c_modes_by_name;
    for (const json& mode : h2c_airflow.at("modes")) {
        const std::string name = mode.at("mode").get<std::string>();
        CHECK(h2c_modes_by_name.emplace(name, mode).second);
        CHECK(mode.at("manual_parts").empty());
        CHECK(mode.at("off_parts").is_array());
    }
    CHECK(h2c_modes_by_name.size() == 3);
    CHECK(h2c_modes_by_name.at("cooling").at("off_parts") == json::array({"part-0"}));
    CHECK(h2c_modes_by_name.at("heating").at("off_parts").empty());
    CHECK(h2c_modes_by_name.at("exhaust").at("off_parts").empty());
    CHECK(flag_is_true(manifest_flags(h2c, "dev-h2c"), "support_airflow_control"));
    // The H2C can exhaust outside, so its manifest offers the exhaust purification choice.
    CHECK(manifest_flags(h2c, "dev-h2c").at("support_air_purification") == 2);
    // The H2C's fun bit 46 advertises cooling-filter support, with filter-off readback from subMode.
    CHECK(flag_is_true(manifest_flags(h2c, "dev-h2c"), "support_cooling_filter"));

    // Non-standard actuator functions are projected, while fixed-fan references in the same mode
    // policies are dropped from the canonical parts and mode lists.
    BBLPrinterAgent actuator;
    const json actuator_airflow =
        ingest_status_projection(actuator, "dev-actuator", json::parse(R"({
            "printer_type": "O1D",
            "device": {"airduct": {
                "modeCur": 0,
                "modeList": [
                    {"modeId": 0, "ctrl": [16, 80], "off": [97]},
                    {"modeId": 1, "ctrl": [16], "off": [80]}
                ],
                "parts": [
                    {"id": 16, "func": 0, "state": 0, "range": 6553600},
                    {"id": 80, "func": 11, "state": 50, "range": 6553600},
                    {"id": 97, "func": 12, "state": 100, "range": 6553600}
                ]
            }}
        })")).at("device").at("airflow");
    REQUIRE(actuator_airflow.at("parts").size() == 2);
    CHECK(actuator_airflow.at("parts").at(0).at("function") == "filter");
    CHECK(actuator_airflow.at("parts").at(1).at("function") == "chamber_damper");
    REQUIRE(actuator_airflow.at("modes").size() == 2);
    const json& cooling_mode = actuator_airflow.at("modes").at(0);
    CHECK(cooling_mode.at("mode") == "cooling");
    CHECK(cooling_mode.at("manual_parts") == json::array({"part-0"}));
    CHECK(cooling_mode.at("off_parts") == json::array({"part-1"}));
    const json& heating_mode = actuator_airflow.at("modes").at(1);
    CHECK(heating_mode.at("mode") == "heating");
    CHECK(heating_mode.at("manual_parts").empty());
    CHECK(heating_mode.at("off_parts") == json::array({"part-0"}));

    BBLPrinterAgent a2l;
    ingest_report(a2l, "dev-a2l", "bambu-a2l-ams-lite-and-ht");
    const auto a2l_projection = a2l.opcp_adapter()->projected_status("dev-a2l");
    REQUIRE(a2l_projection.has_value());
    bool a2l_has_modes = false;
    if (const auto device_it = a2l_projection->find("device");
        device_it != a2l_projection->end() && device_it->is_object()) {
        if (const auto airflow_it = device_it->find("airflow");
            airflow_it != device_it->end() && airflow_it->is_object()) {
            const auto modes_it = airflow_it->find("modes");
            a2l_has_modes = modes_it != airflow_it->end() && modes_it->is_array() && !modes_it->empty();
        }
    }
    CHECK_FALSE(a2l_has_modes);
    const json a2l_flags = manifest_flags(a2l, "dev-a2l");
    CHECK(a2l_flags.at("support_consistency_recovery") == true);
    CHECK_FALSE(flag_is_true(a2l_flags, "support_airflow_control"));
}

TEST_CASE("Legacy airduct subMode projects cooling-filter readback only in cooling mode",
          "[BambuFilamentIds][BambuProjection]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent               bbl;

    const auto project = [&bbl](const std::string& dev_id, int mode_cur, const json& submode) {
        json device = json::parse(R"({
            "airduct": {
                "modeCur": 0,
                "modeList": [{"modeId": 0, "ctrl": [], "off": []}],
                "parts": [{"id": 16, "func": 0, "state": 0, "range": 6553600}]
            }
        })");
        device["airduct"]["modeCur"] = mode_cur;
        if (!submode.is_null())
            device["airduct"]["subMode"] = submode;
        return ingest_status_projection(bbl, dev_id, json{{"printer_type", "O1D"}, {"device", device}})
            .at("device")
            .at("airflow");
    };

    CHECK(project("dev-submode-on", 0, 1).at("cooling_filter_enabled") == true);
    CHECK(project("dev-submode-off", 0, 0).at("cooling_filter_enabled") == false);
    CHECK_FALSE(project("dev-submode-heating", 1, 1).contains("cooling_filter_enabled"));
    CHECK_FALSE(project("dev-submode-exhaust", 2, 0).contains("cooling_filter_enabled"));
    CHECK_FALSE(project("dev-submode-absent", 0, json()).contains("cooling_filter_enabled"));
    CHECK_FALSE(project("dev-submode-invalid", 0, 2).contains("cooling_filter_enabled"));
    CHECK_FALSE(project("dev-submode-string", 0, "1").contains("cooling_filter_enabled"));
}

TEST_CASE("Flat Bambu nozzle reports derive material and flow nozzle ids", "[BambuFilamentIds][BambuProjection]")
{
    const ScopedRepoResourcesDir repo_resources;

    BBLPrinterAgent a1;
    ingest_report(a1, "dev-a1", "bambu-a1-ams-lite");
    const auto a1_projection = a1.opcp_adapter()->projected_status("dev-a1");
    REQUIRE(a1_projection.has_value());
    const json& a1_nozzles = a1_projection->at("device").at("nozzle").at("info");
    REQUIRE(!a1_nozzles.empty());
    CHECK(a1_nozzles.at(0).at("type") == "HS00");
    CHECK(a1_nozzles.at(0).at("material") == "stainless_steel");
    CHECK(a1_nozzles.at(0).at("flow_class") == "standard");

    BBLPrinterAgent p1s;
    ingest_report(p1s, "dev-p1s", "bambu-p1s-ams");
    const auto p1s_projection = p1s.opcp_adapter()->projected_status("dev-p1s");
    REQUIRE(p1s_projection.has_value());
    const json& p1s_nozzles = p1s_projection->at("device").at("nozzle").at("info");
    REQUIRE(!p1s_nozzles.empty());
    CHECK(p1s_nozzles.at(0).at("type") == "HS00");
    CHECK(p1s_nozzles.at(0).at("material") == "stainless_steel");
    CHECK(p1s_nozzles.at(0).at("flow_class") == "standard");

    BBLPrinterAgent bbl;
    const auto nozzle = [&bbl](const char* dev_id, const json& fields, const char* printer_type = "N2S") {
        json print = fields;
        print["printer_type"] = printer_type;
        const json projection = ingest_status_projection(bbl, dev_id, print);
        return projection.at("device").at("nozzle").at("info").at(0);
    };
    const json high_flow =
        nozzle("dev-hf", json{{"nozzle_type", "stainless_steel"}, {"nozzle_diameter", "0.4"}, {"flag3", 1 << 10}});
    CHECK(high_flow.at("type") == "HH00");
    CHECK(high_flow.at("material") == "stainless_steel");
    CHECK(high_flow.at("flow_class") == "high_flow");
    const json p1s_high_flow =
        nozzle("dev-p1s-hf", json{{"nozzle_type", "stainless_steel"}, {"nozzle_diameter", "0.4"}, {"flag3", 1 << 10}}, "C12");
    CHECK(p1s_high_flow.at("type") == "HH00");
    CHECK(p1s_high_flow.at("material") == "stainless_steel");
    CHECK(p1s_high_flow.at("flow_class") == "high_flow");
    const json hardened =
        nozzle("dev-hardened", json{{"nozzle_type", "hardened_steel"}, {"nozzle_diameter", "0.4"}, {"flag3", 0}});
    CHECK(hardened.at("type") == "HS01");
    CHECK(hardened.at("material") == "hardened_steel");
    CHECK(hardened.at("flow_class") == "standard");
    const json tungsten =
        nozzle("dev-tungsten", json{{"nozzle_type", "tungsten_carbide"}, {"nozzle_diameter", "0.4"}, {"flag3", 0}});
    CHECK(tungsten.at("type") == "HS05");
    CHECK(tungsten.at("material") == "tungsten_carbide");
    CHECK(tungsten.at("flow_class") == "standard");
    const json brass =
        nozzle("dev-brass", json{{"nozzle_type", "brass"}, {"nozzle_diameter", "0.4"}, {"flag3", 1 << 10}});
    CHECK(brass.at("type") == "brass");
    CHECK(brass.at("material") == "brass");
    CHECK(brass.at("flow_class") == "high_flow");
    const json no_flag =
        nozzle("dev-no-flag", json{{"nozzle_type", "stainless_steel"}, {"nozzle_diameter", "0.4"}});
    CHECK(no_flag.at("type") == "stainless_steel");
    CHECK(no_flag.at("material") == "stainless_steel");
    CHECK_FALSE(no_flag.contains("flow_class"));
    const json unknown_flow =
        nozzle("dev-unknown-flow", json{{"nozzle_type", "stainless_steel"}, {"nozzle_diameter", "0.4"}, {"flag3", 2 << 10}});
    CHECK(unknown_flow.at("type") == "stainless_steel");
    CHECK(unknown_flow.at("material") == "stainless_steel");
    CHECK_FALSE(unknown_flow.contains("flow_class"));
    const json e3d =
        nozzle("dev-e3d", json{{"nozzle_type", "E3D"}, {"nozzle_diameter", "0.4"}, {"flag3", 0}});
    CHECK(e3d.at("type") == "N/A");
    CHECK_FALSE(e3d.contains("material"));
    CHECK(e3d.at("flow_class") == "standard");
}

TEST_CASE("Nested Bambu nozzle reports preserve canonical fields and normalize the type",
          "[BambuFilamentIds][BambuProjection]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent               bbl;
    json                          print = {
        {"printer_type", "N2S"},
        {"nozzle_temper", 25},
        {"nozzle_target_temper", 0},
        {"device", {{"nozzle", {{"info", json::array({
            {{"id", 0}, {"diameter", 0.4}, {"type", "HS01"}, {"material", "hardened_steel"}, {"flow_class", "tpu_high_flow"}},
            {{"id", 1}, {"diameter", 0.4}, {"type", "HS01"}, {"material", "stainless_steel"}, {"flow_class", "high_flow"}},
            {{"id", 2}, {"diameter", 0.4}, {"type", "HS01"}, {"material", "brass"}, {"flow_class", "high_flow"}},
            {{"id", 3}, {"diameter", 0.4}, {"type", "HH01"}, {"material", nullptr}, {"flow_class", nullptr}},
            {{"id", 4}, {"diameter", 0.4}, {"type", "HA00"}},
            {{"id", 5}, {"diameter", 0.4}, {"type", "HS01"}, {"material", "titanium"}, {"flow_class", "low_flow"}},
            {{"id", 6}, {"diameter", 0.4}, {"type", "HH01"}, {"material", nullptr}},
            {{"id", 7}, {"diameter", 0.4}, {"type", "HU01"}, {"material", "hardened_steel"}},
            {{"id", 8}, {"diameter", 0.4}, {"type", "HB01"}, {"material", "hardened_steel"}},
            {{"id", 9}, {"diameter", 0.4}, {"type", "HS01"}, {"material", "brass"}},
            {{"id", 10}, {"diameter", 0.4}, {"type", "HS01"}, {"flow_class", "high_flow"}},
        })}}}}}};
    const json projection = ingest_status_projection(bbl, "dev-nested", print);
    const json& info = projection.at("device").at("nozzle").at("info");
    REQUIRE(info.size() == 11);
    CHECK(info.at(0).at("type") == "HH01");
    CHECK(info.at(0).at("material") == "hardened_steel");
    CHECK(info.at(0).at("flow_class") == "tpu_high_flow");
    CHECK(info.at(1).at("type") == "HH00");
    CHECK(info.at(1).at("material") == "stainless_steel");
    CHECK(info.at(1).at("flow_class") == "high_flow");
    CHECK(info.at(2).at("type") == "brass");
    CHECK(info.at(2).at("material") == "brass");
    CHECK(info.at(2).at("flow_class") == "high_flow");
    CHECK(info.at(3).at("type") == "N/A");
    REQUIRE(info.at(3).contains("material"));
    REQUIRE(info.at(3).contains("flow_class"));
    CHECK(info.at(3).at("material").is_null());
    CHECK(info.at(3).at("flow_class").is_null());
    CHECK(info.at(4).at("type") == "HA00");
    CHECK_FALSE(info.at(4).contains("material"));
    CHECK_FALSE(info.at(4).contains("flow_class"));
    CHECK(info.at(5).at("type") == "N/A");
    CHECK(info.at(5).at("material") == "titanium");
    CHECK(info.at(5).at("flow_class") == "low_flow");
    CHECK(info.at(6).at("type") == "N/A");
    REQUIRE(info.at(6).contains("material"));
    CHECK(info.at(6).at("material").is_null());
    CHECK(info.at(6).at("flow_class") == "high_flow");
    CHECK(info.at(7).at("type") == "HH01");
    CHECK(info.at(7).at("material") == "hardened_steel");
    CHECK(info.at(7).at("flow_class") == "tpu_high_flow");
    CHECK(info.at(8).at("type") == "HH01");
    CHECK(info.at(8).at("material") == "hardened_steel");
    CHECK(info.at(8).at("flow_class") == "e3d_high_flow");
    CHECK(info.at(9).at("type") == "brass");
    CHECK(info.at(9).at("material") == "brass");
    CHECK(info.at(9).at("flow_class") == "standard");
    CHECK(info.at(10).at("type") == "HH01");
    CHECK_FALSE(info.at(10).contains("material"));
    CHECK(info.at(10).at("flow_class") == "high_flow");
}

TEST_CASE("Chamber temperatures are projected only for printers with a chamber sensor",
          "[BambuFilamentIds][BambuProjection]")
{
    const ScopedRepoResourcesDir repo_resources;

    BBLPrinterAgent bbl;
    const auto omit_chamber = [&bbl](const char* dev_id, const char* fixture) {
        ingest_report(bbl, dev_id, fixture);
        const auto projection = bbl.opcp_adapter()->projected_status(dev_id);
        REQUIRE(projection.has_value());
        CHECK_FALSE(projection->contains("chamber_temper"));
        CHECK_FALSE(projection->contains("ctt"));
    };
    omit_chamber("dev-a1", "bambu-a1-ams-lite");
    omit_chamber("dev-a2l", "bambu-a2l-ams-lite-and-ht");
    omit_chamber("dev-p1s", "bambu-p1s-ams");

    BBLPrinterAgent h2d;
    ingest_report(h2d, "dev-h2d", "bambu-h2d-ams-and-ht");
    const auto h2d_projection = h2d.opcp_adapter()->projected_status("dev-h2d");
    REQUIRE(h2d_projection.has_value());
    CHECK(h2d_projection->at("chamber_temper") == 48);
    CHECK(h2d_projection->at("ctt") == 60);

    BBLPrinterAgent x1;
    ingest_report(x1, "dev-x1", "bambu-x1c-three-ams-and-ht");
    const auto x1_projection = x1.opcp_adapter()->projected_status("dev-x1");
    REQUIRE(x1_projection.has_value());
    CHECK(x1_projection->at("chamber_temper") == 25);
    CHECK(x1_projection->at("ctt") == 0);
}

TEST_CASE("Material-less external slots project as unknown while AMS empty stays canonical",
          "[BambuFilamentIds][BambuProjection]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent               bbl;

    const json projection = ingest_status_projection(bbl, "dev-slots", json::parse(R"({
        "printer_type": "O1D",
        "device": {"extruder": {"state": 2, "info": [{"id": 0}, {"id": 1}]}},
        "ams": {"ams": [{"id": "0", "tray": [
            {"id": "0", "tray_type": "", "tray_info_idx": "", "tray_color": "00000000",
             "nozzle_temp_min": "0", "nozzle_temp_max": "0", "tag_uid": "0000000000000000"},
            {"id": "1"},
            {"id": "2", "state": 0},
            {"id": "3", "state": 0, "tray_type": "PLA", "tray_info_idx": "GFA00",
             "tray_color": "FF0000FF"}
        ]}]},
        "vir_slot": [{"id": "254", "tray_type": "", "tray_info_idx": "", "tray_color": "00000000",
                      "nozzle_temp_min": "0", "nozzle_temp_max": "0", "tag_uid": "0000000000000000",
                      "rfid_state": "reading"}],
        "vt_tray": {"id": "255", "tray_type": "", "tray_info_idx": "", "tray_color": "00000000",
                    "nozzle_temp_min": "0", "nozzle_temp_max": "0", "tag_uid": "0000000000000000"}
    })"));

    const json& unit_trays = projection.at("ams").at("ams").at(0).at("tray");
    const json& empty_ams = unit_trays.at(0);
    CHECK(empty_ams.at("tray_type") == "");
    CHECK(empty_ams.at("tray_info_idx") == "");
    CHECK(empty_ams.at("tray_color") == "00000000");
    CHECK(empty_ams.at("nozzle_temp_min") == "0");
    CHECK(empty_ams.at("nozzle_temp_max") == "0");
    CHECK(empty_ams.at("tag_uid") == "0000000000000000");
    CHECK(empty_ams.at("setting_id") == "");
    CHECK_FALSE(empty_ams.contains("tray_slot_placeholder"));

    // A bare material-less AMS record with no explicit empty signal is an unknown id, not an
    // empty slot. State 0 is an explicit empty signal and keeps the canonical empty record.
    CHECK(unit_trays.at(1) == json{{"id", "1"}});
    CHECK(unit_trays.at(2).at("tray_type") == "");
    CHECK(unit_trays.at(2).at("tray_info_idx") == "");
    CHECK(unit_trays.at(2).at("tray_color") == "00000000");
    CHECK(unit_trays.at(2).at("nozzle_temp_min") == "0");
    CHECK(unit_trays.at(2).at("nozzle_temp_max") == "0");
    CHECK(unit_trays.at(2).at("tag_uid") == "0000000000000000");
    CHECK(unit_trays.at(2).at("setting_id") == "");
    CHECK(unit_trays.at(3).at("tray_type") == "");
    CHECK(unit_trays.at(3).at("tray_info_idx") == "");
    CHECK(unit_trays.at(3).at("tray_color") == "00000000");
    CHECK(unit_trays.at(3).at("setting_id") == "");

    const json& external = projection.at("vir_slot");
    REQUIRE(external.size() == 2);
    const json* rfid_slot  = nullptr;
    const json* plain_slot = nullptr;
    for (const json& slot : external) {
        if (slot.at("id") == "254")
            rfid_slot = &slot;
        else if (slot.at("id") == "255")
            plain_slot = &slot;
    }
    REQUIRE(rfid_slot != nullptr);
    REQUIRE(plain_slot != nullptr);
    CHECK(*rfid_slot == json{{"id", "254"}, {"rfid_state", "reading"}});
    CHECK(*plain_slot == json{{"id", "255"}});

    // A printer that reports no external holder gets no external slots: holders are not
    // synthesized for tools the report does not mention.
    const json no_external = ingest_status_projection(bbl, "dev-no-external", json::parse(R"({
        "printer_type": "N2S",
        "ams": {"ams": []}
    })"));
    CHECK(no_external.at("vir_slot") == json::array());
    CHECK(no_external.contains("ams"));

    // A sparse report keeps only the holders it names; the unreported tool's holder is not added,
    // and no empty ams container is invented for a report that did not carry one.
    const json sparse = ingest_status_projection(bbl, "dev-sparse", json::parse(R"({
        "printer_type": "O1D",
        "device": {"extruder": {"state": 2, "info": [{"id": 0}, {"id": 1}]}},
        "vir_slot": [{"id": "255"}]
    })"));
    CHECK(sparse.at("vir_slot") == json::array({json{{"id", "255"}}}));
    CHECK_FALSE(sparse.contains("ams"));
}

TEST_CASE("External material-less slots keep the placeholder marker and vt_tray keeps its holder",
          "[BambuFilamentIds][BambuProjection]")
{
    const ScopedRepoResourcesDir repo_resources;
    const std::string             pla = orca_id_of("GFA00");
    BBLPrinterAgent               bbl;

    const json projection = ingest_status_projection(bbl, "dev-external", json::parse(R"({
        "printer_type": "O1D",
        "device": {"extruder": {"state": 2, "info": [{"id": 0}, {"id": 1}]}},
        "vir_slot": [
            {"id": "254", "tray_slot_placeholder": "1", "rfid_state": "done"},
            {"id": "239", "tray_type": "PLA", "tray_info_idx": "GFA00", "tray_color": "FF0000FF"}
        ],
        "vt_tray": {"tray_type": "PLA", "tray_info_idx": "GFA00", "tray_color": "FF0000FF",
                    "nozzle_temp_min": "190", "nozzle_temp_max": "220",
                    "tag_uid": "0000000000000000"}
    })"));

    const json& external = projection.at("vir_slot");
    REQUIRE(external.size() == 2);
    const json* placeholder_slot = nullptr;
    const json* main_slot        = nullptr;
    for (const json& slot : external) {
        if (slot.at("id") == "254")
            placeholder_slot = &slot;
        else if (slot.at("id") == "255")
            main_slot = &slot;
    }
    REQUIRE(placeholder_slot != nullptr);
    REQUIRE(main_slot != nullptr);
    CHECK(*placeholder_slot == json{{"id", "254"}, {"rfid_state", "done"}, {"tray_slot_placeholder", "1"}});
    CHECK(main_slot->at("tray_type") == "PLA");
    CHECK(main_slot->at("tray_info_idx") == pla);
    CHECK(main_slot->at("tray_color") == "FF0000FF");
    CHECK_FALSE(main_slot->contains("tray_slot_placeholder"));

    // A legacy vt_tray id outside the canonical external range is still the tool-0 holder.
    const json legacy = ingest_status_projection(bbl, "dev-legacy-vt", json::parse(R"({
        "printer_type": "O1D",
        "vt_tray": {"id": "12", "tray_type": "PLA", "tray_info_idx": "GFA00",
                    "tray_color": "FF0000FF"}
    })"));
    REQUIRE(legacy.at("vir_slot").size() == 1);
    CHECK(legacy.at("vir_slot").at(0).at("id") == "255");
    CHECK(legacy.at("vir_slot").at(0).at("tray_type") == "PLA");
}

TEST_CASE("Populated projected trays omit missing or invalid color so they are not ready",
          "[BambuFilamentIds][BambuProjection]")
{
    const ScopedRepoResourcesDir repo_resources;
    BBLPrinterAgent               bbl;

    const json projection = ingest_status_projection(bbl, "dev-color", json::parse(R"({
        "printer_type": "O1D",
        "ams": {"ams": [{"id": "0", "tray": [
            {"id": "0", "tray_type": "PLA", "tray_info_idx": "GFA00"},
            {"id": "1", "tray_type": "PLA", "tray_info_idx": "GFA00", "tray_color": "NOTHEX!!"},
            {"id": "2", "tray_type": "PLA", "tray_info_idx": "GFA00", "tray_color": "FF0000FF"}
        ]}]}
    })"));

    const json& trays = projection.at("ams").at("ams").at(0).at("tray");
    REQUIRE(trays.size() == 3);
    CHECK_FALSE(trays.at(0).contains("tray_color"));
    CHECK_FALSE(trays.at(1).contains("tray_color"));
    CHECK(trays.at(2).at("tray_color") == "FF0000FF");
}
