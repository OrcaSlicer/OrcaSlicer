#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "fake_cloud_printer.hpp"

#include "slic3r/Utils/CloudPrinterConnection.hpp"
#include "slic3r/Utils/ICameraSignalingChannel.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
using orca_cloud_test::FakeCloudPrinter;
using Slic3r::CameraUnavailableReason;
using Slic3r::CloudPrinterConnection;

namespace {

// What a camera's owner was told.
struct CameraLog
{
    std::mutex                             mutex;
    std::condition_variable                changed;
    int                                    frames = 0;
    std::vector<bool>                      pauses;
    std::optional<CameraUnavailableReason> ended;

    CloudPrinterConnection::CameraEvents events()
    {
        return {[this](std::vector<std::byte>) { note([&] { ++frames; }); },
                [this](bool paused) { note([&] { pauses.push_back(paused); }); },
                [this](CameraUnavailableReason reason, std::string) { note([&] { ended = reason; }); }};
    }
    template<class Fn> void note(Fn fn)
    {
        std::lock_guard<std::mutex> lock(mutex);
        fn();
        changed.notify_all();
    }
    template<class Fn> bool wait(Fn condition)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, 20s, condition);
    }
    bool wait_frame()
    {
        int before = 0;
        note([&] { before = frames; });
        return wait([&] { return frames > before; });
    }
};

std::string make_content(std::size_t size)
{
    std::string content(size, '\0');
    for (std::size_t i = 0; i < size; ++i)
        content[i] = static_cast<char>('a' + (i * 7 + i / 251) % 26);
    return content;
}

} // namespace

TEST_CASE("The camera and the files of a printer share one connection, which outlives the camera", "[CloudPrinterConnection]")
{
    CameraLog camera, again; // before the connection that writes to it
    const auto        printer = FakeCloudPrinter::create();
    const std::string project = make_content(300000);
    printer->serve("/files/project_file?file_rel_path=Metadata%2Fslice_info.config", {project});
    CloudPrinterConnection connection(printer->signaling());
    connection.set_serves_files(true);
    CHECK(printer->connections() == 0); // nothing needs the printer yet

    const std::uint64_t id = connection.open_camera(camera.events());
    REQUIRE(camera.wait_frame());

    const auto answer = connection.get_file("/files/project_file?file_rel_path=Metadata%2Fslice_info.config");
    CHECK(answer.complete);
    CHECK(answer.status == 200);
    CHECK(answer.headers.at("content-length") == "300000");
    CHECK(answer.body == project);

    connection.close_camera(id);
    REQUIRE(printer->wait([&] { return printer->open_cameras() == 0; }));
    CHECK(connection.get_file("/files/project_file?file_rel_path=Metadata%2Fslice_info.config").body == project);
    CHECK(connection.get_file("/missing").status == 404);

    // The camera comes back on the same connection.
    connection.open_camera(again.events());
    REQUIRE(again.wait_frame());
    CHECK(printer->connections() == 1);
    CHECK_FALSE(camera.ended);
}

TEST_CASE("A connection nothing needs closes, at once for a printer that serves no files", "[CloudPrinterConnection]")
{
    CameraLog camera, again; // before the connection that writes to it
    const bool                     serves_files = GENERATE(true, false);
    const auto                     printer      = FakeCloudPrinter::create();
    CloudPrinterConnection::Limits limits;
    limits.idle = serves_files ? 300ms : 1h;
    CloudPrinterConnection connection(printer->signaling(), limits);
    connection.set_serves_files(serves_files);

    const std::uint64_t id = connection.open_camera(camera.events());
    REQUIRE(camera.wait_frame());
    connection.close_camera(id);
    CHECK(printer->wait([&] { return printer->closed_connections() == 1; }));

    // The next need opens a new one.
    connection.open_camera(again.events());
    CHECK(again.wait_frame());
    CHECK(printer->connections() == 2);
}

TEST_CASE("Four files come at a time, and the others wait for a channel", "[CloudPrinterConnection]")
{
    const auto printer = FakeCloudPrinter::create();
    printer->hold_files(true);
    for (int i = 0; i < 7; ++i)
        printer->serve("/file/" + std::to_string(i), {make_content(1000 + i)});
    CloudPrinterConnection connection(printer->signaling());

    std::vector<std::future<CloudPrinterConnection::FileAnswer>> files;
    for (int i = 0; i < 7; ++i)
        files.push_back(std::async(std::launch::async, [&connection, i] { return connection.get_file("/file/" + std::to_string(i)); }));
    REQUIRE(printer->wait([&] { return printer->requests().size() == 4; }));
    std::this_thread::sleep_for(100ms);
    CHECK(printer->requests().size() == 4);
    printer->hold_files(false);
    for (int i = 0; i < 7; ++i) {
        const auto answer = files[i].get();
        CHECK(answer.complete);
        CHECK(answer.body == make_content(1000 + i));
    }
    CHECK(printer->connections() == 1);
}

TEST_CASE("A file that breaks off says so, and Range brings the rest", "[CloudPrinterConnection]")
{
    const auto        printer = FakeCloudPrinter::create();
    const std::string video   = make_content(200000);
    FakeCloudPrinter::File file{video};
    file.stop_after = 64 * 1024;
    printer->serve("/video", file);
    CloudPrinterConnection connection(printer->signaling());
    connection.set_serves_files(true);

    std::string received;
    const auto  keep = [&](const CloudPrinterConnection::FileAnswer&, const char* data, std::size_t size) {
        received.append(data, size);
        return true;
    };
    const auto broken = connection.get_file("/video", {}, keep);
    CHECK_FALSE(broken.complete);
    CHECK_FALSE(broken.cancelled);
    CHECK(broken.status == 200);
    CHECK(received.size() == 64 * 1024);

    const auto rest = connection.get_file("/video", {{"Range", "bytes=" + std::to_string(received.size()) + "-"}, {"If-Range", broken.headers.at("etag")}}, keep);
    CHECK(rest.complete);
    CHECK(rest.status == 206);
    CHECK(received == video);
}

TEST_CASE("Cancelling a file closes its channel", "[CloudPrinterConnection]")
{
    const auto printer = FakeCloudPrinter::create();
    CloudPrinterConnection connection(printer->signaling());
    connection.set_serves_files(true);

    SECTION("while its bytes come")
    {
        FakeCloudPrinter::File file{make_content(4000000)};
        file.bytes_per_s = 400000;
        printer->serve("/video", file);
        const auto answer = connection.get_file("/video", {}, [](const CloudPrinterConnection::FileAnswer&, const char*, std::size_t) { return false; });
        CHECK(answer.cancelled);
        CHECK_FALSE(answer.complete);
    }
    SECTION("while the printer has not answered")
    {
        printer->hold_files(true);
        const auto answer = connection.get_file("/video", {}, {}, [&] { return !printer->requests().empty(); });
        CHECK(answer.cancelled);
    }
    CHECK(printer->wait([&] { return printer->open_files() == 0; }));
    CHECK(printer->closed_connections() == 0);
    printer->hold_files(false);
}

TEST_CASE("A printer that refuses the camera says why, and still serves its files", "[CloudPrinterConnection]")
{
    CameraLog camera; // before the connection that writes to it
    const auto [word, reason] = GENERATE(table<std::string, CameraUnavailableReason>({
        {"disabled", CameraUnavailableReason::Disabled}, {"busy", CameraUnavailableReason::Busy}, {"error", CameraUnavailableReason::Error}}));
    const auto printer = FakeCloudPrinter::create();
    printer->refuse_camera(word);
    printer->serve("/picture", {make_content(5000)});
    CloudPrinterConnection connection(printer->signaling());
    connection.set_serves_files(true);

    connection.open_camera(camera.events());
    REQUIRE(camera.wait([&] { return camera.ended.has_value(); }));
    CHECK(*camera.ended == reason);
    CHECK(connection.get_file("/picture").complete);
    CHECK(printer->connections() == 1);
}

TEST_CASE("A dropped connection ends the camera and the files on it, and the next need connects again", "[CloudPrinterConnection]")
{
    CameraLog camera; // before the connection that writes to it
    const auto printer = FakeCloudPrinter::create();
    printer->hold_files(true);
    printer->serve("/picture", {make_content(5000)});
    CloudPrinterConnection connection(printer->signaling());
    connection.set_serves_files(true);

    connection.open_camera(camera.events());
    auto file = std::async(std::launch::async, [&] { return connection.get_file("/picture"); });
    REQUIRE(camera.wait_frame());
    REQUIRE(printer->wait([&] { return printer->requests().size() == 1; }));
    printer->drop_connection();
    const auto answer = file.get();
    CHECK_FALSE(answer.complete);
    CHECK_FALSE(answer.error.empty());
    REQUIRE(camera.wait([&] { return camera.ended.has_value(); }));

    printer->hold_files(false);
    CHECK(connection.get_file("/picture").complete);
    CHECK(printer->connections() == 2);
}

TEST_CASE("A connection that cannot be made fails what waits for it, and the files asked for right after", "[CloudPrinterConnection]")
{
    CameraLog camera; // before the connection that writes to it
    const auto printer = FakeCloudPrinter::create();
    printer->refuse_connections(CameraUnavailableReason::SignInRefused);
    printer->serve("/picture", {make_content(5000)});
    CloudPrinterConnection::Limits limits;
    limits.refuse_files = 500ms;
    CloudPrinterConnection connection(printer->signaling(), limits);

    connection.open_camera(camera.events());
    REQUIRE(camera.wait([&] { return camera.ended.has_value(); }));
    CHECK(*camera.ended == CameraUnavailableReason::SignInRefused);
    CHECK(connection.get_file("/picture").status == 0);
    CHECK(printer->connections() == 1); // no second attempt for the same failure

    printer->refuse_connections(std::nullopt);
    std::this_thread::sleep_for(600ms);
    CHECK(connection.get_file("/picture").complete);
}

TEST_CASE("The camera gives way to a big slow download and comes back after it", "[CloudPrinterConnection]")
{
    CameraLog camera, again; // before the connection that writes to them
    CloudPrinterConnection::Limits limits;
    limits.big_download = 100 * 1024;
    limits.slow_rate    = 600 * 1024;
    limits.rate_window  = 400ms;
    limits.camera_back  = 100ms;
    const auto             printer = FakeCloudPrinter::create();
    CloudPrinterConnection connection(printer->signaling(), limits);
    connection.set_serves_files(true);

    SECTION("a slow one")
    {
        FakeCloudPrinter::File file{make_content(450000)};
        file.bytes_per_s = 300000;
        printer->serve("/video", file);
        connection.open_camera(camera.events());
        REQUIRE(camera.wait_frame());
        CHECK(connection.get_file("/video").complete);
        REQUIRE(camera.wait([&] { return camera.pauses.size() == 2; }));
        CHECK(camera.pauses == std::vector<bool>{true, false});
        CHECK(camera.wait_frame());
        CHECK(printer->camera_channels() == 2);
    }
    SECTION("not to a fast one")
    {
        FakeCloudPrinter::File file{make_content(3000000)};
        file.bytes_per_s = 3000000;
        printer->serve("/video", file);
        connection.open_camera(camera.events());
        REQUIRE(camera.wait_frame());
        CHECK(connection.get_file("/video").complete);
        CHECK(camera.pauses.empty());
    }
    SECTION("one opened during the download as well, until the user opens it again")
    {
        FakeCloudPrinter::File file{make_content(900000)};
        file.bytes_per_s = 300000;
        printer->serve("/video", file);
        auto download = std::async(std::launch::async, [&] { return connection.get_file("/video"); });
        REQUIRE(printer->wait([&] { return printer->requests().size() == 1; }));
        const std::uint64_t first = connection.open_camera(camera.events());
        REQUIRE(camera.wait([&] { return camera.pauses == std::vector<bool>{true}; }));
        connection.close_camera(first);
        connection.open_camera(again.events());
        CHECK(again.wait_frame());
        CHECK(download.get().complete);
        CHECK(again.pauses.empty());
    }
    CHECK_FALSE(camera.ended);
    CHECK(printer->connections() == 1);
}

TEST_CASE("Another view takes the camera over", "[CloudPrinterConnection]")
{
    CameraLog first, second; // before the connection that writes to it
    const auto             printer = FakeCloudPrinter::create();
    CloudPrinterConnection connection(printer->signaling());
    connection.set_serves_files(true);
    const std::uint64_t first_id = connection.open_camera(first.events());
    REQUIRE(first.wait_frame());
    connection.open_camera(second.events());
    CHECK(first.wait([&] { return first.ended == CameraUnavailableReason::Closed; }));
    CHECK(second.wait_frame());
    connection.close_camera(first_id); // the first view's, late
    CHECK(second.wait_frame());
    CHECK_FALSE(second.ended);
}

TEST_CASE("Shutting the connection down ends everything on it at once", "[CloudPrinterConnection]")
{
    CameraLog camera, late; // before the connection that writes to it
    const auto printer = FakeCloudPrinter::create();
    printer->hold_files(true);
    CloudPrinterConnection connection(printer->signaling());
    connection.open_camera(camera.events());
    auto file = std::async(std::launch::async, [&] { return connection.get_file("/picture"); });
    REQUIRE(printer->wait([&] { return printer->requests().size() == 1; }));
    connection.shut_down();
    REQUIRE(file.wait_for(5s) == std::future_status::ready);
    CHECK_FALSE(file.get().complete);
    CHECK(camera.ended == CameraUnavailableReason::Closed);

    CHECK_FALSE(connection.get_file("/picture").complete);
    connection.open_camera(late.events());
    CHECK(late.ended == CameraUnavailableReason::Closed);
    printer->hold_files(false);
}
