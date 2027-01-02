#include <catch2/catch_all.hpp>

#include <functional>
#include <libslic3r/AppConfig.hpp>
#include <slic3r/Utils/BBLPrinterAgent.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/IPrinterFileOperations.hpp>
#include <slic3r/Utils/IPrinterUploadSession.hpp>
#include <slic3r/Utils/MoonrakerOpcp.hpp>
#include <slic3r/Utils/MoonrakerPrinterAgent.hpp>
#include <memory>
#include <nlohmann/json.hpp>
#include <slic3r/Utils/NetworkAgentFactory.hpp>

#include <catch2/catch_test_macros.hpp>
#include <pybind11/gil.h>
#include <pybind11/pytypes.h>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "catch2/matchers/catch_matchers.hpp"
#include "catch2/matchers/catch_matchers_string.hpp"
#include "python_test_support.hpp"

#include <pybind11/embed.h>
#include <pybind11/pybind11.h>

#include <atomic>
#include <chrono>
#include <future>
#include <slic3r/Utils/PrinterAgentErrors.hpp>
#include <slic3r/Utils/PrinterTransport.hpp>
#include <slic3r/Utils/bambu_networking.hpp>
#include <string>
#include <thread>
#include <pybind11/cast.h>
#include <utility>
#include <vector>

namespace Slic3r { class ICloudServiceAgent; }
namespace Slic3r { class IPrinterAgent; }

using namespace Slic3r;
namespace py = pybind11;

namespace {

// Releases a promise on scope exit, so a throwing REQUIRE cannot leave a parked detached
// thread (and any destructor that joins it) blocked forever.
class ScopedPromiseRelease
{
public:
    explicit ScopedPromiseRelease(std::shared_ptr<std::promise<void>> p) : m_p(std::move(p)) {}
    ~ScopedPromiseRelease()
    {
        if (m_p) {
            try {
                m_p->set_value();
            } catch (...) {
                // promise already satisfied
            }
        }
    }
    ScopedPromiseRelease(const ScopedPromiseRelease&) = delete;
    ScopedPromiseRelease& operator=(const ScopedPromiseRelease&) = delete;

private:
    std::shared_ptr<std::promise<void>> m_p;
};

} // namespace

// why: an agent without a Bambu-dialect translation must refuse these commands before any network or wx path.
TEST_CASE("default agent commands report not supported", "[MoonrakerPrinterAgent]")
{
    MoonrakerPrinterAgent agent("");

    CHECK(agent.command_ams_refresh_rfid("dev", 123, 1, 0, false) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.command_ams_calibrate("dev", 1, 2, false) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.command_ams_select_tray("dev", "123", 3, false) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.command_get_auto_nozzle_mapping("dev", nlohmann::json{}, 0, false) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.command_ams_switch_firmware("dev", 1, 2, false) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.command_ack_proceed("dev", nlohmann::json{}, false) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.command_dont_remind_next_time("dev", nlohmann::json{}, false) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
}

TEST_CASE("default file operations report empty capabilities and unsupported calls", "[PrinterAgent]")
{
    struct DefaultOperations : IPrinterFileOperations {};
    DefaultOperations ops;

    const PrinterFileCapabilities capabilities = ops.file_capabilities("dev");
    CHECK_FALSE(capabilities.list);
    CHECK_FALSE(capabilities.thumbnail);
    CHECK_FALSE(capabilities.read);
    CHECK_FALSE(capabilities.remove);
    CHECK_FALSE(capabilities.metadata);
    CHECK_FALSE(capabilities.read_project);
    CHECK_FALSE(capabilities.move);
    CHECK_FALSE(capabilities.mkdir);
    CHECK_FALSE(capabilities.rmdir);
    CHECK_FALSE(capabilities.directories);
    CHECK_FALSE(capabilities.list_is_snapshot);
    CHECK_FALSE(ops.supports_files_batch("dev"));

    const std::string empty;
    const PrinterFileIdentifier identifier{empty, PrinterFileIdentifierKind::Name};
    CHECK(ops.list_printer_files("dev", PrinterFileRoot::GCodes, empty, 0, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.list_printer_files("dev", PrinterFileRoot::GCodes, "sdcard", empty, 0, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.get_printer_file_thumbnail("dev", PrinterFileRoot::GCodes, empty, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.get_printer_file_thumbnail("dev", PrinterFileRoot::GCodes, identifier, "thumb", {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.read_printer_file("dev", PrinterFileRoot::GCodes, empty, 0, {}, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.read_printer_file("dev", PrinterFileRoot::GCodes, identifier, 0, {}, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.delete_printer_file("dev", PrinterFileRoot::GCodes, empty, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.delete_printer_file("dev", PrinterFileRoot::GCodes, identifier, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.delete_printer_files("dev", PrinterFileRoot::GCodes, std::vector<std::string>{}, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.delete_printer_files("dev", PrinterFileRoot::GCodes, std::vector<PrinterFileIdentifier>{identifier}, {}) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.get_printer_file_metadata("dev", empty, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.get_printer_file_metadata_batch("dev", PrinterFileRoot::GCodes, {}, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.fetch_printer_model_archive(PrinterModelArchiveRequest{}, {}, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.start_stored_print(PrinterStoredPrintRequest{}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.read_project_file("dev", empty, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.move_printer_file("dev", empty, empty, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.make_printer_directory("dev", empty, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(ops.remove_printer_directory("dev", empty, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);

    const PrinterFileEntry entry;
    CHECK(entry.identifier_kind == PrinterFileIdentifierKind::Path);
    const PrinterFileMetadata metadata;
    CHECK(metadata.title.empty());
    CHECK(metadata.thumbnail.empty());
    CHECK(metadata.plate_thumbnails.empty());

    CHECK(ops.retry_printer_file_connection("dev") == PrinterFileRetry::NotHandled);
    CHECK(ops.retry_printer_file_connection("dev") == PrinterFileRetry::NotHandled);
}

TEST_CASE("default upload session reports no storage discovery and storage kinds default to primary", "[PrinterAgent]")
{
    class DefaultSession final : public IPrinterUploadSession
    {
    public:
        bool prepare(const PrinterTransportContext&, const std::string&, const std::string&) override { return false; }
        void upload(const PrinterUploadProgress&, PrinterUploadDone) override {}
        void cancel() override {}
    };

    DefaultSession session;
    CHECK_FALSE(session.discover_storages(PrinterTransportContext{}, {}));

    const PrinterUploadStorage storage;
    CHECK(storage.id.empty());
    CHECK(storage.kind == PrinterUploadStorageKind::Primary);
    const PrinterUploadStorageList list;
    CHECK(list.storages.empty());
    CHECK(list.error == 0);
    CHECK(list.message.empty());
    CHECK(list.failure_action == PrinterUploadFailureAction::Stop);
    const PrinterTransportContext context;
    CHECK(context.upload_storage.empty());
}

TEST_CASE("default file operations keep neutral storage actions and allow model downloads", "[PrinterAgent]")
{
    struct DefaultOperations : IPrinterFileOperations {};
    DefaultOperations ops;

    const PrinterStorageActions actions = ops.storage_actions("dev");
    CHECK(actions.stored_print == StoredPrintMode::NoPrint);
    CHECK_FALSE(actions.print_history);
    CHECK_FALSE(actions.timelapse_space);
    CHECK(actions.allow_model_download);
    CHECK_FALSE(actions.allow_all_listed_models);
    CHECK(actions.internal_storage_selector.empty());
    CHECK(actions.placeholder_asset.empty());
}

TEST_CASE("the default internal-storage print policy refuses printing and leaves print parameters unchanged", "[PrinterAgent]")
{
    MoonrakerPrinterAgent agent("");
    AppConfig            config;
    // Call the interface implementation directly so a provider override cannot mask the default.
    CHECK_FALSE(agent.IPrinterAgent::allows_internal_storage_print("dev", nullptr));
    CHECK_FALSE(agent.IPrinterAgent::allows_internal_storage_print("dev", &config));

    PrintParams enabled_by_default{};
    agent.IPrinterAgent::apply_internal_storage_print(enabled_by_default, true);
    CHECK_FALSE(enabled_by_default.try_emmc_print);

    PrintParams already_enabled{};
    already_enabled.try_emmc_print = true;
    agent.IPrinterAgent::apply_internal_storage_print(already_enabled, false);
    CHECK(already_enabled.try_emmc_print);
}

TEST_CASE("printer file errors classify network result codes by cause", "[PrinterAgent]")
{
    CHECK(classify_printer_file_error(BAMBU_NETWORK_SUCCESS) == PrinterFileError::None);

    const int connection_errors[] = {
        BAMBU_NETWORK_ERR_CONNECT_FAILED,
        BAMBU_NETWORK_ERR_DISCONNECT_FAILED,
        BAMBU_NETWORK_ERR_SEND_MSG_FAILED,
        BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED,
        BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED,
    };
    for (int error : connection_errors) {
        CAPTURE(error);
        CHECK(classify_printer_file_error(error) == PrinterFileError::Connection);
    }

    CHECK(classify_printer_file_error(BAMBU_NETWORK_ERR_FILE_NOT_EXIST) == PrinterFileError::NotFound);
    CHECK(classify_printer_file_error(-16) == PrinterFileError::Checksum);
    CHECK(classify_printer_file_error(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED) == PrinterFileError::Unsupported);
    CHECK(classify_printer_file_error(ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE) == PrinterFileError::Unsupported);
    CHECK(classify_printer_file_error(BAMBU_NETWORK_ERR_INVALID_RESULT) == PrinterFileError::InvalidReply);
    CHECK(classify_printer_file_error(BAMBU_NETWORK_ERR_CANCELED) == PrinterFileError::Cancelled);
    CHECK(classify_printer_file_error(ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED) == PrinterFileError::UpdateRequired);
    CHECK(classify_printer_file_error(BAMBU_NETWORK_ERR_TIMEOUT) == PrinterFileError::Other);
    CHECK(classify_printer_file_error(-999999) == PrinterFileError::Other);
}

TEST_CASE("the stored print bridge rejects unsupported agents and maps requests to start_sdcard_print", "[PrinterAgent]")
{
    struct StoredPrintAgent : MoonrakerPrinterAgent
    {
        StoredPrintAgent() : MoonrakerPrinterAgent("") {}

        PrinterStorageActions actions;
        PrintParams           recorded{};
        int                   sdcard_calls  = 0;
        int                   sdcard_result = 0;

        PrinterStorageActions storage_actions(const std::string&) const override { return actions; }
        int start_sdcard_print(PrintParams params, OnUpdateStatusFn, WasCancelledFn) override
        {
            recorded = std::move(params);
            ++sdcard_calls;
            return sdcard_result;
        }
    };

    StoredPrintAgent         agent;
    PrinterStoredPrintRequest request;
    request.dev_id          = "dev";
    request.path            = "folder/model.gcode";
    request.plate_index     = 2;
    request.connection_type = "lan";

    CHECK(agent.start_stored_print(request) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.sdcard_calls == 0);

    agent.actions.stored_print = StoredPrintMode::StoredPath;
    agent.sdcard_result        = BAMBU_NETWORK_ERR_CANCELED;
    CHECK(agent.start_stored_print(request) == BAMBU_NETWORK_ERR_CANCELED);
    REQUIRE(agent.sdcard_calls == 1);
    CHECK(agent.recorded.dev_id == "dev");
    CHECK(agent.recorded.dst_file == "folder/model.gcode");
    CHECK(agent.recorded.plate_index == 2);
    CHECK(agent.recorded.connection_type == "lan");
    CHECK(agent.recorded.project_name.empty());
    CHECK_FALSE(agent.recorded.try_emmc_print);
}

TEST_CASE("Moonraker reports unsupported file operations and no storage actions or transport operations",
          "[MoonrakerPrinterAgent][PrinterAgent]")
{
    MoonrakerPrinterAgent agent("");

    const PrinterFileCapabilities capabilities = agent.file_capabilities("dev");
    CHECK_FALSE(capabilities.list);
    CHECK_FALSE(capabilities.thumbnail);
    CHECK_FALSE(capabilities.read);
    CHECK_FALSE(capabilities.remove);
    CHECK_FALSE(capabilities.metadata);
    CHECK_FALSE(capabilities.read_project);
    CHECK_FALSE(capabilities.move);
    CHECK_FALSE(capabilities.mkdir);
    CHECK_FALSE(capabilities.rmdir);
    CHECK_FALSE(capabilities.directories);
    CHECK_FALSE(capabilities.list_is_snapshot);
    CHECK_FALSE(agent.supports_files_batch("dev"));
    CHECK(agent.list_printer_files("dev", PrinterFileRoot::GCodes, "", 0, {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.delete_printer_files("dev", PrinterFileRoot::GCodes, std::vector<std::string>{"a.gcode"}, {}) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.get_printer_file_metadata_batch("dev", PrinterFileRoot::GCodes, {"a.gcode"}, {}) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.read_project_file("dev", "Metadata/slice_info.config", {}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK_FALSE(agent.supports_command("dev", "files.mkdir"));
    CHECK_FALSE(agent.supports_command("dev", "files.rmdir"));
    CHECK_FALSE(agent.supports_command("dev", "files.move"));
    CHECK_FALSE(MoonrakerOpcp::supports_command("files.mkdir"));
    CHECK_FALSE(MoonrakerOpcp::supports_command("files.rmdir"));
    CHECK_FALSE(MoonrakerOpcp::supports_command("files.move"));
    CHECK(agent.send_message("dev", R"({"files":{"command":"mkdir","root":"gcodes","path":"folder"}})", 0, 0) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);

    const PrinterStorageActions actions = agent.storage_actions("dev");
    CHECK_FALSE(actions.print_history);
    CHECK_FALSE(actions.timelapse_space);
    CHECK(actions.allow_model_download);
    CHECK_FALSE(actions.allow_all_listed_models);
    CHECK(actions.stored_print == StoredPrintMode::NoPrint);
    CHECK(actions.internal_storage_selector.empty());
    CHECK(actions.placeholder_asset.empty());

    PrinterTransportContext context;
    context.dev_id = "dev";
    const PrinterEndpointPlan plan = agent.plan_endpoint(context, PrinterEndpointUse::LiveView);
    CHECK(plan.state == PrinterEndpointState::Unsupported);
    CHECK_FALSE(static_cast<bool>(plan.resolve));
    CHECK(agent.create_upload_session(context) == nullptr);
    CHECK_FALSE(static_cast<bool>(agent.make_internal_upload_probe(context)));
    CHECK_FALSE(agent.owns_virtual_camera_stream("dev", "bambu:///local/192.168.1.9.?port=6000&device=dev"));
    CHECK_FALSE(agent.uses_status_tunnel());
}

TEST_CASE("Moonraker webcam selection skips disabled webcams and prefers the first enabled one",
          "[MoonrakerPrinterAgent]")
{
    const auto response = nlohmann::json::parse(R"({
        "result": { "webcams": [
            { "name": "disabled", "enabled": false, "stream_url": "http://192.168.1.9:8080/stream" },
            { "name": "enabled",  "enabled": true,  "stream_url": "http://192.168.1.9:8080/stream" }
        ]}
    })");

    MoonrakerWebcamSelection selection;
    REQUIRE(moonraker_parse_webcam_list(response, "http://192.168.1.9:7125", selection));
    CHECK(selection.name == "enabled");
    CHECK(selection.url == "http://192.168.1.9:8080/stream");
    CHECK(selection.mode == CameraStreamMode::http);
    CHECK(selection.error.empty());
}

TEST_CASE("Moonraker webcam selection resolves relative URLs, maps rtsp, and rejects other schemes",
          "[MoonrakerPrinterAgent]")
{
    const auto relative = nlohmann::json::parse(R"({
        "result": { "webcams": [ { "name": "cam", "snapshot_url": "/webcam/?action=snapshot" } ] }
    })");
    MoonrakerWebcamSelection rel;
    REQUIRE(moonraker_parse_webcam_list(relative, "http://192.168.1.9:7125", rel));
    // Relative URLs use the printer web root, without the Moonraker API port.
    CHECK(rel.url == "http://192.168.1.9/webcam/?action=snapshot");
    CHECK(rel.mode == CameraStreamMode::http_snapshot);

    const auto rtsp = nlohmann::json::parse(R"({
        "result": { "webcams": [ { "name": "cam", "stream_url": "rtsp://192.168.1.9:554/live" } ] }
    })");
    MoonrakerWebcamSelection rt;
    REQUIRE(moonraker_parse_webcam_list(rtsp, "http://192.168.1.9:7125", rt));
    CHECK(rt.mode == CameraStreamMode::rtsp);

    const auto unsupported = nlohmann::json::parse(R"({
        "result": { "webcams": [ { "name": "cam", "stream_url": "weird://host/x" } ] }
    })");
    MoonrakerWebcamSelection bad;
    CHECK_FALSE(moonraker_parse_webcam_list(unsupported, "http://192.168.1.9:7125", bad));
    CHECK(bad.error == "Unsupported webcam URL");
}

TEST_CASE("Moonraker webcam selection reports no webcam and malformed structure", "[MoonrakerPrinterAgent]")
{
    const auto empty = nlohmann::json::parse(R"({ "result": { "webcams": [] } })");
    MoonrakerWebcamSelection none;
    CHECK_FALSE(moonraker_parse_webcam_list(empty, "http://host:7125", none));
    CHECK(none.error == "No enabled webcam");

    const auto disabled_only = nlohmann::json::parse(R"({
        "result": { "webcams": [ { "name": "disabled", "enabled": false, "stream_url": "http://host/stream" } ] }
    })");
    MoonrakerWebcamSelection off;
    CHECK_FALSE(moonraker_parse_webcam_list(disabled_only, "http://host:7125", off));

    const auto malformed = nlohmann::json::parse(R"({ "result": { "nope": 1 } })");
    MoonrakerWebcamSelection shape;
    CHECK_FALSE(moonraker_parse_webcam_list(malformed, "http://host:7125", shape));
    CHECK(shape.error == "Unexpected JSON structure");
}

// ===========================================================================
// UNIT - handle_request's not-supported default.
// The agent is the only thing that knows what it can translate, so an untranslated
// command has to say so instead of returning success and letting the UI believe the
// control worked. Guards the inverse too: a pushall asks for a report, while a start
// has no Moonraker equivalent and is reported as unsupported. The keepalive timer
// repeats the pushall, so it must stay a success or it would raise a dialog on a
// timer. Only branches that touch neither the network nor wx are exercised.
// ===========================================================================
TEST_CASE("Moonraker reports untranslated commands as not supported", "[MoonrakerPrinterAgent]")
{
    MoonrakerPrinterAgent agent("");

    CHECK(agent.send_message("dev", R"({"print":{"command":"ams_change_filament"}})", 0, 0) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.send_message("dev", R"({"system":{"command":"set_door_stat"}})", 0, 0) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(agent.send_message("dev", R"({"xcam":{"command":"xcam_control_set"}})", 0, 0) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);

    CHECK(agent.send_message("dev", R"({"pushing":{"command":"pushall"}})", 0, 0) == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.send_message("dev", R"({"pushing":{"command":"start"}})", 0, 0) ==
          ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);

    // why: malformed input is a different failure than an untranslated command, and the
    // default must not swallow it into a misleading not-supported verdict.
    CHECK(agent.send_message("dev", "{not json", 0, 0) == BAMBU_NETWORK_ERR_INVALID_RESULT);
}

// why: IPrinterAgent::fetch_filament_info is the single virtual hook derived agents override.
// Pull-mode overrides must be synchronous (the caller reads DevFilaSystem as soon as it
// returns), but subscription overrides may be fire-and-forget: QidiPrinterAgent/Snapmaker
// spawn a detached thread when asked for subscription updates. QidiPrinterAgent is `final`,
// so this probes the subscription contract with a controllable double instead.
TEST_CASE("a fire-and-forget subscription fetch is not waited on by the caller",
          "[MoonrakerPrinterAgent]")
{
    class RecordingAgent : public Slic3r::MoonrakerPrinterAgent
    {
    public:
        explicit RecordingAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir)) {}

        // Shared so the detached proxy fetch never touches `this`: a throwing REQUIRE
        // then cannot leave it dereferencing a destroyed agent.
        std::shared_ptr<std::atomic<bool>>  invoked{std::make_shared<std::atomic<bool>>(false)};
        std::shared_ptr<std::promise<void>> release_gate{std::make_shared<std::promise<void>>()};
        std::shared_ptr<std::promise<void>> done_promise{std::make_shared<std::promise<void>>()};

        bool fetch_filament_info(std::string /*dev_id*/, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override
        {
            // Only the subscription path is allowed to be fire-and-forget.
            if (sync_mode != FilamentSyncMode::subscription)
                return true;

            auto invoked_p      = invoked;
            auto release_gate_p = release_gate;
            auto done_promise_p = done_promise;
            std::thread([invoked_p, release_gate_p, done_promise_p]() {
                invoked_p->store(true);
                // Block here until the test explicitly releases us, proving the caller
                // (fetch_filament_info) does not wait for this to run.
                release_gate_p->get_future().wait();
                done_promise_p->set_value();
            }).detach();
            return true;
        }
    };

    auto agent = std::make_shared<RecordingAgent>(std::string{});
    auto done_future = agent->done_promise->get_future();
    ScopedPromiseRelease release_gate_guard{agent->release_gate};

    bool immediate_result = agent->fetch_filament_info("test-dev", FilamentSyncMode::subscription);

    // fetch_filament_info must return before its background work completes — prove
    // it by confirming the background call is still blocked on the gate right now.
    REQUIRE(immediate_result == true);
    REQUIRE(done_future.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);

    // Now let the background call finish and confirm it actually ran (polymorphic dispatch).
    agent->release_gate->set_value();
    REQUIRE(done_future.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    REQUIRE(agent->invoked->load() == true);
}

namespace {

// Globals so a parked proxy fetch thread never dereferences a freed agent.
std::atomic<int>  g_deferred_fetch_running{0};
std::atomic<bool> g_deferred_destroy_returned{false};

// Releases the given gates, then joins on scope exit: so a throwing REQUIRE cannot leave
// the thread blocked (deadlocking the join) or let it std::terminate.
class ScopedJoiner
{
public:
    ScopedJoiner(std::thread& t, std::shared_ptr<std::promise<void>> gate1, std::shared_ptr<std::promise<void>> gate2)
        : m_thread(t), m_gates{std::move(gate1), std::move(gate2)}
    {}
    ~ScopedJoiner()
    {
        for (auto& gate : m_gates) {
            if (gate) {
                try {
                    gate->set_value();
                } catch (...) {
                    // promise already satisfied
                }
            }
        }
        if (m_thread.joinable()) m_thread.join();
    }
    ScopedJoiner(const ScopedJoiner&) = delete;
    ScopedJoiner& operator=(const ScopedJoiner&) = delete;

private:
    std::thread&                        m_thread;
    std::shared_ptr<std::promise<void>> m_gates[2];
};

// A fetch that parks before touching the in-flight counter, so teardown's wait can
// observe zero first.
class DeferredFetchAgent : public MoonrakerPrinterAgent
{
public:
    explicit DeferredFetchAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir)) {}

    // Shared so a parked proxy fetch can never outlive the stack that owns it.
    std::shared_ptr<std::promise<void>> entered{std::make_shared<std::promise<void>>()};
    std::shared_ptr<std::promise<void>> allow_fetch{std::make_shared<std::promise<void>>()};
    std::shared_ptr<std::promise<void>> allow_finish{std::make_shared<std::promise<void>>()};
    std::shared_ptr<std::promise<void>> running{std::make_shared<std::promise<void>>()};

    // Runs the callable on the command worker, which teardown joins.
    void post(std::function<void()> fn) { enqueue_command(std::move(fn)); }

    bool fetch_filament_info(std::string /*dev_id*/, FilamentSyncMode /*sync_mode*/ = FilamentSyncMode::pull) override
    {
        // Resumes after ~DeferredFetchAgent destroyed these members; snapshot up front.
        auto entered_p      = entered;
        auto allow_fetch_p  = allow_fetch;
        auto allow_finish_p = allow_finish;
        auto running_p      = running;

        entered_p->set_value();
        allow_fetch_p->get_future().wait();

        filament_fetch_in_flight.fetch_add(1, std::memory_order_relaxed);
        std::thread([this, finish = std::move(allow_finish_p), running = std::move(running_p)] {
            struct InFlightGuard
            {
                MoonrakerPrinterAgent& owner;
                ~InFlightGuard() { owner.release_fetch_slot(); }
            } guard{*this};

            g_deferred_fetch_running.fetch_add(1, std::memory_order_relaxed);
            running->set_value();
            finish->get_future().wait();
            g_deferred_fetch_running.fetch_sub(1, std::memory_order_relaxed);
        }).detach();
        return true;
    }
};

} // namespace

// REGRESSION - teardown must not return while a fetch it started is in flight.
// The command worker parks a fetch before it reserves the in-flight slot, forcing
// the "wait already observed zero" interleaving deterministically.
TEST_CASE("an agent's destruction waits for a fetch started by its worker during teardown",
          "[MoonrakerPrinterAgent][Regression]")
{
    g_deferred_fetch_running.store(0);
    g_deferred_destroy_returned.store(false);

    auto agent        = std::make_shared<DeferredFetchAgent>(std::string{});
    auto entered      = agent->entered;
    auto allow_fetch  = agent->allow_fetch;
    auto allow_finish = agent->allow_finish;
    auto running      = agent->running;

    // Safety net for the pre-destroyer failure paths: release both gates before the
    // agent is destroyed (declared after it, so destroyed before it).
    ScopedPromiseRelease release_finish{allow_finish};
    ScopedPromiseRelease release_fetch{allow_fetch};

    // Park a fetch inside the command worker while the agent is still complete.
    agent->post([ptr = agent.get()] { ptr->fetch_filament_info("dev", FilamentSyncMode::pull); });
    REQUIRE(entered->get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);

    // Destroy on another thread so this one can drive the parked fetch.
    std::thread destroyer([owned = std::move(agent)]() mutable {
        owned.reset();
        g_deferred_destroy_returned.store(true);
    });
    // Releases both gates before joining, so a failing REQUIRE cannot deadlock the join.
    ScopedJoiner join_destroyer{destroyer, allow_fetch, allow_finish};

    // Let the worker reserve the in-flight slot and spawn its fetch, then wait until it
    // is genuinely parked (no polling).
    allow_fetch->set_value();
    REQUIRE(running->get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    REQUIRE(g_deferred_fetch_running.load() == 1);

    // A correct teardown cannot return while the fetch is parked; give a buggy one time.
    for (int i = 0; i < 200 && !g_deferred_destroy_returned.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    if (g_deferred_destroy_returned.load()) {
        // Bug: teardown returned with a fetch still running. Don't release allow_finish.
        CHECK(g_deferred_fetch_running.load() == 0);
        return;
    }

    // Fixed order: destruction is still blocked on the in-flight fetch.
    allow_finish->set_value();
    destroyer.join();
    CHECK(g_deferred_destroy_returned.load());
    CHECK(g_deferred_fetch_running.load() == 0);
}

TEST_CASE("Only Y turns on a printer that is not CoreXY and Z goes out as given", "[PrinterAgent]")
{
    class RecordingAgent : public BBLPrinterAgent
    {
    public:
        nlohmann::json print; // of the last command sent

        int send_message_to_printer(std::string /*dev_id*/, std::string json_str, int /*qos*/, int /*flag*/) override
        {
            print = nlohmann::json::parse(json_str).at("print");
            return BAMBU_NETWORK_SUCCESS;
        }
    };
    RecordingAgent agent;

    const auto [axis, is_core_xy, sign] = GENERATE(table<std::string, bool, int>({
        {"Z", false, 1},
        {"Z", true, 1},
        {"Y", false, -1},
        {"Y", true, 1},
        {"X", false, 1},
    }));
    CAPTURE(axis, is_core_xy);
    const std::string move = "G1 " + axis + (sign > 0 ? "10.0" : "-10.0") + " F900";

    REQUIRE(agent.command_axis_control("dev", axis, 1.0, 10.0, 900, is_core_xy, true, 1, true) == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.print.at("dir") == sign);

    REQUIRE(agent.command_axis_control("dev", axis, 1.0, 10.0, 900, is_core_xy, false, 2, true) == BAMBU_NETWORK_SUCCESS);
    CHECK_THAT(agent.print.at("param").get<std::string>(), Catch::Matchers::ContainsSubstring(move));

    // What an agent sends that does not have a form of its own.
    REQUIRE(agent.IPrinterAgent::command_axis_control("dev", axis, 1.0, 10.0, 900, is_core_xy, false, 3, true) == BAMBU_NETWORK_SUCCESS);
    CHECK_THAT(agent.print.at("param").get<std::string>(), Catch::Matchers::ContainsSubstring(move));
}

TEST_CASE("Bambu-only legacy commands are built by the Bambu agent", "[PrinterAgent]")
{
    class RecordingAgent : public BBLPrinterAgent
    {
    public:
        nlohmann::json sent;
        int            qos = 0;

        int send_message_to_printer(std::string /*dev_id*/, std::string json_str, int sent_qos, int /*flag*/) override
        {
            sent = nlohmann::json::parse(json_str);
            qos  = sent_qos;
            return BAMBU_NETWORK_SUCCESS;
        }
    };
    RecordingAgent agent;

    nlohmann::json request;
    REQUIRE(agent.command_ams_switch_firmware("dev", 1, 7, true, &request) == BAMBU_NETWORK_SUCCESS);
    CHECK(request == nlohmann::json{{"upgrade", {{"command", "mc_for_ams_firmware_upgrade"}, {"sequence_id", "7"},
                                                {"src_id", 1}, {"id", 1}}}});
    CHECK(agent.sent == request);

    REQUIRE(agent.command_ack_proceed("dev", nlohmann::json{{"command", "pause"}, {"err_index", 3}}, true) == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.sent.at("print").at("command") == "pause");
    CHECK(agent.sent.at("print").at("err_code") == 0);
    CHECK(agent.sent.at("print").at("err_ignored") == nlohmann::json::array({3}));
    CHECK(agent.sent.at("print").at("rm_idx") == nlohmann::json::array({{{"idx", 3}, {"mode", 0}}}));
    CHECK(agent.sent.at("print").contains("sequence_id"));
    CHECK(agent.command_ack_proceed("dev", nlohmann::json{{"err_index", 3}}, true) == -1);
    CHECK(agent.command_ack_proceed("dev", nlohmann::json(), true) == -1);

    REQUIRE(agent.command_dont_remind_next_time("dev", nlohmann::json{{"command", "pause"}, {"err_index", 3}}, true) ==
            BAMBU_NETWORK_SUCCESS);
    CHECK(agent.sent.at("print").at("command") == "pause");
    CHECK(agent.sent.at("print").at("err_ignored") == nlohmann::json::array({3}));
    CHECK(agent.sent.at("print").at("rm_idx") == nlohmann::json::array({{{"idx", 3}, {"mode", 1}}}));
    CHECK(agent.qos == 1);

    nlohmann::json mapping;
    mapping["group_info"] = nlohmann::json::array({{{"id", 0}, {"ext", 1}, {"dia", 0.5}, {"vol", "Standard"}}});
    mapping["version"]    = 1;
    REQUIRE(agent.command_get_auto_nozzle_mapping("dev", mapping, 9, true) == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.sent.at("print").at("command") == "get_auto_nozzle_mapping");
    CHECK(agent.sent.at("print").at("sequence_id") == "9");
    CHECK(agent.sent.at("print").at("version") == 1);
    CHECK(agent.sent.at("print").at("group_info") == nlohmann::json::array({{{"id", 0}, {"ext", 1}, {"dia", 0.5}, {"vol", "Standard"}}}));
}

// ===========================================================================
// UNIT - printer-agent registry duplicate handling.
// Confirms a duplicate agent id is rejected so a plugin cannot shadow a built-in
// or previously registered agent.
// ===========================================================================
TEST_CASE("printer-agent registry register / lookup / duplicate-reject", "[PrinterAgent]")
{
    // why: the registry is process-global state shared by the test binary, and
    // Catch2 may run cases in any order. Use an id that cannot collide with
    // built-ins or other cases. Avoid SECTIONs because each section re-runs the
    // body and would register the same id twice.
    const std::string id = "orca-test::registry-probe-7f3a";
    auto stub_factory = [](std::shared_ptr<ICloudServiceAgent>, const std::string&)
        -> std::shared_ptr<IPrinterAgent> { return nullptr; };

    REQUIRE_FALSE(NetworkAgentFactory::is_printer_agent_registered(id));

    REQUIRE(NetworkAgentFactory::register_printer_agent(id, "Registry Probe", stub_factory));
    REQUIRE(NetworkAgentFactory::is_printer_agent_registered(id));

    // Re-registering the same id is rejected and does not replace the entry.
    REQUIRE_FALSE(NetworkAgentFactory::register_printer_agent(id, "Impostor", stub_factory));

    // The first registration's display name survives the rejected duplicate.
    const PrinterAgentInfo* info = NetworkAgentFactory::get_printer_agent_info(id);
    REQUIRE(info != nullptr);
    CHECK(info->display_name == "Registry Probe");

    // It appears exactly once in the UI-population list.
    auto agents = NetworkAgentFactory::get_registered_printer_agents();
    int  count  = 0;
    for (const auto& a : agents)
        if (a.id == id)
            ++count;
    CHECK(count == 1);
}

// ===========================================================================
// INTEGRATION - the orca.printer_agent Python binding surface.
// Boots the embedded interpreter and asserts the C++ to Python contract that
// every printer-agent plugin subclasses. If a binding is renamed or removed,
// plugins fail at runtime even though C++ still compiles.
// ===========================================================================

TEST_CASE("orca.printer_agent binding surface", "[integration][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::module_ orca = import_orca_module();

    REQUIRE(py::hasattr(orca, "printer_agent"));
    py::object pa = orca.attr("printer_agent");

    // The base class every printer-agent plugin subclasses.
    REQUIRE(py::hasattr(pa, "PrinterAgentBase"));
    py::object base = pa.attr("PrinterAgentBase");
    for (const char* method : { "get_agent_info", "initialize_error_lookup", "lookup_error", "connect_printer", "disconnect_printer",
                                "send_message", "send_message_to_printer",
                                "command_ams_refresh_rfid", "command_ams_calibrate",
                                "command_ams_select_tray", "command_start_camera",
                                "command_xyz_abs", "command_auto_leveling", "command_go_home",
                                "command_set_bed", "command_set_nozzle", "command_axis_control",
                                "start_discovery", "bind_detect",
                                "start_print", "get_filament_sync_mode", "tool_display_order",
                                "get_printer_web_url", "get_printer_admin_url" }) {
        CAPTURE(method);
        CHECK(py::hasattr(base, method));
    }

    // AgentInfo value type - the registry identity the host reads (id is the key).
    REQUIRE(py::hasattr(pa, "AgentInfo"));
    py::object info = pa.attr("AgentInfo")("moonraker", "Moonraker", "1.0", "test agent");
    CHECK(info.attr("id").cast<std::string>() == "moonraker");
    CHECK(info.attr("name").cast<std::string>() == "Moonraker");

    // FilamentSyncMode enum the host queries to pick pull vs subscription.
    REQUIRE(py::hasattr(pa, "FilamentSyncMode"));
    py::object mode = pa.attr("FilamentSyncMode");
    CHECK(py::hasattr(mode, "Pull"));
    CHECK(py::hasattr(mode, "Subscription"));
    CHECK(py::hasattr(mode, "None_"));

    REQUIRE(py::hasattr(pa, "CameraStreamMode"));
    py::object camera_mode = pa.attr("CameraStreamMode");
    CHECK(py::hasattr(camera_mode, "HTTPS"));
    CHECK_FALSE(py::hasattr(camera_mode, "WebRTC"));

    REQUIRE(py::hasattr(pa, "PrinterErrorKind"));
    py::object error_kind = pa.attr("PrinterErrorKind");
    CHECK(py::hasattr(error_kind, "HMS"));
    CHECK(py::hasattr(error_kind, "Dialog"));

    REQUIRE(py::hasattr(pa, "PrinterErrorQuery"));
    py::object error_query = pa.attr("PrinterErrorQuery")();
    CHECK(py::hasattr(error_query, "allow_network"));

    REQUIRE(py::hasattr(pa, "PrinterErrorInfo"));
    py::object error_info = pa.attr("PrinterErrorInfo")();
    CHECK(py::hasattr(error_info, "message"));
    CHECK(py::hasattr(error_info, "buttons"));
    CHECK(py::hasattr(error_info, "wiki_url"));

    // Plugin-type enum exposed at module root (host reads it without the GIL).
    CHECK(py::hasattr(orca, "PluginType"));
}

// ===========================================================================
// INTEGRATION - plugin-registration API and discovery-context guards.
// These are the symbols every plugin package uses: the @orca.plugin decorator,
// orca.base, orca.register_capability, and the capability base modules. Checking
// them in the lightweight embedded-interpreter test catches binding breakage
// before the plugin-loader test needs to run.
// ===========================================================================
TEST_CASE("orca plugin-registration API surface + discovery-context guards", "[integration][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::module_ orca = import_orca_module();

    // Module-level surface every plugin package relies on.
    // note: no "gcode" module here - this branch has no G-code capability module;
    // PostProcessing exists only as a PluginType value.
    for (const char* name : { "plugin", "register_capability", "base", "PythonPluginBase",
                              "PluginType", "PluginResult", "script", "printer_agent", "host" }) {
        CAPTURE(name);
        CHECK(py::hasattr(orca, name));
    }

    // Plugin package base and capability base contract.
    CHECK(py::hasattr(orca.attr("base"), "register_capabilities"));
    py::object cap_base = orca.attr("PythonPluginBase");
    for (const char* method : { "get_name", "get_type", "on_load", "on_unload" }) {
        CAPTURE(method);
        CHECK(py::hasattr(cap_base, method));
    }

    // The script capability module exposes its own base class.
    CHECK(py::hasattr(orca.attr("script"), "ScriptPluginCapabilityBase"));

    // PluginType enum carries the values that route a capability, including PrinterConnection.
    // note: no PostProcessing value on this branch's binding.
    py::object types = orca.attr("PluginType");
    for (const char* value : { "PrinterConnection", "Script" }) {
        CAPTURE(value);
        CHECK(py::hasattr(types, value));
    }

    // note: this is testing behavior, not normal plugin loading.
    // These APIs should only work while Orca is actively loading a plugin.
    try {
        // Calls Python's orca.register_capability(0) from C++.
        // 0 is intentionally bogus. The important part is that there is no active
        // plugin load context, so the function should reject the call immediately.
        orca.attr("register_capability")(py::int_(0));

        // If the call above does NOT throw, the test fails here.
        FAIL("register_capability outside discovery context must raise");
    } catch (const py::error_already_set& error) {
        // pybind11 wraps Python exceptions as py::error_already_set.
        // This checks the Python exception type is ValueError.
        CHECK(error.matches(PyExc_ValueError));
    }

    try {
        // This is the function behind @orca.plugin.
        // Same logic as above.
        orca.attr("plugin")(py::int_(0));

        FAIL("@orca.plugin outside discovery context must raise");
    } catch (const py::error_already_set& error) {
        CHECK(error.matches(PyExc_ValueError));
    }
}
