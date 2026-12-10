#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <catch2/catch_all.hpp>

#include <ios>
#include <libslic3r/AppConfig.hpp>
#include <slic3r/GUI/DeviceCore/DevConfigUtil.h>
#include <slic3r/GUI/HMS.hpp>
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

nlohmann::json opcp_catalogue(const std::string& dialog_message, const std::string& hms_message,
                              const std::string& dialog_key = "80004002",
                              const std::string& hms_key    = "8600000000030001")
{
    nlohmann::json document;
    document["schema_version"] = 1;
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
    write_opcp_folder(data.dir, "orca", opcp_catalogue("cached English", "cached English HMS"), "en");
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

    write_opcp_folder(data.dir, "orca", opcp_catalogue("writable German", "writable German HMS"), "de");
    write_opcp_folder(resources.dir, "orca", opcp_catalogue("bundled German", "bundled German HMS"), "de");

    HMSQuery query;
    const auto de = query.lookup_error(lookup_context("", "", "printer-1", "de", false), PrinterErrorKind::dialog,
                                       "80004002", "80004002");

    REQUIRE(de.message.has_value());
    CHECK(*de.message == "writable German");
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

TEST_CASE("The bundled Orca OPCP catalogue records the source revision it mirrors", "[ErrorLookup][Regression]")
{
    const auto catalog = OPCP::ErrorCatalog::load(path_to_utf8(bundled_orca_catalogue_path()));

    REQUIRE(catalog.has_value());
    CHECK(catalog->source().repository == "OPCP");
    CHECK(catalog->source().revision == "de1626c827cfd62f9cbf59da07f53b9fd09a20c1");
    CHECK(catalog->source().chapter == "opcp/14-error-identifiers.md");
}

TEST_CASE("The bundled Orca OPCP catalogue carries the current dialog messages", "[ErrorLookup][Regression]")
{
    const auto [code, expected] = GENERATE(table<std::uint32_t, std::string>({
        // New module 80 and 84 conditions.
        {0x8000400Fu, "The command arrived after its deadline and was not run."},
        {0x80004010u, "The printer service could not determine the printer's current state."},
        {0x84004013u, "The pre-flight audit needs review and the print was not started. Review it before acknowledging a start."},
        // Corrected camera viewer limit.
        {0x86004005u, "The user or printer has reached its viewer limit. Close another view and try again."},
        // Corrected cloud connector, transfer and relay messages.
        {0x87004003u, "The Cloud no longer knows this printer connector. Pair the printer again."},
        {0x87004004u, "The printer connector was revoked. Pair the printer again."},
        {0x87004005u, "The file download failed."},
        {0x87004006u, "The file upload failed."},
        {0x87004007u, "The file transfer timed out."},
        {0x87004008u, "The remote print start outcome is unknown. Check the printer before trying again."},
        {0x87004009u, "The file upload destination could not be reached."},
        {0x8700400Au, "The file transfer was interrupted by a printer service restart."},
        {0x8700400Bu, "The printer is not connected to the cloud."},
        {0x8700400Cu, "The printer did not respond through the cloud in time. Check its state before trying again."},
        {0x8700400Du, "The cloud could not relay the request to the printer."},
        {0x8700400Eu, "The cloud is limiting requests. Try again later."},
        {0x8700400Fu, "The cloud could not relay the camera operation."},
        {0x87004010u, "The live-view token or relay ticket is invalid or expired. Reopen the view or relay session."},
        {0x87004011u, "The file transfer did not start in time."},
        {0x87004012u, "The file transfer link or authorization has expired or is invalid."},
        // New cloud conditions.
        {0x87004013u, "The remote storage service rejected the file upload."},
        {0x87004014u, "The pairing code is unknown, expired or already used. Get a new pairing code."},
        {0x87004015u, "The account has reached its limit for this resource. Remove one before adding another."},
        {0x87004016u, "A second authentication factor is required. Complete the step-up and retry."},
        {0x87004017u, "The account has too many active pairing codes. Replace one or wait for one to expire."},
        {0x87004018u, "Pre-signed print job uploads are unavailable. Use a single-request upload instead."},
        // Conditions clients tell apart by code alone.
        {0x80004011u, "The request conflicts with the current state."},
        {0x84004014u, "The file export was cancelled."},
        {0x84004015u, "The sliced file is not ready to print. Slice it again."},
        {0x84004016u, "The sliced file was not made for this printer or its nozzle. Slice it again."},
        {0x85004007u, "The chosen slot does not hold the material this file was sliced for. Pick another slot or slice again."},
        {0x85004008u, "The filament mapping does not cover every filament this print uses."},
        {0x87004019u, "The account may not pair printers."},
        {0x8700401Au, "The timelapse viewer is still connecting to the printer. Retry the timelapse."},
        {0x8700401Bu, "No account has that username."},
        {0x8700401Cu, "Beta access for this account has ended. It cannot apply again."},
        {0x8700401Du, "The account already owns this printer."},
        {0x8700401Eu, "This team already holds the most printers allowed."},
        {0x8700401Fu, "This team has too many members to share a printer with."},
        {0x87004020u, "The account has reached its daily limit for cloud prints. Try again after the limit resets."},
        {0x87004021u, "The cloud did not accept the command. It was not sent to the printer."},
        {0x87004022u, "The account has this printer through a team. Leave the team to give it up."},
        {0x87004023u, "This printer is already shared with the most teams allowed."},
        {0x88004001u, "The printer firmware has shut down or failed to start. Check the printer, then restart the firmware."},
    }));

    const auto catalog = OPCP::ErrorCatalog::load(path_to_utf8(bundled_orca_catalogue_path()));
    REQUIRE(catalog.has_value());

    CAPTURE(code);
    const auto message = catalog->dialog_message(code);
    REQUIRE(message.has_value());
    CHECK(*message == expected);
}

TEST_CASE("The bundled Orca OPCP catalogue keeps the module 88 fallback and HMS allocations", "[ErrorLookup][Regression]")
{
    const auto catalog = OPCP::ErrorCatalog::load(path_to_utf8(bundled_orca_catalogue_path()));

    REQUIRE(catalog.has_value());
    const auto external = catalog->dialog_message(0x88004000);
    REQUIRE(external.has_value());
    CHECK(*external == "The printer firmware or software reported an error.");

    const auto cloud_hms = catalog->hms_message(0x87000000, 0x00030001);
    REQUIRE(cloud_hms.has_value());
    CHECK(*cloud_hms == "Cloud authentication failed.");
}
