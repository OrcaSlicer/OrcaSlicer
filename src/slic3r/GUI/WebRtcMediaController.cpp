#include "WebRtcMediaController.hpp"

#include "slic3r/Utils/CloudPrinterConnection.hpp"
#include "slic3r/Utils/ICameraSignalingChannel.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <wx/image.h>
#include <wx/gdicmn.h>
#include <wx/mediactrl.h>
#include <wx/mstream.h>

#include <boost/log/trivial.hpp>

namespace Slic3r { namespace GUI {

WebRtcMediaController::WebRtcMediaController(std::function<void(const wxImage&, wxSize)> frame_sink,
                                             std::function<void(Status)> on_status)
    : m_frame_sink(std::move(frame_sink))
    , m_on_status(std::move(on_status))
{
}

WebRtcMediaController::~WebRtcMediaController()
{
    Stop();
}

void WebRtcMediaController::report(Status status)
{
    status.epoch = m_epoch.load();
    BOOST_LOG_TRIVIAL(info) << "WebRTC: report kind=" << static_cast<int>(status.kind)
                            << " code=" << static_cast<int>(status.code) << " epoch=" << status.epoch;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (status.kind == Status::Connecting)
            m_state = static_cast<wxMediaState>(4);
        else if (status.kind == Status::Playing)
            m_state = wxMEDIASTATE_PLAYING;
        else if (status.kind == Status::Paused)
            m_state = wxMEDIASTATE_PAUSED;
        else
            m_state = static_cast<wxMediaState>(3);
    }
    if (m_on_status)
        m_on_status(status);
}

void WebRtcMediaController::set_connection(std::shared_ptr<CloudPrinterConnection> connection)
{
    m_pending_connection = std::move(connection);
}

void WebRtcMediaController::Play()
{
    std::shared_ptr<CloudPrinterConnection> connection = std::move(m_pending_connection);
    // Tear down any previous attempt WITHOUT notifying: the Stopped that would
    // otherwise be delivered (async, via CallAfter) races the new attempt's
    // Connecting and makes the consumer cancel a session that is mid-connect.
    teardown(false);
    if (!connection)
        return;

    m_epoch.fetch_add(1);
    m_alive.store(true);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_jpeg_queue.clear();
        m_video_size = wxDefaultSize;
        m_paused = false;
        m_has_frame = false;
        m_last_frame_time = {};
    }

    m_decode_thread = std::thread([this] { decode_loop(); });
    report({Status::Connecting});
    CloudPrinterConnection::CameraEvents events;
    events.on_frame  = [this](std::vector<std::byte> jpeg) { enqueue_jpeg(std::move(jpeg)); };
    events.on_paused = [this](bool paused) { on_paused(paused); };
    events.on_ended  = [this](CameraUnavailableReason reason, std::string detail) {
        BOOST_LOG_TRIVIAL(warning) << "WebRTC camera ended: " << detail;
        on_ended(reason);
    };
    m_connection = std::move(connection);
    m_camera     = m_connection->open_camera(std::move(events));
}

void WebRtcMediaController::Stop()
{
    teardown(true);
}

void WebRtcMediaController::teardown(bool notify)
{
    const bool was_alive = m_alive.exchange(false);
    if (!was_alive && !m_decode_thread.joinable())
        return;

    m_cond.notify_all();
    // Outside m_mutex, which the camera's events take. None of them runs after this.
    if (m_connection)
        m_connection->close_camera(m_camera);
    m_connection.reset();
    if (m_decode_thread.joinable())
        m_decode_thread.join();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_jpeg_queue.clear();
    }
    if (was_alive && notify)
        report({Status::Stopped});
}

wxMediaState WebRtcMediaController::GetState()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state;
}

wxSize WebRtcMediaController::GetVideoSize() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_video_size;
}

void WebRtcMediaController::on_paused(bool paused)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_paused = paused;
        // The first frame after the pause reports Playing again.
        m_has_frame = false;
        m_jpeg_queue.clear();
    }
    if (paused)
        report({Status::Paused});
}

void WebRtcMediaController::on_ended(CameraUnavailableReason reason)
{
    Status::Code code = Status::UNAVAILABLE_ERROR;
    switch (reason) {
    case CameraUnavailableReason::Busy: code = Status::UNAVAILABLE_BUSY; break;
    case CameraUnavailableReason::Disabled: code = Status::UNAVAILABLE_DISABLED; break;
    case CameraUnavailableReason::Closed: code = Status::SIGNALING_CLOSED; break;
    case CameraUnavailableReason::SignInRefused: code = Status::UNAVAILABLE_SIGN_IN_REFUSED; break;
    case CameraUnavailableReason::PeerFailed: code = Status::ICE_FAILED; break;
    case CameraUnavailableReason::Error: break;
    }
    report({Status::Failed, code});
}

void WebRtcMediaController::enqueue_jpeg(std::vector<std::byte> jpeg)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_jpeg_queue.size() >= 4)
        m_jpeg_queue.pop_front();
    m_jpeg_queue.emplace_back(std::move(jpeg));
    m_cond.notify_one();
}

void WebRtcMediaController::deliver_jpeg(std::vector<std::byte> jpeg)
{
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_last_frame_time != std::chrono::steady_clock::time_point{} &&
            now - m_last_frame_time < std::chrono::milliseconds(33))
            return;
        m_last_frame_time = now;
    }
    wxMemoryInputStream stream(jpeg.data(), jpeg.size());
    wxImage image;
    if (!image.LoadFile(stream, wxBITMAP_TYPE_JPEG)) {
        report({Status::Failed, Status::DECODE_ERROR});
        return;
    }
    bool first_frame = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_paused)
            return; // it came before the pause
        m_video_size = image.GetSize();
        first_frame = !m_has_frame;
        m_has_frame = true;
    }
    if (m_frame_sink)
        m_frame_sink(image, image.GetSize());
    if (first_frame)
        report({Status::Playing});
}

void WebRtcMediaController::decode_loop()
{
    int stall_polls = 0;
    std::unique_lock<std::mutex> lock(m_mutex);
    while (m_alive.load()) {
        const bool woke = m_cond.wait_for(lock, std::chrono::seconds(2), [this] {
            return !m_alive.load() || !m_jpeg_queue.empty();
        });
        if (!m_alive.load())
            break;
        if (!woke && !m_has_frame && !m_paused) {
            lock.unlock();
            BOOST_LOG_TRIVIAL(info) << "WebRTC: waiting for frames";
            if (++stall_polls >= 20) { // ~40 s with no frame, covering the 30 s connection deadline
                report({Status::Failed, Status::TIMEOUT});
                lock.lock();
                break;
            }
            lock.lock();
            continue;
        }
        stall_polls = 0;
        if (!m_jpeg_queue.empty()) {
            auto jpeg = std::move(m_jpeg_queue.front());
            m_jpeg_queue.pop_front();
            lock.unlock();
            deliver_jpeg(std::move(jpeg));
            lock.lock();
        }
    }
}

}} // namespace Slic3r::GUI
