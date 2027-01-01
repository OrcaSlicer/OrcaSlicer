#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <memory>
#include <string>
#include <typeinfo>

#include <wx/string.h>
#include <wx/uri.h>

#include "slic3r/GUI/Printer/BambuCameraBackend.hpp"
#include "slic3r/GUI/Printer/ICameraPlaybackBackend.hpp"
#include "slic3r/Utils/BBLCameraBackend.hpp"

using namespace Slic3r::GUI;
using Slic3r::BBL_CAMERA_BACKEND_ID;

namespace {

class MarkerBackend final : public ICameraPlaybackBackend
{
public:
    explicit MarkerBackend(int label) : m_label(label) {}

    int run(const wxURI&, const CameraPlaybackSink&) override { return 0; }

    int label() const { return m_label; }

private:
    int m_label;
};

CameraPlaybackBackendFactory marker_factory(int label)
{
    return [label]() -> std::unique_ptr<ICameraPlaybackBackend> {
        return std::make_unique<MarkerBackend>(label);
    };
}

CameraPlaybackBackendMatcher scheme_matcher(const std::string& scheme)
{
    return [scheme](const wxURI& url) {
        return url.HasScheme() && url.GetScheme().CmpNoCase(wxString::FromUTF8(scheme)) == 0;
    };
}

wxURI make_uri(const std::string& text)
{
    return wxURI(wxString::FromUTF8(text));
}

bool same_dynamic_type(const std::unique_ptr<ICameraPlaybackBackend>& left,
                       const std::unique_ptr<ICameraPlaybackBackend>& right)
{
    if (!left || !right)
        return false;
    const ICameraPlaybackBackend& left_ref  = *left;
    const ICameraPlaybackBackend& right_ref = *right;
    return typeid(left_ref) == typeid(right_ref);
}

int selected_marker(const CameraPlaybackRegistry& registry, const wxURI& url, const std::string& id = {})
{
    const std::unique_ptr<ICameraPlaybackBackend> backend = registry.make(url, id);
    if (!backend)
        return -1;
    const auto* marker = dynamic_cast<const MarkerBackend*>(backend.get());
    return marker ? marker->label() : -1;
}

bool selects_ffmpeg(const CameraPlaybackRegistry& registry, const wxURI& url, const std::string& id = {})
{
    const std::unique_ptr<ICameraPlaybackBackend> backend = registry.make(url, id);
    const std::unique_ptr<ICameraPlaybackBackend> expected = make_ffmpeg_playback_backend();
    return same_dynamic_type(backend, expected);
}

bool selects_bambu(const CameraPlaybackRegistry& registry, const wxURI& url, const std::string& id = {})
{
    const std::unique_ptr<ICameraPlaybackBackend> backend = registry.make(url, id);
    const std::unique_ptr<ICameraPlaybackBackend> expected = make_bambu_tunnel_playback_backend();
    return same_dynamic_type(backend, expected);
}

} // namespace

TEST_CASE("An explicit backend id overrides a competing URL matcher", "[CameraPlaybackBackend]")
{
    CameraPlaybackRegistry registry;
    const wxURI url = make_uri("http://192.0.2.10/camera");
    registry.add("url-match", marker_factory(1), scheme_matcher("http"));
    registry.add("explicit", marker_factory(2), scheme_matcher("http"));

    CHECK(selected_marker(registry, url, "explicit") == 2);
    CHECK(selected_marker(registry, url) == 1);
}

TEST_CASE("An unknown explicit backend id falls through to the URL matcher", "[CameraPlaybackBackend]")
{
    CameraPlaybackRegistry registry;
    const wxURI url = make_uri("http://192.0.2.10/camera");
    registry.add("known", marker_factory(1), scheme_matcher("http"));

    CHECK(selected_marker(registry, url, "missing") == 1);
}

TEST_CASE("An empty backend id selects the first accepting URL matcher", "[CameraPlaybackBackend]")
{
    CameraPlaybackRegistry registry;
    const wxURI http_url = make_uri("http://192.0.2.10/camera");
    const wxURI https_url = make_uri("https://192.0.2.10/camera");
    registry.add("first", marker_factory(1), scheme_matcher("http"));
    registry.add("second", marker_factory(2), scheme_matcher("http"));
    registry.add("third", marker_factory(3), scheme_matcher("https"));

    CHECK(selected_marker(registry, http_url) == 1);
    CHECK(selected_marker(registry, https_url) == 3);
}

TEST_CASE("Re-registering a backend id replaces its factory without changing matcher priority", "[CameraPlaybackBackend]")
{
    CameraPlaybackRegistry registry;
    const wxURI url = make_uri("http://192.0.2.10/camera");
    registry.add("first", marker_factory(1), scheme_matcher("http"));
    registry.add("second", marker_factory(2), scheme_matcher("http"));
    registry.add("first", marker_factory(3), scheme_matcher("http"));

    CHECK(selected_marker(registry, url) == 3);
    CHECK(selected_marker(registry, url, "first") == 3);
    CHECK(selected_marker(registry, url, "second") == 2);
}

TEST_CASE("Empty ids and null factories are ignored by the camera playback registry", "[CameraPlaybackBackend]")
{
    CameraPlaybackRegistry registry;
    const wxURI url = make_uri("http://192.0.2.10/camera");

    registry.add("", marker_factory(1), scheme_matcher("http"));
    CHECK(selects_ffmpeg(registry, url));
    CHECK(selects_ffmpeg(registry, url, ""));

    registry.add("no-factory", nullptr, scheme_matcher("http"));
    CHECK(selects_ffmpeg(registry, url));
    CHECK(selects_ffmpeg(registry, url, "no-factory"));

    registry.add("no-matcher", marker_factory(2));
    CHECK(selected_marker(registry, url, "no-matcher") == 2);
    CHECK(selects_ffmpeg(registry, url));
}

TEST_CASE("Unmatched and unknown URL schemes resolve to the FFmpeg playback backend", "[CameraPlaybackBackend]")
{
    CameraPlaybackRegistry registry;
    register_bambu_camera_playback_backend(registry);

    const std::string url_text = GENERATE(as<std::string>{}, "http://192.0.2.10/camera", "https://192.0.2.10/camera",
                                          "rtsp://192.0.2.10:8554/live", "rtsps://192.0.2.10:322/live",
                                          "ftp://192.0.2.10/camera", "made-up://192.0.2.10/camera");
    CAPTURE(url_text);
    CHECK(selects_ffmpeg(registry, make_uri(url_text)));
}

TEST_CASE("Registering the Bambu backend selects it for Bambu URLs and the explicit id", "[CameraPlaybackBackend]")
{
    CameraPlaybackRegistry registry;
    register_bambu_camera_playback_backend(registry);
    CHECK(std::string(BBL_CAMERA_BACKEND_ID) == "bambu.tunnel");

    const std::string bambu_url = GENERATE(as<std::string>{}, "bambu:///local/192.0.2.10?x=1",
                                            "BaMbU:///local/192.0.2.10?x=1");
    CAPTURE(bambu_url);
    CHECK(selects_bambu(registry, make_uri(bambu_url)));

    CHECK(selects_bambu(registry, make_uri("http://192.0.2.10/camera"), "bambu.tunnel"));
    CHECK(selects_bambu(registry, make_uri("rtsp://192.0.2.10:8554/live"), BBL_CAMERA_BACKEND_ID));
    CHECK(selects_ffmpeg(registry, make_uri("http://192.0.2.10/camera")));
}

TEST_CASE("A camera playback factory can register another backend while it runs", "[CameraPlaybackBackend]")
{
    CameraPlaybackRegistry registry;
    const wxURI https_url = make_uri("https://192.0.2.10/camera");
    const wxURI http_url = make_uri("http://192.0.2.10/camera");

    registry.add("outer",
                 [&registry]() -> std::unique_ptr<ICameraPlaybackBackend> {
                     registry.add("inner", marker_factory(9), scheme_matcher("http"));
                     return std::make_unique<MarkerBackend>(5);
                 },
                 scheme_matcher("https"));

    CHECK(selected_marker(registry, https_url, "outer") == 5);
    CHECK(selected_marker(registry, http_url) == 9);
    CHECK(selected_marker(registry, https_url) == 5);
}
