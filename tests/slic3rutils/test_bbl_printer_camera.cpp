#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>
#include <variant>

#include "slic3r/Utils/BBLCameraBackend.hpp"
#include "slic3r/Utils/BBLPrinterAgent.hpp"
#include "slic3r/Utils/CameraStream.hpp"
#include "slic3r/Utils/PrinterNetworkTypes.hpp"

using namespace Slic3r;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;

namespace {

CameraDeviceSnapshot make_snapshot()
{
    CameraDeviceSnapshot snapshot;
    snapshot.attached    = true;
    snapshot.dev_id      = "test-device";
    snapshot.address     = "192.0.2.10";
    snapshot.access_code = "test-code";
    snapshot.firmware    = "01.02.03.04";
    snapshot.local       = LVL_Local;
    snapshot.remote      = LVR_None;
    snapshot.has_camera  = true;
    snapshot.info_ready  = true;
    snapshot.has_push    = true;
    return snapshot;
}

CameraOpenOptions make_options()
{
    CameraOpenOptions options;
    options.purpose        = CameraPurpose::Playback;
    options.enabled        = true;
    options.exists         = true;
    options.client_id      = "client-id";
    options.client_version = "1.2.3";
    options.refresh_url    = "https://refresh.example/url";
    return options;
}

CameraFailure failure_from(const CameraPlan& plan)
{
    REQUIRE(std::holds_alternative<CameraFailure>(plan));
    return std::get<CameraFailure>(plan);
}

CameraFailure failure_from(const CameraResult& result)
{
    REQUIRE(std::holds_alternative<CameraFailure>(result));
    return std::get<CameraFailure>(result);
}

std::string target_url_from(const CameraPlan& plan)
{
    REQUIRE(std::holds_alternative<CameraTarget>(plan));
    return std::get<CameraTarget>(plan).url;
}

CameraCloudLookup cloud_lookup_from(const CameraPlan& plan)
{
    REQUIRE(std::holds_alternative<CameraCloudLookup>(plan));
    return std::get<CameraCloudLookup>(plan);
}

void check_local_playback_url_parameters(const std::string& url)
{
    CHECK_THAT(url, ContainsSubstring("&device=test-device"));
    CHECK_THAT(url, ContainsSubstring("&net_ver="));
    CHECK_THAT(url, ContainsSubstring("&dev_ver=01.02.03.04"));
    CHECK_THAT(url, ContainsSubstring("&cli_id=client-id"));
    CHECK_THAT(url, ContainsSubstring("&cli_ver=1.2.3"));
}

} // namespace

TEST_CASE("Default camera plans and results are disconnected failures", "[BBLPrinterCamera]")
{
    const CameraPlan plan;
    REQUIRE(std::holds_alternative<CameraFailure>(plan));
    const CameraFailure& plan_failure = std::get<CameraFailure>(plan);
    CHECK(plan_failure.problem == CameraProblem::NotConnected);
    CHECK(plan_failure.code == 0);

    const CameraResult result;
    REQUIRE(std::holds_alternative<CameraFailure>(result));
    const CameraFailure& result_failure = std::get<CameraFailure>(result);
    CHECK(result_failure.problem == CameraProblem::NotConnected);
    CHECK(result_failure.code == 0);
}

TEST_CASE("BBL playback preflight rejects a camera before choosing a transport", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;
    const CameraOpenOptions options = make_options();

    SECTION("An empty device id is not connected")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.dev_id.clear();
        const CameraFailure failure = failure_from(agent.plan_camera_stream(snapshot, options));
        CHECK(failure.problem == CameraProblem::NotConnected);
    }

    SECTION("A disabled camera is not connected")
    {
        CameraOpenOptions disabled = options;
        disabled.enabled = false;
        const CameraFailure failure = failure_from(agent.plan_camera_stream(make_snapshot(), disabled));
        CHECK(failure.problem == CameraProblem::NotConnected);
    }

    SECTION("A busy camera takes precedence over a missing camera")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.busy = true;
        CameraOpenOptions missing = options;
        missing.exists = false;
        const CameraFailure failure = failure_from(agent.plan_camera_stream(snapshot, missing));
        CHECK(failure.problem == CameraProblem::Busy);
    }

    SECTION("A non-busy camera without an existence flag is missing")
    {
        CameraOpenOptions missing = options;
        missing.exists = false;
        const CameraFailure failure = failure_from(agent.plan_camera_stream(make_snapshot(), missing));
        CHECK(failure.problem == CameraProblem::Missing);
    }
}

TEST_CASE("BBL playback builds distinct LAN URLs for local, RTSPS and RTSP cameras", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;
    const CameraOpenOptions options = make_options();

    SECTION("Local camera")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.local = LVL_Local;
        const std::string url = target_url_from(agent.plan_camera_stream(snapshot, options));
        CHECK_THAT(url, StartsWith("bambu:///local/192.0.2.10.?port=6000&user=bblp&passwd=test-code&device=test-device&"));
        check_local_playback_url_parameters(url);
    }

    SECTION("RTSPS camera")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.local = LVL_Rtsps;
        const std::string url = target_url_from(agent.plan_camera_stream(snapshot, options));
        CHECK_THAT(url, StartsWith("bambu:///rtsps___bblp:test-code@192.0.2.10/streaming/live/1?proto=rtsps&device=test-device&"));
        check_local_playback_url_parameters(url);
    }

    SECTION("RTSP camera")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.local = LVL_Rtsp;
        const std::string url = target_url_from(agent.plan_camera_stream(snapshot, options));
        CHECK_THAT(url, StartsWith("bambu:///rtsp___bblp:test-code@192.0.2.10/streaming/live/1?proto=rtsp&device=test-device&"));
        check_local_playback_url_parameters(url);
    }
}

TEST_CASE("BBL playback uses LAN when the printer is LAN-only even with a remote transport available", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;
    CameraDeviceSnapshot snapshot = make_snapshot();
    snapshot.local    = LVL_Rtsp;
    snapshot.lan_only = true;
    snapshot.remote   = LVR_Tutk;

    const std::string url = target_url_from(agent.plan_camera_stream(snapshot, make_options()));
    CHECK_THAT(url, StartsWith("bambu:///rtsp___bblp:test-code@192.0.2.10/streaming/live/1?proto=rtsp&device=test-device&"));
}

TEST_CASE("BBL playback requests the cloud transport when LAN is not used", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;
    const CameraOpenOptions options = make_options();
    const auto [remote, protocol] = GENERATE(table<LiveviewRemote, std::string>({
        {LVR_Tutk, "\"tutk\""},
        {LVR_Agora, "\"agora\""},
        {LVR_TutkAgora, "\"tutk\",\"agora\""},
    }));
    CAPTURE(remote);

    CameraDeviceSnapshot snapshot = make_snapshot();
    snapshot.local    = LVL_Local;
    snapshot.lan_only = false;
    snapshot.remote   = remote;

    const CameraCloudLookup lookup = cloud_lookup_from(agent.plan_camera_stream(snapshot, options));
    CHECK(lookup.request == "test-device|01.02.03.04|" + protocol);
    CHECK(static_cast<bool>(lookup.complete));
}

TEST_CASE("BBL playback rejects an unsupported local camera, disabled LAN and a missing address", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;
    const CameraOpenOptions options = make_options();

    SECTION("No local camera and no remote")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.local  = LVL_None;
        snapshot.remote = LVR_None;
        const CameraFailure failure = failure_from(agent.plan_camera_stream(snapshot, options));
        CHECK(failure.problem == CameraProblem::Firmware);
    }

    SECTION("Disabled local camera and no remote")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.local  = LVL_Disable;
        snapshot.remote = LVR_None;
        const CameraFailure failure = failure_from(agent.plan_camera_stream(snapshot, options));
        CHECK(failure.problem == CameraProblem::LanDisabled);
    }

    SECTION("Supported local camera without an address and no remote")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.local  = LVL_Local;
        snapshot.remote = LVR_None;
        snapshot.address.clear();
        const CameraFailure failure = failure_from(agent.plan_camera_stream(snapshot, options));
        CHECK(failure.problem == CameraProblem::AddressRequired);
        CHECK(failure.code == -1);
        CHECK(failure.attempted_url == "bambu:///local/");
    }
}

TEST_CASE("BBL cloud lookup completion builds a target URL or preserves the failure", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;
    CameraDeviceSnapshot snapshot = make_snapshot();
    snapshot.local    = LVL_Local;
    snapshot.lan_only = false;
    snapshot.remote   = LVR_Tutk;

    const CameraCloudLookup lookup =
        cloud_lookup_from(agent.plan_camera_stream(snapshot, make_options()));
    REQUIRE(static_cast<bool>(lookup.complete));

    const CameraResult success = lookup.complete("bambu:///cloud/stream?token=abc");
    REQUIRE(std::holds_alternative<CameraTarget>(success));
    const std::string url = std::get<CameraTarget>(success).url;
    CHECK_THAT(url, StartsWith("bambu:///cloud/stream?token=abc&device=test-device&net_ver="));
    CHECK_THAT(url, ContainsSubstring("&dev_ver=01.02.03.04&refresh_url=https://refresh.example/url&cli_id=client-id&cli_ver=1.2.3"));

    const CameraFailure empty_failure = failure_from(lookup.complete(""));
    CHECK(empty_failure.problem == CameraProblem::ConnectionFailed);
    CHECK(empty_failure.code == 3);
    CHECK(empty_failure.detail.empty());
    CHECK(empty_failure.attempted_url.empty());

    const CameraFailure invalid_failure = failure_from(lookup.complete("https://not-a-bambu-url"));
    CHECK(invalid_failure.problem == CameraProblem::ConnectionFailed);
    CHECK(invalid_failure.code == 3);
    CHECK(invalid_failure.detail == "https://not-a-bambu-url");

    const CameraFailure coded_failure = failure_from(lookup.complete("denied[7]"));
    CHECK(coded_failure.problem == CameraProblem::ConnectionFailed);
    CHECK(coded_failure.code == 7);
    CHECK(coded_failure.detail == "denied[7]");
}

TEST_CASE("BBL virtual camera LAN URLs omit playback parameters and skip the playback preflight", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;

    SECTION("Disabled, missing and busy playback options still yield a LAN URL")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.busy    = true;
        snapshot.lan_only = true;
        snapshot.remote  = LVR_Tutk;

        CameraOpenOptions options = make_options();
        options.purpose = CameraPurpose::VirtualCamera;
        options.enabled = false;
        options.exists  = false;

        const std::string url = target_url_from(agent.plan_camera_stream(snapshot, options));
        CHECK_THAT(url, StartsWith("bambu:///local/192.0.2.10.?port=6000&user=bblp&passwd=test-code&device=test-device&"));
        CHECK_THAT(url, ContainsSubstring("&dev_ver=01.02.03.04"));
        CHECK(url.find("&net_ver=") == std::string::npos);
        CHECK(url.find("&cli_id=") == std::string::npos);
        CHECK(url.find("&cli_ver=") == std::string::npos);
    }

    SECTION("An empty device id still yields a LAN URL")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.dev_id   = "";
        snapshot.lan_only = true;

        CameraOpenOptions options = make_options();
        options.purpose = CameraPurpose::VirtualCamera;
        options.enabled = false;
        options.exists  = false;

        const std::string url = target_url_from(agent.plan_camera_stream(snapshot, options));
        CHECK_THAT(url, StartsWith("bambu:///local/192.0.2.10.?port=6000&user=bblp&passwd=test-code&device=&dev_ver=01.02.03.04"));
        CHECK(url.find("&net_ver=") == std::string::npos);
    }
}

TEST_CASE("BBL virtual camera falls back to the cloud even when remote transport is unavailable", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;
    CameraOpenOptions options = make_options();
    options.purpose = CameraPurpose::VirtualCamera;

    SECTION("Unsupported local camera and no remote")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.local  = LVL_None;
        snapshot.remote = LVR_None;

        const CameraCloudLookup lookup = cloud_lookup_from(agent.plan_camera_stream(snapshot, options));
        CHECK(lookup.request == "test-device|01.02.03.04|");
        CHECK(static_cast<bool>(lookup.complete));
    }

    SECTION("Supported local camera without an address and no remote")
    {
        CameraDeviceSnapshot snapshot = make_snapshot();
        snapshot.local  = LVL_Local;
        snapshot.remote = LVR_None;
        snapshot.address.clear();

        const CameraCloudLookup lookup = cloud_lookup_from(agent.plan_camera_stream(snapshot, options));
        CHECK(lookup.request == "test-device|01.02.03.04|");
        REQUIRE(static_cast<bool>(lookup.complete));
        const CameraResult result = lookup.complete("bambu:///virtual/stream");
        REQUIRE(std::holds_alternative<CameraTarget>(result));
        CHECK_THAT(std::get<CameraTarget>(result).url,
                   StartsWith("bambu:///virtual/stream&device=test-device&net_ver="));
    }
}

TEST_CASE("A Bambu report with an ipcam stream URL uses the reported mode and direct URL", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;
    const auto [stream_url, expected_mode] = GENERATE(table<std::string, CameraStreamMode>({
        {"http://192.0.2.10/stream", CameraStreamMode::http},
        {"https://192.0.2.10/stream", CameraStreamMode::https},
        {"rtsp://192.0.2.10:8554/live", CameraStreamMode::rtsp},
        {"rtsps://192.0.2.10:322/live", CameraStreamMode::rtsp},
    }));
    CAPTURE(stream_url, expected_mode);

    const std::string report = R"({"print":{"command":"push_status","msg":0,"ipcam":{"stream_url":")" +
                               stream_url + R"("}}})";
    const BambuToOpcpAdapter::IngestResult result = agent.ingest_opcp("reported-camera", "lan", report);
    CHECK(result.status == 0);
    CHECK(result.accepted);
    for (const std::string& envelope : result.envelopes)
        CHECK(envelope.find("stream_url") == std::string::npos);

    CHECK(agent.get_camera_stream_mode() == expected_mode);
    CHECK(agent.get_camera_url() == stream_url);

    CameraDeviceSnapshot snapshot;
    snapshot.attached = true;
    snapshot.dev_id   = "reported-camera";
    const CameraDescriptor descriptor = agent.describe_camera(agent.get_camera_stream_mode(), snapshot);
    CHECK(descriptor.exists);
    CHECK(descriptor.enabled);
    CHECK(descriptor.url == stream_url);
    CHECK(descriptor.backend_id.empty());
    CHECK_FALSE(descriptor.backend_id == BBL_CAMERA_BACKEND_ID);
}

TEST_CASE("BBL camera description requests the tunnel when no stream mode is reported", "[BBLPrinterCamera]")
{
    BBLPrinterAgent agent;
    CHECK(agent.camera_acquisition() == CameraAcquisition::Requested);
    CHECK(std::string(BBL_CAMERA_BACKEND_ID) == "bambu.tunnel");

    SECTION("Requested camera reports existence and enablement from snapshot fields")
    {
        CameraDeviceSnapshot snapshot;
        snapshot.attached   = true;
        snapshot.has_camera = true;
        snapshot.info_ready = true;
        snapshot.has_push   = true;

        const CameraDescriptor descriptor = agent.describe_camera(CameraStreamMode::none, snapshot);
        CHECK(descriptor.exists);
        CHECK(descriptor.enabled);
        CHECK(descriptor.backend_id == BBL_CAMERA_BACKEND_ID);
    }

    SECTION("Unattached snapshot is neither present nor enabled")
    {
        CameraDeviceSnapshot snapshot;
        snapshot.has_camera = true;
        snapshot.info_ready = true;
        snapshot.has_push   = true;

        const CameraDescriptor descriptor = agent.describe_camera(CameraStreamMode::none, snapshot);
        CHECK_FALSE(descriptor.exists);
        CHECK_FALSE(descriptor.enabled);
        CHECK(descriptor.backend_id == BBL_CAMERA_BACKEND_ID);
    }

    SECTION("Existence and enablement come from separate snapshot fields")
    {
        CameraDeviceSnapshot snapshot;
        snapshot.attached   = true;
        snapshot.has_camera = false;
        snapshot.info_ready = true;
        snapshot.has_push   = true;
        const CameraDescriptor no_camera = agent.describe_camera(CameraStreamMode::none, snapshot);
        CHECK_FALSE(no_camera.exists);
        CHECK(no_camera.enabled);

        snapshot.has_camera = true;
        snapshot.info_ready = false;
        const CameraDescriptor not_ready = agent.describe_camera(CameraStreamMode::none, snapshot);
        CHECK(not_ready.exists);
        CHECK_FALSE(not_ready.enabled);

        snapshot.info_ready = true;
        snapshot.has_push   = false;
        const CameraDescriptor not_pushing = agent.describe_camera(CameraStreamMode::none, snapshot);
        CHECK(not_pushing.exists);
        CHECK_FALSE(not_pushing.enabled);
    }

    SECTION("Concrete reported modes do not use the tunnel backend")
    {
        CameraDeviceSnapshot snapshot;
        snapshot.attached = true;

        const CameraDescriptor webcam = agent.describe_camera(CameraStreamMode::webrtc, snapshot);
        CHECK(webcam.exists);
        CHECK(webcam.enabled);
        CHECK(webcam.backend_id.empty());

        const CameraDescriptor reported_http = agent.describe_camera(CameraStreamMode::http, snapshot);
        CHECK_FALSE(reported_http.exists);
        CHECK_FALSE(reported_http.enabled);
        CHECK(reported_http.url.empty());
        CHECK(reported_http.backend_id.empty());
    }
}
