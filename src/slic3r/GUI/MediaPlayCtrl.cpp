#include "MediaPlayCtrl.h"
#include "PrinterNetworkTypes.hpp"
#include "WebMediaController.hpp"
#include "IPrinterAgent.hpp"
#include "slic3r/Utils/PrinterCommLogger.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/Label.hpp"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevConfigUtil.h"
#include "libslic3r_version.h"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "libslic3r/AppConfig.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "DownloadProgressDialog.hpp"
#include "slic3r/Utils/BBLNetworkPlugin.hpp"
#include "libslic3r/PresetBundle.hpp"


#include <algorithm>

#include <boost/chrono/duration.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/nowide/utf8_codecvt.hpp>
#include <map>
#include "libslic3r/Utils.hpp"
#include "libslic3r/Thread.hpp"
#include <cstring>
#include <boost/thread/lock_types.hpp>
#include <memory>
#include <cstddef>
#include <cstdlib>
#include <cstdio>
#include <exception>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/GUI/WebRtcMediaController.hpp>
#include <string>
#include "slic3r/GUI/wxMediaCtrl3.h"
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/colour.h>
#include <wx/dataobj.h>
#include <wx/image.h>
#include <wx/datetime.h>
#include <vector>
#include <utility>
#include "slic3r/GUI/Jobs/UpgradeNetworkJob.hpp"
#include <wx/mediactrl.h>
#include <wx/panel.h>
#include <wx/utils.h>
#include <wx/uri.h>
#undef pid_t
#include <slic3r/Utils/BoostProcessCompat.hpp>
#ifndef __WIN32__
#include <sys/ipc.h>
#include <sys/shm.h>
#endif

#include <wx/clipbrd.h>
#include "wx/evtloop.h"
#include <boost/nowide/convert.hpp>

class wxImage;

static std::map<int, std::string> error_messages = {
    {1, L("The device cannot handle more conversations. Please retry later.")},
    {2, L("Player is malfunctioning. Please reinstall the system player.")},
    {100, L("The player is not loaded; please click the \"play\" button to retry.")},
    {101, L("The player is not loaded; please click the \"play\" button to retry.")},
    {102, L("The player is not loaded; please click the \"play\" button to retry.")},
    {103, L("The player is not loaded; please click the \"play\" button to retry.")},
    {104, L("The player is not loaded because the GStreamer GTK video sink is missing or failed to initialize.")}
};

namespace Slic3r {
namespace GUI {

// Whether the active printer agent is Bambu's, whose camera streams through the Bambu path
// rather than the agent's camera stream mode.
static bool is_bambu_printer_agent()
{
    auto agent         = wxGetApp().getAgent();
    auto printer_agent = agent ? agent->get_printer_agent() : nullptr;
    return printer_agent && printer_agent->get_agent_info().id == BBL_PRINTER_AGENT_ID;
}

// The failure code a WebRTC status sets. error_messages holds the Bambu player's codes,
// whose 2 tells the user to reinstall the system player, so WebRTC failures use codes of
// their own that it doesn't list: they show the network message and are retried. A busy
// printer keeps code 1, which means the same there and stops the retries. A disabled camera
// and a refused sign-in bring their own message and clear the retry in on_webrtc_status.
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
#if !BBL_RELEASE_TO_PUBLIC
        wxSize size = m_media_ctrl->GetVideoSize();
        m_label_stat->SetLabel(e.GetString() + wxString::Format(" VS:%ix%i", size.x, size.y));
#endif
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

//#if BBL_RELEASE_TO_PUBLIC
//    m_next_retry = wxDateTime::Now();
//#endif

    parent->Bind(wxEVT_SHOW, &MediaPlayCtrl::on_show_hide, this);
    parent->GetParent()->GetParent()->Bind(wxEVT_SHOW, &MediaPlayCtrl::on_show_hide, this);

    m_lan_user = "bblp";
    m_lan_passwd = "bblp";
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
    // The idle picture follows the selected printer preset's vendor.
    PresetBundle* bundle = wxGetApp().preset_bundle;
    if (bundle && bundle->is_bbl_vendor())
        m_media_ctrl->SetIdleImage(from_u8(resources_dir() + "/images/live_stream_bambu.png"));
    else
        m_media_ctrl->SetIdleImage(from_u8(resources_dir() + "/images/live_stream_default.png"));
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

    const bool uses_local_camera_url = plays_agent_camera_url(mode);
    const bool uses_webrtc = mode == CameraStreamMode::webrtc;
    const std::string machine = obj ? obj->get_dev_id() : "";
    bool changed = false;

    if (uses_local_camera_url) {
        auto agent = wxGetApp().getAgent();
        std::string url = agent ? agent->get_local_camera_stream_url() : "";
        auto printer_agent = agent ? agent->get_printer_agent() : nullptr;
        const CameraOrientation orientation = printer_agent ? printer_agent->get_camera_orientation() : CameraOrientation{};
        m_camera_exists = !url.empty();
        Enable(obj && m_camera_exists);
        // Another camera of the same printer can differ only in its orientation
        changed = machine != m_machine || url != m_agent_camera_url || orientation != m_agent_camera_orientation;
        m_agent_camera_url = url;
        m_agent_camera_orientation = orientation;
        m_url = from_u8(url);
    } else if (uses_webrtc) {
        m_camera_exists = obj != nullptr;
        Enable(obj != nullptr);
        changed = machine != m_machine;
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::SetMachineObject webrtc: changed=" << changed
                                << " last_state=" << m_last_state << " web_user_stopped=" << m_web_user_stopped;
        m_url.clear();
        m_agent_camera_url.clear();
    } else if (!is_bambu_printer_agent()) {
        // The active agent reports no camera stream (OPCP 08: no usable ipcam.streams entry).
        const bool had_camera = m_camera_exists;
        m_camera_exists = false;
        Enable(false);
        changed = machine != m_machine || !m_agent_camera_url.empty() || had_camera;
        m_url.clear();
        m_agent_camera_url.clear();
        m_agent_camera_orientation = {};
    } else {
        if (obj) {
            m_camera_exists  = obj->has_ipcam;
            m_dev_ver        = obj->get_ota_version();
            m_lan_mode       = obj->is_lan_mode_printer();
            m_lan_proto      = obj->liveview_local;
            m_remote_proto   = obj->get_liveview_remote();
            m_lan_ip         = obj->get_dev_ip();
            m_lan_passwd     = obj->get_access_code();
            m_device_busy    = obj->is_camera_busy_off();
            m_tutk_state     = obj->tutk_state;

            if (DevPrinterConfigUtil::get_printer_series_str(obj->printer_type) == "series_o" && BBLNetworkPlugin::instance().use_legacy_network()) {
                // Legacy plugin cannot support remote play for H2D, force using local mode
                m_remote_proto = LiveviewRemote::LVR_None;
            }
        } else {
            m_camera_exists = false;
            m_lan_mode = false;
            m_lan_proto = LiveviewLocal::LVL_None;
            m_lan_ip.clear();
            m_lan_passwd.clear();
            m_dev_ver.clear();
            m_tutk_state.clear();
            m_remote_proto = 0;
            m_device_busy = false;
        }
        Enable(obj && obj->is_info_ready() && obj->m_push_count > 0);
        if (machine == m_machine)
            return;

        m_machine = machine;
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl switch machine: " << m_machine;
        m_disable_lan = false;
        m_failed_retry = 0;
        m_last_failed_codes.clear();
        m_last_user_play = wxDateTime::Now();
        std::string stream_url;
        if (get_stream_url(&stream_url)) {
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

wxString hide_id_middle_string(wxString const &str, size_t offset = 0, size_t length = -1)
{
#if BBL_RELEASE_TO_PUBLIC
    if (length == size_t(-1)) length = str.Length() - offset;
    if (length <= 8) return str;
    return str.Left(offset + 4) + wxString(length - 8, '*') + str.Mid(offset + length - 4);
#else
    return str;
#endif
}

wxString hide_passwd(wxString url, std::vector<wxString> const &passwords)
{
#if BBL_RELEASE_TO_PUBLIC
    for (auto &p : passwords) {
        auto i = url.find(p);
        if (i == wxString::npos)
            continue;
        auto j = i + p.length();
        if (p[p.length() - 1] == '=') {
            i = j;
            j = url.find('&', i);
            if (j == wxString::npos) j = url.length();
        }
        auto l = size_t(j - i);
        if (p[0] == '?' || p[0] == '&')
            url = hide_id_middle_string(url, i, l);
        else if (j == url.length() || url[j] == '@' || url[j] == '&')
            url.replace(i, l, l, wxUniChar('*'));
    }
#endif
    return url;
}

void refresh_agora_url(char const* device, char const* dev_ver, char const* channel, void* context, void (*callback)(void* context, char const* url))
{
    std::string device2 =device;
    device2 += "|";
    device2 += dev_ver;
    device2 += "|\"agora\"|";
    device2 += channel;
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "agora_refresh", {{"request", device2}}));
    wxGetApp().getAgent()->get_camera_url(device2, [context, callback](std::string url) {
        callback(context, url.c_str());
    }, wxGetApp().get_printer_cloud_provider());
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

    if (!is_bambu_printer_agent()) {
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

        // Some printers serve their stream only once asked to start it. Bambu Lab printers never get here. The request
        // goes ahead of the stream's load on the media thread, so a slow printer does not hold up the UI.
        if (!is_webrtc && printer_agent) {
            boost::unique_lock lock(m_mutex);
            m_tasks.push_back({"<run>", nullptr, [printer_agent, dev_id = m_machine] {
                                   const int ret = printer_agent->command_start_camera(dev_id).native_code;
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
    if (m_machine.empty()) {
        Stop(_L("Please confirm if the printer is connected."));
        return;
    }
    if (!IsEnabled()) {
        Stop(_L("Please confirm if the printer is connected."));
        return;
    }
    if (m_device_busy) {
        Stop(_L("The printer is currently busy downloading. Please try again after it finishes."));
        m_failed_retry = 0;
        return;
    }
    if (!m_camera_exists) {
        Stop(_L("Printer camera is malfunctioning."));
        return;
    }

    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::Play: " << m_lan_proto << m_remote_proto << m_disable_lan;
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "play",
                                           {{"lan_mode", m_lan_mode},
                                            {"lan_proto", m_lan_proto},
                                            {"remote_proto", m_remote_proto},
                                            {"disable_lan", m_disable_lan},
                                            {"has_lan_ip", !m_lan_ip.empty()},
                                            {"tutk_state", m_tutk_state},
                                            {"camera_exists", m_camera_exists},
                                            {"device_busy", m_device_busy}}));
    std::string  agent_version = agent ? agent->get_version() : "";
    if (m_lan_proto > LiveviewLocal::LVL_Disable && (m_lan_mode || !m_remote_proto) && !m_disable_lan && !m_lan_ip.empty()) {
        m_disable_lan = m_remote_proto && !m_lan_mode; // try remote next time
        std::string url;
        if (m_lan_proto == LiveviewLocal::LVL_Local)
            url = "bambu:///local/" + m_lan_ip + ".?port=6000&user=" + m_lan_user + "&passwd=" + m_lan_passwd;
        else if (m_lan_proto == LiveviewLocal::LVL_Rtsps)
            url = "bambu:///rtsps___" + m_lan_user + ":" + m_lan_passwd + "@" + m_lan_ip + "/streaming/live/1?proto=rtsps";
        else if (m_lan_proto == LiveviewLocal::LVL_Rtsp)
            url = "bambu:///rtsp___" + m_lan_user + ":" + m_lan_passwd + "@" + m_lan_ip + "/streaming/live/1?proto=rtsp";
        url += "&device=" + m_machine;
        url += "&net_ver=" + agent_version;
        url += "&dev_ver=" + m_dev_ver;
        url += "&cli_id=" + wxGetApp().app_config->get("slicer_uuid");
        url += "&cli_ver=" + std::string(SLIC3R_VERSION);
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: " << hide_passwd(hide_id_middle_string(url, url.find(m_lan_ip), m_lan_ip.length()), {m_lan_passwd});
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "url_lan",
                                               {{"lan_proto", m_lan_proto}, {"url", PrinterCommLogger::redact_url(url)}}));
        m_url = url;
        load();
        m_button_play->SetIcon("media_stop");
        return;
    }

    // m_lan_mode && m_lan_proto > LVL_Disable (use local tunnel)
    // m_lan_mode && m_lan_proto == LVL_Disable (*)
    // m_lan_mode && m_lan_proto == LVL_None (x)
    // !m_lan_mode && m_remote_proto (go on)
    // !m_lan_mode && !m_remote_proto && m_lan_proto > LVL_None (use local tunnel)
    // !m_lan_mode && !m_remote_proto && m_lan_proto == LVL_Disable (*)
    // !m_lan_mode && !m_remote_proto && m_lan_proto == LVL_None (x)

    if (m_lan_proto <= LiveviewLocal::LVL_Disable && (m_lan_mode || !m_remote_proto)) {
        Stop(m_lan_proto == LiveviewLocal::LVL_None
            ? _L("A problem occurred. Please update the printer firmware and try again.")
            : _L("LAN Only Liveview is off. Please turn on the liveview on printer screen."));
        return;
    }

    m_disable_lan = false;
    m_failed_code = 0;
    m_last_state  = MEDIASTATE_INITIALIZING;
    m_button_play->SetIcon("media_stop");

    if (!m_remote_proto) { // not support tutk
        m_failed_code = -1;
        m_url = "bambu:///local/";
        Stop(_L("Please enter the IP of the printer to connect."));
        return;
    }

    m_label_stat->SetLabel({});
    SetStatus(_L("Initializing..."));

    if (agent) {
        std::string protocols[] = {"", "\"tutk\"", "\"agora\"", "\"tutk\",\"agora\""};
        agent->get_camera_url(m_machine + "|" + m_dev_ver + "|" + protocols[m_remote_proto],
                [this, m = m_machine, v = agent_version, dv = m_dev_ver, token = std::weak_ptr(m_token)](std::string url) {
            if (token.expired()) {
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": token has been expired";
                return;
            }

            if (boost::algorithm::starts_with(url, "bambu:///")) {
                url += "&device=" + into_u8(m);
                url += "&net_ver=" + v;
                url += "&dev_ver=" + dv;
                url += "&refresh_url=" + boost::lexical_cast<std::string>(&refresh_agora_url);
                url += "&cli_id=" + wxGetApp().app_config->get("slicer_uuid");
                url += "&cli_ver=" + std::string(SLIC3R_VERSION);
            }
            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: " << hide_passwd(url,
                    {"?uid=", "authkey=", "passwd=", "license=", "token="});
            PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "url_remote",
                                                   {{"url", PrinterCommLogger::redact_url(url)}}));
            CallAfter([this, m, url] {
                if (m != m_machine) {
                    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl drop late ttcode for machine: " << m;
                    return;
                }
                if (m_last_state == MEDIASTATE_INITIALIZING) {
                    if (url.empty() || !boost::algorithm::starts_with(url, "bambu:///")) {
                        m_failed_code = 3;
                        if (boost::ends_with(url, "]")) {
                            size_t n = url.find_last_of('[');
                            if (n != std::string::npos)
                                m_failed_code = std::atoi(url.substr(n + 1, url.length() - n - 2).c_str());
                        }
                        Stop(_L("Connection Failed. Please check the network and try again"), from_u8(url));
                    } else {
                        m_url = url;
                        load();
                    }
                } else {
                    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl drop late ttcode for state: " << m_last_state;
                }
            });
        }, wxGetApp().get_printer_cloud_provider());
    }
}

void start_ping_test();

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
    // The Bambu Lab path below clears m_url and reads a tunnel from its path, which an agent's camera URL has not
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
            auto iter = error_messages.find(m_failed_code);
            auto msg2 = iter == error_messages.end()
                ? _L("Please check the network and try again. You can restart or update the printer if the issue persists.")
                : _L(iter->second.c_str());
            if (m_failed_code == 1) {
                if (m_last_state == wxMEDIASTATE_PLAYING)
                    msg2 = _L("The printer has been logged out and cannot connect.");
            }
#if !BBL_RELEASE_TO_PUBLIC && defined(__WINDOWS__)
            if (m_failed_code < 0)
                boost::thread ping_thread = Slic3r::create_thread([] {
                    start_ping_test();
                });
#endif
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

    auto tunnel = m_url.empty() ? "" : into_u8(wxURI(m_url).GetPath()).substr(1);
    if (auto n = tunnel.find_first_of("/_"); n != std::string::npos)
        tunnel = tunnel.substr(0, n);
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "stop",
                                           {{"tunnel", tunnel},
                                            {"last_state", last_state},
                                            {"failed_code", m_failed_code},
                                            {"failed_retry", m_failed_retry}}));
    if (last_state != wxMEDIASTATE_PLAYING && m_failed_code != 0
            && m_last_failed_codes.find(m_failed_code) == m_last_failed_codes.end()
            && (m_user_triggered || m_failed_retry > 3)) {
        m_last_failed_codes.insert(m_failed_code);
    }

    m_url.clear();
    ++m_failed_retry;
    bool local = tunnel == "local" || tunnel == "rtsp" ||
                 tunnel == "rtsps";
    if (m_failed_code < 0 && last_state != wxMEDIASTATE_PLAYING && local && (m_failed_retry > 1 || m_user_triggered)) {
        m_next_retry = wxDateTime(); // stop retry
        if (wxGetApp().show_modal_ip_address_enter_dialog(false, _L("LAN Connection Failed (Failed to start liveview)"))) {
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
    std::string file_url = data_dir() + "/cameratools/url.txt";
    if (m_streaming) {
        boost::nowide::ofstream file(file_url);
        file.close();
        m_streaming = false;
        return;
    } else if (!boost::filesystem::exists(file_url)) {
        boost::nowide::ofstream file(file_url);
        file.close();
    }
    std::string url;
    if (!get_stream_url(&url)) {
        // create stream pipeline
        bool need_install = false;
        if (!start_stream_service(&need_install)) {
            if (!need_install) return;
            auto res = MessageDialog(this->GetParent(), _L("Virtual Camera Tools is required for this task!\nDo you want to install them?"), _L("Info"),
                                    wxOK | wxCANCEL).ShowModal();
            if (res == wxID_OK) {
                // download tools
                struct DownloadProgressDialog2 : DownloadProgressDialog
                {
                    MediaPlayCtrl *ctrl;
                    DownloadProgressDialog2(MediaPlayCtrl *ctrl) : DownloadProgressDialog(_L("Downloading Virtual Camera Tools")), ctrl(ctrl) {}
                    struct UpgradeNetworkJob2 : UpgradeNetworkJob
                    {
                        UpgradeNetworkJob2() {
                            name         = "cameratools";
                            package_name = "camera_tools.zip";
                        }
                    };
                    std::unique_ptr<UpgradeNetworkJob> make_job() override
                    { return std::make_unique<UpgradeNetworkJob2>(); }
                    void                               on_finish() override
                    {
                        ctrl->CallAfter([ctrl = this->ctrl] { ctrl->ToggleStream(); });
                        EndModal(wxID_CLOSE);
                    }
                };
                DownloadProgressDialog2 dlg(this);
                dlg.ShowModal();
            }
            return;
        }
    }
    if (!url.empty() && wxGetApp().app_config->get("not_show_vcamera_stop_prev") != "1") {
        MessageDialog dlg(this->GetParent(), _L("Another virtual camera is running.\nOrca Slicer supports only a single virtual camera.\nDo you want to stop this virtual camera?"), _L("Warning"),
                                 wxYES | wxCANCEL | wxICON_INFORMATION);
        dlg.show_dsa_button();
        auto          res = dlg.ShowModal();
        if (dlg.get_checkbox_state())
            wxGetApp().app_config->set("not_show_vcamera_stop_prev", "1");
        if (res == wxID_CANCEL) return;
    }
    if (m_lan_proto > LiveviewLocal::LVL_Disable && (m_lan_mode || !m_remote_proto) && !m_disable_lan && !m_lan_ip.empty()) {
        std::string url;
        if (m_lan_proto == LiveviewLocal::LVL_Local)
            url = "bambu:///local/" + m_lan_ip + ".?port=6000&user=" + m_lan_user + "&passwd=" + m_lan_passwd;
        else if (m_lan_proto == LiveviewLocal::LVL_Rtsps)
            url = "bambu:///rtsps___" + m_lan_user + ":" + m_lan_passwd + "@" + m_lan_ip + "/streaming/live/1?proto=rtsps";
        else if (m_lan_proto == LiveviewLocal::LVL_Rtsp)
            url = "bambu:///rtsp___" + m_lan_user + ":" + m_lan_passwd + "@" + m_lan_ip + "/streaming/live/1?proto=rtsp";
        url += "&device=" + into_u8(m_machine);
        url += "&dev_ver=" + m_dev_ver;
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::ToggleStream: " << hide_passwd(hide_id_middle_string(url, url.find(m_lan_ip), m_lan_ip.length()), {m_lan_passwd});
        std::string             file_url = data_dir() + "/cameratools/url.txt";
        boost::nowide::ofstream file(file_url);
        auto                    url2 = encode_path(url.c_str());
        file.write(url2.c_str(), url2.size());
        file.close();
        m_streaming = true;
        return;
    }
    NetworkAgent *agent = wxGetApp().getAgent();
    if (!agent) return;
    std::string protocols[] = {"", "\"tutk\"", "\"agora\"", "\"tutk\",\"agora\""};
    agent->get_camera_url(m_machine + "|" + m_dev_ver + "|" + protocols[m_remote_proto],
            [this, m = m_machine, v = agent->get_version(), dv = m_dev_ver](std::string url) {
        if (boost::algorithm::starts_with(url, "bambu:///")) {
            url += "&device=" + m;
            url += "&net_ver=" + v;
            url += "&dev_ver=" + dv;
            url += "&refresh_url=" + boost::lexical_cast<std::string>(&refresh_agora_url);
            url += "&cli_id=" + wxGetApp().app_config->get("slicer_uuid");
            url += "&cli_ver=" + std::string(SLIC3R_VERSION);
        }
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::ToggleStream: " << hide_passwd(url,
                {"?uid=", "authkey=", "passwd=", "license=", "token="});
        CallAfter([this, m, url] {
            if (m != m_machine) return;
            if (url.empty() || !boost::algorithm::starts_with(url, "bambu:///")) {
                MessageDialog(this->GetParent(), wxString::Format(_L("Virtual camera initialize failed (%s)!"), url.empty() ? _L("Network unreachable") : from_u8(url)), _L("Information"),
                              wxICON_INFORMATION)
                    .ShowModal();
                return;
            }
            std::string             file_url = data_dir() + "/cameratools/url.txt";
            boost::nowide::ofstream file(file_url);
            auto                    url2 = encode_path(url.c_str());
            file.write(url2.c_str(), url2.size());
            file.close();
            m_streaming = true;
        });
    }, wxGetApp().get_printer_cloud_provider());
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
            m_disable_lan = false;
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
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::SetStatus: " << msg.ToUTF8().data() << " tutk_state: " << m_tutk_state;
#ifdef __WXMSW__
    OutputDebugStringA("MediaPlayCtrl::SetStatus: ");
    OutputDebugStringA(msg.ToUTF8().data());
    OutputDebugStringA("\n");
#endif // __WXMSW__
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
    if (mode == CameraStreamMode::none && wxGetApp().app_config->get("internal_developer_mode") == "true") {
        std::string file_h264 = data_dir() + "/video.h264";
        std::string file_info = data_dir() + "/video.info";
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl dump video to " << file_h264;
        // closed by BambuSource
        FILE *dump_h264_file = boost::nowide::fopen(file_h264.c_str(), "wb");
        FILE *dump_info_file = boost::nowide::fopen(file_info.c_str(), "wb");
        m_url                = m_url + "&dump_h264=" + boost::lexical_cast<std::string>(dump_h264_file);
        m_url                = m_url + "&dump_info=" + boost::lexical_cast<std::string>(dump_info_file);
    }
    boost::unique_lock lock(m_mutex);
    m_tasks.push_back({m_url, m_active_media_controller});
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
            if (task.controller)
                task.controller->Load(wxURI(task.command));
            BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: end load";
        }
        lock.lock();
        m_tasks.pop_front();
        wxMediaEvent theEvent(wxEVT_MEDIA_STATECHANGED, m_media_ctrl->GetId());
        theEvent.SetId(0);
        m_media_ctrl->GetEventHandler()->AddPendingEvent(theEvent);
    }
}

bool MediaPlayCtrl::start_stream_service(bool *need_install)
{
#ifdef __WIN32__
    auto tools_dir = boost::nowide::widen(data_dir())  + L"\\cameratools\\";
    auto file_source = tools_dir + L"bambu_source.exe";
    auto file_ffmpeg = tools_dir + L"ffmpeg.exe";
    auto file_ff_cfg = tools_dir + L"ffmpeg.cfg";
#else
    auto tools_dir   = data_dir() + "/cameratools/";
    auto file_source = tools_dir + "bambu_source";
    auto file_ffmpeg = tools_dir + "ffmpeg";
    auto file_ff_cfg = tools_dir + "ffmpeg.cfg";
#endif
    if (!boost::filesystem::exists(file_source) || !boost::filesystem::exists(file_ffmpeg) || !boost::filesystem::exists(file_ff_cfg)) {
        if (need_install) *need_install = true;
        return false;
    }
    std::string file_url  = data_dir() + "/cameratools/url.txt";
    if (!boost::filesystem::exists(file_url)) {
        boost::nowide::ofstream file(file_url);
        file.close();
    }
    wxString file_url2 = L"bambu:///camera/" + from_u8(file_url);
    file_url2.Replace("\\", "/");
    file_url2 = wxURI(file_url2).BuildURI();
    try {
        std::string configs;
        load_string_file(file_ff_cfg, configs);
        std::vector<std::string> configss;
        boost::algorithm::split(configss, configs, boost::algorithm::is_any_of("\r\n"));
        configss.erase(std::remove(configss.begin(), configss.end(), std::string()), configss.end());
        boost::process::pipe intermediate;
        boost::filesystem::path start_dir(boost::filesystem::path(data_dir()) / "plugins");
#ifdef __WXMSW__
        auto plugins_dir = boost::nowide::widen(data_dir()) + L"\\plugins\\";
        for (auto dll : {L"BambuSource.dll", L"live555.dll"}) {
            auto file_dll  = tools_dir + dll;
            auto file_dll2 = plugins_dir + dll;
            if (!boost::filesystem::exists(file_dll) || boost::filesystem::last_write_time(file_dll) != boost::filesystem::last_write_time(file_dll2))
                boost::filesystem::copy_file(file_dll2, file_dll, boost::filesystem::copy_options::overwrite_existing);
        }
        boost::process::child process_source(file_source, file_url2.ToStdWstring(), boost::process::start_dir(tools_dir),
                                             boost::process::windows::create_no_window,
                                             boost::process::std_out > intermediate, boost::process::limit_handles);
        boost::process::child process_ffmpeg(file_ffmpeg, configss, boost::process::windows::create_no_window,
                                             boost::process::std_in < intermediate, boost::process::limit_handles);
#else
        boost::filesystem::permissions(file_source, boost::filesystem::owner_exe | boost::filesystem::add_perms);
        boost::filesystem::permissions(file_ffmpeg, boost::filesystem::owner_exe | boost::filesystem::add_perms);
        boost::process::child process_source(file_source, file_url2.data().AsInternal(), boost::process::start_dir(start_dir),
                                             boost::process::std_out > intermediate, boost::process::limit_handles);
        boost::process::child process_ffmpeg(file_ffmpeg, configss, boost::process::std_in < intermediate, boost::process::limit_handles);
#endif
        process_source.detach();
        process_ffmpeg.detach();
    } catch (std::exception &e) {
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl failed to start camera stream: " << decode_path(e.what());
        return false;
    }
    return true;
}

bool MediaPlayCtrl::get_stream_url(std::string *url)
{
#ifdef __WIN32__
    HANDLE shm = ::OpenFileMapping(FILE_MAP_READ, FALSE, L"bambu_stream_url");
    if (shm == NULL) return false;
    if (url) {
        char *addr = (char *) MapViewOfFile(shm, FILE_MAP_READ, 0, 0, 0);
        if (addr) {
            *url = addr;
            UnmapViewOfFile(addr);
            url = nullptr;
        }
    }
    CloseHandle(shm);
#else
    std::string file_url = data_dir() + "/cameratools/url.txt";
    key_t key = ::ftok(file_url.c_str(), 1000);
    int shm = ::shmget(key, 1024, 0);
    if (shm == -1) return false;
    struct shmid_ds ds;
    ::shmctl(shm, IPC_STAT, &ds);
    if (ds.shm_nattch == 0) {
        return false;
    }
    if (url) {
        char *addr = (char *) ::shmat(shm, nullptr, 0);
        if (addr != (void*) -1) {
            *url = addr;
            ::shmdt(addr);
            url = nullptr;
        }
    }
#endif
    return url == nullptr;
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
