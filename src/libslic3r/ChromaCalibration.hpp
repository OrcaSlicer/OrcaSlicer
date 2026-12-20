#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "ChromaStack.hpp"
#include "Color.hpp"
#include "Point.hpp"

namespace Slic3r {

// Measuring a filament from a photograph of its step wedge.
//
// The wedge (ChromaWedge, chroma_wedge_mesh()) is read by eye today: the user finds the step at which
// the base stops showing through and chroma_td_from_step() turns it into a TD. That reading is one
// number off a staircase of sixteen colours, rounded to a whole step, and it says nothing about the
// filament's colour, which the preset only guesses at. A photograph of the same print holds all sixteen
// colours, and the colour model predicts all sixteen from two unknowns - the filament's colour and its
// TD - so the photograph can be fitted instead of read.
//
// What is fitted is the model the solve itself runs (chroma_palette(), front lit): step i of a wedge is
// a column of `wedge.base_layers` layers of the base with i layers of the filament on top, so its colour
// in linear light is
//
//     P_i = c + (b - c) * T^i,    T = exp(-chroma_layer_density(td, layer_height))
//
// with b the base's colour and c the filament's. A TD fitted this way is the TD that makes the card's
// predictions match the print, which is the only TD the card has any use for.
//
// The photograph is not the print. The camera multiplies every channel by an exposure and a white
// balance it chose itself, so what is measured is g * P_i with an unknown gain g per channel. TD does not
// care: it is the *shape* of the curve along the steps, and a gain scales the curve without changing its
// shape, so TD comes out of any reasonably exposed photo whatever its colour cast. The colour does care,
// and needs something in the photo whose true colour is known to take the gain out. The wedge offers one
// thing and the photo may offer a second:
//
//  - the base, whose colour is the base filament's preset colour. It is never uncovered - step 1 lies
//    over all of it - but the model knows what it would look like under zero layers, so the fit
//    extrapolates the curve back to step 0 and reads the gain off that. This is the reference the wedge
//    has, and it is a good one for a light base. For a dark base, which is what the card picks by
//    default because a pale staircase is read against it most easily, it is worthless: a black base is
//    black under any gain.
//  - optionally, something white in the photo (a sheet of paper beside the print), marked by the user.
//    It is the better reference when present, being bright in every channel, and it is the only way to
//    measure the colour of a filament printed over a black base.
//
// When neither says anything about a channel, the filament's own preset colour is used as a weak prior
// for it: the colour then comes back as the preset's, and the TD is still measured. That is reported
// (ChromaCalibration::reference) so the panel can say so rather than present a guess as a measurement.
//
// Everything here is a pure function of its arguments; the GUI's photo dialog is the only caller.

// A plane-to-plane projective map: 3 x 3, row-major, applied to (x, y, 1) and divided through.
using ChromaHomography = std::array<double, 9>;

// The homography taking the unit square to `quad`: (0, 0) to quad[0], (1, 0) to quad[1], (1, 1) to
// quad[2] and (0, 1) to quad[3]. False when `quad` is degenerate (three of its corners collinear), in
// which case `out` is left alone.
bool chroma_homography_unit_square(const std::array<Vec2d, 4> &quad, ChromaHomography &out);

// The inverse map. False for a singular matrix.
bool chroma_homography_invert(const ChromaHomography &h, ChromaHomography &out);

// `p` mapped through `h`. A point on the map's horizon (w = 0) comes back as it went in, which no
// caller here can produce from a convex quad.
Vec2d chroma_homography_apply(const ChromaHomography &h, const Vec2d &p);

// Where the wedge is in the photo: the four corners of its top face, in photo pixels (x right, y down,
// the image's own pixel grid, (0, 0) at the top left corner of the first pixel).
//
// The order is what tells the fit which end is which: corners[0] and corners[1] are the two corners of
// the thin end (step 1, one layer over the base), corners[2] is the thick-end corner on the same side as
// corners[1], and corners[3] the one on the same side as corners[0] - once round the outline, starting
// at the thin end. Which way round does not matter, since the wedge is sampled across its whole width
// either way. The corners are those of the staircase's body; the tabs on every fifth step stick out past
// it on one side and are not part of the outline.
//
// The white reference is optional: a disc of `white_radius_px` around `white_center`, on something
// white and matte lit the way the print is.
struct ChromaWedgeMarks
{
    std::array<Vec2d, 4> corners;

    bool   has_white       = false;
    Vec2d  white_center    = Vec2d::Zero();
    double white_radius_px = 0.;
};

// What the photo is of, besides the photo: the wedge as it was generated, and the two filaments it was
// printed in. `filament` is the one being measured, as it is currently believed to be; only its colour
// is read, as the weak prior described above.
struct ChromaCalibrationSetup
{
    ChromaWedge    wedge;
    ChromaFilament base;
    ChromaFilament filament;
    // What the white reference really is, in sRGB. Office paper reflects about 90% of the light and is
    // not perfectly neutral; this default is that, and is close enough for a print that is itself a
    // few dE from its preset colour.
    ColorRGB white_color = ColorRGB(0.95f, 0.95f, 0.95f);
};

// The colour of a patch of the photo, as the calibration reads it.
struct ChromaPatchSample
{
    // sRGB, averaged in linear light: the mean of the light the patch sent to the camera.
    ColorRGB color;
    // How uneven the patch is: the standard deviation of the luma (0..1, sRGB) of the samples that
    // survived the trimming. A clean patch of a matte print is under 0.02; much more than that is
    // texture, a reflection, or a corner placed on the wrong spot.
    float spread = 0.f;
    // How many photo samples went in. 0 means the patch was not in the photo at all.
    int samples = 0;
};

// The mean colour of the region of the photo that the unit-square rectangle [u0, u1] x [v0, v1] maps
// to under `unit_to_photo`. Sampled on a grid fine enough for the patch's size in the photo, bilinearly,
// and trimmed: the darkest and the brightest fifth of the samples are dropped before averaging, which
// is what removes a specular highlight, a speck of dust or a stray layer line without needing to know
// which one it is.
//
// `rgb` is width * height * 3 bytes, row-major, top to bottom. Samples outside the photo are skipped.
ChromaPatchSample chroma_sample_patch(const uint8_t *rgb, int width, int height, const ChromaHomography &unit_to_photo,
                                      double u0, double v0, double u1, double v1);

// The same, over a disc in photo pixels. This is how the white reference is read.
ChromaPatchSample chroma_sample_disc(const uint8_t *rgb, int width, int height, const Vec2d &center, double radius_px);

// One patch per step, thin end first, from the inner part of each step: the middle 60% across the
// wedge and the middle half along it. The margins keep the samples off the step's edges, where the
// riser to the next step and any slack in a corner placed by hand would mix two steps together.
// Empty when the corners do not make a convex quadrilateral.
std::vector<ChromaPatchSample> chroma_sample_wedge(const uint8_t *rgb, int width, int height,
                                                   const std::array<Vec2d, 4> &corners, int steps);

// Why a calibration could not be made. The GUI words these; the library only names them.
enum class ChromaCalibrationError : int
{
    None = 0,
    NoPhoto,     // no pixels
    BadCorners,  // not a convex quadrilateral, too small to sample, or not inside the photo
    TooFewSteps, // fewer than three steps: two points do not have a curve
    NoContrast,  // the steps all look the same, and the base and the filament are the same colour
};

// Which reference took the camera's gain out, i.e. what the fitted colour is measured against.
enum class ChromaCalibrationReference : int
{
    Base,    // the base filament's colour, extrapolated to under zero layers
    White,   // the white reference marked in the photo
    Preset,  // neither said enough: the colour is the filament's preset colour, only TD is measured
};

// One step: what the photo shows, brought back to true colour by the fitted gain, against what the
// model predicts for it with the fitted filament.
struct ChromaCalibrationStep
{
    ColorRGB measured;
    ColorRGB predicted;
    float    delta_e = 0.f; // CIE76, the metric the solve reports in by default
    float    spread  = 0.f; // ChromaPatchSample::spread of the patch it came from
};

struct ChromaCalibration
{
    ChromaCalibrationError error = ChromaCalibrationError::None;

    // The filament as measured: its colour (sRGB) and its transmission distance (mm), on the same
    // scale as ChromaFilament::td_mm and clamped to the range the palette accepts.
    ColorRGB color;
    float    td_mm = 0.f;

    // Step 1 first, whichever end of the photo it turned out to be.
    std::vector<ChromaCalibrationStep> steps;

    // How well the model with the fitted filament reproduces the photo, over all steps. Under about 3
    // the print behaves the way the model says it does, and the numbers can be trusted; over about 8 the
    // photo is fighting the model - uneven light, a glare, a phone's tone curve, corners on the wrong
    // spot - and the TD is at best a rough reading.
    float mean_delta_e = 0.f;
    float max_delta_e  = 0.f;

    ChromaCalibrationReference reference = ChromaCalibrationReference::Preset;

    // What the camera did, per channel in linear light: the measured light is this times the true
    // light. A neutral, well exposed photo is about (1, 1, 1). Kept for a caller that wants to show the
    // cast, and for the tests.
    std::array<float, 3> gain{ 1.f, 1.f, 1.f };

    // The corners were marked from the thick end. The fit tries both ends and keeps the one the model
    // explains far better, so this is a correction made, not a failure; the GUI can show it so the
    // user knows the steps were read the other way round.
    bool reversed = false;

    // The first step at which the fitted filament hides the base (3 e-folds, the point at which the
    // card's model calls it covered; see CHROMA_TD_OPAQUE_FRACTION). 1 means the filament covered in a
    // single layer, so the TD is only an upper bound: a thinner layer height is needed to resolve it.
    // 0 means it never covered within the wedge, so the TD is an extrapolation of the curve's start: it
    // is still a measurement, but a taller wedge would make it a better one.
    int covered_step = 0;

    bool ok() const { return error == ChromaCalibrationError::None; }
};

// Fits a filament to measured step colours (sRGB, step 1 first, one per step of `setup.wedge`), with
// `white`, when it is not null, as the measured colour of the white reference.
//
// The fit, for each candidate TD, solves the gain and the colour in closed form: per channel the model
// is linear in (g * c, g) once T is fixed, and the references and the priors are further linear rows of
// the same least squares. The TD is then a one-dimensional search, a log-spaced scan over the whole
// range the palette accepts followed by a golden-section refinement around the best of it, so no
// starting guess is needed and nothing can get stuck between the scan's points.
//
// Besides the references, two weak priors keep the problem posed when the photo cannot: the filament's
// colour is pulled towards its preset colour, which only decides anything for a channel no reference
// covers, and the gain towards 1, which only decides between two readings that otherwise fit equally
// well (a filament that covers in a single layer, against one that never covers at all; both are flat
// steps).
ChromaCalibration chroma_fit_wedge(const std::vector<ColorRGB> &measured, const ChromaCalibrationSetup &setup,
                                   const ColorRGB *white = nullptr);

// The whole calibration from a photo: samples the steps inside `marks.corners`, reads the white
// reference if there is one, and fits. Tries the steps in both directions and keeps the reading that
// fits clearly better, so corners marked from the wrong end still measure the right filament.
ChromaCalibration chroma_calibrate_from_photo(const uint8_t *rgb, int width, int height, const ChromaWedgeMarks &marks,
                                              const ChromaCalibrationSetup &setup);

// The wedge read by eye rather than fitted: the user walks along the photographed steps, two neighbours
// at a time, from the thick end towards the thin one, and stops at the first pair that differs. The
// thicker of that pair is the first step at which the filament hid the base, which is the reading
// chroma_td_from_step() turns into a TD. Nothing about the colour is measured, so it is the preset's
// (reference Preset), and nothing is fitted, so the fit fields are empty. An error result for a step
// outside the wedge.
ChromaCalibration chroma_calibration_by_eye(const ChromaCalibrationSetup &setup, int covered_step);

// A filament's colour read off a photo of a print of it: the colour of a patch of the print, and when
// something white was marked in the same light, balanced on it. Each channel is scaled in linear light
// so the white comes out `white_true`, which takes out the tint of the lamp and the camera's own white
// balance alike; without a white, the patch as the camera saw it. Clamped to the sRGB range: a patch
// lit more brightly than the white is still as white as a colour can be.
ColorRGB chroma_color_from_photo(const ColorRGB &patch, const ColorRGB *white_measured,
                                 const ColorRGB &white_true = ColorRGB(0.95f, 0.95f, 0.95f));

// CIE76 between two sRGB colours, the difference the fit reports in: under about 2 two patches look
// alike side by side.
float chroma_delta_e76(const ColorRGB &a, const ColorRGB &b);

} // namespace Slic3r
