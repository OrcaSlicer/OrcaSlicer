#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <catch2/catch_all.hpp>

#include <ios>
#include <libslic3r/AppConfig.hpp>
#include <slic3r/GUI/DeviceCore/DevConfigUtil.h>
#include <slic3r/GUI/HMS.hpp>
#include <slic3r/GUI/Jobs/JobErrorText.hpp>
#include <slic3r/GUI/OPCPErrorCatalog.hpp>
#include <slic3r/Utils/BBLPrinterAgent.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/MoonrakerPrinterAgent.hpp>
#include <slic3r/Utils/NetworkAgentFactory.hpp>

#include "catch2/catch_test_macros.hpp"
#include "catch2/catch_message.hpp"
#include "catch2/generators/catch_generators.hpp"
#include "plugin_test_utils.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

namespace fs = boost::filesystem;

fs::path utf8_path(const std::string& utf8)
{
#ifdef _WIN32
    return fs::path(boost::nowide::widen(utf8));
#else
    return fs::path(utf8);
#endif
}

std::string path_to_utf8(const fs::path& path)
{
#ifdef _WIN32
    return boost::nowide::narrow(path.wstring());
#else
    return path.string();
#endif
}

std::string read_text(const fs::path& path)
{
    boost::nowide::ifstream file(path_to_utf8(path));
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

void write_text(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream file(path.string(), std::ios::binary);
    REQUIRE(file.good());
    file << text;
    REQUIRE(file.good());
}

nlohmann::json opcp_entry(const std::string& key, const std::string& message)
{
    return {{"key", key}, {"message", message}};
}

nlohmann::json bbl_entry(const std::string& code, const std::string& intro)
{
    return {{"ecode", code}, {"intro", intro}};
}

constexpr const char* ORCA_CATALOGUE_REVISION = "d6873575a4cfcdaad868559f8b3951ed9fa06847";

nlohmann::json opcp_catalogue(const std::string& dialog_message, const std::string& hms_message,
                              const std::string& dialog_key = "80004002",
                              const std::string& hms_key    = "8600000000030001",
                              const std::string& source_revision = {})
{
    nlohmann::json document;
    document["schema_version"] = 1;
    if (!source_revision.empty()) {
        document["source"] = {{"repository", "OPCP"},
                              {"revision", source_revision},
                              {"chapter", "opcp/14-error-identifiers.md"}};
    }
    document["dialog"] = nlohmann::json::array({opcp_entry(dialog_key, dialog_message)});
    document["hms"]    = nlohmann::json::array({opcp_entry(hms_key, hms_message)});
    return document;
}

void write_opcp_folder(const fs::path& root, const std::string& folder, const nlohmann::json& document,
                       const std::string& locale = "en")
{
    write_text(root / "hms" / utf8_path(folder) / utf8_path("opcp_errors_" + locale + ".json"), document.dump());
}

fs::path bundled_orca_catalogue_path()
{
    return fs::path(PROFILES_DIR).parent_path() / "hms" / "orca" / "opcp_errors_en.json";
}

fs::path bundled_orca_cloud_catalogue_path()
{
    return fs::path(PROFILES_DIR).parent_path() / "hms" / "orca" / "cloud_errors_en.json";
}

nlohmann::json bbl_info(const nlohmann::json& dialog_entries, const nlohmann::json& hms_entries,
                        const std::string& lang = "en")
{
    nlohmann::json document;
    document["result"] = 0;
    document["ver"]    = 1;
    document["data"]["device_error"]["ver"] = 1;
    document["data"]["device_error"][lang]  = dialog_entries;
    document["data"]["device_hms"]["ver"]   = 1;
    document["data"]["device_hms"][lang]    = hms_entries;
    return document;
}

nlohmann::json bbl_action_row(const std::string& code, const std::string& image,
                              const std::vector<int>& actions, const std::string& device)
{
    return {{"ecode", code}, {"image", image}, {"actions", actions}, {"device", device}};
}

nlohmann::json bbl_action(const std::string& code, const std::string& image, const std::vector<int>& actions,
                          const std::string& device)
{
    nlohmann::json document;
    document["result"] = 0;
    document["ver"]    = 1;
    document["data"]   = nlohmann::json::array({bbl_action_row(code, image, actions, device)});
    return document;
}

struct ScopedPrinterModelRegistry
{
    using PrinterModelIdentity = DevPrinterConfigUtil::PrinterModelIdentity;

    explicit ScopedPrinterModelRegistry(std::vector<PrinterModelIdentity> models)
    {
        DevPrinterConfigUtil::set_installed_printer_models(std::move(models));
    }
    ~ScopedPrinterModelRegistry()
    {
        DevPrinterConfigUtil::set_installed_printer_models(std::vector<PrinterModelIdentity>{});
    }
};

class ErrorLookupProbeAgent : public MoonrakerPrinterAgent
{
public:
    explicit ErrorLookupProbeAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir)) {}

    void initialize_error_lookup(const std::string& dev_id, const std::string& model_id, const std::string& locale,
                                 bool allow_network) override
    {
        initialize_called = true;
        last_dev_id       = dev_id;
        last_model_id     = model_id;
        last_locale       = locale;
        last_allow_network = allow_network;
    }

    std::optional<PrinterErrorInfo> lookup_error(const PrinterErrorQuery& query) const override
    {
        last_kind = query.kind;
        last_code = query.code;
        last_raw  = query.raw_code;
        return answer;
    }

    bool allows_diagnostic_network(const std::string&) const override { return diagnostic_network; }

    std::optional<PrinterErrorInfo> answer;
    bool                            diagnostic_network = true;
    mutable bool                    initialize_called = false;
    mutable std::string             last_dev_id;
    mutable std::string             last_model_id;
    mutable std::string             last_locale;
    mutable bool                    last_allow_network = false;
    mutable PrinterErrorKind        last_kind          = PrinterErrorKind::dialog;
    mutable std::string             last_code;
    mutable std::string             last_raw;
};

std::shared_ptr<ErrorLookupProbeAgent> register_probe_agent(const std::string& id,
                                                            std::optional<PrinterErrorInfo> answer)
{
    auto agent = std::make_shared<ErrorLookupProbeAgent>("");
    agent->answer = std::move(answer);
    REQUIRE(NetworkAgentFactory::register_printer_agent(
        id, "Error lookup probe",
        [agent](std::shared_ptr<ICloudServiceAgent>, const std::string&) -> std::shared_ptr<IPrinterAgent> {
            return agent;
        }));
    REQUIRE(NetworkAgentFactory::create_printer_agent_by_id(id, nullptr, ""));
    return agent;
}

ErrorLookupContext lookup_context(const std::string& agent_id, const std::string& model_id,
                                  const std::string& dev_id = "0940000000000000",
                                  const std::string& locale = "en", bool advertised = true,
                                  bool allow_network = false)
{
    ErrorLookupContext context;
    context.dev_id               = dev_id;
    context.model_id             = model_id;
    context.printer_agent_id     = agent_id;
    context.locale               = locale;
    context.has_advertised_model = advertised;
    context.allow_network        = allow_network;
    return context;
}

PrinterErrorQuery bbl_query(const std::string& dev_id, PrinterErrorKind kind, const std::string& code,
                            const std::string& locale = "en", bool allow_network = false)
{
    PrinterErrorQuery query;
    query.dev_id        = dev_id;
    query.locale        = locale;
    query.kind          = kind;
    query.code          = code;
    query.raw_code      = code;
    query.allow_network = allow_network;
    return query;
}

} // namespace

TEST_CASE("The device's owning agent message wins over its vendor and Orca", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-agent");
    ScopedDataDir      data("error-lookup-agent");
    const ScopedPrinterModelRegistry registry({{"VendorModel", {"VendorModel"}, "VendorA"}});

    write_opcp_folder(resources.dir, "vendora", opcp_catalogue("vendor dialog", "vendor HMS"));
    write_opcp_folder(resources.dir, "orca", opcp_catalogue("orca dialog", "orca HMS"));

    PrinterErrorInfo answer;
    answer.message = "agent message";
    auto agent = register_probe_agent("orca-test::error-lookup-agent", answer);

    HMSQuery query;
    const auto result = query.lookup_error(lookup_context("orca-test::error-lookup-agent", "VendorModel"),
                                           PrinterErrorKind::dialog, "80004002", "80004002");

    REQUIRE(result.message.has_value());
    CHECK(*result.message == "agent message");
    CHECK(agent->initialize_called);
    CHECK(agent->last_dev_id == "0940000000000000");
    CHECK(agent->last_model_id == "VendorModel");
    CHECK(agent->last_locale == "en");
    CHECK(agent->last_code == "80004002");
}

TEST_CASE("A vendor catalogue is used when the owning agent has no entry", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-vendor");
    ScopedDataDir      data("error-lookup-vendor");
    const ScopedPrinterModelRegistry registry({{"VendorModel", {"VendorModel"}, "VendorA"}});

    write_opcp_folder(resources.dir, "vendora", opcp_catalogue("vendor dialog", "vendor HMS"));
    write_opcp_folder(resources.dir, "orca", opcp_catalogue("orca dialog", "orca HMS"));

    HMSQuery query;
    const auto result = query.lookup_error(lookup_context("", "VendorModel"), PrinterErrorKind::dialog, "80004002",
                                           "80004002");

    REQUIRE(result.message.has_value());
    CHECK(*result.message == "vendor dialog");
}

TEST_CASE("A vendor id containing spaces resolves through its safe folder", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-vendor-space");
    ScopedDataDir      data("error-lookup-vendor-space");
    const ScopedPrinterModelRegistry registry({{"FelixModel", {"FelixModel"}, "FELIX Printers"}});

    write_opcp_folder(resources.dir, "felix printers", opcp_catalogue("felix dialog", "felix HMS"));
    write_opcp_folder(resources.dir, "orca", opcp_catalogue("orca dialog", "orca HMS"));

    HMSQuery query;
    const auto result = query.lookup_error(lookup_context("", "FelixModel"), PrinterErrorKind::dialog, "80004002",
                                           "80004002");

    REQUIRE(result.message.has_value());
    CHECK(*result.message == "felix dialog");
}

TEST_CASE("Orca is the fallback when no agent or vendor catalogue resolves", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-orca");
    ScopedDataDir      data("error-lookup-orca");

    write_opcp_folder(resources.dir, "orca", opcp_catalogue("orca dialog", "orca HMS"));

    HMSQuery query;
    const auto result = query.lookup_error(lookup_context("", "UnknownModel", "printer-1", "en", false),
                                           PrinterErrorKind::dialog, "80004002", "80004002");

    REQUIRE(result.message.has_value());
    CHECK(*result.message == "orca dialog");
}

TEST_CASE("An unknown code has no message and no fallback", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-unknown");
    ScopedDataDir      data("error-lookup-unknown");

    write_opcp_folder(resources.dir, "orca", opcp_catalogue("orca dialog", "orca HMS"));

    HMSQuery query;
    const auto result = query.lookup_error(lookup_context("", "", "printer-1", "en", false), PrinterErrorKind::dialog,
                                           "80004009", "80004009");

    CHECK_FALSE(result.message.has_value());
}

TEST_CASE("A found but empty agent message does not fall back", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-empty");
    ScopedDataDir      data("error-lookup-empty");
    const ScopedPrinterModelRegistry registry({{"VendorModel", {"VendorModel"}, "VendorA"}});

    write_opcp_folder(resources.dir, "vendora", opcp_catalogue("vendor dialog", "vendor HMS"));
    write_opcp_folder(resources.dir, "orca", opcp_catalogue("orca dialog", "orca HMS"));

    PrinterErrorInfo answer;
    answer.message = std::string();
    register_probe_agent("orca-test::error-lookup-empty", answer);

    HMSQuery query;
    const auto result = query.lookup_error(lookup_context("orca-test::error-lookup-empty", "VendorModel"),
                                           PrinterErrorKind::dialog, "80004002", "80004002");

    REQUIRE(result.message.has_value());
    CHECK(result.message->empty());
}

TEST_CASE("Remote agent images and wiki links are hidden when networking is forbidden", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-remote");
    ScopedDataDir      data("error-lookup-remote");

    PrinterErrorInfo answer;
    answer.message  = "agent message";
    answer.image    = "HTTPS://example.invalid/image.png";
    answer.wiki_url = "HTTPS://example.invalid/help";
    auto agent = register_probe_agent("orca-test::error-lookup-remote", answer);

    HMSQuery query;
    const auto denied =
        query.lookup_error(lookup_context("orca-test::error-lookup-remote", "", "printer-1", "en", false, false),
                           PrinterErrorKind::hms, "8600000000030001", "8600000000030001");
    REQUIRE(denied.message.has_value());
    CHECK_FALSE(denied.image.has_value());
    CHECK_FALSE(denied.wiki_url.has_value());

    const auto allowed =
        query.lookup_error(lookup_context("orca-test::error-lookup-remote", "", "printer-1", "en", false, true),
                           PrinterErrorKind::hms, "8600000000030001", "8600000000030001");
    REQUIRE(allowed.message.has_value());
    REQUIRE(allowed.image.has_value());
    CHECK(*allowed.image == "HTTPS://example.invalid/image.png");
    REQUIRE(allowed.wiki_url.has_value());
    CHECK(*allowed.wiki_url == "HTTPS://example.invalid/help");

    // Non-HTTP schemes and UNC paths are never exposed as images.
    agent->answer->image = "ftp://example.invalid/image.png";
    const auto ftp =
        query.lookup_error(lookup_context("orca-test::error-lookup-remote", "", "printer-1", "en", false, true),
                           PrinterErrorKind::hms, "8600000000030001", "8600000000030001");
    CHECK_FALSE(ftp.image.has_value());

    agent->answer->image = "\\\\server\\share\\image.png";
    const auto unc =
        query.lookup_error(lookup_context("orca-test::error-lookup-remote", "", "printer-1", "en", false, true),
                           PrinterErrorKind::hms, "8600000000030001", "8600000000030001");
    CHECK_FALSE(unc.image.has_value());
}

TEST_CASE("URI and UNC classification keeps ordinary local paths local", "[ErrorLookup]")
{
    CHECK(is_http_url("HTTP://example.invalid/image.png"));
    CHECK(is_http_url("HtTpS://example.invalid/image.png"));
    CHECK_FALSE(is_http_url("/home/httpuser/image.png"));

    CHECK(is_remote_or_network_path("//server/share/image.png"));
    CHECK(is_remote_or_network_path("\\\\server\\share\\image.png"));
    CHECK(is_remote_or_network_path("\\\\?\\UNC\\server\\share\\image.png"));
    CHECK(is_remote_or_network_path("file:///tmp/image.png"));
    // Mixed leading separators are network paths too.
    CHECK(is_remote_or_network_path("/\\server\\share\\image.png"));
    CHECK(is_remote_or_network_path("\\/server/share/image.png"));

    CHECK_FALSE(is_remote_or_network_path("/home/httpuser/image.png"));
    CHECK_FALSE(is_remote_or_network_path("/absolute/image.png"));
    CHECK_FALSE(is_remote_or_network_path("C:\\images\\image.png"));
    CHECK_FALSE(is_remote_or_network_path("images/image.png"));

    HMSQuery query;
    const auto context = lookup_context("", "", "printer-1", "en", false);
    CHECK_FALSE(query.resolve_local_image_path(context, "HTTP://example.invalid/image.png").has_value());
    CHECK_FALSE(query.resolve_local_image_path(context, "\\\\server\\share\\image.png").has_value());
    CHECK_FALSE(query.resolve_local_image_path(context, "/\\server\\share\\image.png").has_value());
    CHECK_FALSE(query.resolve_local_image_path(context, "\\/server/share/image.png").has_value());
    CHECK_FALSE(query.resolve_local_image_path(context, "/home/httpuser/image.png").has_value());
}

TEST_CASE("HMS and dialog codes are looked up separately and HMS keeps the exact raw key", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-keys");
    ScopedDataDir      data("error-lookup-keys");

    nlohmann::json catalogue = opcp_catalogue("dialog text", "HMS exact", "80004002", "8600000100030001");
    write_opcp_folder(resources.dir, "orca", catalogue);

    HMSQuery query;
    const auto dialog = query.lookup_error(lookup_context("", "", "printer-1", "en", false), PrinterErrorKind::dialog,
                                           "80004002", "80004002");
    const auto hms = query.lookup_error(lookup_context("", "", "printer-1", "en", false), PrinterErrorKind::hms,
                                        "8600000100030001", "8600000100030001");
    const auto wrong_raw = query.lookup_error(lookup_context("", "", "printer-1", "en", false), PrinterErrorKind::hms,
                                              "8600000100030001", "8600000000030001");

    REQUIRE(dialog.message.has_value());
    CHECK(*dialog.message == "dialog text");
    REQUIRE(hms.message.has_value());
    CHECK(*hms.message == "HMS exact");
    CHECK_FALSE(wrong_raw.message.has_value());
}

TEST_CASE("An Orca catalogue falls back to dialog templates and expands box placeholders", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-dialog-template");
    ScopedDataDir      data("error-lookup-dialog-template");

    nlohmann::json catalogue;
    catalogue["schema_version"] = 1;
    catalogue["dialog"] = nlohmann::json::array({
        opcp_entry("07008011", "{box} has run out of filament."),
        opcp_entry("07018011", "Exact box 1 message."),
        opcp_entry("0700D001", "Plain chamber notice."),
    });
    write_opcp_folder(resources.dir, "orca", catalogue);

    HMSQuery query;
    const auto context = lookup_context(ORCA_PRINTER_AGENT_ID, "", "printer-1", "en", false);

    // The exact key wins over a template that also fits the code.
    const auto exact = query.lookup_error(context, PrinterErrorKind::dialog, "07018011", "07018011");
    REQUIRE(exact.message.has_value());
    CHECK(*exact.message == "Exact box 1 message.");

    const auto masked = query.lookup_error(context, PrinterErrorKind::dialog, "07028011", "07028011");
    REQUIRE(masked.message.has_value());
    CHECK(*masked.message == "Box 2 has run out of filament.");

    // Identity zero still expands its placeholder; it never surfaces literally.
    const auto zero = query.lookup_error(context, PrinterErrorKind::dialog, "07008011", "07008011");
    REQUIRE(zero.message.has_value());
    CHECK(*zero.message == "Box 0 has run out of filament.");
    CHECK(zero.message->find("{box}") == std::string::npos);

    // A masked candidate without {box} is not treated as a box template.
    const auto plain = query.lookup_error(context, PrinterErrorKind::dialog, "0701D001", "0701D001");
    CHECK_FALSE(plain.message.has_value());

    // Spool holders use the Device tab's Ext names.
    const auto holder = query.lookup_error(context, PrinterErrorKind::dialog, "07FF8011", "07FF8011");
    REQUIRE(holder.message.has_value());
    CHECK(*holder.message == "Ext has run out of filament.");
    const auto tool_holder = query.lookup_error(context, PrinterErrorKind::dialog, "07FE8011", "07FE8011");
    REQUIRE(tool_holder.message.has_value());
    CHECK(*tool_holder.message == "Ext T1 has run out of filament.");

    // Valid mixed-case hexadecimal keys still parse as before.
    const auto lowercase = query.lookup_error(context, PrinterErrorKind::dialog, "0700d001", "0700d001");
    REQUIRE(lowercase.message.has_value());
    CHECK(*lowercase.message == "Plain chamber notice.");

    // A raw identity with trailing junk must not truncate to a valid key.
    const auto raw_junk = query.lookup_error(context, PrinterErrorKind::dialog, "7008011X", "7008011X");
    CHECK_FALSE(raw_junk.message.has_value());
}

TEST_CASE("An Orca catalogue expands HMS templates only from the bytes their placeholders name", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-hms-template");
    ScopedDataDir      data("error-lookup-hms-template");

    nlohmann::json catalogue;
    catalogue["schema_version"] = 1;
    catalogue["hms"] = nlohmann::json::array({
        opcp_entry("0700200000020001", "{box} slot {slot} has run out of filament."),
        opcp_entry("0700200500020002", "{box} is warm."),
        opcp_entry("0700200000020003", "{box} only."),
        opcp_entry("0701200000020004", "slot {slot} only."),
        opcp_entry("0700200000020005", "slot {slot} from box template."),
        opcp_entry("0701200500020006", "Exact HMS 6."),
        opcp_entry("0700200000020006", "{box} slot {slot} template 6."),
    });
    write_opcp_folder(resources.dir, "orca", catalogue);

    HMSQuery query;
    const auto context = lookup_context(ORCA_PRINTER_AGENT_ID, "", "printer-1", "en", false);

    const auto both = query.lookup_error(context, PrinterErrorKind::hms, "0701200500020001", "0701200500020001");
    REQUIRE(both.message.has_value());
    CHECK(*both.message == "Box 1 slot 6 has run out of filament.");

    // Identity zero still expands both placeholders.
    const auto zero = query.lookup_error(context, PrinterErrorKind::hms, "0700200000020001", "0700200000020001");
    REQUIRE(zero.message.has_value());
    CHECK(*zero.message == "Box 0 slot 1 has run out of filament.");
    CHECK(zero.message->find("{box}") == std::string::npos);
    CHECK(zero.message->find("{slot}") == std::string::npos);

    // The unit byte may be masked when the entry names {box}; the slot byte stays.
    const auto unit_only = query.lookup_error(context, PrinterErrorKind::hms, "0701200500020002", "0701200500020002");
    REQUIRE(unit_only.message.has_value());
    CHECK(*unit_only.message == "Box 1 is warm.");

    // Masking the slot byte for an entry that does not name {slot} is not allowed.
    const auto slot_not_named = query.lookup_error(context, PrinterErrorKind::hms, "0701200500020003", "0701200500020003");
    CHECK_FALSE(slot_not_named.message.has_value());

    // The slot byte may be masked when the entry names {slot}.
    const auto slot_only = query.lookup_error(context, PrinterErrorKind::hms, "0701200500020004", "0701200500020004");
    REQUIRE(slot_only.message.has_value());
    CHECK(*slot_only.message == "slot 6 only.");

    // Masking the unit byte for an entry that does not name {box} is not allowed.
    const auto unit_not_named = query.lookup_error(context, PrinterErrorKind::hms, "0701200500020005", "0701200500020005");
    CHECK_FALSE(unit_not_named.message.has_value());

    // Exact key wins over the template.
    const auto exact = query.lookup_error(context, PrinterErrorKind::hms, "0701200500020006", "0701200500020006");
    REQUIRE(exact.message.has_value());
    CHECK(*exact.message == "Exact HMS 6.");

    // A raw 16-digit identity with a non-hex character does not resolve as a valid key.
    const auto raw_junk = query.lookup_error(context, PrinterErrorKind::hms, "07002000+0020001", "07002000+0020001");
    CHECK_FALSE(raw_junk.message.has_value());
}

TEST_CASE("Vendor catalogues stay exact and precede Orca templates", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-vendor-template");
    ScopedDataDir      data("error-lookup-vendor-template");
    const ScopedPrinterModelRegistry registry({{"VendorModel", {"VendorModel"}, "VendorA"}});

    nlohmann::json vendor;
    vendor["schema_version"] = 1;
    vendor["dialog"] = nlohmann::json::array({
        opcp_entry("07018011", "Vendor exact box 1."),
        opcp_entry("07008011", "{box} vendor template."),
    });
    write_opcp_folder(resources.dir, "vendora", vendor);

    nlohmann::json orca;
    orca["schema_version"] = 1;
    orca["dialog"] = nlohmann::json::array({opcp_entry("07008011", "{box} orca template.")});
    write_opcp_folder(resources.dir, "orca", orca);

    HMSQuery query;
    const auto context = lookup_context(ORCA_PRINTER_AGENT_ID, "VendorModel", "printer-1", "en", true);

    const auto exact = query.lookup_error(context, PrinterErrorKind::dialog, "07018011", "07018011");
    REQUIRE(exact.message.has_value());
    CHECK(*exact.message == "Vendor exact box 1.");

    // The vendor entry is not masked; the Orca fallback answers with its template.
    const auto fallback = query.lookup_error(context, PrinterErrorKind::dialog, "07028011", "07028011");
    REQUIRE(fallback.message.has_value());
    CHECK(*fallback.message == "Box 2 orca template.");
}

TEST_CASE("Only the OPCP agent interprets OPCP identity templates in the Orca fallback", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-opcp-agent-template");
    ScopedDataDir      data("error-lookup-opcp-agent-template");

    nlohmann::json catalogue;
    catalogue["schema_version"] = 1;
    catalogue["hms"] = nlohmann::json::array({
        opcp_entry("0700200000020001", "{box} slot {slot} has run out of filament."),
        opcp_entry("0701200500020002", "Exact reserved-byte message."),
    });
    write_opcp_folder(resources.dir, "orca", catalogue);

    HMSQuery query;
    // Bambu attr 0x07012005 has the slot in part 0x20 and a reserved low byte;
    // only OPCP reads the low byte as slot_id.
    const auto bbl_context = lookup_context(BBL_PRINTER_AGENT_ID, "", "printer-1", "en", false);
    const auto opcp_context = lookup_context(ORCA_PRINTER_AGENT_ID, "", "printer-1", "en", false);

    const auto bbl_template =
        query.lookup_error(bbl_context, PrinterErrorKind::hms, "0701200000020001", "0701200500020001");
    CHECK_FALSE(bbl_template.message.has_value());

    const auto opcp_template =
        query.lookup_error(opcp_context, PrinterErrorKind::hms, "0701200500020001", "0701200500020001");
    REQUIRE(opcp_template.message.has_value());
    CHECK(*opcp_template.message == "Box 1 slot 6 has run out of filament.");

    // Exact fallback still works for the Bambu agent, without OPCP placeholder expansion.
    const auto bbl_exact =
        query.lookup_error(bbl_context, PrinterErrorKind::hms, "0701200500020002", "0701200500020002");
    REQUIRE(bbl_exact.message.has_value());
    CHECK(*bbl_exact.message == "Exact reserved-byte message.");
}

TEST_CASE("The Orca fallback follows the requested locale", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-locale");
    ScopedDataDir      data("error-lookup-locale");

    write_opcp_folder(resources.dir, "orca", opcp_catalogue("en dialog", "en HMS"), "en");
    write_opcp_folder(resources.dir, "orca", opcp_catalogue("de dialog", "de HMS"), "de");

    HMSQuery query;
    const auto en = query.lookup_error(lookup_context("", "", "printer-1", "en", false), PrinterErrorKind::dialog,
                                       "80004002", "80004002");
    const auto de = query.lookup_error(lookup_context("", "", "printer-1", "de", false), PrinterErrorKind::dialog,
                                       "80004002", "80004002");

    REQUIRE(en.message.has_value());
    CHECK(*en.message == "en dialog");
    REQUIRE(de.message.has_value());
    CHECK(*de.message == "de dialog");
}

TEST_CASE("Requested locale reaches bundled resources before a writable English cache", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-locale-precedence");
    ScopedDataDir      data("error-lookup-locale-precedence");

    // A cached writable English catalogue must not mask a bundled German translation.
    write_opcp_folder(data.dir, "orca",
                      opcp_catalogue("cached English", "cached English HMS", "80004002", "8600000000030001",
                                     ORCA_CATALOGUE_REVISION),
                      "en");
    write_opcp_folder(resources.dir, "orca", opcp_catalogue("bundled German", "bundled German HMS"), "de");

    HMSQuery query;
    const auto de = query.lookup_error(lookup_context("", "", "printer-1", "de", false), PrinterErrorKind::dialog,
                                       "80004002", "80004002");

    REQUIRE(de.message.has_value());
    CHECK(*de.message == "bundled German");
}

TEST_CASE("Writable data wins over bundled resources for the same locale", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-locale-writable");
    ScopedDataDir      data("error-lookup-locale-writable");

    write_opcp_folder(data.dir, "orca",
                      opcp_catalogue("writable German", "writable German HMS", "80004002", "8600000000030001",
                                     ORCA_CATALOGUE_REVISION),
                      "de");
    write_opcp_folder(resources.dir, "orca", opcp_catalogue("bundled German", "bundled German HMS"), "de");

    HMSQuery query;
    const auto de = query.lookup_error(lookup_context("", "", "printer-1", "de", false), PrinterErrorKind::dialog,
                                       "80004002", "80004002");

    REQUIRE(de.message.has_value());
    CHECK(*de.message == "writable German");
}

TEST_CASE("A stale or unversioned writable Orca cache falls through to bundled without deletion", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-orca-cache");
    ScopedDataDir      data("error-lookup-orca-cache");

    write_opcp_folder(resources.dir, "orca", opcp_catalogue("bundled dialog", "bundled HMS"));
    const fs::path cached = data.dir / "hms" / "orca" / "opcp_errors_en.json";

    SECTION("an incompatible source revision") {
        write_opcp_folder(data.dir, "orca",
                          opcp_catalogue("stale dialog", "stale HMS", "80004002", "8600000000030001", "old-revision"));
        const std::string before = read_text(cached);

        HMSQuery query;
        const auto result = query.lookup_error(lookup_context("", "", "printer-1", "en", false), PrinterErrorKind::dialog,
                                               "80004002", "80004002");

        REQUIRE(result.message.has_value());
        CHECK(*result.message == "bundled dialog");
        REQUIRE(fs::exists(cached));
        CHECK(read_text(cached) == before);
    }

    SECTION("a missing source revision") {
        write_opcp_folder(data.dir, "orca", opcp_catalogue("unversioned dialog", "unversioned HMS"));
        const std::string before = read_text(cached);

        HMSQuery query;
        const auto result = query.lookup_error(lookup_context("", "", "printer-1", "en", false), PrinterErrorKind::dialog,
                                               "80004002", "80004002");

        REQUIRE(result.message.has_value());
        CHECK(*result.message == "bundled dialog");
        REQUIRE(fs::exists(cached));
        CHECK(read_text(cached) == before);
    }
}

TEST_CASE("A writable vendor catalogue does not need the Orca source revision", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-vendor-cache");
    ScopedDataDir      data("error-lookup-vendor-cache");
    const ScopedPrinterModelRegistry registry({{"VendorModel", {"VendorModel"}, "VendorA"}});

    write_opcp_folder(resources.dir, "vendora", opcp_catalogue("bundled vendor dialog", "bundled vendor HMS"));
    write_opcp_folder(data.dir, "vendora", opcp_catalogue("writable vendor dialog", "writable vendor HMS"));

    HMSQuery query;
    const auto result = query.lookup_error(lookup_context("", "VendorModel"), PrinterErrorKind::dialog, "80004002",
                                           "80004002");

    REQUIRE(result.message.has_value());
    CHECK(*result.message == "writable vendor dialog");
}

TEST_CASE("Local images resolve only in the designated vendor and writable before bundled", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-images");
    ScopedDataDir      data("error-lookup-images");
    const ScopedPrinterModelRegistry registry({
        {"VendorAModel", {"VendorAModel"}, "VendorA"},
        {"VendorBModel", {"VendorBModel"}, "VendorB"},
    });

    write_text(data.dir / "hms" / "vendora" / "local_image" / "shared.png", "A writable");
    write_text(resources.dir / "hms" / "vendorb" / "local_image" / "shared.png", "B bundled");
    write_text(resources.dir / "hms" / "vendora" / "local_image" / "shared.png", "A bundled");

    HMSQuery query;
    const auto vendor_a = query.resolve_local_image_path(lookup_context("", "VendorAModel"), "shared.png");
    const auto vendor_b = query.resolve_local_image_path(lookup_context("", "VendorBModel"), "shared.png");
    const auto plain    = query.resolve_local_image_path(lookup_context("", "", "printer-1", "en", false), "shared.png");

    REQUIRE(vendor_a.has_value());
    CHECK(vendor_a->rfind(path_to_utf8(data.dir), 0) == 0);
    CHECK(vendor_a->find("vendora") != std::string::npos);
    REQUIRE(vendor_b.has_value());
    CHECK(vendor_b->rfind(path_to_utf8(resources.dir), 0) == 0);
    CHECK(vendor_b->find("vendorb") != std::string::npos);
    // Neither vendor's image is reachable without that vendor in the context.
    CHECK_FALSE(plain.has_value());
}

TEST_CASE("A relative existing image path is not loaded outside vendor folders", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-relative-image");
    ScopedDataDir      data("error-lookup-relative-image");

    const fs::path existing = data.dir / "outside" / "relative-only.png";
    write_text(existing, "outside vendor");
    boost::system::error_code ec;
    const fs::path            relative = fs::relative(existing, fs::current_path(), ec);
    if (ec || relative.is_absolute())
        SKIP("Cannot build a relative path to the temporary directory on this filesystem");

    HMSQuery query;
    const auto context = lookup_context("", "", "printer-1", "en", false);

    // The relative path exists, but it must not bypass vendor isolation.
    CHECK_FALSE(query.resolve_local_image_path(context, path_to_utf8(relative)).has_value());
    // The same file is accepted through the explicit absolute agent path.
    const auto absolute = query.resolve_local_image_path(context, path_to_utf8(existing));
    REQUIRE(absolute.has_value());
    CHECK(*absolute == path_to_utf8(existing));
}

TEST_CASE("An advertised Orca vendor and the generic fallback both find bundled Orca images", "[ErrorLookup]")
{
    ScopedResourcesDir resources("error-lookup-orca-image");
    ScopedDataDir      data("error-lookup-orca-image");
    const ScopedPrinterModelRegistry registry({{"OrcaModel", {"OrcaModel"}, "Orca"}});

    write_text(resources.dir / "hms" / "orca" / "local_image" / "orca-image.png", "image");

    HMSQuery query;
    const auto selected = query.resolve_local_image_path(lookup_context("", "OrcaModel"), "orca-image.png");
    const auto fallback =
        query.resolve_local_image_path(lookup_context("", "", "printer-1", "en", false), "orca-image.png");

    REQUIRE(selected.has_value());
    REQUIRE(fallback.has_value());
    CHECK(selected->rfind(path_to_utf8(resources.dir), 0) == 0);
    CHECK(fallback->rfind(path_to_utf8(resources.dir), 0) == 0);
    CHECK(selected->find("orca") != std::string::npos);
    CHECK(fallback->find("orca") != std::string::npos);
}

TEST_CASE("Vendor ids map to safe lowercase folder components", "[ErrorLookup]")
{
    CHECK(HMSQuery::vendor_folder_name("BBL") == "bbl");
    CHECK(HMSQuery::vendor_folder_name("bbl") == "bbl");
    CHECK(HMSQuery::vendor_folder_name("Qidi") == "qidi");
    CHECK(HMSQuery::vendor_folder_name("FELIX Printers") == "felix printers");
    CHECK(HMSQuery::vendor_folder_name("Co Print") == "co print");
    CHECK(HMSQuery::vendor_folder_name("Wanhao France") == "wanhao france");
    CHECK(HMSQuery::vendor_folder_name("Vendor_A-1") == "vendor_a-1");

    for (const char* invalid : {"", ".", "..", "../evil", "/tmp", "Vendor/Name", "Vendor\\Name", "Vendor:Name",
                                "CON", "con.txt", " name", "name ", "name.", "bad\nname"}) {
        CAPTURE(invalid);
        CHECK(HMSQuery::vendor_folder_name(invalid).empty());
    }
}

TEST_CASE("Default agent error hooks are a no-op and not found", "[ErrorLookup]")
{
    MoonrakerPrinterAgent agent("");
    CHECK_NOTHROW(agent.initialize_error_lookup("dev", "model", "en", false));
    CHECK_FALSE(agent.lookup_error(PrinterErrorQuery{}).has_value());
    CHECK(agent.allows_diagnostic_network("dev"));
}

TEST_CASE("Diagnostic network policy follows stealth mode before the owning agent", "[ErrorLookup]")
{
    AppConfig config;
    config.set("firstguide", "finish", true);

    ErrorLookupProbeAgent allowing("");
    ErrorLookupProbeAgent denying("");
    denying.diagnostic_network = false;

    // The global stop wins even for an agent that would allow its sources.
    config.set_bool("stealth_mode", true);
    CHECK_FALSE(HMSQuery::diagnostic_network_allowed(config, &allowing, "printer-1"));

    config.set_bool("stealth_mode", false);
    CHECK(HMSQuery::diagnostic_network_allowed(config, &allowing, "printer-1"));
    // An agent may narrow the policy.
    CHECK_FALSE(HMSQuery::diagnostic_network_allowed(config, &denying, "printer-1"));
    // A device with no cached owning agent has no one to vouch for remote sources.
    CHECK_FALSE(HMSQuery::diagnostic_network_allowed(config, nullptr, "printer-1"));
}

TEST_CASE("Bambu diagnostic network follows the network plug-in preference", "[ErrorLookup][BBL]")
{
    AppConfig config;
    CHECK_FALSE(BBLPrinterAgent::network_plugin_enabled(nullptr));
    CHECK_FALSE(BBLPrinterAgent::network_plugin_enabled(&config));

    config.set_bool("installed_networking", true);
    CHECK(BBLPrinterAgent::network_plugin_enabled(&config));

    config.set_bool("installed_networking", false);
    CHECK_FALSE(BBLPrinterAgent::network_plugin_enabled(&config));
}

TEST_CASE("Bambu reads a legacy writable HMS cache before bundled and copies it forward", "[ErrorLookup][BBL]")
{
    ScopedResourcesDir resources("error-lookup-bbl");
    ScopedDataDir      data("error-lookup-bbl");

    write_text(resources.dir / "hms" / "bbl" / "hms_en_094.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "bundled dialog")}),
                        nlohmann::json::array({bbl_entry("8600000000030001", "bundled HMS")}))
                   .dump());
    write_text(data.dir / "hms" / "hms_en_094.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "legacy dialog")}),
                        nlohmann::json::array({bbl_entry("8600000000030001", "legacy HMS")}))
                   .dump());

    BBLPrinterAgent agent;
    agent.initialize_error_lookup("0940000000000000", "", "en", false);

    const auto legacy = agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004002"));
    REQUIRE(legacy.has_value());
    REQUIRE(legacy->message.has_value());
    CHECK(*legacy->message == "legacy dialog");
    CHECK(fs::exists(data.dir / "hms" / "bbl" / "hms_en_094.json"));

    write_text(data.dir / "hms" / "bbl" / "hms_en_094.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "new dialog")}),
                        nlohmann::json::array({bbl_entry("8600000000030001", "new HMS")}))
                   .dump());

    BBLPrinterAgent reloaded;
    reloaded.initialize_error_lookup("0940000000000000", "", "en", false);
    const auto current = reloaded.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004002"));
    REQUIRE(current.has_value());
    REQUIRE(current->message.has_value());
    CHECK(*current->message == "new dialog");
}

TEST_CASE("Bambu keeps a found empty intro and reports an absent code as not found", "[ErrorLookup][BBL]")
{
    ScopedResourcesDir resources("error-lookup-bbl-empty");
    ScopedDataDir      data("error-lookup-bbl-empty");

    write_text(resources.dir / "hms" / "bbl" / "hms_en_094.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "")}), nlohmann::json::array()).dump());

    BBLPrinterAgent agent;
    agent.initialize_error_lookup("0940000000000000", "", "en", false);

    const auto empty = agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004002"));
    REQUIRE(empty.has_value());
    REQUIRE(empty->message.has_value());
    CHECK(empty->message->empty());
    CHECK(empty->internal);
    CHECK_FALSE(agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004009")).has_value());
}

TEST_CASE("Bambu separates HMS and dialog codes per device and locale", "[ErrorLookup][BBL]")
{
    ScopedResourcesDir resources("error-lookup-bbl-codes");
    ScopedDataDir      data("error-lookup-bbl-codes");

    write_text(resources.dir / "hms" / "bbl" / "hms_en_094.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "en dialog 094")}),
                        nlohmann::json::array({bbl_entry("8600000000030001", "en HMS 094")}))
                   .dump());
    write_text(resources.dir / "hms" / "bbl" / "hms_de_239.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "de dialog 239")}),
                        nlohmann::json::array({bbl_entry("8600000000030001", "de HMS 239")}), "de")
                   .dump());

    BBLPrinterAgent agent;
    agent.initialize_error_lookup("0940000000000000", "", "en", false);
    agent.initialize_error_lookup("2390000000000000", "", "de", false);

    const auto en_dialog = agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004002"));
    const auto en_hms    = agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::hms, "8600000000030001"));
    const auto de_dialog = agent.lookup_error(bbl_query("2390000000000000", PrinterErrorKind::dialog, "80004002", "de"));
    const auto de_hms    = agent.lookup_error(bbl_query("2390000000000000", PrinterErrorKind::hms, "8600000000030001", "de"));

    REQUIRE(en_dialog.has_value());
    REQUIRE(en_dialog->message.has_value());
    CHECK(*en_dialog->message == "en dialog 094");
    REQUIRE(en_hms.has_value());
    REQUIRE(en_hms->message.has_value());
    CHECK(*en_hms->message == "en HMS 094");
    REQUIRE(de_dialog.has_value());
    REQUIRE(de_dialog->message.has_value());
    CHECK(*de_dialog->message == "de dialog 239");
    REQUIRE(de_hms.has_value());
    REQUIRE(de_hms->message.has_value());
    CHECK(*de_hms->message == "de HMS 239");
}

TEST_CASE("Bambu remote action images and wiki links follow networking policy", "[ErrorLookup][BBL]")
{
    ScopedResourcesDir resources("error-lookup-bbl-remote");
    ScopedDataDir      data("error-lookup-bbl-remote");

    write_text(resources.dir / "hms" / "bbl" / "hms_en_094.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "dialog")}),
                        nlohmann::json::array({bbl_entry("8600000000030001", "hms")}))
                   .dump());
    write_text(resources.dir / "hms" / "bbl" / "hms_action_094.json",
               bbl_action("80004002", "HTTPS://example.invalid/image.png", {5}, "094").dump());

    BBLPrinterAgent agent;
    agent.initialize_error_lookup("0940000000000000", "", "en", false);

    const auto denied_hms =
        agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::hms, "8600000000030001", "en", false));
    REQUIRE(denied_hms.has_value());
    REQUIRE(denied_hms->message.has_value());
    CHECK_FALSE(denied_hms->wiki_url.has_value());

    const auto denied_dialog =
        agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004002", "en", false));
    REQUIRE(denied_dialog.has_value());
    CHECK_FALSE(denied_dialog->image.has_value());

    const auto allowed_hms =
        agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::hms, "8600000000030001", "en", true));
    REQUIRE(allowed_hms.has_value());
    REQUIRE(allowed_hms->wiki_url.has_value());
    CHECK(allowed_hms->wiki_url->find("https://") == 0);

    const auto allowed_dialog =
        agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004002", "en", true));
    REQUIRE(allowed_dialog.has_value());
    REQUIRE(allowed_dialog->image.has_value());
    CHECK(*allowed_dialog->image == "HTTPS://example.invalid/image.png");
}

TEST_CASE("A corrupt writable Bambu cache falls through to flat and bundled data", "[ErrorLookup][BBL]")
{
    ScopedResourcesDir resources("error-lookup-bbl-corrupt");
    ScopedDataDir      data("error-lookup-bbl-corrupt");

    const fs::path corrupt_info = data.dir / "hms" / "bbl" / "hms_en_094.json";
    const fs::path corrupt_action = data.dir / "hms" / "bbl" / "hms_action_094.json";
    write_text(corrupt_info, "{ truncated");
    write_text(corrupt_action, "{ truncated");

    // Valid flat legacy message and valid bundled action rows are still reachable.
    write_text(data.dir / "hms" / "hms_en_094.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "flat dialog")}),
                        nlohmann::json::array({bbl_entry("8600000000030001", "flat HMS")}))
                   .dump());
    write_text(resources.dir / "hms" / "bbl" / "hms_action_094.json",
               bbl_action("80004002", "", {5, 11}, "094").dump());

    BBLPrinterAgent agent;
    agent.initialize_error_lookup("0940000000000000", "", "en", false);

    const auto dialog = agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004002"));
    const auto hms = agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::hms, "8600000000030001"));

    REQUIRE(dialog.has_value());
    REQUIRE(dialog->message.has_value());
    CHECK(*dialog->message == "flat dialog");
    REQUIRE(dialog->buttons.has_value());
    REQUIRE(dialog->buttons->size() == 2);
    CHECK((*dialog->buttons)[0] == 5);
    CHECK((*dialog->buttons)[1] == 11);
    REQUIRE(hms.has_value());
    REQUIRE(hms->message.has_value());
    CHECK(*hms->message == "flat HMS");

    // The corrupt writable files were not overwritten by the fallback.
    CHECK(read_text(corrupt_info) == "{ truncated");
    CHECK(read_text(corrupt_action) == "{ truncated");
}

TEST_CASE("Bambu action images and buttons come from the owning agent", "[ErrorLookup][BBL]")
{
    ScopedResourcesDir resources("error-lookup-bbl-image");
    ScopedDataDir      data("error-lookup-bbl-image");

    write_text(resources.dir / "hms" / "bbl" / "hms_en_094.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "dialog with image")}), nlohmann::json::array()).dump());
    write_text(resources.dir / "hms" / "bbl" / "hms_action_094.json",
               bbl_action("80004002", "image.png", {5, 11}, "094").dump());
    write_text(resources.dir / "hms" / "bbl" / "local_image" / "image.png", "not a real image");

    BBLPrinterAgent agent;
    agent.initialize_error_lookup("0940000000000000", "", "en", false);

    const auto result = agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004002"));
    REQUIRE(result.has_value());
    REQUIRE(result->message.has_value());
    CHECK(*result->message == "dialog with image");
    REQUIRE(result->image.has_value());
    CHECK(result->image->find("image.png") != std::string::npos);
    REQUIRE(result->buttons.has_value());
    REQUIRE(result->buttons->size() == 2);
    CHECK((*result->buttons)[0] == 5);
    CHECK((*result->buttons)[1] == 11);
}

TEST_CASE("Bambu resolves legacy flat and bundled action images itself", "[ErrorLookup][BBL]")
{
    ScopedResourcesDir resources("error-lookup-bbl-image-resolve");
    ScopedDataDir      data("error-lookup-bbl-image-resolve");

    write_text(resources.dir / "hms" / "bbl" / "hms_en_094.json",
               bbl_info(nlohmann::json::array({bbl_entry("80004002", "flat dialog"),
                                               bbl_entry("80004003", "bundled dialog")}),
                        nlohmann::json::array())
                   .dump());
    // The legacy flat cache root and the bundled vendor root are both resolved by the
    // agent, so a caller never has to search them itself.
    write_text(data.dir / "hms" / "local_image" / "legacy-flat.png", "legacy image");
    write_text(resources.dir / "hms" / "bbl" / "local_image" / "bundled-bbl.png", "bundled image");

    nlohmann::json action;
    action["result"] = 0;
    action["ver"]    = 1;
    action["data"]   = nlohmann::json::array({
        bbl_action_row("80004002", "legacy-flat.png", {5}, "094"),
        bbl_action_row("80004003", "bundled-bbl.png", {5}, "094"),
    });
    write_text(resources.dir / "hms" / "bbl" / "hms_action_094.json", action.dump());

    BBLPrinterAgent agent;
    agent.initialize_error_lookup("0940000000000000", "", "en", false);

    const auto legacy = agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004002"));
    REQUIRE(legacy.has_value());
    REQUIRE(legacy->image.has_value());
    const std::string expected_legacy = path_to_utf8(data.dir / "hms" / "local_image" / "legacy-flat.png");
    CHECK(*legacy->image == expected_legacy);
    CHECK(utf8_path(*legacy->image).is_absolute());

    const auto bundled = agent.lookup_error(bbl_query("0940000000000000", PrinterErrorKind::dialog, "80004003"));
    REQUIRE(bundled.has_value());
    REQUIRE(bundled->image.has_value());
    const std::string expected_bundled =
        path_to_utf8(resources.dir / "hms" / "bbl" / "local_image" / "bundled-bbl.png");
    CHECK(*bundled->image == expected_bundled);
    CHECK(utf8_path(*bundled->image).is_absolute());
}

TEST_CASE("A bare Bambu image name is not resolved through Bambu-only folders", "[ErrorLookup][BBL]")
{
    ScopedResourcesDir resources("error-lookup-bbl-bare-image");
    ScopedDataDir      data("error-lookup-bbl-bare-image");
    const ScopedPrinterModelRegistry registry({
        {"BBLModel", {"BBLModel"}, "BBL"},
        {"VendorBModel", {"VendorBModel"}, "VendorB"},
    });

    write_text(data.dir / "hms" / "local_image" / "flat.png", "legacy flat");
    // The writable vendor root, not a bundled resource.
    write_text(data.dir / "hms" / "bbl" / "local_image" / "vendor.png", "vendored");
    write_text(resources.dir / "hms" / "vendorb" / "local_image" / "shared.png", "vendor B");

    HMSQuery query;

    // Without an advertised model the Bambu agent gets no special search: a bare name
    // does not reach the Bambu-only local_image folders.
    const auto no_model = lookup_context(BBL_PRINTER_AGENT_ID, "", "0940000000000000", "en", false);
    CHECK_FALSE(query.resolve_local_image_path(no_model, "flat.png").has_value());
    CHECK_FALSE(query.resolve_local_image_path(no_model, "vendor.png").has_value());

    // An advertised Bambu model still reaches the writable vendor folder through the
    // generic vendor rule.
    const auto bbl_model = lookup_context(BBL_PRINTER_AGENT_ID, "BBLModel");
    const auto vendor    = query.resolve_local_image_path(bbl_model, "vendor.png");
    REQUIRE(vendor.has_value());
    CHECK(*vendor == path_to_utf8(data.dir / "hms" / "bbl" / "local_image" / "vendor.png"));
    CHECK(utf8_path(*vendor).is_absolute());

    // The legacy flat folder stays agent-resolved only, and another vendor's image
    // never leaks into a Bambu context.
    CHECK_FALSE(query.resolve_local_image_path(bbl_model, "flat.png").has_value());
    CHECK_FALSE(query.resolve_local_image_path(bbl_model, "shared.png").has_value());

    // A non-Bambu context does not see Bambu images either.
    const auto vendor_b = lookup_context("", "VendorBModel");
    CHECK_FALSE(query.resolve_local_image_path(vendor_b, "vendor.png").has_value());
}

TEST_CASE("Catalogue loading accepts a UTF-8 user-data path", "[ErrorLookup]")
{
    ScopedDataDir data("error-lookup-unicode");

    const std::string file_name = "opcp_errors_en-\xC3\xA9.json";
    const fs::path     path      = data.dir / utf8_path(file_name);
    const std::string  text      = opcp_catalogue("unicode dialog", "unicode HMS").dump();
    boost::nowide::ofstream file(path_to_utf8(path));
    REQUIRE(file.good());
    file << text;
    REQUIRE(file.good());
    file.close();

    std::string error;
    const auto catalog = OPCP::ErrorCatalog::load(path_to_utf8(path), &error);

    REQUIRE(catalog.has_value());
    CHECK(error.empty());
    const auto message = catalog->dialog_message(0x80004002);
    REQUIRE(message.has_value());
    CHECK(*message == "unicode dialog");
}

TEST_CASE("The bundled legacy Cloud catalogue stays separate from the current OPCP catalogue", "[ErrorLookup][Cloud][Regression]")
{
    const auto cloud = OPCP::ErrorCatalog::load(path_to_utf8(bundled_orca_cloud_catalogue_path()));
    REQUIRE(cloud.has_value());
    const auto legacy = cloud->dialog_message(0x8000400Cu);
    REQUIRE(legacy.has_value());
    CHECK(*legacy == "This operation is not permitted.");
    const auto legacy_service = cloud->dialog_message(0x80004002u);
    REQUIRE(legacy_service.has_value());
    CHECK(*legacy_service == "The printer service does not support the command.");

    const auto opcp = OPCP::ErrorCatalog::load(path_to_utf8(bundled_orca_catalogue_path()));
    REQUIRE(opcp.has_value());
    CHECK_FALSE(opcp->dialog_message(0x8000400Cu).has_value());
    CHECK_FALSE(opcp->dialog_message(0x80004002u).has_value());
    CHECK(opcp->dialog_message(0x07008011u).has_value());
}

TEST_CASE("Cloud print errors use the separate legacy Cloud catalogue", "[ErrorLookup][Cloud]")
{
    ScopedResourcesDir resources("error-lookup-cloud-legacy");
    ScopedDataDir      data("error-lookup-cloud-legacy");

    nlohmann::json cloud = opcp_catalogue("legacy cloud dialog", "legacy cloud HMS", "8000400C", "8800000000020001");
    write_text(resources.dir / "hms" / "orca" / "cloud_errors_en.json", cloud.dump());
    write_opcp_folder(resources.dir, "orca",
                      opcp_catalogue("current opcp dialog", "current opcp HMS", "03004801", "0700200000020001"));

    const auto legacy = legacy_cloud_error_message(0x8000400Cu);
    REQUIRE(legacy.has_value());
    CHECK(*legacy == "legacy cloud dialog");
    CHECK_FALSE(legacy_cloud_error_message(0x03004801u).has_value());
    CHECK_FALSE(legacy_cloud_error_message(0x80009999u).has_value());

    CHECK(cloud_print_error_text(nullptr, {0x8000400Cu, 403}).utf8_string() == "legacy cloud dialog (code 8000-400C)");
    CHECK(cloud_print_error_text(nullptr, {0, 403}).utf8_string() == "The Cloud print job was refused (HTTP 403).");
    // A refusal the Cloud names is explained in words; a name without a text of its own keeps the status.
    CHECK(cloud_print_error_text(nullptr, {0, 409, "PRINT_JOB_REPLACED"}).utf8_string().find("same name") != std::string::npos);
    CHECK(cloud_print_error_text(nullptr, {0, 409, "PROJECT_FILE_UNSUPPORTED"}).utf8_string().find("Update OrcaSonar") != std::string::npos);
    CHECK(cloud_print_error_text(nullptr, {0, 409, "SOMETHING_ELSE"}).utf8_string() == "The Cloud print job was refused (HTTP 409).");

    // The device/vendor lookup still reads only the current OPCP catalogue.
    HMSQuery query;
    const auto device_legacy =
        query.lookup_error(lookup_context("", "", "printer-1", "en", false), PrinterErrorKind::dialog, "8000400C", "8000400C");
    CHECK_FALSE(device_legacy.message.has_value());
    const auto device_current =
        query.lookup_error(lookup_context("", "", "printer-1", "en", false), PrinterErrorKind::dialog, "03004801", "03004801");
    REQUIRE(device_current.message.has_value());
    CHECK(*device_current.message == "current opcp dialog");
}

TEST_CASE("The bundled Orca OPCP catalogue records the source revision it mirrors", "[ErrorLookup][Regression]")
{
    const auto catalog = OPCP::ErrorCatalog::load(path_to_utf8(bundled_orca_catalogue_path()));

    REQUIRE(catalog.has_value());
    CHECK(catalog->source().repository == "OPCP");
    CHECK(catalog->source().revision == ORCA_CATALOGUE_REVISION);
    CHECK(catalog->source().chapter == "opcp/14-error-identifiers.md");
}

TEST_CASE("The bundled Orca OPCP catalogue carries the current dialog and HMS messages", "[ErrorLookup][Regression]")
{
    const auto catalog = OPCP::ErrorCatalog::load(path_to_utf8(bundled_orca_catalogue_path()));
    REQUIRE(catalog.has_value());

    const std::vector<std::pair<std::uint32_t, std::string>> dialog_entries = {
        {0x03004801u, "The printer service cannot reach the printer control interface. Check the control connection."},
        {0x03004802u, "The printer firmware or external printer software reports an unspecified device fault."},
        {0x03004803u, "The printer firmware has shut down or failed to start. Check the printer and firmware before attempting a restart."},
        {0x0300D001u, "The chamber is too hot for the selected filament."},
        {0x0300D002u, "Chamber temperature cannot be set while low-temperature filament is loaded."},
        {0x0300D003u, "The requested chamber target was too low for control. Chamber temperature control was disabled and its target was set to zero."},
        {0x05004801u, "The printer service is unavailable."},
        {0x05004802u, "A printer service subsystem is unavailable."},
        {0x05004803u, "The printer service cannot determine the printer's current state."},
        {0x05004804u, "The printer service cannot access or use its file storage."},
        {0x05004805u, "The printer service's print staging area is unavailable."},
        {0x07004801u, "The saved filament slot configuration is invalid."},
        {0x07004802u, "The printer service's filament mapping is unavailable or invalid."},
        {0x07004803u, "The current filament mapping has not been verified."},
        {0x07008011u, "{box} has run out of filament. Insert new filament into the same slot to continue."},
        {0x0700D001u, "{box} is above the selected filament's softening temperature. Allow it to cool before loading."},
        {0x0C004801u, "The printer service has no camera source available."},
        {0x0C004802u, "The printer service cannot reach the configured camera source. Check the camera source and connection."},
        {0x0C004803u, "The saved camera configuration is invalid."},
        {0x0C004804u, "The camera source returned an invalid or unusable frame."},
    };
    for (const auto& [code, expected] : dialog_entries) {
        CAPTURE(code);
        const auto message = catalog->dialog_message(code);
        REQUIRE(message.has_value());
        CHECK(*message == expected);
    }

    const std::vector<std::pair<std::string, std::string>> hms_entries = {
        {"0300000000020802", "The printer firmware has shut down or failed to start."},
        {"0300000000030801", "The printer service cannot reach the printer control interface."},
        {"0500000000030801", "The printer service's state database is unavailable. State may not persist."},
        {"0500000000030802", "The printer service has an unresolved update failure."},
        {"0500000000030803", "A printer service compatibility listener is unavailable."},
        {"0500000000040804", "The printer service is running the previous version after an update rollback."},
        {"0700000000030801", "Per-print filament mapping is unavailable because required printer configuration is missing."},
        {"0700200000020001", "{box} slot {slot} has run out of filament. Insert new filament into the same slot to continue."},
        {"0C00000000030801", "The printer service cannot reach the configured camera source."},
    };
    for (const auto& [key, expected] : hms_entries) {
        CAPTURE(key);
        const auto attr = static_cast<std::uint32_t>(std::stoul(key.substr(0, 8), nullptr, 16));
        const auto code = static_cast<std::uint32_t>(std::stoul(key.substr(8, 8), nullptr, 16));
        const auto message = catalog->hms_message(attr, code);
        REQUIRE(message.has_value());
        CHECK(*message == expected);
    }
}
