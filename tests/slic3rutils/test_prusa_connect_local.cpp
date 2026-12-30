#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <functional>
#include <ios>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/filesystem/fstream.hpp>
#include <nlohmann/json.hpp>
#include <wx/string.h>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/PrintHost.hpp"
#include "slic3r/Utils/PrusaConnectLocal.hpp"
#include "test_utils.hpp"

using namespace Slic3r;
using Catch::Matchers::ContainsSubstring;

namespace {

namespace http = boost::beast::http;
using boost::asio::ip::tcp;

const std::string pairings  = "POST /api/v1/auth/app-pairings";
const std::string connector = "/api/v1/modules/com.github.aux.prusa3d.prusaslicer3-connector";
const std::string printers  = "GET " + connector + "/connect/slicer/v2/printers";
const std::string uploads   = "POST " + connector + "/connect/app/users/teams/1/uploads";
const std::string file      = "PUT " + connector + "/connect/app/teams/1/files/raw?upload_id=7";

struct Request
{
    std::string what; // method and path
    std::string authorization;
    std::string body;
};

struct Answer
{
    int         status{200};
    std::string body{"{}"};
};

// A server on loopback. `answer` runs on its thread, and no answer closes the connection.
class Server
{
public:
    explicit Server(std::function<std::optional<Answer>(const Request&)> answer)
        : m_answer(std::move(answer)), m_acceptor(m_io, {boost::asio::ip::make_address("127.0.0.1"), 0})
    {
        config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htPrusaConnectLocal));
        config.set_key_value("print_host", new ConfigOptionString("127.0.0.1:" + std::to_string(m_acceptor.local_endpoint().port())));
        config.set_key_value("printhost_cafile", new ConfigOptionString(""));
        accept_next();
        m_thread = std::thread([this] { m_io.run(); });
    }
    ~Server() { stop(); }

    // Ends the server, so the test can read `requests`.
    void stop()
    {
        m_io.stop();
        if (m_thread.joinable())
            m_thread.join();
    }

    std::vector<std::string> asked()
    {
        stop();
        std::vector<std::string> out;
        for (const Request& request : requests)
            out.push_back(request.what);
        return out;
    }

    DynamicPrintConfig   config;
    std::vector<Request> requests;

private:
    void accept_next()
    {
        m_acceptor.async_accept([this](boost::beast::error_code ec, tcp::socket socket) {
            if (ec)
                return;
            accept_next();
            boost::beast::flat_buffer         buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request, ec);
            if (ec)
                return;
            requests.push_back({std::string(request.method_string()) + " " + std::string(request.target()),
                                std::string(request[http::field::authorization]), request.body()});
            const std::optional<Answer> answer = m_answer(requests.back());
            if (!answer)
                return;
            http::response<http::string_body> reply{http::int_to_status(answer->status), request.version()};
            reply.body() = answer->body;
            reply.keep_alive(false);
            reply.prepare_payload();
            http::write(socket, reply, ec);
        });
    }

    std::function<std::optional<Answer>(const Request&)> m_answer;
    boost::asio::io_context                              m_io;
    tcp::acceptor                                        m_acceptor;
    std::thread                                          m_thread;
};

const Answer code_answer{200, R"({"device_code":"device","user_code":"ABCD-1234","verification_uri_complete":"http://server.test/pair?code=ABCD-1234","expires_in":600,"interval":1})"};

struct Upload
{
    bool                     done{false};
    std::vector<std::string> errors;
};

Upload upload(Server& server, const PrusaConnectLocal& host, bool cancel = false)
{
    const ScopedTemporaryFile source;
    boost::filesystem::ofstream(source.path(), std::ios::binary) << "; test upload\n";
    PrintHostUpload data;
    data.source_path   = source.path();
    data.upload_path   = "folder/cube.gcode";
    data.post_action   = PrintHostPostUploadAction::StartPrint;
    data.extended_info = {{"printer_uuid", "printer-1"}};
    Upload result;
    result.done = host.upload(std::move(data), [cancel](Http::Progress, bool& stop) { stop = stop || cancel; },
                              [&](wxString error) { result.errors.push_back(error.utf8_string()); }, [](wxString, wxString) {});
    server.stop();
    return result;
}

} // namespace

TEST_CASE("The prusaconnectlocal host type makes a Prusa Connect Local host", "[PrintHost][PrusaConnectLocal]")
{
    DynamicPrintConfig config;
    config.set_key_value("print_host", new ConfigOptionString("server.test"));
    config.set_key_value("printhost_cafile", new ConfigOptionString(""));
    config.set_deserialize_strict("host_type", "prusaconnectlocal");
    const std::unique_ptr<PrintHost> host(PrintHost::get_print_host(&config));
    REQUIRE(host);
    CHECK(std::string(host->get_name()) == "Prusa Connect Local");
    CHECK(host->get_host() == "http://server.test");
}

TEST_CASE("A Prusa Connect Local address is reduced to the server", "[PrintHost][PrusaConnectLocal]")
{
    const auto [typed, address] = GENERATE(table<std::string, std::string>({
        {"server.local", "http://server.local"},
        {" Server.local:8080/ ", "http://server.local:8080"},
        {"https://server.test:443/printers?x=1", "https://server.test"},
        {"http://server.test:443", "http://server.test:443"},
        {"http://[fd00::1]:8080/", "http://[fd00::1]:8080"},
        {"", ""},
        {"ftp://server.test", ""},
        {"http://user@server.test", ""},
        {"two words", ""},
    }));
    CAPTURE(typed);
    CHECK(PrusaConnectLocal::normalize_address(typed) == address);
}

TEST_CASE("Pairing waits until the code is approved", "[PrintHost][PrusaConnectLocal]")
{
    int    polls = 0;
    Server server([&](const Request& request) -> std::optional<Answer> {
        if (request.what == pairings)
            return code_answer;
        return ++polls == 1 ? Answer{400, R"({"code":"core.auth/APP_PAIRING_PENDING"})"} :
                              Answer{200, R"({"id":"credential","access_token":"secret"})"};
    });
    wxString    error;
    std::string shown;
    const auto  credential = PrusaConnectLocal(&server.config).pair([&](const PrusaConnectLocal::Pairing& pairing) { shown = pairing.user_code; },
                                                                    [] { return false; }, error);
    CHECK(server.asked() == std::vector<std::string>{pairings, pairings + "/token", pairings + "/token"});
    CHECK(shown == "ABCD-1234");
    REQUIRE(credential);
    CHECK(credential->id == "credential");
    CHECK(credential->token == "secret");
    CHECK(error.empty());
}

TEST_CASE("Pairing that doesn't work out says why", "[PrintHost][PrusaConnectLocal]")
{
    const auto [answer, expected] = GENERATE(table<std::string, std::string>({
        {"core.auth/APP_PAIRING_DENIED", "declined"},
        {"core.auth/APP_PAIRING_EXPIRED", "expired"},
    }));
    Server   server([&, body = "{\"code\":\"" + answer + "\"}"](const Request& request) -> std::optional<Answer> {
        return request.what == pairings ? code_answer : Answer{400, body};
    });
    wxString error;
    CHECK_FALSE(PrusaConnectLocal(&server.config).pair([](const PrusaConnectLocal::Pairing&) {}, [] { return false; }, error));
    CHECK_THAT(error.utf8_string(), ContainsSubstring(expected));
}

TEST_CASE("Pairing with something else than a server of Prusa Connect Local shows no code", "[PrintHost][PrusaConnectLocal]")
{
    Server   server([](const Request&) { return Answer{200, "<html>a router</html>"}; });
    bool     shown = false;
    wxString error;
    CHECK_FALSE(PrusaConnectLocal(&server.config).pair([&](const PrusaConnectLocal::Pairing&) { shown = true; }, [] { return false; }, error));
    CHECK_FALSE(shown);
    CHECK_THAT(error.utf8_string(), ContainsSubstring("isn't a Prusa Connect Local server"));
}

TEST_CASE("A sign-in approved after Cancel is revoked", "[PrintHost][PrusaConnectLocal]")
{
    std::atomic<bool> canceled{false};
    Server            server([&](const Request& request) -> std::optional<Answer> {
        if (request.what == pairings)
            return code_answer;
        canceled = true;
        return Answer{200, R"({"id":"credential","access_token":"secret"})"};
    });
    wxString error;
    CHECK_FALSE(PrusaConnectLocal(&server.config).pair([](const PrusaConnectLocal::Pairing&) {}, [&] { return canceled.load(); }, error));
    CHECK(error.empty());
    CHECK(server.asked().back() == "DELETE /api/v1/auth/credentials/credential");
    CHECK(server.requests.back().authorization == "Bearer secret");
}

TEST_CASE("Signing out ends the sign-in on the server and here", "[PrintHost][PrusaConnectLocal]")
{
    const int               status = GENERATE(204, 500);
    Server                  server([&](const Request&) { return Answer{status, ""}; });
    const PrusaConnectLocal host(&server.config);
    host.sign_in({"credential", "secret"}, false);
    REQUIRE(host.is_logged_in());
    CHECK(host.sign_out() == (status == 204));
    CHECK_FALSE(host.is_logged_in());
    CHECK(server.asked() == std::vector<std::string>{"DELETE /api/v1/auth/credentials/credential"});
}

TEST_CASE("Only printers of the sliced model are listed, the ready ones first", "[PrintHost][PrusaConnectLocal]")
{
    Server server([](const Request&) {
        return Answer{200, R"({"printers":[
            {"uuid":"1","name":"Busy","model":"MK4S","legacy_printer_model":"MK4S","connect_state":"PRINTING"},
            {"uuid":"2","name":"Other","model":"MINI","legacy_printer_model":"MINIIS","connect_state":"IDLE"},
            {"uuid":"3","name":"Free","model":"MK4S","legacy_printer_model":"MK4S","connect_state":"FINISHED"}]})"};
    });
    const PrusaConnectLocal host(&server.config);
    host.sign_in({"credential", "secret"}, false);
    DynamicPrintConfig sliced;
    sliced.set_key_value("machine_start_gcode", new ConfigOptionString("M17\nM862.3 P \"MK4S\" ; printer model check\n"));

    std::vector<PrusaConnectLocal::Printer> found;
    wxString                                error;
    REQUIRE(host.list_printers(PrusaConnectLocal::printer_model(sliced), found, error));
    REQUIRE(found.size() == 2);
    CHECK(found[0].name == "Free");
    CHECK(found[0].ready);
    CHECK(found[1].name == "Busy");
    CHECK_FALSE(found[1].ready);
    CHECK(server.asked() == std::vector<std::string>{printers});
    CHECK(server.requests.front().authorization == "Bearer secret");
}

TEST_CASE("A print goes to the chosen printer of Prusa Connect Local", "[PrintHost][PrusaConnectLocal]")
{
    Server                  server([](const Request& request) { return request.what == uploads ? Answer{200, R"({"id":7})"} : Answer{}; });
    const PrusaConnectLocal host(&server.config);
    host.sign_in({"credential", "secret"}, false);
    const Upload result = upload(server, host);
    CHECK(result.done);
    CHECK(result.errors.empty());
    REQUIRE(server.asked() == std::vector<std::string>{uploads, file});
    CHECK(nlohmann::json::parse(server.requests[0].body) ==
          nlohmann::json{{"filename", "cube.gcode"}, {"size", 14}, {"printer_uuid", "printer-1"}, {"set_ready", true}, {"position", 0}});
    CHECK(server.requests[1].body == "; test upload\n");
    CHECK(server.requests[1].authorization == "Bearer secret");
}

TEST_CASE("A refused print shows the server's reason and sends no file", "[PrintHost][PrusaConnectLocal]")
{
    Server                  server([](const Request&) { return Answer{400, R"({"code":"BAD_REQUEST","message":"BAD_REQUEST","reason":"the printer is PRINTING"})"}; });
    const PrusaConnectLocal host(&server.config);
    host.sign_in({"credential", "secret"}, false);
    const Upload result = upload(server, host);
    CHECK_FALSE(result.done);
    CHECK(result.errors == std::vector<std::string>{"the printer is PRINTING"});
    CHECK(server.asked() == std::vector<std::string>{uploads});
}

TEST_CASE("An expired sign-in is forgotten", "[PrintHost][PrusaConnectLocal]")
{
    Server                  server([](const Request&) { return Answer{401, "{}"}; });
    const PrusaConnectLocal host(&server.config);
    host.sign_in({"credential", "secret"}, false);
    const Upload result = upload(server, host);
    CHECK_FALSE(result.done);
    REQUIRE(result.errors.size() == 1);
    CHECK_THAT(result.errors.front(), ContainsSubstring("has expired"));
    CHECK_FALSE(host.is_logged_in());
}

TEST_CASE("A lost answer after the whole file says that the print may have started", "[PrintHost][PrusaConnectLocal]")
{
    Server server([](const Request& request) -> std::optional<Answer> {
        return request.what == uploads ? std::optional<Answer>(Answer{200, R"({"id":7})"}) : std::nullopt;
    });
    const PrusaConnectLocal host(&server.config);
    host.sign_in({"credential", "secret"}, false);
    const Upload result = upload(server, host);
    CHECK_FALSE(result.done);
    REQUIRE(result.errors.size() == 1);
    CHECK_THAT(result.errors.front(), ContainsSubstring("may have started"));
}

TEST_CASE("A canceled upload shows no error", "[PrintHost][PrusaConnectLocal]")
{
    Server                  server([](const Request& request) { return request.what == uploads ? Answer{200, R"({"id":7})"} : Answer{}; });
    const PrusaConnectLocal host(&server.config);
    host.sign_in({"credential", "secret"}, false);
    const Upload result = upload(server, host, true);
    CHECK_FALSE(result.done);
    CHECK(result.errors.empty());
}
