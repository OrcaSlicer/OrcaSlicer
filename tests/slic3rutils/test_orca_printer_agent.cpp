#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cstddef>
#include <libslic3r/ProjectTask.hpp>
#include <slic3r/GUI/FilamentMappingUtils.hpp>
#include <slic3r/Utils/CloudPrinterConnection.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/IPrinterFileOperations.hpp>
#include <slic3r/Utils/OPCPCommands.hpp>
#include <slic3r/Utils/OrcaCloudPrintError.hpp>
#include <slic3r/Utils/OrcaCloudServiceAgent.hpp>
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>

#include "catch2/matchers/catch_matchers.hpp"
#include "fake_cloud_printer.hpp"
#include "orca_cloud_test_utils.hpp"
#include "orca_mqtt_mock_broker.hpp"
#include "test_utils.hpp"

#include <algorithm>
#include <atomic>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/system/error_code.hpp>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <functional>
#include <future>
#include <ios>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <slic3r/Utils/PrinterAgentErrors.hpp>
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
    using OrcaPrinterAgent::build_ssdp_search;
    using OrcaPrinterAgent::parse_ssdp_answer;
    using OrcaPrinterAgent::lan_connection_target;
    using OrcaPrinterAgent::resolve_upload_origin;
    using OrcaPrinterAgent::build_filament_mapping;
    using OrcaPrinterAgent::build_gcode_file_payload;
    using OrcaPrinterAgent::build_project_file_payload;
    using OrcaPrinterAgent::job_options;
    using OrcaPrinterAgent::prepare_outgoing_request;
    using OrcaPrinterAgent::parse_files_list_answer;
    using OrcaPrinterAgent::read_lan_file_in_ranges;
    using OrcaPrinterAgent::small_file_result;
    using OrcaPrinterAgent::read_cloud_file;
    using OrcaPrinterAgent::parse_files_space_answer;
    using OrcaPrinterAgent::parse_files_metadata_answer;
    using OrcaPrinterAgent::parse_files_metadata_batch_answer;
    using OrcaPrinterAgent::parse_files_delete_batch_answer;
    using OrcaPrinterAgent::split_files_batch;
    using OrcaPrinterAgent::read_file_change_reply;
    using OrcaPrinterAgent::parse_upload_create_answer;
    using OrcaPrinterAgent::wait_for_lan_session;
    using OrcaPrinterAgent::note_manifest_requested;
    using OrcaPrinterAgent::m_cloud_fetch_silence;

    bool observe_manifest(const std::string& dev_id, const std::string& payload,
                          std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now())
    {
        return OrcaPrinterAgent::observe_manifest(dev_id, nlohmann::json::parse(payload, nullptr, false), now);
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

namespace beast = boost::beast;
namespace http  = beast::http;
using tcp       = boost::asio::ip::tcp;

// A loopback stand-in for a printer's file API. `handler` answers each request, which is
// recorded first. Every answer closes its connection, so requests are served one at a time,
// in the order they arrive.
class FileApiServer
{
public:
    struct Request
    {
        std::string method;
        std::string target;
        std::string api_key;
        std::string body;
        std::string range;
    };
    struct Response
    {
        unsigned    status = 200;
        std::string body;
        bool        hang_up = false; // close the connection without answering
    };
    // Runs on the server's thread, with the request and the server's own origin.
    using Handler = std::function<Response(const Request&, const std::string& origin)>;

    explicit FileApiServer(Handler handler) : m_handler(std::move(handler))
    {
        m_thread = std::thread([this] { serve(); });
    }
    ~FileApiServer()
    {
        m_stopping = true;
        tcp::socket               wake(m_io); // unblocks the accept
        boost::system::error_code ec;
        wake.connect(m_acceptor.local_endpoint(), ec);
        m_thread.join();
    }

    // host:port, as a printer's address is entered.
    std::string address() const { return "127.0.0.1:" + std::to_string(m_acceptor.local_endpoint().port()); }

    std::vector<Request> requests()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_requests;
    }

private:
    void serve()
    {
        const std::string origin = "http://" + address();
        while (!m_stopping) {
            tcp::socket               socket(m_io);
            boost::system::error_code ec;
            m_acceptor.accept(socket, ec);
            if (ec || m_stopping)
                return;
            beast::flat_buffer               buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request, ec);
            if (ec)
                continue;
            const Request seen{std::string(request.method_string()), std::string(request.target()),
                               std::string(request["X-Api-Key"]), request.body(), std::string(request["Range"])};
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_requests.push_back(seen);
            }
            const Response reply = m_handler(seen, origin);
            if (reply.hang_up)
                continue; // the socket closes here, before any answer
            http::response<http::string_body> response(static_cast<http::status>(reply.status), request.version());
            response.keep_alive(false);
            response.body() = reply.body;
            response.prepare_payload();
            http::write(socket, response, ec);
            socket.shutdown(tcp::socket::shutdown_both, ec);
        }
    }

    Handler                 m_handler;
    boost::asio::io_context m_io;
    tcp::acceptor           m_acceptor{m_io, tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0)};
    std::atomic<bool>       m_stopping{false};
    std::mutex              m_mutex;
    std::vector<Request>    m_requests;
    std::thread             m_thread;
};

// G-code text of exactly `size` bytes.
std::string make_gcode(std::size_t size)
{
    std::string gcode;
    while (gcode.size() < size)
        gcode += "G1 X10 Y10 E0.5\n";
    gcode.resize(size);
    return gcode;
}

void write_file(const std::string& path, const std::string& content)
{
    std::ofstream out(path, std::ios::binary);
    out << content;
}

// The job that uploads `file` as Cube.gcode to the server's printer, before any session exists.
Slic3r::PrintParams upload_params(const FileApiServer& server, const std::string& file)
{
    Slic3r::PrintParams params;
    params.dev_id           = "dev-1";
    params.dev_ip           = server.address();
    params.password         = "code1234";
    params.dst_file         = file;
    params.project_name     = "Cube.gcode";
    params.use_ssl_for_ftp  = false;
    params.use_ssl_for_mqtt = false;
    return params;
}

// The same upload as the connectivity check sends it, which needs no free-space check.
Slic3r::PrintParams connectivity_check_params(const FileApiServer& server, const std::string& file)
{
    Slic3r::PrintParams params = upload_params(server, file);
    params.project_name        = "verify_job";
    return params;
}

// The files.* commands the broker has received, as their `files` objects.
std::vector<nlohmann::json> file_commands(const orca_mqtt_test::MockBroker& broker)
{
    std::vector<nlohmann::json> commands;
    for (const std::string& payload : broker.received_requests()) {
        const nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
        if (envelope.is_object() && envelope.contains("files"))
            commands.push_back(envelope["files"]);
    }
    return commands;
}

// The first files.`command` the broker received, or null when none came in time.
nlohmann::json wait_for_file_command(orca_mqtt_test::MockBroker& broker, const std::string& command)
{
    for (int i = 0; i < 500; ++i) {
        for (const nlohmann::json& request : file_commands(broker))
            if (request.value("command", "") == command)
                return request;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return nullptr;
}

// Answers, as the printer, the first files.`command` the broker receives: its `fields` are the
// reply, which echoes the command and its sequence_id. Returns that command, or null when none
// came in time.
nlohmann::json answer_file_command(orca_mqtt_test::MockBroker& broker, const std::string& command, nlohmann::json fields)
{
    const nlohmann::json request = wait_for_file_command(broker, command);
    if (request.is_object()) {
        fields["command"]     = command;
        fields["sequence_id"] = request["sequence_id"];
        broker.push_report("dev-1", nlohmann::json{{"files", fields}}.dump());
    }
    return request;
}

// Connects agent to broker as printer dev-1's LAN session.
void connect_session(orca_mqtt_test::MockBroker& broker, OrcaPrinterAgent& agent, LocalConnectLog& log)
{
    log.attach(agent);
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(log.wait(Slic3r::ConnectStatusOk, 1));
    REQUIRE(broker.wait_subscribed("device/dev-1/report"));
}

// A job's upload to `server` while dev-1's session runs on the broker. The session is on
// 127.0.0.1 and the job names the printer as localhost, the same machine by another name, so
// the upload goes to the server's port instead of taking the session's.
Slic3r::PrintParams job_params(const FileApiServer& server, const std::string& file)
{
    Slic3r::PrintParams params = upload_params(server, file);
    params.dev_ip              = "localhost" + server.address().substr(server.address().rfind(':'));
    return params;
}
}

TEST_CASE("OrcaPrinterAgent forwards a status payload to on_message_fn", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    std::string got_id, got_payload;
    agent.set_on_message_fn([&](std::string id, std::string p){ got_id = std::move(id); got_payload = std::move(p); });
    agent.deliver_to_sink("dev-1", R"({"print":{"command":"push_status","msg":0}})", /*local=*/false);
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

    const std::string frame = R"({"print":{"command":"pause","result":0,"relay_code":"CONNECTOR_OFFLINE"}})";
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

    const std::string frame = R"({"print":{"command":"push_status","msg":0,"relay_code":""}})";
    agent.deliver_to_sink("dev-relay-1", frame, /*local=*/false);
    CHECK(got_payload == frame);
    CHECK(relay_errors == 0);
}

TEST_CASE("a status report is forwarded unchanged", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    std::string last_payload;
    agent.set_on_message_fn([&](std::string, std::string p){ last_payload = std::move(p); });
    agent.deliver_to_sink("dev-1",
        R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_fms":true}}}})",
        /*local=*/false);
    const std::string frame = R"({"print":{"command":"push_status","msg":1,"print_percent":20}})";
    agent.deliver_to_sink("dev-1", frame, /*local=*/false);
    // Nozzles come from the printer's own device.nozzle: nothing is added to a report.
    CHECK(last_payload == frame);
}

TEST_CASE("the manifest is requested until a usable reply arrives, one request at a time", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    const std::string status = R"({"print":{"command":"push_status","msg":1}})";
    const auto        sent   = std::chrono::steady_clock::now();

    // The connect sequence's request is in flight: a report does not ask again.
    agent.note_manifest_requested("dev-m", sent);
    CHECK_FALSE(agent.observe_manifest("dev-m", status, sent));

    // A failed reply advertises nothing, and the request's 10 s still run: no report asks again
    // before they are over, and the first one after asks once.
    CHECK_FALSE(agent.observe_manifest("dev-m", R"({"info":{"command":"get_capabilities","sequence_id":"20004","result":-4}})", sent));
    CHECK_FALSE(agent.observe_manifest("dev-m", status, sent + std::chrono::seconds(1)));
    CHECK_FALSE(agent.observe_manifest("dev-m", status, sent + std::chrono::milliseconds(9999)));
    CHECK(agent.observe_manifest("dev-m", status, sent + std::chrono::seconds(10)));
    CHECK_FALSE(agent.observe_manifest("dev-m", status, sent + std::chrono::seconds(11)));
    CHECK_FALSE(agent.supports_command("dev-m", "print.ams_get_rfid"));

    // Nor is one whose result is not the integer OPCP defines.
    agent.observe_manifest("dev-m", R"({"info":{"command":"get_capabilities","sequence_id":"20005","result":"success","capabilities":{"flags":{"support_fms":true}}}})",
                           sent + std::chrono::seconds(12));
    CHECK_FALSE(agent.observe_manifest("dev-m", status, sent + std::chrono::seconds(13)));
    CHECK(agent.observe_manifest("dev-m", status, sent + std::chrono::seconds(20)));
    CHECK_FALSE(agent.supports_command("dev-m", "print.ams_get_rfid"));

    // A reply with result 0 is usable whatever it advertises: it ends the request, and no further
    // one goes.
    agent.observe_manifest("dev-m", R"({"info":{"command":"get_capabilities","sequence_id":"20006","result":0}})",
                           sent + std::chrono::seconds(21));
    CHECK_FALSE(agent.observe_manifest("dev-m", status, sent + std::chrono::seconds(40)));
}

TEST_CASE("a tool switch goes only to a printer whose manifest says support_tool_select", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    // No manifest yet, or one that leaves the flag out, sends it as null or as anything but true.
    CHECK_FALSE(agent.supports_command("dev-ts", "print.select_extruder"));
    for (const char* flag : {"", R"("support_tool_select":null)", R"("support_tool_select":false)", R"("support_tool_select":1)"}) {
        INFO(flag);
        agent.observe_manifest("dev-ts", std::string(R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{)") + flag + "}}}}");
        CHECK_FALSE(agent.supports_command("dev-ts", "print.select_extruder"));
    }
    agent.observe_manifest("dev-ts", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_tool_select":true}}}})");
    CHECK(agent.supports_command("dev-ts", "print.select_extruder"));
    // A later manifest without it takes the switch away again.
    agent.observe_manifest("dev-ts", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{}}}})");
    CHECK_FALSE(agent.supports_command("dev-ts", "print.select_extruder"));
    // The gate holds for the request itself.
    std::string command, prepared;
    CHECK(agent.prepare_outgoing_request("dev-ts", R"({"print":{"command":"select_extruder","sequence_id":"20042","extruder_index":1}})",
                                         command, prepared) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
}

TEST_CASE("the manifest's support_nozzle_rack_control gates the nozzle rack commands", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    const std::vector<std::string> requests = {
        R"({"print":{"command":"nozzle_rack_move","sequence_id":"20071","rack_id":"rack-a","position":"a_top"}})",
        R"({"print":{"command":"nozzle_rack_read","sequence_id":"20072","rack_id":"rack-a","position_id":1}})",
        R"({"print":{"command":"nozzle_rack_confirm","sequence_id":"20073","rack_id":"rack-a","position_id":1}})",
    };
    std::string command, prepared;
    for (const std::string& request : requests) {
        INFO(request);
        CHECK(agent.prepare_outgoing_request("dev-rack", request, command, prepared) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    agent.observe_manifest("dev-rack", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_nozzle_rack_control":true}}}})");
    for (const std::string& request : requests) {
        INFO(request);
        CHECK(agent.prepare_outgoing_request("dev-rack", request, command, prepared) == BAMBU_NETWORK_SUCCESS);
    }

    agent.observe_manifest("dev-rack", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{}}}})");
    for (const std::string& request : requests) {
        INFO(request);
        CHECK(agent.prepare_outgoing_request("dev-rack", request, command, prepared) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
}

TEST_CASE("the manifest's support_files_batch and support_print_history_delete gate their requests", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    CHECK_FALSE(agent.supports_command("dev-b", "info.delete_print_history"));
    CHECK_FALSE(agent.supports_feature("dev-b", "files_batch"));
    CHECK_FALSE(agent.supports_feature("dev-b", "print_history_delete"));
    for (const char* flag : {"", R"("support_files_batch":null,"support_print_history_delete":false)",
                             R"("support_files_batch":false,"support_print_history_delete":1)"}) {
        INFO(flag);
        agent.observe_manifest("dev-b", std::string(R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{)") + flag + "}}}}");
        CHECK_FALSE(agent.supports_command("dev-b", "info.delete_print_history"));
        CHECK_FALSE(agent.supports_feature("dev-b", "files_batch"));
        CHECK_FALSE(agent.supports_feature("dev-b", "print_history_delete"));
    }
    agent.observe_manifest("dev-b", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_files_batch":true,"support_print_history_delete":true}}}})");
    CHECK(agent.supports_command("dev-b", "info.delete_print_history"));
    CHECK(agent.supports_feature("dev-b", "files_batch"));
    CHECK(agent.supports_feature("dev-b", "print_history_delete"));
    std::string command, prepared;
    CHECK(agent.prepare_outgoing_request("dev-b", R"({"info":{"command":"delete_print_history","sequence_id":"20043","all":true}})",
                                         command, prepared) == BAMBU_NETWORK_SUCCESS);
    // A later manifest without the flags takes both away again.
    agent.observe_manifest("dev-b", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{}}}})");
    CHECK_FALSE(agent.supports_command("dev-b", "info.delete_print_history"));
    CHECK_FALSE(agent.supports_feature("dev-b", "files_batch"));
    CHECK(agent.prepare_outgoing_request("dev-b", R"({"info":{"command":"delete_print_history","sequence_id":"20043","all":true}})",
                                         command, prepared) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
}

TEST_CASE("an emergency stop, motors off and a console script go to every printer as built, before any manifest", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    // None of them has a gate (OPCP 05, Summary), so they go out whatever the manifest says; a printer that
    // does not implement one answers -19, and the device layer reads its reason.
    for (const nlohmann::json& request : {Slic3r::OPCP::print::emergency_stop(20022), Slic3r::OPCP::print::motors_off(20041),
                                          Slic3r::OPCP::print::gcode_line(20011, Slic3r::OPCP::gcode_script("G28\r\nM105"))}) {
        INFO(request.dump());
        std::string command, prepared;
        REQUIRE(agent.prepare_outgoing_request("dev-es", request.dump(), command, prepared) == BAMBU_NETWORK_SUCCESS);
        CHECK(command == "print." + request["print"]["command"].get<std::string>());
        CHECK(nlohmann::json::parse(prepared) == request);
    }
}

TEST_CASE("a report OPCP cannot place is dropped before anything reads it", "[OrcaPrinterAgent]") {
    Probe       agent("/tmp");
    int         delivered = 0;
    std::string last;
    agent.set_on_message_fn([&](std::string, std::string payload) {
        ++delivered;
        last = std::move(payload);
    });
    // A status report without a msg of 0 or 1 cannot be merged, and one with two namespaces cannot be
    // read as either.
    for (const char* report : {R"({"print":{"command":"push_status","print_percent":20}})",
                               R"({"print":{"command":"push_status","msg":"0","print_percent":20}})",
                               R"({"print":{"command":"push_status","msg":2,"print_percent":20}})",
                               R"({"print":{"command":"push_status","msg":0},"info":{"command":"get_version","result":0,"module":[]}})",
                               R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_fms":true}}},"event":{"event":"client.connected"}})"}) {
        INFO(report);
        agent.deliver_to_sink("dev-drop", report, /*local=*/false);
    }
    CHECK(delivered == 0);
    // The manifest in the two-namespace report was not taken either.
    CHECK_FALSE(agent.supports_command("dev-drop", "print.ams_control"));

    // A key beside the one namespace is ignored, as t_utc beside print is.
    const std::string report = R"({"print":{"command":"push_status","msg":1,"print_percent":20},"t_utc":1763020800000})";
    agent.deliver_to_sink("dev-drop", report, /*local=*/false);
    CHECK(delivered == 1);
    CHECK(last == report);
}

TEST_CASE("the manifest gates the purification skip and drying", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.observe_manifest("dev-g", R"({"info":{"command":"get_capabilities","result":0,
        "capabilities":{"flags":{"support_air_purification":true}}}})");
    CHECK(agent.supports_command("dev-g", "print.close_air_filt"));
    CHECK_FALSE(agent.supports_command("dev-g", "print.ams_filament_drying"));
    // The timelapse storage check is gated by the device layer, which also reads support_timelapse in status.
    CHECK(agent.supports_command("dev-g", "camera.ipcam_get_media_info"));
    CHECK(agent.supports_command("dev-g", "camera.ipcam_delete_oldest_timelapse"));

    // A null flag is unknown, so its gate stays shut.
    agent.observe_manifest("dev-g", R"({"info":{"command":"get_capabilities","result":0,
        "capabilities":{"flags":{"support_remote_dry":true,"support_air_purification":null}}}})");
    CHECK_FALSE(agent.supports_command("dev-g", "print.close_air_filt"));
    CHECK(agent.supports_command("dev-g", "print.ams_filament_drying"));

    // The flag is a level: 1 purifies inside, 2 outside too, 0 not at all; an older manifest's true is 1.
    for (const auto& [level, offered] : {std::pair{"1", true}, std::pair{"2", true}, std::pair{"0", false}, std::pair{"false", false}}) {
        agent.observe_manifest("dev-g", std::string(R"({"info":{"command":"get_capabilities","result":0,
        "capabilities":{"flags":{"support_air_purification":)") + level + "}}}}");
        CHECK(agent.supports_command("dev-g", "print.close_air_filt") == offered);
    }
}

TEST_CASE("an unanswered manifest request is repeated only after the 10 s reply time", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    const std::string status = R"({"print":{"command":"push_status","msg":1}})";
    const auto sent = std::chrono::steady_clock::now();

    agent.note_manifest_requested("dev-t", sent);
    CHECK_FALSE(agent.observe_manifest("dev-t", status, sent + std::chrono::seconds(5)));
    CHECK_FALSE(agent.observe_manifest("dev-t", status, sent + std::chrono::milliseconds(9999)));
    // The reply time is over: the request counts as lost and one more goes out, then waits again.
    CHECK(agent.observe_manifest("dev-t", status, sent + std::chrono::seconds(10)));
    CHECK_FALSE(agent.observe_manifest("dev-t", status, sent + std::chrono::seconds(15)));
    CHECK(agent.observe_manifest("dev-t", status, sent + std::chrono::seconds(20)));
}

TEST_CASE("a manifest the printer pushes replaces the capabilities and leaves a request in flight", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.note_manifest_requested("dev-p");
    agent.observe_manifest("dev-p", R"({"info":{"command":"get_capabilities","sequence_id":"20004","result":0,
        "capabilities":{"flags":{"support_fms":true},"topology":{"tools":[{"id":"T0"}],"material_units":[]}}}})");
    CHECK(agent.supports_command("dev-p", "print.ams_control"));

    // A fan or unit change: the printer pushes its whole manifest unasked, which replaces the flags.
    agent.note_manifest_requested("dev-p");
    agent.observe_manifest("dev-p", R"({"info":{"command":"get_capabilities","result":0,
        "capabilities":{"flags":{"support_fms":false},"topology":{"tools":[{"id":"T0"}],"material_units":[]}}}})");
    CHECK_FALSE(agent.supports_command("dev-p", "print.ams_control"));
    // It answers no request, so the one in flight still waits for its reply.
    CHECK_FALSE(agent.observe_manifest("dev-p", R"({"print":{"command":"push_status","msg":1,"ams":{"ams":[{"id":"3","tray":[]}]}}})"));
}

TEST_CASE("status naming a unit or tool the manifest does not describe asks for the manifest once", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    auto reply = [&agent](const std::string& topology) {
        agent.observe_manifest("dev-u", R"({"info":{"command":"get_capabilities","sequence_id":"20004","result":0,"capabilities":{"topology":)" +
                                            topology + "}}}");
    };
    auto units = [](const std::string& ids) {
        return R"({"print":{"command":"push_status","msg":1,"ams":{"ams":[)" + ids + "]}}}";
    };
    const std::string tools_0_to_2 = R"({"print":{"command":"push_status","msg":1,"device":{"extruder":{"state":3,"info":[{"id":0},{"id":1},{"id":2}]}}}})";

    agent.note_manifest_requested("dev-u");
    reply(R"({"tools":[{"id":"T0"},{"id":"T1"}],"material_units":[{"ams_id":0,"model":"Box","lane_count":4,"feeds":["T0"],"dryer":false,"rfid":false}]})");
    CHECK_FALSE(agent.observe_manifest("dev-u", units(R"({"id":"0","tray":[]})")));

    // Unit 1 shows in status before any manifest describes it: one request, held while in flight.
    CHECK(agent.observe_manifest("dev-u", units(R"({"id":"0","tray":[]},{"id":"1","tray":[]})")));
    CHECK_FALSE(agent.observe_manifest("dev-u", units(R"({"id":"0","tray":[]},{"id":"1","tray":[]})")));
    // The reply still leaves it out: no further request for it, however often status names it.
    reply(R"({"tools":[{"id":"T0"},{"id":"T1"}],"material_units":[{"ams_id":0,"model":"Box","lane_count":4,"feeds":["T0"],"dryer":false,"rfid":false}]})");
    CHECK_FALSE(agent.observe_manifest("dev-u", units(R"({"id":"0","tray":[]},{"id":"1","tray":[]})")));

    // A tool the topology does not list asks once too.
    CHECK(agent.observe_manifest("dev-u", tools_0_to_2));
    reply(R"({"tools":[{"id":"T0"},{"id":"T1"},{"id":"T2"}],"material_units":[{"ams_id":1,"model":"Box","lane_count":4,"feeds":["T0"],"dryer":false,"rfid":false}]})");
    CHECK_FALSE(agent.observe_manifest("dev-u", tools_0_to_2));

    // Unit 1 was described, then a manifest drops it while status still names it: asked again.
    CHECK_FALSE(agent.observe_manifest("dev-u", units(R"({"id":"1","tray":[]})")));
    reply(R"({"tools":[{"id":"T0"},{"id":"T1"},{"id":"T2"}],"material_units":[]})");
    CHECK(agent.observe_manifest("dev-u", units(R"({"id":"1","tray":[]})")));

    // A topology without tools[] leaves the tools unchecked.
    reply(R"({"material_units":[{"ams_id":1,"model":"Box","lane_count":4,"feeds":["T0"],"dryer":false,"rfid":false}]})");
    CHECK_FALSE(agent.observe_manifest("dev-u", R"({"print":{"command":"push_status","msg":1,"device":{"extruder":{"state":5,"info":[{"id":4}]}}}})"));
}
TEST_CASE("OrcaPrinterAgent gates the filament commands on the manifest's flags and fails closed", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.deliver_to_sink("orca-caps", R"({
        "info": {
            "command": "get_capabilities",
            "result": 0,
            "capabilities": {"flags": {"support_fms": true, "support_filament_slots": true, "support_filament_mapping": true}}
        }
    })", false);

    CHECK(agent.supports_feature("orca-caps", "fms"));
    CHECK(agent.supports_feature("orca-caps", "filament_mapping"));
    CHECK_FALSE(agent.supports_feature("orca-caps", "support_filament_setting_inprinting"));
    CHECK_FALSE(agent.supports_feature("orca-caps", "support_filament_32_colors"));
    CHECK(agent.supports_command("orca-caps", "print.ams_filament_setting"));
    // support_fms covers every feeder command; nothing lists them one by one.
    CHECK(agent.supports_command("orca-caps", "print.ams_change_filament"));
    CHECK(agent.supports_command("orca-caps", "print.ams_get_rfid"));
    CHECK(agent.supports_command("orca-caps", "print.ams_control"));

    agent.deliver_to_sink("orca-caps", R"({
        "info": {
            "command": "get_capabilities",
            "result": 0,
            "capabilities": {"flags": {
                "support_filament_slots": true,
                "support_filament_setting_while_printing": true,
                "support_filament_32_colors": true
            }}
        }
    })", false);
    CHECK(agent.supports_feature("orca-caps", "support_filament_setting_inprinting"));
    CHECK(agent.supports_feature("orca-caps", "support_filament_32_colors"));

    // The retired command list and feature map advertise nothing.
    agent.deliver_to_sink("orca-caps", R"({
        "info": {
            "command": "get_capabilities",
            "result": 0,
            "supported_features": {"fms": true, "filament_slots": true, "filament_mapping": true},
            "supported_commands": ["print.ams_control", "print.ams_filament_setting"],
            "capabilities": {"protocol": {"features": {"fms": true}, "supported_commands": ["print.ams_control"]}}
        }
    })", false);

    CHECK_FALSE(agent.supports_feature("orca-caps", "fms"));
    CHECK_FALSE(agent.supports_feature("orca-caps", "filament_mapping"));
    CHECK_FALSE(agent.supports_feature("orca-caps", "support_filament_setting_inprinting"));
    CHECK_FALSE(agent.supports_feature("orca-caps", "support_filament_32_colors"));
    CHECK_FALSE(agent.supports_command("orca-caps", "print.ams_filament_setting"));
    CHECK_FALSE(agent.supports_command("orca-caps", "print.ams_change_filament"));
    CHECK_FALSE(agent.supports_command("orca-caps", "print.ams_control"));
    CHECK(agent.supports_command("orca-caps", "print.gcode_file"));
}

// The active LAN printer's camera orientation, as OPCP's ipcam object reports it.
TEST_CASE("OrcaPrinterAgent records the active LAN camera's orientation", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    Probe agent("/tmp");
    REQUIRE(agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-cam", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""}) == BAMBU_NETWORK_SUCCESS);

    bool flip_horizontal = false;
    bool flip_vertical   = false;
    int  rotation        = 45;
    CHECK_FALSE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation)); // nothing reported yet

    // A full push_status carries the whole ipcam domain, orientation included.
    agent.deliver_to_sink(
        "dev-cam",
        R"({"print":{"command":"push_status","msg":0,"ipcam":{"flip_h":true,"flip_v":true,"rotation":90}}})",
        /*local=*/true);
    REQUIRE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    CHECK(flip_horizontal);
    CHECK(flip_vertical);
    CHECK(rotation == 90);

    // Another printer's report never touches the active one.
    agent.deliver_to_sink("dev-other", R"({"print":{"command":"push_status","msg":0,"ipcam":{"rotation":180}}})", /*local=*/true);
    REQUIRE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    CHECK(rotation == 90);

    // A diff that omits ipcam says nothing about the camera and keeps the standing values.
    agent.deliver_to_sink("dev-cam", R"({"print":{"command":"push_status","msg":1,"print_percent":30}})", /*local=*/true);
    REQUIRE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    CHECK(flip_horizontal);
    CHECK(rotation == 90);

    // A full snapshot with ipcam but no orientation keys means the defaults.
    agent.deliver_to_sink("dev-cam", R"({"print":{"command":"push_status","msg":0,"ipcam":{}}})", /*local=*/true);
    REQUIRE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    CHECK_FALSE(flip_horizontal);
    CHECK_FALSE(flip_vertical);
    CHECK(rotation == 0);

    // A full snapshot without ipcam at all forgets the camera, orientation included: the
    // standing values must not outlive it.
    agent.deliver_to_sink(
        "dev-cam",
        R"({"print":{"command":"push_status","msg":0,"ipcam":{"flip_h":true,"rotation":180}}})",
        /*local=*/true);
    REQUIRE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    CHECK(rotation == 180);
    agent.deliver_to_sink("dev-cam", R"({"print":{"command":"push_status","msg":0}})", /*local=*/true);
    CHECK_FALSE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    // A later snapshot that carries ipcam again reports the reset values, not the old ones.
    agent.deliver_to_sink("dev-cam", R"({"print":{"command":"push_status","msg":0,"ipcam":{}}})", /*local=*/true);
    REQUIRE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    CHECK_FALSE(flip_horizontal);
    CHECK_FALSE(flip_vertical);
    CHECK(rotation == 0);

    // A diff merges per key: one orientation field does not replace the other two.
    agent.deliver_to_sink(
        "dev-cam",
        R"({"print":{"command":"push_status","msg":0,"ipcam":{"flip_h":true,"flip_v":true,"rotation":180}}})",
        /*local=*/true);
    REQUIRE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    CHECK(rotation == 180);
    agent.deliver_to_sink("dev-cam", R"({"print":{"command":"push_status","msg":1,"ipcam":{"rotation":90}}})", /*local=*/true);
    REQUIRE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    CHECK(flip_horizontal);
    CHECK(flip_vertical);
    CHECK(rotation == 90);

    agent.disconnect_printer();
}

struct CloudOrientationStub : Slic3r::OrcaCloudServiceAgent
{
    CloudOrientationStub() : OrcaCloudServiceAgent("/tmp") {}
    std::string device   = "dev-cloud";
    bool        known    = false;
    bool        flip_h   = false;
    bool        flip_v   = false;
    int         rotation = 0;

    bool printer_camera_orientation(const std::string& dev_id, bool& flip_horizontal, bool& flip_vertical,
                                     int& out_rotation) override
    {
        if (!known || dev_id != device)
            return false;
        flip_horizontal = flip_h;
        flip_vertical   = flip_v;
        out_rotation    = rotation;
        return true;
    }
};

TEST_CASE("OrcaPrinterAgent records a Cloud printer's camera orientation", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    auto  cloud = std::make_shared<CloudOrientationStub>();
    cloud->set_api_base_url("http://127.0.0.1:1");
    cloud->known    = true;
    cloud->flip_h   = true;
    cloud->flip_v   = false;
    cloud->rotation = 180;
    agent.set_cloud_agent(cloud);
    REQUIRE(agent.set_user_selected_machine("dev-cloud") == BAMBU_NETWORK_SUCCESS);

    bool flip_horizontal = false;
    bool flip_vertical   = true;
    int  rotation        = 0;
    REQUIRE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    CHECK(flip_horizontal);
    CHECK_FALSE(flip_vertical);
    CHECK(rotation == 180);
    CHECK(agent.get_camera_stream_mode() == Slic3r::CameraStreamMode::webrtc);

    // Selecting another printer reads that printer's checkpoint, not the previous one.
    REQUIRE(agent.set_user_selected_machine("dev-other") == BAMBU_NETWORK_SUCCESS);
    CHECK_FALSE(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    REQUIRE(agent.set_user_selected_machine("dev-cloud") == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.get_camera_orientation(flip_horizontal, flip_vertical, rotation));
    agent.set_user_selected_machine("");
}

// The active LAN printer's stream: the first entry of ipcam.streams whose mode the app plays.
TEST_CASE("OrcaPrinterAgent plays the first stream it knows from ipcam.streams", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    Probe agent("/tmp");
    REQUIRE(agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-stream", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""}) == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.get_camera_stream_mode() == Slic3r::CameraStreamMode::none);

    agent.deliver_to_sink(
        "dev-stream",
        R"({"print":{"command":"push_status","msg":0,"ipcam":{"streams":[{"mode":"webrtc","url":"webrtc://192.0.2.7/cam"},{"mode":"http","url":"http://192.0.2.7/stream"},{"mode":"rtsp","url":"rtsp://192.0.2.7/live"}]}}})",
        /*local=*/true);
    CHECK(agent.get_camera_stream_mode() == Slic3r::CameraStreamMode::http);
    CHECK(agent.get_camera_url() == "http://192.0.2.7/stream");

    // A diff withdraws the stream with an empty list.
    agent.deliver_to_sink("dev-stream", R"({"print":{"command":"push_status","msg":1,"ipcam":{"streams":[]}}})", /*local=*/true);
    CHECK(agent.get_camera_stream_mode() == Slic3r::CameraStreamMode::none);
    CHECK(agent.get_camera_url().empty());

    agent.disconnect_printer();
}

TEST_CASE("OrcaPrinterAgent clears cached capabilities when a device is unbound", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.deliver_to_sink("orca-forget", R"({
        "info": {
            "command": "get_capabilities",
            "result": 0,
            "capabilities": {"flags": {"support_filament_slots": true}}
        }
    })", false);
    REQUIRE(agent.supports_command("orca-forget", "print.ams_filament_setting"));

    agent.unbind("orca-forget");
    CHECK_FALSE(agent.supports_command("orca-forget", "print.ams_filament_setting"));
}

TEST_CASE("OrcaPrinterAgent keeps setting_id on AMS metadata and gates the request", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.deliver_to_sink("orca-ams-write", R"({
        "info": {
            "command": "get_capabilities",
            "result": 0,
            "capabilities": {"flags": {"support_fms": false, "support_filament_slots": true}}
        }
    })", false);

    const std::string request = R"({"print":{"command":"ams_filament_setting","sequence_id":"9","tray_info_idx":"GFL99","setting_id":"preset-setting"}})";
    std::string command;
    std::string prepared;
    CHECK(agent.prepare_outgoing_request("orca-ams-write", request, command, prepared) == BAMBU_NETWORK_SUCCESS);
    CHECK(command == "print.ams_filament_setting");
    const nlohmann::json parsed = nlohmann::json::parse(prepared);
    CHECK(parsed["print"]["setting_id"] == "preset-setting");
    CHECK(parsed["print"]["tray_info_idx"] == "GFL99");

    agent.deliver_to_sink("orca-ams-write", R"({
        "info": {
            "command": "get_capabilities",
            "result": 0,
            "capabilities": {"flags": {"support_filament_slots": false}}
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

TEST_CASE("A printer stored with an https address connects over plain ws", "[OrcaPrinterAgent]") {
    // The address keeps the scheme it was typed with, and the device layer asks for TLS; OPCP has
    // no LAN TLS, so the session to this plain broker still comes up.
    orca_mqtt_test::MockBroker broker;
    LocalConnectLog            log;
    OrcaPrinterAgent           agent("/tmp");
    log.attach(agent);
    REQUIRE(agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "https://127.0.0.1:" + std::to_string(broker.port()), "",
                                                                  "orcasonar", "code", /*use_ssl=*/true, ""}) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(log.wait(Slic3r::ConnectStatusOk, 1));
    CHECK(broker.wait_subscribed("device/dev-1/report"));
    agent.disconnect_printer();
}

TEST_CASE("OrcaPrinterAgent::resolve_upload_origin targets the requested printer over plain http", "[OrcaPrinterAgent]") {
    std::string origin;

    // A job with its own dev_ip uses that host and the default 8280 when no port is given.
    REQUIRE(Probe::resolve_upload_origin("192.168.1.20", "", "", "dev-1", origin));
    CHECK(origin == "http://192.168.1.20:8280");

    // An embedded port is kept, and a typed scheme changes nothing: OPCP has no LAN TLS.
    REQUIRE(Probe::resolve_upload_origin("printer.local:9000", "", "", "dev-1", origin));
    CHECK(origin == "http://printer.local:9000");
    REQUIRE(Probe::resolve_upload_origin("https://printer.local", "", "", "dev-1", origin));
    CHECK(origin == "http://printer.local:8280");
    REQUIRE(Probe::resolve_upload_origin("http://printer.local", "", "", "dev-1", origin));
    CHECK(origin == "http://printer.local:8280");

    // A bracketed IPv6 host keeps its brackets and never gains a second port.
    REQUIRE(Probe::resolve_upload_origin("[::1]:9000", "", "", "dev-1", origin));
    CHECK(origin == "http://[::1]:9000");
    REQUIRE(Probe::resolve_upload_origin("[::1]", "dev-1", "ws://[::1]:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://[::1]:8123");

    // A bare host takes the live session's actual port when that session is the
    // requested printer, also when the address was typed with https://.
    REQUIRE(Probe::resolve_upload_origin("printer.local", "dev-1", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:8123");
    REQUIRE(Probe::resolve_upload_origin("https://printer.local", "dev-1", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:8123");

    // An explicit port stands, even beside a matching session on another port.
    REQUIRE(Probe::resolve_upload_origin("printer.local:80", "dev-1", "ws://printer.local:8280/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:80");

    // A session that belongs to another printer supplies neither its port nor its host.
    REQUIRE(Probe::resolve_upload_origin("printer.local", "dev-2", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:8280");

    // Without a dev_ip, only a session for the requested printer is usable.
    REQUIRE(Probe::resolve_upload_origin("", "dev-1", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK(origin == "http://printer.local:8123");
    CHECK_FALSE(Probe::resolve_upload_origin("", "dev-2", "ws://printer.local:8123/mqtt", "dev-1", origin));
    CHECK_FALSE(Probe::resolve_upload_origin("", "", "", "dev-1", origin));
}

// A files.* reply as the agent reads it; text that is not JSON gives a value that is not an object.
static nlohmann::json answer(const char* text) { return nlohmann::json::parse(text, nullptr, false); }

TEST_CASE("the free-space answer is read as a 64-bit free_bytes", "[OrcaPrinterAgent]") {
    std::uint64_t free_bytes = 0;

    REQUIRE(Probe::parse_files_space_answer(answer(R"({"free_bytes": 123456})"), free_bytes));
    CHECK(free_bytes == 123456u);
    REQUIRE(Probe::parse_files_space_answer(answer(R"({"free_bytes": 5000000000})"), free_bytes));
    CHECK(free_bytes == 5000000000ull);

    CHECK_FALSE(Probe::parse_files_space_answer(answer(""), free_bytes));
    CHECK_FALSE(Probe::parse_files_space_answer(answer("not json"), free_bytes));
    CHECK_FALSE(Probe::parse_files_space_answer(answer("{}"), free_bytes));
    CHECK_FALSE(Probe::parse_files_space_answer(answer(R"({"free_bytes": -1})"), free_bytes));
    CHECK_FALSE(Probe::parse_files_space_answer(answer(R"({"free_bytes": "123"})"), free_bytes));
    CHECK_FALSE(Probe::parse_files_space_answer(answer(R"({"free_bytes": 1.5})"), free_bytes));
    CHECK_FALSE(Probe::parse_files_space_answer(answer("[]"), free_bytes));
}

// A search answer with the given USN, LOCATION and extra header lines, CRLF-terminated as a Printer sends it.
static std::string ssdp_answer(const std::string& usn, const std::string& location, const std::string& extra = "")
{
    return "HTTP/1.1 200 OK\r\nEXT: \r\nST: urn:orcaslicer-org:device:orcasonar\r\nUSN: " + usn + "\r\nLOCATION: " + location +
           "\r\nCACHE-CONTROL: max-age=180\r\n" + extra + "\r\n";
}

TEST_CASE("the SSDP search asks for OPCP printers alone", "[OrcaPrinterAgent][Discovery]") {
    CHECK(Probe::build_ssdp_search() == "M-SEARCH * HTTP/1.1\r\n"
                                         "HOST: 239.255.255.250:1900\r\n"
                                         "MAN: \"ssdp:discover\"\r\n"
                                         "MX: 2\r\n"
                                         "ST: urn:orcaslicer-org:device:orcasonar\r\n"
                                         "\r\n");
}

TEST_CASE("a search answer carries the printer's whole identity", "[OrcaPrinterAgent][Discovery]") {
    nlohmann::json machine;
    REQUIRE(Probe::parse_ssdp_answer(ssdp_answer("uuid:printer-0a1b2c3d4e::urn:orcaslicer-org:device:orcasonar", "http://192.0.2.10:8280/",
                                                 "DEVICE-NAME.ORCASLICER.ORG: Workshop Q1 Pro\r\nMODEL-ID.ORCASLICER.ORG: Qidi-Q1Pro\r\n"),
                                     "192.0.2.10", machine));
    CHECK(machine["dev_id"] == "printer-0a1b2c3d4e");
    CHECK(machine["connection_name"] == "printer-0a1b2c3d4e");
    CHECK(machine["dev_name"] == "Workshop Q1 Pro");
    CHECK(machine["dev_type"] == "Qidi-Q1Pro");
    CHECK(machine["dev_ip"] == "192.0.2.10:8280");
    CHECK(machine["connect_type"] == "lan");
    CHECK(machine["bind_state"] == "free");

    SECTION("header names and the uuid: prefix in any case, values trimmed, UTF-8 kept") {
        REQUIRE(Probe::parse_ssdp_answer("HTTP/1.1 200 OK\nusn:  UUID: printer-1 ::URN:OrcaSlicer-org:device:OrcaSonar \nLocation: http://192.0.2.10:8280/\n"
                                         "device-name.orcaslicer.org:   Werkstatt Drücker  \nModel-Id.OrcaSlicer.Org: Qidi-Q1Pro\n\n",
                                         "192.0.2.10", machine));
        CHECK(machine["dev_id"] == "printer-1");
        CHECK(machine["dev_name"] == "Werkstatt Drücker");
        CHECK(machine["dev_type"] == "Qidi-Q1Pro");
    }

    SECTION("the address is the datagram's source with LOCATION's port, 8280 when it has none") {
        const std::string usn = "uuid:printer-1::urn:orcaslicer-org:device:orcasonar";
        REQUIRE(Probe::parse_ssdp_answer(ssdp_answer(usn, "http://printer-1.local:8281/"), "192.0.2.20", machine));
        CHECK(machine["dev_ip"] == "192.0.2.20:8281");
        REQUIRE(Probe::parse_ssdp_answer(ssdp_answer(usn, "http://192.0.2.10/"), "192.0.2.20", machine));
        CHECK(machine["dev_ip"] == "192.0.2.20:8280");
    }

    SECTION("an announcement is read the same way") {
        REQUIRE(Probe::parse_ssdp_answer("NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nNT: urn:orcaslicer-org:device:orcasonar\r\n"
                                         "NTS: ssdp:alive\r\nUSN: uuid:printer-1::urn:orcaslicer-org:device:orcasonar\r\n"
                                         "LOCATION: http://192.0.2.10:8280/\r\nDEVICE-NAME.ORCASLICER.ORG: Shelf\r\n\r\n",
                                         "192.0.2.10", machine));
        CHECK(machine["dev_id"] == "printer-1");
        CHECK(machine["dev_name"] == "Shelf");
    }
}

TEST_CASE("a printer that gives no name or model keeps the placeholder", "[OrcaPrinterAgent][Discovery]") {
    const std::string usn = "uuid:printer-1::urn:orcaslicer-org:device:orcasonar";
    nlohmann::json    machine;

    REQUIRE(Probe::parse_ssdp_answer(ssdp_answer(usn, "http://192.0.2.10:8280/"), "192.0.2.10", machine));
    CHECK(machine["dev_name"] == "orcasonar");
    CHECK(machine["dev_type"] == "orcasonar");

    // An empty value counts as absent; each header stands on its own.
    REQUIRE(Probe::parse_ssdp_answer(ssdp_answer(usn, "http://192.0.2.10:8280/", "DEVICE-NAME.ORCASLICER.ORG:   \r\nMODEL-ID.ORCASLICER.ORG: Qidi-Q1Pro\r\n"),
                                     "192.0.2.10", machine));
    CHECK(machine["dev_name"] == "orcasonar");
    CHECK(machine["dev_type"] == "Qidi-Q1Pro");
}

TEST_CASE("an answer that names no OPCP printer is ignored", "[OrcaPrinterAgent][Discovery]") {
    const std::string type     = "::urn:orcaslicer-org:device:orcasonar";
    const std::string location = "http://192.0.2.10:8280/";
    nlohmann::json    machine;

    // No device id in the USN.
    CHECK_FALSE(Probe::parse_ssdp_answer(ssdp_answer("uuid:" + type, location), "192.0.2.10", machine));
    CHECK_FALSE(Probe::parse_ssdp_answer(ssdp_answer("uuid:   " + type, location), "192.0.2.10", machine));
    CHECK_FALSE(Probe::parse_ssdp_answer(ssdp_answer("printer-1" + type, location), "192.0.2.10", machine));
    CHECK_FALSE(Probe::parse_ssdp_answer(ssdp_answer("uuid:printer-1", location), "192.0.2.10", machine));
    // Another UPnP device's type, as a router announces or a device that answers every search.
    CHECK_FALSE(Probe::parse_ssdp_answer(ssdp_answer("uuid:printer-1::urn:schemas-upnp-org:device:Basic:1", location), "192.0.2.10", machine));
    CHECK_FALSE(Probe::parse_ssdp_answer(ssdp_answer("uuid:printer-1::upnp:rootdevice", location), "192.0.2.10", machine));
    // LOCATION missing, without a scheme, or with a port that is not a number.
    CHECK_FALSE(Probe::parse_ssdp_answer("HTTP/1.1 200 OK\r\nUSN: uuid:printer-1" + type + "\r\n\r\n", "192.0.2.10", machine));
    CHECK_FALSE(Probe::parse_ssdp_answer(ssdp_answer("uuid:printer-1" + type, "192.0.2.10:8280"), "192.0.2.10", machine));
    CHECK_FALSE(Probe::parse_ssdp_answer(ssdp_answer("uuid:printer-1" + type, "http://192.0.2.10:mqtt/"), "192.0.2.10", machine));
    // No source address to reach it at.
    CHECK_FALSE(Probe::parse_ssdp_answer(ssdp_answer("uuid:printer-1" + type, location), "", machine));
}

TEST_CASE("OrcaPrinterAgent::make_lan_client_id is stable and prefixed", "[OrcaPrinterAgent]") {
    const auto a = Probe::make_lan_client_id("dev-1");
    const auto b = Probe::make_lan_client_id("dev-1");
    CHECK(a == b);                                   // drawn once per process
    CHECK(a.rfind("orcaslicer-lan-dev-1-", 0) == 0);
}

TEST_CASE("the file list answer yields the files and folders of the listed directory", "[OrcaPrinterAgent]") {
    std::vector<Slic3r::PrinterFileEntry> files;
    REQUIRE(Probe::parse_files_list_answer(answer(R"({
        "command": "list", "sequence_id": "20062", "result": 0,
        "root": "gcodes",
        "path": "",
        "entries": [
            {"name": "archive", "path": "archive", "is_dir": true, "size": 4096, "modified": 1762900000},
            {"name": "Cube.gcode", "path": "Cube.gcode", "is_dir": false, "size": 1834512, "modified": 1763012345.75},
            {"name": "Vase.gcode.3mf", "path": "sub/Vase.gcode.3mf", "is_dir": false, "size": 2241907, "modified": 1762998000}
        ],
        "truncated": false
    })"), files));
    REQUIRE(files.size() == 3);
    CHECK(files[0].name == "archive");
    CHECK(files[0].path == "archive");
    CHECK(files[0].is_dir); // a folder, which opens by listing its path
    CHECK(files[1].name == "Cube.gcode");
    CHECK(files[1].path == "Cube.gcode");
    CHECK_FALSE(files[1].is_dir);
    CHECK(files[1].size == 1834512u);
    CHECK(files[1].modified == 1763012345); // fractional seconds truncate
    CHECK(files[2].name == "Vase.gcode.3mf");
    CHECK(files[2].path == "sub/Vase.gcode.3mf");
    CHECK(files[2].size == 2241907u);
    CHECK(files[2].modified == 1762998000);
}

TEST_CASE("the file list answer tolerates incomplete entries", "[OrcaPrinterAgent]") {
    std::vector<Slic3r::PrinterFileEntry> files;
    bool                                  truncated = false;
    REQUIRE(Probe::parse_files_list_answer(answer(R"({
        "root": "gcodes", "path": "", "truncated": true,
        "entries": [
            {"path": "no-name.gcode"},
            {"name": ""},
            "not-an-object",
            {"name": "solo.gcode"},
            {"name": "x.gcode", "is_dir": "yes"}
        ]
    })"), files, &truncated));
    CHECK(truncated);
    REQUIRE(files.size() == 2);
    CHECK(files[0].name == "solo.gcode");
    CHECK(files[0].path == "solo.gcode"); // a missing path falls back to the name
    CHECK(files[0].size == 0u);
    CHECK(files[0].modified == 0);
    CHECK(files[1].name == "x.gcode");    // a non-boolean is_dir is not a directory
    CHECK_FALSE(files[1].is_dir);

    REQUIRE(Probe::parse_files_list_answer(answer(R"({"root": "gcodes", "path": "", "entries": [], "truncated": false})"), files, &truncated));
    CHECK(files.empty());
    CHECK_FALSE(truncated);
}

TEST_CASE("a file list answer without entries is a failure", "[OrcaPrinterAgent]") {
    std::vector<Slic3r::PrinterFileEntry> files;
    CHECK_FALSE(Probe::parse_files_list_answer(answer("not json"), files));
    CHECK_FALSE(Probe::parse_files_list_answer(answer(R"({"root": "gcodes", "path": ""})"), files));
    CHECK_FALSE(Probe::parse_files_list_answer(answer(R"({"entries": "nope"})"), files));
    CHECK_FALSE(Probe::parse_files_list_answer(answer("[]"), files));
}

TEST_CASE("the file metadata answer gives the print time and filament usage", "[OrcaPrinterAgent]") {
    using Catch::Matchers::WithinAbs;
    Slic3r::PrinterFileMetadata meta;
    REQUIRE(Probe::parse_files_metadata_answer(
        answer(R"({"path":"Cube.gcode","size":1834512,"modified":1763012345,"estimated_time":3725,"filament_total":10500.5,"filament_weight_total":31.6,"bed_temp":60,"nozzle_temp":220})"),
        meta));
    CHECK(meta.estimated_time == 3725);
    CHECK_THAT(meta.filament_total, WithinAbs(10500.5, 1e-9));
    CHECK_THAT(meta.filament_weight, WithinAbs(31.6, 1e-9));

    // Missing and non-numeric values count as 0.
    REQUIRE(Probe::parse_files_metadata_answer(answer(R"({"path":"Cube.gcode","size":1,"modified":1,"estimated_time":"soon"})"), meta));
    CHECK(meta.estimated_time == 0);
    CHECK_THAT(meta.filament_total, WithinAbs(0.0, 1e-12));
    CHECK_THAT(meta.filament_weight, WithinAbs(0.0, 1e-12));

    CHECK(meta.plates.empty());

    // A sliced project lists the plates it holds G-code for; anything else in the list is left out.
    REQUIRE(Probe::parse_files_metadata_answer(answer(R"({"path":"Cube.gcode.3mf","size":1,"modified":1,"plates":[1,3,0,"2",5]})"), meta));
    CHECK(meta.plates == std::vector<int>{1, 3, 5});

    CHECK_FALSE(Probe::parse_files_metadata_answer(answer("not json"), meta));
    CHECK_FALSE(Probe::parse_files_metadata_answer(answer("[]"), meta));
}

TEST_CASE("batch files.metadata and files.delete answers keep each entry's outcome", "[OrcaPrinterAgent]") {
    Slic3r::PrinterFileMetadataBatch metadata;
    REQUIRE(Probe::parse_files_metadata_batch_answer(
        answer(R"({"result":-19,"results":[{"path":"Cube.gcode","result":0,"size":10,"modified":1,"estimated_time":3725,"filament_weight_total":31.6},{"path":"box.gcode.3mf","result":0,"size":20,"modified":2,"plates":[1,2]},{"path":"gone.gcode","result":-19,"reason":"no such file"}],"deferred":["big.gcode.3mf"]})"),
        metadata));
    CHECK(metadata.request_result == BAMBU_NETWORK_SUCCESS);
    CHECK(metadata.result == -19);
    REQUIRE(metadata.results.size() == 3);
    CHECK(metadata.results[0].path == "Cube.gcode");
    CHECK(metadata.results[0].result == 0);
    CHECK(metadata.results[0].meta.estimated_time == 3725);
    CHECK(metadata.results[1].meta.plates == std::vector<int>{1, 2});
    CHECK(metadata.results[2].result == -19);
    CHECK(metadata.results[2].reason == "no such file");
    CHECK(metadata.deferred == std::vector<std::string>{"big.gcode.3mf"});

    // A refusal of the whole request carries no results, and a success reply may carry none for a single path.
    REQUIRE(Probe::parse_files_metadata_batch_answer(answer(R"({"result":-19,"reason":"paths too long"})"), metadata));
    CHECK(metadata.result == -19);
    CHECK(metadata.reason == "paths too long");
    CHECK(metadata.results.empty());
    CHECK(metadata.deferred.empty());
    CHECK_FALSE(Probe::parse_files_metadata_batch_answer(answer(R"({"result":0,"results":[{"path":"Cube.gcode"}]})"), metadata));
    CHECK_FALSE(Probe::parse_files_metadata_batch_answer(answer(R"({"result":0,"deferred":"x"})"), metadata));
    CHECK_FALSE(Probe::parse_files_metadata_batch_answer(answer(R"({"results":[]})"), metadata));
    CHECK_FALSE(Probe::parse_files_metadata_batch_answer(answer("[]"), metadata));

    const std::vector<std::string> sent = {"Cube.gcode", "parts/lid.gcode"};
    Slic3r::PrinterFileDeleteOutcome removed;
    REQUIRE(Probe::parse_files_delete_batch_answer(answer(R"({"result":0})"), sent, removed));
    CHECK(removed.answered);
    CHECK(removed.result == 0);
    CHECK(removed.failed.empty());
    REQUIRE(Probe::parse_files_delete_batch_answer(
        answer(R"j({"result":-19,"reason":"not deleted: parts/lid.gcode (a job is loaded)","failed":["parts/lid.gcode"]})j"), sent, removed));
    CHECK(removed.result == -19);
    CHECK(removed.failed == std::vector<std::string>{"parts/lid.gcode"});
    CHECK(removed.reason == "not deleted: parts/lid.gcode (a job is loaded)");
    // A failure reply without failed deleted nothing: every sent entry is still left to delete.
    REQUIRE(Probe::parse_files_delete_batch_answer(answer(R"({"result":-19,"reason":"send path or paths, not both"})"), sent, removed));
    CHECK(removed.failed == sent);
    // failed is the authority even when a reply claims success.
    REQUIRE(Probe::parse_files_delete_batch_answer(answer(R"({"result":0,"failed":["Cube.gcode"]})"), sent, removed));
    CHECK(removed.result == -19);
    CHECK(removed.failed == std::vector<std::string>{"Cube.gcode"});
    CHECK_FALSE(Probe::parse_files_delete_batch_answer(answer(R"({"result":-19,"failed":"x"})"), sent, removed));
    CHECK_FALSE(Probe::parse_files_delete_batch_answer(answer(R"({"failed":[]})"), sent, removed));
    CHECK_FALSE(Probe::parse_files_delete_batch_answer(answer("[]"), sent, removed));
}

TEST_CASE("batch file paths split at the protocol's entry and size limits", "[OrcaPrinterAgent]") {
    std::vector<std::string> paths;
    for (int i = 0; i < 51; ++i)
        paths.push_back("file_" + std::to_string(i) + ".gcode");
    const auto delete_batches = Probe::split_files_batch(paths, 50);
    REQUIRE(delete_batches.size() == 2);
    CHECK(delete_batches[0].size() == 50);
    CHECK(delete_batches[1].size() == 1);
    CHECK(delete_batches[0].front() == "file_0.gcode");
    CHECK(delete_batches[1].front() == "file_50.gcode");

    const auto metadata_batches = Probe::split_files_batch(paths, 20);
    REQUIRE(metadata_batches.size() == 3);
    CHECK(metadata_batches[0].size() == 20);
    CHECK(metadata_batches[2].size() == 11);

    std::vector<std::string> long_paths;
    for (int i = 0; i < 120; ++i)
        long_paths.push_back(std::string(480, static_cast<char>('a' + i % 26)));
    const auto size_batches = Probe::split_files_batch(long_paths, 50);
    REQUIRE(size_batches.size() > 1);
    for (const auto& batch : size_batches) {
        CHECK(batch.size() <= 50);
        std::size_t bytes = 0;
        for (const std::string& path : batch)
            bytes += nlohmann::json(path).dump().size();
        CHECK(bytes <= 48 * 1024);
    }
}

TEST_CASE("an upload is accepted only at the printer's own origin", "[OrcaPrinterAgent]") {
    std::string id;
    std::string url;
    const std::string origin = "http://192.0.2.10:8280";
    const auto answer = [](const std::string& upload_url) {
        return nlohmann::json{{"upload_id", "7f3a9c21"}, {"upload_url", upload_url}, {"expires_at", 1763013245}}.dump();
    };

    REQUIRE(Probe::parse_upload_create_answer(answer("http://192.0.2.10:8280/files/uploads/7f3a9c21"), origin, id, url));
    CHECK(id == "7f3a9c21");
    CHECK(url == "http://192.0.2.10:8280/files/uploads/7f3a9c21");

    // The same origin, spelled differently.
    CHECK(Probe::parse_upload_create_answer(answer("HTTP://192.0.2.10:8280/files/uploads/7f3a9c21"), origin, id, url));
    CHECK(Probe::parse_upload_create_answer(answer("https://Printer.local/files/uploads/7f3a9c21"), "https://printer.local:443", id, url));
    CHECK(Probe::parse_upload_create_answer(answer("http://[::1]:8280/files/uploads/7f3a9c21"), "http://[::1]:8280", id, url));

    // Anywhere else would receive the access code.
    CHECK_FALSE(Probe::parse_upload_create_answer(answer("http://192.0.2.11:8280/files/uploads/7f3a9c21"), origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(answer("http://192.0.2.10:8281/files/uploads/7f3a9c21"), origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(answer("https://192.0.2.10:8280/files/uploads/7f3a9c21"), origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(answer("http://192.0.2.10/files/uploads/7f3a9c21"), origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(answer("http://192.0.2.10:8280@evil.example/files/uploads/7f3a9c21"), origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(answer("http://user@192.0.2.10:8280/files/uploads/7f3a9c21"), origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(answer("http://192.0.2.10:8280\\@evil.example/x"), origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(answer("ftp://192.0.2.10:8280/files/uploads/7f3a9c21"), origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(answer("/files/uploads/7f3a9c21"), origin, id, url));

    // An answer without a usable id or URL.
    CHECK_FALSE(Probe::parse_upload_create_answer(R"({"upload_url":"http://192.0.2.10:8280/files/uploads/x"})", origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(R"({"upload_id":"","upload_url":"http://192.0.2.10:8280/files/uploads/x"})", origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer(R"({"upload_id":"x","upload_url":7})", origin, id, url));
    CHECK_FALSE(Probe::parse_upload_create_answer("not json", origin, id, url));
}

TEST_CASE("a file sent to the printer's storage is named as the printer stores it", "[OrcaPrinterAgent]") {
    OrcaPrinterAgent agent("/tmp");
    Slic3r::PrintParams params;
    params.project_name = "opcp files a.gcode.3mf";
    params.filename     = "/tmp/.12345.0.3mf";
    // The plate's sliced project is stored as a .gcode.3mf under the project's name, with no space; the
    // app tells that name.
    CHECK(agent.stored_file_name(params) == "opcp_files_a.gcode.3mf");
    params.project_name = "cube";
    CHECK(agent.stored_file_name(params) == "cube.gcode.3mf");
    params.project_name = "cube.3mf";
    CHECK(agent.stored_file_name(params) == "cube.gcode.3mf");
    // A plain G-code, as the connectivity check sends, keeps the .gcode ending.
    params.project_name = "verify_job";
    params.filename     = "/tmp/verify_job.gcode";
    CHECK(agent.stored_file_name(params) == "verify_job.gcode");
}

TEST_CASE("the Orca printer agent advertises stored-file printing, history, timelapse space and model download",
          "[OrcaPrinterAgent]") {
    OrcaPrinterAgent agent("/tmp");
    const Slic3r::PrinterStorageActions actions = agent.storage_actions("dev-1");
    CHECK(actions.stored_print == Slic3r::StoredPrintMode::StoredPath);
    CHECK(actions.print_history);
    CHECK(actions.timelapse_space);
    CHECK(actions.allow_model_download);
    CHECK_FALSE(actions.allow_all_listed_models);
    CHECK(actions.internal_storage_selector.empty());
    CHECK(actions.placeholder_asset.empty());

    // The neutral stored-print request passes the StoredPath gate and reaches start_sdcard_print().
    Slic3r::PrinterStoredPrintRequest request;
    request.dev_id = "dev-1";
    request.path   = "Cube.gcode";
    CHECK(agent.start_stored_print(request) == BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED);
}

TEST_CASE("file requests for a printer without a session report it unsupported", "[OrcaPrinterAgent]") {
    OrcaPrinterAgent agent("/tmp"); // no LAN session and no Cloud selection
    int list_result = 0, thumbnail_result = 0, delete_result = 0, metadata_result = 0, project_result = 0;
    CHECK(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "", 0, [&](int result, std::vector<Slic3r::PrinterFileEntry>, bool) { list_result = result; }) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.get_printer_file_thumbnail("dev-1", Slic3r::PrinterFileRoot::GCodes, "Cube.gcode", [&](int result, std::string) { thumbnail_result = result; }) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.delete_printer_file("dev-1", Slic3r::PrinterFileRoot::GCodes, "Cube.gcode", [&](int result) { delete_result = result; }) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.get_printer_file_metadata("dev-1", "Cube.gcode", [&](int result, Slic3r::PrinterFileMetadata) { metadata_result = result; }) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.read_project_file("dev-1", "Metadata/slice_info.config", [&](int result, std::string) { project_result = result; }) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    // Each callback has run once, with the same result.
    CHECK(list_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(thumbnail_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(delete_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(metadata_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(project_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);

    // Without a session the storage changes are not sent, and say so once.
    std::vector<Slic3r::PrinterFileChange> changes;
    const auto record = [&](Slic3r::PrinterFileChange change) { changes.push_back(change); };
    CHECK(agent.move_printer_file("dev-1", "Cube.gcode", "archive/Cube.gcode", record) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.make_printer_directory("dev-1", "archive", record) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.remove_printer_directory("dev-1", "archive", record) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    REQUIRE(changes.size() == 3);
    for (const Slic3r::PrinterFileChange& change : changes) {
        CHECK_FALSE(change.answered);
        CHECK(change.result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
}

TEST_CASE("a storage change's reply gives the printer's result and reason, and no reply is no answer", "[OrcaPrinterAgent]") {
    const auto done = Probe::read_file_change_reply(answer(R"({"command":"mkdir","sequence_id":"20066","result":0,"path":"archive/2026"})"));
    CHECK(done.answered);
    CHECK(done.result == 0);
    CHECK(done.reason.empty());

    const auto refused = Probe::read_file_change_reply(answer(R"({"command":"rmdir","sequence_id":"20067","result":-19,"reason":"directory not empty"})"));
    CHECK(refused.answered);
    CHECK(refused.result == -19);
    CHECK(refused.reason == "directory not empty");
    CHECK(refused.err_code == 0u);

    const auto failed_with_code = Probe::read_file_change_reply(
        answer(R"({"command":"mkdir","sequence_id":"20068","result":-19,"reason":"box too hot","err_code":117493761})"));
    CHECK(failed_with_code.answered);
    CHECK(failed_with_code.result == -19);
    CHECK(failed_with_code.reason == "box too hot");
    CHECK(failed_with_code.err_code == 117493761u);

    const auto lost = Probe::read_file_change_reply(std::nullopt);
    CHECK_FALSE(lost.answered);
    CHECK(lost.result == BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);

    for (const std::optional<nlohmann::json>& malformed : {std::optional<nlohmann::json>(answer(R"({"command":"move"})")),
                                                           std::optional<nlohmann::json>(answer(R"({"result":"0"})")),
                                                           std::optional<nlohmann::json>(answer("[]"))}) {
        const auto invalid = Probe::read_file_change_reply(malformed);
        CHECK_FALSE(invalid.answered);
        CHECK(invalid.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
    }
}

// The printer's side of an upload: create, PUT and commit, each at the address the create gives.
static FileApiServer::Response serve_upload(const FileApiServer::Request& request, const std::string& upload_origin, std::size_t size)
{
    if (request.method == "POST" && request.target == "/files/uploads")
        return {200, nlohmann::json{{"upload_id", "u1"}, {"upload_url", upload_origin + "/files/uploads/u1"}, {"expires_at", 1763013245}}.dump()};
    if (request.method == "PUT" && request.target == "/files/uploads/u1")
        return {200, ""};
    if (request.method == "POST" && request.target == "/files/uploads/u1/commit")
        return {201, nlohmann::json{{"path", "verify_job.gcode"}, {"size", size}}.dump()};
    return {404, R"({"error":{"code":"NOT_FOUND","message":"no such route"}})"};
}

TEST_CASE("the connectivity check creates, sends and commits its file without a free-space check", "[OrcaPrinterAgent][FileApi]") {
    const std::string gcode = make_gcode(16);
    ScopedTemporaryFile file(".gcode");
    write_file(file.string(), gcode);

    FileApiServer server([](const FileApiServer::Request& request, const std::string& origin) {
        return serve_upload(request, origin, 16);
    });

    // No session exists: the check runs for a printer added by address, too.
    OrcaPrinterAgent agent("/tmp");
    CHECK(agent.start_send_gcode_to_sdcard(connectivity_check_params(server, file.string()), {}, {}, {}) == BAMBU_NETWORK_SUCCESS);

    const std::vector<FileApiServer::Request> requests = server.requests();
    REQUIRE(requests.size() == 3);
    CHECK(requests[0].method == "POST");
    CHECK(requests[0].target == "/files/uploads");
    CHECK(nlohmann::json::parse(requests[0].body) == nlohmann::json{{"root", "gcodes"}, {"path", "verify_job.gcode"}, {"size", 16}});
    CHECK(requests[1].method == "PUT");
    CHECK(requests[1].target == "/files/uploads/u1");
    CHECK(requests[1].body == gcode);
    CHECK(requests[2].method == "POST");
    CHECK(requests[2].target == "/files/uploads/u1/commit");
    for (const FileApiServer::Request& request : requests)
        CHECK(request.api_key == "code1234");
}

TEST_CASE("an upload the printer refuses names the cause the user can act on", "[OrcaPrinterAgent][FileApi]") {
    ScopedTemporaryFile file(".gcode");
    write_file(file.string(), make_gcode(16));
    // Each refusal at the upload's create, then a commit the printer answers 409 because it lacks bytes.
    const auto [status, body, expected] = GENERATE(table<unsigned, std::string, int>({
        {401, R"({"error":{"code":"UNAUTHORIZED","message":"wrong access code"}})", ORCA_NETWORK_ERR_UPLOAD_ACCESS_CODE},
        {409, R"({"error":{"code":"PRINTER_BUSY","message":"a job is loaded"}})", ORCA_NETWORK_ERR_UPLOAD_PRINTER_BUSY},
        {409, R"({"error":{"code":"CONFLICT","message":"bytes missing"}})", ORCA_NETWORK_ERR_UPLOAD_CONFLICT},
        {410, R"({"error":{"code":"GONE","message":"upload expired"}})", ORCA_NETWORK_ERR_UPLOAD_CONFLICT},
        {413, R"({"error":{"code":"PAYLOAD_TOO_LARGE","message":"too large"}})", ORCA_NETWORK_ERR_UPLOAD_TOO_LARGE},
        {400, R"({"error":{"code":"VALIDATION_ERROR","message":"bad path"}})", ORCA_NETWORK_ERR_UPLOAD_REJECTED},
        {404, R"({"error":{"code":"NOT_FOUND","message":"no such upload"}})", ORCA_NETWORK_ERR_UPLOAD_REJECTED},
        {416, R"({"error":{"code":"RANGE_NOT_SATISFIABLE","message":"bad range"}})", ORCA_NETWORK_ERR_UPLOAD_REJECTED},
        {429, R"({"error":{"code":"RATE_LIMITED","message":"too many"}})", ORCA_NETWORK_ERR_UPLOAD_RATE_LIMITED},
        {503, R"({"error":{"code":"TEMPORARILY_UNAVAILABLE","message":"busy"}})", ORCA_NETWORK_ERR_UPLOAD_TEMPORARILY_UNAVAILABLE},
        {507, R"({"error":{"code":"STORAGE_FULL","message":"storage full"}})", ORCA_NETWORK_ERR_UPLOAD_NO_ROOM},
        {500, R"({"error":{"code":"INTERNAL","message":"oops"}})", BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED},
    }));
    INFO(status);
    FileApiServer server([status = status, body = body](const FileApiServer::Request&, const std::string&) -> FileApiServer::Response {
        return {status, body};
    });
    OrcaPrinterAgent agent("/tmp");
    CHECK(agent.start_send_gcode_to_sdcard(connectivity_check_params(server, file.string()), {}, {}, {}) == expected);
}

TEST_CASE("a 409 at the commit is no busy printer", "[OrcaPrinterAgent][FileApi]") {
    ScopedTemporaryFile file(".gcode");
    write_file(file.string(), make_gcode(16));
    FileApiServer server([](const FileApiServer::Request& request, const std::string& origin) -> FileApiServer::Response {
        if (request.target == "/files/uploads/u1/commit")
            return {409, R"({"error":{"code":"CONFLICT","message":"bytes missing"}})"};
        return serve_upload(request, origin, 16);
    });
    OrcaPrinterAgent agent("/tmp");
    CHECK(agent.start_send_gcode_to_sdcard(connectivity_check_params(server, file.string()), {}, {}, {}) ==
          ORCA_NETWORK_ERR_UPLOAD_CONFLICT);
}

TEST_CASE("a job's upload reads the printer's free space with files.space first", "[OrcaPrinterAgent][FileApi]") {
    const std::string gcode = make_gcode(10000);
    ScopedTemporaryFile file(".gcode");
    write_file(file.string(), gcode);

    FileApiServer server([](const FileApiServer::Request& request, const std::string& origin) {
        return serve_upload(request, "http://localhost" + origin.substr(origin.rfind(':')), 10000);
    });
    orca_mqtt_test::MockBroker broker;
    LocalConnectLog            log;
    OrcaPrinterAgent           agent("/tmp");
    connect_session(broker, agent, log);

    auto uploaded = std::async(std::launch::async, [&] {
        return agent.start_send_gcode_to_sdcard(job_params(server, file.string()), {}, {}, {});
    });
    const nlohmann::json space = answer_file_command(broker, "space", {{"result", 0}, {"free_bytes", 5000000000ull}});
    REQUIRE(uploaded.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    CHECK(uploaded.get() == BAMBU_NETWORK_SUCCESS);

    // The request carries nothing but its command and number.
    REQUIRE(space.is_object());
    CHECK(space.size() == 2);
    CHECK(space["sequence_id"].is_string());

    const std::vector<FileApiServer::Request> requests = server.requests();
    REQUIRE(requests.size() == 3);
    CHECK(requests[0].target == "/files/uploads");
    CHECK(nlohmann::json::parse(requests[0].body) == nlohmann::json{{"root", "gcodes"}, {"path", "Cube.gcode"}, {"size", 10000}});
    CHECK(requests[1].body == gcode);
    CHECK(requests[2].target == "/files/uploads/u1/commit");
    agent.disconnect_printer();
}

TEST_CASE("a job's upload fails closed unless the printer reports room for it", "[OrcaPrinterAgent][FileApi]") {
    ScopedTemporaryFile file(".gcode");
    write_file(file.string(), make_gcode(10000));
    FileApiServer server([](const FileApiServer::Request&, const std::string&) -> FileApiServer::Response {
        return {500, ""};
    });

    SECTION("without a session for the printer") {
        OrcaPrinterAgent agent("/tmp");
        CHECK(agent.start_send_gcode_to_sdcard(upload_params(server, file.string()), {}, {}, {}) ==
              BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED);
    }

    SECTION("when the printer has less room than the file") {
        orca_mqtt_test::MockBroker broker;
        LocalConnectLog            log;
        OrcaPrinterAgent           agent("/tmp");
        connect_session(broker, agent, log);
        auto uploaded = std::async(std::launch::async, [&] {
            return agent.start_send_gcode_to_sdcard(job_params(server, file.string()), {}, {}, {});
        });
        CHECK(answer_file_command(broker, "space", {{"result", 0}, {"free_bytes", 9999}}).is_object());
        REQUIRE(uploaded.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
        CHECK(uploaded.get() == ORCA_NETWORK_ERR_UPLOAD_NO_ROOM);
        agent.disconnect_printer();
    }

    SECTION("when files.space fails") {
        orca_mqtt_test::MockBroker broker;
        LocalConnectLog            log;
        OrcaPrinterAgent           agent("/tmp");
        connect_session(broker, agent, log);
        auto uploaded = std::async(std::launch::async, [&] {
            return agent.start_send_gcode_to_sdcard(job_params(server, file.string()), {}, {}, {});
        });
        CHECK(answer_file_command(broker, "space", {{"result", -4}, {"reason", "storage is not readable"}}).is_object());
        REQUIRE(uploaded.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
        CHECK(uploaded.get() == BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED);
        agent.disconnect_printer();
    }

    SECTION("when the reply has no usable free_bytes") {
        orca_mqtt_test::MockBroker broker;
        LocalConnectLog            log;
        OrcaPrinterAgent           agent("/tmp");
        connect_session(broker, agent, log);
        auto uploaded = std::async(std::launch::async, [&] {
            return agent.start_send_gcode_to_sdcard(job_params(server, file.string()), {}, {}, {});
        });
        CHECK(answer_file_command(broker, "space", {{"result", 0}, {"free_bytes", "plenty"}}).is_object());
        REQUIRE(uploaded.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
        CHECK(uploaded.get() == BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED);
        agent.disconnect_printer();
    }

    // Nothing reached the printer's storage.
    CHECK(server.requests().empty());
}

TEST_CASE("a printer file is read a range at a time, each with the access code", "[OrcaPrinterAgent]") {
    const std::string video = make_gcode(20);
    FileApiServer     server([&](const FileApiServer::Request& request, const std::string&) {
        FileApiServer::Response response;
        if (request.target.find("missing") != std::string::npos) {
            response.status = 404;
            return response;
        }
        if (request.range.empty()) {
            response.body = video;
            return response;
        }
        // "bytes=<first>-<last>"
        const auto        dash  = request.range.find('-');
        const std::size_t first = std::stoul(request.range.substr(6, dash - 6));
        const std::size_t last  = std::stoul(request.range.substr(dash + 1));
        response.status         = 206;
        response.body           = video.substr(first, last - first + 1);
        return response;
    });
    const std::string origin = "http://" + server.address();
    const std::string query  = "/files/download?root=timelapse&path=video_1.mp4";
    std::string       read;
    std::vector<std::uint64_t> offsets;
    auto keep = [&](std::uint64_t offset, std::string bytes) {
        offsets.push_back(offset);
        read += bytes;
        return true;
    };

    SECTION("in ranges, in order") {
        REQUIRE(Probe::read_lan_file_in_ranges(origin, "code1234", query, video.size(), keep, 8) == BAMBU_NETWORK_SUCCESS);
        CHECK(read == video);
        CHECK(offsets == std::vector<std::uint64_t>{0, 8, 16});
        const auto requests = server.requests();
        REQUIRE(requests.size() == 3);
        CHECK(requests[0].range == "bytes=0-7");
        CHECK(requests[1].range == "bytes=8-15");
        CHECK(requests[2].range == "bytes=16-19");
        CHECK(requests[0].target == query);
        CHECK(requests[2].api_key == "code1234");
    }

    SECTION("whole, when its size is not known") {
        REQUIRE(Probe::read_lan_file_in_ranges(origin, "code1234", query, 0, keep, 8) == BAMBU_NETWORK_SUCCESS);
        CHECK(read == video);
        REQUIRE(server.requests().size() == 1);
        CHECK(server.requests()[0].range.empty());
    }

    SECTION("a failed request ends the read") {
        CHECK(Probe::read_lan_file_in_ranges(origin, "code1234", "/files/download?root=timelapse&path=missing.mp4", video.size(), keep,
                                             8) == BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
        CHECK(read.empty());
    }

    SECTION("a reader that stops ends the read") {
        CHECK(Probe::read_lan_file_in_ranges(origin, "code1234", query, video.size(), [](std::uint64_t, std::string) { return false; },
                                             8) == BAMBU_NETWORK_ERR_CANCELED);
        CHECK(server.requests().size() == 1);
    }
}

TEST_CASE("a file the printer does not have is told from a printer that could not be asked", "[OrcaPrinterAgent]") {
    CHECK(Probe::small_file_result(BAMBU_NETWORK_SUCCESS, 200) == BAMBU_NETWORK_SUCCESS);
    CHECK(Probe::small_file_result(BAMBU_NETWORK_SUCCESS, 204) == BAMBU_NETWORK_SUCCESS);
    for (const unsigned status : {400u, 403u, 404u, 409u})
        CHECK(Probe::small_file_result(BAMBU_NETWORK_SUCCESS, status) == BAMBU_NETWORK_ERR_FILE_NOT_EXIST);
    for (const unsigned status : {0u, 401u, 429u, 500u, 503u})
        CHECK(Probe::small_file_result(BAMBU_NETWORK_SUCCESS, status) == BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
    CHECK(Probe::small_file_result(ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED, 0) == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED);
}

TEST_CASE("the running job's picture is that of the plate that runs", "[OrcaPrinterAgent]") {
    // Keeps what was asked of it instead of asking a printer.
    struct Asked : OrcaPrinterAgent
    {
        using OrcaPrinterAgent::OrcaPrinterAgent;
        std::vector<std::string> asked;
        int read_project_file(const std::string&, const std::string& rel_path, Slic3r::PrinterProjectFileFn) override
        {
            asked.push_back("project " + rel_path);
            return BAMBU_NETWORK_SUCCESS;
        }
        int get_printer_file_thumbnail(const std::string&, Slic3r::PrinterFileRoot, const std::string& path, Slic3r::PrinterFileThumbnailFn) override
        {
            asked.push_back("file " + path);
            return BAMBU_NETWORK_SUCCESS;
        }
    };
    const auto           agent = std::make_shared<Asked>("/tmp");
    Slic3r::NetworkAgent network(nullptr, agent);
    // A project comes from one plate or holds several; a plain G-code has no plate, whatever the last job had.
    network.get_running_job_picture("dev-1", "sub/Cube.gcode.3mf", 2, {});
    network.get_running_job_picture("dev-1", "Cube.gcode", 2, {});
    network.get_running_job_picture("dev-1", "Cube.gcode.3mf", -1, {});
    CHECK(agent->asked == std::vector<std::string>{"project Metadata/plate_2.png", "file Cube.gcode", "file Cube.gcode.3mf"});
}

TEST_CASE("the file browser's commands go out on the LAN session and come back by sequence_id", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    LocalConnectLog            log;
    OrcaPrinterAgent           agent("/tmp");
    std::atomic<int>           forwarded{0};
    agent.set_on_local_message_fn([&](std::string, std::string payload) {
        if (payload.find("\"files\"") != std::string::npos)
            ++forwarded;
    });
    connect_session(broker, agent, log);
    int expected_forwarded = 0;

    SECTION("files.list") {
        std::promise<std::pair<int, std::vector<Slic3r::PrinterFileEntry>>> listed;
        bool                                                                list_truncated = false;
        REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "", 0, [&](int result, std::vector<Slic3r::PrinterFileEntry> files, bool truncated) {
            list_truncated = truncated;
            listed.set_value({result, std::move(files)});
        }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = answer_file_command(
            broker, "list",
            {{"result", 0}, {"root", "gcodes"}, {"path", ""}, {"truncated", true},
             {"entries", {{{"name", "Cube.gcode"}, {"path", "Cube.gcode"}, {"is_dir", false}, {"size", 1834512}, {"modified", 1763012345}}}}});
        CHECK(request.value("root", "") == "gcodes");
        CHECK(request.value("path", "<none>") == "");
        // Newest first, from the start of the directory.
        CHECK(request.value("sort", "") == "modified");
        CHECK(request.value("order", "") == "desc");
        CHECK_FALSE(request.contains("offset"));
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        const auto [code, files] = result.get();
        CHECK(code == BAMBU_NETWORK_SUCCESS);
        REQUIRE(files.size() == 1);
        CHECK(files[0].path == "Cube.gcode");
        CHECK(files[0].size == 1834512u);
        // The printer said it left entries out, which the listing passes on.
        CHECK(list_truncated);
    }

    SECTION("files.list of the timelapse videos") {
        std::promise<std::pair<int, std::vector<Slic3r::PrinterFileEntry>>> listed;
        REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::Timelapse, "", 0, [&](int result, std::vector<Slic3r::PrinterFileEntry> files, bool) {
            listed.set_value({result, std::move(files)});
        }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = answer_file_command(
            broker, "list",
            {{"result", 0}, {"root", "timelapse"}, {"path", ""}, {"truncated", false},
             {"entries", {{{"name", "video_1.mp4"}, {"path", "video_1.mp4"}, {"is_dir", false}, {"size", 2097152}, {"modified", 1763012345}},
                          {{"name", "video_1.jpg"}, {"path", "video_1.jpg"}, {"is_dir", false}, {"size", 4096}, {"modified", 1763012345}}}}});
        CHECK(request.value("root", "") == "timelapse");
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        const auto [code, files] = result.get();
        CHECK(code == BAMBU_NETWORK_SUCCESS);
        CHECK(files.size() == 2);
    }

    SECTION("files.list of a folder") {
        std::promise<std::vector<Slic3r::PrinterFileEntry>> listed;
        REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "archive", 2, [&](int, std::vector<Slic3r::PrinterFileEntry> files, bool) {
            listed.set_value(std::move(files));
        }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = answer_file_command(
            broker, "list",
            {{"result", 0}, {"root", "gcodes"}, {"path", "archive"}, {"truncated", false},
             {"entries", {{{"name", "2026"}, {"path", "archive/2026"}, {"is_dir", true}, {"size", 4096}, {"modified", 1763012000}},
                          {{"name", "Cube.gcode"}, {"path", "archive/Cube.gcode"}, {"is_dir", false}, {"size", 10}, {"modified", 1763012345}}}}});
        CHECK(request.value("root", "") == "gcodes");
        CHECK(request.value("path", "") == "archive");
        CHECK(request.value("offset", 0) == 2);
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        const auto files = result.get();
        REQUIRE(files.size() == 2);
        CHECK(files[0].is_dir);
        CHECK(files[0].path == "archive/2026");
        CHECK_FALSE(files[1].is_dir);
    }

    SECTION("files.mkdir, files.move and files.rmdir, done or refused") {
        const auto change = [&](const std::string& command, const nlohmann::json& reply, auto send) {
            std::promise<Slic3r::PrinterFileChange> answered;
            REQUIRE(send([&](Slic3r::PrinterFileChange result) { answered.set_value(result); }) == BAMBU_NETWORK_SUCCESS);
            const nlohmann::json request = answer_file_command(broker, command, reply);
            auto                 result  = answered.get_future();
            REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
            return std::make_pair(request, result.get());
        };

        const auto [made_request, made] = change("mkdir", {{"result", 0}, {"path", "archive/2026"}}, [&](Slic3r::PrinterFileChangeFn done) {
            return agent.make_printer_directory("dev-1", "archive/2026", done);
        });
        CHECK(made_request.value("root", "") == "gcodes");
        CHECK(made_request.value("path", "") == "archive/2026");
        CHECK(made.answered);
        CHECK(made.result == 0);

        const auto [moved_request, moved] = change("move", {{"result", 0}, {"path", "Cube.gcode"}, {"to", "archive/Cube.gcode"}},
                                          [&](Slic3r::PrinterFileChangeFn done) {
                                              return agent.move_printer_file("dev-1", "Cube.gcode", "archive/Cube.gcode", done);
                                          });
        CHECK(moved_request.value("root", "") == "gcodes");
        CHECK(moved_request.value("path", "") == "Cube.gcode");
        CHECK(moved_request.value("to", "") == "archive/Cube.gcode");
        CHECK(moved.result == 0);

        const auto [removed_request, removed] = change("rmdir", {{"result", -19}, {"reason", "directory not empty"}}, [&](Slic3r::PrinterFileChangeFn done) {
            return agent.remove_printer_directory("dev-1", "archive", done);
        });
        CHECK(removed_request.value("path", "") == "archive");
        CHECK(removed.answered);
        CHECK(removed.result == -19);
        CHECK(removed.reason == "directory not empty");
        expected_forwarded = 1;
    }

    SECTION("files.metadata") {
        std::promise<std::pair<int, Slic3r::PrinterFileMetadata>> read;
        REQUIRE(agent.get_printer_file_metadata("dev-1", "Cube.gcode", [&](int result, Slic3r::PrinterFileMetadata meta) {
            read.set_value({result, meta});
        }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = answer_file_command(
            broker, "metadata",
            {{"result", 0}, {"path", "Cube.gcode"}, {"size", 1834512}, {"modified", 1763012345},
             {"estimated_time", 3725}, {"filament_weight_total", 31.6}});
        CHECK(request.value("root", "") == "gcodes");
        CHECK(request.value("path", "") == "Cube.gcode");
        auto result = read.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        const auto [code, meta] = result.get();
        CHECK(code == BAMBU_NETWORK_SUCCESS);
        CHECK(meta.estimated_time == 3725);
    }

    SECTION("files.delete, refused by the printer") {
        std::promise<int> deleted;
        REQUIRE(agent.delete_printer_file("dev-1", Slic3r::PrinterFileRoot::GCodes, "Cube.gcode",
                                          [&](int result) { deleted.set_value(result); }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = answer_file_command(broker, "delete",
                                                           {{"result", -19}, {"reason", "a job is loaded"}});
        CHECK(request.value("root", "") == "gcodes");
        CHECK(request.value("path", "") == "Cube.gcode");
        auto result = deleted.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        CHECK(result.get() == ORCA_NETWORK_ERR_REQUEST_FAILED);
        expected_forwarded = 1;
    }

    SECTION("files.delete of a timelapse video names its root") {
        std::promise<int> deleted;
        REQUIRE(agent.delete_printer_file("dev-1", Slic3r::PrinterFileRoot::Timelapse, "2026-12-10_cube.mp4",
                                          [&](int result) { deleted.set_value(result); }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = answer_file_command(broker, "delete", {{"result", 0}, {"path", "2026-12-10_cube.mp4"}});
        CHECK(request.value("root", "") == "timelapse");
        CHECK(request.value("path", "") == "2026-12-10_cube.mp4");
        auto result = deleted.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        CHECK(result.get() == BAMBU_NETWORK_SUCCESS);
    }

    // The thumbnail is a download, never a command.
    for (const nlohmann::json& request : file_commands(broker))
        CHECK(request.value("command", "") != "thumbnail");
    // Plain successes are consumed; refusals are passed on as request diagnostics.
    for (int i = 0; i < 250 && forwarded.load() != expected_forwarded; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(forwarded.load() == expected_forwarded);
    agent.disconnect_printer();
}

TEST_CASE("batch files commands send paths when the manifest reports support_files_batch", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    LocalConnectLog            log;
    Probe                      agent("/tmp");
    connect_session(broker, agent, log);
    agent.observe_manifest("dev-1", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_files_batch":true}}}})");
    REQUIRE(agent.supports_files_batch("dev-1"));

    std::promise<Slic3r::PrinterFileDeleteOutcome> deleted;
    REQUIRE(agent.delete_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, {"Cube.gcode", "parts/lid.gcode"},
                                       [&](const Slic3r::PrinterFileDeleteOutcome& outcome) { deleted.set_value(outcome); }) == BAMBU_NETWORK_SUCCESS);
    const nlohmann::json delete_request = answer_file_command(
        broker, "delete", {{"result", -19}, {"reason", "not deleted: parts/lid.gcode (a job is loaded)"}, {"failed", {"parts/lid.gcode"}}});
    CHECK(delete_request.value("root", "") == "gcodes");
    CHECK(delete_request["paths"] == nlohmann::json::array({"Cube.gcode", "parts/lid.gcode"}));
    auto delete_result = deleted.get_future();
    REQUIRE(delete_result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    const auto removed = delete_result.get();
    CHECK(removed.answered);
    CHECK(removed.result == -19);
    CHECK(removed.failed == std::vector<std::string>{"parts/lid.gcode"});

    std::promise<Slic3r::PrinterFileMetadataBatch> metadata;
    REQUIRE(agent.get_printer_file_metadata_batch("dev-1", Slic3r::PrinterFileRoot::GCodes, {"Cube.gcode", "box.gcode.3mf"},
                                                  [&](const Slic3r::PrinterFileMetadataBatch& outcome) { metadata.set_value(outcome); }) == BAMBU_NETWORK_SUCCESS);
    const nlohmann::json metadata_request = answer_file_command(
        broker, "metadata",
        {{"result", -19},
         {"results", {{{"path", "Cube.gcode"}, {"result", 0}, {"size", 10}, {"modified", 1}, {"estimated_time", 3725}},
                      {{"path", "box.gcode.3mf"}, {"result", -19}, {"reason", "no such file"}}}},
         {"deferred", {"box.gcode.3mf"}}});
    CHECK(metadata_request.value("root", "") == "gcodes");
    CHECK(metadata_request["paths"] == nlohmann::json::array({"Cube.gcode", "box.gcode.3mf"}));
    auto metadata_result = metadata.get_future();
    REQUIRE(metadata_result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    const auto read = metadata_result.get();
    CHECK(read.request_result == BAMBU_NETWORK_SUCCESS);
    CHECK(read.result == -19);
    REQUIRE(read.results.size() == 2);
    CHECK(read.results[0].path == "Cube.gcode");
    CHECK(read.results[0].meta.estimated_time == 3725);
    CHECK(read.results[1].result == -19);
    CHECK(read.deferred == std::vector<std::string>{"box.gcode.3mf"});
    agent.disconnect_printer();
}

TEST_CASE("a files reply must match its pending device and sequence and only the first is accepted", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    LocalConnectLog            log;
    Probe                      agent("/tmp");
    std::atomic<int>           forwarded{0};
    agent.set_on_local_message_fn([&](std::string, std::string payload) {
        if (payload.find("\"files\"") != std::string::npos)
            ++forwarded;
    });
    connect_session(broker, agent, log);

    SECTION("reports for another device or sequence are ignored until the matching reply arrives") {
        std::promise<std::pair<int, std::vector<Slic3r::PrinterFileEntry>>> listed;
        REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "", 0,
                                         [&](int result, std::vector<Slic3r::PrinterFileEntry> files, bool) {
                                             listed.set_value({result, std::move(files)});
                                         }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = wait_for_file_command(broker, "list");
        REQUIRE(request.is_object());
        const std::string sequence_id = request["sequence_id"].get<std::string>();
        const auto        refusal     = [&](const std::string& dev_id, const std::string& sequence) {
            agent.deliver_to_sink(dev_id,
                                  nlohmann::json{{"files", {{"command", "list"}, {"sequence_id", sequence}, {"result", -19}, {"reason", "not for this request"}}}}.dump(),
                                  true);
        };
        refusal("dev-2", sequence_id);       // another device, same sequence
        refusal("dev-1", "999999");          // same device, another sequence
        agent.deliver_to_sink(
            "dev-1",
            nlohmann::json{{"files", {{"command", "list"}, {"sequence_id", sequence_id}, {"result", 0}, {"root", "gcodes"}, {"path", ""},
                                      {"entries", nlohmann::json::array()}, {"truncated", false}}}}.dump(),
            true);
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        const auto [code, files] = result.get();
        CHECK(code == BAMBU_NETWORK_SUCCESS);
        CHECK(files.empty());
        CHECK(forwarded.load() == 0);
    }

    SECTION("a duplicate reply leaves the first reply in place and is ignored") {
        std::promise<std::pair<int, std::vector<Slic3r::PrinterFileEntry>>> listed;
        REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "", 0,
                                         [&](int result, std::vector<Slic3r::PrinterFileEntry> files, bool) {
                                             listed.set_value({result, std::move(files)});
                                         }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = wait_for_file_command(broker, "list");
        REQUIRE(request.is_object());
        const std::string sequence_id = request["sequence_id"].get<std::string>();
        const std::string first =
            nlohmann::json{{"files", {{"command", "list"}, {"sequence_id", sequence_id}, {"result", 0}, {"root", "gcodes"}, {"path", ""},
                                      {"entries", {{{"name", "first.gcode"}, {"path", "first.gcode"}}}}, {"truncated", false}}}}.dump();
        const std::string duplicate =
            nlohmann::json{{"files", {{"command", "list"}, {"sequence_id", sequence_id}, {"result", -19}, {"reason", "late refusal"}}}}.dump();
        agent.deliver_to_sink("dev-1", first, true);
        agent.deliver_to_sink("dev-1", duplicate, true);
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        const auto [code, files] = result.get();
        CHECK(code == BAMBU_NETWORK_SUCCESS);
        REQUIRE(files.size() == 1);
        CHECK(files[0].name == "first.gcode");
        CHECK(forwarded.load() == 0);
    }

    agent.disconnect_printer();
}

TEST_CASE("only a rejected file reply or a nonzero err_code is forwarded as a request diagnostic", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    LocalConnectLog            log;
    Probe                      agent("/tmp");
    std::mutex                 forwarded_mutex;
    std::vector<std::string>   forwarded;
    agent.set_on_local_message_fn([&](std::string, std::string payload) {
        if (payload.find("\"files\"") != std::string::npos) {
            std::lock_guard<std::mutex> lock(forwarded_mutex);
            forwarded.push_back(std::move(payload));
        }
    });
    connect_session(broker, agent, log);
    const auto deliver_list = [&](nlohmann::json fields) {
        const nlohmann::json request = wait_for_file_command(broker, "list");
        REQUIRE(request.is_object());
        fields["command"]     = "list";
        fields["sequence_id"] = request["sequence_id"];
        agent.deliver_to_sink("dev-1", nlohmann::json{{"files", std::move(fields)}}.dump(), true);
    };

    SECTION("a plain success is consumed without a diagnostic") {
        std::promise<int> listed;
        REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "", 0,
                                         [&](int result, std::vector<Slic3r::PrinterFileEntry>, bool) { listed.set_value(result); }) ==
                BAMBU_NETWORK_SUCCESS);
        deliver_list({{"result", 0}, {"root", "gcodes"}, {"path", ""}, {"entries", nlohmann::json::array()}, {"truncated", false}});
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        CHECK(result.get() == BAMBU_NETWORK_SUCCESS);
        CHECK(forwarded.empty());
    }

    SECTION("a success with a nonzero err_code stays a success and is forwarded") {
        std::promise<int> listed;
        REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "", 0,
                                         [&](int result, std::vector<Slic3r::PrinterFileEntry>, bool) { listed.set_value(result); }) ==
                BAMBU_NETWORK_SUCCESS);
        deliver_list({{"result", 0}, {"err_code", 50348044}, {"root", "gcodes"}, {"path", ""}, {"entries", nlohmann::json::array()},
                      {"truncated", false}});
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        CHECK(result.get() == BAMBU_NETWORK_SUCCESS);
        REQUIRE(forwarded.size() == 1);
        CHECK(forwarded[0].find("50348044") != std::string::npos);
    }

    SECTION("a rejection is forwarded and reported as a request failure") {
        std::promise<int> listed;
        REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "", 0,
                                         [&](int result, std::vector<Slic3r::PrinterFileEntry>, bool) { listed.set_value(result); }) ==
                BAMBU_NETWORK_SUCCESS);
        deliver_list({{"result", -19}, {"reason", "no such folder"}});
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        const int code = result.get();
        CHECK(code == ORCA_NETWORK_ERR_REQUEST_FAILED);
        CHECK(code != BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
        REQUIRE(forwarded.size() == 1);
        CHECK(forwarded[0].find("no such folder") != std::string::npos);
    }

    SECTION("a malformed reply is consumed and reported as an invalid result") {
        std::promise<int> listed;
        REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "", 0,
                                         [&](int result, std::vector<Slic3r::PrinterFileEntry>, bool) { listed.set_value(result); }) ==
                BAMBU_NETWORK_SUCCESS);
        deliver_list({{"result", "success"}});
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        CHECK(result.get() == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(forwarded.empty());
    }

    agent.disconnect_printer();
}

TEST_CASE("a file command still waiting when its session ends fails at once", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    LocalConnectLog            log;
    OrcaPrinterAgent           agent("/tmp");
    connect_session(broker, agent, log);

    std::promise<int> listed;
    REQUIRE(agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "", 0, [&](int result, std::vector<Slic3r::PrinterFileEntry>, bool) { listed.set_value(result); }) ==
            BAMBU_NETWORK_SUCCESS);
    for (int i = 0; i < 150 && file_commands(broker).empty(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    REQUIRE(file_commands(broker).size() == 1);

    agent.disconnect_printer();
    auto result = listed.get_future();
    // Well before the 15 s a reply is waited for.
    REQUIRE(result.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    CHECK(result.get() == BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
}

TEST_CASE("a commit whose answer is lost is sent again, never the bytes", "[OrcaPrinterAgent][FileApi]") {
    ScopedTemporaryFile file(".gcode");
    write_file(file.string(), make_gcode(2000));

    int commits = 0; // touched by the server thread only
    FileApiServer server([&commits](const FileApiServer::Request& request, const std::string& origin) -> FileApiServer::Response {
        if (request.target == "/files/uploads")
            return {200, nlohmann::json{{"upload_id", "u1"}, {"upload_url", origin + "/files/uploads/u1"}, {"expires_at", 1763013245}}.dump()};
        if (request.target == "/files/uploads/u1")
            return {200, ""};
        // The first commit's answer never arrives.
        if (++commits == 1)
            return {0, "", true};
        return {201, R"({"path":"Cube.gcode","size":2000})"};
    });

    OrcaPrinterAgent agent("/tmp");
    CHECK(agent.start_send_gcode_to_sdcard(connectivity_check_params(server, file.string()), {}, {}, {}) == BAMBU_NETWORK_SUCCESS);

    const std::vector<FileApiServer::Request> requests = server.requests();
    const auto count = [&](const std::string& method, const std::string& target) {
        return std::count_if(requests.begin(), requests.end(),
                             [&](const FileApiServer::Request& r) { return r.method == method && r.target == target; });
    };
    CHECK(count("PUT", "/files/uploads/u1") == 1);
    CHECK(count("POST", "/files/uploads/u1/commit") == 2);
}

TEST_CASE("an upload URL on another host gets no bytes and no access code", "[OrcaPrinterAgent][FileApi]") {
    ScopedTemporaryFile file(".gcode");
    write_file(file.string(), make_gcode(2000));

    // "localhost" reaches this same server, so a PUT that went out would be seen here.
    FileApiServer server([](const FileApiServer::Request& request, const std::string& origin) -> FileApiServer::Response {
        if (request.target == "/files/uploads") {
            const std::string port = origin.substr(origin.rfind(':'));
            return {200, nlohmann::json{{"upload_id", "u1"}, {"upload_url", "http://localhost" + port + "/files/uploads/u1"}}.dump()};
        }
        return {201, "{}"};
    });

    OrcaPrinterAgent agent("/tmp");
    CHECK(agent.start_send_gcode_to_sdcard(connectivity_check_params(server, file.string()), {}, {}, {}) ==
          BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED);
    const std::vector<FileApiServer::Request> requests = server.requests();
    REQUIRE(requests.size() == 1);
    CHECK(requests[0].target == "/files/uploads");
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
TEST_CASE("a sliced project starts its plate with print.project_file", "[OrcaPrinterAgent]") {
    const nlohmann::json plain = Probe::build_project_file_payload("9", "sub/Cube.gcode.3mf", 3, nlohmann::json::array());
    CHECK(plain == nlohmann::json{{"print", {{"command", "project_file"}, {"sequence_id", "9"}, {"param", "Metadata/plate_3.gcode"},
                                              {"file", "sub/Cube.gcode.3mf"}}}});

    const nlohmann::json mapping = Probe::build_filament_mapping(R"([{"ams_id":0,"slot_id":2,"extruder_id":0}])");
    const nlohmann::json mapped  = Probe::build_project_file_payload("10", "Cube.gcode.3mf", 1, mapping);
    CHECK(mapped["print"]["param"] == "Metadata/plate_1.gcode");
    CHECK(mapped["print"]["filament_mapping"] == mapping);
}

TEST_CASE("a print from the send dialog carries the job options the manifest offers", "[OrcaPrinterAgent]") {
    Probe       agent("/tmp");
    Slic3r::PrintParams params{};
    params.print_type            = "from_normal";
    params.task_record_timelapse = true;
    params.auto_bed_leveling     = 2;
    params.auto_flow_cali        = 1;
    params.auto_offset_cali      = -1; // a row the dialog did not show

    // Nothing is offered before a manifest.
    CHECK(agent.job_options("dev-j", params) == nlohmann::json::object());

    agent.observe_manifest("dev-j", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{
        "support_timelapse":true,"support_bed_leveling":2,"support_pa_calibration":1,"support_nozzle_offset_calibration":2}}}})");
    const nlohmann::json options = agent.job_options("dev-j", params);
    CHECK(options == nlohmann::json{{"timelapse", true}, {"auto_bed_leveling", 2}, {"extrude_cali_flag", 1}});
    const nlohmann::json start = Probe::build_project_file_payload("11", "Cube.gcode.3mf", 1, nlohmann::json::array(), options);
    CHECK(start["print"]["timelapse"] == true);
    CHECK(start["print"]["auto_bed_leveling"] == 2);
    CHECK(start["print"]["extrude_cali_flag"] == 1);
    CHECK_FALSE(start["print"].contains("nozzle_offset_cali"));
    CHECK(Probe::build_gcode_file_payload("12", "job.gcode", nlohmann::json::array(), options)["print"]["timelapse"] == true);

    // A value above the flag's level is left out, and so is an option without a flag; an older true is level 1.
    params.auto_flow_cali = 2;
    params.task_record_timelapse = false;
    agent.observe_manifest("dev-j", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{
        "support_pa_calibration":true,"support_bed_leveling":1}}}})");
    CHECK(agent.job_options("dev-j", params) == nlohmann::json::object());
    params.auto_flow_cali    = 0;
    params.auto_bed_leveling = 1;
    CHECK(agent.job_options("dev-j", params) == nlohmann::json{{"auto_bed_leveling", 1}, {"extrude_cali_flag", 0}});

    // The pressure-advance profile scope and external change assist follow their manifest flags.
    params.extruder_cali_manual_mode = 1;
    params.task_ext_change_assist     = true;
    agent.observe_manifest("dev-j", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{
        "support_pa_profile_mode":true,"support_external_change_assist":true}}}})");
    CHECK(agent.job_options("dev-j", params) == nlohmann::json{{"pa_profile_mode", "per_nozzle"}, {"external_change_assist", true}});
    params.extruder_cali_manual_mode = 0;
    CHECK(agent.job_options("dev-j", params) == nlohmann::json{{"pa_profile_mode", "shared"}, {"external_change_assist", true}});
    params.extruder_cali_manual_mode = -1;
    CHECK(agent.job_options("dev-j", params) == nlohmann::json{{"external_change_assist", true}});
    params.task_ext_change_assist = false;
    CHECK(agent.job_options("dev-j", params) == nlohmann::json{{"external_change_assist", false}});

    Slic3r::PrintParams defaults;
    defaults.print_type = "from_normal";
    CHECK(agent.job_options("dev-j", defaults) == nlohmann::json{{"external_change_assist", false}});

    // A print started elsewhere, such as from the Storage tab, carries none.
    params.print_type.clear();
    CHECK(agent.job_options("dev-j", params) == nlohmann::json::object());
}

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

// The same gate for a Cloud print, before anything is uploaded.
TEST_CASE("an engaged mapping is refused for a cloud print when the manifest takes none", "[OrcaPrinterAgent]") {
    Probe agent("/tmp");
    agent.set_cloud_agent(std::make_shared<Slic3r::OrcaCloudServiceAgent>("/tmp"));
    agent.observe_manifest("cloud-no-map", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{}}}})");

    ScopedTemporaryFile gcode(".gcode");
    write_file(gcode.string(), make_gcode(100));

    Slic3r::PrintParams params;
    params.dev_id       = "cloud-no-map";
    params.dst_file     = gcode.string();
    params.ams_mapping2 = R"([{"ams_id":0,"slot_id":2}])";

    int        updates = 0;
    const auto update  = [&](int, int, std::string) { ++updates; };
    CHECK(agent.start_print(params, update, {}, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(updates == 0);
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
          "https://cloud.orcaslicer.com/app/printers?printer=printer-uuid-1&source=orcaslicer");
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
    // The ids OPCP's handshake shows for the three requests.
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

namespace {

// dev-1 reached through a stand-in OrcaCloud: `relay` is the account's MQTT session and `api` the REST
// API and the storage an upload goes to. The relay and the API share an address in the real Cloud; here
// the session is up before the address moves on to the API.
struct CloudRig
{
    orca_mqtt_test::MockBroker                       relay;
    std::shared_ptr<Slic3r::OrcaCloudServiceAgent>   cloud = std::make_shared<Slic3r::OrcaCloudServiceAgent>("/tmp");
    Probe                                            agent{"/tmp"};
    std::function<void(const FileApiServer::Request&)> on_start; // runs before the store is answered
    FileApiServer                                    api{[this](const FileApiServer::Request& request, const std::string& origin) {
        return serve(request, origin);
    }};

    CloudRig()
    {
        cloud->set_api_base_url("http://127.0.0.1:" + std::to_string(relay.port()));
        REQUIRE(cloud->set_user_session(Slic3r::FAR_FUTURE_JWT, "cloud-rig", "", "", "", "", /*persist=*/false));
        agent.set_cloud_agent(cloud);
    }
    ~CloudRig() { agent.set_user_selected_machine(""); }

    // Opens the session as selecting a Cloud printer does, or as a job for another printer finds it.
    void open_session(bool selected)
    {
        if (selected) {
            agent.set_user_selected_machine("dev-1");
            REQUIRE(relay.wait_subscribed("device/dev-1/report"));
        } else {
            REQUIRE(cloud->configure_selected_printer_mqtt("dev-1") == BAMBU_NETWORK_SUCCESS);
        }
        cloud->set_api_base_url("http://" + api.address());
    }

    FileApiServer::Response serve(const FileApiServer::Request& request, const std::string& origin)
    {
        if (request.target == "/api/v1/printers/dev-1/print-jobs/uploads")
            return {200, nlohmann::json{{"job_id", "job-1"}, {"upload_url", origin + "/storage/job-1"}}.dump()};
        if (request.target == "/storage/job-1")
            return {200, ""};
        if (request.target == "/api/v1/printers/dev-1/status")
            return {200, R"({"id":"dev-1","access_role":"owner","connectors":[
                {"revoked_time":1793000000,"capabilities":{"webrtc_files":true}},
                {"revoked_time":null,"capabilities":{"camera":true}}]})"};
        if (request.target == "/api/v1/printers/dev-1/print-jobs/job-1/start") {
            if (on_start)
                on_start(request);
            return {200, R"({"accepted":true,"job_id":"job-1","sequence_id":"7001","filename":"Cube.gcode.3mf","size":100})"};
        }
        return {404, R"({"error":{"code":"NOT_FOUND"}})"};
    }

    // A report of the store the Cloud numbered 7001.
    void report_store(nlohmann::json fields)
    {
        fields["command"]     = "project_file";
        fields["sequence_id"] = "7001";
        relay.push_report("dev-1", nlohmann::json{{"print", fields}}.dump());
    }

    // The commands of `space` that reached the printer.
    std::vector<nlohmann::json> commands(const char* space) const
    {
        std::vector<nlohmann::json> commands;
        for (const std::string& payload : relay.received_requests())
            if (const nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false); envelope.is_object() && envelope.contains(space))
                commands.push_back(envelope[space]);
        return commands;
    }
    std::vector<nlohmann::json> print_commands() const { return commands("print"); }

    // Answers the last command `command` of `space` as the printer does, once there are `count` of them.
    void answer(const char* space, const char* command, nlohmann::json fields, std::size_t count = 1)
    {
        for (int i = 0; i < 1000; ++i) {
            auto asked = commands(space);
            asked.erase(std::remove_if(asked.begin(), asked.end(), [&](const nlohmann::json& one) { return one.value("command", "") != command; }),
                        asked.end());
            if (asked.size() >= count) {
                fields["command"]     = command;
                fields["sequence_id"] = asked.back()["sequence_id"];
                relay.push_report("dev-1", nlohmann::json{{space, fields}}.dump());
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        FAIL_CHECK("no " << space << "." << command << " came");
    }
};

const nlohmann::json MAPPING_MANIFEST = nlohmann::json::parse(
    R"({"result":0,"capabilities":{"flags":{"support_filament_mapping":true,"support_timelapse":true}}})");

// A sliced project to print on dev-1 through the Cloud.
Slic3r::PrintParams cloud_job_params(const std::string& file)
{
    Slic3r::PrintParams params;
    params.dev_id          = "dev-1";
    params.filename        = file;
    params.project_name    = "Cube.gcode.3mf";
    params.connection_type = "cloud";
    params.plate_index     = 2;
    return params;
}

} // namespace

TEST_CASE("a Cloud session dispatches the connected callback on every connection", "[OrcaPrinterAgent][OrcaCloud]") {
    std::mutex                 mutex;
    std::condition_variable    changed;
    std::vector<std::string> connected;
    CloudRig                  rig;
    rig.agent.set_on_printer_connected_fn([&](std::string dev_id) {
        std::lock_guard<std::mutex> lock(mutex);
        connected.push_back(std::move(dev_id));
        changed.notify_all();
    });
    auto wait_for = [&](std::size_t count) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(30), [&] { return connected.size() >= count; });
    };

    rig.open_session(true);
    REQUIRE(wait_for(1));
    {
        std::lock_guard<std::mutex> lock(mutex);
        CHECK(connected[0] == "dev-1");
    }

    rig.relay.drop_client();
    REQUIRE(rig.relay.wait_connects(2));
    REQUIRE(rig.relay.wait_subscribed("device/dev-1/report"));
    REQUIRE(wait_for(2));
    {
        std::lock_guard<std::mutex> lock(mutex);
        CHECK(connected[1] == "dev-1");
    }
}

TEST_CASE("a cloud print stores the file, waits for the printer and starts it as on the LAN", "[OrcaPrinterAgent][OrcaCloud]") {
    const bool selected = GENERATE(true, false);
    CAPTURE(selected);
    ScopedTemporaryFile file(".gcode.3mf");
    write_file(file.string(), make_gcode(100));
    CloudRig rig;
    rig.open_session(selected);

    Slic3r::PrintParams params   = cloud_job_params(file.string());
    params.print_type            = "from_normal";
    params.task_record_timelapse = true;
    params.ams_mapping2          = R"([{"ams_id":0,"slot_id":2}])";
    if (selected)
        rig.agent.observe_manifest("dev-1", nlohmann::json{{"info", [] {
            nlohmann::json info = MAPPING_MANIFEST;
            info["command"]     = "get_capabilities";
            return info;
        }()}}.dump());

    // The printer's frames can overtake the Cloud's own answer, and no command may start the file before
    // the printer has it.
    std::size_t started_early = 0;
    rig.on_start = [&](const FileApiServer::Request& request) {
        CHECK(nlohmann::json::parse(request.body) == nlohmann::json{{"filename", "Cube.gcode.3mf"}, {"start", false}});
        rig.report_store({{"stage", "downloading"}, {"percent", 40}});
        started_early = rig.print_commands().size();
        rig.report_store({{"result", 0}, {"file", "Cube.gcode.3mf"}});
    };

    // A printer that is not the selected one tells its manifest to the job, and only the job hears its reply
    // to the start.
    const nlohmann::json start_reply = GENERATE(nlohmann::json{{"result", 0}}, nlohmann::json{{"result", -19}, {"reason", "a job is printing"}},
                                                nlohmann::json{{"result", -1}, {"relay_code", "CONNECTOR_OFFLINE"}});
    CAPTURE(start_reply);
    auto sent = std::async(std::launch::async, [&] { return rig.agent.start_print(params, {}, {}, {}); });
    if (!selected)
        rig.answer("info", "get_capabilities", MAPPING_MANIFEST);
    answer_file_command(rig.relay, "metadata", {{"result", -19}, {"reason", "no such file"}});
    if (!selected)
        rig.answer("print", "project_file", start_reply);
    REQUIRE(sent.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    CHECK(sent.get() == (selected || start_reply["result"] == 0 ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED));
    CHECK(started_early == 0);

    const auto requests = rig.api.requests();
    REQUIRE(requests.size() == 3);
    CHECK(nlohmann::json::parse(requests[0].body) == nlohmann::json{{"filename", "Cube.gcode.3mf"}});
    CHECK(requests[1].target == "/storage/job-1");
    CHECK(requests[1].body == make_gcode(100));

    for (int i = 0; i < 250 && rig.print_commands().empty(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto commands = rig.print_commands();
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].value("command", "") == "project_file");
    CHECK(commands[0].value("file", "") == "Cube.gcode.3mf");
    CHECK(commands[0].value("param", "") == "Metadata/plate_2.gcode");
    CHECK(commands[0].contains("filament_mapping"));
    CHECK(commands[0].value("timelapse", false));

    // A printer watched only for the job is let go again.
    if (!selected)
        CHECK(rig.relay.wait_unsubscribed("device/dev-1/report"));
}

TEST_CASE("a cloud print goes on when another printer is selected during its download", "[OrcaPrinterAgent][OrcaCloud]") {
    ScopedTemporaryFile file(".gcode.3mf");
    write_file(file.string(), make_gcode(100));
    CloudRig rig;
    rig.open_session(true);

    auto sent = std::async(std::launch::async, [&] { return rig.agent.start_print(cloud_job_params(file.string()), {}, {}, {}); });
    answer_file_command(rig.relay, "metadata", {{"result", -19}, {"reason", "no such file"}});
    for (int i = 0; i < 1000 && rig.api.requests().size() < 3; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    rig.agent.set_user_selected_machine("dev-2");
    REQUIRE(rig.relay.wait_subscribed("device/dev-2/report"));

    // The job takes its subscription back, or the printer's reply to the store would not arrive.
    for (int i = 0; i < 1000 && rig.commands("info").size() < 5; ++i) {
        rig.report_store({{"result", 0}, {"file", "Cube.gcode.3mf"}});
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const auto asked = rig.commands("info");
    REQUIRE(asked.size() == 5);
    CHECK(asked.back().value("command", "") == "get_capabilities"); // forgotten with the selection
    rig.answer("info", "get_capabilities", MAPPING_MANIFEST, 3);
    rig.answer("print", "project_file", {{"result", 0}});
    REQUIRE(sent.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    CHECK(sent.get() == BAMBU_NETWORK_SUCCESS);
}

TEST_CASE("sending a file through the cloud without printing starts nothing", "[OrcaPrinterAgent][OrcaCloud]") {
    ScopedTemporaryFile file(".gcode.3mf");
    write_file(file.string(), make_gcode(100));
    CloudRig rig;
    rig.open_session(true);
    const auto [reply, expected] = GENERATE(table<nlohmann::json, int>({
        {{{"result", 0}}, BAMBU_NETWORK_SUCCESS},
        {{{"result", "success"}}, BAMBU_NETWORK_SUCCESS},
        {{{"result", -19}, {"reason", "the download failed"}}, ORCA_NETWORK_ERR_CLOUD_FETCH_FAILED},
        {{{"result", "fail"}, {"reason", "the download failed"}}, ORCA_NETWORK_ERR_CLOUD_FETCH_FAILED},
    }));
    CAPTURE(reply);
    rig.on_start = [&rig, reply = reply](const FileApiServer::Request&) { rig.report_store(reply); };

    // The printer's reason goes with the result, for the job's error panel.
    std::vector<std::pair<int, std::string>> errors;
    const auto update = [&errors](int stage, int code, std::string info) {
        if (stage == Slic3r::PrintingStageERROR)
            errors.emplace_back(code, info);
    };
    auto sent = std::async(std::launch::async, [&] { return rig.agent.start_send_gcode_to_sdcard(cloud_job_params(file.string()), update, {}, {}); });
    answer_file_command(rig.relay, "metadata", {{"result", -19}, {"reason", "no such file"}});
    REQUIRE(sent.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    CHECK(sent.get() == expected);
    CHECK(rig.print_commands().empty());
    if (expected == BAMBU_NETWORK_SUCCESS)
        CHECK(errors.empty());
    else
        CHECK(errors == std::vector<std::pair<int, std::string>>{{expected, "the download failed"}});
}

TEST_CASE("a file the Cloud could not ask for is not taken for the job", "[OrcaPrinterAgent][OrcaCloud]") {
    ScopedTemporaryFile file(".gcode.3mf");
    write_file(file.string(), make_gcode(100));
    CloudRig rig;
    rig.open_session(true);
    rig.agent.m_cloud_fetch_silence = std::chrono::milliseconds(100);
    // Whether the printer held a file of that name before the upload stays unknown.
    const auto refusal = GENERATE(nlohmann::json{{"result", -19}, {"relay_code", "FORBIDDEN"}}, nlohmann::json{{"result", -4}, {"reason", "storage error"}});
    CAPTURE(refusal);

    std::atomic<bool> cancel{false};
    auto sent = std::async(std::launch::async,
                           [&] { return rig.agent.start_send_gcode_to_sdcard(cloud_job_params(file.string()), {}, [&cancel] { return cancel.load(); }, {}); });
    answer_file_command(rig.relay, "metadata", refusal);
    CHECK(sent.wait_for(std::chrono::seconds(2)) == std::future_status::timeout);
    CHECK(file_commands(rig.relay).size() == 1);
    cancel = true;
    REQUIRE(sent.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    CHECK(sent.get() == BAMBU_NETWORK_ERR_CANCELED);
}

TEST_CASE("the Storage tab's start of a file does not wait for a cloud session that is down", "[OrcaPrinterAgent][OrcaCloud]") {
    CloudRig rig;
    rig.open_session(true);
    rig.relay.set_close_on_accept(true);
    rig.relay.drop_client();
    for (int i = 0; i < 500 && rig.cloud->get_mqtt_connection()->is_connected(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    REQUIRE_FALSE(rig.cloud->get_mqtt_connection()->is_connected());

    Slic3r::PrintParams params;
    params.dev_id          = "dev-1";
    params.dst_file        = "Cube.gcode.3mf";
    params.connection_type = "cloud";
    const auto started = std::chrono::steady_clock::now();
    CHECK(rig.agent.start_sdcard_print(params, {}, {}) != BAMBU_NETWORK_SUCCESS);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(5));
}

TEST_CASE("a store whose reply is missed is settled by asking the printer for the file", "[OrcaPrinterAgent][OrcaCloud]") {
    ScopedTemporaryFile file(".gcode.3mf");
    write_file(file.string(), make_gcode(100));
    CloudRig rig;
    rig.open_session(true);
    rig.agent.m_cloud_fetch_silence = std::chrono::milliseconds(100);

    auto sent = std::async(std::launch::async, [&] { return rig.agent.start_send_gcode_to_sdcard(cloud_job_params(file.string()), {}, {}, {}); });
    // The printer holds a file of that name already; only one modified since is the job.
    std::size_t answered = 0;
    for (int i = 0; i < 1000 && sent.wait_for(std::chrono::milliseconds(20)) != std::future_status::ready; ++i) {
        const auto asked = file_commands(rig.relay);
        for (; answered < asked.size(); ++answered)
            rig.relay.push_report("dev-1", nlohmann::json{{"files", {{"command", "metadata"}, {"sequence_id", asked[answered]["sequence_id"]},
                                                                     {"result", 0}, {"path", "Cube.gcode.3mf"}, {"size", 100},
                                                                     {"modified", answered < 2 ? 1763012345 : 1763012400}}}}.dump());
    }
    REQUIRE(sent.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
    CHECK(sent.get() == BAMBU_NETWORK_SUCCESS);
    CHECK(answered == 3);
}

TEST_CASE("a cloud printer's files need an OrcaSonar that serves them", "[OrcaPrinterAgent][OrcaCloud]") {
    CloudRig rig;
    rig.open_session(true);

    // The Cloud is asked once for what the printer can do, not for each file.
    for (int i = 0; i < 2; ++i) {
        std::promise<int> read;
        REQUIRE(rig.agent.read_project_file("dev-1", "Metadata/slice_info.config", [&](int result, std::string) { read.set_value(result); }) ==
                BAMBU_NETWORK_SUCCESS);
        CHECK(read.get_future().get() == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED);
    }
    std::promise<int> done;
    REQUIRE(rig.agent.read_printer_file("dev-1", Slic3r::PrinterFileRoot::Timelapse, "video_1.mp4", 100, [](std::uint64_t, std::string) { return true; },
                                        [&](int result) { done.set_value(result); }) == BAMBU_NETWORK_SUCCESS);
    CHECK(done.get_future().get() == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED);
    CHECK(rig.api.requests().size() == 1);
}

TEST_CASE("a file of a cloud printer is read on one channel and resumed where it broke off", "[OrcaPrinterAgent][OrcaCloud]") {
    using orca_cloud_test::FakeCloudPrinter;
    const std::string target  = "/files/download?root=timelapse&path=video_1.mp4";
    const std::string video   = make_gcode(1000000);
    const auto        printer = FakeCloudPrinter::create();
    const auto        connection = std::make_shared<Slic3r::CloudPrinterConnection>(printer->signaling());
    connection->set_serves_files(true);

    std::string received;
    const auto  keep = [&](std::uint64_t offset, std::string bytes) {
        if (!bytes.empty())
            CHECK(offset == received.size());
        received += bytes;
        return true;
    };

    SECTION("whole") {
        printer->serve(target, {video});
        CHECK(Probe::read_cloud_file(connection, target, keep) == BAMBU_NETWORK_SUCCESS);
        CHECK(received == video);
        CHECK(printer->requests().size() == 1);
    }
    SECTION("broken off once") {
        FakeCloudPrinter::File file{video};
        file.stop_after = 400 * 1024;
        printer->serve(target, file);
        CHECK(Probe::read_cloud_file(connection, target, keep) == BAMBU_NETWORK_SUCCESS);
        CHECK(received == video);
        const auto requests = printer->requests();
        REQUIRE(requests.size() == 2);
        CHECK(requests[0].headers.empty());
        CHECK(requests[1].headers.at("Range") == "bytes=" + std::to_string(400 * 1024) + "-");
        CHECK(requests[1].headers.at("If-Range") == "\"1\"");
    }
    SECTION("a file that changed meanwhile is not patched together") {
        FakeCloudPrinter::File file{video};
        file.stop_after = 400 * 1024;
        printer->serve(target, file);
        const auto change = [&](std::uint64_t offset, std::string bytes) {
            // An empty chunk only asks whether to go on, and can come before the first bytes.
            if (!bytes.empty())
                printer->serve(target, {make_gcode(1000000), "\"2\""});
            return keep(offset, std::move(bytes));
        };
        CHECK(Probe::read_cloud_file(connection, target, change) == BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
        CHECK(received.size() < video.size());
    }
    SECTION("stopped by its reader") {
        FakeCloudPrinter::File file{video};
        file.bytes_per_s = 500000;
        printer->serve(target, file);
        CHECK(Probe::read_cloud_file(connection, target, [](std::uint64_t, std::string bytes) { return bytes.empty(); }) == BAMBU_NETWORK_ERR_CANCELED);
        CHECK(printer->wait([&] { return printer->open_files() == 0; }));
    }
    SECTION("refused") {
        CHECK(Probe::read_cloud_file(connection, target, keep) == BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
        CHECK(printer->requests().size() == 1);
        CHECK(received.empty());
    }
    SECTION("empty") {
        printer->serve(target, {std::string()});
        CHECK(Probe::read_cloud_file(connection, target, keep) == BAMBU_NETWORK_SUCCESS);
    }
}

TEST_CASE("the Cloud's refusal of a store names its cause and starts nothing", "[OrcaPrinterAgent][OrcaCloud]") {
    ScopedTemporaryFile file(".gcode.3mf");
    write_file(file.string(), make_gcode(100));
    orca_mqtt_test::MockBroker relay;
    FileApiServer              api([](const FileApiServer::Request& request, const std::string& origin) -> FileApiServer::Response {
        if (request.method == "PUT")
            return {200, ""};
        if (request.target == "/api/v1/printers/dev-1/print-jobs/uploads")
            return {200, nlohmann::json{{"job_id", "job-1"}, {"upload_url", origin + "/storage/job-1"}}.dump()};
        return {409, R"({"error":{"code":"PRINT_JOB_REPLACED","message":"replaced"}})"};
    });
    auto cloud = std::make_shared<Slic3r::OrcaCloudServiceAgent>("/tmp");
    cloud->set_api_base_url("http://127.0.0.1:" + std::to_string(relay.port()));
    REQUIRE(cloud->set_user_session(Slic3r::FAR_FUTURE_JWT, "cloud-refusal", "", "", "", "", /*persist=*/false));
    OrcaPrinterAgent agent("/tmp");
    agent.set_cloud_agent(cloud);
    agent.set_user_selected_machine("dev-1");
    REQUIRE(relay.wait_subscribed("device/dev-1/report"));
    cloud->set_api_base_url("http://" + api.address());

    std::string refusal;
    const auto  update = [&](int stage, int, std::string info) {
        if (stage == Slic3r::PrintingStageERROR)
            refusal = std::move(info);
    };
    auto sent = std::async(std::launch::async, [&] { return agent.start_print(cloud_job_params(file.string()), update, {}, {}); });
    answer_file_command(relay, "metadata", {{"result", -19}, {"reason", "no such file"}});
    REQUIRE(sent.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    CHECK(sent.get() != BAMBU_NETWORK_SUCCESS);
    const auto marked = Slic3r::OrcaCloudPrintError::parse(refusal);
    REQUIRE(marked.has_value());
    CHECK(marked->name == "PRINT_JOB_REPLACED");
    CHECK(marked->http_status == 409);
    agent.set_user_selected_machine("");
}

TEST_CASE("the storage commands go out on the cloud session as on the LAN's", "[OrcaPrinterAgent][OrcaCloud]") {
    CloudRig rig;
    rig.open_session(true);

    SECTION("files.list with its paging") {
        std::promise<std::pair<int, std::size_t>> listed;
        REQUIRE(rig.agent.list_printer_files("dev-1", Slic3r::PrinterFileRoot::GCodes, "archive", 2,
                                             [&](int result, std::vector<Slic3r::PrinterFileEntry> files, bool) {
                                                 listed.set_value({result, files.size()});
                                             }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = answer_file_command(
            rig.relay, "list",
            {{"result", 0}, {"root", "gcodes"}, {"path", "archive"}, {"truncated", false},
             {"entries", {{{"name", "Cube.gcode"}, {"path", "archive/Cube.gcode"}, {"is_dir", false}, {"size", 10}, {"modified", 1763012345}}}}});
        CHECK(request.value("sort", "") == "modified");
        CHECK(request.value("order", "") == "desc");
        CHECK(request.value("offset", 0) == 2);
        auto result = listed.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        CHECK(result.get() == std::make_pair(BAMBU_NETWORK_SUCCESS, std::size_t(1)));
    }

    SECTION("files.move") {
        std::promise<Slic3r::PrinterFileChange> moved;
        REQUIRE(rig.agent.move_printer_file("dev-1", "Cube.gcode", "archive/Cube.gcode",
                                            [&](Slic3r::PrinterFileChange change) { moved.set_value(change); }) == BAMBU_NETWORK_SUCCESS);
        const nlohmann::json request = answer_file_command(rig.relay, "move", {{"result", 0}});
        CHECK(request.value("to", "") == "archive/Cube.gcode");
        auto result = moved.get_future();
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        const Slic3r::PrinterFileChange change = result.get();
        CHECK(change.answered);
        CHECK(change.result == 0);
    }

    SECTION("a command the Cloud refuses fails at once") {
        std::promise<int> deleted;
        REQUIRE(rig.agent.delete_printer_file("dev-1", Slic3r::PrinterFileRoot::GCodes, "Cube.gcode",
                                              [&](int result) { deleted.set_value(result); }) == BAMBU_NETWORK_SUCCESS);
        answer_file_command(rig.relay, "delete", {{"result", "fail"}, {"relay_code", "connector_offline"}, {"reason", "offline"}});
        auto result = deleted.get_future();
        // Well before the 15 s a reply is waited for.
        REQUIRE(result.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        CHECK(result.get() != BAMBU_NETWORK_SUCCESS);
    }
    CHECK(rig.api.requests().empty());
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

    // A plain http:// API address, as a local OrcaCloud has, makes the relay plain too.
    const auto [api_scheme, relay_scheme] = GENERATE(table<std::string, std::string>({
        {"", "wss://"}, {"https://", "wss://"}, {"http://", "ws://"}}));

    Slic3r::OrcaCloudServiceAgent cloud("/tmp");
    cloud.set_api_base_url(api_scheme + "127.0.0.1:" + std::to_string(port));
    REQUIRE(cloud.set_user_session(Slic3r::FAR_FUTURE_JWT, "relay-url-test",
                                   /*username=*/"", /*nickname=*/"", /*avatar=*/"",
                                   /*refresh_token=*/"", /*persist=*/false));

    cloud.configure_selected_printer_mqtt("printer-uuid-1");
    CHECK(cloud.selected_printer_mqtt_url() ==
          relay_scheme + "127.0.0.1:" + std::to_string(port) + "/api/v1/printers/mqtt?relay_replies=1");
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

TEST_CASE("a stored project starts the plate asked for, and a G-code starts whole", "[OrcaPrinterAgent]") {
    orca_mqtt_test::MockBroker broker;
    OrcaPrinterAgent agent("/tmp");
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(broker.wait_subscribed("device/dev-1/report"));

    // The print requests the broker has received, by command.
    const auto starts = [&broker](const std::string& command) {
        std::vector<nlohmann::json> found;
        for (const auto& payload : broker.received_requests()) {
            const nlohmann::json j = nlohmann::json::parse(payload, nullptr, false);
            if (j.contains("print") && j["print"].value("command", "") == command)
                found.push_back(j["print"]);
        }
        return found;
    };

    Slic3r::PrintParams params;
    params.dev_id          = "dev-1";
    params.connection_type = "lan";
    params.dst_file        = "/archive/Cube.gcode.3mf";
    params.plate_index     = 3;
    REQUIRE(agent.start_sdcard_print(params, {}, {}) == BAMBU_NETWORK_SUCCESS);
    // A project with no plate asked for prints its first.
    params.dst_file    = "Vase.gcode.3mf";
    params.plate_index = 0;
    REQUIRE(agent.start_sdcard_print(params, {}, {}) == BAMBU_NETWORK_SUCCESS);
    params.dst_file = "job.gcode";
    REQUIRE(agent.start_sdcard_print(params, {}, {}) == BAMBU_NETWORK_SUCCESS);

    REQUIRE(broker.wait_publishes(6));
    const auto projects = starts("project_file");
    REQUIRE(projects.size() == 2);
    CHECK(projects[0].value("file", "") == "archive/Cube.gcode.3mf");
    CHECK(projects[0].value("param", "") == "Metadata/plate_3.gcode");
    CHECK(projects[1].value("file", "") == "Vase.gcode.3mf");
    CHECK(projects[1].value("param", "") == "Metadata/plate_1.gcode");
    const auto gcodes = starts("gcode_file");
    REQUIRE(gcodes.size() == 1);
    CHECK(gcodes[0].value("param", "") == "job.gcode");
    CHECK_FALSE(gcodes[0].contains("file"));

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

namespace {
// The Device-tab commands an Orca agent publishes, sequence ids removed, after `send` runs.
std::vector<nlohmann::json> published_commands(const std::function<void(Probe&)>& send, size_t count)
{
    orca_mqtt_test::MockBroker broker;
    Probe agent("/tmp");
    agent.set_on_message_fn([](std::string, std::string) {});
    agent.connect_printer(Slic3r::PrinterConnectionParams{"dev-1", "127.0.0.1:" + std::to_string(broker.port()), "", "orcasonar", "code", false, ""});
    REQUIRE(broker.wait_subscribed("device/dev-1/report"));
    REQUIRE(broker.wait_publishes(3)); // the connect sequence
    agent.deliver_to_sink("dev-1",
        R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_fms":true}}}})",
        /*local=*/false);
    send(agent);
    REQUIRE(broker.wait_publishes(3 + count));
    std::vector<nlohmann::json> commands;
    const auto requests = broker.received_requests();
    for (size_t i = 3; i < requests.size(); ++i) {
        nlohmann::json message = nlohmann::json::parse(requests[i]);
        for (auto& [ns, body] : message.items())
            body.erase("sequence_id");
        commands.push_back(std::move(message));
    }
    agent.disconnect_printer();
    return commands;
}
} // namespace

TEST_CASE("an RFID read names the slot by its pair", "[OrcaPrinterAgent]") {
    const auto commands = published_commands(
        [](Probe& agent) {
            CHECK(agent.command_ams_refresh_rfid("dev-1", 1, 5, 20031, /*lan_mode=*/true) == BAMBU_NETWORK_SUCCESS);
            // A negative id is a flat index or no slot at all: refused.
            CHECK(agent.command_ams_refresh_rfid("dev-1", -1, 6, 20032, /*lan_mode=*/true) == BAMBU_NETWORK_ERR_INVALID_HANDLE);
            CHECK(agent.command_ams_refresh_rfid("dev-1", 1, -2, 20033, /*lan_mode=*/true) == BAMBU_NETWORK_ERR_INVALID_HANDLE);
        },
        1);
    REQUIRE(commands.size() == 1);
    CHECK(commands[0] == nlohmann::json::parse(R"({"print":{"command":"ams_get_rfid","ams_id":1,"slot_id":5}})"));
}

TEST_CASE("the Device tab's controls reach an Orca printer as OPCP's named commands", "[OrcaPrinterAgent]") {
    const auto commands = published_commands(
        [](Probe& agent) {
            agent.command_go_home("dev-1", /*is_printing=*/false, false, 20040, true);
            agent.command_go_home("dev-1", /*is_printing=*/true, false, 20041, true);
            agent.command_set_bed("dev-1", 60, /*supports_mqtt_bed_ctrl=*/false, 20042, true);
            agent.command_set_nozzle("dev-1", 215, 20043, true);
            agent.command_axis_control("dev-1", "Y", 1.0, -10.0, 3000, /*is_core_xy=*/true, false, 20045, true);
            // Extruding is print.set_extrusion_length; xyz_ctrl takes no E.
            CHECK(agent.command_axis_control("dev-1", "E", 1.0, 10.0, 900, true, false, 20046, true) == BAMBU_NETWORK_ERR_INVALID_HANDLE);
            // The sign is the move's along the axis in G-code coordinates, whatever the kinematics.
            agent.command_axis_control("dev-1", "Y", 1.0, 10.0, 3000, /*is_core_xy=*/false, false, 20047, true);
        },
        6);
    REQUIRE(commands.size() == 6);
    CHECK(commands[0] == nlohmann::json::parse(R"({"print":{"command":"home","axes":"xyz"}})"));
    // A paused job allows homing X and Y, never Z.
    CHECK(commands[1] == nlohmann::json::parse(R"({"print":{"command":"home","axes":"xy"}})"));
    CHECK(commands[2] == nlohmann::json::parse(R"({"print":{"command":"set_bed_temp","temp":60}})"));
    CHECK(commands[3] == nlohmann::json::parse(R"({"print":{"command":"set_nozzle_temp","extruder_index":0,"target_temp":215}})"));
    CHECK(commands[4] == nlohmann::json::parse(R"({"print":{"command":"xyz_ctrl","axis":"Y","dir":-1,"distance":10.0}})"));
    CHECK(commands[5] == nlohmann::json::parse(R"({"print":{"command":"xyz_ctrl","axis":"Y","dir":1,"distance":10.0}})"));
}

TEST_CASE("each filament mapping entry carries the tool the send dialog names", "[OrcaPrinterAgent]") {
    // An OPCP send dialog writes extruder_id; a Bambu-shaped entry keeps the pair alone.
    const auto mapping = Probe::build_filament_mapping(
        R"([{"ams_id":0,"slot_id":5,"extruder_id":1},{"ams_id":255,"slot_id":255},{"ams_id":254,"slot_id":0}])");
    CHECK(mapping == nlohmann::json::parse(
        R"([{"filament_index":0,"ams_id":0,"slot_id":5,"extruder_id":1},{"filament_index":2,"ams_id":254,"slot_id":0}])"));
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
