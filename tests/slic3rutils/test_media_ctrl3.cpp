#include <catch2/catch_test_macros.hpp>

#include <slic3r/GUI/MediaPlayCtrl.h>
#include <slic3r/GUI/Printer/CameraPlaybackPolicy.hpp>
#include <slic3r/GUI/wxMediaCtrl3.h>
#include <slic3r/Utils/IPrinterAgent.hpp>

#include <wx/gdicmn.h>
#include <wx/image.h>
#include <wx/string.h>

using Slic3r::CameraOrientation;
using Slic3r::CameraStreamMode;

namespace {

// A 3x2 picture whose top-left pixel is red and the rest black, with a column of padding on the right as the decoder adds
wxImage padded_frame()
{
    wxImage frame(4, 2, true);
    frame.SetRGB(0, 0, 255, 0, 0);
    frame.SetRGB(3, 0, 0, 255, 0);
    return frame;
}

bool is_red(const wxImage& image, int x, int y) { return image.GetRed(x, y) == 255 && image.GetGreen(x, y) == 0; }

} // namespace

TEST_CASE("A camera frame is turned clockwise, then mirrored, without the decoder's padding", "[MediaCtrl3]")
{
    const wxSize size(3, 2);
    CameraOrientation orientation;

    orientation.rotation = 90;
    wxImage image = orient_camera_frame(padded_frame(), size, orientation);
    REQUIRE(image.GetSize() == wxSize(2, 3));
    CHECK(is_red(image, 1, 0));

    orientation.flip_horizontal = true;
    image = orient_camera_frame(padded_frame(), size, orientation);
    CHECK(is_red(image, 0, 0));

    orientation = {};
    orientation.flip_vertical = true;
    image = orient_camera_frame(padded_frame(), size, orientation);
    REQUIRE(image.GetSize() == size);
    CHECK(is_red(image, 0, 1));

    orientation = {};
    orientation.rotation = 270;
    image = orient_camera_frame(padded_frame(), size, orientation);
    CHECK(is_red(image, 0, 2));

    orientation.rotation = 180;
    image = orient_camera_frame(padded_frame(), size, orientation);
    CHECK(is_red(image, 2, 1));
}

TEST_CASE("An agent's RTSP camera stops as the URL stream it is, not as a Bambu Lab tunnel", "[MediaPlayCtrl][Camera]")
{
    // Stopping by the Bambu Lab path cleared the URL of the next RTSP camera, and threw on rtsp://host:8554 (no path)
    using Slic3r::GUI::plays_agent_camera_url;
    CHECK(plays_agent_camera_url(CameraStreamMode::rtsp));
    CHECK(plays_agent_camera_url(CameraStreamMode::http));
    CHECK(plays_agent_camera_url(CameraStreamMode::https));
    CHECK(plays_agent_camera_url(CameraStreamMode::http_snapshot));
    CHECK_FALSE(plays_agent_camera_url(CameraStreamMode::webrtc));
    CHECK_FALSE(plays_agent_camera_url(CameraStreamMode::none));
}

TEST_CASE("A stream without a URL path has no name", "[MediaCtrl3][Camera][Regression]")
{
    using Slic3r::GUI::camera_stream_path_name;
    CHECK(camera_stream_path_name(wxString()).empty());
    // An empty URI path used to be substr'd past its beginning and threw.
    CHECK_NOTHROW(camera_stream_path_name(wxString("rtsp://host:8554")));
    CHECK(camera_stream_path_name(wxString("rtsp://host:8554")).empty());
}

TEST_CASE("A stream is named after the first segment of its URL path", "[MediaCtrl3][Camera]")
{
    using Slic3r::GUI::camera_stream_path_name;
    CHECK(camera_stream_path_name(wxString("bambu:///local/192.0.2.10.?port=6000&user=bblp&passwd=secret")) == "local");
    CHECK(camera_stream_path_name(wxString("bambu:///rtsp___bblp:secret@192.0.2.10/streaming/live/1?proto=rtsp")) == "rtsp");
    CHECK(camera_stream_path_name(wxString("bambu:///rtsps___bblp:secret@192.0.2.10/streaming/live/1?proto=rtsps")) == "rtsps");
    CHECK(camera_stream_path_name(wxString("rtsp://host/live/stream")) == "live");
    CHECK(camera_stream_path_name(wxString("bambu:///camera/my_video.mp4")) == "camera");
}

TEST_CASE("A stream replaced by the next camera's Load() ends without resetting the size or reporting a stop", "[MediaCtrl3][Camera]")
{
    MediaStreamGeneration generations;
    const int camera_a = generations.next(); // Load(camera A)
    generations.next();                      // Stop() of the camera switch
    generations.next();                      // Load(camera B), which camera A's play thread sees only once it exits

    int    last_error = 0;
    wxSize frame_size(640, 360);
    wxSize video_size(1280, 720);
    CHECK_FALSE(finish_stream(generations, camera_a, 1, last_error, frame_size, video_size));
    CHECK(last_error == 0);
    CHECK(frame_size == wxSize(640, 360));
    CHECK(video_size == wxSize(1280, 720));

    // The stream still current failing to open resets them and reports the stop
    CHECK(finish_stream(generations, generations.current(), 2, last_error, frame_size, video_size));
    CHECK(last_error == 2);
    CHECK(frame_size == wxDefaultSize);
    CHECK(video_size == wxDefaultSize);
}

TEST_CASE("The stopped event of a camera switch's Stop() is stale once the next camera loads", "[MediaCtrl3][MediaPlayCtrl][Camera]")
{
    MediaStreamGeneration generations;
    generations.next();                          // Load(camera A)
    const int stop_event = generations.next();   // Stop(): its stopped event waits in the UI queue
    CHECK(generations.is_current(stop_event));   // a plain Stop() is still reported

    generations.next();                          // Load(camera B) before the UI handles the stopped event
    CHECK_FALSE(generations.is_current(stop_event));

    // Camera B's own events: its first frame sized, or its open failing
    const int camera_b = generations.current();
    CHECK(generations.is_current(camera_b));
}

TEST_CASE("The minimum stream width is checked on the size the camera sends, before a quarter turn", "[MediaCtrl3][Camera]")
{
    CameraOrientation orientation;

    // GetVideoSize() reports a quarter-turned 320x240 stream as 240x320
    orientation.rotation = 0;
    CHECK(unrotated_video_size({320, 240}, orientation) == wxSize(320, 240));
    orientation.rotation = 90;
    CHECK(unrotated_video_size({240, 320}, orientation) == wxSize(320, 240));
    orientation.rotation = 180;
    CHECK(unrotated_video_size({320, 240}, orientation) == wxSize(320, 240));
    orientation.rotation = 270;
    CHECK(unrotated_video_size({240, 320}, orientation) == wxSize(320, 240));

    // A stream too small stays too small whichever way it is turned
    orientation.rotation = 90;
    CHECK(unrotated_video_size({240, 319}, orientation).GetWidth() < 320);
    orientation.rotation = 0;
    CHECK(unrotated_video_size({319, 240}, orientation).GetWidth() < 320);

    // No size yet stays no size
    orientation.rotation = 90;
    CHECK(unrotated_video_size(wxDefaultSize, orientation) == wxDefaultSize);
    orientation.flip_horizontal = true;
    orientation.rotation        = 270;
    CHECK(unrotated_video_size(wxDefaultSize, orientation) == wxDefaultSize);
}
