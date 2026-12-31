#pragma once

// The printer's end of an OrcaCloud WebRTC connection, in this process: it answers the offers of a
// CloudPrinterConnection over a signaling channel of its own, shows a camera and serves files on `file`
// channels, as docs/HLSD/orca-printer-agent.md describes them. The data really goes through two libdatachannel
// peers on the loopback, so the tests cover the channels' real timing.

#include "slic3r/Utils/CloudPrinterConnection.hpp"
#include "slic3r/Utils/ICameraSignalingChannel.hpp"

#include <rtc/candidate.hpp>
#include <rtc/common.hpp>
#include <rtc/configuration.hpp>
#include <rtc/datachannel.hpp>
#include <rtc/description.hpp>
#include <rtc/peerconnection.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace orca_cloud_test {

class FakeCloudPrinter : public std::enable_shared_from_this<FakeCloudPrinter>
{
    template<class Fn> void locked(Fn fn)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        fn();
        m_changed.notify_all();
    }
    template<class Fn> auto read(Fn fn)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return fn();
    }

public:
    struct File
    {
        std::string   content;
        std::string   etag = "\"1\"";
        int           status = 200;
        std::uint64_t stop_after = UINT64_MAX; // closes the channel after this many bytes, once
        std::uint64_t bytes_per_s = 0;         // 0: as fast as the channel takes them
    };
    struct Request
    {
        std::string                        target;
        std::map<std::string, std::string> headers;
    };

    static std::shared_ptr<FakeCloudPrinter> create() { return std::shared_ptr<FakeCloudPrinter>(new FakeCloudPrinter()); }

    ~FakeCloudPrinter()
    {
        m_stopping = true;
        m_changed.notify_all();
        for (std::thread& thread : m_threads)
            thread.join();
    }

    // What CloudPrinterConnection creates its signaling channels with.
    Slic3r::CloudPrinterConnection::SignalingFactory signaling()
    {
        return [self = shared_from_this()]() -> std::unique_ptr<Slic3r::ICameraSignalingChannel> {
            return std::make_unique<Signaling>(self);
        };
    }

    // ---- What the printer does. Set before the client needs it. ----

    void serve(const std::string& target, File file) { locked([&] { m_files[target] = std::move(file); }); }
    // Answers no file request until released.
    void hold_files(bool hold) { locked([&] { m_hold_files = hold; }); }
    // Refuses the camera with this reason instead of sending frames.
    void refuse_camera(const std::string& reason) { locked([&] { m_camera_refusal = reason; }); }
    // Refuses every offer, as the Cloud reports it.
    void refuse_connections(std::optional<Slic3r::CameraUnavailableReason> reason) { locked([&] { m_connection_refusal = reason; }); }
    // Ends the newest connection from the printer's side.
    void drop_connection()
    {
        std::shared_ptr<rtc::PeerConnection> peer;
        locked([&] { peer = m_peer; });
        if (peer)
            peer->close();
    }

    // ---- What the client did. ----

    int  connections() { return read([&] { return m_connections; }); }
    int  closed_connections() { return read([&] { return m_closed_connections; }); }
    int  camera_channels() { return read([&] { return m_camera_channels; }); }
    int  open_cameras() { return read([&] { return m_open_cameras; }); }
    int  open_files() { return read([&] { return m_open_files; }); }
    std::vector<Request> requests() { return read([&] { return m_requests; }); }

    // Waits until `condition` holds, which reads the counts above.
    bool wait(const std::function<bool()>& condition)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!condition()) {
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return true;
    }

private:
    FakeCloudPrinter() = default;

    // The client's end of the signaling, wired straight to the printer.
    struct Signaling : Slic3r::ICameraSignalingChannel
    {
        // What the printer's callbacks reach the client through, until it closes the channel.
        struct Link
        {
            std::recursive_mutex mutex;
            Signaling*           client = nullptr;
        };

        explicit Signaling(std::shared_ptr<FakeCloudPrinter> printer) : printer(std::move(printer)), link(std::make_shared<Link>())
        {
            link->client = this;
        }
        ~Signaling() override { close(); }

        void open() override
        {
            const auto refusal = printer->read([&] { ++printer->m_connections; return printer->m_connection_refusal; });
            if (refusal)
                on_unavailable(*refusal, "refused by the test");
            else
                on_ready({});
        }
        void close() override
        {
            {
                std::lock_guard<std::recursive_mutex> lock(link->mutex);
                if (!link->client)
                    return;
                link->client = nullptr;
            }
            printer->locked([&] { ++printer->m_closed_connections; });
            if (peer)
                peer->close(); // the Cloud's webrtc.closed
        }
        void send_offer(std::string sdp) override
        {
            peer = std::make_shared<rtc::PeerConnection>(rtc::Configuration{});
            peer->onLocalDescription([link = link](rtc::Description description) {
                std::lock_guard<std::recursive_mutex> lock(link->mutex);
                if (link->client)
                    link->client->on_answer(std::string(description));
            });
            peer->onLocalCandidate([link = link](rtc::Candidate candidate) {
                std::lock_guard<std::recursive_mutex> lock(link->mutex);
                if (link->client)
                    link->client->on_ice(candidate.candidate(), candidate.mid());
            });
            peer->onDataChannel([weak = std::weak_ptr<FakeCloudPrinter>(printer)](std::shared_ptr<rtc::DataChannel> channel) {
                if (const auto self = weak.lock())
                    self->accept(std::move(channel));
            });
            printer->locked([&] { printer->m_peer = peer; });
            peer->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Offer));
        }
        void send_ice(std::string candidate, std::string mid) override
        {
            if (peer)
                peer->addRemoteCandidate(rtc::Candidate(candidate, mid));
        }
        void peer_connected() override {}

        std::shared_ptr<FakeCloudPrinter>    printer;
        std::shared_ptr<Link>                link;
        std::shared_ptr<rtc::PeerConnection> peer;
    };

    void accept(std::shared_ptr<rtc::DataChannel> channel)
    {
        if (channel->label() == "camera" && channel->protocol() == "orca-jpeg")
            start([this, channel] { show_camera(channel); });
        else if (channel->label() == "file" && channel->protocol() == "orca-file-v1")
            accept_file(channel);
        else
            channel->close();
    }

    void start(std::function<void()> work)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_stopping)
            m_threads.emplace_back(std::move(work));
    }

    void show_camera(const std::shared_ptr<rtc::DataChannel>& channel)
    {
        std::string refusal;
        locked([&] { ++m_camera_channels; ++m_open_cameras; refusal = m_camera_refusal; });
        if (!refusal.empty()) {
            channel->send(nlohmann::json{{"type", "unavailable"}, {"reason", refusal}}.dump());
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            channel->close();
        }
        while (!m_stopping && channel->isOpen()) {
            try {
                channel->send(rtc::binary(2000, std::byte{0x42}));
            } catch (const std::exception&) {
                break; // closed meanwhile
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        locked([&] { --m_open_cameras; });
    }

    void accept_file(const std::shared_ptr<rtc::DataChannel>& channel)
    {
        locked([&] { ++m_open_files; });
        channel->onClosed([this, counted = std::make_shared<std::atomic<bool>>(false)] {
            if (!counted->exchange(true))
                locked([&] { --m_open_files; });
        });
        const std::weak_ptr<rtc::DataChannel> weak = channel;
        channel->onMessage([](rtc::binary) {}, [this, weak](rtc::string text) {
            start([this, weak, text] {
                if (const auto channel = weak.lock())
                    answer_file(channel, text);
            });
        });
        locked([&] { m_file_channels.push_back(channel); });
    }

    void answer_file(const std::shared_ptr<rtc::DataChannel>& channel, const std::string& text)
    {
        const nlohmann::json message = nlohmann::json::parse(text);
        Request              request{message.at("get").get<std::string>(), {}};
        if (message.contains("headers"))
            request.headers = message["headers"].get<std::map<std::string, std::string>>();

        File file;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_requests.push_back(request);
            m_changed.wait(lock, [&] { return !m_hold_files || m_stopping; });
            const auto it = m_files.find(request.target);
            if (it == m_files.end()) {
                file.status  = 404;
                file.content = R"({"error":{"code":"NOT_FOUND","message":"no such file"}})";
            } else {
                file                  = it->second;
                it->second.stop_after = UINT64_MAX;
            }
        }
        std::uint64_t begin  = 0;
        int           status = file.status;
        nlohmann::json headers{{"ETag", file.etag}};
        const auto     range = request.headers.find("Range");
        const auto     same  = request.headers.find("If-Range");
        if (status == 200 && range != request.headers.end() && (same == request.headers.end() || same->second == file.etag)) {
            begin  = std::stoull(range->second.substr(std::string("bytes=").size()));
            status = 206;
            headers["Content-Range"] = "bytes " + std::to_string(begin) + "-" + std::to_string(file.content.size() - 1) + "/" +
                                       std::to_string(file.content.size());
        }
        if (status != 204)
            headers["Content-Length"] = std::to_string(file.content.size() - begin);
        try {
            channel->send(nlohmann::json{{"status", status}, {"headers", headers}}.dump());
            constexpr std::size_t PIECE = 16 * 1024;
            for (std::uint64_t at = begin; at < file.content.size() && !m_stopping; at += PIECE) {
                if (at - begin >= file.stop_after) {
                    while (channel->bufferedAmount() > 0 && channel->isOpen())
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    channel->close();
                    return;
                }
                while (channel->bufferedAmount() > 1024 * 1024 && channel->isOpen() && !m_stopping)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                const std::size_t size = std::min<std::uint64_t>(PIECE, file.content.size() - at);
                const auto*       data = reinterpret_cast<const std::byte*>(file.content.data()) + at;
                channel->send(rtc::binary(data, data + size));
                if (file.bytes_per_s > 0)
                    std::this_thread::sleep_for(std::chrono::microseconds(size * 1000000 / file.bytes_per_s));
            }
        } catch (const std::exception&) {
            // The client closed the channel.
        }
    }

    std::mutex                                              m_mutex;
    std::condition_variable                                 m_changed;
    std::atomic<bool>                                       m_stopping{false};
    std::map<std::string, File>                             m_files;
    bool                                                    m_hold_files = false;
    std::string                                             m_camera_refusal;
    std::optional<Slic3r::CameraUnavailableReason>          m_connection_refusal;
    int                                                     m_connections = 0, m_closed_connections = 0;
    int                                                     m_camera_channels = 0, m_open_cameras = 0;
    int                                                     m_open_files = 0;
    std::vector<Request>                                    m_requests;
    std::shared_ptr<rtc::PeerConnection>                    m_peer;
    std::vector<std::shared_ptr<rtc::DataChannel>>          m_file_channels;
    std::vector<std::thread>                                m_threads;
};

} // namespace orca_cloud_test
