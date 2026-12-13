#include "WebMediaController.hpp"
#include "IPrinterAgent.hpp"
#include "Widgets/WebView.hpp"

#include <wx/gdicmn.h>
#include <wx/string.h>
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

void WebMediaController::set_orientation(bool flip_horizontal, bool flip_vertical, int rotation)
{
    m_flip_horizontal = flip_horizontal;
    m_flip_vertical   = flip_vertical;
    m_rotation        = rotation == 90 || rotation == 180 || rotation == 270 ? rotation : 0;
}

void WebMediaController::Play()
{
    if (!m_webview)
        return;

    // A transform applies its functions right to left: the frame turns first, then mirrors on screen. A
    // quarter-turned frame is laid out with the view's width and height swapped, so it fills the view
    // once turned.
    wxString frame_style = "img{width:100%;height:100%;object-fit:contain;display:block;";
    if (m_rotation != 0 || m_flip_horizontal || m_flip_vertical) {
        const wxString turn = wxString::Format("scale(%d,%d) rotate(%ddeg)", m_flip_horizontal ? -1 : 1, m_flip_vertical ? -1 : 1, m_rotation);
        if (m_rotation == 90 || m_rotation == 270)
            frame_style = "img{position:absolute;top:50%;left:50%;width:100vh;height:100vw;object-fit:contain;display:block;"
                          "transform:translate(-50%,-50%) " + turn + ";";
        else
            frame_style += "transform:" + turn + ";";
    }
    frame_style += "}";

    wxString url  = wxString::FromUTF8(m_url);
    wxString html = "<html><head><style>"
                    "html,body{margin:0;height:100%;background:#000;overflow:hidden;}" +
                    frame_style +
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
