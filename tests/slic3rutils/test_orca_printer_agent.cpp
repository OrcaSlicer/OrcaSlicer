#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cstddef>
#include <libslic3r/ProjectTask.hpp>
#include <slic3r/GUI/FilamentMappingUtils.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/OrcaCloudPrintError.hpp>
#include <slic3r/Utils/OrcaCloudServiceAgent.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>

#include "catch2/matchers/catch_matchers.hpp"
#include "orca_cloud_test_utils.hpp"
#include "orca_mqtt_mock_broker.hpp"
#include "test_utils.hpp"

#include <algorithm>
#include <atomic>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <slic3r/Utils/bambu_networking.hpp>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using Slic3r::OrcaPrinterAgent;

namespace {
// Probe exposes the protected internals the tests drive.
struct Probe : OrcaPrinterAgent {
    using OrcaPrinterAgent::OrcaPrinterAgent;
    using OrcaPrinterAgent::deliver_to_sink;
    using OrcaPrinterAgent::parse_lan_endpoint;
    using OrcaPrinterAgent::make_lan_client_id;
    using OrcaPrinterAgent::lan_connection_target;
    using OrcaPrinterAgent::resolve_upload_origin;
    using OrcaPrinterAgent::build_filament_mapping;
    using OrcaPrinterAgent::build_gcode_file_payload;
    using OrcaPrinterAgent::prepare_outgoing_request;
    using OrcaPrinterAgent::parse_files_list_reply;
    using OrcaPrinterAgent::parse_files_space_reply;
    using OrcaPrinterAgent::parse_files_metadata_reply;
    using OrcaPrinterAgent::parse_files_thumbnail_reply;
    using OrcaPrinterAgent::try_consume_files_reply;
    using OrcaPrinterAgent::wait_for_lan_session;
};

// Records the one completion of a registered files.* request.
struct FilesReplyProbe {
    int         calls     = 0;
    int         result    = 0;
    std::string payload;

    std::function<void(int, const std::string&)> callback()
    {
        return [this](int r, const std::string& p) {
            ++calls;
            result  = r;
            payload = p;
        };
    }
};

// Records the LAN connect statuses an agent reports, so a test can wait for one.
struct LocalConnectLog {
    std::mutex              mutex;
    std::condition_variable changed;
    std::vector<int>        statuses;

    void attach(OrcaPrinterAgent& agent)
    {
        agent.set_on_local_connect_fn([this](int status, std::string, std::string) {
            std::lock_guard<std::mutex> lock(mutex);
            statuses.push_back(status);
            changed.notify_all();
        });
    }
    bool wait(int status, int count)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(30), [&] { return std::count(statuses.begin(), statuses.end(), status) >= count; });
    }
};

// Connects agent to broker, then drops the session and keeps every reconnect failing.
void connect_then_lose_session(orca_mqtt_test::MockBroker& broker, OrcaPrinterAgent& agent, LocalConnectLog& log)
{
    log.attach(agent);
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(log.wait(Slic3r::ConnectStatusOk, 1));
    REQUIRE(broker.wait_subscribed("device/dev-1/report"));
    broker.set_close_on_accept(true);
    broker.drop_client();
    REQUIRE(log.wait(Slic3r::ConnectStatusLost, 1));
}
}

TEST_CASE("OrcaPrinterAgent forwards a status payload to on_message_fn", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    std::string got_id, got_payload;
    agent.set_on_message_fn([&](std::string id, std::string p){ got_id = std::move(id); got_payload = std::move(p); });
    agent.deliver_to_sink("dev-1", R"({"print":{"command":"push_status"}})", /*local=*/false);
    CHECK(got_id == "dev-1");
    CHECK(got_payload.find("push_status") != std::string::npos);
}

// The Cloud answers in the printer's place when it does not pass a command on. Such a frame
// must not reach the device layer, which would mark the offline printer online.
TEST_CASE("a cloud relay error is reported without reaching the message sink", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    int                 forwarded = 0;
    std::vector<std::pair<std::string, std::string>> relay_errors;
    agent.set_on_message_fn([&](std::string, std::string) { ++forwarded; });
    agent.set_on_relay_error_fn([&](std::string code, std::string command) {
        relay_errors.emplace_back(std::move(code), std::move(command));
    });

    agent.deliver_to_sink(
        "dev-relay-1",
        R"({"print":{"command":"pause","sequence_id":"1000000042","result":"fail","errno":-1,"reason":"Printer is offline.","relay_code":"CONNECTOR_OFFLINE"}})",
        /*local=*/false);
    CHECK(forwarded == 0);
    REQUIRE(relay_errors.size() == 1);
    CHECK(relay_errors[0].first == "CONNECTOR_OFFLINE");
    CHECK(relay_errors[0].second == "print.pause");
}

// pushing.* is the Cloud's own channel, and the cloud leg no longer publishes the probe:
// its refusal is swallowed without a notice to the user.
TEST_CASE("a cloud relay error for pushing is swallowed silently", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    int forwarded = 0;
    int relay_errors = 0;
    agent.set_on_message_fn([&](std::string, std::string) { ++forwarded; });
    agent.set_on_relay_error_fn([&](std::string, std::string) { ++relay_errors; });

    agent.deliver_to_sink(
        "dev-relay-1",
        R"({"pushing":{"command":"start","sequence_id":"20002","result":"fail","errno":-19,"reason":"reserved","relay_code":"VALIDATION_ERROR"}})",
        /*local=*/false);
    CHECK(forwarded == 0);
    CHECK(relay_errors == 0);
}

// Only the cloud leg carries relay replies: a LAN report is the printer's own message and is
// delivered unchanged, whatever fields it holds.
TEST_CASE("a LAN report carrying relay_code is forwarded unchanged", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    std::string got_payload;
    int relay_errors = 0;
    agent.set_on_local_message_fn([&](std::string, std::string p) { got_payload = std::move(p); });
    agent.set_on_relay_error_fn([&](std::string, std::string) { ++relay_errors; });

    const std::string frame = R"({"print":{"command":"pause","result":"success","relay_code":"CONNECTOR_OFFLINE"}})";
    agent.deliver_to_sink("dev-relay-1", frame, /*local=*/true);
    CHECK(got_payload == frame);
    CHECK(relay_errors == 0);
}

TEST_CASE("a malformed relay_code does not swallow a cloud report", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    std::string got_payload;
    int relay_errors = 0;
    agent.set_on_message_fn([&](std::string, std::string p) { got_payload = std::move(p); });
    agent.set_on_relay_error_fn([&](std::string, std::string) { ++relay_errors; });

    const std::string frame = R"({"print":{"command":"push_status","relay_code":""}})";
    agent.deliver_to_sink("dev-relay-1", frame, /*local=*/false);
    CHECK(got_payload == frame);
    CHECK(relay_errors == 0);
}

TEST_CASE("OrcaPrinterAgent stamps the get_capabilities nozzle diameter onto push_status frames", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    std::string last_payload;
    agent.set_on_message_fn([&](std::string, std::string p){ last_payload = std::move(p); });

    // Before any capabilities reply, a push_status frame is forwarded untouched.
    agent.deliver_to_sink("dev-1", R"({"print":{"command":"push_status","mc_percent":10}})", /*local=*/false);
    CHECK(last_payload.find("nozzle_diameter") == std::string::npos);

    // The get_capabilities reply is forwarded verbatim; its topology nozzle diameter
    // is cached for the device.
    agent.deliver_to_sink(
        "dev-1",
        R"({"info":{"command":"get_capabilities","capabilities":{"topology":{"tools":[{"id":"T0","nozzle":{"diameter_mm":0.4}}]}}}})",
        /*local=*/false);
    CHECK(last_payload.find("\"command\":\"get_capabilities\"") != std::string::npos);
    CHECK(last_payload.find("\"print\"") == std::string::npos);

    // Later push_status frames for that device get the cached diameter plus a neutral
    // nozzle_type, so MachineObject::parse_json's legacy nozzle parser can run.
    agent.deliver_to_sink("dev-1", R"({"print":{"command":"push_status","mc_percent":20}})", /*local=*/false);
    CHECK(last_payload.find("\"nozzle_diameter\":0.4") != std::string::npos);
    CHECK(last_payload.find("\"nozzle_type\":\"N/A\"") != std::string::npos);

    // A different device is unaffected.
    agent.deliver_to_sink("dev-2", R"({"print":{"command":"push_status"}})", /*local=*/false);
    CHECK(last_payload.find("nozzle_diameter") == std::string::npos);

    // A frame that already carries real nozzle data is not overridden.
    agent.deliver_to_sink("dev-1", R"({"print":{"command":"push_status","nozzle_diameter":0.6}})", /*local=*/false);
    CHECK(last_payload.find("\"nozzle_diameter\":0.6") != std::string::npos);
    CHECK(last_payload.find("N/A") == std::string::npos);
}

TEST_CASE("OrcaPrinterAgent owns connector capabilities and fails closed for AMS commands", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.deliver_to_sink("orca-caps", R"({
        "info": {
            "command": "get_capabilities",
            "supported_features": {"fms": true, "filament_slots": true, "filament_mapping": true},
            "supported_commands": ["print.ams_get_rfid"],
            "capabilities": {
                "protocol": {
                    "features": {"filament_mapping": true},
                    "supported_commands": ["print.ams_change_filament"]
                }
            }
        }
    })", false);

    CHECK(agent.supports_feature("orca-caps", "filament_mapping"));
    CHECK(agent.supports_command("orca-caps", "print.ams_filament_setting"));
    CHECK(agent.supports_command("orca-caps", "print.ams_change_filament"));
    CHECK(agent.supports_command("orca-caps", "print.ams_get_rfid"));
    CHECK_FALSE(agent.supports_command("orca-caps", "print.ams_control"));

    agent.deliver_to_sink("orca-caps", R"({
        "info": {
            "command": "get_capabilities",
            "supported_features": {"fms": false, "filament_slots": false, "filament_mapping": false},
            "supported_commands": ["print.ams_control"],
            "capabilities": {"protocol": {"features": {}, "supported_commands": []}}
        }
    })", false);

    CHECK_FALSE(agent.supports_feature("orca-caps", "filament_mapping"));
    CHECK_FALSE(agent.supports_command("orca-caps", "print.ams_filament_setting"));
    CHECK_FALSE(agent.supports_command("orca-caps", "print.ams_change_filament"));
    CHECK_FALSE(agent.supports_command("orca-caps", "print.ams_control"));
    CHECK_FALSE(agent.supports_command("orca-caps", "print.ams_calibrate"));
    CHECK(agent.supports_command("orca-caps", "print.gcode_file"));
}

// The Cloud print-job map rides print.project_file and is gated by its own manifest
// key; a connector may accept it there without accepting the LAN print.gcode_file field.
TEST_CASE("Cloud project_file_mapping is tracked apart from LAN filament_mapping", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");

    agent.deliver_to_sink("cloud-map", R"({
        "info": {
            "command": "get_capabilities",
            "supported_features": {"filament_mapping": false, "project_file_mapping": true},
            "capabilities": {"protocol": {"features": {}}}
        }
    })", false);
    CHECK_FALSE(agent.supports_feature("cloud-map", "filament_mapping"));
    CHECK(agent.supports_feature("cloud-map", "project_file_mapping"));

    // The copy under capabilities.protocol.features carries the same key.
    agent.deliver_to_sink("cloud-map", R"({
        "info": {
            "command": "get_capabilities",
            "supported_features": {"filament_mapping": true, "project_file_mapping": false},
            "capabilities": {"protocol": {"features": {"project_file_mapping": true}}}
        }
    })", false);
    CHECK(agent.supports_feature("cloud-map", "filament_mapping"));
    CHECK(agent.supports_feature("cloud-map", "project_file_mapping"));
}

TEST_CASE("OrcaPrinterAgent clears cached capabilities when a device is unbound", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.deliver_to_sink("orca-forget", R"({
        "info": {
            "command": "get_capabilities",
            "supported_features": {"filament_slots": true},
            "supported_commands": [],
            "capabilities": {"protocol": {"features": {}, "supported_commands": []}}
        }
    })", false);
    REQUIRE(agent.supports_command("orca-forget", "print.ams_filament_setting"));

    agent.unbind("orca-forget");
    CHECK_FALSE(agent.supports_command("orca-forget", "print.ams_filament_setting"));
}

TEST_CASE("OrcaPrinterAgent removes setting_id from AMS metadata and gates the request", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.deliver_to_sink("orca-ams-write", R"({
        "info": {
            "command": "get_capabilities",
            "supported_features": {"fms": false, "filament_slots": true},
            "supported_commands": [],
            "capabilities": {"protocol": {"features": {"filament_slots": true}, "supported_commands": []}}
        }
    })", false);

    const std::string request = R"({"print":{"command":"ams_filament_setting","sequence_id":"9","tray_info_idx":"GFL99","setting_id":"preset-setting"}})";
    std::string command;
    std::string prepared;
    CHECK(agent.prepare_outgoing_request("orca-ams-write", request, command, prepared) == BAMBU_NETWORK_SUCCESS);
    CHECK(command == "print.ams_filament_setting");
    const nlohmann::json parsed = nlohmann::json::parse(prepared);
    CHECK_FALSE(parsed["print"].contains("setting_id"));
    CHECK(parsed["print"]["tray_info_idx"] == "GFL99");

    agent.deliver_to_sink("orca-ams-write", R"({
        "info": {
            "command": "get_capabilities",
            "supported_features": {"filament_slots": false},
            "capabilities": {"protocol": {"features": {"filament_slots": false}}}
        }
    })", false);
    CHECK(agent.prepare_outgoing_request("orca-ams-write", request, command, prepared) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
}

TEST_CASE("OrcaPrinterAgent::parse_lan_endpoint", "[OrcaPrinterAgent]") {
    std::string h, p;
    REQUIRE(Probe::parse_lan_endpoint("192.168.1.9", h, p));
    CHECK(h == "192.168.1.9"); CHECK(p == "8280");
    REQUIRE(Probe::parse_lan_endpoint("http://host.local:9000/x", h, p));
    CHECK(h == "host.local"); CHECK(p == "9000");
    CHECK_FALSE(Probe::parse_lan_endpoint("", h, p));
}

TEST_CASE("OrcaPrinterAgent::parse_lan_endpoint distinguishes a default port from an explicit one", "[OrcaPrinterAgent]") {
    std::string h, p;
    bool explicit_port = false;
    REQUIRE(Probe::parse_lan_endpoint("192.168.1.9", h, p, &explicit_port));
    CHECK_FALSE(explicit_port);
    CHECK(p == "8280");

    explicit_port = false;
    REQUIRE(Probe::parse_lan_endpoint("host.local:9000", h, p, &explicit_port));
    CHECK(explicit_port);
    CHECK(p == "9000");
}

TEST_CASE("OrcaPrinterAgent::parse_lan_endpoint handles bracketed IPv6 literals", "[OrcaPrinterAgent]") {
    std::string h, p;
    bool explicit_port = false;

    REQUIRE(Probe::parse_lan_endpoint("[::1]", h, p, &explicit_port));
    CHECK(h == "[::1]");
    CHECK(p == "8280");
    CHECK_FALSE(explicit_port);

    explicit_port = false;
    REQUIRE(Probe::parse_lan_endpoint("[::1]:9000", h, p, &explicit_port));
    CHECK(h == "[::1]");
    CHECK(p == "9000");
    CHECK(explicit_port);

    explicit_port = false;
    REQUIRE(Probe::parse_lan_endpoint("https://[2001:db8::1]:8123/mqtt", h, p, &explicit_port));
    CHECK(h == "[2001:db8::1]");
    CHECK(p == "8123");
    CHECK(explicit_port);

    CHECK_FALSE(Probe::parse_lan_endpoint("[::1", h, p));
    CHECK_FALSE(Probe::parse_lan_endpoint("[::1]garbage", h, p));
}

TEST_CASE("OrcaPrinterAgent::resolve_upload_origin targets the requested printer", "[OrcaPrinterAgent]") {
    std::string origin;

    // A job with its own dev_ip uses that host and the default 8280 when no port is given.
    REQUIRE(Probe::resolve_upload_origin("192.168.1.20", false, "", "", "dev-1", origin));
    CHECK(origin == "http://192.168.1.20:8280");

    // An embedded port and an explicit scheme are preserved.
    REQUIRE(Probe::resolve_upload_origin("printer.local:9000", false, "", "", "dev-1", origin));
    CHECK(origin == "http://printer.local:9000");
    REQUIRE(Probe::resolve_upload_origin("https://printer.local", false, "", "", "dev-1", origin));
    CHECK(origin == "https://printer.local:8280");
    REQUIRE(Probe::resolve_upload_origin("printer.local", true, "", "", "dev-1", origin));
    CHECK(origin == "https://printer.local:8280");
    REQUIRE(Probe::resolve_upload_origin("http://printer.local", true, "", "", "dev-1", origin));
    CHECK(origin == "http://printer.local:8280");

    // A bracketed IPv6 host keeps its brackets and never gains a second port.
    REQUIRE(Probe::resolve_upload_origin("[::1]:9000", false, "", "", "dev-1", origin));
    CHECK(origin == "http://[::1]:9000");
    REQUIRE(Probe::resolve_upload_origin("[::1]", false, "dev-1", "wss://[::1]:8123/mqtt", "dev-1", origin));
    CHECK(origin == "https://[::1]:8123");

    // A bare host takes the live session's actual port when that session is the
    // requested printer.
    REQUIRE(Probe::resolve_upload_origin("printer.local", false, "dev-1", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:8123");

    // A matching session supplies the scheme too: TLS stays TLS even when the
    // pre-connect/flag value is false, and plain stays plain when it is true.
    REQUIRE(Probe::resolve_upload_origin("printer.local", false, "dev-1", "wss://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "https://printer.local:8123");
    REQUIRE(Probe::resolve_upload_origin("printer.local", true, "dev-1", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:8123");

    // An explicit target may upgrade a plain session, but must not downgrade a
    // matching TLS session: that would send the access code in clear.
    CHECK_FALSE(Probe::resolve_upload_origin("http://printer.local", false, "dev-1", "wss://printer.local:8123/mqtt", "dev-1", origin));
    CHECK_FALSE(Probe::resolve_upload_origin("http://printer.local:9000", false, "dev-1", "wss://printer.local:8123/mqtt", "dev-1", origin));
    REQUIRE(Probe::resolve_upload_origin("https://printer.local", false, "dev-1", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "https://printer.local:8123");
    REQUIRE(Probe::resolve_upload_origin("http://printer.local", false, "dev-1", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:8123");

    // A different printer's TLS session does not constrain an explicit target.
    REQUIRE(Probe::resolve_upload_origin("http://printer.local", false, "dev-2", "wss://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:8280");

    // A session that belongs to another printer must not supply its port, host or
    // scheme: the pre-connect MQTT flag is the only TLS source left.
    REQUIRE(Probe::resolve_upload_origin("printer.local", false, "dev-2", "wss://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:8280");
    REQUIRE(Probe::resolve_upload_origin("printer.local", true, "dev-2", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "https://printer.local:8280");

    // Without a dev_ip, only a session for the requested printer is usable.
    REQUIRE(Probe::resolve_upload_origin("", false, "dev-1", "wss://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "https://printer.local:8123");
    CHECK_FALSE(Probe::resolve_upload_origin("", false, "dev-2", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK_FALSE(Probe::resolve_upload_origin("", false, "", "", "dev-1", origin));
}

TEST_CASE("OrcaPrinterAgent::parse_files_space_reply reads a 64-bit free_bytes", "[OrcaPrinterAgent]") {
    std::uint64_t free_bytes = 0;

    REQUIRE(Probe::parse_files_space_reply(R"({"free_bytes": 123456})", free_bytes));
    CHECK(free_bytes == 123456u);
    REQUIRE(Probe::parse_files_space_reply(R"({"free_bytes": 5000000000})", free_bytes));
    CHECK(free_bytes == 5000000000ull);

    CHECK_FALSE(Probe::parse_files_space_reply("", free_bytes));
    CHECK_FALSE(Probe::parse_files_space_reply("not json", free_bytes));
    CHECK_FALSE(Probe::parse_files_space_reply("{}", free_bytes));
    CHECK_FALSE(Probe::parse_files_space_reply(R"({"free_bytes": -1})", free_bytes));
    CHECK_FALSE(Probe::parse_files_space_reply(R"({"free_bytes": "123"})", free_bytes));
    CHECK_FALSE(Probe::parse_files_space_reply(R"({"free_bytes": 1.5})", free_bytes));
    CHECK_FALSE(Probe::parse_files_space_reply("[]", free_bytes));
}

TEST_CASE("OrcaPrinterAgent::make_lan_client_id is stable and prefixed", "[OrcaPrinterAgent]") {
    const auto a = Probe::make_lan_client_id("dev-1");
    const auto b = Probe::make_lan_client_id("dev-1");
    CHECK(a == b);                                   // drawn once per process
    CHECK(a.rfind("orcaslicer-lan-dev-1-", 0) == 0);
}

TEST_CASE("OrcaPrinterAgent::parse_files_list_reply normalizes the MQTT entry fields", "[OrcaPrinterAgent]") {
    const std::vector<Slic3r::PrinterFileEntry> files = Probe::parse_files_list_reply(R"({
        "files": {
            "command": "list",
            "sequence_id": "70001",
            "result": "success",
            "entries": [
                {"name": "foo.gcode", "path": "sub/foo.gcode", "is_dir": false, "size": 1234, "modified": 1700000000.75},
                {"name": "bar.gcode", "path": "bar.gcode", "is_dir": false, "size": 7, "modified": 42}
            ]
        }
    })");
    REQUIRE(files.size() == 2);
    CHECK(files[0].path == "sub/foo.gcode");
    CHECK(files[0].name == "foo.gcode");
    CHECK(files[0].size == 1234);
    CHECK(files[0].modified == 1700000000);   // fractional seconds truncate
    CHECK(files[1].path == "bar.gcode");
    CHECK(files[1].name == "bar.gcode");
    CHECK(files[1].size == 7);
    CHECK(files[1].modified == 42);
}

TEST_CASE("OrcaPrinterAgent::parse_files_list_reply falls back to the name when path is absent", "[OrcaPrinterAgent]") {
    const std::vector<Slic3r::PrinterFileEntry> files =
        Probe::parse_files_list_reply(R"({"files": {"result": "success", "entries": [{"name": "solo.gcode"}]}})");
    REQUIRE(files.size() == 1);
    CHECK(files[0].path == "solo.gcode");
    CHECK(files[0].name == "solo.gcode");
    CHECK(files[0].size == 0);
    CHECK(files[0].modified == 0);
}

TEST_CASE("OrcaPrinterAgent::parse_files_list_reply skips directories and unusable entries", "[OrcaPrinterAgent]") {
    const std::vector<Slic3r::PrinterFileEntry> files = Probe::parse_files_list_reply(R"({
        "files": {
            "result": "success",
            "entries": [
                {"name": "sub", "path": "sub", "is_dir": true},
                {"path": "no-name.gcode"},
                {"name": ""},
                "not-an-object",
                {"name": "kept.gcode", "path": "kept.gcode"}
            ]
        }
    })");
    REQUIRE(files.size() == 1);
    CHECK(files[0].name == "kept.gcode");
    CHECK(files[0].path == "kept.gcode");
}

TEST_CASE("OrcaPrinterAgent::parse_files_list_reply rejects a malformed or empty reply", "[OrcaPrinterAgent]") {
    CHECK(Probe::parse_files_list_reply("not json").empty());
    CHECK(Probe::parse_files_list_reply(R"({"result": []})").empty());
    CHECK(Probe::parse_files_list_reply(R"({"files": {"entries": "nope"}})").empty());
}

TEST_CASE("OrcaPrinterAgent::parse_files_list_reply tolerates a non-boolean is_dir", "[OrcaPrinterAgent]") {
    const std::vector<Slic3r::PrinterFileEntry> files =
        Probe::parse_files_list_reply(R"({"files": {"result": "success", "entries": [{"name": "x.gcode", "is_dir": "yes"}]}})");
    REQUIRE(files.size() == 1);
    CHECK(files[0].name == "x.gcode");
}

TEST_CASE("OrcaPrinterAgent::parse_files_thumbnail_reply decodes the requested path's image and ignores others", "[OrcaPrinterAgent]") {
    const std::string payload = R"({
        "files": {
            "command": "thumbnails",
            "sequence_id": "1",
            "result": "success",
            "root": "gcodes",
            "items": [
                {"path": "a.gcode", "state": "none"},
                {"path": "b.gcode", "content_type": "image/png", "data": "aGk="}
            ]
        }
    })";
    CHECK(Probe::parse_files_thumbnail_reply(payload, "b.gcode") == "hi");   // aGk= is base64 "hi"
    CHECK(Probe::parse_files_thumbnail_reply(payload, "a.gcode").empty());   // state item carries no image
    CHECK(Probe::parse_files_thumbnail_reply(payload, "missing.gcode").empty());
}

TEST_CASE("OrcaPrinterAgent::parse_files_thumbnail_reply is empty for malformed or dataless replies", "[OrcaPrinterAgent]") {
    CHECK(Probe::parse_files_thumbnail_reply("not json", "x.gcode").empty());
    CHECK(Probe::parse_files_thumbnail_reply(R"({"files":{"items":"nope"}})", "x.gcode").empty());
    CHECK(Probe::parse_files_thumbnail_reply(
        R"({"files":{"items":[{"path": "x.gcode", "state": "too_large"}]}})", "x.gcode").empty());
}

TEST_CASE("OrcaPrinterAgent::try_consume_files_reply ignores reports it did not request", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    CHECK(agent.try_consume_files_reply("dev-1", "not json") == Slic3r::FilesReplyOutcome::not_matched);
    CHECK(agent.try_consume_files_reply("dev-1", R"({"print": {"command": "push_status"}})") ==
          Slic3r::FilesReplyOutcome::not_matched);
    CHECK(agent.try_consume_files_reply("dev-1", R"({"files": "nope"})") ==
          Slic3r::FilesReplyOutcome::not_matched);  // not an object
    CHECK(agent.try_consume_files_reply("dev-1", R"({"files": {"command": "list"}})") ==
          Slic3r::FilesReplyOutcome::not_matched);  // no sequence_id
    CHECK(agent.try_consume_files_reply("dev-1", R"({"files": {"command": "list", "sequence_id": 42}})") ==
          Slic3r::FilesReplyOutcome::not_matched);  // sequence_id is not a string
    CHECK(agent.try_consume_files_reply("dev-1", R"({"files": {"command": "list", "sequence_id": "999"}})") ==
          Slic3r::FilesReplyOutcome::not_matched);  // not pending
}

TEST_CASE("OrcaPrinterAgent consumes a consistent files.* success reply", "[OrcaPrinterAgent]") {
    FilesReplyProbe reply_probe;
    Probe           agent("/tmp");
    const std::string reply =
        R"({"files":{"command":"list","sequence_id":"20010","result":"success","errno":0}})";

    agent.register_files_reply_for_test("dev-1", "20010", reply_probe.callback());
    CHECK(agent.try_consume_files_reply("dev-1", reply) == Slic3r::FilesReplyOutcome::success);
    CHECK(reply_probe.calls == 1);
    CHECK(reply_probe.result == BAMBU_NETWORK_SUCCESS);
    CHECK(reply_probe.payload == reply);
}

TEST_CASE("OrcaPrinterAgent rejects a malformed files.* reply as an invalid result", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    const std::vector<std::string> replies = {
        // command is required, non-empty and a string; it need not equal the pending request's.
        R"({"files":{"sequence_id":"20010","result":"success","errno":0}})",
        R"({"files":{"command":"","sequence_id":"20010","result":"success","errno":0}})",
        R"({"files":{"command":7,"sequence_id":"20010","result":"success","errno":0}})",
        R"({"files":{"command":null,"sequence_id":"20010","result":"success","errno":0}})",
        // result and errno must agree: success is 0, fail is nonzero.
        R"({"files":{"command":"list","sequence_id":"20010","result":"success","errno":5}})",
        R"({"files":{"command":"list","sequence_id":"20010","result":"fail","errno":0}})",
        // missing result or errno
        R"({"files":{"command":"list","sequence_id":"20010","result":"success"}})",
        R"({"files":{"command":"list","sequence_id":"20010","errno":5}})",
        // wrong type
        R"({"files":{"command":"list","sequence_id":"20010","result":1,"errno":0}})",
        R"({"files":{"command":"list","sequence_id":"20010","result":"fail","errno":"5"}})",
        // negative, fractional and wider-than-32-bit errno
        R"({"files":{"command":"list","sequence_id":"20010","result":"fail","errno":-1}})",
        R"({"files":{"command":"list","sequence_id":"20010","result":"fail","errno":1.5}})",
        R"({"files":{"command":"list","sequence_id":"20010","result":"fail","errno":4294967296}})",
        // unknown result word
        R"({"files":{"command":"list","sequence_id":"20010","result":"ok","errno":0}})",
        // running acknowledges accepted work, never a failure; it must be a boolean.
        R"({"files":{"command":"list","sequence_id":"20010","result":"fail","errno":5,"running":true}})",
        R"({"files":{"command":"list","sequence_id":"20010","result":"success","errno":0,"running":"yes"}})",
    };

    for (const std::string& reply : replies) {
        FilesReplyProbe reply_probe;
        agent.register_files_reply_for_test("dev-1", "20010", reply_probe.callback());
        CHECK(agent.try_consume_files_reply("dev-1", reply) == Slic3r::FilesReplyOutcome::malformed);
        CHECK(reply_probe.calls == 1);
        CHECK(reply_probe.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(reply_probe.payload.empty());
    }
}

TEST_CASE("OrcaPrinterAgent reports a consistent files.* failure as a request failure", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    const std::vector<std::string> replies = {
        // The command is validated as a string, not compared with the pending request.
        // err_code adds device detail but never overrides the failed outcome.
        R"({"files":{"command":"delete","sequence_id":"20010","result":"fail","errno":5,"err_code":50348044}})",
        R"({"files":{"command":"metadata","sequence_id":"20010","result":"fail","errno":4294967295}})",  // UINT32_MAX
    };

    for (const std::string& reply : replies) {
        FilesReplyProbe reply_probe;
        agent.register_files_reply_for_test("dev-1", "20010", reply_probe.callback());
        CHECK(agent.try_consume_files_reply("dev-1", reply) == Slic3r::FilesReplyOutcome::failed);
        CHECK(reply_probe.calls == 1);
        CHECK(reply_probe.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
        CHECK(reply_probe.result != BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
        CHECK(reply_probe.payload.empty());
    }
}

TEST_CASE("OrcaPrinterAgent forwards a valid files.* failure but consumes success and malformed replies", "[OrcaPrinterAgent]") {
    std::vector<std::string> forwarded;
    std::vector<std::string> local_forwarded;
    FilesReplyProbe          failure_probe;
    FilesReplyProbe          success_probe;
    FilesReplyProbe          malformed_probe;
    FilesReplyProbe          local_failure_probe;
    Probe                    agent("/tmp");
    agent.set_on_message_fn([&](std::string, std::string p) { forwarded.push_back(std::move(p)); });
    agent.set_on_local_message_fn([&](std::string, std::string p) { local_forwarded.push_back(std::move(p)); });

    const std::string failure = R"({"files":{"command":"list","sequence_id":"20010","result":"fail","errno":5,"err_code":50348044}})";
    agent.register_files_reply_for_test("dev-1", "20010", failure_probe.callback());
    agent.deliver_to_sink("dev-1", failure, /*local=*/false);
    CHECK(failure_probe.calls == 1);
    CHECK(failure_probe.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
    REQUIRE(forwarded.size() == 1);
    CHECK(forwarded[0] == failure);
    CHECK(local_forwarded.empty());

    // The LAN sink takes the same path, so the GUI handler sees a LAN failure too.
    const std::string local_failure = R"({"files":{"command":"delete","sequence_id":"20013","result":"fail","errno":19}})";
    agent.register_files_reply_for_test("dev-1", "20013", local_failure_probe.callback());
    agent.deliver_to_sink("dev-1", local_failure, /*local=*/true);
    CHECK(local_failure_probe.calls == 1);
    CHECK(local_failure_probe.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
    REQUIRE(local_forwarded.size() == 1);
    CHECK(local_forwarded[0] == local_failure);
    CHECK(forwarded.size() == 1);

    const std::string success = R"({"files":{"command":"list","sequence_id":"20011","result":"success","errno":0}})";
    agent.register_files_reply_for_test("dev-1", "20011", success_probe.callback());
    agent.deliver_to_sink("dev-1", success, /*local=*/false);
    CHECK(success_probe.calls == 1);
    CHECK(success_probe.result == BAMBU_NETWORK_SUCCESS);
    CHECK(forwarded.size() == 1);
    CHECK(local_forwarded.size() == 1);

    const std::string malformed = R"({"files":{"command":"list","sequence_id":"20012","result":"success","errno":7}})";
    agent.register_files_reply_for_test("dev-1", "20012", malformed_probe.callback());
    agent.deliver_to_sink("dev-1", malformed, /*local=*/false);
    CHECK(malformed_probe.calls == 1);
    CHECK(malformed_probe.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(forwarded.size() == 1);
    CHECK(local_forwarded.size() == 1);
}

TEST_CASE("OrcaPrinterAgent forwards a successful files.* reply only for a valid nonzero err_code", "[OrcaPrinterAgent]") {
    std::vector<std::string> forwarded;
    std::vector<std::string> local_forwarded;
    FilesReplyProbe          outcome_probe;
    FilesReplyProbe          cloud_probe;
    FilesReplyProbe          lan_probe;
    FilesReplyProbe          invalid_delivery_probe;
    Probe                    agent("/tmp");
    agent.set_on_message_fn([&](std::string, std::string p) { forwarded.push_back(std::move(p)); });
    agent.set_on_local_message_fn([&](std::string, std::string p) { local_forwarded.push_back(std::move(p)); });

    // A success with a valid nonzero err_code still settles the request as a success and
    // asks the catalogue handler to report the additional device error.
    const std::string outcome_reply =
        R"({"files":{"command":"list","sequence_id":"20020","result":"success","errno":0,"err_code":50348044}})";
    agent.register_files_reply_for_test("dev-1", "20020", outcome_probe.callback());
    CHECK(agent.try_consume_files_reply("dev-1", outcome_reply) == Slic3r::FilesReplyOutcome::success_with_err_code);
    CHECK(outcome_probe.calls == 1);
    CHECK(outcome_probe.result == BAMBU_NETWORK_SUCCESS);
    CHECK(outcome_probe.payload == outcome_reply);

    const std::string cloud_reply =
        R"({"files":{"command":"list","sequence_id":"20021","result":"success","errno":0,"err_code":50348044}})";
    agent.register_files_reply_for_test("dev-1", "20021", cloud_probe.callback());
    agent.deliver_to_sink("dev-1", cloud_reply, /*local=*/false);
    CHECK(cloud_probe.calls == 1);
    CHECK(cloud_probe.result == BAMBU_NETWORK_SUCCESS);
    CHECK(cloud_probe.payload == cloud_reply);
    REQUIRE(forwarded.size() == 1);
    CHECK(forwarded[0] == cloud_reply);
    CHECK(local_forwarded.empty());

    // The LAN sink takes the same path.
    const std::string lan_reply =
        R"({"files":{"command":"delete","sequence_id":"20022","result":"success","errno":0,"err_code":50348044}})";
    agent.register_files_reply_for_test("dev-1", "20022", lan_probe.callback());
    agent.deliver_to_sink("dev-1", lan_reply, /*local=*/true);
    CHECK(lan_probe.calls == 1);
    CHECK(lan_probe.result == BAMBU_NETWORK_SUCCESS);
    CHECK(lan_probe.payload == lan_reply);
    REQUIRE(local_forwarded.size() == 1);
    CHECK(local_forwarded[0] == lan_reply);
    CHECK(forwarded.size() == 1);

    // Zero or an invalid err_code is not an additional device error: the reply stays a
    // consumed success and the optional detail is ignored, never made a failure.
    const std::vector<std::string> no_detail = {
        R"({"files":{"command":"list","sequence_id":"20023","result":"success","errno":0,"err_code":0}})",
        R"({"files":{"command":"list","sequence_id":"20023","result":"success","errno":0,"err_code":-1}})",
        R"({"files":{"command":"list","sequence_id":"20023","result":"success","errno":0,"err_code":"42"}})",
        R"({"files":{"command":"list","sequence_id":"20023","result":"success","errno":0,"err_code":1.5}})",
        R"({"files":{"command":"list","sequence_id":"20023","result":"success","errno":0,"err_code":4294967296}})",
        R"({"files":{"command":"list","sequence_id":"20023","result":"success","errno":0,"err_code":null}})",
    };
    for (const std::string& reply : no_detail) {
        FilesReplyProbe reply_probe;
        agent.register_files_reply_for_test("dev-1", "20023", reply_probe.callback());
        CHECK(agent.try_consume_files_reply("dev-1", reply) == Slic3r::FilesReplyOutcome::success);
        CHECK(reply_probe.calls == 1);
        CHECK(reply_probe.result == BAMBU_NETWORK_SUCCESS);
        CHECK(reply_probe.payload == reply);
    }

    // The sink also stays untouched when an invalid detail is present in an otherwise
    // successful reply.
    const std::string invalid_delivery_reply =
        R"({"files":{"command":"list","sequence_id":"20024","result":"success","errno":0,"err_code":-1}})";
    agent.register_files_reply_for_test("dev-1", "20024", invalid_delivery_probe.callback());
    agent.deliver_to_sink("dev-1", invalid_delivery_reply, /*local=*/false);
    CHECK(invalid_delivery_probe.result == BAMBU_NETWORK_SUCCESS);
    CHECK(forwarded.size() == 1);
    CHECK(local_forwarded.size() == 1);
}

TEST_CASE("OrcaPrinterAgent matches a files.* reply by sequence and device", "[OrcaPrinterAgent]") {
    FilesReplyProbe reply_probe;
    Probe           agent("/tmp");
    const std::string reply = R"({"files":{"command":"list","sequence_id":"20010","result":"success","errno":0}})";

    agent.register_files_reply_for_test("dev-1", "20010", reply_probe.callback());
    // Another device's report must not settle this request.
    CHECK(agent.try_consume_files_reply("dev-2", reply) == Slic3r::FilesReplyOutcome::not_matched);
    CHECK(reply_probe.calls == 0);
    // The pending request survives and the right device completes it.
    CHECK(agent.try_consume_files_reply("dev-1", reply) == Slic3r::FilesReplyOutcome::success);
    CHECK(reply_probe.calls == 1);
    CHECK(reply_probe.result == BAMBU_NETWORK_SUCCESS);
}

TEST_CASE("OrcaPrinterAgent::parse_files_metadata_reply parses the metadata fields", "[OrcaPrinterAgent]") {
    using Catch::Matchers::WithinAbs;
    const Slic3r::PrinterFileMetadata meta = Probe::parse_files_metadata_reply(R"({
        "files": {
            "command": "metadata",
            "sequence_id": "70002",
            "result": "success",
            "path": "sub/foo.gcode",
            "size": 1234,
            "modified": 1700000000.5,
            "estimated_time": 3725,
            "filament_total": 10500.5,
            "filament_weight_total": 31.6
        }
    })");
    CHECK(meta.estimated_time == 3725);
    CHECK_THAT(meta.filament_total, WithinAbs(10500.5, 1e-9));
    CHECK_THAT(meta.filament_weight, WithinAbs(31.6, 1e-9));
}

TEST_CASE("OrcaPrinterAgent::parse_files_metadata_reply defaults missing fields to zero", "[OrcaPrinterAgent]") {
    using Catch::Matchers::WithinAbs;
    const Slic3r::PrinterFileMetadata meta = Probe::parse_files_metadata_reply(R"({"files": {"path": "foo.gcode"}})");
    CHECK(meta.estimated_time == 0);
    CHECK_THAT(meta.filament_total, WithinAbs(0.0, 1e-12));
    CHECK_THAT(meta.filament_weight, WithinAbs(0.0, 1e-12));
}

TEST_CASE("OrcaPrinterAgent::parse_files_metadata_reply yields zeros for a malformed reply", "[OrcaPrinterAgent]") {
    using Catch::Matchers::WithinAbs;
    const Slic3r::PrinterFileMetadata malformed = Probe::parse_files_metadata_reply("not json");
    CHECK(malformed.estimated_time == 0);
    CHECK_THAT(malformed.filament_total, WithinAbs(0.0, 1e-12));
    CHECK_THAT(malformed.filament_weight, WithinAbs(0.0, 1e-12));

    const Slic3r::PrinterFileMetadata wrong_type = Probe::parse_files_metadata_reply(R"({"files": "nope"})");
    CHECK(wrong_type.estimated_time == 0);
    CHECK_THAT(wrong_type.filament_total, WithinAbs(0.0, 1e-12));
}

TEST_CASE("filament mapping is keyed by the ams_mapping2 array position", "[OrcaPrinterAgent]") {
    const nlohmann::json mapping = Probe::build_filament_mapping(
        R"([{"ams_id":1,"slot_id":5},{"ams_id":255,"slot_id":255},{"ams_id":255,"slot_id":0}])");
    REQUIRE(mapping.is_array());
    REQUIRE(mapping.size() == 2);
    CHECK(mapping[0]["filament_index"] == 0);
    CHECK(mapping[0]["ams_id"] == 1);
    CHECK(mapping[0]["slot_id"] == 5);
    // The unmatched middle entry is dropped; the third entry keeps index 2.
    CHECK(mapping[1]["filament_index"] == 2);
    CHECK(mapping[1]["ams_id"] == 255);
    CHECK(mapping[1]["slot_id"] == 0);
}

// Index-correlation merge gate (plan PR 3). `ams_mapping2` is built one entry
// per logical filament, so its array position is the identifier the generated
// G-code toolchange passes to the Klipper macro (`next_filament_id`). The
// serializer must key `filament_index` by that position and must never
// re-densify after dropping unused/sentinel entries, or a used filament would
// be aimed at the wrong lane. This test covers the plan's matrix: preset order
// differing from used order, a middle filament unused, and external slots.
TEST_CASE("filament mapping index correlates with the ams_mapping2 position", "[OrcaPrinterAgent]") {
    // Positions 0..4. Used filaments are 0, 2 and 4; 1 and 3 are unused.
    const nlohmann::json mapping = Probe::build_filament_mapping(
        R"([{"ams_id":0,"slot_id":1},{"ams_id":255,"slot_id":255},{"ams_id":2,"slot_id":3},{"ams_id":255,"slot_id":255},{"ams_id":255,"slot_id":0}])");
    REQUIRE(mapping.size() == 3);
    CHECK(mapping[0]["filament_index"] == 0);
    CHECK(mapping[1]["filament_index"] == 2);
    CHECK(mapping[2]["filament_index"] == 4); // external slot keeps its position
    CHECK(mapping[2]["ams_id"] == 255);
    CHECK(mapping[2]["slot_id"] == 0);
    // No re-densification: a used filament after a dropped sentinel keeps its
    // original logical index.
    for (const auto& entry : mapping)
        CHECK(entry.contains("filament_index"));
}

TEST_CASE("filament mapping is omitted when nothing remains", "[OrcaPrinterAgent]") {
    CHECK(Probe::build_filament_mapping("").empty());
    CHECK(Probe::build_filament_mapping(R"([{"ams_id":255,"slot_id":255}])").empty());
    CHECK(Probe::build_filament_mapping("not json").empty());
    CHECK(Probe::build_filament_mapping(R"({"ams_id":1,"slot_id":0})").empty()); // not an array
}

// The GUI capability gate and the agent serializer must classify the same
// entries as engaged. External slots ({255,0}/{254,0}) are normalized as-is, so
// they engage; only the {255,255} unmatched sentinel is dropped. A mismatch lets
// an entry past the GUI and refused late with a generic publish error.
TEST_CASE("the GUI mapping gate engages exactly the entries the serializer sends", "[OrcaPrinterAgent]") {
    using Slic3r::GUI::has_engaged_filament_mapping;
    CHECK_FALSE(has_engaged_filament_mapping(""));
    CHECK_FALSE(has_engaged_filament_mapping("[]"));
    CHECK_FALSE(has_engaged_filament_mapping("not json"));
    CHECK_FALSE(has_engaged_filament_mapping(R"([{"ams_id":255,"slot_id":255}])"));
    CHECK(has_engaged_filament_mapping(R"([{"ams_id":255,"slot_id":0}])"));   // external main
    CHECK(has_engaged_filament_mapping(R"([{"ams_id":254,"slot_id":0}])"));   // external deputy
    CHECK(has_engaged_filament_mapping(R"([{"ams_id":0,"slot_id":0}])"));     // box slot
    CHECK(has_engaged_filament_mapping(R"([{"ams_id":255,"slot_id":255},{"ams_id":1,"slot_id":2}])"));

    for (const char* s : {"", "[]", "not json", R"([{"ams_id":255,"slot_id":255}])",
                          R"([{"ams_id":255,"slot_id":0}])", R"([{"ams_id":254,"slot_id":0}])",
                          R"([{"ams_id":0,"slot_id":0}])",
                          R"([{"ams_id":255,"slot_id":255},{"ams_id":1,"slot_id":2}])"}) {
        CHECK(has_engaged_filament_mapping(s) == !Probe::build_filament_mapping(s).empty());
    }
}

// The used-unmapped refusal reads m_ams_mapping_result: an entry with no target carries
// empty ams_id/slot_id, while an external-spool assignment (ams_id 255/254) is a real
// target. A wholly unmapped print reports no target and falls to the existing send flow.
TEST_CASE("used-filament targets split mapped from unmapped", "[OrcaPrinterAgent]") {
    using Slic3r::GUI::has_any_mapped_target;
    using Slic3r::GUI::has_used_filament_without_target;

    Slic3r::FilamentInfo box;      box.ams_id      = "0";   box.slot_id = "1";   // box slot
    Slic3r::FilamentInfo external; external.ams_id = "255"; external.slot_id = "0"; // external spool
    Slic3r::FilamentInfo unmapped;                                                // no target

    CHECK_FALSE(has_used_filament_without_target({box, external}));
    CHECK(has_used_filament_without_target({box, unmapped}));
    CHECK(has_used_filament_without_target({external, unmapped}));
    CHECK(has_used_filament_without_target({unmapped}));   // wholly unmapped: all-invalid flow, not this refusal
    CHECK(has_any_mapped_target({box, unmapped}));
    CHECK(has_any_mapped_target({external, unmapped}));
    CHECK_FALSE(has_any_mapped_target({unmapped}));
}

// A device with no AMS units has one source, the external spool. OrcaSlicer's
// auto-mapping force-selects it for every filament; that is not a lane choice, so it
// must not gate the print or reach print.gcode_file.
TEST_CASE("a no-AMS device drops the forced external-spool selection", "[OrcaPrinterAgent]") {
    using Slic3r::GUI::drop_forced_external_selection;
    using Slic3r::GUI::has_engaged_filament_mapping;

    std::string external_only = R"([{"ams_id":255,"slot_id":0}])";
    drop_forced_external_selection(/*device_has_ams=*/false, external_only);
    CHECK(external_only.empty());
    CHECK_FALSE(has_engaged_filament_mapping(external_only));
    CHECK(Probe::build_filament_mapping(external_only).empty());

    std::string box_mapping = R"([{"ams_id":0,"slot_id":2}])";
    drop_forced_external_selection(/*device_has_ams=*/true, box_mapping);
    CHECK(box_mapping == R"([{"ams_id":0,"slot_id":2}])");
    CHECK(has_engaged_filament_mapping(box_mapping));
}

// An empty mapping must leave the gcode_file payload byte-identical to today:
// exactly command, sequence_id and param, with no filament_mapping key.
TEST_CASE("gcode_file payload omits filament_mapping when the map is empty", "[OrcaPrinterAgent]") {
    const nlohmann::json empty = Probe::build_gcode_file_payload("7", "job.gcode", nlohmann::json::array());
    REQUIRE(empty.contains("print"));
    CHECK(empty["print"].size() == 3);
    CHECK(empty["print"]["command"] == "gcode_file");
    CHECK(empty["print"]["sequence_id"] == "7");
    CHECK(empty["print"]["param"] == "job.gcode");
    CHECK_FALSE(empty["print"].contains("filament_mapping"));

    const nlohmann::json mapping = Probe::build_filament_mapping(R"([{"ams_id":1,"slot_id":0},{"ams_id":255,"slot_id":255}])");
    const nlohmann::json with    = Probe::build_gcode_file_payload("8", "job.gcode", mapping);
    REQUIRE(with["print"].contains("filament_mapping"));
    REQUIRE(with["print"]["filament_mapping"].size() == 1);
    CHECK(with["print"]["filament_mapping"][0]["filament_index"] == 0);
}

// The defensive gate: a mapped print is refused before anything is published when the
// connector never advertised filament_mapping. The GUI send gates make this visible first;
// this covers callers that bypass them (calibration, plugin). A sentinel-only mapping does
// not engage the gate and falls through to the normal publish path.
TEST_CASE("an engaged mapping is refused when the connector never advertised filament_mapping", "[OrcaPrinterAgent]") {
    OrcaPrinterAgent agent("/tmp");
    Slic3r::PrintParams params;
    params.dev_id       = "dev-no-mapping-cap";
    params.dst_file     = "/tmp/job.gcode";
    params.ams_mapping2 = R"([{"ams_id":0,"slot_id":2}])";

    CHECK(agent.start_sdcard_print(params, {}, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);

    params.ams_mapping2 = R"([{"ams_id":255,"slot_id":255}])";
    CHECK(agent.start_sdcard_print(params, {}, {}) == BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED);
}

// The Cloud /start route forwards the map into print.project_file, gated by its own
// manifest key. A mapped Cloud print is refused visibly, with the catalogue code for
// an unavailable mapping, rather than started with the map dropped.
TEST_CASE("an engaged mapping is refused for a cloud print without project_file_mapping", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.set_cloud_agent(std::make_shared<Slic3r::OrcaCloudServiceAgent>("/tmp"));

    ScopedTemporaryFile gcode(".gcode");
    { std::ofstream out(gcode.string()); out << "; generated by a slicer\n"; }

    Slic3r::PrintParams params;
    params.dev_id       = "cloud-no-project-map";
    params.dst_file     = gcode.string();
    params.ams_mapping2 = R"([{"ams_id":0,"slot_id":2}])";

    int         error_stage = -1;
    std::string error_info;
    auto        update = [&](int stage, int, std::string info) {
        if (stage == Slic3r::PrintingStageERROR) {
            error_stage = stage;
            error_info  = std::move(info);
        }
    };

    CHECK(agent.start_print(params, update, {}, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(error_stage == Slic3r::PrintingStageERROR);
    const auto marked = Slic3r::OrcaCloudPrintError::parse(error_info);
    REQUIRE(marked.has_value());
    CHECK(marked->code == 0x85004004u);
}

// The FTP "send with record" transport does not exist on OrcaSonar. It must
// report a non-success result so PrintJob falls back to start_print() rather
// than treating a print that was never sent as successful.
TEST_CASE("start_local_print_with_record never reports silent success", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    Slic3r::PrintParams params;
    const int rc = agent.start_local_print_with_record(params, {}, {}, {});
    CHECK(rc < 0);
}

TEST_CASE("connect_printer wires up a LAN Config", "[OrcaPrinterAgent][.integration]") {
    Probe agent("/tmp");
    CHECK(agent.get_printer_web_url("").empty());
    CHECK(agent.get_printer_web_url("dev-1").empty());
    Slic3r::PrinterConnectionParams params{
        "dev-1", "10.255.255.1", "", "orcasonar", "code", false, ""
    };
    const int rc = agent.connect_printer(params);
    CHECK(rc == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.lan_connection_target() == "ws://10.255.255.1:8280/mqtt");
    CHECK(agent.get_printer_web_url("dev-1") == "http://10.255.255.1");
    CHECK(agent.get_printer_web_url("dev-2").empty());
    CHECK(agent.get_user_selected_machine().empty());   // LAN path must not touch the cloud selection
    agent.disconnect_printer();
    CHECK(agent.get_printer_web_url("dev-1").empty());
}

TEST_CASE("connect_printer uses the separately supplied port", "[OrcaPrinterAgent][.integration]") {
    Probe agent("/tmp");
    // DeviceManager strips the port from dev_ip and passes it in params.port.
    Slic3r::PrinterConnectionParams params{
        "dev-1", "10.255.255.1", "9999", "orcasonar", "code", false, ""
    };
    const int rc = agent.connect_printer(params);
    CHECK(rc == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.lan_connection_target() == "ws://10.255.255.1:9999/mqtt");
    CHECK(agent.get_printer_web_url("dev-1") == "http://10.255.255.1");
    agent.disconnect_printer();
}

TEST_CASE("An Orca printer's web address uses the default HTTP port for its LAN selection", "[OrcaPrinterAgent][WebUrl][.integration]") {
    Probe agent("/tmp");
    Slic3r::PrinterConnectionParams params{
        "dev-1", "[::1]", "9999", "orcasonar", "code", true, ""
    };
    REQUIRE(agent.connect_printer(params) == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.get_printer_web_url("dev-1") == "http://[::1]");
    CHECK(agent.get_printer_web_url("dev-2").empty());
    REQUIRE(agent.set_user_selected_machine("dev-1") == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.get_printer_web_url("dev-1").empty());
    agent.disconnect_printer();
}

// Hidden: selecting a cloud printer spawns the connect worker, as in the
// fleet-socket test below; the URL itself is set synchronously.
TEST_CASE("a cloud printer's web address is its cloud printer page",
          "[OrcaPrinterAgent][WebUrl][.integration]") {
    auto cloud = std::make_shared<Slic3r::OrcaCloudServiceAgent>("/tmp");
    Probe agent("/tmp");
    agent.set_cloud_agent(cloud);

    CHECK(agent.get_printer_web_url("printer-uuid-1").empty());
    REQUIRE(agent.set_user_selected_machine("printer-uuid-1") == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.get_printer_web_url("printer-uuid-1") ==
          "https://cloud.orcaslicer.com/app/printers?printer=printer-uuid-1");
    CHECK(agent.get_printer_web_url("printer-uuid-2").empty());
    CHECK(agent.get_printer_web_url("").empty());
}

TEST_CASE("post-connect sequence is subscribe then 3 requests in order", "[OrcaPrinterAgent]") {
    struct SeqProbe : OrcaPrinterAgent {
        using OrcaPrinterAgent::OrcaPrinterAgent;
        std::vector<std::string> calls;
        void emit_connect_sequence(const std::string& dev_id,
            std::function<void(const std::string&)> /*sub*/,
            std::function<void(const std::string&)> /*req*/) override {
            OrcaPrinterAgent::emit_connect_sequence(dev_id,
                [&](const std::string& id){ calls.push_back("sub:" + id); },
                [&](const std::string& body){ calls.push_back(body); });
        }
    } probe("/tmp");
    probe.run_connect_sequence_for_test("dev-1");
    REQUIRE(probe.calls.size() == 4);
    CHECK(probe.calls[0] == "sub:dev-1");
    // The ids OPCP's handshake gives the three requests.
    CHECK(probe.calls[1] == R"({"pushing":{"command":"pushall","sequence_id":"20002","version":1,"push_target":1}})");
    CHECK(probe.calls[2] == R"({"info":{"command":"get_version","sequence_id":"20003"}})");
    CHECK(probe.calls[3] == R"({"info":{"command":"get_capabilities","sequence_id":"20004"}})");
}

// pushing.start and pushing.stop are not this client's to send: a printer reports to every
// subscriber by itself, and through the Cloud the two are reserved for the Cloud.
TEST_CASE("a LAN session sends neither pushing.start nor pushing.stop", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    OrcaPrinterAgent agent("/tmp");
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});

    REQUIRE(broker.wait_subscribed("device/dev-1/report"));
    REQUIRE(broker.wait_publishes(3)); // the connect requests

    // Disconnecting flushes what is queued and ends with the UNSUBSCRIBE, so every
    // request of the session has reached the broker once the topic is gone.
    agent.disconnect_printer();
    REQUIRE(broker.wait_unsubscribed("device/dev-1/report"));

    const std::vector<std::string> requests = broker.received_requests();
    REQUIRE(requests.size() == 3);
    CHECK(requests[0].find("\"pushall\"") != std::string::npos);
    CHECK(requests[1].find("\"get_version\"") != std::string::npos);
    CHECK(requests[2].find("\"get_capabilities\"") != std::string::npos);
    for (const std::string& request : requests) {
        CHECK(request.find("\"start\"") == std::string::npos);
        CHECK(request.find("\"stop\"") == std::string::npos);
    }
}

// The default-suite copy of the check below: the same stored URL, through the same production
// path, with an in-memory session and a loopback port nothing listens on. configure_ stores the
// URL before it dials, and the attempt is refused at once, so this needs no network. The session
// goes in through the string overload with persist=false: the JSON overload forwards with
// persist=true and would write this fake session into the real token store.
TEST_CASE("the cloud relay session asks the Cloud for relay replies", "[OrcaPrinterAgent][OrcaCloud]") {
    using boost::asio::ip::tcp;
    boost::asio::io_context io;
    tcp::acceptor           reserved(io, tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0));
    const unsigned short    port = reserved.local_endpoint().port();
    reserved.close(); // closed again before the agent dials it, so the connect is refused, never served

    Slic3r::OrcaCloudServiceAgent cloud("/tmp");
    cloud.set_api_base_url("127.0.0.1:" + std::to_string(port));
    REQUIRE(cloud.set_user_session(Slic3r::FAR_FUTURE_JWT, "relay-url-test",
                                   /*username=*/"", /*nickname=*/"", /*avatar=*/"",
                                   /*refresh_token=*/"", /*persist=*/false));

    cloud.configure_selected_printer_mqtt("printer-uuid-1");
    CHECK(cloud.selected_printer_mqtt_url() ==
          "wss://127.0.0.1:" + std::to_string(port) + "/api/v1/printers/mqtt?relay_replies=1");
}

// Hidden: spawns the connect worker and attempts a real (failing) connect.
TEST_CASE("selecting a cloud printer configures the fleet socket", "[OrcaPrinterAgent][.integration]") {
    auto cloud = std::make_shared<Slic3r::OrcaCloudServiceAgent>("/tmp");
    cloud->set_api_base_url("api.example.com");
    OrcaPrinterAgent agent("/tmp");
    agent.set_cloud_agent(cloud);

    agent.set_user_selected_machine("printer-uuid-1");
    // The configure runs on the connect worker; poll rather than racing it.
    std::string url;
    for (int i = 0; i < 300; ++i) {
        url = cloud->selected_printer_mqtt_url();
        if (!url.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(url == "wss://api.example.com/api/v1/printers/mqtt?relay_replies=1");

    agent.set_user_selected_machine("");     // selection changes do not tear down the fleet socket
    CHECK(cloud->selected_printer_mqtt_url() == "wss://api.example.com/api/v1/printers/mqtt?relay_replies=1");
}

TEST_CASE("a stale-generation inbound message is dropped", "[OrcaPrinterAgent]") {
    struct GenProbe : OrcaPrinterAgent {
        using OrcaPrinterAgent::OrcaPrinterAgent;
        using OrcaPrinterAgent::make_lan_message_handler;   // expose for the test
    };
    GenProbe agent("/tmp");
    int hits = 0;
    agent.set_on_message_fn([&](std::string, std::string){ ++hits; });
    auto handler_gen1 = agent.make_lan_message_handler(/*generation=*/1);
    // m_lan_generation starts at 0; two bumps -> 2, so the epoch-1 handler is stale.
    agent.bump_lan_generation_for_test();
    agent.bump_lan_generation_for_test();
    handler_gen1("dev-1", "{}");                            // late callback from gen 1
    CHECK(hits == 0);
}

TEST_CASE("connect_server does not start an MQTT socket", "[OrcaCloud]") {
    auto cloud = std::make_shared<Slic3r::OrcaCloudServiceAgent>("/tmp");
    cloud->set_api_base_url("127.0.0.1:1");     // no session -> connect_server short-circuits before any probe
    cloud->connect_server();
    REQUIRE(cloud->get_mqtt_connection() != nullptr);       // created in the ctor
    CHECK_FALSE(cloud->get_mqtt_connection()->is_running()); // never started
    CHECK(cloud->selected_printer_mqtt_url().empty());
}

TEST_CASE("send_message* reject when there is no connection", "[OrcaPrinterAgent]") {
    OrcaPrinterAgent agent("/tmp");   // no cloud agent, no LAN connection
    CHECK(agent.send_message("d", "{}", 0, 0)            == BAMBU_NETWORK_ERR_INVALID_HANDLE);
    CHECK(agent.send_message_to_printer("d", "{}", 0, 0) == BAMBU_NETWORK_ERR_INVALID_HANDLE);
    CHECK(agent.send_message("", "{}", 0, 0)             == BAMBU_NETWORK_ERR_INVALID_HANDLE);   // empty dev_id
}

// The test agent has no relay session, so a publish would report the missing connection. The
// probe answers success instead: it never reaches the socket, so the Cloud cannot count it as
// a policy strike. Nothing observes the socket here; this pins the send path's decision only.
TEST_CASE("the cloud leg swallows the pushing.start probe before publishing it", "[OrcaPrinterAgent]") {
    OrcaPrinterAgent agent("/tmp");
    // A normal command still reports the missing relay session.
    CHECK(agent.send_message("dev-1", R"({"print":{"command":"pause","sequence_id":"20007"}})", 0, 0)
          == BAMBU_NETWORK_ERR_INVALID_HANDLE);
    CHECK(agent.send_message("dev-1", R"({"pushing":{"command":"start","sequence_id":"20007"}})", 0, 0)
          == BAMBU_NETWORK_SUCCESS);
}

TEST_CASE("send_message_to_printer publishes on the LAN connection", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    OrcaPrinterAgent agent("/tmp");
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});

    for (int i = 0; i < 150 && broker.connect_count() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    REQUIRE(broker.connect_count() >= 1);

    CHECK(agent.send_message_to_printer("dev-1", R"({"print":{"command":"pause","sequence_id":"20007"}})", 0, 0)
          == BAMBU_NETWORK_SUCCESS);

    // on_connected also publishes 3 requests; poll until "pause" specifically shows up.
    bool saw_pause = false;
    for (int i = 0; i < 150 && !saw_pause; ++i) {
        for (const auto& r : broker.received_requests())
            if (r.find("pause") != std::string::npos) { saw_pause = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(saw_pause);
    agent.disconnect_printer();
}

// The probe is dropped only on the cloud leg: a LAN printer still receives it.
TEST_CASE("a LAN session still publishes the pushing.start probe", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    OrcaPrinterAgent agent("/tmp");
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});

    for (int i = 0; i < 150 && broker.connect_count() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    REQUIRE(broker.connect_count() >= 1);

    CHECK(agent.send_message_to_printer("dev-1", R"({"pushing":{"command":"start","sequence_id":"20007"}})", 0, 0)
          == BAMBU_NETWORK_SUCCESS);

    bool saw_start = false;
    for (int i = 0; i < 150 && !saw_start; ++i) {
        for (const auto& r : broker.received_requests())
            if (r.find("\"start\"") != std::string::npos) { saw_start = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(saw_start);
    agent.disconnect_printer();
}

TEST_CASE("a refusal for bad credentials after a drop is reported as a failed connection", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    // Declared before the agent, so they outlive any callback it makes while it is destroyed.
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::pair<int, std::string>> statuses;
    OrcaPrinterAgent agent("/tmp");
    agent.set_on_local_connect_fn([&](int status, std::string /*dev_id*/, std::string msg) {
        std::lock_guard<std::mutex> lock(mutex);
        statuses.emplace_back(status, std::move(msg));
        changed.notify_all();
    });
    const auto wait_for_status = [&](int status) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(30), [&] {
            return std::any_of(statuses.begin(), statuses.end(), [&](const auto& entry) { return entry.first == status; });
        });
    };

    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(wait_for_status(Slic3r::ConnectStatusOk));

    broker.set_connack_rc(5); // the next attempt is refused as not authorised
    broker.drop_client();
    REQUIRE(wait_for_status(Slic3r::ConnectStatusFailed));
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto failed = std::find_if(statuses.begin(), statuses.end(), [](const auto& entry) { return entry.first == Slic3r::ConnectStatusFailed; });
        CHECK(failed->second == "5");
    }
    agent.disconnect_printer();
}

TEST_CASE("a dropped LAN session is reported lost once while its retries fail", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    // Declared before the agent, so they outlive any callback it makes while it is destroyed.
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<int> statuses;
    OrcaPrinterAgent agent("/tmp");
    agent.set_on_local_connect_fn([&](int status, std::string /*dev_id*/, std::string /*msg*/) {
        std::lock_guard<std::mutex> lock(mutex);
        statuses.push_back(status);
        changed.notify_all();
    });
    const auto wait_for_statuses = [&](int status, int count) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(30), [&] { return std::count(statuses.begin(), statuses.end(), status) >= count; });
    };

    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(wait_for_statuses(Slic3r::ConnectStatusOk, 1));

    broker.set_close_on_accept(true); // the retries after the drop fail
    const int accepts_before_drop = broker.accept_count();
    broker.drop_client();
    REQUIRE(broker.wait_accepts(accepts_before_drop + 1)); // one retry has failed
    broker.set_close_on_accept(false);
    // Callbacks arrive in order, so every failed retry has been reported by the time this one is.
    REQUIRE(wait_for_statuses(Slic3r::ConnectStatusOk, 2));

    const std::vector<int> reported = [&] {
        std::lock_guard<std::mutex> lock(mutex);
        return statuses;
    }();
    CHECK(reported == std::vector<int>{Slic3r::ConnectStatusOk, Slic3r::ConnectStatusLost, Slic3r::ConnectStatusOk});
    agent.disconnect_printer();
}

TEST_CASE("a command is numbered inside the app's own band", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    OrcaPrinterAgent agent("/tmp");
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(broker.wait_subscribed("device/dev-1/report"));

    Slic3r::PrintParams params;
    params.dev_id          = "dev-1";
    params.dst_file        = "job.gcode";
    params.connection_type = "lan";
    REQUIRE(agent.start_sdcard_print(params, {}, {}) == BAMBU_NETWORK_SUCCESS);

    REQUIRE(broker.wait_publishes(4));
    std::string id;
    for (const auto& payload : broker.received_requests()) {
        const size_t at = payload.find("\"sequence_id\":\"");
        const size_t end = payload.find('"', at + 15);
        if (payload.find("\"command\":\"gcode_file\"") != std::string::npos && at != std::string::npos)
            id = payload.substr(at + 15, end - (at + 15));
    }
    // The Cloud relay drops a sequence_id that is not 1-16 digits, so an id outside this
    // band does not fail loudly: the request is simply lost.
    REQUIRE_FALSE(id.empty());
    CHECK(id.size() <= 16);
    const long value = std::stol(id);
    CHECK(value >= 20000);
    CHECK(value < 30000);

    agent.disconnect_printer();
}

TEST_CASE("a LAN session refuses a command for another printer", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    OrcaPrinterAgent agent("/tmp");
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(broker.wait_subscribed("device/dev-1/report"));

    // The session belongs to dev-1. Publishing dev-2's command through it would land in
    // dev-1's request topic, so it must be refused instead of queued.
    CHECK(agent.send_message_to_printer("dev-2", R"({"print":{"command":"pause","sequence_id":"20007"}})", 0, 0)
          == BAMBU_NETWORK_ERR_INVALID_HANDLE);
    CHECK(agent.send_message_to_printer("dev-1", R"({"print":{"command":"pause","sequence_id":"20008"}})", 0, 0)
          == BAMBU_NETWORK_SUCCESS);

    agent.disconnect_printer();
}

// Issue #1926: a long upload starves the LAN session, which is still reconnecting when the
// upload ends. The start waits for it instead of failing, and goes out once.
TEST_CASE("a LAN start waits for the session to come back and is sent once", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    LocalConnectLog log;
    Probe agent("/tmp");
    connect_then_lose_session(broker, agent, log);

    Slic3r::PrintParams params;
    params.dev_id          = "dev-1";
    params.dst_file        = "job.gcode";
    params.connection_type = "lan";
    std::promise<void> waiting;
    std::atomic_bool   reported{false};
    auto started = std::async(std::launch::async, [&] {
        return agent.start_sdcard_print(params, [&](int stage, int, std::string) {
            if (stage == Slic3r::PrintingStageWaitPrinter && !reported.exchange(true))
                waiting.set_value();
        }, {});
    });
    REQUIRE(waiting.get_future().wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    broker.set_close_on_accept(false); // the upload is over: the session can come back
    REQUIRE(started.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    CHECK(started.get() == BAMBU_NETWORK_SUCCESS);

    // The start is held until the SUBACK of the new session, so poll for it.
    const auto count_starts = [&] {
        int starts = 0;
        for (const auto& payload : broker.received_requests())
            if (payload.find("\"command\":\"gcode_file\"") != std::string::npos)
                ++starts;
        return starts;
    };
    for (int i = 0; i < 150 && count_starts() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(count_starts() == 1);
    agent.disconnect_printer();
}

TEST_CASE("the wait for a LAN session gives up", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    LocalConnectLog log;
    Probe agent("/tmp");
    connect_then_lose_session(broker, agent, log);
    const auto t0 = std::chrono::steady_clock::now();

    SECTION("at its limit") {
        CHECK_FALSE(agent.wait_for_lan_session("dev-1", std::chrono::seconds(1), {}, {}));
        CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(1));
    }
    SECTION("on cancel") {
        CHECK_FALSE(agent.wait_for_lan_session("dev-1", std::chrono::seconds(30), {}, [] { return true; }));
        Slic3r::PrintParams params;
        params.dev_id          = "dev-1";
        params.dst_file        = "job.gcode";
        params.connection_type = "lan";
        // Not cancelled when the start begins, only during the wait.
        CHECK(agent.start_sdcard_print(params, {}, [calls = 0]() mutable { return ++calls > 1; }) == BAMBU_NETWORK_ERR_CANCELED);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
    }
    SECTION("for another printer") {
        CHECK_FALSE(agent.wait_for_lan_session("dev-2", std::chrono::seconds(30), {}, {}));
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
    }
    agent.disconnect_printer();
}

TEST_CASE("an RFID refresh addresses a slot by its flat index", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    Probe agent("/tmp");
    agent.set_on_message_fn([](std::string, std::string) {});
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(broker.wait_subscribed("device/dev-1/report"));

    // ams_get_rfid is macro-backed, so the shim only forwards it when the manifest advertises
    // both the AMS feature and the command itself.
    agent.deliver_to_sink("dev-1",
        R"({"info":{"command":"get_capabilities","supported_features":{"fms":true},"supported_commands":["print.ams_get_rfid"]}})",
        /*local=*/false);

    // Box 1, slot 2 on the wire is 4 * 1 + 2.
    CHECK(agent.command_ams_refresh_rfid("dev-1", 1, 2, 20031, /*lan_mode=*/true) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(broker.wait_publishes(4));
    bool saw_flat_six = false;
    for (const auto& payload : broker.received_requests())
        if (payload.find("\"tray_id\":6") != std::string::npos)
            saw_flat_six = true;
    CHECK(saw_flat_six);

    // A negative slot cannot be a tray, whichever form the caller passes it in.
    CHECK(agent.command_ams_refresh_rfid("dev-1", -1, -4, 20032, /*lan_mode=*/true) == BAMBU_NETWORK_ERR_INVALID_HANDLE);
    CHECK(agent.command_ams_refresh_rfid("dev-1", 1, -2, 20033, /*lan_mode=*/true) == BAMBU_NETWORK_ERR_INVALID_HANDLE);

    agent.disconnect_printer();
}

TEST_CASE("the bed uses the command the connector advertises", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    Probe agent("/tmp");
    agent.set_on_message_fn([](std::string, std::string) {});
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(broker.wait_subscribed("device/dev-1/report"));
    REQUIRE(broker.wait_publishes(3));

    // No set_bed_temp in the manifest: fall back to M140 rather than a command the
    // printer would refuse. The Bambu fun-flags bit never decides this for Orca.
    agent.deliver_to_sink("dev-1",
        R"({"info":{"command":"get_capabilities","supported_commands":["print.set_nozzle_temp","print.gcode_line"]}})",
        /*local=*/false);
    CHECK(agent.command_set_bed("dev-1", 60, /*supports_mqtt_bed_ctrl=*/true, 20041, /*lan_mode=*/true) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(broker.wait_publishes(4));
    bool saw_m140 = false;
    for (const auto& payload : broker.received_requests())
        if (payload.find("M140 S60") != std::string::npos)
            saw_m140 = true;
    CHECK(saw_m140);

    // A manifest that lists it keeps the native command.
    agent.deliver_to_sink("dev-1",
        R"({"info":{"command":"get_capabilities","supported_commands":["print.set_bed_temp"]}})",
        /*local=*/false);
    CHECK(agent.command_set_bed("dev-1", 70, /*supports_mqtt_bed_ctrl=*/false, 20042, /*lan_mode=*/true) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(broker.wait_publishes(5));
    bool saw_command = false;
    for (const auto& payload : broker.received_requests())
        if (payload.find("\"command\":\"set_bed_temp\"") != std::string::npos)
            saw_command = true;
    CHECK(saw_command);

    agent.disconnect_printer();
}

TEST_CASE("binding and its ticket report failure instead of a silent success", "[OrcaPrinterAgent]") {
    OrcaPrinterAgent agent("/tmp");
    // OrcaSonar is paired on the printer. The interface default answered success with an
    // empty ticket, and the caller built a sign-in URL ending in "&ticket=".
    std::string ticket = "untouched";
    CHECK(agent.request_bind_ticket(&ticket) < 0);
    CHECK(ticket.empty());
    CHECK(agent.bind("10.0.0.9", "dev-1", "Orca", "secure", "+08:00", false, {}) < 0);
}

TEST_CASE("destroying an agent mid-connect does not hang or crash", "[OrcaPrinterAgent]") {
    for (int i = 0; i < 20; ++i) {
        auto agent = std::make_unique<OrcaPrinterAgent>("/tmp");
        agent->connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:1", "", "orcasonar", "code", false, ""});  // nothing listening: instant ECONNREFUSED
        agent.reset();   // ~OrcaPrinterAgent must stop the conn, join the thread, and not hang/crash
    }
    SUCCEED();
}
