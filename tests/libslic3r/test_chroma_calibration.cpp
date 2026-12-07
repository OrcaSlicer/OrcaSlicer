#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "catch2/matchers/catch_matchers.hpp"
#include "libslic3r/ChromaCalibration.hpp"
#include "libslic3r/ChromaStack.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/Point.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

constexpr int PHOTO_W = 640;
constexpr int PHOTO_H = 480;

// A wedge seen at an angle: the thin end at the top, narrower than the thick end at the bottom, and
// turned a little, which is a phone held over a print and not quite square to it.
const std::array<Vec2d, 4> CORNERS{ Vec2d(250., 50.), Vec2d(390., 64.), Vec2d(430., 440.), Vec2d(196., 420.) };

double srgb_to_linear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }
double linear_to_srgb(double c)
{
    c = std::clamp(c, 0., 1.);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1. / 2.4) - 0.055;
}

ChromaCalibrationSetup make_setup(const ColorRGB &base, const ColorRGB &preset)
{
    ChromaCalibrationSetup setup;
    setup.wedge.steps           = 16;
    setup.wedge.layer_height_mm = 0.08f;
    setup.wedge.base_layers     = 6;
    setup.base.color            = base;
    setup.filament.color        = preset;
    setup.filament.td_mm        = 4.f;
    return setup;
}

// The colours the model says each step of the wedge shows, for the filament as it really is.
std::vector<ColorRGB> true_steps(const ChromaCalibrationSetup &setup, const ColorRGB &color, float td_mm)
{
    ChromaFilament truth = setup.filament;
    truth.color          = color;
    truth.td_mm          = td_mm;
    ChromaStack stack;
    stack.layer_height_mm = setup.wedge.layer_height_mm;
    stack.base_layers     = setup.wedge.base_layers;
    stack.bands.push_back(ChromaBand{ setup.base, 0 });
    stack.bands.push_back(ChromaBand{ truth, setup.wedge.steps });
    const std::vector<ColorRGB> palette = chroma_palette(stack);
    std::vector<ColorRGB>       out;
    for (int i = 1; i <= setup.wedge.steps; ++i)
        out.push_back(palette[size_t(setup.wedge.base_layers + i)]);
    return out;
}

struct Camera
{
    std::array<double, 3> gain{ 1., 1., 1. }; // per channel, linear light
    double                noise_codes = 0.;   // standard deviation, in 8-bit sRGB codes
    double                glints      = 0.;   // fraction of wedge pixels blown out to white
    bool                  white_sheet = false;
    Vec2d                 white_center{ 90., 240. };
    double                white_radius = 40.;
};

// A photograph of the wedge: the model's colours warped into the photo by the homography the corners
// define, over a grey table, through a camera with a colour cast, sensor noise and specular glints.
std::vector<uint8_t> photograph(const ChromaCalibrationSetup &setup, const std::vector<ColorRGB> &steps,
                                const Camera &camera, uint32_t seed)
{
    ChromaHomography to_photo, to_wedge;
    REQUIRE(chroma_homography_unit_square(CORNERS, to_photo));
    REQUIRE(chroma_homography_invert(to_photo, to_wedge));

    std::mt19937                     rng(seed);
    // A unit normal scaled by hand: normal_distribution requires a positive deviation, and a camera
    // without noise has none.
    std::normal_distribution<double> noise(0., 1.);
    std::uniform_real_distribution<double> uniform(0., 1.);

    const ColorRGB       white = setup.white_color;
    std::vector<uint8_t> rgb(size_t(PHOTO_W) * size_t(PHOTO_H) * 3);
    for (int y = 0; y < PHOTO_H; ++y)
        for (int x = 0; x < PHOTO_W; ++x) {
            const Vec2d p(double(x) + 0.5, double(y) + 0.5);
            const Vec2d q = chroma_homography_apply(to_wedge, p);
            std::array<double, 3> lin{ 0.12, 0.12, 0.12 };
            bool                  glint = false;
            if (q.x() >= 0. && q.x() <= 1. && q.y() >= 0. && q.y() <= 1.) {
                const int      step = std::min(int(steps.size()) - 1, int(q.y() * double(steps.size())));
                const ColorRGB c    = steps[size_t(step)];
                lin                 = { srgb_to_linear(c.r()), srgb_to_linear(c.g()), srgb_to_linear(c.b()) };
                glint               = uniform(rng) < camera.glints;
            } else if (camera.white_sheet && (p - camera.white_center).norm() <= camera.white_radius + 4.) {
                lin = { srgb_to_linear(white.r()), srgb_to_linear(white.g()), srgb_to_linear(white.b()) };
            }
            for (size_t c = 0; c < 3; ++c) {
                const double code = glint ? 255. : 255. * linear_to_srgb(lin[c] * camera.gain[c]) + camera.noise_codes * noise(rng);
                rgb[(size_t(y) * size_t(PHOTO_W) + size_t(x)) * 3 + c] = uint8_t(std::clamp(std::lround(code), 0L, 255L));
            }
        }
    return rgb;
}

ChromaWedgeMarks marks_for(const std::array<Vec2d, 4> &corners, const Camera &camera)
{
    ChromaWedgeMarks marks;
    marks.corners = corners;
    if (camera.white_sheet) {
        marks.has_white       = true;
        marks.white_center    = camera.white_center;
        marks.white_radius_px = camera.white_radius;
    }
    return marks;
}

void require_color_near(const ColorRGB &a, const ColorRGB &b, float tolerance)
{
    REQUIRE_THAT(a.r(), WithinAbs(b.r(), tolerance));
    REQUIRE_THAT(a.g(), WithinAbs(b.g(), tolerance));
    REQUIRE_THAT(a.b(), WithinAbs(b.b(), tolerance));
}

} // namespace

TEST_CASE("A homography maps the unit square onto its quad and back", "[ChromaCalibration]")
{
    ChromaHomography h, inv;
    REQUIRE(chroma_homography_unit_square(CORNERS, h));
    REQUIRE(chroma_homography_invert(h, inv));

    const std::array<Vec2d, 4> unit{ Vec2d(0., 0.), Vec2d(1., 0.), Vec2d(1., 1.), Vec2d(0., 1.) };
    for (size_t i = 0; i < 4; ++i) {
        const Vec2d p = chroma_homography_apply(h, unit[i]);
        REQUIRE_THAT(p.x(), WithinAbs(CORNERS[i].x(), 1e-9));
        REQUIRE_THAT(p.y(), WithinAbs(CORNERS[i].y(), 1e-9));
        const Vec2d back = chroma_homography_apply(inv, p);
        REQUIRE_THAT(back.x(), WithinAbs(unit[i].x(), 1e-9));
        REQUIRE_THAT(back.y(), WithinAbs(unit[i].y(), 1e-9));
    }

    // Three corners on one line have no projective map onto them.
    ChromaHomography untouched;
    REQUIRE_FALSE(chroma_homography_unit_square({ Vec2d(0., 0.), Vec2d(1., 1.), Vec2d(2., 2.), Vec2d(0., 3.) }, untouched));
}

TEST_CASE("The fit reproduces a filament from the model's own step colours", "[ChromaCalibration]")
{
    // No photo and no camera: the measured colours are exactly what the model predicts, so the fit has
    // to land on the filament they were made from and explain every step to a fraction of a dE.
    const float                  td    = GENERATE(1.2f, 3.f, 7.f);
    const ColorRGB               color(0.8f, 0.25f, 0.2f);
    const ChromaCalibrationSetup setup = make_setup(ColorRGB(0.92f, 0.92f, 0.9f), ColorRGB(0.6f, 0.4f, 0.4f));

    const ChromaCalibration fit = chroma_fit_wedge(true_steps(setup, color, td), setup);
    REQUIRE(fit.ok());
    REQUIRE_THAT(fit.td_mm, WithinRel(td, 0.01f));
    require_color_near(fit.color, color, 0.01f);
    REQUIRE(fit.mean_delta_e < 0.5f);
    REQUIRE(fit.reference == ChromaCalibrationReference::Base);
    REQUIRE(fit.steps.size() == size_t(setup.wedge.steps));
    // A light base is a good reference, so the camera was found to have done nothing.
    for (const float g : fit.gain)
        REQUIRE_THAT(g, WithinAbs(1.f, 0.01f));
}

TEST_CASE("A photo of a wedge over a light base measures both the TD and the colour", "[ChromaCalibration]")
{
    const float                  td    = GENERATE(1.5f, 3.f, 6.f);
    const ColorRGB               color(0.75f, 0.2f, 0.15f);
    const ChromaCalibrationSetup setup = make_setup(ColorRGB(0.92f, 0.92f, 0.9f), ColorRGB(0.6f, 0.3f, 0.3f));

    // A warm cast, a stop of exposure gone, and the noise and glints of a phone camera.
    Camera camera;
    camera.gain        = { 0.55, 0.48, 0.38 };
    camera.noise_codes = 2.5;
    camera.glints      = 0.03;
    const std::vector<uint8_t> photo = photograph(setup, true_steps(setup, color, td), camera, 1234u);

    const ChromaCalibration fit = chroma_calibrate_from_photo(photo.data(), PHOTO_W, PHOTO_H, marks_for(CORNERS, camera), setup);
    REQUIRE(fit.ok());
    REQUIRE_FALSE(fit.reversed);
    REQUIRE_THAT(fit.td_mm, WithinRel(td, 0.08f));
    require_color_near(fit.color, color, 0.03f);
    REQUIRE(fit.reference == ChromaCalibrationReference::Base);
    REQUIRE(fit.mean_delta_e < 3.f);
    REQUIRE_THAT(fit.gain[0], WithinRel(0.55f, 0.08f));
    REQUIRE_THAT(fit.gain[2], WithinRel(0.38f, 0.08f));
}

TEST_CASE("Over a black base the TD is measured and the colour is the preset's", "[ChromaCalibration]")
{
    // A black base is black under any exposure, so nothing in the wedge says what the camera did to the
    // colour. The TD is the shape of the curve and still comes out; the colour has to be the preset's,
    // and the fit says that is where it came from.
    const float                  td     = 2.5f;
    const ColorRGB               color(0.9f, 0.88f, 0.8f);
    const ColorRGB               preset(0.95f, 0.95f, 0.95f);
    const ChromaCalibrationSetup setup  = make_setup(ColorRGB(0.06f, 0.06f, 0.06f), preset);

    Camera camera;
    camera.gain        = { 1.1, 1.0, 0.85 };
    camera.noise_codes = 2.;
    const std::vector<uint8_t> photo = photograph(setup, true_steps(setup, color, td), camera, 99u);

    const ChromaCalibration fit = chroma_calibrate_from_photo(photo.data(), PHOTO_W, PHOTO_H, marks_for(CORNERS, camera), setup);
    REQUIRE(fit.ok());
    REQUIRE_THAT(fit.td_mm, WithinRel(td, 0.1f));
    REQUIRE(fit.reference == ChromaCalibrationReference::Preset);
    require_color_near(fit.color, preset, 0.02f);
}

TEST_CASE("A white reference in the photo measures the colour over a black base", "[ChromaCalibration]")
{
    const float                  td    = 2.5f;
    const ColorRGB               color(0.9f, 0.7f, 0.3f);
    const ChromaCalibrationSetup setup = make_setup(ColorRGB(0.06f, 0.06f, 0.06f), ColorRGB(0.95f, 0.95f, 0.95f));

    Camera camera;
    camera.gain        = { 0.8, 0.75, 0.62 };
    camera.noise_codes = 2.;
    camera.white_sheet = true;
    const std::vector<uint8_t> photo = photograph(setup, true_steps(setup, color, td), camera, 7u);

    const ChromaCalibration fit = chroma_calibrate_from_photo(photo.data(), PHOTO_W, PHOTO_H, marks_for(CORNERS, camera), setup);
    REQUIRE(fit.ok());
    REQUIRE(fit.reference == ChromaCalibrationReference::White);
    REQUIRE_THAT(fit.td_mm, WithinRel(td, 0.1f));
    require_color_near(fit.color, color, 0.03f);
}

TEST_CASE("Corners marked from the thick end are read the right way round", "[ChromaCalibration]")
{
    const float                  td    = 3.f;
    const ColorRGB               color(0.2f, 0.35f, 0.8f);
    const ChromaCalibrationSetup setup = make_setup(ColorRGB(0.92f, 0.92f, 0.9f), ColorRGB(0.3f, 0.3f, 0.7f));

    Camera camera;
    camera.noise_codes = 2.;
    const std::vector<uint8_t> photo = photograph(setup, true_steps(setup, color, td), camera, 5u);

    // Starting at the thick end: the same outline, entered half way round.
    const std::array<Vec2d, 4> from_thick{ CORNERS[2], CORNERS[3], CORNERS[0], CORNERS[1] };
    const ChromaCalibration    fit = chroma_calibrate_from_photo(photo.data(), PHOTO_W, PHOTO_H, marks_for(from_thick, camera), setup);
    REQUIRE(fit.ok());
    REQUIRE(fit.reversed);
    REQUIRE_THAT(fit.td_mm, WithinRel(td, 0.08f));
    require_color_near(fit.color, color, 0.03f);
    // Step 1 first in the result whichever way the corners went: the thin end shows the base.
    REQUIRE(fit.steps.front().measured.r() > fit.steps.back().measured.r());
    REQUIRE(fit.steps.front().predicted.r() > fit.steps.back().predicted.r());
}

TEST_CASE("A filament that covers in one layer reports its TD as an upper bound", "[ChromaCalibration]")
{
    // At 0.08 mm a TD of 0.5 covers in half a layer, so every step is the filament's own colour and the
    // wedge can only say the TD is no more than one layer's worth.
    const ChromaCalibrationSetup setup = make_setup(ColorRGB(0.92f, 0.92f, 0.9f), ColorRGB(0.1f, 0.1f, 0.12f));
    const ChromaCalibration      fit   = chroma_fit_wedge(true_steps(setup, ColorRGB(0.1f, 0.1f, 0.12f), 0.5f), setup);
    REQUIRE(fit.ok());
    REQUIRE(fit.covered_step == 1);
    REQUIRE(fit.td_mm <= chroma_td_from_step(1, setup.wedge.layer_height_mm));
}

TEST_CASE("Degenerate inputs give an error rather than a fit", "[ChromaCalibration]")
{
    const ChromaCalibrationSetup setup = make_setup(ColorRGB(0.92f, 0.92f, 0.9f), ColorRGB(0.6f, 0.3f, 0.3f));
    Camera                       camera;
    const std::vector<uint8_t>   photo = photograph(setup, true_steps(setup, ColorRGB(0.75f, 0.2f, 0.15f), 3.f), camera, 3u);
    const auto calibrate = [&](const std::array<Vec2d, 4> &corners) {
        return chroma_calibrate_from_photo(photo.data(), PHOTO_W, PHOTO_H, marks_for(corners, camera), setup).error;
    };

    REQUIRE(chroma_calibrate_from_photo(nullptr, PHOTO_W, PHOTO_H, marks_for(CORNERS, camera), setup).error ==
            ChromaCalibrationError::NoPhoto);
    REQUIRE(chroma_calibrate_from_photo(photo.data(), 0, PHOTO_H, marks_for(CORNERS, camera), setup).error ==
            ChromaCalibrationError::NoPhoto);

    // All four corners on one spot, a bow tie, three corners on a line, and a corner off the photo.
    REQUIRE(calibrate({ CORNERS[0], CORNERS[0], CORNERS[0], CORNERS[0] }) == ChromaCalibrationError::BadCorners);
    REQUIRE(calibrate({ CORNERS[0], CORNERS[2], CORNERS[1], CORNERS[3] }) == ChromaCalibrationError::BadCorners);
    REQUIRE(calibrate({ Vec2d(100., 100.), Vec2d(200., 200.), Vec2d(300., 300.), Vec2d(100., 300.) }) ==
            ChromaCalibrationError::BadCorners);
    REQUIRE(calibrate({ CORNERS[0], CORNERS[1], Vec2d(700., 440.), CORNERS[3] }) == ChromaCalibrationError::BadCorners);

    ChromaCalibrationSetup two_steps = setup;
    two_steps.wedge.steps            = 2;
    REQUIRE(chroma_calibrate_from_photo(photo.data(), PHOTO_W, PHOTO_H, marks_for(CORNERS, camera), two_steps).error ==
            ChromaCalibrationError::TooFewSteps);
    REQUIRE(chroma_fit_wedge({ ColorRGB(0.5f, 0.5f, 0.5f), ColorRGB(0.4f, 0.4f, 0.4f) }, setup).error ==
            ChromaCalibrationError::TooFewSteps);

    // A grey wedge printed over the same grey: every step alike and nothing to tell them apart by.
    const ChromaCalibrationSetup same = make_setup(ColorRGB(0.5f, 0.5f, 0.5f), ColorRGB(0.52f, 0.5f, 0.5f));
    const std::vector<uint8_t>   flat = photograph(same, true_steps(same, ColorRGB(0.5f, 0.5f, 0.5f), 3.f), camera, 4u);
    REQUIRE(chroma_calibrate_from_photo(flat.data(), PHOTO_W, PHOTO_H, marks_for(CORNERS, camera), same).error ==
            ChromaCalibrationError::NoContrast);
}

TEST_CASE("A wedge read by eye gives the TD of the step it covers from and keeps the preset colour", "[ChromaCalibration]")
{
    ChromaCalibrationSetup setup;
    setup.wedge.steps           = 16;
    setup.wedge.layer_height_mm = 0.08f;
    setup.filament.color        = ColorRGB(0.9f, 0.2f, 0.1f);

    const ChromaCalibration reading = chroma_calibration_by_eye(setup, 5);
    REQUIRE(reading.ok());
    REQUIRE(reading.covered_step == 5);
    REQUIRE_THAT(reading.td_mm, WithinRel(chroma_td_from_step(5, 0.08f), 1e-5f));
    // Nothing about the colour was read, so it is the preset's and says so.
    REQUIRE(reading.reference == ChromaCalibrationReference::Preset);
    REQUIRE(reading.color == setup.filament.color);

    // A step that is not on the wedge is no reading.
    REQUIRE_FALSE(chroma_calibration_by_eye(setup, 0).ok());
    REQUIRE_FALSE(chroma_calibration_by_eye(setup, 17).ok());
}

TEST_CASE("Two equal colours are no dE apart and black and white are far apart", "[ChromaCalibration]")
{
    REQUIRE_THAT(chroma_delta_e76(ColorRGB(0.3f, 0.5f, 0.7f), ColorRGB(0.3f, 0.5f, 0.7f)), WithinAbs(0.f, 1e-4f));
    REQUIRE(chroma_delta_e76(ColorRGB(0.f, 0.f, 0.f), ColorRGB(1.f, 1.f, 1.f)) > 90.f);
}

TEST_CASE("A colour picked from a photo is balanced on the white marked beside it", "[ChromaCalibration]")
{
    const ColorRGB patch(0.6f, 0.4f, 0.3f);

    SECTION("without a white the patch is the colour")
    {
        const ColorRGB got = chroma_color_from_photo(patch, nullptr);
        CHECK_THAT(got.r(), WithinAbs(0.6f, 1e-5f));
        CHECK_THAT(got.b(), WithinAbs(0.3f, 1e-5f));
    }

    SECTION("a white that is already white changes nothing")
    {
        const ColorRGB white(0.95f, 0.95f, 0.95f);
        const ColorRGB got = chroma_color_from_photo(patch, &white);
        CHECK_THAT(got.r(), WithinAbs(0.6f, 1e-3f));
        CHECK_THAT(got.g(), WithinAbs(0.4f, 1e-3f));
    }

    SECTION("a warm lamp's tint is taken out")
    {
        // The paper came out warm: red high, blue low. A grey patch in the same light came out warm
        // the same way, and the balance gives it back grey.
        const ColorRGB warm_white(1.f, 0.9f, 0.7f);
        const ColorRGB warm_grey(0.7f, 0.62f, 0.47f);
        const ColorRGB got = chroma_color_from_photo(warm_grey, &warm_white);
        CHECK_THAT(got.r() - got.b(), WithinAbs(0.f, 0.03f));
        CHECK_THAT(got.g() - got.b(), WithinAbs(0.f, 0.03f));
    }
}
