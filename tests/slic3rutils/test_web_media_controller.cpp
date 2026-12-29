#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_all.hpp>

#include <slic3r/GUI/WebMediaController.hpp>

#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <wx/string.h>
#include <wx/sharedptr.h>
#include <wx/vector.h>
#include "slic3r/Utils/IPrinterAgent.hpp"
#include <wx/uri.h>
#include <wx/webview.h>

#include <string>
#include <vector>

class wxColour;
class wxPoint;
class wxSize;
class wxWindow;

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

class StubWebView final : public wxWebView
{
public:
    bool SetBackgroundColour(const wxColour&) override
    {
        events.emplace_back("background");
        return true;
    }

    bool Create(wxWindow*, wxWindowID, const wxString&, const wxPoint&, const wxSize&, long, const wxString&) override { return true; }
    wxString GetCurrentTitle() const override { return {}; }
    wxString GetCurrentURL() const override { return {}; }
    bool IsBusy() const override { return false; }
    bool IsEditable() const override { return false; }
    void LoadURL(const wxString& url) override
    {
        events.emplace_back("url");
        loaded_url = url.ToStdString();
    }
    void Print() override {}
    void RegisterHandler(wxSharedPtr<wxWebViewHandler>) override {}
    void Reload(wxWebViewReloadFlags) override {}
    void SetEditable(bool) override {}
    void Stop() override { events.emplace_back("stop"); }
    bool CanGoBack() const override { return false; }
    bool CanGoForward() const override { return false; }
    void GoBack() override {}
    void GoForward() override {}
    void ClearHistory() override { events.emplace_back("history"); }
    void EnableHistory(bool) override {}
    wxVector<wxSharedPtr<wxWebViewHistoryItem>> GetBackwardHistory() override { return {}; }
    wxVector<wxSharedPtr<wxWebViewHistoryItem>> GetForwardHistory() override { return {}; }
    void LoadHistoryItem(wxSharedPtr<wxWebViewHistoryItem>) override {}
    bool CanSetZoomType(wxWebViewZoomType) const override { return false; }
    float GetZoomFactor() const override { return 1.0f; }
    wxWebViewZoomType GetZoomType() const override { return wxWEBVIEW_ZOOM_TYPE_LAYOUT; }
    void SetZoomFactor(float) override {}
    void SetZoomType(wxWebViewZoomType) override {}
    bool CanUndo() const override { return false; }
    bool CanRedo() const override { return false; }
    void Undo() override {}
    void Redo() override {}
    void* GetNativeBackend() const override { return nullptr; }

    bool RunScript(const wxString& javascript, wxString*) const override
    {
        events.emplace_back("script");
        script = javascript.ToStdString();
        return true;
    }

protected:
    void DoSetPage(const wxString& html, const wxString& base_url) override
    {
        events.emplace_back("page");
        page      = html.ToStdString();
        page_base = base_url.ToStdString();
    }

public:
    mutable std::vector<std::string> events;
    std::string              page;
    std::string              page_base;
    mutable std::string      script;
    std::string              loaded_url;
};

} // namespace

TEST_CASE("Web media controller tears down a snapshot lifecycle", "[WebMediaController][integration]")
{
    StubWebView         view;
    WebMediaController  controller(&view);

    controller.set_mode(CameraStreamMode::http_snapshot);
    controller.Load(wxURI("http://camera.example/frame.jpg"));
    controller.Play();

    REQUIRE(view.events.size() == 3);
    CHECK(view.events[0] == "background");
    CHECK(view.events[1] == "page");
    CHECK(view.events[2] == "page");
    CHECK(view.page.find("stopCameraRefresh") != std::string::npos);
    CHECK(view.page.find("http://camera.example/frame.jpg") != std::string::npos);

    controller.Stop();

    // The page's stopCameraRefresh() goes to the native backend, which the stub has none of, so the
    // script never reaches the stub's RunScript().
    REQUIRE(view.events.size() == 6);
    CHECK(view.events[3] == "stop");
    CHECK(view.events[4] == "page");
    CHECK(view.events[5] == "history");
    CHECK(view.script.empty());
    CHECK(view.page.empty());
    CHECK(view.page_base == "about:blank");

    controller.Play();
    CHECK(view.page.find("http://camera.example/frame.jpg") == std::string::npos);
}

TEST_CASE("The snapshot view turns its frames as the printer's camera orientation says", "[WebMediaController]")
{
    StubWebView        view;
    WebMediaController controller(&view);
    controller.set_mode(CameraStreamMode::http_snapshot);
    controller.Load(wxURI("http://camera.example/frame.jpg"));

    // An upright camera's frame is left as it is.
    controller.Play();
    CHECK(view.page.find("setCameraOrientation(0,0,0);") != std::string::npos);

    // Turned first, then mirrored on screen; a half turn keeps the view's shape.
    controller.set_orientation(true, false, 180);
    controller.Play();
    CHECK(view.page.find("setCameraOrientation(1,0,180);") != std::string::npos);

    // A quarter turn swaps the frame's width and height, so the turned frame fills the view.
    controller.set_orientation(false, true, 90);
    controller.Play();
    CHECK(view.page.find("setCameraOrientation(0,1,90);") != std::string::npos);

    // Only a quarter turn is a rotation.
    controller.set_orientation(false, false, 45);
    controller.Play();
    CHECK(view.page.find("setCameraOrientation(0,0,0);") != std::string::npos);
}

TEST_CASE("Web media controller shows snapshots as the camera is mounted", "[WebMediaController]")
{
    StubWebView        view;
    WebMediaController controller(&view);
    controller.set_mode(CameraStreamMode::http_snapshot);
    controller.Load(wxURI("http://camera.example/frame.jpg"));

    // Upright, the page has no orientation CSS; only the live script keeps the frame upright.
    controller.Play();
    CHECK(view.page.find("setCameraOrientation(0,0,0);") != std::string::npos);
    CHECK(view.page.find("display:block;}</style>") != std::string::npos);

    CameraOrientation orientation;
    orientation.flip_horizontal = true;
    orientation.flip_vertical   = true;
    controller.set_orientation(orientation);
    controller.Play();
    CHECK(view.page.find("transform: scaleX(-1) scaleY(-1);") != std::string::npos);

    // A quarter turn swaps the picture's width and height before turning it
    orientation.flip_vertical = false;
    orientation.rotation      = 90;
    controller.set_orientation(orientation);
    controller.Play();
    CHECK(view.page.find("width:100vh;height:100vw;transform:translate(-50%,-50%) scaleX(-1) rotate(90deg);") != std::string::npos);
}
