#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include "slic3r/GUI/CameraView.hpp"

#include <chrono>
#include <cstdlib>
#include <vector>
#include <wx/app.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/file.h>
#include <wx/filename.h>
#include <wx/filesys.h>
#include <wx/frame.h>
#include <wx/gdicmn.h>
#include <wx/init.h>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/utils.h>
#include <wx/webview.h>

static void prepare_camera_test()
{
#ifdef __linux__
    if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY"))
        SKIP("Camera windows require a display.");
#endif
    if (!wxTheApp)
        wxApp::SetInstance(new wxApp);
}

// Let navigation finish before issuing synchronous scripts to the new document.
static void wait_for_page(wxWebView& browser, const wxString& condition)
{
    CAPTURE(condition.ToStdString());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    wxString result;
    do {
        wxYield();
        if (!browser.IsBusy()) {
            REQUIRE(browser.RunScript(condition, &result));
            if (result == "true")
                return;
        }
        wxMilliSleep(10);
    } while (std::chrono::steady_clock::now() < deadline);
    FAIL("Timed out waiting for the camera page");
}

TEST_CASE("Camera views preserve the player and restore its previous layout", "[CameraView]")
{
    prepare_camera_test();
    wxInitializer init;
    REQUIRE(init.IsOk());
    wxFrame main(nullptr, wxID_ANY, "Device");
    auto* status = new wxScrolledWindow(&main);
    status->SetScrollRate(25, 20);
    auto* columns = new wxBoxSizer(wxHORIZONTAL);
    auto* camera = new wxBoxSizer(wxVERTICAL);
    camera->AddSpacer(status->FromDIP(36));
    auto* slot = new wxBoxSizer(wxVERTICAL);
    auto* player = new wxPanel(status);
    auto* video = wxWebView::New(player, wxID_ANY);
    REQUIRE(video);
    auto* video_sizer = new wxBoxSizer(wxVERTICAL);
    video_sizer->Add(video, 1, wxEXPAND);
    player->SetSizer(video_sizer);
    auto* controls = new wxPanel(status);
    controls->SetMinSize({200, 100});
    slot->Add(player, 1, wxEXPAND);
    camera->Add(slot, 1, wxEXPAND);
    columns->Add(camera, 1, wxEXPAND);
    columns->Add(controls);
    status->SetSizer(columns);
    main.SetClientSize(900, 750);
    main.Show();
    main.Layout();
    status->Layout();
    // A changing page exercises the live web camera without a network connection.
    video->SetPage("<html><head><title>Camera feed</title><script>"
                   "window.cameraFrames = 0; setInterval(function() { ++window.cameraFrames; }, 20);"
                   "</script></head><body>Camera</body></html>", "");
    wait_for_page(*video, "typeof window.cameraFrames === 'number'");
    REQUIRE(video->RunScript("window.cameraSession = 'playing'"));
    std::vector<bool> detached;
    const auto make_frame = [status] {
        auto* frame = new wxFrame(status, wxID_ANY, "Camera");
        frame->SetSizerAndFit(new wxBoxSizer(wxVERTICAL));
        return frame;
    };
    Slic3r::GUI::CameraView view(*status, *columns, *slot, *player, make_frame, [&](bool state) { detached.push_back(state); });

    video->Hide();
    video->Show();
    REQUIRE_FALSE(view.theatre());
    CHECK(player->GetRect().GetRight() < controls->GetRect().GetLeft());
    view.toggle_theatre();
    REQUIRE(view.theatre());
    CHECK(player->GetSize().x == status->GetClientSize().x);
    CHECK(player->GetRect().GetBottom() < controls->GetRect().GetTop());
    const int height = player->GetMinHeight();
    status->SetClientSize(700, 750);
    CHECK(player->GetMinHeight() < height);

    status->SetClientSize(900, 360);
    CHECK(player->GetMinHeight() <= 360 - status->FromDIP(48));
    for (bool theatre : {true, false}) {
        CAPTURE(theatre);
        const wxSize embedded_size = player->GetSize();
        view.toggle_pop_out("Printer");
        auto* frame = dynamic_cast<wxFrame*>(player->GetParent());
        REQUIRE(frame);
        REQUIRE_FALSE(frame->IsFullScreen());
        CHECK(frame->GetClientSize() == embedded_size);
        CHECK(frame->GetTitle() == "Printer");
        view.set_title("Printer");
        view.set_title("Second printer");
        CHECK(frame->GetTitle() == "Second printer");
        status->Hide();
        CHECK(video->IsShownOnScreen());
        wxString count;
        REQUIRE(video->RunScript("window.cameraSession", &count));
        CHECK(count == "playing");
        REQUIRE(video->RunScript("window.cameraFrames", &count));
        INFO(count.ToStdString());
        long first_frame = 0;
        REQUIRE(count.ToLong(&first_frame));
        long current_frame = first_frame;
        const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (current_frame == first_frame && std::chrono::steady_clock::now() < timeout) {
            wxMilliSleep(20);
            REQUIRE(video->RunScript("window.cameraFrames", &count));
            REQUIRE(count.ToLong(&current_frame));
        }
        CHECK(current_frame > first_frame);
        if (theatre)
            REQUIRE(frame->Close());
        else
            view.toggle_pop_out("Printer");
        CHECK(player->GetParent() == status);
        CHECK_FALSE(video->IsShownOnScreen());
        CHECK(view.theatre() == theatre);
        status->Show();
        if (theatre)
            CHECK(player->GetRect().GetBottom() < status->GetClientSize().y - status->FromDIP(48));
        view.toggle_theatre();
    }
    CHECK(detached == std::vector<bool>{true, false, true, false});
    view.set_title("Embedded");
    view.toggle_pop_out("Printer");
    view.toggle_theatre();
    CHECK_FALSE(view.detached());
    CHECK_FALSE(view.theatre());
    // Closing the application also restores ownership before the playback controls are destroyed.
    view.toggle_pop_out("Printer");
}

TEST_CASE("Web dashboard camera controls follow the live element across layout changes", "[CameraView]")
{
    prepare_camera_test();
    wxInitializer init;
    REQUIRE(init.IsOk());
    wxFrame frame(nullptr, wxID_ANY, "Dashboard");
    auto* browser = wxWebView::New(&frame, wxID_ANY);
    REQUIRE(browser);
    frame.SetClientSize(800, 600);
    frame.Show();
    wxFile file(wxString::FromUTF8(PROFILES_DIR) + "/../web/orca/camera_view.js");
    wxString script;
    REQUIRE(file.ReadAll(&script));
    REQUIRE(browser->AddUserScript("window.ORCA_UI_STRINGS = {play:'Play', pause:'Pause', pop_out:'Pop out', dock:'Dock camera', theatre:'Theatre mode', exit_theatre:'Exit theatre mode', camera_pop_out:'<svg></svg>', camera_dock:'<svg></svg>', camera_theatre:'<svg></svg>', camera_exit_theatre:'<svg></svg>'};"));
    REQUIRE(browser->AddUserScript(script));
    browser->SetPage(R"(<html><body style="margin:0"><div class="pc-layout" style="display:flex">
        <div id="settings">Printer settings</div><div id="column" style="width:50%"></div></div>
        <script>
        window.child = {document:document.implementation.createHTMLDocument(),setInterval(fn) { window.paint = fn; return 1 },clearInterval() { window.paint = null },close() { window.closedCamera = true }};
        window.open = () => child;
        window.rect = node => node.getBoundingClientRect();
        window.buttons = () => document.querySelectorAll('.orca-camera-controls button');
        </script></body></html>)", "");
    const auto eval = [&](const wxString& js) {
        wxString result;
        REQUIRE(browser->RunScript(js, &result));
        return result;
    };
    wait_for_page(*browser, "!!window.buttons && !!window.orcaCameraView");
    CHECK(eval("buttons().length") == "0");
    eval("settings.innerHTML = '<section hidden><video class=webcam></video></section><video id=recording></video>'");
    CHECK(eval("buttons().length") == "0");
    eval("settings.firstChild.hidden = false");
    REQUIRE(eval("settings.contains(buttons()[0])") == "true");
    eval("column.innerHTML = '<section class=fdm-card><header class=fdm-card-header-right>"
         "<button id=expand aria-controls=player aria-expanded=true></button></header>"
         "<div id=player class=video-container><video></video></div></section>'");
    eval("expand.onclick = () => { player.hidden = !player.hidden; expand.setAttribute('aria-expanded', String(!player.hidden)); }");
    REQUIRE(eval("buttons().length") == "2");
    CHECK(eval("buttons()[0].title") == "Pop out");
    CHECK(eval("buttons()[0].textContent") == "");
    CHECK(eval("buttons()[0].parentElement.parentElement.tagName") == "HEADER");
    eval("settings.textContent = 'Printer settings'");
    eval("window.sessionPlayer = player.firstChild; buttons()[1].click()");
    CHECK(eval("buttons()[1].getAttribute('aria-pressed')") == "true");
    CHECK(eval("rect(player).width === innerWidth && rect(player).bottom <= innerHeight - 48") == "true");
    eval("window.stage = player; buttons()[0].click(); orcaCameraView.attach(child)");
    CHECK(eval("player.hidden && expand.getAttribute('aria-expanded') === 'false'") == "true");
    CHECK(eval("stage.ownerDocument === document && sessionPlayer === stage.firstChild && stage.dataset.orcaCameraStage === 'collapsed'") == "true");
    eval("player.innerHTML='<canvas width=12 height=8></canvas>'");
    CHECK(eval("child.document.querySelector('canvas').width") == "12");
    eval("player.innerHTML='<img class=video-img>'; window.mjpeg=player.firstChild");
    CHECK(eval("child.document.querySelector('img') === mjpeg") == "true");
    CHECK(eval("!window.paint") == "true");
    eval("mjpeg.remove(); player.replaceChildren(sessionPlayer)");
    CHECK(eval("buttons()[0].getAttribute('aria-label')") == "Dock camera");
    CHECK(eval("buttons()[1].hidden && rect(settings).width > 0") == "true");
    eval("buttons()[0].click()");
    CHECK(eval("!player.hidden && expand.getAttribute('aria-expanded') === 'true'") == "true");
    CHECK(eval("closedCamera && player.firstChild === sessionPlayer && player.dataset.orcaCameraStage === 'theatre'") == "true");
    eval("buttons()[1].click()");
    CHECK(eval("rect(player).width < innerWidth") == "true");
    // WebKit may pause the original video when the dashboard collapses its card.
    eval("window.resumeCount = 0; window.pausedByBrowser = false;"
         "Object.defineProperty(sessionPlayer, 'paused', {get: () => pausedByBrowser});"
         "sessionPlayer.srcObject = new MediaStream();"
         "sessionPlayer.play = () => { ++resumeCount; return Promise.resolve(); };"
         "buttons()[0].click(); pausedByBrowser = true; buttons()[0].click()");
    CHECK(eval("resumeCount") == "1");
    eval("buttons()[0].click(); buttons()[0].click()");
    CHECK(eval("resumeCount") == "1");
    // The preview has its own video element even when both share a MediaStream.
    eval("sessionPlayer.controls = true; pausedByBrowser = false; buttons()[0].click();"
         "window.preview = child.document.querySelector('video'); window.previewPaused = false;"
         "Object.defineProperty(preview, 'paused', {get: () => previewPaused});"
         "preview.pause = () => { previewPaused = true };"
         "preview.play = () => { previewPaused = false; return Promise.resolve() };"
         "window.togglePreview = child.document.querySelector('button'); togglePreview.click()");
    CHECK(eval("previewPaused && !window.paint && togglePreview.textContent === 'Play'") == "true");
    eval("togglePreview.click()");
    CHECK(eval("!previewPaused && togglePreview.textContent === 'Pause'") == "true");
    eval("togglePreview.click(); pausedByBrowser = true; buttons()[0].click()");
    CHECK(eval("resumeCount") == "1");
    eval("buttons()[0].click(); window.preview = child.document.querySelector('video')");
    CHECK(eval("preview.paused") == "true");
    eval("preview.play = () => Promise.resolve(); child.document.querySelector('button').click(); buttons()[0].click()");
    CHECK(eval("resumeCount") == "2");
    eval("window.controlClicks = 0; player.insertAdjacentHTML('beforeend', '<button class=video-control-btn></button>');"
         "player.lastChild.onclick = () => ++controlClicks; buttons()[0].click(); child.document.querySelector('button').click()");
    CHECK(eval("controlClicks") == "1");
    eval("buttons()[0].click()");
    // OctoPrint Classic Webcam mounts both inactive video players ahead of the live image.
    eval(R"JS(column.innerHTML = `<div id="webcam_plugins_container"><div id="classicwebcam_container">
        <div id="webcam_video_container" hidden><video id="webcam_webrtc" hidden></video><video id="webcam_hls"></video></div>
        <div id="webcam_img_container"><img id="webcam_image"></div></div></div>`)JS");
    REQUIRE(eval("buttons()[0].getClientRects().length > 0") == "true");
    eval("window.imageFeed = webcam_image; buttons()[1].click(); window.classic = classicwebcam_container");
    CHECK(eval("rect(classic).width === innerWidth && rect(classic).bottom <= innerHeight - 48") == "true");
    eval("buttons()[0].click()");
    CHECK(eval("child.document.querySelector('img') === imageFeed") == "true");
    eval("webcam_video_container.hidden = false; webcam_img_container.hidden = true; webcam_hls.controls = true");
    CHECK(eval("imageFeed.parentElement === webcam_img_container && !child.document.querySelector('button').hidden") == "true");
    eval("webcam_hls.hidden = true; webcam_webrtc.hidden = false");
    CHECK(eval("child.document.querySelector('button').hidden") == "true");
    eval("webcam_video_container.hidden = true; webcam_img_container.hidden = false");
    eval("buttons()[0].click(); buttons()[1].click()");
    CHECK(eval("imageFeed.parentElement === webcam_img_container") == "true");

    for (bool fluidd : {false, true}) {
        CAPTURE(fluidd);
        eval(fluidd ? R"JS(column.innerHTML = `<div class="v-card">
            <div id="heading" class="collapsable-card-title"><div class="row"><div>Camera</div>
            <div><div><button id="toggle"><i class="v-icon"></i></button></div></div></div></div>
            <div id="card-content"><div class="camera-container"><canvas id="frames" width="64" height="36"></canvas></div></div></div>`;
            toggle.onclick = () => document.getElementById('card-content').remove())JS"
                    : R"JS(column.innerHTML = `<div class="v-card panel webcam-panel">
            <header><div class="v-toolbar__content" id="heading"><button class="btn-collapsible" id="toggle"></button></div></header>
            <div id="panelBody"><div class="v-card__text"><canvas id="frames" width="64" height="36"></canvas></div></div></div>`;
            toggle.onclick = () => { panelBody.hidden = column.firstChild.classList.toggle('expanded'); })JS");
        REQUIRE(eval("heading.contains(buttons()[0]) && buttons()[0].offsetWidth > 0") == "true");
        eval("window.original = document.getElementById('frames'); window.closedCamera = false; buttons()[1].click()");
        CHECK(eval("rect(original).width === innerWidth && rect(original).bottom <= innerHeight - 48") == "true");
        eval("buttons()[0].click(); original.getContext('2d').fillRect(0,0,1,1); paint()");
        CHECK(eval("child.document.querySelector('canvas').getContext('2d').getImageData(0,0,1,1).data[3] === 255") == "true");
        CHECK(eval("original.isConnected && rect(settings).width > 0 && column.firstChild.offsetHeight === heading.offsetHeight") == "true");
        eval("toggle.click()");
        CHECK(eval("closedCamera && buttons()[0].title === 'Pop out' && original.isConnected && original.offsetHeight > 0") == "true");
        eval("buttons()[0].click()");
        eval("orcaCameraView.dock()");
        CHECK(eval("original.offsetHeight > 0 && buttons()[1].title === 'Exit theatre mode'") == "true");
        eval("buttons()[1].click(); toggle.click()");
        CHECK(eval("original.offsetHeight === 0") == "true");
    }
    // A single-page dashboard can replace the entire card when its breakpoint changes.
    eval("column.innerHTML = '<article><img src=\"/feed.mjpg\" id=feed></article>'");
    REQUIRE(eval("buttons().length") == "2");
    eval("buttons()[0].click(); orcaCameraView.attach(child); column.innerHTML=''");
    CHECK(eval("buttons().length") == "0");
    eval("document.body.innerHTML = '<video id=bare></video><section>Recordings</section>'");
    CHECK(eval("buttons().length") == "0");
    eval("document.querySelector('section').remove()");
    REQUIRE(eval("buttons().length") == "2");
    eval("buttons()[1].click()");
    CHECK(eval("bare.dataset.orcaCameraStage") == "theatre");
    eval("bare.remove()");
    CHECK(eval("buttons().length") == "0");

    // ElegooLink normally reloads its document when crossing its mobile breakpoint.
    // Its offline camera card must keep the same player when the pop-out is narrower.
    const auto page = wxFileName(wxString::FromUTF8(PROFILES_DIR) + "/../web/elegoolink/lan_service_web/index.html");
    browser->LoadURL(wxFileSystem::FileNameToURL(page) + "?ip=127.0.0.1&lang=en_US");
    const auto wait_for = [&](const wxString& js) { wait_for_page(*browser, js); };
    wait_for("!!document.querySelector('.fdm-card-header-right .orca-camera-controls')");
    eval("window.originalStage = document.querySelector('.video-container'); document.querySelector('[title=\"Theatre mode\"]').click()");
    frame.SetClientSize(640, 360);
    wait_for("innerWidth === 640");
    CHECK(eval("document.querySelector('.video-container') === originalStage") == "true");
    wait_for("originalStage.getBoundingClientRect().bottom <= innerHeight - 40");
    eval("window.child = {document:document.implementation.createHTMLDocument(), setInterval() {}, clearInterval() {},"
         "close() { window.cameraClosed = true }}; window.open = () => child;"
         "window.header = originalStage.closest('.fdm-card').querySelector('.fdm-card-header');"
         "window.chevron = header.querySelector('.toggle-icon'); window.expanded = () => chevron.classList.contains('rotated');"
         "window.pop = header.querySelector('.orca-camera-controls button');"
         "window.content = originalStage.closest('.fdm-card-content');"
         "window.other = [...document.querySelectorAll('.fdm-card .toggle-icon')].find(el => el !== chevron);"
         "window.otherState = other.className");
    REQUIRE(eval("expanded()") == "true");
    eval("pop.click()");
    wait_for("!expanded() && content.offsetHeight === 0");
    eval("other.click()");
    wait_for("other.className !== otherState && pop.title === 'Dock camera'");
    eval("chevron.click()");
    wait_for("expanded() && cameraClosed && pop.title === 'Pop out' && content.offsetHeight > 0");
    CHECK(eval("originalStage.dataset.orcaCameraStage === 'theatre'") == "true");
    eval("pop.click()");
    wait_for("!expanded()");
    eval("orcaCameraView.dock()");
    wait_for("expanded() && pop.title === 'Pop out'");
    eval("pop.click(); pop.click()");
    wait_for("expanded() && pop.title === 'Pop out'");
    eval("chevron.click()");
    wait_for("!expanded()");
    eval("pop.click(); pop.click()");
    CHECK(eval("!expanded() && pop.title === 'Pop out'") == "true");
    eval("window.cameraClosed = false; pop.click(); chevron.click()");
    wait_for("expanded() && cameraClosed && pop.title === 'Pop out'");
}
