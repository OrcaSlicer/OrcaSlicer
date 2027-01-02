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

#include <libslic3r/AppConfig.hpp>
#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/GUI/Jobs/PrintJob.hpp>
#include <slic3r/GUI/SendToPrinter.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/IPrinterUploadSession.hpp>
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>
#include <slic3r/Utils/PrinterTransport.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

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

    bool discover_storages(const PrinterTransportContext&, PrinterUploadStorageDone done) override
    {
        ++discover_calls;
        if (!discovery_dispatched)
            return false;
        if (done)
            done(discovery_result);
        return true;
    }

    bool                    prepare_result      = true;
    int                     prepare_calls       = 0;
    int                     upload_calls        = 0;
    int                     cancel_calls        = 0;
    int                     discover_calls      = 0;
    bool                    discovery_dispatched = false;
    PrinterUploadStorageList discovery_result;
    std::string             prepared_storage;
    std::string             prepared_path;
    std::string             prepared_filename;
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
            return probe_result;
        };
    }

    std::string m_id;
    bool        upload_check   = true;
    bool        probe_result   = true;
    int         probe_requests = 0;
    int         probe_calls    = 0;
    std::string last_dev_id;
    std::string last_lan_ip;
    bool        last_lan_mode  = false;
};

// A LAN printer inside a device manager, for driving canonical storage state through real reports.
struct StorageRig
{
    AppConfig                    config;
    std::shared_ptr<ProbeAgent>  agent = std::make_shared<ProbeAgent>("storage-agent");
    NetworkAgent                 network{nullptr, agent};
    DeviceManager                manager{&network, false, &config};
    MachineObject*               object = nullptr;

    StorageRig()
    {
        BBLocalMachine machine;
        machine.dev_id   = "storage-printer";
        machine.dev_name = "Storage printer";
        machine.dev_ip   = "192.0.2.60";
        object           = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(object != nullptr);
        object->printer_agent_id = "storage-agent";
    }

    void report(int msg, const std::string& fields)
    {
        const std::string payload = R"({"print":{"command":"push_status","msg":)" + std::to_string(msg) +
                                    R"(,"sequence_id":"31000")" + (fields.empty() ? "" : "," + fields) + "}}";
        REQUIRE(object->parse_json("lan", payload) == 0);
    }

    void manifest(const std::string& capabilities)
    {
        REQUIRE(object->parse_json(
                    "lan", R"({"info":{"command":"get_capabilities","result":0,"capabilities":)" + capabilities + "}}") == 0);
    }
};

} // namespace

TEST_CASE("A send destination selected before export survives a changed selection", "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id         = "printer-1";
    context.lan_mode       = true;
    context.upload_storage = "provider-default";

    const SendUploadStart started = start_selected_upload(
        &session, context, true, "opaque-destination-42", true, true, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(started == SendUploadStart::UploadStarted);
    CHECK(session.prepare_calls == 1);
    CHECK(session.prepared_storage == "opaque-destination-42");
    CHECK(session.prepared_path == "/tmp/model.gcode.3mf");
    CHECK(session.prepared_filename == "model.gcode.3mf");
    CHECK(context.upload_storage == "opaque-destination-42");
}

TEST_CASE("A selected upload session that rejects preparation aborts without falling back", "[SendToPrinter]")
{
    FakeUploadSession session;
    session.prepare_result = false;
    PrinterTransportContext context;
    context.dev_id = "printer-1";

    const SendUploadStart result = start_selected_upload(
        &session, context, true, "opaque-destination-42", true, true, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::AbortedPrepareFailed);
    CHECK(result != SendUploadStart::UseSendJob);
    CHECK(session.prepare_calls == 1);
    CHECK(session.upload_calls == 0);
    CHECK(context.upload_storage == "opaque-destination-42");
}

TEST_CASE("A reconnect aborts a selected upload", "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id = "printer-1";

    const SendUploadStart result = start_selected_upload(
        &session, context, true, "opaque-destination-42", false, true, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::AbortedTargetChanged);
    CHECK(result != SendUploadStart::UseSendJob);
    CHECK(session.prepare_calls == 0);
}

TEST_CASE("A selected upload destination that became unavailable aborts", "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id = "printer-1";

    const SendUploadStart result = start_selected_upload(
        &session, context, true, "opaque-destination-42", true, false, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::AbortedStorageUnavailable);
    CHECK(result != SendUploadStart::UseSendJob);
    CHECK(session.prepare_calls == 0);
}

TEST_CASE("An empty frozen destination never substitutes another destination", "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id         = "printer-1";
    context.upload_storage = "provider-default";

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
    context.dev_id         = "printer-1";
    context.upload_storage = "provider-default";

    const SendUploadStart result = start_selected_upload(
        &session, context, false, "opaque-destination-42", true, true, "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::UseSendJob);
    CHECK(session.prepare_calls == 0);
    CHECK(context.upload_storage == "provider-default");
}

TEST_CASE("Storage discovery distinguishes an unsupported dispatch from a failed result",
          "[SendToPrinter]")
{
    FakeUploadSession session;
    PrinterUploadStorageList delivered;
    bool                      called = false;
    auto done = [&](PrinterUploadStorageList result) {
        called    = true;
        delivered = std::move(result);
    };

    CHECK_FALSE(session.discover_storages(PrinterTransportContext{}, done));
    CHECK_FALSE(called);
    CHECK(session.discover_calls == 1);

    session.discovery_dispatched = true;
    session.discovery_result.error = -1;
    REQUIRE(session.discover_storages(PrinterTransportContext{}, done));
    CHECK(called);
    CHECK(delivered.failure_action == PrinterUploadFailureAction::Stop);
    CHECK(delivered.storages.empty());
}

TEST_CASE("Discovery failure follows the provider's failure action", "[SendToPrinter]")
{
    StorageRig rig;
    rig.report(0, R"("sdcard":true)");

    PrinterUploadStorageList result;
    result.error = -1;
    CHECK(result.failure_action == PrinterUploadFailureAction::Stop);
    CHECK(send_upload_plan(UploadDiscoveryState::Failed, result.failure_action,
                           upload_send_job_storage_available(rig.object, false)) == SendUploadPlan::Blocked);
    CHECK(upload_discovery_failure_status(result.failure_action, true) == PrintDialogStatus::PrintStatusPublicInitFailed);

    result.failure_action = PrinterUploadFailureAction::UseSendJob;
    CHECK(send_upload_plan(UploadDiscoveryState::Failed, result.failure_action,
                           upload_send_job_storage_available(rig.object, false)) == SendUploadPlan::SendJob);
    CHECK(upload_discovery_failure_status(result.failure_action, true) == PrintDialogStatus::PrintStatusReadingFinished);

    rig.report(0, R"("sdcard":false)");
    CHECK(send_upload_plan(UploadDiscoveryState::Failed, result.failure_action,
                           upload_send_job_storage_available(rig.object, false)) == SendUploadPlan::Blocked);
    CHECK(upload_discovery_failure_status(result.failure_action, false) == PrintDialogStatus::PrintStatusNoSdcard);

    CHECK(send_upload_plan(UploadDiscoveryState::Unsupported, PrinterUploadFailureAction::Stop, false) ==
          SendUploadPlan::SendJob);
    CHECK(send_upload_plan(UploadDiscoveryState::Pending, PrinterUploadFailureAction::UseSendJob, true) ==
          SendUploadPlan::Blocked);
    CHECK(send_upload_plan(UploadDiscoveryState::Ready, PrinterUploadFailureAction::Stop, false) ==
          SendUploadPlan::Upload);
    CHECK(send_upload_plan(UploadDiscoveryState::Idle, PrinterUploadFailureAction::UseSendJob, true) ==
          SendUploadPlan::Blocked);

}

TEST_CASE("Failed discovery fallback is blocked if storage disappears during export", "[SendToPrinter]")
{
    StorageRig rig;
    rig.report(0, R"("sdcard":true)");
    const auto action = PrinterUploadFailureAction::UseSendJob;
    REQUIRE(send_upload_plan(UploadDiscoveryState::Failed, action,
                             upload_send_job_storage_available(rig.object, false)) == SendUploadPlan::SendJob);

    rig.report(0, R"("sdcard":false)");
    CHECK(send_upload_plan(UploadDiscoveryState::Failed, action,
                           upload_send_job_storage_available(rig.object, false)) == SendUploadPlan::Blocked);
}

TEST_CASE("SendJob storage availability honors writable media and the abnormal-media opt-in",
          "[SendToPrinter]")
{
    StorageRig rig;

    rig.report(0, R"("sdcard":true)");
    CHECK(upload_send_job_storage_available(rig.object, false));
    CHECK(upload_send_job_storage_available(rig.object, true));

    rig.report(0, R"("sdcard":false)");
    CHECK_FALSE(upload_send_job_storage_available(rig.object, false));
    CHECK_FALSE(upload_send_job_storage_available(rig.object, true));

    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"read_only"}})");
    CHECK_FALSE(upload_send_job_storage_available(rig.object, false));
    CHECK_FALSE(upload_send_job_storage_available(rig.object, true));

    rig.report(0, R"("sdcard":true,"device":{"storage":{"removable_state":"error"}})");
    CHECK_FALSE(upload_send_job_storage_available(rig.object, false));
    CHECK(upload_send_job_storage_available(rig.object, true));
}

TEST_CASE("A frozen destination removed during export aborts the upload without falling back",
          "[SendToPrinter]")
{
    StorageRig rig;
    const std::vector<PrinterUploadStorage> storages{{"opaque-removable", PrinterUploadStorageKind::Removable}};
    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"ready"}})");
    const auto destinations = upload_destinations(rig.object, storages, false);
    REQUIRE(upload_storage_selected_available(rig.object, destinations, "opaque-removable", false));

    // The destination disappears while the file is exported.
    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"absent"}})");
    const bool destination_available =
        upload_storage_selected_available(rig.object, destinations, "opaque-removable", false);
    CHECK_FALSE(destination_available);

    FakeUploadSession session;
    PrinterTransportContext context;
    context.dev_id = "storage-printer";

    const SendUploadStart result = start_selected_upload(
        &session, context, true, "opaque-removable", true, destination_available,
        "/tmp/model.gcode.3mf", "model.gcode.3mf");

    CHECK(result == SendUploadStart::AbortedStorageUnavailable);
    CHECK(result != SendUploadStart::UseSendJob);
    CHECK(session.prepare_calls == 0);
    CHECK(session.upload_calls == 0);
}

TEST_CASE("A client-side upload callback is stale after cancellation or reconnect", "[SendToPrinter]")
{
    auto agent       = std::make_shared<ProbeAgent>("storage-agent");
    auto other_agent = std::make_shared<ProbeAgent>("other-agent");
    const std::weak_ptr<IPrinterAgent> frozen_agent(agent);
    const std::weak_ptr<IPrinterAgent> other(other_agent);
    const std::weak_ptr<IPrinterAgent> expired;

    CHECK(upload_binding_is_current(4, "storage-printer", frozen_agent, 2,
                                    4, "storage-printer", frozen_agent, 2));
    // Cancellation advances the epoch, stale completion is ignored.
    CHECK_FALSE(upload_binding_is_current(4, "storage-printer", frozen_agent, 2,
                                          5, "storage-printer", frozen_agent, 2));
    // Reconnect advances the generation.
    CHECK_FALSE(upload_binding_is_current(4, "storage-printer", frozen_agent, 2,
                                          4, "storage-printer", frozen_agent, 3));
    // Device or owning-agent replacement breaks the binding.
    CHECK_FALSE(upload_binding_is_current(4, "storage-printer", frozen_agent, 2,
                                          4, "other-printer", frozen_agent, 2));
    CHECK_FALSE(upload_binding_is_current(4, "storage-printer", frozen_agent, 2,
                                          4, "storage-printer", other, 2));
    CHECK_FALSE(upload_binding_is_current(4, "storage-printer", expired, 2,
                                          4, "storage-printer", frozen_agent, 2));
}

TEST_CASE("A print job prepares its internal-storage probe only for an enabled normal LAN print",
          "[SendToPrinter][PrintJob]")
{
    PrinterTransportContext context;
    context.dev_id   = "printer-1";
    context.lan_mode = true;

    SECTION("disabled internal-storage printing never probes")
    {
        auto agent    = std::make_shared<ProbeAgent>("custom-agent");
        context.agent = agent;

        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            context, "printer-1", "192.0.2.10", "lan", "from_normal", false)));
        CHECK(agent->probe_requests == 0);
        CHECK(agent->probe_calls == 0);
    }

    SECTION("an arbitrary consenting agent id prepares a once-only probe")
    {
        auto agent    = std::make_shared<ProbeAgent>("custom-vendor-agent");
        context.agent = agent;

        auto probe = prepare_print_job_internal_upload_probe(
            context, "printer-1", "192.0.2.10", "lan", "from_normal", true);
        REQUIRE(static_cast<bool>(probe));
        CHECK(agent->probe_requests == 1);
        CHECK(agent->probe_calls == 0);
        CHECK(agent->last_dev_id == "printer-1");
        CHECK(agent->last_lan_ip == "192.0.2.10");
        CHECK(agent->last_lan_mode);

        CHECK(probe());
        CHECK(agent->probe_calls == 1);
    }

    SECTION("the default agent probe is empty")
    {
        auto agent    = std::make_shared<OrcaPrinterAgent>("");
        context.agent = agent;

        CHECK_FALSE(static_cast<bool>(agent->make_internal_upload_probe(context)));
        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            context, "printer-1", "192.0.2.10", "lan", "from_normal", true)));
    }

    SECTION("an agent that skips the upload check never probes")
    {
        auto agent          = std::make_shared<ProbeAgent>("custom-vendor-agent");
        agent->upload_check = false;
        context.agent       = agent;

        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            context, "printer-1", "192.0.2.10", "lan", "from_normal", true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("a cloud connection never probes")
    {
        auto agent    = std::make_shared<ProbeAgent>("custom-vendor-agent");
        context.agent = agent;

        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            context, "printer-1", "192.0.2.10", "cloud", "from_normal", true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("a stored-file print never probes")
    {
        auto agent    = std::make_shared<ProbeAgent>("custom-vendor-agent");
        context.agent = agent;

        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            context, "printer-1", "192.0.2.10", "lan", "from_sdcard_view", true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("a stale device snapshot never probes")
    {
        auto agent     = std::make_shared<ProbeAgent>("custom-vendor-agent");
        context.dev_id = "previous-printer";
        context.lan_ip = "192.0.2.11";
        context.agent  = agent;

        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            context, "current-printer", "192.0.2.10", "lan", "from_normal", true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("a snapshot without an agent never probes")
    {
        context.agent = nullptr;

        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            context, "printer-1", "192.0.2.10", "lan", "from_normal", true)));
    }
}

TEST_CASE("A calibration LAN print prepares its internal-storage probe from the job snapshot",
          "[SendToPrinter][PrintJob][CalibUtils]")
{
    auto agent = std::make_shared<ProbeAgent>("custom-vendor-agent");
    PrinterTransportContext snapshot;
    snapshot.dev_id   = "calibration-printer";
    snapshot.lan_ip   = "192.0.2.20";
    snapshot.lan_mode = false;
    snapshot.agent    = agent;

    auto probe = prepare_print_job_internal_upload_probe(
        snapshot, "calibration-printer", "198.51.100.10", "lan", "from_normal", true);
    REQUIRE(static_cast<bool>(probe));
    CHECK(agent->probe_requests == 1);
    CHECK(agent->probe_calls == 0);
    CHECK(agent->last_dev_id == "calibration-printer");
    CHECK(agent->last_lan_ip == "192.0.2.20");
    CHECK(agent->last_lan_mode);

    const bool probe_ok = consume_internal_upload_probe(probe);
    CHECK(probe_ok);
    CHECK(agent->probe_calls == 1);
    CHECK_FALSE(static_cast<bool>(probe));
    CHECK_FALSE(consume_internal_upload_probe(probe));
    CHECK(agent->probe_calls == 1);

    int fail_calls = 0;
    CHECK(finish_lan_upload_preflight(probe_ok, -1, [&] { ++fail_calls; }));
    CHECK(fail_calls == 0);
}

TEST_CASE("An internal-storage probe falls back to the job IP when the snapshot has none",
          "[SendToPrinter][PrintJob][CalibUtils]")
{
    auto agent = std::make_shared<ProbeAgent>("custom-vendor-agent");
    PrinterTransportContext snapshot;
    snapshot.dev_id = "calibration-printer";
    snapshot.agent  = agent;

    auto probe = prepare_print_job_internal_upload_probe(
        snapshot, "calibration-printer", "192.0.2.21", "lan", "from_normal", true);
    REQUIRE(static_cast<bool>(probe));
    CHECK(agent->probe_requests == 1);
    CHECK(agent->last_dev_id == "calibration-printer");
    CHECK(agent->last_lan_ip == "192.0.2.21");
    CHECK(agent->last_lan_mode);
}

TEST_CASE("Internal-storage probe preparation requires a normal LAN print with printing enabled",
          "[SendToPrinter][PrintJob][CalibUtils]")
{
    auto agent = std::make_shared<ProbeAgent>("custom-vendor-agent");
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

TEST_CASE("The LAN upload pre-flight passes when either upload path succeeds", "[SendToPrinter][PrintJob]")
{
    SECTION("working alternate path passes despite failed FTP")
    {
        int fail_calls = 0;
        CHECK(finish_lan_upload_preflight(true, -1, [&] { ++fail_calls; }));
        CHECK(fail_calls == 0);
    }

    SECTION("working alternate path and FTP both pass")
    {
        int fail_calls = 0;
        CHECK(finish_lan_upload_preflight(true, 0, [&] { ++fail_calls; }));
        CHECK(fail_calls == 0);
    }

    SECTION("FTP failure without a working alternate path invokes the failure callback once")
    {
        int fail_calls = 0;
        CHECK_FALSE(finish_lan_upload_preflight(false, -1, [&] { ++fail_calls; }));
        CHECK(fail_calls == 1);
    }

    SECTION("FTP success passes without a working alternate path")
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

TEST_CASE("An internal destination is available from internal-storage capability even when printing is disabled",
          "[SendToPrinter]")
{
    StorageRig rig;
    rig.config.set("disable_emmc_print", "1");
    rig.manifest(R"({"flags":{"support_internal_storage_print":true}})");
    CHECK(rig.object->is_support_internal_storage_print);
    CHECK_FALSE(rig.object->can_print_to_internal_storage());
    rig.report(0, R"("sdcard":false,"device":{"storage":{"print_medium":"removable"}})");
    const PrinterUploadStorage internal{"opaque-internal", PrinterUploadStorageKind::Internal};
    CHECK(upload_storage_available(rig.object, internal, false));
}

TEST_CASE("A destination's typed kind decides internal or removable availability, not its id",
          "[SendToPrinter]")
{
    StorageRig rig;
    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"ready"}})");
    const std::string          shared_id = "provider-token-42";
    const PrinterUploadStorage internal{shared_id, PrinterUploadStorageKind::Internal};
    const PrinterUploadStorage removable{shared_id, PrinterUploadStorageKind::Removable};
    CHECK_FALSE(upload_storage_available(rig.object, internal, false));
    CHECK(upload_storage_available(rig.object, removable, false));

    rig.manifest(R"({"flags":{"support_internal_storage_print":true}})");
    CHECK(upload_storage_available(rig.object, internal, false));
    CHECK(upload_storage_available(rig.object, removable, false));
}

TEST_CASE("A removable destination requires writable media and honors abnormal media opt-in",
          "[SendToPrinter]")
{
    StorageRig rig;
    const PrinterUploadStorage removable{"opaque-removable", PrinterUploadStorageKind::Removable};

    SECTION("ready removable media is available")
    {
        rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"ready"}})");
        CHECK(upload_storage_available(rig.object, removable, false));
    }

    SECTION("absent removable media is unavailable")
    {
        rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"absent"}})");
        CHECK_FALSE(upload_storage_available(rig.object, removable, false));
    }

    SECTION("read-only removable media is unavailable")
    {
        rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"read_only"}})");
        CHECK_FALSE(upload_storage_available(rig.object, removable, false));
    }

    SECTION("abnormal removable media follows the opt-in")
    {
        rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"error"}})");
        CHECK_FALSE(upload_storage_available(rig.object, removable, false));
        CHECK(upload_storage_available(rig.object, removable, true));
    }

    SECTION("no removable state falls back to the canonical root state")
    {
        rig.report(0, R"("sdcard":true)");
        CHECK(upload_storage_available(rig.object, removable, false));
    }

    SECTION("no removable state on internal medium is unavailable")
    {
        rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"internal"}})");
        CHECK_FALSE(upload_storage_available(rig.object, removable, false));
    }
}

TEST_CASE("An internal destination matches capability, internal medium, or usable-card fallback",
          "[SendToPrinter]")
{
    StorageRig rig;
    const PrinterUploadStorage internal{"opaque-internal", PrinterUploadStorageKind::Internal};

    SECTION("removable medium without the capability is unavailable")
    {
        rig.report(0, R"("sdcard":false,"device":{"storage":{"print_medium":"removable"}})");
        CHECK_FALSE(upload_storage_available(rig.object, internal, false));
    }

    SECTION("internal medium is available without the capability")
    {
        rig.report(0, R"("sdcard":false,"device":{"storage":{"print_medium":"internal"}})");
        CHECK(upload_storage_available(rig.object, internal, false));
    }

    SECTION("no medium with usable storage is available without the capability")
    {
        rig.report(0, R"("sdcard":true)");
        CHECK(upload_storage_available(rig.object, internal, false));
    }

    SECTION("unknown medium with usable storage is available without the capability")
    {
        rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"unknown"}})");
        CHECK(upload_storage_available(rig.object, internal, false));
    }

    SECTION("unknown medium without usable storage is unavailable")
    {
        rig.report(0, R"("sdcard":false,"device":{"storage":{"print_medium":"unknown"}})");
        CHECK_FALSE(upload_storage_available(rig.object, internal, false));
    }
}

TEST_CASE("A primary destination follows the live print medium and unknown-token fallback",
          "[SendToPrinter]")
{
    StorageRig rig;
    const PrinterUploadStorage primary{"opaque-primary", PrinterUploadStorageKind::Primary};

    SECTION("internal medium follows the internal destination rules")
    {
        rig.report(0, R"("sdcard":false,"device":{"storage":{"print_medium":"internal"}})");
        CHECK(upload_storage_available(rig.object, primary, false));
    }

    SECTION("removable medium follows the removable destination rules")
    {
        rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"ready"}})");
        CHECK(upload_storage_available(rig.object, primary, false));
    }

    SECTION("unknown primary medium falls back to the removable destination rules")
    {
        rig.report(0, R"("sdcard":true,"device":{"storage":{"removable_state":"absent"}})");
        CHECK_FALSE(upload_storage_available(rig.object, primary, false));
        const PrinterUploadStorage internal{"opaque-internal", PrinterUploadStorageKind::Internal};
        CHECK(upload_storage_available(rig.object, internal, false));
    }
}

TEST_CASE("A frozen destination is available only while offered and usable", "[SendToPrinter]")
{
    StorageRig rig;
    const std::vector<PrinterUploadStorage> storages{{"opaque-internal", PrinterUploadStorageKind::Internal},
                                                     {"opaque-removable", PrinterUploadStorageKind::Removable}};
    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"ready"}})");
    const auto destinations = upload_destinations(rig.object, storages, false);
    CHECK(upload_storage_selected_available(rig.object, destinations, "opaque-removable", false));
    CHECK_FALSE(upload_storage_selected_available(rig.object, destinations, "unknown-id", false));
    CHECK_FALSE(upload_storage_selected_available(rig.object, destinations, "opaque-internal", false));
    CHECK_FALSE(upload_storage_selected_available(rig.object, destinations, "", false));
    CHECK_FALSE(upload_storage_selected_available(rig.object, std::vector<UploadDestination>{},
                                                  "opaque-removable", false));

    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"absent"}})");
    CHECK_FALSE(upload_storage_selected_available(rig.object, destinations, "opaque-removable", false));
}

TEST_CASE("Refreshing destinations keeps an available selection and clears an empty or unusable one",
          "[SendToPrinter]")
{
    StorageRig rig;
    rig.manifest(R"({"flags":{"support_internal_storage_print":true}})");
    const std::vector<PrinterUploadStorage> storages{{"opaque-internal", PrinterUploadStorageKind::Internal},
                                                     {"opaque-removable", PrinterUploadStorageKind::Removable}};
    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"ready"}})");

    std::vector<UploadDestination> destinations = upload_destinations(rig.object, storages, false);
    REQUIRE(destinations.size() == 2);
    CHECK(destinations[0].internal);
    CHECK(destinations[0].available);
    CHECK_FALSE(destinations[1].internal);
    CHECK(destinations[1].available);

    CHECK(upload_selection_for_destinations(destinations, "") == "opaque-internal");
    CHECK(upload_selection_for_destinations(destinations, "opaque-removable") == "opaque-removable");
    // Reconnect or an unsupported provider clears the destination list and the selected token.
    CHECK(upload_selection_for_destinations({}, "opaque-removable").empty());

    // The removable destination disappears while the internal one stays available.
    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"absent"}})");
    CHECK(refresh_upload_destinations(rig.object, destinations, false));
    CHECK(destinations[0].available);
    CHECK_FALSE(destinations[1].available);
    CHECK_FALSE(refresh_upload_destinations(rig.object, destinations, false));
    CHECK(upload_selection_for_destinations(destinations, "opaque-removable") == "opaque-internal");

    UploadDestination unavailable;
    unavailable.storage = {"opaque-removable", PrinterUploadStorageKind::Removable};
    CHECK(upload_selection_for_destinations({unavailable}, "opaque-removable").empty());
}

TEST_CASE("A primary destination's internal label follows the live print medium", "[SendToPrinter]")
{
    StorageRig rig;
    rig.manifest(R"({"flags":{"support_internal_storage_print":true}})");
    const PrinterUploadStorage primary{"opaque-primary", PrinterUploadStorageKind::Primary};
    const PrinterUploadStorage internal{"opaque-internal", PrinterUploadStorageKind::Internal};
    const PrinterUploadStorage removable{"opaque-removable", PrinterUploadStorageKind::Removable};

    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"internal"}})");
    CHECK(upload_destination_is_internal(rig.object, primary));
    CHECK(upload_storage_available(rig.object, primary, false));

    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"ready"}})");
    CHECK_FALSE(upload_destination_is_internal(rig.object, primary));
    CHECK(upload_storage_available(rig.object, primary, false));
    CHECK(upload_destination_is_internal(rig.object, internal));
    CHECK_FALSE(upload_destination_is_internal(rig.object, removable));
}
