#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    #include <CommCtrl.h>
#endif

#include <catch2/catch_test_macros.hpp>

#include <slic3r/GUI/Jobs/PrintJob.hpp>
#include <slic3r/GUI/SendToPrinter.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/IPrinterUploadSession.hpp>
#include <slic3r/Utils/NetworkAgentFactory.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>
#include <slic3r/Utils/PrinterTransport.hpp>

#include <functional>
#include <memory>
#include <string>
#include <utility>

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

class FakeUploadSession final : public IPrinterUploadSession
{
public:
    bool prepare(const PrinterTransportContext& context, const std::string& path, const std::string& filename) override
    {
        ++prepare_calls;
        prepared_storage  = context.upload_storage;
        prepared_path     = path;
        prepared_filename = filename;
        return prepare_result;
    }

    void upload(const PrinterUploadProgress&, PrinterUploadDone done) override
    {
        ++upload_calls;
        if (done)
            done({});
    }

    void cancel() override { ++cancel_calls; }

    bool        prepare_result = true;
    int         prepare_calls  = 0;
    int         upload_calls   = 0;
    int         cancel_calls   = 0;
    std::string prepared_storage;
    std::string prepared_path;
    std::string prepared_filename;
};

class ProbeAgent final : public OrcaPrinterAgent
{
public:
    explicit ProbeAgent(std::string id)
        : OrcaPrinterAgent("")
        , m_id(std::move(id))
    {}

    AgentInfo get_agent_info() override { return {m_id, m_id, "", ""}; }
    bool      requires_upload_check() const override { return upload_check; }

    std::function<bool()> make_internal_upload_probe(const PrinterTransportContext& context) override
    {
        ++probe_requests;
        last_dev_id    = context.dev_id;
        last_lan_ip    = context.lan_ip;
        last_lan_mode  = context.lan_mode;
        return [this] {
            ++probe_calls;
            return true;
        };
    }

    std::string m_id;
    bool        upload_check   = true;
    int         probe_requests = 0;
    int         probe_calls    = 0;
    std::string last_dev_id;
    std::string last_lan_ip;
    bool        last_lan_mode  = false;
};

} // namespace

TEST_CASE("A send destination selected before export survives a changed selection", "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id         = "printer-1";
    context.lan_mode       = true;
    context.upload_storage = "sdcard";

    const SendUploadStart started = start_selected_upload(
        &session, context, true, "emmc", true, true, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(started == SendUploadStart::UploadStarted);
    CHECK(session.prepare_calls == 1);
    CHECK(session.prepared_storage == "emmc");
    CHECK(session.prepared_path == "/tmp/model.gcode.3mf");
    CHECK(session.prepared_filename == "model.gcode.3mf");
    CHECK(context.upload_storage == "emmc");
}

TEST_CASE("A selected upload session that rejects preparation aborts without falling back", "[SendToPrinter]")
{
    FakeUploadSession session;
    session.prepare_result = false;
    PrinterTransportContext context;
    context.dev_id = "printer-1";

    const SendUploadStart result = start_selected_upload(
        &session, context, true, "emmc", true, true, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::AbortedPrepareFailed);
    CHECK(result != SendUploadStart::UseSendJob);
    CHECK(session.prepare_calls == 1);
    CHECK(session.upload_calls == 0);
    CHECK(context.upload_storage == "emmc");
}

TEST_CASE("A reconnect aborts a selected upload", "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id = "printer-1";

    const SendUploadStart result = start_selected_upload(
        &session, context, true, "emmc", false, true, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::AbortedTargetChanged);
    CHECK(session.prepare_calls == 0);
}

TEST_CASE("A selected upload destination that became unavailable aborts", "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id = "printer-1";

    const SendUploadStart result = start_selected_upload(
        &session, context, true, "emmc", true, false, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::AbortedStorageUnavailable);
    CHECK(session.prepare_calls == 0);
}

TEST_CASE("An empty frozen destination never substitutes another destination", "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id         = "printer-1";
    context.upload_storage = "sdcard";

    const SendUploadStart result = start_selected_upload(
        &session, context, true, "", true, false, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::UploadStarted);
    CHECK(session.prepare_calls == 1);
    CHECK(session.prepared_storage.empty());
    CHECK(context.upload_storage.empty());
}

TEST_CASE("A send with no selected upload session keeps the SendJob path", "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id = "printer-1";

    const SendUploadStart result = start_selected_upload(
        &session, context, false, "emmc", true, true, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::UseSendJob);
    CHECK(session.prepare_calls == 0);
}

TEST_CASE("A print job prepares its internal-storage probe only for enabled eMMC on a Bambu agent",
          "[SendToPrinter][PrintJob]")
{
    PrinterTransportContext context;
    context.dev_id   = "printer-1";
    context.lan_mode = true;

    SECTION("disabled eMMC never probes")
    {
        auto agent    = std::make_shared<ProbeAgent>(BBL_PRINTER_AGENT_ID);
        context.agent = agent;

        CHECK_FALSE(static_cast<bool>(make_print_job_internal_upload_probe(context, false)));
        CHECK(agent->probe_requests == 0);
        CHECK(agent->probe_calls == 0);
    }

    SECTION("non-BBL agents never probe")
    {
        auto agent    = std::make_shared<ProbeAgent>(ORCA_PRINTER_AGENT_ID);
        context.agent = agent;

        CHECK_FALSE(static_cast<bool>(make_print_job_internal_upload_probe(context, true)));
        CHECK(agent->probe_requests == 0);
        CHECK(agent->probe_calls == 0);
    }

    SECTION("an agent that skips the upload check never probes")
    {
        auto agent     = std::make_shared<ProbeAgent>(BBL_PRINTER_AGENT_ID);
        agent->upload_check = false;
        context.agent  = agent;

        CHECK_FALSE(static_cast<bool>(make_print_job_internal_upload_probe(context, true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("a cloud connection never probes")
    {
        auto agent        = std::make_shared<ProbeAgent>(BBL_PRINTER_AGENT_ID);
        context.agent     = agent;
        context.lan_mode  = false;

        CHECK_FALSE(static_cast<bool>(make_print_job_internal_upload_probe(context, true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("an enabled eMMC Bambu print prepares a probe invoked once")
    {
        auto agent    = std::make_shared<ProbeAgent>(BBL_PRINTER_AGENT_ID);
        context.agent = agent;

        auto probe = make_print_job_internal_upload_probe(context, true);
        REQUIRE(static_cast<bool>(probe));
        CHECK(agent->probe_requests == 1);
        CHECK(agent->probe_calls == 0);

        CHECK(probe());
        CHECK(agent->probe_calls == 1);
    }
}

TEST_CASE("A calibration LAN print prepares its eMMC probe from the job snapshot",
          "[SendToPrinter][PrintJob][CalibUtils]")
{
    auto agent = std::make_shared<ProbeAgent>(BBL_PRINTER_AGENT_ID);
    PrinterTransportContext snapshot;
    snapshot.dev_id   = "calibration-printer";
    snapshot.lan_ip   = "192.0.2.20";
    snapshot.lan_mode = false;
    snapshot.agent    = agent;

    auto probe = prepare_print_job_internal_upload_probe(
        snapshot, "calibration-printer", "192.0.2.20", "lan", "from_normal", true);
    REQUIRE(static_cast<bool>(probe));
    CHECK(agent->probe_requests == 1);
    CHECK(agent->probe_calls == 0);
    CHECK(agent->last_dev_id == "calibration-printer");
    CHECK(agent->last_lan_ip == "192.0.2.20");
    CHECK(agent->last_lan_mode);

    const bool emmc_ok = consume_internal_upload_probe(probe);
    CHECK(emmc_ok);
    CHECK(agent->probe_calls == 1);
    CHECK_FALSE(consume_internal_upload_probe(probe));
    CHECK(agent->probe_calls == 1);

    int fail_calls = 0;
    CHECK(finish_lan_upload_preflight(emmc_ok, -1, [&] { ++fail_calls; }));
    CHECK(fail_calls == 0);
}

TEST_CASE("Calibration probe preparation requires a normal LAN print with eMMC enabled",
          "[SendToPrinter][PrintJob][CalibUtils]")
{
    auto agent = std::make_shared<ProbeAgent>(BBL_PRINTER_AGENT_ID);
    PrinterTransportContext snapshot;
    snapshot.dev_id = "calibration-printer";
    snapshot.lan_ip = "192.0.2.20";
    snapshot.agent  = agent;

    CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
        snapshot, "calibration-printer", "192.0.2.20", "lan", "from_normal", false)));
    CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
        snapshot, "calibration-printer", "192.0.2.20", "cloud", "from_normal", true)));
    CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
        snapshot, "calibration-printer", "192.0.2.20", "lan", "from_sdcard_view", true)));
    CHECK(agent->probe_requests == 0);
}

TEST_CASE("A failed FTP upload still passes the LAN pre-flight when eMMC works", "[SendToPrinter][PrintJob]")
{
    SECTION("working eMMC passes despite failed FTP")
    {
        int fail_calls = 0;
        CHECK(finish_lan_upload_preflight(true, -1, [&] { ++fail_calls; }));
        CHECK(fail_calls == 0);
    }

    SECTION("FTP failure without eMMC invokes the failure callback once")
    {
        int fail_calls = 0;
        CHECK_FALSE(finish_lan_upload_preflight(false, -1, [&] { ++fail_calls; }));
        CHECK(fail_calls == 1);
    }

    SECTION("FTP success passes without eMMC")
    {
        int fail_calls = 0;
        CHECK(finish_lan_upload_preflight(false, 0, [&] { ++fail_calls; }));
        CHECK(fail_calls == 0);
    }

    SECTION("an empty failure callback is safe")
    {
        CHECK_FALSE(finish_lan_upload_preflight(false, -1, std::function<void()>{}));
    }
}
