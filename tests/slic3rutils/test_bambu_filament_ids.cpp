#include <catch2/catch_all.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "catch2/catch_message.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/BBLPrinterAgent.hpp"
#include "slic3r/Utils/OrcaPrinterAgent.hpp"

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
    boost::nowide::ifstream file(std::string(TEST_DATA_DIR) + "/device_reports/" + name + ".json");
    REQUIRE(file.good());
    json report;
    file >> report;
    if (report.contains("printer_type") && report.at("printer_type").is_string())
        bbl.set_device_identity(dev_id, report.at("printer_type").get<std::string>());
    for (const json& message : report.at("messages")) {
        const auto result = bbl.ingest_opcp(dev_id, "lan", message.dump());
        REQUIRE(result.status == 0);
        REQUIRE(result.accepted);
    }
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

TEST_CASE("Outgoing calibration rows resolve tray ids from recorded Bambu printer topology",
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
    CHECK(main_slot->at("tray_info_idx") == "GFA00");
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
