#include "catch2/catch_test_macros.hpp"
#include "catch2/generators/catch_generators.hpp"
#include <catch2/catch_all.hpp>

#include <nlohmann/json.hpp>

#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/DeviceCore/DevHMS.h>
#include <slic3r/GUI/DeviceErrorText.hpp>
#include <slic3r/GUI/OPCPErrorCatalog.hpp>
#include <slic3r/Utils/OPCPCommands.hpp>
#include <slic3r/Utils/PayloadLogRedaction.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

nlohmann::json hms_item(std::uint32_t attr, std::uint32_t code, const std::string& message = {})
{
    nlohmann::json item = {{"attr", attr}, {"code", code}};
    if (!message.empty())
        item["message"] = message;
    return item;
}

nlohmann::json catalog_document()
{
    return nlohmann::json::parse(R"json(
        {
            "schema_version": 1,
            "locale": "en",
            "source": {
                "repository": "OPCP",
                "revision": "test-revision",
                "chapter": "opcp/14-error-identifiers.md"
            },
            "dialog": [
                {"key": "80004002", "message": "The printer service does not support the command."}
            ],
            "hms": [
                {"key": "8600000000030001", "message": "Filament ran out."}
            ]
        }
    )json");
}

} // namespace

using namespace Slic3r;

TEST_CASE("An unrecognized nonzero OPCP reply result is a failure", "[OPCPErrors][OPCPCommands]")
{
    CHECK(OPCP::reply_failure(nlohmann::json{{"result", 0}}) == 0);
    CHECK(OPCP::reply_failure(nlohmann::json{{"result", -19}}) == -19);
    CHECK(OPCP::reply_failure(nlohmann::json{{"result", 7}}) < 0);
    CHECK(OPCP::reply_failure(nlohmann::json{{"result", std::uint64_t{4294967296}}}) < 0);
    CHECK_FALSE(OPCP::reply_succeeded(nlohmann::json{{"result", 7}}));
    CHECK_FALSE(OPCP::reply_succeeded(nlohmann::json{{"result", std::uint64_t{4294967296}}}));
    CHECK(OPCP::reply_failure(nlohmann::json::object()) == 0);
    CHECK_FALSE(OPCP::reply_succeeded(nlohmann::json::object()));
}

TEST_CASE("A close-dialog command serializes the unsigned error code as eight hex digits", "[OPCPErrors][OPCPCommands]")
{
    const auto [code, text] = GENERATE(table<std::uint32_t, std::string>({
        {0u, "00000000"},
        {0x0300400Cu, "0300400C"},
        {0x7FFFFFFFu, "7FFFFFFF"},
        {0x80000000u, "80000000"},
        {0xFFFFFFFFu, "FFFFFFFF"},
    }));

    const nlohmann::json message = OPCP::system::close_print_error_dialog(17, code);

    CHECK(message["system"]["command"] == "uiop");
    CHECK(message["system"]["name"] == "print_error");
    CHECK(message["system"]["err"].is_string());
    CHECK(message["system"]["err"] == text);
    CHECK(message["system"]["sequence_id"] == "17");
}

TEST_CASE("A clean-error command keeps the full unsigned error code", "[OPCPErrors][OPCPCommands]")
{
    const auto code = GENERATE(std::uint32_t{0}, std::uint32_t{0x0300400C}, std::uint32_t{0x7FFFFFFF}, std::uint32_t{0x80000000},
                               std::uint32_t{0xFFFFFFFF});

    const nlohmann::json message = OPCP::print::clean_print_error(23, "job-1", code);

    CHECK(message["print"]["command"] == "clean_print_error");
    CHECK(message["print"]["subtask_id"] == "job-1");
    REQUIRE(message["print"]["print_error"].is_number_unsigned());
    CHECK(message["print"]["print_error"].get<std::uint32_t>() == code);
    CHECK(message["print"]["sequence_id"] == "23");
}

TEST_CASE("An HMS item exposes the attribute and code it was parsed from", "[OPCPErrors][DevHMS]")
{
    constexpr std::uint32_t attr = 0x03050A4D; // module 3, module number 5, part 10, reserved 0x4D
    constexpr std::uint32_t code = 0x00021234; // serious, message 0x1234

    const nlohmann::json snapshot = nlohmann::json::array({hms_item(attr, code, "Nozzle temperature is abnormal.")});

    DevHMS hms(nullptr);
    hms.ParseHMSItems(snapshot);

    REQUIRE(hms.GetHMSItems().size() == 1);
    CHECK_FALSE(hms.HasMalformedHMS());
    const DevHMSItem& item = hms.GetHMSItems().front();
    CHECK(item.get_attr() == attr);
    CHECK(item.get_code() == code);
    CHECK(item.get_level() == HMS_SERIOUS);
    CHECK(item.get_message() == "Nozzle temperature is abnormal.");
    CHECK(item.get_raw_error_code() == "03050A4D00021234");
    CHECK(item.get_long_error_code() == "03050A0000021234");
}

TEST_CASE("A nonzero reserved byte stays in the raw code but not the wiki code", "[OPCPErrors][DevHMS]")
{
    const nlohmann::json snapshot = nlohmann::json::array({
        hms_item(0x03050A00, 0x00031234),
        hms_item(0x03050A4D, 0x00031234),
    });

    DevHMS hms(nullptr);
    hms.ParseHMSItems(snapshot);

    REQUIRE(hms.GetHMSItems().size() == 2);
    CHECK(hms.GetHMSItems()[0].get_raw_error_code() == "03050A0000031234");
    CHECK(hms.GetHMSItems()[1].get_raw_error_code() == "03050A4D00031234");
    // The reserved byte is masked out of the wiki lookup key, so both items share it.
    CHECK(hms.GetHMSItems()[0].get_long_error_code() == "03050A0000031234");
    CHECK(hms.GetHMSItems()[1].get_long_error_code() == "03050A0000031234");
}

TEST_CASE("Duplicate HMS entries with different messages are both kept", "[OPCPErrors][DevHMS]")
{
    const nlohmann::json snapshot = nlohmann::json::array({
        hms_item(0x58000000, 0x00010001, "Filament ran out."),
        hms_item(0x58000000, 0x00010001, "Filament is tangled."),
    });

    DevHMS hms(nullptr);
    hms.ParseHMSItems(snapshot);

    REQUIRE(hms.GetHMSItems().size() == 2);
    CHECK_FALSE(hms.HasMalformedHMS());
    CHECK(hms.GetHMSItems()[0].get_message() == "Filament ran out.");
    CHECK(hms.GetHMSItems()[1].get_message() == "Filament is tangled.");
    CHECK(hms.GetHMSItems()[0].get_raw_error_code() == hms.GetHMSItems()[1].get_raw_error_code());
}

TEST_CASE("HMS messages are optional and a non-string message rejects the item", "[OPCPErrors][DevHMS]")
{
    nlohmann::json snapshot = nlohmann::json::array({
        hms_item(0x03050A00, 0x00031234, "Cover is open."),
        hms_item(0x03050B00, 0x00031235),
    });
    nlohmann::json bad_message;
    bad_message["attr"]    = std::uint32_t{0x03050C00};
    bad_message["code"]    = std::uint32_t{0x00031236};
    bad_message["message"] = 7;
    snapshot.push_back(std::move(bad_message));

    DevHMS hms(nullptr);
    hms.ParseHMSItems(snapshot);

    REQUIRE(hms.GetHMSItems().size() == 2);
    CHECK(hms.HasMalformedHMS());
    CHECK(hms.GetHMSItems()[0].get_message() == "Cover is open.");
    CHECK(hms.GetHMSItems()[1].get_attr() == 0x03050B00u);
    CHECK(hms.GetHMSItems()[1].get_message().empty());
}

TEST_CASE("A malformed HMS snapshot leaves the last parsed items unchanged", "[OPCPErrors][DevHMS]")
{
    DevHMS hms(nullptr);
    hms.ParseHMSItems(nlohmann::json::array({hms_item(0x03050A00, 0x00031234, "Cover is open.")}));
    REQUIRE(hms.GetHMSItems().size() == 1);
    CHECK_FALSE(hms.HasMalformedHMS());

    hms.ParseHMSItems(nlohmann::json{{"attr", std::uint32_t{1}}});

    REQUIRE(hms.GetHMSItems().size() == 1);
    CHECK(hms.HasMalformedHMS());
    CHECK(hms.GetHMSItems().front().get_message() == "Cover is open.");
}

TEST_CASE("A later HMS snapshot replaces the earlier list and an empty list clears it", "[OPCPErrors][DevHMS]")
{
    DevHMS hms(nullptr);
    hms.ParseHMSItems(nlohmann::json::array({hms_item(0x03050A00, 0x00031234)}));
    REQUIRE(hms.GetHMSItems().size() == 1);
    CHECK_FALSE(hms.HasMalformedHMS());

    hms.ParseHMSItems(nlohmann::json::array({
        hms_item(0x03050B00, 0x00031235),
        hms_item(0x03050C00, 0x00031236),
    }));
    REQUIRE(hms.GetHMSItems().size() == 2);
    CHECK_FALSE(hms.HasMalformedHMS());
    CHECK(hms.GetHMSItems()[0].get_attr() == 0x03050B00u);

    hms.ParseHMSItems(nlohmann::json::array());
    CHECK(hms.GetHMSItems().empty());
    CHECK_FALSE(hms.HasMalformedHMS());
}

TEST_CASE("A catalogue maps known dialog and HMS keys and leaves unknown keys unresolved", "[OPCPErrors][ErrorCatalog]")
{
    std::string error  = "stale";
    const auto catalog = OPCP::ErrorCatalog::parse(catalog_document(), &error);

    REQUIRE(catalog.has_value());
    CHECK(error.empty());
    CHECK(catalog->locale() == "en");
    CHECK(catalog->source().revision == "test-revision");
    CHECK_FALSE(catalog->empty());

    const auto dialog = catalog->dialog_message(0x80004002);
    REQUIRE(dialog.has_value());
    CHECK(*dialog == "The printer service does not support the command.");

    const auto hms = catalog->hms_message(0x86000000, 0x00030001);
    REQUIRE(hms.has_value());
    CHECK(*hms == "Filament ran out.");

    CHECK_FALSE(catalog->dialog_message(0x80004003).has_value());
    CHECK_FALSE(catalog->hms_message(0x86000000, 0x00030002).has_value());
}

TEST_CASE("An invalid catalogue key is rejected", "[OPCPErrors][ErrorCatalog]")
{
    const auto [section, key] = GENERATE(table<std::string, std::string>({
        {"dialog", "8000400"},
        {"dialog", "8000400a"},
        {"hms", "860000000003001"},
        {"hms", "860000000003000g"},
    }));

    nlohmann::json document     = catalog_document();
    document[section][0]["key"] = key;
    std::string error;

    const auto catalog = OPCP::ErrorCatalog::parse(document, &error);

    CHECK_FALSE(catalog.has_value());
    CHECK_FALSE(error.empty());
}

TEST_CASE("A duplicate catalogue key is rejected", "[OPCPErrors][ErrorCatalog]")
{
    const std::string section = GENERATE(std::string("dialog"), std::string("hms"));

    nlohmann::json document        = catalog_document();
    const nlohmann::json duplicate = document[section][0];
    document[section].push_back(duplicate);
    std::string error;

    const auto catalog = OPCP::ErrorCatalog::parse(document, &error);

    CHECK_FALSE(catalog.has_value());
    CHECK_FALSE(error.empty());
}

TEST_CASE("An unsupported catalogue schema is rejected", "[OPCPErrors][ErrorCatalog]")
{
    const std::vector<nlohmann::json> versions = {0, 2, "1"};

    for (const nlohmann::json& version : versions) {
        nlohmann::json document    = catalog_document();
        document["schema_version"] = version;
        std::string error;

        const auto catalog = OPCP::ErrorCatalog::parse(document, &error);

        CHECK_FALSE(catalog.has_value());
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("A zero dialog key is stored and looked up like any other key", "[OPCPErrors][ErrorCatalog]")
{
    nlohmann::json document = catalog_document();
    const nlohmann::json zero_entry = {{"key", "00000000"}, {"message", "No active print error."}};
    document["dialog"].push_back(zero_entry);
    std::string error;

    const auto catalog = OPCP::ErrorCatalog::parse(document, &error);

    REQUIRE(catalog.has_value());
    CHECK(error.empty());
    const auto zero = catalog->dialog_message(0);
    REQUIRE(zero.has_value());
    CHECK(*zero == "No active print error.");
    // The zero key does not disturb an ordinary key.
    const auto dialog = catalog->dialog_message(0x80004002);
    REQUIRE(dialog.has_value());
    CHECK(*dialog == "The printer service does not support the command.");
}

TEST_CASE("An HMS catalogue key with a nonzero reserved byte is matched exactly", "[OPCPErrors][ErrorCatalog]")
{
    nlohmann::json document   = catalog_document();
    document["hms"][0]["key"] = "8600000100030001";
    std::string error;

    const auto catalog = OPCP::ErrorCatalog::parse(document, &error);

    REQUIRE(catalog.has_value());
    CHECK(error.empty());
    const auto exact = catalog->hms_message(0x86000001, 0x00030001);
    REQUIRE(exact.has_value());
    CHECK(*exact == "Filament ran out.");
    // The full attribute is part of the key: a zero reserved byte is not a wildcard.
    CHECK_FALSE(catalog->hms_message(0x86000000, 0x00030001).has_value());
    CHECK_FALSE(catalog->hms_message(0x86000002, 0x00030001).has_value());
}

TEST_CASE("A catalogue document may omit metadata and both entry sections", "[OPCPErrors][ErrorCatalog]")
{
    nlohmann::json document;
    document["schema_version"] = 1;
    std::string error;

    const auto catalog = OPCP::ErrorCatalog::parse(document, &error);

    REQUIRE(catalog.has_value());
    CHECK(error.empty());
    CHECK(catalog->empty());
    CHECK(catalog->locale().empty());
    CHECK(catalog->source().revision.empty());
}

TEST_CASE("An uncatalogued error keeps its complete code and a command omits printer status detail",
          "[OPCPErrors][DeviceErrorText]")
{
    const std::string full_code = "8000-4002";

    const auto text = GUI::compose_device_error_text(std::nullopt, "The cover is open.",
                                                     GUI::DeviceErrorOrigin::Command, full_code);

    CHECK_FALSE(text.suppressed);
    CHECK(text.message.find(full_code) != std::string::npos);
    // The generic fallback is identifiable as such, not just the bare code.
    CHECK(text.message != full_code);
    CHECK(text.message.find("The cover is open.") == std::string::npos);
}

TEST_CASE("A status error shows its printer detail while a command error keeps only the catalogue message",
          "[OPCPErrors][DeviceErrorText]")
{
    const std::optional<std::string> catalogued = std::string("The cover is open.");

    const auto status = GUI::compose_device_error_text(catalogued, "Close the cover.",
                                                       GUI::DeviceErrorOrigin::Status, "8000-4002");
    CHECK_FALSE(status.suppressed);
    CHECK(status.message == "The cover is open.\nClose the cover.");

    const auto command = GUI::compose_device_error_text(catalogued, "Close the cover.",
                                                        GUI::DeviceErrorOrigin::Command, "8000-4002");
    CHECK_FALSE(command.suppressed);
    CHECK(command.message == "The cover is open.");
}

TEST_CASE("An unrecognised text identity uses the same unknown-error fallback", "[OPCPErrors][DeviceErrorText]")
{
    const std::string identity = R"({"code":"E-42"})";

    const auto text = GUI::compose_device_error_text(std::nullopt, "Door is open.",
                                                     GUI::DeviceErrorOrigin::Status, identity);

    CHECK_FALSE(text.suppressed);
    CHECK(text.message.find(identity) != std::string::npos);
    CHECK(text.message.find("Door is open.") != std::string::npos);
}

TEST_CASE("An empty catalogue message suppresses a text identity too", "[OPCPErrors][DeviceErrorText]")
{
    const auto text = GUI::compose_device_error_text(std::optional<std::string>{std::string{}},
                                                     "", GUI::DeviceErrorOrigin::Status, "E-42");

    CHECK(text.suppressed);
    CHECK(text.message.empty());
}

TEST_CASE("An empty catalogue message suppresses the dialog and its task text", "[OPCPErrors][DeviceErrorText]")
{
    const auto text = GUI::compose_device_error_text(std::optional<std::string>{std::string{}},
                                                     "Close the cover.", GUI::DeviceErrorOrigin::Status, "8000-4002");

    CHECK(text.suppressed);
    CHECK(text.message.empty());
}

TEST_CASE("An OPCP reply reason follows the command failure text as supplemental text", "[OPCPErrors][DeviceErrorText]")
{
    const std::string base = "Unknown error: 8000-4002";

    const std::string text = GUI::append_opcp_reply_reason(base, nlohmann::json{{"reason", "Move out of range"}});

    CHECK(text == base + "\nMove out of range");
}

TEST_CASE("An OPCP reply reason escapes ampersands for the plain notification label", "[OPCPErrors][DeviceErrorText]")
{
    const std::string base   = "Unknown error: 8000-4002";
    const std::string reason = "A&B && C&D <b>bold</b> &amp;";

    const std::string dialog_text = GUI::append_opcp_reply_reason(base, nlohmann::json{{"reason", reason}});
    CHECK(dialog_text == base + "\nA&B && C&D <b>bold</b> &amp;");

    const std::string notification_text = GUI::append_opcp_reply_reason(base, nlohmann::json{{"reason", reason}}, true);
    CHECK(notification_text == base + "\nA&&B &&&& C&&D <b>bold</b> &&amp;");

    const std::string reason_only = GUI::append_opcp_reply_reason("", nlohmann::json{{"reason", reason}}, true);
    CHECK(reason_only == "A&&B &&&& C&&D <b>bold</b> &&amp;");
}

TEST_CASE("An OPCP reply reason is not escaped when the notification uses the HTML branch", "[OPCPErrors][DeviceErrorText]")
{
    const std::string base   = "Unknown error: 8000-4002";
    const std::string reason = "A&B && C&D <tr> E&F";

    const std::string dialog_text = GUI::append_opcp_reply_reason(base, nlohmann::json{{"reason", reason}});
    CHECK(dialog_text == base + "\nA&B && C&D <tr> E&F");

    const std::string notification_text = GUI::append_opcp_reply_reason(base, nlohmann::json{{"reason", reason}}, true);
    CHECK(notification_text == base + "\nA&B && C&D <tr> E&F");
    CHECK(Slic3r::xml_escape(notification_text) == base + "\nA&amp;B &amp;&amp; C&amp;D &lt;tr&gt; E&amp;F");

    // The command text can select the HTML branch too; the reason then stays as is.
    const std::string table_text = GUI::append_opcp_reply_reason("table <tr>", nlohmann::json{{"reason", "A&B"}}, true);
    CHECK(table_text == "table <tr>\nA&B");
}

TEST_CASE("An absent, empty or non-string OPCP reply reason leaves the command text unchanged", "[OPCPErrors][DeviceErrorText]")
{
    const std::string base = "Unknown error: 8000-4002";

    CHECK(GUI::append_opcp_reply_reason(base, nlohmann::json::object()) == base);
    CHECK(GUI::append_opcp_reply_reason(base, nlohmann::json{{"reason", ""}}) == base);
    CHECK(GUI::append_opcp_reply_reason(base, nlohmann::json{{"reason", 7}}) == base);
    CHECK(GUI::append_opcp_reply_reason(base, nlohmann::json{{"reason", nullptr}}) == base);
    CHECK(GUI::append_opcp_reply_reason(base, nlohmann::json::array({"reason"})) == base);
    CHECK(GUI::append_opcp_reply_reason(base, nlohmann::json{{"reason", " \r\n\t\x01 "}}) == base);
}

TEST_CASE("An OPCP reply reason is shown as plain text without control characters", "[OPCPErrors][DeviceErrorText]")
{
    const std::string text = GUI::append_opcp_reply_reason("", nlohmann::json{{"reason", std::string("  line\r\n\ttext\x01  ")}});

    CHECK(text == "line text");
}

TEST_CASE("An OPCP reply reason replaces malformed UTF-8 instead of passing it through", "[OPCPErrors][DeviceErrorText]")
{
    const std::string reason("bad\xfftext", 8);

    const std::string text = GUI::append_opcp_reply_reason("", nlohmann::json{{"reason", reason}});

    CHECK(text == "bad text");
}

TEST_CASE("An OPCP reply reason recovers from malformed UTF-8 at the byte after the lead", "[OPCPErrors][DeviceErrorText]")
{
    const auto reason_text = [](const std::string& reason) { return GUI::append_opcp_reply_reason("", nlohmann::json{{"reason", reason}}); };

    // Malformed continuation: the next byte is handled on its own.
    const std::string malformed_continuation = std::string("a\xE2\x28\xA1", 4) + "b";
    CHECK(reason_text(malformed_continuation) == "a ( b");
    // Truncated three-byte sequence at the end.
    CHECK(reason_text(std::string("a\xE2\x82", 3)) == "a");
    // Overlong three-byte sequence for U+0000.
    const std::string overlong = std::string("a\xE0\x80\xAF", 4) + "b";
    CHECK(reason_text(overlong) == "a b");
}

TEST_CASE("An OPCP reply reason is bounded without splitting a UTF-8 character", "[OPCPErrors][DeviceErrorText]")
{
    const std::size_t limit = GUI::OPCP_REPLY_REASON_MAX_BYTES;

    const std::string long_reason(limit * 2, 'a');
    const std::string bounded = GUI::append_opcp_reply_reason("", nlohmann::json{{"reason", long_reason}});
    CHECK(bounded.size() == limit);

    const std::string one_short = std::string(limit - 1, 'a') + "\xC3\xA9"; // é
    const std::string kept      = GUI::append_opcp_reply_reason("", nlohmann::json{{"reason", one_short}});
    CHECK(kept == std::string(limit - 1, 'a'));

    const std::string two_short = std::string(limit - 2, 'a') + "\xC3\xA9";
    const std::string fitted    = GUI::append_opcp_reply_reason("", nlohmann::json{{"reason", two_short}});
    CHECK(fitted.size() == limit);
    CHECK(fitted == two_short);
}

TEST_CASE("Diagnostic text is redacted wherever it appears in a payload", "[OPCPErrors][PayloadLogRedaction]")
{
    nlohmann::json payload = nlohmann::json::parse(R"json(
        {
            "hms": [{"attr": 50663936, "code": 201268, "message": "nozzle fault"}],
            "print": {"print_error": 2147483648, "message": "door open"},
            "reply": {"reason": "permission denied", "errno": 7},
            "system": {"command": "get_access_code", "sequence_id": "7", "access_code": "secret-code"},
            "auth": {"access_token": "oauth-token", "expires_in": 60},
            "visible": "keep me"
        }
    )json");

    redact_diagnostic_text_in_place(payload);

    CHECK(payload["hms"][0]["message"] == "<redacted>");
    CHECK(payload["print"]["message"] == "<redacted>");
    CHECK(payload["reply"]["reason"] == "<redacted>");
    CHECK(payload["system"]["access_code"] == "<redacted>");
    CHECK(payload["auth"]["access_token"] == "<redacted>");
    CHECK(payload["system"]["command"] == "get_access_code");
    CHECK(payload["system"]["sequence_id"] == "7");
    CHECK(payload["hms"][0]["code"] == 201268);
    CHECK(payload["print"]["print_error"] == 2147483648u);
    CHECK(payload["reply"]["errno"] == 7);
    CHECK(payload["auth"]["expires_in"] == 60);
    CHECK(payload["visible"] == "keep me");
    CHECK(redact_diagnostic_field("printer internal reason") == "<redacted>");
    CHECK(redact_diagnostic_field("").empty());
    CHECK(redact_diagnostic_field_value("message", "nested fault") == "\"<redacted>\"");
    CHECK(redact_diagnostic_field_value("access_code", "secret") == "\"<redacted>\"");
    CHECK(redact_diagnostic_field_value("print", nlohmann::json{{"message", "fault"}, {"code", 7}}) ==
          "{\"code\":7,\"message\":\"<redacted>\"}");
    CHECK(redact_diagnostic_text(nlohmann::json("scalar secret")) == "<redacted>");
}

TEST_CASE("A redacted payload string keeps protocol fields and hides diagnostic text", "[OPCPErrors][PayloadLogRedaction]")
{
    const nlohmann::json payload = nlohmann::json::parse(R"({"dialog":{"code":2147483649,"message":"fault text"},"ok":true})");

    const std::string text = redact_diagnostic_text(payload);

    CHECK(text.find("fault text") == std::string::npos);
    CHECK(text.find("<redacted>") != std::string::npos);
    const nlohmann::json redacted = nlohmann::json::parse(text);
    CHECK(redacted["dialog"]["code"] == 2147483649u);
    CHECK(redacted["ok"] == true);
    CHECK(payload["dialog"]["message"] == "fault text");
}

TEST_CASE("A string payload that is not an object or array is replaced by its size", "[OPCPErrors][PayloadLogRedaction]")
{
    const std::string valid = R"({"print":{"reason":"secret","print_error":4294967295}})";
    const std::string text  = redact_diagnostic_text(valid);

    CHECK(text.find("secret") == std::string::npos);
    CHECK(text.find("<redacted>") != std::string::npos);
    const nlohmann::json redacted = nlohmann::json::parse(text);
    CHECK(redacted["print"]["print_error"].get<std::uint32_t>() == 0xFFFFFFFFu);

    const std::string malformed = R"({"message": )";
    const std::string expected  = "<unparsed payload: " + std::to_string(malformed.size()) + " bytes>";
    CHECK(redact_diagnostic_text(malformed) == expected);

    const std::string scalar = R"("diagnostic text")";
    CHECK(redact_diagnostic_text(scalar) == "<unparsed payload: " + std::to_string(scalar.size()) + " bytes>");
}
