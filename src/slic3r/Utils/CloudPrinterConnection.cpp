#include "CloudPrinterConnection.hpp"

#include "ICameraSignalingChannel.hpp"
#include "PrinterCommLogger.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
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

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>
#include <rtc/candidate.hpp>
#include <rtc/common.hpp>
#include <rtc/configuration.hpp>
#include <rtc/datachannel.hpp>
#include <rtc/description.hpp>
#include <rtc/global.hpp>
#include <rtc/peerconnection.hpp>

namespace Slic3r {

namespace {

using Clock     = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

// Files a printer answers at a time on one connection.
constexpr std::size_t MAX_FILE_CHANNELS = 4;
// The largest request a file channel takes.
constexpr std::size_t MAX_FILE_REQUEST_BYTES = 8 * 1024;
// The largest message this side takes, which bounds the camera frames a printer can send.
constexpr std::size_t MAX_MESSAGE_BYTES = 1024 * 1024;
// How often get_file() looks for a cancel, and how often the download rate is sampled.
constexpr std::chrono::milliseconds CANCEL_POLL{200};
constexpr std::chrono::milliseconds RATE_SAMPLE{250};

void init_rtc_logger_once()
{
    static std::once_flag flag;
    std::call_once(flag, [] {
        rtc::InitLogger(rtc::LogLevel::Warning, [](rtc::LogLevel level, std::string message) {
            BOOST_LOG_TRIVIAL(trace) << "[rtc:" << static_cast<int>(level) << "] " << message;
        });
    });
}

// One file request, shared by the thread that waits for it, the worker and the channel's callbacks.
struct Transfer
{
    std::string request; // the text message that asks for the file

    std::mutex                  mutex;
    std::condition_variable     changed;
    std::optional<std::string>  head; // the answer's status and headers, until read
    std::deque<rtc::binary>     body; // the bytes that came and are not read yet
    bool                        started = false; // the printer can answer from here on
    bool                        ended   = false; // nothing more comes
    std::string                 error;           // why it ended

    std::atomic<std::uint64_t> length{0}; // the body's, once the head is read
    std::atomic<std::uint64_t> received{0};

    std::shared_ptr<rtc::DataChannel> channel; // the worker's

    void start()
    {
        std::lock_guard<std::mutex> lock(mutex);
        started = true;
        changed.notify_all();
    }
    void end(const std::string& why)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (ended)
            return;
        ended = true;
        error = why;
        changed.notify_all();
    }
    std::uint64_t remaining() const
    {
        const std::uint64_t total = length, came = received;
        return total > came ? total - came : 0;
    }
};

// Reads {"status":…,"headers":{…}} into `answer`; false when it is anything else.
bool parse_file_head(const std::string& text, CloudPrinterConnection::FileAnswer& answer, std::uint64_t& length)
{
    const nlohmann::json head = nlohmann::json::parse(text, nullptr, false);
    if (!head.is_object())
        return false;
    const auto status = head.find("status");
    if (status == head.end() || !status->is_number_integer() || *status < 100 || *status > 599)
        return false;
    answer.status = status->get<int>();
    if (const auto headers = head.find("headers"); headers != head.end() && headers->is_object())
        for (const auto& [name, value] : headers->items())
            if (value.is_string())
                answer.headers[boost::algorithm::to_lower_copy(name)] = value.get<std::string>();
    length = 0;
    if (answer.status == 204)
        return true;
    const auto length_it = answer.headers.find("content-length");
    if (length_it == answer.headers.end() || length_it->second.empty() || length_it->second.size() > 19 ||
        length_it->second.find_first_not_of("0123456789") != std::string::npos)
        return false;
    length = std::stoull(length_it->second);
    return true;
}

} // namespace

// Everything but the task queue and the camera's events belongs to the worker thread. The callbacks of the
// signaling channel and of libdatachannel only queue tasks, hand over bytes or pass frames on; a task of an
// earlier connection is told by its number and dropped.
struct CloudPrinterConnection::Impl : std::enable_shared_from_this<CloudPrinterConnection::Impl>
{
    enum class Phase { Idle, Connecting, Connected };

    Impl(SignalingFactory make_signaling, const Limits& limits) : make_signaling(std::move(make_signaling)), limits(limits) {}

    const SignalingFactory make_signaling;
    const Limits           limits;
    std::atomic<bool>      serves_files{false};

    // The worker's queue.
    std::mutex                        queue_mutex;
    std::condition_variable           queue_changed;
    std::deque<std::function<void()>> tasks;
    bool                              stopped = false;
    std::thread                       worker;

    // The camera that receives events. Recursive, so an event may close its own camera.
    std::recursive_mutex camera_mutex;
    std::uint64_t        last_camera_id = 0;
    std::uint64_t        camera_id      = 0; // 0: none
    CameraEvents         camera_events;

    // The connection.
    Phase                                            phase      = Phase::Idle;
    std::uint64_t                                    connection = 0;
    std::unique_ptr<ICameraSignalingChannel>         signaling;
    std::shared_ptr<rtc::PeerConnection>             peer;
    bool                                             answered = false;
    std::vector<std::pair<std::string, std::string>> early_candidates; // that came before the answer
    TimePoint                                        connect_deadline;
    TimePoint                                        refuse_files_until;
    std::optional<TimePoint>                         idle_since;
    // When to replace the connection because its relay credentials lapse: with no file coming, and at the
    // latest. Set while it runs through a relay.
    struct Renewal { TimePoint due, latest; };
    std::optional<Renewal> offered_renewal; // what the relay servers of this connection would need
    std::optional<Renewal> renewal;

    // The camera's channel.
    std::uint64_t                     wanted_camera = 0; // the open camera's id
    std::shared_ptr<rtc::DataChannel> camera_channel;
    std::uint64_t                     camera_channel_number = 0;
    bool                              camera_paused         = false;
    bool                              camera_kept           = false; // the user wants it although a download starves it

    // The files.
    std::deque<std::shared_ptr<Transfer>>  waiting; // for a channel
    std::vector<std::shared_ptr<Transfer>> active;
    std::atomic<std::uint64_t>             file_bytes{0};
    struct RateSample { TimePoint at; std::uint64_t bytes; };
    std::deque<RateSample>                 rate_samples;
    std::optional<TimePoint>               files_done_at;

    bool post(std::function<void()> task)
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        if (stopped)
            return false;
        tasks.push_back(std::move(task));
        queue_changed.notify_one();
        return true;
    }
    // Queues a task that only means something to the connection it comes from.
    void post_for(std::uint64_t number, std::function<void()> task)
    {
        post([this, number, task = std::move(task)] {
            if (number == connection && phase != Phase::Idle)
                task();
        });
    }

    void run()
    {
        std::unique_lock<std::mutex> lock(queue_mutex);
        while (!stopped) {
            lock.unlock();
            step(Clock::now());
            const auto wait = next_step(Clock::now());
            lock.lock();
            if (tasks.empty() && !stopped)
                queue_changed.wait_for(lock, wait);
            while (!tasks.empty() && !stopped) {
                std::function<void()> task = std::move(tasks.front());
                tasks.pop_front();
                lock.unlock();
                task();
                task = nullptr; // releases what it holds outside the lock
                lock.lock();
            }
        }
        // Nothing is queued any more. What is left runs too, so close_all() finds every file that waits.
        std::deque<std::function<void()>> last = std::exchange(tasks, {});
        lock.unlock();
        for (const auto& task : last)
            task();
        close_all("the connection is closed");
    }

    // ---- The connection ----

    bool needed() const { return wanted_camera != 0 || !waiting.empty() || !active.empty(); }

    void step(TimePoint now)
    {
        if (phase == Phase::Connecting && now >= connect_deadline)
            connection_lost(CameraUnavailableReason::PeerFailed, "timed out connecting to the printer");
        if (phase == Phase::Idle) {
            if (wanted_camera != 0 || !waiting.empty())
                connect(now);
            return;
        }
        if (!needed()) {
            if (!idle_since)
                idle_since = now;
            if (phase == Phase::Connecting || !serves_files || now - *idle_since >= limits.idle) {
                BOOST_LOG_TRIVIAL(info) << "cloud connection: nothing needs the printer, closing";
                disconnect();
                return;
            }
        } else {
            idle_since.reset();
        }
        if (renewal && now >= (active.empty() ? renewal->due : renewal->latest)) {
            BOOST_LOG_TRIVIAL(info) << "cloud connection: the relay credentials are about to lapse, connecting again";
            end_active("the connection is being renewed");
            disconnect();
            return;
        }
        give_way(now);
        if (peer)
            open_channels();
    }

    // How long the worker may sleep unless something happens.
    std::chrono::milliseconds next_step(TimePoint now) const
    {
        TimePoint next = now + std::chrono::hours(1);
        if (phase == Phase::Idle)
            next = wanted_camera != 0 || !waiting.empty() ? now : next;
        if (phase == Phase::Connecting)
            next = std::min(next, connect_deadline);
        if (idle_since)
            next = std::min(next, *idle_since + limits.idle);
        if (renewal)
            next = std::min(next, active.empty() ? renewal->due : renewal->latest);
        if (wanted_camera != 0 && (camera_paused || !active.empty()))
            next = std::min(next, now + RATE_SAMPLE);
        return std::max(std::chrono::duration_cast<std::chrono::milliseconds>(next - now), std::chrono::milliseconds(0));
    }

    void connect(TimePoint now)
    {
        const std::uint64_t number = ++connection;
        phase                      = Phase::Connecting;
        connect_deadline           = now + limits.connect;
        BOOST_LOG_TRIVIAL(info) << "cloud connection: connecting (" << number << ")";
        signaling = make_signaling ? make_signaling() : nullptr;
        if (!signaling) {
            connection_lost(CameraUnavailableReason::Error, "not signed in to OrcaCloud");
            return;
        }
        // The signaling channel ends its thread in close(), so these never outlive this object.
        signaling->on_ready = [this, number](std::vector<CameraIceServer> servers) {
            post_for(number, [this, servers = std::move(servers)] { create_peer(servers); });
        };
        signaling->on_answer = [this, number](std::string sdp) {
            post_for(number, [this, sdp = std::move(sdp)] { apply_answer(sdp); });
        };
        signaling->on_ice = [this, number](std::string candidate, std::string mid) {
            post_for(number, [this, candidate = std::move(candidate), mid = std::move(mid)] {
                if (answered)
                    add_candidate(candidate, mid);
                else
                    early_candidates.emplace_back(candidate, mid);
            });
        };
        signaling->on_unavailable = [this, number](CameraUnavailableReason reason, std::string detail) {
            post_for(number, [this, reason, detail = std::move(detail)] { connection_lost(reason, detail); });
        };
        signaling->open();
    }

    void create_peer(const std::vector<CameraIceServer>& servers)
    {
        if (peer)
            return;
        init_rtc_logger_once();
        rtc::Configuration configuration;
        configuration.maxMessageSize = MAX_MESSAGE_BYTES;
        // One offer carries every channel, also those opened later.
        configuration.disableAutoNegotiation = true;
        std::chrono::milliseconds lifetime{0};
        for (const CameraIceServer& server : servers) {
            if (server.lifetime.count() > 0)
                lifetime = lifetime.count() > 0 ? std::min<std::chrono::milliseconds>(lifetime, server.lifetime) : server.lifetime;
            try {
                rtc::IceServer ice_server(server.urls);
                ice_server.username = server.username;
                ice_server.password = server.credential;
                configuration.iceServers.emplace_back(std::move(ice_server));
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(warning) << "cloud connection: invalid ICE server: " << e.what();
            }
        }
        offered_renewal.reset();
        if (lifetime.count() > 0) {
            const TimePoint end = Clock::now() + lifetime;
            // Short-lived credentials still serve a good part of their life.
            offered_renewal = Renewal{end - std::min(limits.renew_before, lifetime / 2), end - std::min(limits.renew_latest, lifetime / 4)};
        }
        const std::uint64_t       number = connection;
        const std::weak_ptr<Impl> weak   = weak_from_this();
        try {
            peer = std::make_shared<rtc::PeerConnection>(std::move(configuration));
            peer->onLocalDescription([weak, number](rtc::Description description) {
                if (const auto self = weak.lock())
                    self->post_for(number, [impl = self.get(), sdp = std::string(description)] {
                        BOOST_LOG_TRIVIAL(info) << "cloud connection: sending the offer, " << sdp.size() << " bytes";
                        impl->signaling->send_offer(sdp);
                    });
            });
            peer->onLocalCandidate([weak, number](rtc::Candidate candidate) {
                if (const auto self = weak.lock())
                    self->post_for(number, [impl = self.get(), text = candidate.candidate(), mid = candidate.mid()] {
                        impl->signaling->send_ice(text, mid);
                    });
            });
            peer->onStateChange([weak, number](rtc::PeerConnection::State state) {
                if (const auto self = weak.lock())
                    self->post_for(number, [impl = self.get(), state] { impl->peer_state_changed(state); });
            });
            // The offer needs a channel to negotiate the data transport.
            open_channels();
            if (active.empty() && !camera_channel) {
                disconnect(); // what asked for the connection is gone
                return;
            }
            peer->setLocalDescription(rtc::Description::Type::Offer);
        } catch (const std::exception& e) {
            connection_lost(CameraUnavailableReason::PeerFailed, e.what());
        }
    }

    void apply_answer(const std::string& sdp)
    {
        if (!peer || answered)
            return;
        BOOST_LOG_TRIVIAL(info) << "cloud connection: applying the answer, " << sdp.size() << " bytes";
        try {
            peer->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Answer));
        } catch (const std::exception& e) {
            connection_lost(CameraUnavailableReason::PeerFailed, e.what());
            return;
        }
        answered = true;
        for (const auto& [candidate, mid] : std::exchange(early_candidates, {}))
            add_candidate(candidate, mid);
    }

    void add_candidate(const std::string& candidate, const std::string& mid)
    {
        try {
            peer->addRemoteCandidate(rtc::Candidate(candidate, mid));
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "cloud connection: candidate refused: " << e.what();
        }
    }

    void peer_state_changed(rtc::PeerConnection::State state)
    {
        using State = rtc::PeerConnection::State;
        if (state == State::Failed || state == State::Disconnected || state == State::Closed) {
            connection_lost(CameraUnavailableReason::PeerFailed, phase == Phase::Connected ? "the connection to the printer dropped" :
                                                                                           "no connection to the printer");
            return;
        }
        if (state != State::Connected || phase == Phase::Connected)
            return;
        phase = Phase::Connected;
        // The data flows from here on, so losing the signaling socket no longer ends it.
        signaling->peer_connected();
        rtc::Candidate local, remote;
        const bool     relayed = peer->getSelectedCandidatePair(&local, &remote) && local.type() == rtc::Candidate::Type::Relayed;
        renewal                = relayed ? offered_renewal : std::nullopt;
        BOOST_LOG_TRIVIAL(info) << "cloud connection: connected" << (relayed ? " through a relay" : "");
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "peer_connected", {{"relayed", relayed}}));
        for (const auto& transfer : active)
            transfer->start();
    }

    // Ends the connection itself; what was open on it is the caller's to end or keep.
    void disconnect()
    {
        ++connection; // what is still queued for it no longer counts
        phase    = Phase::Idle;
        answered = false;
        early_candidates.clear();
        idle_since.reset();
        renewal.reset();
        rate_samples.clear();
        ++camera_channel_number;
        camera_channel.reset();
        // Tells the printer, through the Cloud, that the viewer is done.
        if (signaling)
            signaling->close();
        signaling.reset();
        if (peer)
            peer->close();
        peer.reset();
    }

    void connection_lost(CameraUnavailableReason reason, const std::string& detail)
    {
        BOOST_LOG_TRIVIAL(warning) << "cloud connection: " << detail;
        const bool was_connected = phase == Phase::Connected;
        end_active(detail);
        disconnect();
        if (!was_connected) {
            // Every file that waits would wait for the same failure again.
            for (const auto& transfer : std::exchange(waiting, {}))
                transfer->end(detail);
            refuse_files_until = Clock::now() + limits.refuse_files;
        }
        end_camera(reason, detail);
    }

    void close_all(const std::string& why)
    {
        end_active(why);
        if (phase != Phase::Idle)
            disconnect();
        for (const auto& transfer : std::exchange(waiting, {}))
            transfer->end(why);
        end_camera(CameraUnavailableReason::Closed, why);
    }

    void open_channels()
    {
        try {
            if (wanted_camera != 0 && !camera_channel && !camera_paused)
                open_camera_channel();
            while (active.size() < MAX_FILE_CHANNELS && !waiting.empty()) {
                const std::shared_ptr<Transfer> transfer = std::move(waiting.front());
                waiting.pop_front();
                active.push_back(transfer);
                open_file_channel(transfer);
            }
        } catch (const std::exception& e) {
            // libdatachannel runs out of stream numbers on a connection that has served very many files.
            connection_lost(CameraUnavailableReason::PeerFailed, std::string("cannot open a channel: ") + e.what());
        }
    }

    // ---- The camera ----

    void open_camera_channel()
    {
        const std::uint64_t number = ++camera_channel_number;
        const std::uint64_t id     = wanted_camera;
        rtc::DataChannelInit init;
        init.reliability.unordered = true;
        init.protocol              = "orca-jpeg"; // one whole JPEG per message
        camera_channel             = peer->createDataChannel("camera", init);
        const std::weak_ptr<Impl> weak = weak_from_this();
        camera_channel->onOpen([] { BOOST_LOG_TRIVIAL(info) << "cloud connection: camera channel open"; });
        camera_channel->onMessage(
            [weak, id](rtc::binary jpeg) {
                if (const auto self = weak.lock())
                    self->pass_frame(id, std::move(jpeg));
            },
            [weak, number](rtc::string text) {
                const nlohmann::json message = nlohmann::json::parse(text, nullptr, false);
                if (!message.is_object() || message.value("type", "") != "unavailable")
                    return;
                const std::string reason = message.value("reason", "");
                if (const auto self = weak.lock())
                    self->camera_channel_ended(number,
                                               reason == "busy"     ? CameraUnavailableReason::Busy :
                                               reason == "disabled" ? CameraUnavailableReason::Disabled :
                                                                      CameraUnavailableReason::Error,
                                               "the printer refused the camera: " + reason);
            });
        camera_channel->onClosed([weak, number] {
            if (const auto self = weak.lock())
                self->camera_channel_ended(number, CameraUnavailableReason::Closed, "the printer closed the camera channel");
        });
    }

    // From the channel's callbacks, so also while the worker closes the channel itself, which gives it a
    // new number first.
    void camera_channel_ended(std::uint64_t number, CameraUnavailableReason reason, const std::string& detail)
    {
        post([this, number, reason, detail] {
            if (number == camera_channel_number && camera_channel)
                end_camera(reason, detail);
        });
    }

    void close_camera_channel()
    {
        ++camera_channel_number;
        if (const auto channel = std::exchange(camera_channel, nullptr))
            channel->close();
    }

    void pass_frame(std::uint64_t id, std::vector<std::byte> jpeg)
    {
        std::lock_guard<std::recursive_mutex> lock(camera_mutex);
        if (camera_id == id && camera_events.on_frame)
            camera_events.on_frame(std::move(jpeg));
    }

    void want_camera(std::uint64_t id)
    {
        drop_camera(wanted_camera);
        wanted_camera = id;
        rate_samples.clear();
    }

    void drop_camera(std::uint64_t id)
    {
        if (wanted_camera != id)
            return;
        close_camera_channel();
        wanted_camera = 0;
        // Whoever stops a paused camera and starts it again wants the picture in spite of the download.
        if (std::exchange(camera_paused, false))
            camera_kept = true;
    }

    void end_camera(CameraUnavailableReason reason, const std::string& detail)
    {
        const std::uint64_t id = wanted_camera;
        if (id == 0)
            return;
        drop_camera(id);
        std::lock_guard<std::recursive_mutex> lock(camera_mutex);
        if (camera_id != id)
            return;
        camera_id                 = 0;
        const CameraEvents events = std::exchange(camera_events, {});
        if (events.on_ended)
            events.on_ended(reason, detail);
    }

    void pause_camera(bool pause)
    {
        camera_paused = pause;
        if (pause)
            close_camera_channel();
        BOOST_LOG_TRIVIAL(info) << "cloud connection: camera " << (pause ? "paused for a download" : "resumed");
        std::lock_guard<std::recursive_mutex> lock(camera_mutex);
        if (camera_id == wanted_camera && camera_events.on_paused)
            camera_events.on_paused(pause);
    }

    // ---- Files ----

    void add_transfer(const std::shared_ptr<Transfer>& transfer)
    {
        if (phase == Phase::Idle && Clock::now() < refuse_files_until)
            transfer->end("the last attempt to reach the printer failed");
        else
            waiting.push_back(transfer);
    }

    // The thread that waited for it is done with it: the whole file came, or it gave up.
    void remove_transfer(const std::shared_ptr<Transfer>& transfer)
    {
        waiting.erase(std::remove(waiting.begin(), waiting.end(), transfer), waiting.end());
        active.erase(std::remove(active.begin(), active.end(), transfer), active.end());
        if (const auto channel = std::exchange(transfer->channel, nullptr))
            channel->close();
    }

    void end_active(const std::string& why)
    {
        for (const auto& transfer : std::exchange(active, {})) {
            transfer->end(why); // first, as closing the channel would give a reason of its own
            transfer->channel.reset();
        }
    }

    void open_file_channel(const std::shared_ptr<Transfer>& transfer)
    {
        rtc::DataChannelInit init;
        init.protocol     = "orca-file-v1";
        transfer->channel = peer->createDataChannel("file", init);
        const std::weak_ptr<Impl>             weak         = weak_from_this();
        const std::weak_ptr<rtc::DataChannel> weak_channel = transfer->channel;
        transfer->channel->onOpen([weak_channel, transfer] {
            try {
                if (const auto channel = weak_channel.lock())
                    channel->send(transfer->request);
            } catch (const std::exception& e) {
                transfer->end(e.what());
            }
        });
        transfer->channel->onMessage(
            [weak, transfer](rtc::binary bytes) {
                transfer->received += bytes.size();
                if (const auto self = weak.lock())
                    self->file_bytes += bytes.size();
                std::lock_guard<std::mutex> lock(transfer->mutex);
                transfer->body.push_back(std::move(bytes));
                transfer->changed.notify_all();
            },
            [transfer](rtc::string text) {
                std::lock_guard<std::mutex> lock(transfer->mutex);
                transfer->head = std::move(text);
                transfer->changed.notify_all();
            });
        transfer->channel->onClosed([transfer] { transfer->end("the printer closed the file channel"); });
        if (phase == Phase::Connected)
            transfer->start();
    }

    // ---- The camera against a download ----

    std::uint64_t bytes_to_come() const
    {
        std::uint64_t bytes = 0;
        for (const auto& transfer : active)
            bytes += transfer->remaining();
        return bytes;
    }
    bool big_download_running() const { return bytes_to_come() >= limits.big_download; }

    // Over a slow link a big download starves the picture, and the picture slows the download. So the camera
    // closes its channel until the files are done, unless the user started it again after that.
    void give_way(TimePoint now)
    {
        if (active.empty() && waiting.empty()) {
            rate_samples.clear();
            camera_kept = false;
            if (!camera_paused) {
                files_done_at.reset();
            } else if (!files_done_at) {
                files_done_at = now;
            } else if (now - *files_done_at >= limits.camera_back) {
                files_done_at.reset();
                pause_camera(false);
            }
            return;
        }
        files_done_at.reset();
        if (!camera_channel || camera_kept || !big_download_running()) {
            rate_samples.clear();
            return;
        }
        if (rate_samples.empty() || now - rate_samples.back().at >= RATE_SAMPLE)
            rate_samples.push_back({now, file_bytes});
        while (rate_samples.size() > 1 && now - rate_samples[1].at >= limits.rate_window)
            rate_samples.pop_front();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - rate_samples.front().at);
        if (elapsed < limits.rate_window)
            return;
        const std::uint64_t rate = (file_bytes - rate_samples.front().bytes) * 1000 / static_cast<std::uint64_t>(std::max<std::int64_t>(elapsed.count(), 1));
        if (rate < limits.slow_rate)
            pause_camera(true);
    }
};

CloudPrinterConnection::CloudPrinterConnection(SignalingFactory make_signaling) : CloudPrinterConnection(std::move(make_signaling), Limits()) {}

CloudPrinterConnection::CloudPrinterConnection(SignalingFactory make_signaling, const Limits& limits)
    : m_impl(std::make_shared<Impl>(std::move(make_signaling), limits))
{
    m_impl->worker = std::thread([impl = m_impl.get()] { impl->run(); });
}

CloudPrinterConnection::~CloudPrinterConnection() { shut_down(); }

void CloudPrinterConnection::set_serves_files(bool serves_files) { m_impl->serves_files = serves_files; }

std::uint64_t CloudPrinterConnection::open_camera(CameraEvents events)
{
    CameraEvents  replaced;
    std::uint64_t id = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(m_impl->camera_mutex);
        id                = ++m_impl->last_camera_id;
        m_impl->camera_id = id;
        replaced          = std::exchange(m_impl->camera_events, std::move(events));
    }
    if (replaced.on_ended)
        replaced.on_ended(CameraUnavailableReason::Closed, "another view took the camera");
    if (!m_impl->post([impl = m_impl.get(), id] { impl->want_camera(id); })) {
        CameraEvents refused;
        {
            std::lock_guard<std::recursive_mutex> lock(m_impl->camera_mutex);
            if (m_impl->camera_id == id)
                refused = std::exchange(m_impl->camera_events, {});
        }
        if (refused.on_ended)
            refused.on_ended(CameraUnavailableReason::Closed, "the connection is closed");
    }
    return id;
}

void CloudPrinterConnection::close_camera(std::uint64_t id)
{
    {
        std::lock_guard<std::recursive_mutex> lock(m_impl->camera_mutex);
        if (m_impl->camera_id == id) {
            m_impl->camera_id     = 0;
            m_impl->camera_events = {};
        }
    }
    m_impl->post([impl = m_impl.get(), id] { impl->drop_camera(id); });
}

CloudPrinterConnection::FileAnswer CloudPrinterConnection::get_file(const std::string& target,
                                                                    const std::map<std::string, std::string>& headers,
                                                                    const FileBodyFn& on_body,
                                                                    const std::function<bool()>& cancelled)
{
    FileAnswer     answer;
    nlohmann::json request{{"get", target}};
    if (!headers.empty())
        request["headers"] = headers;
    const auto transfer = std::make_shared<Transfer>();
    transfer->request   = request.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (transfer->request.size() > MAX_FILE_REQUEST_BYTES) {
        answer.error = "the request is too long";
        return answer;
    }
    const std::shared_ptr<Impl> impl = m_impl;
    if (!impl->post([impl = impl.get(), transfer] { impl->add_transfer(transfer); })) {
        answer.error = "the connection is closed";
        return answer;
    }
    // However this ends, the channel closes: the printer stops sending, and the next file gets its place.
    struct Release
    {
        Impl&                            impl;
        const std::shared_ptr<Transfer>& transfer;
        ~Release() { impl.post([&impl = impl, transfer = transfer] { impl.remove_transfer(transfer); }); }
    } release{*impl, transfer};

    const auto began    = Clock::now();
    auto       heard_at = began;
    std::uint64_t length = 0, received = 0;
    const auto finish = [&](const std::string& error) {
        answer.error = error;
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
            "files", "file_channel",
            {{"target", target}, {"status", answer.status}, {"length", length}, {"received", received}, {"error", error},
             {"ms", std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count()}}));
        return answer;
    };
    while (true) {
        std::optional<std::string> head;
        std::deque<rtc::binary>    body;
        bool                       started = false, ended = false;
        std::string                error;
        {
            std::unique_lock<std::mutex> lock(transfer->mutex);
            transfer->changed.wait_for(lock, CANCEL_POLL,
                                       [&] { return transfer->head || !transfer->body.empty() || transfer->ended; });
            head    = std::exchange(transfer->head, std::nullopt);
            body    = std::exchange(transfer->body, {});
            started = transfer->started;
            ended   = transfer->ended;
            error   = transfer->error;
        }
        if (cancelled && cancelled()) {
            answer.cancelled = true;
            return finish("cancelled");
        }
        const auto now = Clock::now();
        if (head || !body.empty() || !started)
            heard_at = now;
        if (head && answer.status == 0) {
            if (!parse_file_head(*head, answer, length)) {
                answer = {};
                return finish("the printer's answer is malformed");
            }
            transfer->length = length;
        }
        const bool streamed = on_body && (answer.status == 200 || answer.status == 206);
        for (const rtc::binary& bytes : body) {
            received += bytes.size();
            if (answer.status == 0 || received > length)
                return finish("the printer sent more than it announced");
            const char* data = reinterpret_cast<const char*>(bytes.data());
            if (!streamed)
                answer.body.append(data, bytes.size());
            else if (!on_body(answer, data, bytes.size())) {
                answer.cancelled = true;
                return finish("cancelled");
            }
        }
        if (answer.status != 0 && received == length) {
            answer.complete = true;
            return finish({});
        }
        if (ended)
            return finish(error);
        if (now - heard_at >= impl->limits.silence)
            return finish("the printer stopped answering");
    }
}

void CloudPrinterConnection::close()
{
    m_impl->post([impl = m_impl.get()] { impl->close_all("the connection is closed"); });
}

void CloudPrinterConnection::shut_down()
{
    {
        std::lock_guard<std::mutex> lock(m_impl->queue_mutex);
        m_impl->stopped = true;
        m_impl->queue_changed.notify_all();
    }
    // From the worker itself this would wait for its own end; the worker never owns the connection.
    if (m_impl->worker.joinable())
        m_impl->worker.join();
}

} // namespace Slic3r
