#include "WebMediaController.hpp"
#include "IPrinterAgent.hpp"
#include "Widgets/WebView.hpp"

#include <string>

#include <wx/gdicmn.h>
#include <wx/uri.h>
#include <wx/webview.h>

namespace Slic3r { namespace GUI {

namespace {

void initialize_webview(wxWebView* webview)
{
    if (!webview)
        return;

    webview->SetBackgroundColour(*wxBLACK);
    webview->SetPage("<html><head><style>html,body{margin:0;height:100%;background:#000;}</style></head><body></body></html>", "");
}

// The CSS that shows a picture as a camera mounted with `orientation` does, as Mainsail does: turned, then mirrored. A
// picture turned a quarter is laid out with the page's width and height swapped, so it fills the page once turned.
std::string orientation_css(const CameraOrientation& orientation)
{
    if (orientation.is_identity())
        return {};
    std::string css = "img{";
    if (orientation.rotation == 90 || orientation.rotation == 270)
        css += "position:absolute;left:50%;top:50%;width:100vh;height:100vw;transform:translate(-50%,-50%)";
    else
        css += "transform:";
    if (orientation.flip_horizontal)
        css += " scaleX(-1)";
    if (orientation.flip_vertical)
        css += " scaleY(-1)";
    if (orientation.rotation != 0)
        css += " rotate(" + std::to_string(orientation.rotation) + "deg)";
    return css + ";}";
}

} // namespace

WebMediaController::WebMediaController(wxWebView* webview)
    : m_webview(webview)
{
    initialize_webview(m_webview);
}

void WebMediaController::Load(wxURI url)
{
    m_url = url.BuildURI().ToStdString();
}

void WebMediaController::set_mode(CameraStreamMode mode)
{
    m_stream_mode = mode;
}

void WebMediaController::set_orientation(const CameraOrientation& orientation)
{
    m_orientation = orientation;
}

void WebMediaController::Play()
{
    if (!m_webview)
        return;

    wxString url  = wxString::FromUTF8(m_url);
    wxString html = "<html><head><style>"
                    "html,body{margin:0;height:100%;background:#000;overflow:hidden;}"
                    "img{width:100%;height:100%;object-fit:contain;display:block;}" +
                    orientation_css(m_orientation) +
                    "</style></head><body><img id=\"camera-frame\"";
    if (m_stream_mode == CameraStreamMode::http_snapshot) {
        html += " data-camera-url=\"" + url +
                "\"><script>"
                "const cameraFrame=document.getElementById('camera-frame');"
                "const cameraUrl=cameraFrame.dataset.cameraUrl;"
                "let cameraFrameLoading=false;"
                "function refreshCameraFrame(){"
                "if(cameraFrameLoading)return;"
                "cameraFrameLoading=true;"
                "const nextFrame=new Image();"
                "nextFrame.onload=function(){cameraFrame.src=nextFrame.src;cameraFrameLoading=false;};"
                "nextFrame.onerror=function(){cameraFrameLoading=false;};"
                "nextFrame.src=cameraUrl+(cameraUrl.indexOf('?')>=0?'&':'?')+'_orca_frame='+Date.now();"
                "}"
                "let cameraRefreshInterval=null;"
                "function stopCameraRefresh(){"
                "if(cameraRefreshInterval!==null){"
                "clearInterval(cameraRefreshInterval);"
                "cameraRefreshInterval=null;"
                "}"
                "}"
                "refreshCameraFrame();"
                "cameraRefreshInterval = setInterval(refreshCameraFrame,200);"
                "</script></body></html>";
        m_webview->SetPage(html, url);
    } else {
        // Load MJPEG streams as the top-level document.  Some embedded WebView
        // backends buffer a multipart stream when it is used as an <img> resource,
        // which introduces noticeable live-view latency.
        m_webview->LoadURL(url);
    }
}

void WebMediaController::Stop()
{
    if (m_webview) {
        // Fire-and-forget: nothing reads the result, and wx's synchronous RunScript() waits for it by running a nested
        // event loop, which can wait forever.
        WebView::RunScript(m_webview, "if(typeof stopCameraRefresh==='function') stopCameraRefresh();");
        m_webview->Stop();
        m_webview->SetPage("", "about:blank");
        m_webview->ClearHistory();
    }
    m_url.clear();
}

}} // namespace Slic3r::GUI
