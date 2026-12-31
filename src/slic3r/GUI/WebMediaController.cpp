#include "WebMediaController.hpp"
#include "CameraStream.hpp"
#include "IPrinterAgent.hpp"
#include "Widgets/WebView.hpp"

#include <string>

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

int normalized_rotation(int rotation)
{
    return rotation == 90 || rotation == 180 || rotation == 270 ? rotation : 0;
}

wxString orientation_script(const CameraOrientation& orientation)
{
    return wxString::Format("if(typeof setCameraOrientation==='function') setCameraOrientation(%d,%d,%d);",
                            orientation.flip_horizontal ? 1 : 0, orientation.flip_vertical ? 1 : 0,
                            normalized_rotation(orientation.rotation));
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
    if (m_webview) {
        // The snapshot page reports a stream that stopped delivering frames; "wx" is the handler
        // WebView::CreateWebView registers on the page.
        m_webview->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, [this](wxWebViewEvent& event) {
            if (event.GetString() == "camera_snapshot_error" && m_failure_callback)
                m_failure_callback();
        });
    }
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
    CameraOrientation orientation;
    orientation.flip_horizontal = flip_horizontal;
    orientation.flip_vertical   = flip_vertical;
    orientation.rotation        = rotation;
    set_orientation(orientation);
}

void WebMediaController::set_orientation(const CameraOrientation& orientation)
{
    m_orientation = orientation;
    m_orientation.rotation = normalized_rotation(m_orientation.rotation);

    // A playing snapshot page is updated in place, without reloading the stream.
    if (m_playing && m_webview)
        WebView::RunScript(m_webview, orientation_script(m_orientation));
}

void WebMediaController::Play()
{
    if (!m_webview)
        return;

    m_playing = m_stream_mode == CameraStreamMode::http_snapshot;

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
                "let cameraLastFrameOk=Date.now();"
                "let cameraReportedError=false;"
                // A transform applies its functions right to left: the frame turns first, then mirrors on screen. A
                // quarter-turned frame is laid out with the view's width and height swapped, so it fills the view
                // once turned. The same rules run live when the orientation changes.
                "function setCameraOrientation(flipH,flipV,rotation){"
                "const fh=flipH?-1:1,fv=flipV?-1:1;"
                "const rot=(rotation===90||rotation===180||rotation===270)?rotation:0;"
                "if(rot===90||rot===270){"
                "cameraFrame.style.position='absolute';"
                "cameraFrame.style.top='50%';"
                "cameraFrame.style.left='50%';"
                "cameraFrame.style.width='100vh';"
                "cameraFrame.style.height='100vw';"
                "cameraFrame.style.objectFit='contain';"
                "cameraFrame.style.display='block';"
                "cameraFrame.style.transform='translate(-50%,-50%) scale('+fh+','+fv+') rotate('+rot+'deg)';"
                "}else{"
                // Explicit values, not '', so a previous quarter-turn's inline rules are cleared.
                "cameraFrame.style.position='static';"
                "cameraFrame.style.top='auto';"
                "cameraFrame.style.left='auto';"
                "cameraFrame.style.width='100%';"
                "cameraFrame.style.height='100%';"
                "cameraFrame.style.objectFit='contain';"
                "cameraFrame.style.display='block';"
                "cameraFrame.style.transform=(rot!==0||fh!==1||fv!==1)?'scale('+fh+','+fv+') rotate('+rot+'deg)':'none';"
                "}"
                "}" +
                orientation_script(m_orientation) +
                "function refreshCameraFrame(){"
                "if(cameraFrameLoading)return;"
                "cameraFrameLoading=true;"
                "const nextFrame=new Image();"
                "nextFrame.onload=function(){cameraFrame.src=nextFrame.src;cameraFrameLoading=false;cameraLastFrameOk=Date.now();};"
                "nextFrame.onerror=function(){cameraFrameLoading=false;};"
                "nextFrame.src=cameraUrl+(cameraUrl.indexOf('?')>=0?'&':'?')+'_orca_frame='+Date.now();"
                "}"
                "let cameraRefreshInterval=null;"
                "let cameraWatchdogInterval=null;"
                "function stopCameraRefresh(){"
                "if(cameraRefreshInterval!==null){clearInterval(cameraRefreshInterval);cameraRefreshInterval=null;}"
                "if(cameraWatchdogInterval!==null){clearInterval(cameraWatchdogInterval);cameraWatchdogInterval=null;}"
                "cameraFrameLoading=false;"
                "cameraReportedError=false;"
                "}"
                "refreshCameraFrame();"
                "cameraRefreshInterval = setInterval(refreshCameraFrame,200);"
                // Report a stream that stops delivering frames once, and stop it.
                "cameraWatchdogInterval = setInterval(function(){"
                "if(cameraReportedError)return;"
                "if(Date.now()-cameraLastFrameOk<5000)return;"
                "cameraReportedError=true;"
                "stopCameraRefresh();"
                "if(window.wx&&typeof window.wx.postMessage==='function')window.wx.postMessage('camera_snapshot_error');"
                "},1000);"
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
    m_playing = false;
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
