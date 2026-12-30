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
#include "libslic3r_version.h"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "libslic3r/AppConfig.hpp"
#include "I18N.hpp"


#include <algorithm>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/chrono/duration.hpp>
#include <boost/log/trivial.hpp>
#include <boost/thread/lock_types.hpp>
#include <memory>
#include <cstring>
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
        wxString str = e.GetString();
        m_stat.clear();
        for (auto k : {"FPS:", "BPS:", "T:", "B:"}) {
            auto ik = str.Find(k);
            double value = 0;
            if (ik != wxString::npos) {
                ik += strlen(k);
                auto ip = str.find(' ', ik);
                if (ip == wxString::npos) ip = str.Length();
                auto v = str.Mid(ik, ip - ik);
                if (strcmp(k, "T:") == 0 && v.Length() == 8) {
                    long h = 0,m = 0,s = 0;
                    v.Left(2).ToLong(&h);
                    v.Mid(3, 2).ToLong(&m);
                    v.Mid(6, 2).ToLong(&s);
                    value = h * 3600. + m * 60 + s;
                } else {
                    v.ToDouble(&value);
                    if (v.Right(1) == "K") value *= 1024;
                    else if (v.Right(1) == "%") value *= 0.01;
                }
            }
            m_stat.push_back(value);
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
                    m_camera_backend_id.clear();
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
                if (m_last_mode != CameraStreamMode::http_snapshot || m_web_user_stopped || m_last_state == MEDIASTATE_IDLE)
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

void MediaPlayCtrl::SetMachineObject(MachineObject* obj)
{
    update_idle_image();

    const CameraStreamMode mode = current_mode();
    if (mode != m_last_mode) {
        if (m_last_state != MEDIASTATE_IDLE) {
            m_failed_code = 0; // a mode switch is not a stream failure - don't arm back-off
            Stop(" ");
        }
        m_last_mode = mode;
    }
    set_active_media_controller(mode);
    apply_camera_orientation();

    auto agent = wxGetApp().getAgent();
    const CameraAcquisition acquisition = agent ? agent->camera_acquisition() : CameraAcquisition::Reported;
    const bool uses_local_camera_url = plays_agent_camera_url(mode);
    const bool uses_webrtc = mode == CameraStreamMode::webrtc;
    const bool requested_legacy = !uses_local_camera_url && !uses_webrtc && acquisition == CameraAcquisition::Requested;
    CameraDeviceSnapshot snapshot_for_agent;
    if (requested_legacy) {
        m_camera_snapshot = capture_camera_snapshot(obj, CameraAcquisition::Requested);
        snapshot_for_agent = m_camera_snapshot;
    } else {
        snapshot_for_agent = capture_camera_snapshot(obj, CameraAcquisition::Reported);
        m_camera_snapshot.attached = snapshot_for_agent.attached;
        m_camera_snapshot.dev_id = snapshot_for_agent.dev_id;
    }
    const CameraDescriptor descriptor = agent ? agent->describe_camera(mode, snapshot_for_agent) : CameraDescriptor{};
    m_camera_backend_id = descriptor.backend_id;
    const std::string machine = snapshot_for_agent.dev_id;
    bool changed = false;

    if (uses_local_camera_url) {
        m_camera_exists = descriptor.exists;
        Enable(descriptor.enabled);
        // Another camera of the same printer can differ only in its orientation
        changed = machine != m_machine || descriptor.url != m_agent_camera_url || descriptor.orientation != m_agent_camera_orientation;
        m_agent_camera_url = descriptor.url;
        m_agent_camera_orientation = descriptor.orientation;
        m_url = from_u8(descriptor.url);
    } else if (uses_webrtc) {
        m_camera_exists = descriptor.exists;
        Enable(descriptor.enabled);
        changed = machine != m_machine;
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::SetMachineObject webrtc: changed=" << changed
                                << " last_state=" << m_last_state << " web_user_stopped=" << m_web_user_stopped;
        m_url.clear();
        m_agent_camera_url.clear();
    } else if (requested_legacy) {
        m_camera_exists = descriptor.exists;
        Enable(descriptor.enabled);
        if (machine == m_machine)
            return;

        m_machine = machine;
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl switch machine: " << m_machine;
        m_skip_local_next = false;
        m_failed_retry = 0;
        m_last_failed_codes.clear();
        m_last_user_play = wxDateTime::Now();
        std::string stream_url;
        if (read_virtual_camera_url(&stream_url)) {
            m_streaming = boost::algorithm::contains(stream_url, "device=" + m_machine);
        } else {
            m_streaming = false;
        }
        if (m_last_state != MEDIASTATE_IDLE)
            Stop(" ");
        if (m_next_retry.IsValid()) // Try open 2 seconds later, to avoid state conflict
            m_next_retry = wxDateTime::Now() + wxTimeSpan::Seconds(2);
        else
            SetStatus("", false);
        return;
    } else {
        // The active agent reports no camera stream (OPCP 08: no usable ipcam.streams entry).
        const bool had_camera = m_camera_exists;
        m_camera_exists = false;
        Enable(false);
        changed = machine != m_machine || !m_agent_camera_url.empty() || had_camera;
        m_url.clear();
        m_agent_camera_url.clear();
        m_agent_camera_orientation = {};
    }

    m_machine = machine;
    if (!changed) {
        // This runs on every status update, which is what starts the retry Stop()
        // schedules after a WebRTC stream fails; Play() itself waits for the player to be
        // idle and the retry time to come. A stream the user stopped, or one that never
        // started, schedules none.
        if (uses_webrtc && m_failed_code != 0 && m_next_retry.IsValid())
            Play();
        return;
    }

    // A genuine target switch is not a stream failure: it clears the manual-stop
    // state, and a retry scheduled for the previous target, before the new one plays.
    m_web_user_stopped = false;
    m_failed_code = 0;
    m_failed_retry = 0;
    m_next_retry = wxDateTime();
    if (m_last_state != MEDIASTATE_IDLE)
        Stop(" ");
    if (!uses_webrtc) {
        if (!m_camera_exists)
            SetStatus(obj ? _L("No camera stream is available from this printer.") : wxString(), false);
        else
            SetStatus("", false);
    }
}

void MediaPlayCtrl::Play()
{
    if ((m_next_retry.IsValid() && wxDateTime::Now() < m_next_retry) || !IsShownOnScreen() || m_last_state != MEDIASTATE_IDLE)
        return;

    const CameraStreamMode mode = current_mode();
    set_active_media_controller(mode);
    m_last_mode = mode;
    auto agent = wxGetApp().getAgent();

    auto printer_agent = agent ? agent->get_printer_agent() : nullptr;
    const CameraOrientation orientation = printer_agent ? printer_agent->get_camera_orientation() : CameraOrientation{};
    m_media_ctrl->SetOrientation(orientation);
    if (auto *web_ctrl = dynamic_cast<WebMediaController *>(m_web_ctrl))
        web_ctrl->set_orientation(orientation);

    const CameraAcquisition acquisition = agent ? agent->camera_acquisition() : CameraAcquisition::Reported;
    if (acquisition != CameraAcquisition::Requested) {
        const bool is_webrtc = mode == CameraStreamMode::webrtc;
        const bool is_snapshot = mode == CameraStreamMode::http_snapshot;
        const bool is_http_stream = mode == CameraStreamMode::http || mode == CameraStreamMode::https || mode == CameraStreamMode::rtsp;

        auto *webrtc_ctrl = is_webrtc ? dynamic_cast<WebRtcMediaController *>(m_active_media_controller) : nullptr;
        if (is_webrtc && (!webrtc_ctrl || !m_media_ctrl)) {
            Stop(_L("Please confirm if the printer is connected."));
            return;
        }

        if (!is_webrtc && (!m_camera_exists || (!is_snapshot && !is_http_stream))) {
            m_failed_code = 0;
            Stop(_L("No camera stream is available from this printer."));
            return;
        }
        if (!is_webrtc && m_url.IsEmpty()) {
            m_failed_code = 0;
            Stop(_L("No camera stream is available from this printer."));
            return;
        }
        if (webrtc_ctrl && webrtc_ctrl->is_active())
            return;

        m_failed_code = 0;
        if (!m_active_media_controller || m_machine.empty() || !IsEnabled() || !m_camera_exists) {
            Stop(_L("Please confirm if the printer is connected."));
            return;
        }

        if (is_webrtc) {
            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::Play webrtc: last_state=" << m_last_state << " failed_retry=" << m_failed_retry
                                    << " shown=" << IsShownOnScreen();
            auto connection = agent ? agent->get_printer_connection(m_machine, wxGetApp().get_printer_cloud_provider()) : nullptr;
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
    CameraOpenOptions options;
    options.purpose        = CameraPurpose::Playback;
    options.skip_local     = m_skip_local_next;
    options.enabled        = IsEnabled();
    options.exists         = m_camera_exists;
    options.client_id      = wxGetApp().app_config->get("slicer_uuid");
    options.client_version = SLIC3R_VERSION;
    options.refresh_url    = camera_refresh_callback_string();
    CameraDeviceSnapshot snapshot = m_camera_snapshot;
    snapshot.dev_id = m_machine;
    CameraPlan plan;
    if (agent)
        plan = agent->plan_camera_stream(snapshot, options);
    else
        plan.action = CameraFailure{CameraProblem::NotConnected};
    m_skip_local_next = plan.skip_local_next;

    if (auto *target = std::get_if<CameraTarget>(&plan.action)) {
        log_camera_play_lan_url(snapshot, target->url);
        m_url = target->url;
        load();
        m_button_play->SetIcon("media_stop");
        return;
    }
    if (auto *failure = std::get_if<CameraFailure>(&plan.action)) {
        m_failed_code = failure->code;
        if (failure->problem == CameraProblem::AddressRequired) {
            if (!failure->attempted_url.empty())
                m_url = from_u8(failure->attempted_url);
            m_last_state = MEDIASTATE_INITIALIZING;
            m_button_play->SetIcon("media_stop");
            Stop(camera_problem_message(failure->problem));
            return;
        }
        if (failure->problem == CameraProblem::ConnectionFailed)
            Stop(camera_problem_message(failure->problem), from_u8(failure->detail));
        else
            Stop(camera_problem_message(failure->problem));
        if (failure->problem == CameraProblem::Busy)
            m_failed_retry = 0;
        return;
    }
    if (auto *lookup = std::get_if<CameraCloudLookup>(&plan.action)) {
        m_last_state = MEDIASTATE_INITIALIZING;
        m_button_play->SetIcon("media_stop");
        m_label_stat->SetLabel({});
        SetStatus(_L("Initializing..."));
        if (agent) {
            std::string request  = lookup->request;
            auto        complete = lookup->complete;
            const std::string machine = m_machine;
            agent->get_camera_url(request,
                    [this, machine, token = std::weak_ptr(m_token), complete = std::move(complete)](std::string url) {
                if (token.expired()) {
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": token has been expired";
                    return;
                }
                CameraResult result = complete(std::move(url));
                if (auto *target = std::get_if<CameraTarget>(&result)) {
                    log_camera_play_remote_url(target->url);
                    CallAfter([this, machine, url = target->url] {
                        if (machine != m_machine) {
                            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl drop late ttcode for machine: " << machine;
                            return;
                        }
                        if (m_last_state == MEDIASTATE_INITIALIZING) {
                            m_url = url;
                            load();
                        } else {
                            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl drop late ttcode for state: " << m_last_state;
                        }
                    });
                } else {
                    const CameraFailure &failure = std::get<CameraFailure>(result);
                    log_camera_play_remote_url(failure.detail);
                    CallAfter([this, machine, failure] {
                        if (machine != m_machine) {
                            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl drop late ttcode for machine: " << machine;
                            return;
                        }
                        if (m_last_state == MEDIASTATE_INITIALIZING) {
                            m_failed_code = failure.code;
                            Stop(camera_problem_message(failure.problem), from_u8(failure.detail));
                        } else {
                            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl drop late ttcode for state: " << m_last_state;
                        }
                    });
                }
            }, wxGetApp().get_printer_cloud_provider());
        }
        return;
    }
    return;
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
    Stop();
    m_failed_retry = 0;
    m_next_retry   = wxDateTime();
}

void MediaPlayCtrl::Stop(wxString const &msg, wxString const &msg2)
{
    const bool webrtc_active = m_last_mode == CameraStreamMode::webrtc &&
                               dynamic_cast<WebRtcMediaController *>(m_active_media_controller) != nullptr;
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::Stop: last_state=" << m_last_state
                            << " webrtc_active=" << webrtc_active << " failed_code=" << m_failed_code
                            << " msg='" << msg.ToUTF8().data() << "'";
    if (webrtc_active) {
        m_active_media_controller->Stop();
        m_media_ctrl->EndExternalStream();
    }
    // The requested-agent path below clears m_url and reads a stream path kind, which an agent's camera URL has not
    if (plays_agent_camera_url(m_last_mode)) {
        const bool snapshot = m_last_mode == CameraStreamMode::http_snapshot;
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
    if (last_state != wxMEDIASTATE_PLAYING && m_failed_code != 0
            && m_last_failed_codes.find(m_failed_code) == m_last_failed_codes.end()
            && (m_user_triggered || m_failed_retry > 3)) {
        m_last_failed_codes.insert(m_failed_code);
    }

    m_url.clear();
    ++m_failed_retry;
    bool local = camera_stream_path_is_local(stream_path);
    if (camera_should_prompt_lan_address(m_failed_code, last_state, m_failed_retry, m_user_triggered, local)) {
        m_next_retry = wxDateTime(); // stop retry
        if (wxGetApp().show_modal_ip_address_enter_dialog(false, camera_lan_connection_failed_title())) {
            m_failed_retry = 0;
            m_user_triggered = true;
            if (m_last_user_play + wxTimeSpan::Minutes(5) < wxDateTime::Now()) {
                m_last_failed_codes.clear();
                m_last_user_play = wxDateTime::Now();
            }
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
    if (m_last_state != MEDIASTATE_IDLE) {
        m_next_retry = wxDateTime();
        m_web_user_stopped = true;
        Stop();
    } else {
        m_failed_retry = 0;
        m_user_triggered = true;
        m_web_user_stopped = false;
        if (m_last_user_play + wxTimeSpan::Minutes(5) < wxDateTime::Now()) {
            m_last_failed_codes.clear();
            m_last_user_play = wxDateTime::Now();
        }
        m_next_retry = wxDateTime::Now();
        apply_camera_orientation();
        Play();
    }
}

void MediaPlayCtrl::ToggleStream()
{
    auto agent = wxGetApp().getAgent();
    CameraOpenOptions options;
    options.purpose        = CameraPurpose::VirtualCamera;
    options.skip_local     = m_skip_local_next;
    options.enabled        = IsEnabled();
    options.exists         = m_camera_exists;
    options.client_id      = wxGetApp().app_config->get("slicer_uuid");
    options.client_version = SLIC3R_VERSION;
    options.refresh_url    = camera_refresh_callback_string();
    VirtualCameraCallbacks callbacks;
    callbacks.is_current_machine = [this](const std::string& machine) { return machine == m_machine; };
    callbacks.set_streaming      = [this](bool streaming) { m_streaming = streaming; };
    callbacks.retry              = [this] { ToggleStream(); };
    CameraDeviceSnapshot snapshot = m_camera_snapshot;
    snapshot.dev_id = m_machine;
    toggle_virtual_camera(this->GetParent(), this, agent, snapshot, options, m_streaming, callbacks);
}

void MediaPlayCtrl::msw_rescale() {
    m_button_play->Rescale();
}

void MediaPlayCtrl::jump_to_play()
{
    if (m_last_state != MEDIASTATE_IDLE)
        return;
    TogglePlay();
}

void MediaPlayCtrl::onStateChanged(wxMediaEvent &event)
{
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
            m_skip_local_next = false;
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
    log_camera_status(msg, m_camera_snapshot);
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
    m_last_state = MEDIASTATE_LOADING;
    SetStatus(_L("Loading..."));
    const auto mode = current_mode();
    if (mode == CameraStreamMode::none && wxGetApp().app_config->get("internal_developer_mode") == "true")
        append_camera_developer_dump_url(m_url);
    boost::unique_lock lock(m_mutex);
    m_tasks.push_back({m_url, m_active_media_controller, {}, m_camera_backend_id});
    m_cond.notify_all();
}

void MediaPlayCtrl::on_show_hide(wxShowEvent &evt)
{
    evt.Skip();
    if (m_isBeingDeleted) return;
    m_failed_retry = 0;
    if (!IsShownOnScreen())
        Stop();
    else
        update_idle_image(); // before the first refresh, which waits for the printer to connect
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
            BOOST_LOG_TRIVIAL(trace) << "MediaPlayCtrl: busy skip url: " << task.command;
            m_tasks.pop_front();
            m_tasks.pop_front();
            continue;
        }
        lock.unlock();
        if (task.command == "<stop>") {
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
