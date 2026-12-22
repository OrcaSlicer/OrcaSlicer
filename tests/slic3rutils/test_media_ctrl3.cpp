#include <catch2/catch_test_macros.hpp>

#include <slic3r/GUI/MediaPlayCtrl.h>
#include <slic3r/GUI/wxMediaCtrl3.h>
#include <slic3r/Utils/IPrinterAgent.hpp>

#include <wx/gdicmn.h>
#include <wx/image.h>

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
