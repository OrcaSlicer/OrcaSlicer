#include <catch2/catch_all.hpp>

#include <slic3r/Utils/BBLPrinterFileSession.hpp>
#include <slic3r/Utils/BBLPrinterTransport.hpp>
#include <slic3r/Utils/PrinterTransport.hpp>
#include <slic3r/Utils/bambu_networking.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {

std::shared_ptr<BBLPrinterFileSession> make_session()
{
    return std::make_shared<BBLPrinterFileSession>("dev", std::shared_ptr<BBLPrinterTransport>{});
}

std::string read_header(int sequence, int result, int offset, int total, int size, const std::string& md5 = {})
{
    nlohmann::json reply = {{"offset", offset}, {"total", total}, {"size", size}};
    if (!md5.empty())
        reply["file_md5"] = md5;
    nlohmann::json root = {{"result", result}, {"sequence", sequence}, {"reply", std::move(reply)}};
    return root.dump();
}

struct PausedReadGate
{
    std::mutex              mutex;
    std::condition_variable cv;
    bool                    entered = false;
    bool                    release = false;
    int                     done_calls = 0;
    int                     done_result = 0;
    int                     chunk_calls = 0;
    std::string             chunk_bytes;

    bool wait_entered()
    {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, std::chrono::seconds(10), [this] { return entered; });
    }

    bool pause(std::uint64_t, std::string bytes)
    {
        std::unique_lock<std::mutex> lock(mutex);
        ++chunk_calls;
        chunk_bytes = std::move(bytes);
        entered     = true;
        cv.notify_all();
        cv.wait(lock, [this] { return release; });
        return true;
    }

    void finish(int result)
    {
        std::lock_guard<std::mutex> lock(mutex);
        ++done_calls;
        done_result = result;
        cv.notify_all();
    }

    void release_all()
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
        cv.notify_all();
    }
};

class JoiningThread
{
public:
    JoiningThread() = default;
    ~JoiningThread()
    {
        if (m_thread.joinable())
            m_thread.join();
    }
    JoiningThread(const JoiningThread&)            = delete;
    JoiningThread& operator=(const JoiningThread&) = delete;

    template<typename Fn> void start(Fn&& fn) { m_thread = std::thread(std::forward<Fn>(fn)); }
    void                         join()
    {
        if (m_thread.joinable())
            m_thread.join();
    }

private:
    std::thread m_thread;
};

class ReleaseGateOnExit
{
public:
    explicit ReleaseGateOnExit(PausedReadGate& gate) : m_gate(gate) {}
    ~ReleaseGateOnExit() { m_gate.release_all(); }
    ReleaseGateOnExit(const ReleaseGateOnExit&)            = delete;
    ReleaseGateOnExit& operator=(const ReleaseGateOnExit&) = delete;

private:
    PausedReadGate& m_gate;
};

struct RouteCase
{
    const char*          name;
    BblFileLocal         local;
    BblTransportRemote   remote;
    bool                 lan_mode;
    bool                 has_ip;
    bool                 busy;
    PrinterEndpointState expected;
    bool                 status_empty;
};

} // namespace

TEST_CASE("BBL file routes keep the unsupported, busy, local, address, LAN and remote precedence",
          "[BBLPrinterFileSession][BBLPrinterTransport]")
{
    const std::vector<RouteCase> cases = {
        {"no file media", BblFileLocal::None, BblTransportRemote::None, false, false, false,
         PrinterEndpointState::Unsupported, false},
        {"unsupported before busy", BblFileLocal::None, BblTransportRemote::None, false, true, true,
         PrinterEndpointState::Unsupported, false},
        {"busy before local", BblFileLocal::Local, BblTransportRemote::None, false, true, true,
         PrinterEndpointState::Busy, false},
        {"usable local", BblFileLocal::Local, BblTransportRemote::None, false, true, false,
         PrinterEndpointState::Local, true},
        {"usable local in LAN mode with remote", BblFileLocal::Local, BblTransportRemote::Tutk, true, true, false,
         PrinterEndpointState::Local, true},
        {"missing IP before LAN-only", BblFileLocal::Local, BblTransportRemote::None, true, false, false,
         PrinterEndpointState::AddressRequired, false},
        {"missing IP without LAN mode", BblFileLocal::Local, BblTransportRemote::None, false, false, false,
         PrinterEndpointState::AddressRequired, false},
        {"LAN-only unavailable", BblFileLocal::None, BblTransportRemote::Tutk, true, true, false,
         PrinterEndpointState::LanOnlyUnavailable, false},
        {"LAN-only unavailable before remote", BblFileLocal::Local, BblTransportRemote::Tutk, true, false, false,
         PrinterEndpointState::LanOnlyUnavailable, false},
        {"remote without LAN mode", BblFileLocal::None, BblTransportRemote::Tutk, false, false, false,
         PrinterEndpointState::Remote, true},
        {"remote when local has no address", BblFileLocal::Local, BblTransportRemote::Agora, false, false, false,
         PrinterEndpointState::Remote, true},
    };

    for (const RouteCase& route_case : cases) {
        DYNAMIC_SECTION(route_case.name)
        {
            BblTransportDeviceInfo device;
            device.media.file_local  = route_case.local;
            device.media.file_remote = route_case.remote;
            device.lan_mode          = route_case.lan_mode;
            device.lan_ip            = route_case.has_ip ? "192.168.1.50" : std::string();
            device.device_busy       = route_case.busy;

            const BblFileRoute route = bbl_file_route(device);
            CHECK(route.state == route_case.expected);
            CHECK(route.status.empty() == route_case.status_empty);
        }
    }
}

TEST_CASE("Native file frames split at the bounded two-byte delimiter", "[BBLPrinterFileSession]")
{
    const std::string header = R"({"result":1,"sequence":7,"reply":{}})";

    const BBLPrinterFileSessionTestAccess::FrameParts json_only =
        BBLPrinterFileSessionTestAccess::split_frame(header);
    CHECK(json_only.header == header);
    CHECK(json_only.payload.empty());

    const BBLPrinterFileSessionTestAccess::FrameParts trailing_newline =
        BBLPrinterFileSessionTestAccess::split_frame(header + "\n");
    CHECK(trailing_newline.header == header + "\n");
    CHECK(trailing_newline.payload.empty());

    const BBLPrinterFileSessionTestAccess::FrameParts delimiter_at_end =
        BBLPrinterFileSessionTestAccess::split_frame(header + "\n\n");
    CHECK(delimiter_at_end.header == header + "\n\n");
    CHECK(delimiter_at_end.payload.empty());

    const BBLPrinterFileSessionTestAccess::FrameParts with_payload =
        BBLPrinterFileSessionTestAccess::split_frame(header + "\n\n" + std::string("ab\0cd", 5));
    CHECK(with_payload.header == header + "\n\n");
    CHECK(with_payload.payload == std::string("ab\0cd", 5));
}

TEST_CASE("JSON-only and trailing-newline native frames complete a read without payload", "[BBLPrinterFileSession]")
{
    for (const char* suffix : {"", "\n", "\n\n"}) {
        DYNAMIC_SECTION(std::string("suffix '") + suffix + "'")
        {
            auto session = make_session();
            BBLPrinterFileSessionTestAccess::set_target(*session, "bambu:///local/192.168.1.9.?port=6000");
            const std::string header = read_header(3, 0, 0, 0, 0, "d41d8cd98f00b204e9800998ecf8427e");

            int         done_calls = 0;
            int         done_result = -1;
            int         chunk_calls = 0;
            std::string chunk_bytes = "unset";
            BBLPrinterFileSessionTestAccess::install_pending_read(
                *session, 3,
                [&](std::uint64_t, std::string bytes) {
                    ++chunk_calls;
                    chunk_bytes = std::move(bytes);
                    return true;
                },
                [&](int result) {
                    ++done_calls;
                    done_result = result;
                });

            BBLPrinterFileSessionTestAccess::inject_sample(*session, header + suffix);

            CHECK(done_calls == 1);
            CHECK(done_result == 0);
            CHECK(chunk_calls == 1);
            CHECK(chunk_bytes.empty());
            CHECK_FALSE(BBLPrinterFileSessionTestAccess::has_pending(*session, 3));
        }
    }
}

TEST_CASE("A truncated payload frame rejects the read instead of overrunning the sample", "[BBLPrinterFileSession]")
{
    auto session = make_session();
    BBLPrinterFileSessionTestAccess::set_target(*session, "bambu:///local/192.168.1.9.?port=6000");
    const std::string header = read_header(4, 0, 0, 5, 5);

    int done_calls = 0;
    int done_result = 0;
    int chunk_calls = 0;
    BBLPrinterFileSessionTestAccess::install_pending_read(
        *session, 4,
        [&](std::uint64_t, std::string) {
            ++chunk_calls;
            return true;
        },
        [&](int result) {
            ++done_calls;
            done_result = result;
        });

    BBLPrinterFileSessionTestAccess::inject_sample(*session, header + "\n\nab");

    CHECK(done_calls == 1);
    CHECK(done_result == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(chunk_calls == 0);
    CHECK_FALSE(BBLPrinterFileSessionTestAccess::has_pending(*session, 4));
}

TEST_CASE("A paused continuation frame cancels once on reset without being reinserted", "[BBLPrinterFileSession]")
{
    auto session = make_session();
    BBLPrinterFileSessionTestAccess::set_target(*session, "bambu:///local/192.168.1.9.?port=6000");
    const std::uint64_t old_epoch = BBLPrinterFileSessionTestAccess::target_epoch(*session);

    PausedReadGate gate;
    BBLPrinterFileSessionTestAccess::install_pending_read(
        *session, 7, [&](std::uint64_t, std::string bytes) { return gate.pause(0, std::move(bytes)); },
        [&](int result) { gate.finish(result); });

    const std::string frame = read_header(7, 1, 0, 10, 4) + "\n\nabcd";
    JoiningThread     consumer;
    ReleaseGateOnExit release(gate);
    consumer.start([&] { BBLPrinterFileSessionTestAccess::inject_sample(*session, frame); });
    const bool entered = gate.wait_entered();
    if (entered)
        session->reset_connection();
    gate.release_all();
    consumer.join();

    REQUIRE(entered);
    CHECK(gate.done_calls == 1);
    CHECK(gate.done_result == BAMBU_NETWORK_ERR_CANCELED);
    CHECK(gate.chunk_calls == 1);
    CHECK(gate.chunk_bytes == "abcd");
    CHECK_FALSE(BBLPrinterFileSessionTestAccess::has_pending(*session, 7));
    CHECK(BBLPrinterFileSessionTestAccess::pending_count(*session) == 0);
    CHECK(BBLPrinterFileSessionTestAccess::target_epoch(*session) != old_epoch);
}

TEST_CASE("A paused terminal frame cancels once on reset", "[BBLPrinterFileSession]")
{
    auto session = make_session();
    BBLPrinterFileSessionTestAccess::set_target(*session, "bambu:///local/192.168.1.9.?port=6000");

    PausedReadGate gate;
    BBLPrinterFileSessionTestAccess::install_pending_read(
        *session, 8, [&](std::uint64_t, std::string bytes) { return gate.pause(0, std::move(bytes)); },
        [&](int result) { gate.finish(result); });

    const std::string frame =
        read_header(8, 0, 0, 4, 4, "e2fc714c4727ee9395f324cd2e7f331f") + "\n\nabcd";
    JoiningThread     consumer;
    ReleaseGateOnExit release(gate);
    consumer.start([&] { BBLPrinterFileSessionTestAccess::inject_sample(*session, frame); });
    const bool entered = gate.wait_entered();
    if (entered)
        session->reset_connection();
    gate.release_all();
    consumer.join();

    REQUIRE(entered);
    CHECK(gate.done_calls == 1);
    CHECK(gate.done_result == BAMBU_NETWORK_ERR_CANCELED);
    CHECK(gate.chunk_calls == 1);
    CHECK(BBLPrinterFileSessionTestAccess::pending_count(*session) == 0);
}

TEST_CASE("A paused frame across a retarget never queues an old-target cancel command", "[BBLPrinterFileSession]")
{
    auto session = make_session();
    BBLPrinterFileSessionTestAccess::set_target(*session, "bambu:///local/192.168.1.9.?port=6000");

    PausedReadGate gate;
    BBLPrinterFileSessionTestAccess::install_pending_read(
        *session, 9, [&](std::uint64_t, std::string bytes) { return gate.pause(0, std::move(bytes)); },
        [&](int result) { gate.finish(result); });

    // A continuation header whose reply would fail (missing file_md5) after the chunk, which asks
    // the session to cancel the old task when the operation is still current.
    const std::string frame = read_header(9, 1, 0, 4, 4) + "\n\nabcd";
    JoiningThread     consumer;
    ReleaseGateOnExit release(gate);
    consumer.start([&] { BBLPrinterFileSessionTestAccess::inject_sample(*session, frame); });
    const bool entered = gate.wait_entered();
    if (entered) {
        session->reset_connection();
        BBLPrinterFileSessionTestAccess::set_target(*session, "bambu:///local/192.168.1.10.?port=6000");
    }
    const std::uint64_t retarget_epoch = BBLPrinterFileSessionTestAccess::target_epoch(*session);
    gate.release_all();
    consumer.join();

    REQUIRE(entered);
    CHECK(gate.done_calls == 1);
    CHECK(gate.done_result == BAMBU_NETWORK_ERR_CANCELED);
    CHECK(BBLPrinterFileSessionTestAccess::pending_count(*session) == 0);
    CHECK(BBLPrinterFileSessionTestAccess::send_queue_size(*session) == 0);
    CHECK(BBLPrinterFileSessionTestAccess::target_epoch(*session) == retarget_epoch);
}

TEST_CASE("A continuation frame keeps the read pending until a terminal frame completes it",
          "[BBLPrinterFileSession]")
{
    auto session = make_session();
    BBLPrinterFileSessionTestAccess::set_target(*session, "bambu:///local/192.168.1.9.?port=6000");

    int               done_calls = 0;
    int               done_result = -1;
    std::vector<std::string> chunks;
    BBLPrinterFileSessionTestAccess::install_pending_read(
        *session, 11,
        [&](std::uint64_t, std::string bytes) {
            chunks.push_back(std::move(bytes));
            return true;
        },
        [&](int result) {
            ++done_calls;
            done_result = result;
        });

    BBLPrinterFileSessionTestAccess::inject_sample(*session, read_header(11, 1, 0, 4, 2) + "\n\nab");

    CHECK(done_calls == 0);
    CHECK(BBLPrinterFileSessionTestAccess::has_pending(*session, 11));
    CHECK(BBLPrinterFileSessionTestAccess::pending_count(*session) == 1);
    REQUIRE(chunks.size() == 1u);
    CHECK(chunks[0] == "ab");

    BBLPrinterFileSessionTestAccess::inject_sample(
        *session, read_header(11, 0, 2, 4, 2, "e2fc714c4727ee9395f324cd2e7f331f") + "\n\ncd");

    CHECK(done_calls == 1);
    CHECK(done_result == 0);
    CHECK(chunks.size() == 2u);
    CHECK(chunks[1] == "cd");
    CHECK_FALSE(BBLPrinterFileSessionTestAccess::has_pending(*session, 11));
    CHECK(BBLPrinterFileSessionTestAccess::pending_count(*session) == 0);
}

TEST_CASE("A native error frame completes the pending read with the mapped error", "[BBLPrinterFileSession]")
{
    auto session = make_session();
    BBLPrinterFileSessionTestAccess::set_target(*session, "bambu:///local/192.168.1.9.?port=6000");

    int done_calls = 0;
    int done_result = 0;
    BBLPrinterFileSessionTestAccess::install_pending_read(
        *session, 12, [](std::uint64_t, std::string) { return true; }, [&](int result) {
            ++done_calls;
            done_result = result;
        });

    nlohmann::json error = {{"result", 10}, {"sequence", 12}};
    BBLPrinterFileSessionTestAccess::inject_sample(*session, error.dump());

    CHECK(done_calls == 1);
    CHECK(done_result == BAMBU_NETWORK_ERR_FILE_NOT_EXIST);
    CHECK_FALSE(BBLPrinterFileSessionTestAccess::has_pending(*session, 12));
}

TEST_CASE("A completion callback can reset the session without holding its mutex", "[BBLPrinterFileSession]")
{
    auto session = make_session();
    BBLPrinterFileSessionTestAccess::set_target(*session, "bambu:///local/192.168.1.9.?port=6000");

    int done_calls = 0;
    int done_result = -1;
    BBLPrinterFileSessionTestAccess::install_pending_read(
        *session, 13, [](std::uint64_t, std::string) { return true; }, [&](int result) {
            ++done_calls;
            done_result = result;
            session->reset_connection();
        });

    const std::string header = read_header(13, 0, 0, 0, 0, "d41d8cd98f00b204e9800998ecf8427e");
    BBLPrinterFileSessionTestAccess::inject_sample(*session, header);

    CHECK(done_calls == 1);
    CHECK(done_result == 0);
    CHECK(BBLPrinterFileSessionTestAccess::pending_count(*session) == 0);
}
