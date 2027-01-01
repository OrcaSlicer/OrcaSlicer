#include "MediaPlayCtrl.h"
#include "Printer/CameraPlaybackPolicy.hpp"
#include "Printer/CameraSource.hpp"
#include "Printer/VirtualCameraTools.hpp"
#include "slic3r/Utils/CameraStream.hpp"
#include "WebMediaController.hpp"
#include "IPrinterAgent.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/Label.hpp"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevManager.h"
#include "libslic3r_version.h"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "libslic3r/AppConfig.hpp"
#include "I18N.hpp"


#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/chrono/duration.hpp>
#include <boost/log/trivial.hpp>
#include <boost/thread/lock_types.hpp>
#include <memory>
#include <string>
#include "libslic3r/Utils.hpp"
#include <slic3r/GUI/WebRtcMediaController.hpp>
#include "slic3r/GUI/wxMediaCtrl3.h"
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/colour.h>
#include <wx/dataobj.h>
#include <wx/image.h>
#include <wx/datetime.h>
#include <variant>
#include <utility>
#include <wx/mediactrl.h>
#include <wx/panel.h>
#include <wx/utils.h>
#include <wx/uri.h>
#include <wx/clipbrd.h>
#include "wx/evtloop.h"

class wxImage;

namespace Slic3r {
namespace GUI {

// The failure code a WebRTC status sets. The camera player's error codes include 2, which
// tells the user to reinstall the system player, so WebRTC failures use codes of their own
// that it doesn't list: they show the network message and are retried. A busy printer keeps
// code 1, which means the same there and stops the retries. A disabled camera and a refused
// sign-in bring their own message and clear the retry in on_webrtc_status.
static int webrtc_failed_code(WebRtcMediaController::Status::Code code)
{
    if (code == WebRtcMediaController::Status::UNAVAILABLE_BUSY)
        return 1;
    return 10 + static_cast<int>(code);
}

MediaPlayCtrl::MediaPlayCtrl(wxWindow *parent, wxMediaCtrl3 *media_ctrl, const wxPoint &pos, const wxSize &size)
    : wxPanel(parent, wxID_ANY, pos, size)
    , m_media_ctrl(media_ctrl)
    , m_active_media_controller(media_ctrl)
{
    SetLabel("MediaPlayCtrl");
    SetBackgroundColour(*wxWHITE);
    m_media_ctrl->Bind(wxEVT_MEDIA_STATECHANGED, &MediaPlayCtrl::onStateChanged, this);
    m_media_ctrl->SetIdleImage(from_u8(resources_dir() + "/images/live_stream_default.png"));

    m_button_play = new Button(this, "", "media_play", wxBORDER_NONE);
    m_button_play->SetCanFocus(false);

    m_label_status = new Label(this, "");
    m_label_status->SetForegroundColour(wxColour("#323A3C"));

    m_label_stat = new Label(this, "");
    m_label_stat->SetForegroundColour(wxColour("#323A3C"));
    m_media_ctrl->Bind(EVT_MEDIA_CTRL_STAT, [this](auto & e) {
        if (camera_stat_debug_size_enabled()) {
            wxSize size = m_media_ctrl->GetVideoSize();
            m_label_stat->SetLabel(e.GetString() + wxString::Format(" VS:%ix%i", size.x, size.y));
        }
    });

    m_button_play->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](auto &e) { TogglePlay(); });
    m_button_play->Bind(wxEVT_RIGHT_UP, [this](auto & e) {
        if (m_active_media_controller)
            m_active_media_controller->Play();
    });
    // Orca: live-view FAQ link binding removed (vendor URL)

    Bind(wxEVT_RIGHT_UP, [this](auto & e) {
        wxClipboard & c = *wxTheClipboard;
        if (c.Open()) {
            if (wxGetKeyState(WXK_SHIFT)) {
                if (c.IsSupported(wxDF_TEXT)) {
                    wxTextDataObject data;
                    c.GetData(data);
                    Stop();
                    m_url = data.GetText();
                    m_camera_setup.backend_id.clear();
                    load();
                }
            } else {
                c.SetData(new wxTextDataObject(m_url));
            }
            c.Close();
        }
    });

    wxBoxSizer * sizer = new wxBoxSizer(wxHORIZONTAL);
    sizer->Add(m_button_play, 0, wxEXPAND | wxALL, 0);
    sizer->Add(m_label_stat, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(25));
    sizer->AddStretchSpacer(1);
    sizer->Add(m_label_status, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(25));
    SetSizer(sizer);

    m_thread = boost::thread([this] {
        media_proc();
    });

    parent->Bind(wxEVT_SHOW, &MediaPlayCtrl::on_show_hide, this);
    parent->GetParent()->GetParent()->Bind(wxEVT_SHOW, &MediaPlayCtrl::on_show_hide, this);
}

MediaPlayCtrl::~MediaPlayCtrl()
{
    m_pending_playback.reset();
    m_pending_virtual_camera.reset();
    m_token.reset();
    // A late snapshot failure report must not reach this object once it is gone.
    if (auto *web_ctrl = dynamic_cast<WebMediaController *>(m_web_ctrl))
        web_ctrl->set_failure_callback(nullptr);
    if (m_webrtc_ctrl)
        m_webrtc_ctrl->Stop();
    m_media_ctrl->EndExternalStream();
    {
        boost::unique_lock lock(m_mutex);
        m_tasks.push_back({"<exit>", nullptr});
        m_cond.notify_all();
    }
    while (!m_thread.try_join_for(boost::chrono::milliseconds(10))) {
        wxEventLoopBase::GetActive()->Yield();
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": " << this;
}

void MediaPlayCtrl::SetWebMediaController(IMediaController *ctrl)
{
    m_web_ctrl = ctrl;
    if (auto *web_ctrl = dynamic_cast<WebMediaController *>(m_web_ctrl)) {
        // The snapshot page reports when it stops receiving frames. The weak token keeps a queued
        // report from reaching a destroyed MediaPlayCtrl.
        web_ctrl->set_failure_callback([this, token = std::weak_ptr<int>(m_token)] {
            if (token.expired())
                return;
            CallAfter([this, token] {
                if (token.expired())
                    return;
                // Only a snapshot the user did not stop is a failure, and it is not reopened here.
                if (m_camera_setup.mode != CameraStreamMode::http_snapshot || m_web_user_stopped || m_last_state == MEDIASTATE_IDLE)
                    return;
                m_failed_code = 3;
                Stop(_L("Failed to load the camera stream."));
            });
        });
    }
    set_active_media_controller(current_mode());
}

bool plays_agent_camera_url(CameraStreamMode mode)
{
    return mode == CameraStreamMode::http || mode == CameraStreamMode::https || mode == CameraStreamMode::http_snapshot ||
           mode == CameraStreamMode::rtsp;
}

void MediaPlayCtrl::set_active_media_controller(CameraStreamMode mode)
{
    switch (mode) {
    case CameraStreamMode::http_snapshot:
        if (auto *web_ctrl = dynamic_cast<WebMediaController *>(m_web_ctrl))
            web_ctrl->set_mode(mode);
        m_active_media_controller = m_web_ctrl;
        break;
    case CameraStreamMode::webrtc:
        if (!m_webrtc_ctrl) {
            m_webrtc_ctrl = std::make_unique<WebRtcMediaController>(
                [this](const wxImage& image, wxSize size) { m_media_ctrl->SetExternalFrame(image, size); },
                [this, token = std::weak_ptr<int>(m_token)](WebRtcMediaController::Status status) {
                    if (token.expired())
                        return;
                    CallAfter([this, status] { on_webrtc_status(status); });
                });
        }
        m_active_media_controller = m_webrtc_ctrl.get();
        break;
    default:
        m_active_media_controller = m_media_ctrl;
        break;
    }
}

CameraStreamMode MediaPlayCtrl::current_mode() const
{
    auto agent = wxGetApp().getAgent();
    return agent ? agent->get_camera_stream_mode() : CameraStreamMode::none;
}

void MediaPlayCtrl::apply_camera_orientation()
{
    // A printer that reports none gets the plain frame, not the previous printer's turn.
    auto agent         = wxGetApp().getAgent();
    auto printer_agent = agent ? agent->get_printer_agent() : nullptr;
    const CameraOrientation orientation = printer_agent ? printer_agent->get_camera_orientation() : CameraOrientation{};
    m_media_ctrl->SetOrientation(orientation);
    if (auto* web_ctrl = dynamic_cast<WebMediaController*>(m_web_ctrl))
        web_ctrl->set_orientation(orientation);
}

void MediaPlayCtrl::update_idle_image()
{
    m_media_ctrl->SetIdleImage(camera_idle_image_path());
}

CameraOpenOptions MediaPlayCtrl::camera_open_options(CameraPurpose purpose) const
{
    CameraOpenOptions options;
    options.purpose        = purpose;
    options.enabled        = IsEnabled();
    options.exists         = m_camera_setup.exists;
    options.client_id      = wxGetApp().app_config->get("slicer_uuid");
    options.client_version = SLIC3R_VERSION;
    options.refresh_url    = camera_refresh_callback_string();
    return options;
}

void MediaPlayCtrl::handle_camera_failure(const CameraFailure& failure)
{
    m_failed_code = failure.code;
    if (failure.problem == CameraProblem::AddressRequired) {
        if (!failure.attempted_url.empty())
            m_url = from_u8(failure.attempted_url);
        m_last_state = MEDIASTATE_INITIALIZING;
        m_button_play->SetIcon("media_stop");
        Stop(camera_problem_message(failure.problem));
        return;
    }
    Stop(camera_problem_message(failure.problem));
    if (failure.problem == CameraProblem::Busy)
        m_failed_retry = 0;
}

void MediaPlayCtrl::clear_deferred_play()
{
    m_deferred_play.reset();
}

void MediaPlayCtrl::defer_play(std::string const & dev_id, CameraStreamMode mode, CameraAcquisition acquisition)
{
    m_deferred_play = DeferredPlay{dev_id, mode, acquisition};
}

bool MediaPlayCtrl::resume_deferred_play(bool descriptor_enabled)
{
    if (!m_deferred_play)
        return false;
    if (m_deferred_play->dev_id != m_machine ||
        m_deferred_play->mode != m_camera_setup.mode ||
        m_deferred_play->acquisition != m_camera_setup.acquisition)
        return false;
    if (m_last_state != MEDIASTATE_IDLE || !IsShownOnScreen() ||
        m_suspended.load(std::memory_order_acquire))
        return false;
    if (!descriptor_enabled)
        return false;
    if (m_next_retry.IsValid() && wxDateTime::Now() < m_next_retry)
        return false;
    m_deferred_play.reset();
    Play();
    return true;
}

void MediaPlayCtrl::SetMachineObject(MachineObject* obj)
{
    update_idle_image();

    auto agent = wxGetApp().getAgent();
    const CameraStreamMode mode = current_mode();
    const CameraAcquisition acquisition = agent ? agent->camera_acquisition() : CameraAcquisition::Reported;

    const bool uses_local_camera_url = plays_agent_camera_url(mode);
    const bool uses_webrtc = mode == CameraStreamMode::webrtc;
    const bool requested_playback = uses_requested_playback(acquisition, mode);
    const bool requested_agent = acquisition == CameraAcquisition::Requested;

    const CameraDeviceSnapshot snapshot = capture_camera_snapshot(obj, acquisition);
    const CameraDescriptor descriptor = agent ? agent->describe_camera(mode, snapshot) : CameraDescriptor{};
    const std::string machine = snapshot.dev_id;

    const CameraStreamMode previous_mode = m_camera_setup.mode;
    const bool was_reported_playback = plays_agent_camera_url(previous_mode);
    const bool mode_changed = mode != previous_mode;
    const bool device_changed = machine != m_machine;
    const bool acquisition_changed = acquisition != m_camera_setup.acquisition;

    if (mode_changed) {
        if (m_last_state != MEDIASTATE_IDLE) {
            m_failed_code = 0; // a mode switch is not a stream failure - don't arm back-off
            Stop(" ");
        }
    }
    set_active_media_controller(mode);
    apply_camera_orientation();

    bool camera_exists = false;
    bool changed = mode_changed || device_changed || acquisition_changed;

    if (uses_local_camera_url) {
        camera_exists = descriptor.exists;
        Enable(descriptor.enabled);
        // Another camera of the same printer can differ only in its orientation
        changed = changed || descriptor.url != m_agent_camera_url || descriptor.orientation != m_agent_camera_orientation;
        m_agent_camera_url = descriptor.url;
        m_agent_camera_orientation = descriptor.orientation;
        m_url = from_u8(descriptor.url);
    } else if (uses_webrtc) {
        camera_exists = descriptor.exists;
        Enable(descriptor.enabled);
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::SetMachineObject webrtc: changed=" << changed
                                << " last_state=" << m_last_state << " web_user_stopped=" << m_web_user_stopped;
        m_url.clear();
        m_agent_camera_url.clear();
        m_agent_camera_orientation = {};
    } else if (requested_playback) {
        camera_exists = descriptor.exists;
        Enable(descriptor.enabled);
        if (was_reported_playback) {
            // Leaving reported URL playback must not keep its URL or turn.
            m_url.clear();
            m_agent_camera_url.clear();
            m_agent_camera_orientation = {};
        }
    } else {
        // The active agent reports no camera stream (OPCP 08: no usable ipcam.streams entry).
        const bool had_camera = m_camera_setup.exists;
        camera_exists = false;
        Enable(false);
        changed = changed || !m_agent_camera_url.empty() || had_camera;
        m_url.clear();
        m_agent_camera_url.clear();
        m_agent_camera_orientation = {};
    }

    // Publish the routing together with the snapshot and backend it was built from.
    m_camera_setup.mode        = mode;
    m_camera_setup.acquisition = acquisition;
    m_camera_setup.snapshot    = snapshot;
    m_camera_setup.backend_id  = descriptor.backend_id;
    m_camera_setup.exists      = camera_exists;

    if (mode_changed || device_changed || acquisition_changed) {
        m_pending_playback.reset();
        m_pending_virtual_camera.reset();
    }
    if (machine.empty() ||
        (m_deferred_play && (m_deferred_play->dev_id != machine ||
                             m_deferred_play->mode != mode ||
                             m_deferred_play->acquisition != acquisition)))
        clear_deferred_play();

    if (device_changed)
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl switch machine: " << machine;

    if (device_changed || acquisition_changed) {
        if (requested_agent) {
            std::string stream_url;
            m_streaming = !machine.empty() && read_virtual_camera_url(&stream_url) &&
                          boost::algorithm::contains(stream_url, "device=" + machine);
        } else {
            m_streaming = false;
        }
    }

    m_machine = machine;
    if (!changed) {
        // This runs on every status update, which is what starts the retry Stop()
        // schedules after a WebRTC stream fails; Play() itself waits for the player to be
        // idle and the retry time to come. A stream the user stopped, or one that never
        // started, schedules none.
        if (m_deferred_play) {
            resume_deferred_play(descriptor.enabled);
        } else if (uses_webrtc && m_failed_code != 0 && m_next_retry.IsValid()) {
            Play();
        }
        return;
    }

    // A genuine target switch is not a stream failure: it clears the manual-stop
    // state, and a retry scheduled for the previous target, before the new one plays.
    const bool keep_requested_retry_delay =
        requested_agent && (device_changed || acquisition_changed) && m_next_retry.IsValid();
    m_web_user_stopped = false;
    m_failed_code = 0;
    m_failed_retry = 0;
    m_next_retry = wxDateTime();
    if (m_last_state != MEDIASTATE_IDLE)
        Stop(" ");
    if (keep_requested_retry_delay) // Try open 2 seconds later, to avoid state conflict
        m_next_retry = wxDateTime::Now() + wxTimeSpan::Seconds(2);
    if (!uses_webrtc) {
        if (!m_camera_setup.exists)
            SetStatus(obj ? _L("No camera stream is available from this printer.") : wxString(), false);
        else
            SetStatus("", false);
    }
    if (m_deferred_play)
        resume_deferred_play(descriptor.enabled);
}

bool MediaPlayCtrl::refresh_camera_setup()
{
    auto agent = wxGetApp().getAgent();
    const CameraStreamMode mode = current_mode();
    const CameraAcquisition acquisition = agent ? agent->camera_acquisition() : CameraAcquisition::Reported;

    // A setup published for another printer must not be reused, even when the routing
    // (mode/acquisition) is unchanged.
    DeviceManager* devices = wxGetApp().getDeviceManager();
    MachineObject* obj = devices ? devices->get_selected_machine() : nullptr;
    const std::string selected_id = obj ? obj->get_dev_id() : std::string();
    auto publish_for_play = [this, selected_id, mode, acquisition](MachineObject* target) {
        SetMachineObject(target);
        // A Requested-device switch arms a short retry delay; bind this playback request
        // to the published device so it is resumed once the delay has passed.
        if (m_next_retry.IsValid() && wxDateTime::Now() < m_next_retry) {
            defer_play(selected_id, mode, acquisition);
            return false;
        }
        return true;
    };

    if (!obj) {
        clear_deferred_play();
        if (!m_machine.empty())
            return false;
    } else if (obj->is_connecting() || selected_id != m_machine) {
        // The selected device has not been published yet; connecting devices are skipped by
        // the monitor. Defer playback until SetMachineObject() publishes it.
        if (obj->is_connecting() || !obj->is_connected()) {
            defer_play(selected_id, mode, acquisition);
            return false;
        }
        if (!publish_for_play(obj))
            return false;
    } else if (!m_camera_setup.snapshot.attached || m_camera_setup.snapshot.dev_id != selected_id) {
        if (!publish_for_play(obj))
            return false;
    }

    if (mode == m_camera_setup.mode && acquisition == m_camera_setup.acquisition)
        return true;

    // Re-publish from the current selected printer so the snapshot/backend match the routing
    // Play() is about to use.
    if (!obj)
        return false;
    if (!publish_for_play(obj))
        return false;
    return mode == m_camera_setup.mode && acquisition == m_camera_setup.acquisition;
}

void MediaPlayCtrl::Play()
{
    if (m_suspended.load(std::memory_order_acquire))
        return;
    if ((m_next_retry.IsValid() && wxDateTime::Now() < m_next_retry) || !IsShownOnScreen() || m_last_state != MEDIASTATE_IDLE)
        return;

    if (!refresh_camera_setup())
        return;
    // refresh_camera_setup() may publish a ready device and start a deferred play itself.
    if (m_last_state != MEDIASTATE_IDLE)
        return;
    if (m_next_retry.IsValid() && wxDateTime::Now() < m_next_retry)
        return;

    const CameraStreamMode mode = m_camera_setup.mode;
    set_active_media_controller(mode);
    apply_camera_orientation();

    auto agent = wxGetApp().getAgent();
    auto printer_agent = agent ? agent->get_printer_agent() : nullptr;
    const CameraAcquisition acquisition = m_camera_setup.acquisition;
    if (!uses_requested_playback(acquisition, mode)) {
        const bool is_webrtc = mode == CameraStreamMode::webrtc;
        const bool is_snapshot = mode == CameraStreamMode::http_snapshot;

        auto *webrtc_ctrl = is_webrtc ? dynamic_cast<WebRtcMediaController *>(m_active_media_controller) : nullptr;
        if (is_webrtc && (!webrtc_ctrl || !m_media_ctrl)) {
            Stop(_L("Please confirm if the printer is connected."));
            return;
        }

        if (!is_webrtc && (!m_camera_setup.exists || !plays_agent_camera_url(mode) || m_url.IsEmpty())) {
            m_failed_code = 0;
            Stop(_L("No camera stream is available from this printer."));
            return;
        }
        if (webrtc_ctrl && webrtc_ctrl->is_active())
            return;

        m_failed_code = 0;
        if (!m_active_media_controller || m_machine.empty() || !IsEnabled() || !m_camera_setup.exists) {
            Stop(_L("Please confirm if the printer is connected."));
            return;
        }

        if (is_webrtc) {
            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::Play webrtc: last_state=" << m_last_state << " failed_retry=" << m_failed_retry
                                    << " shown=" << IsShownOnScreen();
            auto connection = agent ? agent->get_printer_connection(m_machine, camera_cloud_provider()) : nullptr;
            if (!connection) {
                Stop(_L("Sign in to OrcaCloud to view the camera."));
                return;
            }
            webrtc_ctrl->set_connection(std::move(connection));
            m_media_ctrl->BeginExternalStream();
            m_last_state = MEDIASTATE_INITIALIZING;
            SetStatus(_L("Initializing..."), false);
        } else if (is_snapshot) {
            m_last_state = wxMEDIASTATE_PLAYING;
            SetStatus(_L("Playing..."), false);
        }

        // Some printers serve their stream only once asked to start it. The request goes ahead of the stream's load on
        // the media thread, so a slow printer does not hold up the UI.
        if (!is_webrtc && printer_agent) {
            boost::unique_lock lock(m_mutex);
            m_tasks.push_back({"<run>", nullptr, [printer_agent, dev_id = m_machine] {
                                   const int ret = printer_agent->command_start_camera(dev_id);
                                   if (ret == 0)
                                       BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: the printer started its camera";
                                   else if (ret == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED)
                                       BOOST_LOG_TRIVIAL(trace) << "MediaPlayCtrl: the printer agent needs no camera start";
                                   else
                                       BOOST_LOG_TRIVIAL(warning) << "MediaPlayCtrl: the printer did not start its camera: " << ret;
                               }});
            m_cond.notify_all();
        }

        m_button_play->SetIcon("media_stop");
        if (m_active_media_controller == m_media_ctrl) {
            // wxMediaCtrl3 reports when it has a decoded frame; load() waits for
            // that event before queuing Play so the stream is not marked stopped.
            load();
        } else {
            m_active_media_controller->Load(wxURI(m_url));
            m_active_media_controller->Play();
        }
        if (webrtc_ctrl) {
            m_webrtc_epoch = webrtc_ctrl->epoch();
        }
        return;
    }

    m_failed_code = 0;
    const CameraDeviceSnapshot& snapshot = m_camera_setup.snapshot;
    CameraPlan plan = agent->plan_camera_stream(snapshot, camera_open_options(CameraPurpose::Playback));

    if (auto *target = std::get_if<CameraTarget>(&plan)) {
        log_camera_play_lan_url(snapshot, target->url);
        m_url = target->url;
        load();
        m_button_play->SetIcon("media_stop");
        return;
    }
    if (auto *failure = std::get_if<CameraFailure>(&plan)) {
        handle_camera_failure(*failure);
        return;
    }
    if (auto *lookup = std::get_if<CameraCloudLookup>(&plan)) {
        m_last_state = MEDIASTATE_INITIALIZING;
        m_button_play->SetIcon("media_stop");
        m_label_stat->SetLabel({});
        SetStatus(_L("Initializing..."));
        const std::string machine = m_machine;
        m_pending_playback = std::make_shared<int>(0);
        const std::weak_ptr<int> pending = m_pending_playback;
        request_camera_lookup(agent, std::move(*lookup), pending, log_camera_play_remote_url,
            [this, machine, pending](CameraResult result) {
                if (pending.expired())
                    return;
                if (machine != m_machine) {
                    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl drop late ttcode for machine: " << machine;
                    return;
                }
                DeviceManager* devices = wxGetApp().getDeviceManager();
                MachineObject* selected = devices ? devices->get_selected_machine() : nullptr;
                if (!selected || selected->get_dev_id() != machine) {
                    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl drop late ttcode for selection: " << machine;
                    return;
                }
                if (m_last_state != MEDIASTATE_INITIALIZING) {
                    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl drop late ttcode for state: " << m_last_state;
                    return;
                }
                if (auto *target = std::get_if<CameraTarget>(&result)) {
                    m_url = target->url;
                    load();
                } else if (auto *failure = std::get_if<CameraFailure>(&result)) {
                    handle_camera_failure(*failure);
                }
            });
        return;
    }
}

void MediaPlayCtrl::StopWebStream()
{
    if (m_last_state == MEDIASTATE_IDLE)
        return;
    if (m_active_media_controller && m_active_media_controller == m_web_ctrl)
        m_active_media_controller->Stop();
    m_button_play->SetIcon("media_play");
    m_last_state = MEDIASTATE_IDLE;
    SetStatus(_L("Video Stopped."), false);
}

void MediaPlayCtrl::StopPlayback()
{
    m_failed_code = 0;
    clear_deferred_play();
    Stop();
    m_failed_retry = 0;
    m_next_retry   = wxDateTime();
}

void MediaPlayCtrl::InvalidateSelection()
{
    StopPlayback();
    clear_deferred_play();
    m_pending_playback.reset();
    m_pending_virtual_camera.reset();
    m_webrtc_epoch = 0;
    m_machine.clear();
    m_camera_setup = CameraSetup{};
    m_url.clear();
    m_agent_camera_url.clear();
    m_agent_camera_orientation = {};
    m_streaming = false;
    m_user_triggered = false;
}

bool MediaPlayCtrl::SuspendPlaybackForReload(std::chrono::steady_clock::time_point deadline)
{
    m_suspended.store(true, std::memory_order_release);
    clear_deferred_play();

    // Drop any cloud lookup completion that is still in flight; its CallAfter would
    // otherwise load a stream after the plugin is gone. Virtual-camera requests use their
    // own token so a reload suspension also drops their pending dialog/url write.
    m_pending_playback.reset();
    m_pending_virtual_camera.reset();

    StopPlayback();
    // Drop CallAfter-queued WebRTC statuses from the stopped attempt once we resume.
    m_webrtc_epoch = 0;

    // FIFO barrier behind every task already queued, including the stop Stop() may have
    // queued. Wait without holding the media queue mutex; media_proc() runs the barrier
    // unlocked and keeps the queue moving.
    auto done = std::make_shared<std::promise<void>>();
    std::future<void> future = done->get_future();
    {
        boost::unique_lock lock(m_mutex);
        m_tasks.push_back({"<run>", nullptr, [done] { done->set_value(); }});
        m_cond.notify_all();
    }
    const bool queue_drained = future.wait_until(deadline) == std::future_status::ready;
    if (!queue_drained)
        BOOST_LOG_TRIVIAL(warning) << "MediaPlayCtrl::SuspendPlaybackForReload: media queue drain timed out";

    bool renderer_stopped = true;
    if (m_media_ctrl)
        renderer_stopped = m_media_ctrl->StopAndWait(deadline);
    if (!renderer_stopped)
        BOOST_LOG_TRIVIAL(warning) << "MediaPlayCtrl::SuspendPlaybackForReload: camera stop timed out";

    return queue_drained && renderer_stopped;
}

void MediaPlayCtrl::ResumePlaybackAfterReload()
{
    if (!m_suspended.exchange(false, std::memory_order_acq_rel))
        return;
    // Stay stopped: a reload is not a reason to start a stream the user did not ask for.
    m_next_retry = wxDateTime();
}

void MediaPlayCtrl::Stop(wxString const &msg)
{
    ++m_jump_generation;
    m_pending_playback.reset();
    const bool webrtc_active = m_camera_setup.mode == CameraStreamMode::webrtc &&
                               dynamic_cast<WebRtcMediaController *>(m_active_media_controller) != nullptr;
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::Stop: last_state=" << m_last_state
                            << " webrtc_active=" << webrtc_active << " failed_code=" << m_failed_code
                            << " msg='" << msg.ToUTF8().data() << "'";
    if (webrtc_active) {
        m_active_media_controller->Stop();
        m_media_ctrl->EndExternalStream();
    }
    // The requested-agent path below clears m_url and reads a stream path kind, which an agent's camera URL has not
    if (plays_agent_camera_url(m_camera_setup.mode)) {
        const bool snapshot = m_camera_setup.mode == CameraStreamMode::http_snapshot;
        if (m_last_state != MEDIASTATE_IDLE) {
            if (snapshot) {
                if (m_active_media_controller)
                    m_active_media_controller->Stop();
            } else {
                // http, https and rtsp play through the ffmpeg backend (m_media_ctrl), not
                // the webview - tear its read thread down too, otherwise it keeps
                // pulling and painting frames after the UI says "Video Stopped".
                boost::unique_lock lock(m_mutex);
                m_tasks.push_back({"<stop>", m_active_media_controller});
                m_cond.notify_all();
            }
            m_button_play->SetIcon("media_play");
            m_last_state = MEDIASTATE_IDLE;
            if (!msg.IsEmpty())
                SetStatus(msg);
            else if (m_failed_code != 0)
                SetStatus(_L("Failed to load the camera stream."), false);
            else
                SetStatus(_L("Video Stopped."), false);
            // Keep retries bounded for an explicit or retry-driven playback attempt.
            // m_failed_retry is cleared on success (onStateChanged) and on a deliberate
            // machine switch (SetMachineObject); manual playback via TogglePlay resets it.
            if (m_failed_code != 0) {
                const bool auto_retry = wxGetApp().app_config->get("liveview", "auto_retry") != "false";
                ++m_failed_retry;
                m_next_retry = auto_retry
                    ? wxDateTime::Now() + wxTimeSpan::Seconds(std::min(5 * m_failed_retry, 30))
                    : wxDateTime::Now() + wxTimeSpan::Days(1); // "off": wait for a manual retry
            }
        } else if (!msg.IsEmpty()) {
            SetStatus(msg, false);
        }
        return;
    }

    int last_state = m_last_state;

    if (m_last_state != MEDIASTATE_IDLE) {
        m_media_ctrl->InvalidateBestSize();
        m_button_play->SetIcon("media_play");
        boost::unique_lock lock(m_mutex);
        if (!webrtc_active)
            m_tasks.push_back({"<stop>", m_active_media_controller});
        m_cond.notify_all();
        if (!msg.IsEmpty())
            SetStatus(msg);
        else if (m_failed_code) {
            wxString msg2 = camera_failed_message(m_failed_code, m_last_state == wxMEDIASTATE_PLAYING);
            maybe_start_camera_ping_test(m_failed_code);
            SetStatus(msg2);
        } else
            SetStatus(_L("Video Stopped."), false);
        m_last_state = MEDIASTATE_IDLE;
        bool auto_retry = wxGetApp().app_config->get("liveview", "auto_retry") != "false";
        if (!auto_retry || m_failed_code >= 100 || m_failed_code == 1) // not keep retry on local error or EOS
            m_next_retry = wxDateTime();
    } else if (!msg.IsEmpty()) {
        SetStatus(msg, false);
        return;
    } else {
        m_failed_code = 0;
        return;
    }

    auto stream_path = log_camera_stop_diagnostics(m_url, last_state, m_failed_code, m_failed_retry);
    m_url.clear();
    ++m_failed_retry;
    bool local = camera_stream_path_is_local(stream_path);
    if (camera_should_prompt_lan_address(m_failed_code, last_state, m_failed_retry, m_user_triggered, local)) {
        m_next_retry = wxDateTime(); // stop retry
        if (wxGetApp().show_modal_ip_address_enter_dialog(false, camera_lan_connection_failed_title())) {
            m_failed_retry = 0;
            m_user_triggered = true;
            m_next_retry   = wxDateTime::Now();
            return;
        }
    }
    m_user_triggered = false;
    if (m_next_retry.IsValid())
        m_next_retry = wxDateTime::Now() + wxTimeSpan::Seconds(5 * m_failed_retry);
}

void MediaPlayCtrl::on_webrtc_status(WebRtcMediaController::Status status)
{
    if (m_suspended.load(std::memory_order_acquire))
        return;
    // Drop CallAfter-queued events from a superseded Play attempt.
    if (status.epoch != m_webrtc_epoch)
        return;
    if (status.kind == WebRtcMediaController::Status::Connecting) {
        m_last_state = MEDIASTATE_INITIALIZING;
        SetStatus(_L("Initializing..."), false);
    } else if (status.kind == WebRtcMediaController::Status::Playing) {
        m_last_state = wxMEDIASTATE_PLAYING;
        m_failed_code = 0;
        m_failed_retry = 0;
        SetStatus(_L("Playing..."), false);
    } else if (status.kind == WebRtcMediaController::Status::Paused) {
        // The picture comes back by itself when the download ends.
        SetStatus(_L("The camera is paused while a large file downloads over a slow connection."), false);
    } else if (status.kind == WebRtcMediaController::Status::Failed) {
        // An attempt can report several failures, such as one per undecodable frame, or
        // the peer and its signaling failing together. The first stops it and schedules
        // the retry; a later one must not clear that.
        if (m_last_state == MEDIASTATE_IDLE)
            return;
        m_failed_code = webrtc_failed_code(status.code);
        if (status.code == WebRtcMediaController::Status::UNAVAILABLE_DISABLED) {
            // Retrying can't help until someone turns the camera on at the printer.
            Stop(_L("The printer's camera is turned off."));
            m_next_retry = wxDateTime();
        } else if (status.code == WebRtcMediaController::Status::UNAVAILABLE_SIGN_IN_REFUSED) {
            // OrcaCloud refused even a refreshed sign-in; retrying by itself would only refresh
            // again. Pressing play tries again.
            Stop(_L("OrcaCloud refused access to the camera."));
            m_next_retry = wxDateTime();
        } else if (status.code == WebRtcMediaController::Status::TIMEOUT) {
            // The camera opened but sent no video; retrying by itself would only start the same wait.
            Stop(_L("The printer's camera is not sending any video."));
            m_next_retry = wxDateTime();
        } else {
            Stop();
        }
    }
    // Status::Stopped needs no action: a genuine failure arrives as Failed, and
    // a stop we initiated is already handled by Stop() itself.
}

void MediaPlayCtrl::TogglePlay()
{
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::TogglePlay";
    if (m_suspended.load(std::memory_order_acquire))
        return;
    if (m_last_state != MEDIASTATE_IDLE) {
        m_next_retry = wxDateTime();
        m_web_user_stopped = true;
        Stop();
    } else {
        m_failed_retry = 0;
        m_user_triggered = true;
        m_web_user_stopped = false;
        m_next_retry = wxDateTime::Now();
        apply_camera_orientation();
        Play();
    }
}

void MediaPlayCtrl::ToggleStream()
{
    if (m_suspended.load(std::memory_order_acquire))
        return;
    auto agent = wxGetApp().getAgent();
    CameraOpenOptions options = camera_open_options(CameraPurpose::VirtualCamera);
    m_pending_virtual_camera = std::make_shared<int>(0);
    const std::weak_ptr<int> vcam_token = m_pending_virtual_camera;
    VirtualCameraCallbacks callbacks;
    callbacks.lifetime           = vcam_token;
    callbacks.is_current_machine = [this](const std::string& machine) { return machine == m_machine; };
    callbacks.set_streaming      = [this](bool streaming) { m_streaming = streaming; };
    callbacks.retry              = [this, vcam_token] {
        if (vcam_token.expired())
            return;
        ToggleStream();
    };
    toggle_virtual_camera(this->GetParent(), this, agent, m_camera_setup.snapshot, options, m_streaming, callbacks);
}

void MediaPlayCtrl::msw_rescale() {
    m_button_play->Rescale();
}

void MediaPlayCtrl::jump_to_play(std::string expected_id)
{
    if (expected_id.empty() || m_last_state != MEDIASTATE_IDLE ||
        m_suspended.load(std::memory_order_acquire))
        return;
    const std::uint64_t generation = ++m_jump_generation;
    // Let a queued machine selection publish its device (and its camera) before starting.
    CallAfter([this, expected_id = std::move(expected_id), generation, token = std::weak_ptr<int>(m_token)] {
        if (token.expired() || generation != m_jump_generation)
            return;
        if (m_last_state != MEDIASTATE_IDLE || !IsShownOnScreen() ||
            m_suspended.load(std::memory_order_acquire))
            return;
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* selected = devices ? devices->get_selected_machine() : nullptr;
        if (!selected || selected->get_dev_id() != expected_id)
            return;
        TogglePlay();
    });
}

void MediaPlayCtrl::onStateChanged(wxMediaEvent &event)
{
    if (m_suspended.load(std::memory_order_acquire))
        return;
    auto last_state = m_last_state;
    if (m_active_media_controller != m_media_ctrl)
        return;
    // Posted for a stream since replaced, such as the stopped event of the Stop() before a camera switch's Load():
    // handled while the next camera loads, it would read as that camera failing to open
    if (event.GetEventObject() == m_media_ctrl && !m_media_ctrl->IsCurrentStream(event.GetInt())) {
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::onStateChanged: skip event of a replaced stream";
        return;
    }
    auto state      = m_active_media_controller->GetState();
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::onStateChanged: " << state << ", last_state: " << last_state;
    if ((int) state < 0) return;
    {
        boost::unique_lock lock(m_mutex);
        if (!m_tasks.empty()) {
            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::onStateChanged: skip when task not finished";
            return;
        }
    }
    if ((last_state == MEDIASTATE_IDLE || last_state == MEDIASTATE_INITIALIZING) && state == wxMEDIASTATE_STOPPED) { return; }
    if ((last_state == wxMEDIASTATE_PAUSED || last_state == wxMEDIASTATE_PLAYING) && state == wxMEDIASTATE_STOPPED) {
        m_failed_code = m_active_media_controller->GetLastError();
        Stop();
        return;
    }
    if (last_state == MEDIASTATE_LOADING && (state == wxMEDIASTATE_STOPPED || state == wxMEDIASTATE_PAUSED)) {
        wxSize size = m_active_media_controller->GetVideoSize();
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::onStateChanged: size: " << size.x << "x" << size.y;
        m_failed_code = m_active_media_controller->GetLastError();
        // The width the camera sends: a camera turned a quarter shows a 320x240 stream 240 wide
        if (m_media_ctrl->GetUnrotatedVideoSize().GetWidth() >= 320) {
            m_last_state = state;
            m_failed_code = 0;
            SetStatus(_L("Playing..."), false);


            m_failed_retry = 0;
            boost::unique_lock lock(m_mutex);
            m_tasks.push_back({"<play>", m_active_media_controller});
            m_cond.notify_all();
        } else if (event.GetId()) {
            if (m_failed_code == 0)
                m_failed_code = 2;
            Stop();
        }
    } else {
        m_last_state = state;
    }
}

void MediaPlayCtrl::SetStatus(wxString const &msg2, bool hyperlink)
{
    auto msg = msg2;
    if (m_failed_code != 0) {
        int state2 = m_last_state >= MEDIASTATE_IDLE ? m_last_state - MEDIASTATE_IDLE :
                                                       m_last_state + MEDIASTATE_BUFFERING - MEDIASTATE_IDLE;
        msg += wxString::Format(" [%d:%d]", state2, m_failed_code);
    }
    log_camera_status(msg, m_camera_setup.snapshot);
    m_label_status->SetLabel(msg);
    m_label_status->Wrap(GetSize().GetWidth() - 120 - m_label_stat->GetSize().GetWidth());
    long style = m_label_status->GetWindowStyle() & ~LB_HYPERLINK;
    if (hyperlink) {
        style |= LB_HYPERLINK;
    }
    m_label_status->SetWindowStyle(style);
    m_label_status->InvalidateBestSize();
    Layout();
}

bool MediaPlayCtrl::IsStreaming() const { return m_streaming; }

void MediaPlayCtrl::load()
{
    if (m_suspended.load(std::memory_order_acquire))
        return;
    m_last_state = MEDIASTATE_LOADING;
    SetStatus(_L("Loading..."));
    // Consume the routing published with this URL/backend instead of re-reading live mode.
    const auto mode = m_camera_setup.mode;
    if (mode == CameraStreamMode::none && wxGetApp().app_config->get("internal_developer_mode") == "true")
        append_camera_developer_dump_url(m_url);
    boost::unique_lock lock(m_mutex);
    m_tasks.push_back({m_url, m_active_media_controller, {}, m_camera_setup.backend_id});
    m_cond.notify_all();
}

void MediaPlayCtrl::on_show_hide(wxShowEvent &evt)
{
    evt.Skip();
    if (m_isBeingDeleted) return;
    m_failed_retry = 0;
    if (!IsShownOnScreen()) {
        clear_deferred_play();
        Stop();
    } else {
        update_idle_image(); // before the first refresh, which waits for the printer to connect
    }
}

void MediaPlayCtrl::media_proc()
{
    boost::unique_lock lock(m_mutex);
    while (true) {
        while (m_tasks.empty()) {
            m_cond.wait(lock);
        }
        MediaTask task = m_tasks.front();
        if (m_tasks.size() >= 2 && !task.command.IsEmpty() && task.command[0] != '<' &&
            m_tasks[1].command == "<stop>" && task.controller == m_tasks[1].controller) {
            BOOST_LOG_TRIVIAL(trace) << "MediaPlayCtrl: busy skip queued load";
            m_tasks.pop_front();
            m_tasks.pop_front();
            continue;
        }
        lock.unlock();
        if (m_suspended.load(std::memory_order_acquire) && task.command != "<stop>" && task.command != "<exit>" && task.command != "<run>") {
            // A reload drain skips new stream work queued before the barrier; the stop
            // queued by SuspendPlaybackForReload() still runs, and the barrier still fires.
            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: skip task while suspended: "
                                    << (task.command == "<play>" ? "play" : "load");
        } else if (task.command == "<stop>") {
            BOOST_LOG_TRIVIAL(info) <<  "MediaPlayCtrl: start stop";
            if (task.controller)
                task.controller->Stop();
            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: end stop";
        }
        else if (task.command == "<exit>") {
            break;
        }
        else if (task.command == "<run>") {
            task.run();
            // Changes no media state, so no state event
            lock.lock();
            m_tasks.pop_front();
            continue;
        }
        else if (task.command == "<play>") {
            BOOST_LOG_TRIVIAL(info) <<  "MediaPlayCtrl: start play";
            if (task.controller)
                task.controller->Play();
            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: end play";
        }
        else {
            BOOST_LOG_TRIVIAL(info) <<  "MediaPlayCtrl: start load";
            if (task.controller) {
                if (task.controller == m_media_ctrl)
                    m_media_ctrl->Load(wxURI(task.command), task.backend_id);
                else
                    task.controller->Load(wxURI(task.command));
            }
            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: end load";
        }
        lock.lock();
        m_tasks.pop_front();
        wxMediaEvent theEvent(wxEVT_MEDIA_STATECHANGED, m_media_ctrl->GetId());
        theEvent.SetId(0);
        m_media_ctrl->GetEventHandler()->AddPendingEvent(theEvent);
    }
}

}}

void wxMediaCtrl_OnSize(wxWindow * ctrl, wxSize const & videoSize, int width, int height)
{
    wxSize size = videoSize;
    if (!size.IsFullySpecified()) size = {16, 9};
    int maxHeight = (width * size.GetHeight() + size.GetHeight() - 1) / size.GetWidth();
    if (maxHeight != ctrl->GetMaxHeight()) {
        // BOOST_LOG_TRIVIAL(info) << "wxMediaCtrl_OnSize: width: " << width << ", height: " << height << ", maxHeight: " << maxHeight;
        ctrl->SetMaxSize({-1, maxHeight});
        ctrl->CallAfter([ctrl] {
            if (auto p = ctrl->GetParent()) {
                p->Layout();
                p->Refresh();
            }
        });
    }
}
