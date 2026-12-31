#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <utility>

#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/Printer/CameraSource.hpp"
#include "slic3r/Utils/CameraStream.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/PrinterNetworkTypes.hpp"

using namespace Slic3r;

namespace {

void populate_camera_machine(MachineObject& machine)
{
    machine.set_access_code("test-code", false);
    machine.has_ipcam           = true;
    machine.dev_connection_type = "lan";
    machine.liveview_local      = LVL_Local;
    machine.liveview_remote     = LVR_Tutk;
    machine.tutk_state          = "connected";
    machine.printer_type        = "BL-P001";
    machine.m_push_count        = 2;
    machine.m_full_msg_count    = 1;
    machine.last_push_time      = std::chrono::system_clock::now();

    DevFirmwareVersionInfo ota;
    ota.name   = "ota";
    ota.sw_ver = "01.02.03.04";
    machine.module_vers["ota"] = ota;
}

} // namespace

TEST_CASE("A null machine has an empty camera snapshot", "[CameraSource]")
{
    const CameraAcquisition acquisition = GENERATE(CameraAcquisition::Requested, CameraAcquisition::Reported);
    const CameraDeviceSnapshot snapshot = Slic3r::GUI::capture_camera_snapshot(nullptr, acquisition);

    CHECK_FALSE(snapshot.attached);
    CHECK(snapshot.dev_id.empty());
    CHECK_FALSE(snapshot.info_ready);
    CHECK_FALSE(snapshot.has_push);
    CHECK_FALSE(snapshot.has_camera);
    CHECK_FALSE(snapshot.busy);
    CHECK_FALSE(snapshot.lan_only);
    CHECK(snapshot.address.empty());
    CHECK(snapshot.access_code.empty());
    CHECK(snapshot.firmware.empty());
    CHECK(snapshot.series.empty());
    CHECK(snapshot.local == LVL_None);
    CHECK(snapshot.remote == LVR_None);
    CHECK(snapshot.tutk_state.empty());
}

TEST_CASE("Requested camera capture reads the machine's private transport fields", "[CameraSource]")
{
    MachineObject machine(nullptr, nullptr, "test", "camera-a", "192.0.2.10");
    populate_camera_machine(machine);

    const std::string expected_series = DevPrinterConfigUtil::get_printer_series_str(machine.printer_type);
    const CameraDeviceSnapshot snapshot =
        Slic3r::GUI::capture_camera_snapshot(&machine, CameraAcquisition::Requested);

    CHECK(snapshot.attached);
    CHECK(snapshot.dev_id == "camera-a");
    CHECK(snapshot.has_camera);
    CHECK(snapshot.firmware == "01.02.03.04");
    CHECK(snapshot.lan_only);
    CHECK(snapshot.local == LVL_Local);
    CHECK(snapshot.remote == LVR_Tutk);
    CHECK(snapshot.address == "192.0.2.10");
    CHECK(snapshot.access_code == "test-code");
    CHECK(snapshot.tutk_state == "connected");
    CHECK(snapshot.series == expected_series);
    CHECK(snapshot.info_ready);
    CHECK(snapshot.has_push);
    CHECK_FALSE(snapshot.busy);
}

TEST_CASE("Requested camera capture reads the busy camera state", "[CameraSource]")
{
    MachineObject machine(nullptr, nullptr, "test", "camera-a", "192.0.2.10");
    machine.print_status = "PREPARE";

    const CameraDeviceSnapshot snapshot =
        Slic3r::GUI::capture_camera_snapshot(&machine, CameraAcquisition::Requested);

    CHECK(snapshot.busy);
}

TEST_CASE("Requested camera capture uses the effective remote transport", "[CameraSource]")
{
    MachineObject machine(nullptr, nullptr, "test", "camera-a", "192.0.2.10");

    SECTION("Agora support promotes a Tutk remote")
    {
        machine.liveview_remote = LVR_Tutk;
        machine.is_support_agora = true;
        const CameraDeviceSnapshot snapshot =
            Slic3r::GUI::capture_camera_snapshot(&machine, CameraAcquisition::Requested);
        CHECK(snapshot.remote == LVR_TutkAgora);
    }

    SECTION("Agora support fills in an empty remote")
    {
        machine.liveview_remote = LVR_None;
        machine.is_support_agora = true;
        const CameraDeviceSnapshot snapshot =
            Slic3r::GUI::capture_camera_snapshot(&machine, CameraAcquisition::Requested);
        CHECK(snapshot.remote == LVR_Agora);
    }
}

TEST_CASE("Reported camera capture keeps only the device identity", "[CameraSource]")
{
    MachineObject machine(nullptr, nullptr, "test", "camera-a", "192.0.2.10");
    populate_camera_machine(machine);

    const CameraDeviceSnapshot snapshot =
        Slic3r::GUI::capture_camera_snapshot(&machine, CameraAcquisition::Reported);

    CHECK(snapshot.attached);
    CHECK(snapshot.dev_id == "camera-a");
    CHECK_FALSE(snapshot.info_ready);
    CHECK_FALSE(snapshot.has_push);
    CHECK_FALSE(snapshot.has_camera);
    CHECK_FALSE(snapshot.busy);
    CHECK_FALSE(snapshot.lan_only);
    CHECK(snapshot.address.empty());
    CHECK(snapshot.access_code.empty());
    CHECK(snapshot.firmware.empty());
    CHECK(snapshot.series.empty());
    CHECK(snapshot.local == LVL_None);
    CHECK(snapshot.remote == LVR_None);
    CHECK(snapshot.tutk_state.empty());
}

TEST_CASE("Replacing a populated snapshot with a reported capture clears transport fields", "[CameraSource]")
{
    MachineObject machine(nullptr, nullptr, "test", "camera-a", "192.0.2.10");
    populate_camera_machine(machine);

    CameraDeviceSnapshot snapshot = Slic3r::GUI::capture_camera_snapshot(&machine, CameraAcquisition::Requested);
    REQUIRE(snapshot.attached);
    REQUIRE_FALSE(snapshot.address.empty());
    REQUIRE_FALSE(snapshot.access_code.empty());
    REQUIRE(snapshot.local == LVL_Local);
    REQUIRE(snapshot.remote == LVR_Tutk);

    snapshot = Slic3r::GUI::capture_camera_snapshot(&machine, CameraAcquisition::Reported);

    CHECK(snapshot.attached);
    CHECK(snapshot.dev_id == "camera-a");
    CHECK(snapshot.address.empty());
    CHECK(snapshot.access_code.empty());
    CHECK(snapshot.firmware.empty());
    CHECK(snapshot.series.empty());
    CHECK(snapshot.local == LVL_None);
    CHECK(snapshot.remote == LVR_None);
    CHECK_FALSE(snapshot.lan_only);
    CHECK(snapshot.tutk_state.empty());
    CHECK_FALSE(snapshot.has_camera);
    CHECK_FALSE(snapshot.has_push);
    CHECK_FALSE(snapshot.info_ready);
    CHECK_FALSE(snapshot.busy);
}

TEST_CASE("Requested playback routing applies only to requested acquisition without a reported mode", "[CameraSource]")
{
    CHECK(uses_requested_playback(CameraAcquisition::Requested, CameraStreamMode::none));
    CHECK_FALSE(uses_requested_playback(CameraAcquisition::Reported, CameraStreamMode::none));

    const CameraStreamMode mode = GENERATE(CameraStreamMode::http, CameraStreamMode::https, CameraStreamMode::rtsp,
                                           CameraStreamMode::webrtc, CameraStreamMode::http_snapshot);
    CAPTURE(mode);
    CHECK_FALSE(uses_requested_playback(CameraAcquisition::Requested, mode));
    CHECK_FALSE(uses_requested_playback(CameraAcquisition::Reported, mode));
}

TEST_CASE("Requested camera capture reads RTSP transport inputs", "[CameraSource]")
{
    MachineObject machine(nullptr, nullptr, "test", "camera-a", "192.0.2.10");
    populate_camera_machine(machine);
    machine.liveview_local = LVL_Rtsp;

    const CameraDeviceSnapshot snapshot =
        Slic3r::GUI::capture_camera_snapshot(&machine, CameraAcquisition::Requested);

    CHECK(snapshot.attached);
    CHECK(snapshot.dev_id == "camera-a");
    CHECK(snapshot.address == "192.0.2.10");
    CHECK(snapshot.access_code == "test-code");
    CHECK(snapshot.local == LVL_Rtsp);
}

TEST_CASE("A camera URL request without a cloud provider completes once with an empty URL", "[CameraSource]")
{
    NetworkAgent      network(nullptr, nullptr);
    const std::string provider = GENERATE(as<std::string>{}, "", ORCA_CLOUD_PROVIDER, "missing-provider");
    CAPTURE(provider);

    int         calls    = 0;
    std::string received = "not-invoked";
    const int   ret      = network.get_camera_url(
        "test-device|01.02.03.04|\"tutk\"",
        [&](std::string url) {
            ++calls;
            received = std::move(url);
        },
        provider);

    CHECK(ret == -1);
    CHECK(calls == 1);
    CHECK(received.empty());
}

TEST_CASE("A camera cloud lookup is dropped before dispatch without a usable lifetime or callback", "[CameraSource]")
{
    NetworkAgent network(nullptr, nullptr);
    auto         live_lifetime = std::make_shared<int>(0);
    int          complete_calls = 0;
    int          log_calls      = 0;
    int          ready_calls    = 0;

    const auto make_lookup = [&complete_calls] {
        CameraCloudLookup lookup;
        lookup.request  = "test-device|01.02.03.04|\"tutk\"";
        lookup.complete = [&complete_calls](std::string) -> CameraResult {
            ++complete_calls;
            return CameraTarget{"bambu:///cloud/stream"};
        };
        return lookup;
    };
    const auto log_remote = [&log_calls](const std::string&) { ++log_calls; };
    const auto ready      = [&ready_calls](CameraResult) { ++ready_calls; };

    SECTION("An expired lifetime drops the lookup")
    {
        std::weak_ptr<int> lifetime = live_lifetime;
        live_lifetime.reset();
        Slic3r::GUI::request_camera_lookup(&network, make_lookup(), lifetime, log_remote, ready);
        CHECK(complete_calls == 0);
        CHECK(log_calls == 0);
        CHECK(ready_calls == 0);
    }

    SECTION("A null agent drops the lookup")
    {
        std::weak_ptr<int> lifetime = live_lifetime;
        Slic3r::GUI::request_camera_lookup(nullptr, make_lookup(), lifetime, log_remote, ready);
        CHECK(complete_calls == 0);
        CHECK(log_calls == 0);
        CHECK(ready_calls == 0);
    }

    SECTION("A lookup with no completion callback is dropped")
    {
        CameraCloudLookup lookup = make_lookup();
        lookup.complete          = {};
        std::weak_ptr<int> lifetime = live_lifetime;
        Slic3r::GUI::request_camera_lookup(&network, std::move(lookup), lifetime, log_remote, ready);
        CHECK(complete_calls == 0);
        CHECK(log_calls == 0);
        CHECK(ready_calls == 0);
    }
}
