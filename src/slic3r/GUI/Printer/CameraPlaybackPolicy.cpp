#include "CameraPlaybackPolicy.hpp"

#include "BambuCameraUrl.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/Utils/CameraStream.hpp"
#include "slic3r/Utils/PrinterCommLogger.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Thread.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/lexical_cast.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/thread.hpp>
#include <cstdio>
#include <map>
#include <string>

#include <wx/mediactrl.h>
#include <wx/string.h>
#include <wx/uri.h>

#ifdef __WXMSW__
#include <wx/msw/wrapwin.h>
#endif

static std::map<int, std::string> error_messages = {
    {1, L("The device cannot handle more conversations. Please retry later.")},
    {2, L("Player is malfunctioning. Please reinstall the system player.")},
    {100, L("The player is not loaded; please click the \"play\" button to retry.")},
    {101, L("The player is not loaded; please click the \"play\" button to retry.")},
    {102, L("The player is not loaded; please click the \"play\" button to retry.")},
    {103, L("The player is not loaded; please click the \"play\" button to retry.")},
    {104, L("The player is not loaded because the GStreamer GTK video sink is missing or failed to initialize.")}
};

namespace Slic3r { namespace GUI {

void start_ping_test();

wxString camera_failed_message(int failed_code, bool was_playing)
{
    auto iter = error_messages.find(failed_code);
    wxString msg2 = iter == error_messages.end()
        ? _L("Please check the network and try again. You can restart or update the printer if the issue persists.")
        : _L(iter->second.c_str());
    if (failed_code == 1) {
        if (was_playing)
            msg2 = _L("The printer has been logged out and cannot connect.");
    }
    return msg2;
}

wxString camera_problem_message(CameraProblem problem)
{
    switch (problem) {
    case CameraProblem::NotConnected:
        return _L("Please confirm if the printer is connected.");
    case CameraProblem::Busy:
        return _L("The printer is currently busy downloading. Please try again after it finishes.");
    case CameraProblem::Missing:
        return _L("Printer camera is malfunctioning.");
    case CameraProblem::Firmware:
        return _L("A problem occurred. Please update the printer firmware and try again.");
    case CameraProblem::LanDisabled:
        return _L("LAN Only Liveview is off. Please turn on the liveview on printer screen.");
    case CameraProblem::AddressRequired:
        return _L("Please enter the IP of the printer to connect.");
    case CameraProblem::ConnectionFailed:
        return _L("Connection Failed. Please check the network and try again");
    }
    return wxString();
}

wxString camera_lan_connection_failed_title()
{
    return _L("LAN Connection Failed (Failed to start liveview)");
}

wxString camera_idle_image_path()
{
    // The idle picture follows the selected printer preset's vendor.
    PresetBundle* bundle = wxGetApp().preset_bundle;
    if (bundle && bundle->is_bbl_vendor())
        return from_u8(resources_dir() + "/images/live_stream_bambu.png");
    return from_u8(resources_dir() + "/images/live_stream_default.png");
}

bool camera_stat_debug_size_enabled()
{
#if !BBL_RELEASE_TO_PUBLIC
    return true;
#else
    return false;
#endif
}

void maybe_start_camera_ping_test(int failed_code)
{
#if !BBL_RELEASE_TO_PUBLIC && defined(__WINDOWS__)
    if (failed_code < 0)
        boost::thread ping_thread = Slic3r::create_thread([] { start_ping_test(); });
#else
    (void) failed_code;
#endif
}

void append_camera_developer_dump_url(wxString& url)
{
    std::string file_h264 = data_dir() + "/video.h264";
    std::string file_info = data_dir() + "/video.info";
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl dump video to " << file_h264;
    // closed by BambuSource
    FILE *dump_h264_file = boost::nowide::fopen(file_h264.c_str(), "wb");
    FILE *dump_info_file = boost::nowide::fopen(file_info.c_str(), "wb");
    url                  = url + "&dump_h264=" + boost::lexical_cast<std::string>(dump_h264_file);
    url                  = url + "&dump_info=" + boost::lexical_cast<std::string>(dump_info_file);
}

std::string camera_refresh_callback_string()
{
    return boost::lexical_cast<std::string>(&refresh_agora_url);
}

std::string camera_stream_path_name(const wxString& url)
{
    auto path = url.empty() ? "" : into_u8(wxURI(url).GetPath()).substr(1);
    if (auto n = path.find_first_of("/_"); n != std::string::npos)
        path = path.substr(0, n);
    return path;
}

bool camera_stream_path_is_local(const std::string& path)
{
    return path == "local" || path == "rtsp" || path == "rtsps";
}

bool camera_should_prompt_lan_address(int failed_code, int last_state, int failed_retry, bool user_triggered, bool local)
{
    return failed_code < 0 && last_state != wxMEDIASTATE_PLAYING && local && (failed_retry > 1 || user_triggered);
}

std::string log_camera_stop_diagnostics(const wxString& url, int last_state, int failed_code, int failed_retry)
{
    auto tunnel = camera_stream_path_name(url);
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "stop",
                                           {{"tunnel", tunnel},
                                            {"last_state", last_state},
                                            {"failed_code", failed_code},
                                            {"failed_retry", failed_retry}}));
    return tunnel;
}

void log_camera_play_diagnostics(const CameraDeviceSnapshot& snapshot, const CameraOpenOptions& options, int remote_proto)
{
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::Play: " << int(snapshot.local) << remote_proto << options.skip_local;
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "play",
                                           {{"lan_mode", snapshot.lan_only},
                                            {"lan_proto", int(snapshot.local)},
                                            {"remote_proto", remote_proto},
                                            {"disable_lan", options.skip_local},
                                            {"has_lan_ip", !snapshot.address.empty()},
                                            {"tutk_state", snapshot.tutk_state},
                                            {"camera_exists", options.exists},
                                            {"device_busy", snapshot.busy}}));
}

void log_camera_play_lan_url(const CameraDeviceSnapshot& snapshot, const std::string& url)
{
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: "
                            << hide_passwd(hide_id_middle_string(url, url.find(snapshot.address), snapshot.address.length()),
                                           {snapshot.access_code});
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "url_lan",
                                           {{"lan_proto", int(snapshot.local)}, {"url", PrinterCommLogger::redact_url(url)}}));
}

void log_camera_play_remote_url(const std::string& url)
{
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl: " << hide_passwd(url,
            {"?uid=", "authkey=", "passwd=", "license=", "token="});
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "url_remote",
                                           {{"url", PrinterCommLogger::redact_url(url)}}));
}

void log_camera_toggle_stream_lan_url(const CameraDeviceSnapshot& snapshot, const std::string& url)
{
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::ToggleStream: "
                            << hide_passwd(hide_id_middle_string(url, url.find(snapshot.address), snapshot.address.length()),
                                           {snapshot.access_code});
}

void log_camera_toggle_stream_remote_url(const std::string& url)
{
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::ToggleStream: " << hide_passwd(url,
            {"?uid=", "authkey=", "passwd=", "license=", "token="});
}

void log_camera_status(const wxString& msg, const CameraDeviceSnapshot& snapshot)
{
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::SetStatus: " << msg.ToUTF8().data() << " tutk_state: " << snapshot.tutk_state;
#ifdef __WXMSW__
    OutputDebugStringA("MediaPlayCtrl::SetStatus: ");
    OutputDebugStringA(msg.ToUTF8().data());
    OutputDebugStringA("\n");
#endif // __WXMSW__
}

}} // namespace Slic3r::GUI
