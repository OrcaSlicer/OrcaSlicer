#include "BambuCameraUrl.hpp"

#include "BambuCameraBackend.hpp"
#include "ICameraPlaybackBackend.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/Utils/BBLCameraBackend.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/PrinterCommLogger.hpp"

#include <cstddef>
#include <string>
#include <vector>

#include <wx/string.h>
#include <wx/uri.h>

namespace Slic3r { namespace GUI {

namespace {

struct BambuCameraPlaybackBackendRegistration
{
    BambuCameraPlaybackBackendRegistration()
    {
        ::register_camera_playback_backend(
            bambu_camera_playback_backend_id(),
            [] { return make_bambu_tunnel_playback_backend(); },
            [](const wxURI& url) {
                return url.HasScheme() && url.GetScheme().CmpNoCase("bambu") == 0;
            });
    }
};

BambuCameraPlaybackBackendRegistration bambu_camera_playback_backend_registration;

} // namespace

wxString hide_id_middle_string(wxString const &str, size_t offset, size_t length)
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

void refresh_agora_url(char const *device, char const *dev_ver, char const *channel, void *context,
                       void (*callback)(void *context, char const *url))
{
    std::string device2 = device;
    device2 += "|";
    device2 += dev_ver;
    device2 += "|\"agora\"|";
    device2 += channel;
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "agora_refresh", {{"request", device2}}));
    wxGetApp().getAgent()->get_camera_url(device2, [context, callback](std::string url) {
        callback(context, url.c_str());
    }, wxGetApp().get_printer_cloud_provider());
}

}} // namespace Slic3r::GUI
