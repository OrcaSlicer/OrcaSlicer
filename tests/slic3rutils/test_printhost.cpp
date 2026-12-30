#include <catch2/catch_all.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/filesystem/fstream.hpp>
#include <nlohmann/json.hpp>
#include <wx/string.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/Config.hpp"
#include "libslic3r/LifecycleEvents.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/Operations/Outcome.hpp"
#include "slic3r/GUI/Operations/PrinterOps.hpp"
#include "slic3r/Utils/ElegooLink.hpp"
#include "slic3r/Utils/PrintHost.hpp"
#include "slic3r/Utils/Flashforge.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/Moonraker.hpp"
#include "test_utils.hpp"

using namespace Slic3r;

namespace {

class TestPrintHost : public PrintHost
{
public:
    using PrintHost::format_error;

    const char* get_name() const override { return "Test"; }
    bool test(wxString&) const override { return true; }
    wxString get_test_ok_msg() const override { return {}; }
    wxString get_test_failed_msg(wxString&) const override { return {}; }
    bool upload(PrintHostUpload, ProgressFn, ErrorFn, InfoFn) const override { return true; }
    bool has_auto_discovery() const override { return false; }
    bool can_test() const override { return false; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return {}; }
    std::string get_host() const override { return {}; }
};

class ThrowingPrintHost : public TestPrintHost
{
public:
    bool upload(PrintHostUpload, ProgressFn, ErrorFn, InfoFn) const override { throw std::runtime_error("reply could not be read"); }
};

struct UploadEvents
{
    std::vector<LifecycleEvent>   events;
    std::vector<LifecycleEvtCode> codes;
    std::vector<std::string>      errors;
    bool                          uploaded{false};

    explicit UploadEvents(std::unique_ptr<PrintHost> host)
    {
        set_lifecycle_hook_fn([this](LifecycleEvent event, const LifecycleEventContext& ctx) {
            events.push_back(event);
            codes.push_back(ctx.code);
        });

        PrintHostJob job;
        job.printhost               = std::move(host);
        job.upload_data.source_path = "plate.gcode";
        try {
            uploaded = PrintHostJobQueue::upload_job(job, [](Http::Progress, bool&) {},
                                                     [this](wxString error) { errors.push_back(error.ToStdString()); },
                                                     [](wxString, wxString) {});
        } catch (...) {
            set_lifecycle_hook_fn(nullptr);
            throw;
        }
        set_lifecycle_hook_fn(nullptr);
    }
};

std::string format_error(const std::string& body, const std::string& error, unsigned status)
{
    return TestPrintHost().format_error(body, error, status).ToStdString();
}

std::string envelope(int code, const std::string& message, const std::string& traceback)
{
    return nlohmann::json{{"error", {{"code", code}, {"message", message}, {"traceback", traceback}}}}.dump();
}

std::string moonraker_error(int code, const std::string& message, const std::string& detail = {})
{
    std::string line = "tornado.web.HTTPError: HTTP " + std::to_string(code) + ": " + message;
    if (!detail.empty())
        line += " (" + detail + ")";
    return envelope(code, message, "Traceback (most recent call last):\n  ...\n" + line + "\n");
}

// A real Moonraker body for uploading a file that is being printed.
constexpr const char* k_busy_file_403 =
    R"JSON({"error": {"code": 403, "message": "Forbidden", "traceback": "Traceback (most recent call last):\n\n  File \"/home/lava/moonraker/moonraker/components/file_manager/file_manager.py\", line 1017, in _finish_gcode_upload\n    can_start = self._handle_operation_check(check_path)\n                ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^\n\nmoonraker.utils.exceptions.ServerError: File currently in use\n\nDuring handling of the above exception, another exception occurred:\n\nTraceback (most recent call last):\n\n  File \"/home/lava/moonraker/moonraker/components/application.py\", line 1069, in post\n    raise tornado.web.HTTPError(\ntornado.web.HTTPError: HTTP 403: Forbidden (File is loaded, upload not permitted)\n"}})JSON";

// Replies a print host can send instead of JSON: a proxy or login page, nothing, a cut-off body.
const std::vector<std::string> non_json_replies = {
    "<html><body>proxy login required</body></html>",
    "",
    "{\"err\":",
    "{\"detail\":{\"matlStationInfo\":{\"slotInfos\":[{\"slotId\":1,",
};

namespace http = boost::beast::http;
using boost::asio::ip::tcp;

// Exercise the Print Host over loopback, including its preflight and both POSTs.
struct MoonrakerUpload
{
    http::status upload_status = http::status::created;
    http::status start_status  = http::status::ok;
    std::string  upload_reply  = "{}";
    // Answer to a look at print_stats, or none.
    std::string  print_stats;
    std::chrono::milliseconds answer_delay{0};
    std::string  multipart;
    int          uploads = 0;
    int          looks   = 0;
    std::vector<std::string> starts;
    std::vector<std::string> errors;
    std::vector<std::string> notes;

    bool send(const std::string& plate, PrintHostPostUploadAction action = PrintHostPostUploadAction::StartPrint)
    {
        boost::asio::io_context io;
        tcp::acceptor acceptor(io, {boost::asio::ip::make_address("127.0.0.1"), 0});
        DynamicPrintConfig config;
        config.set_key_value("print_host", new ConfigOptionString("http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port())));
        config.set_key_value("printhost_apikey", new ConfigOptionString(""));
        config.set_key_value("printhost_cafile", new ConfigOptionString(""));
        config.set_key_value("printhost_ssl_ignore_revoke", new ConfigOptionBool(false));

        PrintHostUpload data;
        data.use_3mf = !plate.empty();
        if (data.use_3mf)
            data.extended_info["plateindex"] = plate;
        data.upload_path = data.use_3mf ? "job.gcode.3mf" : "job.gcode";
        data.post_action = action;
        const ScopedTemporaryFile file;
        boost::filesystem::ofstream(file.path()) << "; test upload\n";
        data.source_path = file.path();

        accept_next(acceptor);
        std::thread server([&] { io.run(); });
        const ScopeGuard stop([&] {
            io.stop();
            server.join();
        });
        return Moonraker(&config).upload(std::move(data), [](Http::Progress, bool&) {},
                                        [&](wxString error) { errors.push_back(error.ToStdString()); },
                                        [&](wxString tag, wxString note) { notes.push_back((tag + ": " + note).ToStdString()); });
    }

private:
    void accept_next(tcp::acceptor& acceptor)
    {
        acceptor.async_accept([this, &acceptor](boost::beast::error_code ec, tcp::socket socket) {
            if (ec)
                return;
            accept_next(acceptor);
            boost::beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request, ec);
            if (ec)
                return;
            http::response<http::string_body> reply{http::status::not_found, request.version()};
            if (request.target() == "/server/info") {
                reply.result(http::status::ok);
                reply.body() = R"({"result":{"klippy_state":"ready"}})";
            } else if (request.method() == http::verb::post && request.target() == "/server/files/upload") {
                ++uploads;
                std::this_thread::sleep_for(answer_delay);
                multipart = request.body();
                reply.result(upload_status);
                reply.body() = upload_reply;
            } else if (request.method() == http::verb::post && request.target() == "/printer/print/start") {
                starts.push_back(request.body());
                reply.result(start_status);
                reply.body() = start_status == http::status::ok ? R"({"result":"ok"})" : "start rejected";
            }
            else if (request.method() == http::verb::get && request.target() == "/printer/objects/query?print_stats") {
                ++looks;
                if (!print_stats.empty()) {
                    reply.result(http::status::ok);
                    reply.body() = R"({"result":{"eventtime":1.0,"status":{"print_stats":)" + print_stats + "}}}";
                }
            }
            reply.keep_alive(false);
            reply.prepare_payload();
            http::write(socket, reply, ec);
        });
    }
};

// Uploads to a loopback Elegoo printer that answers the upload with HTTP 500 and the given body, and returns the errors shown.
std::vector<std::string> elegoo_upload_errors(const std::string& upload_reply)
{
    boost::asio::io_context io;
    tcp::acceptor acceptor(io, {boost::asio::ip::make_address("127.0.0.1"), 0});
    DynamicPrintConfig config;
    config.set_key_value("print_host", new ConfigOptionString("http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port())));
    config.set_key_value("printhost_apikey", new ConfigOptionString(""));
    config.set_key_value("printhost_cafile", new ConfigOptionString(""));
    config.set_key_value("printhost_ssl_ignore_revoke", new ConfigOptionBool(false));
    config.set_key_value("printer_model", new ConfigOptionString("Elegoo Centauri Carbon"));

    const ScopedTemporaryFile file;
    boost::filesystem::ofstream(file.path()) << "; test upload\n";
    PrintHostUpload data;
    data.source_path = file.path();
    data.upload_path = "job.gcode";

    std::function<void()> accept_next = [&] {
        acceptor.async_accept([&](boost::beast::error_code ec, tcp::socket socket) {
            if (ec)
                return;
            accept_next();
            boost::beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request, ec);
            if (ec)
                return;
            const bool is_upload = request.target() == "/uploadFile/upload";
            http::response<http::string_body> reply{is_upload ? http::status::internal_server_error : http::status::ok, request.version()};
            reply.body() = is_upload ? upload_reply : "ELEGOO";
            reply.keep_alive(false);
            reply.prepare_payload();
            http::write(socket, reply, ec);
        });
    };
    accept_next();
    std::thread server([&] { io.run(); });
    const ScopeGuard stop([&] {
        io.stop();
        server.join();
    });

    std::vector<std::string> errors;
    ElegooLink(&config).upload(std::move(data), [](Http::Progress, bool&) {},
                               [&](wxString error) { errors.push_back(error.ToStdString()); }, [](wxString, wxString) {});
    return errors;
}

} // namespace

TEST_CASE("The Moonraker print host starts the selected 3MF plate at the stored path", "[PrintHost][Moonraker][Regression]")
{
    const std::string plate = GENERATE("1", "7");
    CAPTURE(plate);
    MoonrakerUpload job;
    job.upload_reply = R"({"item":{"path":"folder/renamed job.gcode.3mf"},"print_started":false,"print_queued":false})";
    REQUIRE(job.send(plate));
    CHECK(job.errors.empty());
    CHECK_THAT(job.multipart, Catch::Matchers::ContainsSubstring("name=\"plateindex\"\r\n\r\n" + plate + "\r\n"));
    REQUIRE(job.starts.size() == 1);
    CHECK(nlohmann::json::parse(job.starts.front()) == nlohmann::json{{"filename", "folder/renamed job.gcode.3mf"}, {"plateindex", plate}});
}

TEST_CASE("The Moonraker print host starts plain G-code by filename alone", "[PrintHost][Moonraker]")
{
    MoonrakerUpload job;
    REQUIRE(job.send(""));
    CHECK_THAT(job.multipart, !Catch::Matchers::ContainsSubstring("plateindex"));
    REQUIRE(job.starts.size() == 1);
    CHECK(nlohmann::json::parse(job.starts.front()) == nlohmann::json{{"filename", "job.gcode"}});
}

TEST_CASE("The Moonraker print host only uploads when no print is requested", "[PrintHost][Moonraker]")
{
    MoonrakerUpload job;
    REQUIRE(job.send("7", PrintHostPostUploadAction::None));
    CHECK_THAT(job.multipart, Catch::Matchers::ContainsSubstring("name=\"print\"\r\n\r\nfalse\r\n"));
    CHECK(job.starts.empty());
}

TEST_CASE("The Moonraker print host skips a separate start for started or queued jobs", "[PrintHost][Moonraker]")
{
    MoonrakerUpload job;
    job.upload_reply = GENERATE(R"({"print_started":true})", R"({"print_queued":true})");
    REQUIRE(job.send("7"));
    CHECK_THAT(job.multipart, Catch::Matchers::ContainsSubstring("name=\"print\"\r\n\r\ntrue\r\n"));
    CHECK(job.starts.empty());
}

TEST_CASE("The Moonraker print host does not call a job failed that a proxy stopped waiting for", "[PrintHost][Moonraker][Regression]")
{
    MoonrakerUpload job;
    job.upload_reply = "<html><body>504 Gateway Time-out</body></html>";
    SECTION("the printer runs its startup checks") {
        job.print_stats = R"({"filename":"","state":"preprinting","message":"","info":{"prep_stage":"heating_bed"}})";
        const bool separate_start = GENERATE(false, true);
        CAPTURE(separate_start);
        if (separate_start) {
            job.upload_reply = "{}";
            job.start_status = http::status::gateway_timeout;
        } else {
            job.upload_status = http::status::gateway_timeout;
            job.answer_delay  = std::chrono::milliseconds(300);
        }
        REQUIRE(job.send(""));
        CHECK(job.notes == std::vector<std::string>{"job_sent: The job was sent. The printer is running its startup checks."});
        CHECK(job.starts.size() == (separate_start ? 1 : 0));
    }
    SECTION("the printer does not say") {
        job.upload_status = http::status::gateway_timeout;
        job.print_stats   = GENERATE("", R"({"filename":"","state":"standby","message":""})");
        REQUIRE(job.send(""));
        REQUIRE(job.notes.size() == 1);
        CHECK_THAT(job.notes.front(), Catch::Matchers::ContainsSubstring("has not confirmed the start yet"));
        CHECK(job.starts.empty());
    }
    CHECK(job.errors.empty());
    CHECK(job.uploads == 1);
    CHECK(job.looks == 1);
}

TEST_CASE("The Moonraker print host reports an unanswered start that failed", "[PrintHost][Moonraker]")
{
    MoonrakerUpload job;
    job.upload_status = http::status::gateway_timeout;
    SECTION("the printer reports an error") {
        job.print_stats = R"({"filename":"job.gcode","state":"error","message":"Heater not heating"})";
        CHECK_FALSE(job.send(""));
        CHECK(job.errors == std::vector<std::string>{"The file was sent, but the printer reports an error: Heater not heating"});
    }
    SECTION("no print was requested") {
        CHECK_FALSE(job.send("", PrintHostPostUploadAction::None));
        CHECK(job.errors.size() == 1);
        CHECK(job.looks == 0);
    }
    CHECK(job.notes.empty());
    CHECK(job.starts.empty());
    CHECK(job.uploads == 1);
}

TEST_CASE("The Moonraker print host reports upload and fallback start failures", "[PrintHost][Moonraker]")
{
    MoonrakerUpload job;
    SECTION("upload rejected") {
        job.upload_status = http::status::forbidden;
        job.upload_reply  = "upload rejected";
        CHECK_FALSE(job.send("7"));
        CHECK(job.starts.empty());
        CHECK(job.errors == std::vector<std::string>{"HTTP 403: upload rejected"});
    }
    SECTION("start rejected") {
        job.start_status = http::status::bad_request;
        CHECK_FALSE(job.send("7"));
        CHECK(job.starts.size() == 1);
        CHECK(job.errors == std::vector<std::string>{"HTTP 400: start rejected"});
    }
}

TEST_CASE("An Elegoo upload refused with an unknown error asks for an idle printer", "[PrintHost][ElegooLink][Regression]")
{
    const std::string body = R"({"code": "111111","messages": [{"field": "common_field","message": -4},{"field": "","message": "unknow error"}],"data": null,"success": false})";
    const std::vector<std::string> errors = elegoo_upload_errors(body);
    REQUIRE(errors.size() == 1);
    CHECK_THAT(errors.front(), Catch::Matchers::ContainsSubstring("Make sure that the printer is idle"));
    CHECK_THAT(errors.front(), Catch::Matchers::EndsWith("\nHTTP 500: " + body));
}

TEST_CASE("Other Elegoo upload errors are shown as the printer sent them", "[PrintHost][ElegooLink]")
{
    const std::string body = GENERATE(as<std::string>{},
                                      R"({"code":"111111","messages":[{"field":"common_field","message":-3}],"data":null,"success":false})",
                                      R"({"code":"111111","messages":[{"field":"filename","message":"-4"}],"data":null,"success":false})",
                                      "<html>Internal Server Error</html>");
    CAPTURE(body);
    CHECK(elegoo_upload_errors(body) == std::vector<std::string>{"HTTP 500: " + body});
}

TEST_CASE("A Klipper upload error shows its reason instead of a Python traceback", "[PrintHost][Regression]")
{
    const std::string msg = format_error(k_busy_file_403, "", 403);
    INFO("actual: " << msg);

    CHECK(msg == "HTTP 403: Forbidden (File is loaded, upload not permitted)");
    CHECK_THAT(msg, !Catch::Matchers::ContainsSubstring("Traceback"));
    CHECK_THAT(msg, !Catch::Matchers::ContainsSubstring("file_manager.py"));
}

TEST_CASE("The specific cause is recovered from a file endpoint's traceback", "[PrintHost]")
{
    SECTION("a plain detail")
    {
        const std::string body = moonraker_error(403, "Forbidden", "File is loaded, upload not permitted");
        CHECK(format_error(body, "", 403) == "HTTP 403: Forbidden (File is loaded, upload not permitted)");
    }

    SECTION("a detail whose own parentheses nest (a filename)")
    {
        const std::string detail = "Directory does not exist (/home/pi/gcodes/plate (1).gcode)";
        const std::string body   = moonraker_error(400, "Bad Request", detail);
        CHECK(format_error(body, "", 400) == "HTTP 400: Bad Request (" + detail + ")");
    }

    SECTION("a detail that contains the reason phrase")
    {
        const std::string body = moonraker_error(403, "Forbidden", "Forbidden zone: access denied");
        CHECK(format_error(body, "", 403) == "HTTP 403: Forbidden (Forbidden zone: access denied)");
    }

    SECTION("a detail that spans lines")
    {
        const std::string detail = "Move out of range\nX=250.000 Y=10.000";
        const std::string body   = moonraker_error(400, "Bad Request", detail);
        CHECK(format_error(body, "", 400) == "HTTP 400: Bad Request (" + detail + ")");
    }

    SECTION("a detail that only repeats the reason phrase is dropped")
    {
        const std::string body = moonraker_error(401, "Unauthorized", "Unauthorized");
        CHECK(format_error(body, "", 401) == "HTTP 401: Unauthorized");
    }
}

TEST_CASE("An unhandled exception shows its type and message", "[PrintHost]")
{
    const std::string frame = "Traceback (most recent call last):\n"
                              "  File \"/home/pi/moonraker/moonraker/components/file_manager/file_manager.py\", line 1, in write\n"
                              "    self._write(data)\n";

    SECTION("a one-line message")
    {
        const std::string body = envelope(500, "Internal Server Error", frame + "OSError: [Errno 28] No space left on device\n");
        CHECK(format_error(body, "", 500) == "HTTP 500: Internal Server Error (OSError: [Errno 28] No space left on device)");
    }

    SECTION("a message that spans lines")
    {
        const std::string body = envelope(500, "Internal Server Error", frame + "ServerError: Klippy request failed\n  see klippy.log\n");
        CHECK(format_error(body, "", 500) == "HTTP 500: Internal Server Error (ServerError: Klippy request failed\n  see klippy.log)");
    }

    SECTION("raised while handling an HTTPError with the same code")
    {
        const std::string traceback = frame + "tornado.web.HTTPError: HTTP 500: Internal Server Error (Database locked)\n\n"
                                              "During handling of the above exception, another exception occurred:\n\n" +
                                      frame + "OSError: [Errno 5] Input/output error\n";
        const std::string body      = envelope(500, "Internal Server Error", traceback);
        CHECK(format_error(body, "", 500) == "HTTP 500: Internal Server Error (OSError: [Errno 5] Input/output error)");
    }

    SECTION("a traceback with no header")
    {
        const std::string body = envelope(500, "Internal Server Error", "OSError: [Errno 5] Input/output error");
        CHECK(format_error(body, "", 500) == "HTTP 500: Internal Server Error (OSError: [Errno 5] Input/output error)");
    }
}

TEST_CASE("A reason already complete in message is shown unchanged", "[PrintHost]")
{
    SECTION("message is the whole reason, no trailing detail")
    {
        const std::string body = moonraker_error(503, "Klippy is not ready");
        CHECK(format_error(body, "", 503) == "HTTP 503: Klippy is not ready");
    }

    SECTION("a message that itself contains parentheses is not duplicated")
    {
        const std::string reason = "Requested blocks (0-5) are unavailable";
        const std::string body   = moonraker_error(400, reason);
        CHECK(format_error(body, "", 400) == "HTTP 400: " + reason);
    }
}

TEST_CASE("A Moonraker error with no usable detail shows just the reason phrase", "[PrintHost]")
{
    struct Case
    {
        const char* name;
        const char* body;
        unsigned status;
        const char* expected;
    };

    const auto c = GENERATE(
        Case{"an empty traceback", R"JSON({"error": {"code": 500, "message": "Internal Server Error", "traceback": ""}})JSON", 500,
             "HTTP 500: Internal Server Error"},
        Case{"a traceback of only whitespace", R"JSON({"error": {"code": 500, "message": "Internal Server Error", "traceback": "\n \n"}})JSON",
             500, "HTTP 500: Internal Server Error"});

    DYNAMIC_SECTION(c.name) { CHECK(format_error(c.body, "", c.status) == c.expected); }
}

TEST_CASE("A percent sign in the reason is not a format specifier", "[PrintHost]")
{
    const std::string body = moonraker_error(507, "Insufficient Storage", "disk 100% full");
    CHECK(format_error(body, "", 507) == "HTTP 507: Insufficient Storage (disk 100% full)");
}

TEST_CASE("Error bodies that are not a Moonraker envelope are left unchanged", "[PrintHost]")
{
    SECTION("OctoPrint's string-valued error member")
    {
        const std::string body = R"JSON({"error": "File not found"})JSON";
        CHECK(format_error(body, "", 404) == "HTTP 404: " + body);
    }

    SECTION("PrusaLink's top-level message, not under error")
    {
        const std::string body = R"JSON({"title": "Conflict", "message": "Printer is printing"})JSON";
        CHECK(format_error(body, "", 409) == "HTTP 409: " + body);
    }

    SECTION("a body that is not JSON")
    {
        const std::string html = "<html><head><title>502 Bad Gateway</title></head></html>";
        CHECK(format_error(html, "", 502) == "HTTP 502: " + html);
    }

    SECTION("an error object with no traceback")
    {
        const std::string body = R"JSON({"error": {"code": 500, "message": "Internal Server Error"}})JSON";
        CHECK(format_error(body, "", 500) == "HTTP 500: " + body);
    }

    SECTION("an error object whose traceback is null")
    {
        const std::string body = R"JSON({"error": {"code": 500, "message": "Internal Server Error", "traceback": null}})JSON";
        CHECK(format_error(body, "", 500) == "HTTP 500: " + body);
    }

    SECTION("an envelope whose reason phrase is empty")
    {
        const std::string body = envelope(403, "", "Traceback (most recent call last):\nOSError: denied\n");
        CHECK(format_error(body, "", 403) == "HTTP 403: " + body);
    }

    SECTION("a transport error with no HTTP status")
    {
        CHECK(format_error("", "curl:Could not connect", 0) == "curl:Could not connect");
    }
}

TEST_CASE("Print host error code is read from a JSON reply", "[PrintHost]")
{
    CHECK(PrintHost::get_err_code_from_body(R"({"err":0})") == 0);
    CHECK(PrintHost::get_err_code_from_body(R"({"err":2})") == 2);
    CHECK(PrintHost::get_err_code_from_body(R"({"status":"ok"})") == 0);
}

TEST_CASE("Print host error code reports a reply that is not JSON as an error", "[PrintHost]")
{
    const std::string body = GENERATE(from_range(non_json_replies));
    int err = 0;
    REQUIRE_NOTHROW(err = PrintHost::get_err_code_from_body(body));
    CHECK(err != 0);
}

TEST_CASE("Print host error code tolerates a wrongly typed err field", "[PrintHost]")
{
    const std::string body = GENERATE(as<std::string>{}, R"({"err":"busy"})", R"({"err":{"code":1}})", R"([1,2])");
    CHECK_NOTHROW(PrintHost::get_err_code_from_body(body));
}

TEST_CASE("Flashforge material slots are read from a well-formed reply", "[PrintHost][Flashforge]")
{
    const std::string body = R"({"code":0,"detail":{"hasMatlStation":true,"matlStationInfo":{"slotCnt":2,"slotInfos":[
        {"slotId":1,"hasFilament":true,"materialName":"PLA","materialColor":"#FFFFFF"},
        {"slotId":2,"hasFilament":false,"materialName":"","materialColor":""}]}}})";

    std::vector<FlashforgeMaterialSlot> slots;
    bool supports_station = false;
    REQUIRE(Flashforge::parse_material_slots(body, slots, &supports_station));
    CHECK(supports_station);
    REQUIRE(slots.size() == 2);
    CHECK(slots[0].slot_id == 1);
    CHECK(slots[0].has_filament);
    CHECK(slots[0].material_name == "PLA");
    CHECK(slots[0].material_color == "#FFFFFF");
    CHECK(slots[1].slot_id == 2);
    CHECK_FALSE(slots[1].has_filament);
}

TEST_CASE("Flashforge material slots accept numbers as strings and flags as numbers", "[PrintHost][Flashforge]")
{
    const std::string body = R"({"detail":{"matlStationInfo":{"slotInfos":[
        {"slotId":"3","hasFilament":1,"materialName":null,"materialColor":7}]}}})";

    std::vector<FlashforgeMaterialSlot> slots;
    REQUIRE_NOTHROW(Flashforge::parse_material_slots(body, slots, nullptr));
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].slot_id == 3);
    CHECK(slots[0].has_filament);
    CHECK(slots[0].material_name.empty());
    CHECK(slots[0].material_color.empty());
}

TEST_CASE("Flashforge material slots skip entries that are not objects", "[PrintHost][Flashforge]")
{
    const std::string body = R"({"detail":{"matlStationInfo":{"slotInfos":[5,"slot",null,[],
        {"slotId":4,"hasFilament":true,"materialName":"PETG"}]}}})";

    std::vector<FlashforgeMaterialSlot> slots;
    REQUIRE_NOTHROW(Flashforge::parse_material_slots(body, slots, nullptr));
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].slot_id == 4);
    CHECK(slots[0].material_name == "PETG");
}

TEST_CASE("Flashforge material slots tolerate slot info that is not a list", "[PrintHost][Flashforge]")
{
    const std::string body = GENERATE(as<std::string>{},
                                      R"({"detail":{"matlStationInfo":{"slotInfos":5}}})",
                                      R"({"detail":{"matlStationInfo":{"slotInfos":"none"}}})",
                                      R"({"detail":{"matlStationInfo":7}})",
                                      R"({"detail":"offline"})");

    std::vector<FlashforgeMaterialSlot> slots;
    bool ok = false;
    REQUIRE_NOTHROW(ok = Flashforge::parse_material_slots(body, slots, nullptr));
    CHECK(ok);
    CHECK(slots.empty());
}

TEST_CASE("Flashforge material slots reject a reply that is not JSON", "[PrintHost][Flashforge]")
{
    const std::string body = GENERATE(from_range(non_json_replies));
    std::vector<FlashforgeMaterialSlot> slots;
    bool ok = true;
    REQUIRE_NOTHROW(ok = Flashforge::parse_material_slots(body, slots, nullptr));
    CHECK_FALSE(ok);
    CHECK(slots.empty());
}

TEST_CASE("An upload that throws still finishes with an error", "[PrintHost][LifecycleEvents]")
{
    UploadEvents run(std::make_unique<ThrowingPrintHost>());

    CHECK_FALSE(run.uploaded);
    CHECK(run.errors == std::vector<std::string>{"reply could not be read"});
    CHECK(run.events == std::vector<LifecycleEvent>{LifecycleEvent::UploadStarted, LifecycleEvent::UploadFinished});
    CHECK(run.codes == std::vector<LifecycleEvtCode>{LifecycleEvtCode::Ok, LifecycleEvtCode::Error});
}

TEST_CASE("A successful upload finishes without an error", "[PrintHost][LifecycleEvents]")
{
    UploadEvents run(std::make_unique<TestPrintHost>());

    CHECK(run.uploaded);
    CHECK(run.errors.empty());
    CHECK(run.events == std::vector<LifecycleEvent>{LifecycleEvent::UploadStarted, LifecycleEvent::UploadFinished});
    CHECK(run.codes == std::vector<LifecycleEvtCode>{LifecycleEvtCode::Ok, LifecycleEvtCode::Ok});
}

TEST_CASE("A print host is tested only with an address and a test of its kind", "[PrintHost]")
{
    const auto code = [](const PrintHost* host, const std::string& address) {
        const std::optional<GUI::Ops::Refusal> refusal = GUI::Ops::host_test_refusal(host, address);
        return refusal ? std::string(refusal->code) : std::string();
    };
    // No host of the printer's kind.
    CHECK(code(nullptr, "192.168.1.20") == "no_print_host");

    // The connection settings a host reads, at their defaults: an OctoPrint host with no address.
    const std::unique_ptr<DynamicPrintConfig> config(DynamicPrintConfig::new_from_defaults_keys(
        {"host_type", "print_host", "printhost_apikey", "printhost_cafile", "printhost_ssl_ignore_revoke"}));
    config->set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htOctoPrint));
    const std::unique_ptr<PrintHost> octoprint(PrintHost::get_print_host(config.get()));
    REQUIRE(octoprint);
    CHECK(code(octoprint.get(), "") == "no_print_host");
    CHECK(code(octoprint.get(), "192.168.1.20").empty());

    // A cloud host gets its own address from the connection dialog, so one without is refused too.
    config->set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htSimplyPrint));
    const std::unique_ptr<PrintHost> simplyprint(PrintHost::get_print_host(config.get()));
    REQUIRE(simplyprint);
    CHECK(simplyprint->is_cloud());
    CHECK(code(simplyprint.get(), "") == "no_print_host");

    // A kind of host with no test.
    const TestPrintHost untestable;
    CHECK(code(&untestable, "192.168.1.20") == "host_cannot_be_tested");
}
