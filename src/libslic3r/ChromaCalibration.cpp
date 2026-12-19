#include "ChromaCalibration.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "ChromaStack.hpp"
#include "Color.hpp"
#include "Point.hpp"

namespace Slic3r {

namespace {

// The range of TD the fit searches, which is the range chroma_palette() clamps a TD to: a fit outside
// it would be a number the card turns into a different one the moment it is used.
constexpr double TD_SEARCH_MIN_MM = 0.05;
constexpr double TD_SEARCH_MAX_MM = 100.;
// Log-spaced points in the scan. Two hundred over a range of 2000:1 is under 4% between neighbours,
// which the golden-section pass then closes.
constexpr int TD_SCAN_POINTS = 200;
constexpr int TD_REFINE_ITERATIONS = 48;

// The least-squares weights of the rows that are not steps, relative to one step's row.
//
// The white reference is one patch but a deliberate one, usually larger and flatter than a step, so it
// counts as a few steps. The two priors are there to keep the problem posed and must not decide
// anything the photo can. The colour prior is a thousandth of a step. That moves a well-measured colour
// by far less than a dE, and it matters that it is that weak: a filament that covers in two layers
// shows the base in only the first two steps, and a stronger prior bends the TD read off them towards
// whatever the preset's colour implies. The gain prior is a thousandth of that again, enough only to
// refuse a reading that needs the camera to have amplified the light tens of times.
constexpr double WEIGHT_WHITE      = 4.;
constexpr double WEIGHT_COLOR_PRIOR = 1e-3;
constexpr double WEIGHT_GAIN_PRIOR  = 1e-6;

// A corrected reading is kept only when it explains the photo this much better than the reading as
// marked. Both directions fit a photo with nothing in it equally badly, and then the user's own order
// should stand.
constexpr double REVERSE_ADVANTAGE = 0.5;

// Below this the steps of a photo are the same colour, as far as a camera and a hand-placed patch can
// tell; and below the second the two filaments are, as far as their presets say.
constexpr float FLAT_STEPS_DE      = 2.f;
constexpr float SIMILAR_PRESETS_DE = 10.f;

// The fraction of samples dropped from each end of a patch, by luminance.
constexpr double TRIM_FRACTION = 0.2;

// The patch inside each step: away from the wedge's long edges and from the step's two risers.
constexpr double STEP_MARGIN_ACROSS = 0.2;
constexpr double STEP_MARGIN_ALONG  = 0.25;

// A quad this small cannot hold sixteen patches worth sampling.
constexpr double MIN_QUAD_AREA_PX = 400.;

float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

float linear_to_srgb(float c)
{
    c = std::clamp(c, 0.f, 1.f);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
}

// CIELAB under D65 from sRGB, the same conversion the solve measures its error in, so a dE here reads
// on the scale the card reports.
struct Lab
{
    float l = 0.f, a = 0.f, b = 0.f;
};

Lab srgb_to_lab(const ColorRGB &c)
{
    const float rl = srgb_to_linear(c.r()), gl = srgb_to_linear(c.g()), bl = srgb_to_linear(c.b());
    const float x  = (0.4124f * rl + 0.3576f * gl + 0.1805f * bl) / 0.95047f;
    const float y  = (0.2126f * rl + 0.7152f * gl + 0.0722f * bl);
    const float z  = (0.0193f * rl + 0.1192f * gl + 0.9505f * bl) / 1.08883f;
    const auto  f  = [](float t) { return t > 0.008856f ? std::cbrt(t) : (7.787f * t + 16.f / 116.f); };
    const float fx = f(x), fy = f(y), fz = f(z);
    return Lab{ 116.f * fy - 16.f, 500.f * (fx - fy), 200.f * (fy - fz) };
}

float delta_e(const ColorRGB &p, const ColorRGB &q)
{
    const Lab   a = srgb_to_lab(p), b = srgb_to_lab(q);
    const float dl = a.l - b.l, da = a.a - b.a, db = a.b - b.b;
    return std::sqrt(dl * dl + da * da + db * db);
}

using Lin = std::array<double, 3>;

Lin to_linear(const ColorRGB &c) { return { srgb_to_linear(c.r()), srgb_to_linear(c.g()), srgb_to_linear(c.b()) }; }

ColorRGB to_srgb(const Lin &c)
{
    return ColorRGB(linear_to_srgb(float(c[0])), linear_to_srgb(float(c[1])), linear_to_srgb(float(c[2])));
}

double luminance(const Lin &c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }

// The 8-bit sRGB codes in linear light, looked up rather than recomputed for every sample of a patch.
const std::array<float, 256> &linear_table()
{
    static const std::array<float, 256> table = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i)
            t[size_t(i)] = srgb_to_linear(float(i) / 255.f);
        return t;
    }();
    return table;
}

// The photo at (x, y), in linear light, interpolated between the four nearest pixel centres. False
// outside the photo.
bool sample_photo(const uint8_t *rgb, int width, int height, double x, double y, Lin &out)
{
    if (!(x >= 0. && y >= 0. && x <= double(width) && y <= double(height)))
        return false;
    const std::array<float, 256> &lin = linear_table();
    const double fx = std::clamp(x - 0.5, 0., double(width - 1));
    const double fy = std::clamp(y - 0.5, 0., double(height - 1));
    const int    x0 = int(fx), y0 = int(fy);
    const int    x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
    const double tx = fx - double(x0), ty = fy - double(y0);
    const auto   at = [&](int px, int py, int c) {
        return double(lin[rgb[(size_t(py) * size_t(width) + size_t(px)) * 3 + size_t(c)]]);
    };
    for (int c = 0; c < 3; ++c) {
        const double top = at(x0, y0, c) * (1. - tx) + at(x1, y0, c) * tx;
        const double bot = at(x0, y1, c) * (1. - tx) + at(x1, y1, c) * tx;
        out[size_t(c)]   = top * (1. - ty) + bot * ty;
    }
    return true;
}

// Trimmed by luminance, averaged in linear light. A colour is trimmed as a whole rather than channel
// by channel, since a highlight is bright in every channel at once and a per-channel trim would keep
// half of it.
ChromaPatchSample reduce_samples(std::vector<Lin> &samples)
{
    ChromaPatchSample out;
    if (samples.empty())
        return out;
    std::sort(samples.begin(), samples.end(), [](const Lin &a, const Lin &b) { return luminance(a) < luminance(b); });
    size_t drop = samples.size() >= 5 ? size_t(double(samples.size()) * TRIM_FRACTION) : 0;
    const size_t first = drop, last = samples.size() - drop;
    Lin          sum{ 0., 0., 0. };
    double       luma_sum = 0., luma_sq = 0.;
    for (size_t i = first; i < last; ++i) {
        for (int c = 0; c < 3; ++c)
            sum[size_t(c)] += samples[i][size_t(c)];
        const double l = double(linear_to_srgb(float(luminance(samples[i]))));
        luma_sum += l;
        luma_sq += l * l;
    }
    const double n = double(last - first);
    for (double &v : sum)
        v /= n;
    const double mean = luma_sum / n;
    out.color         = to_srgb(sum);
    out.spread        = float(std::sqrt(std::max(0., luma_sq / n - mean * mean)));
    out.samples       = int(last - first);
    return out;
}

double cross(const Vec2d &a, const Vec2d &b) { return a.x() * b.y() - a.y() * b.x(); }

// Convex, not folded over itself, and large enough to sample. Either winding.
bool usable_quad(const std::array<Vec2d, 4> &q)
{
    int positive = 0, negative = 0;
    for (size_t i = 0; i < 4; ++i) {
        const Vec2d  e0 = q[(i + 1) % 4] - q[i];
        const Vec2d  e1 = q[(i + 2) % 4] - q[(i + 1) % 4];
        const double c  = cross(e0, e1);
        if (c > 0.)
            ++positive;
        else if (c < 0.)
            ++negative;
    }
    if (positive != 4 && negative != 4)
        return false;
    // The shoelace area.
    double area = 0.;
    for (size_t i = 0; i < 4; ++i)
        area += cross(q[i], q[(i + 1) % 4]);
    return std::abs(0.5 * area) >= MIN_QUAD_AREA_PX;
}

// One candidate TD's fit. Per channel the model is
//
//     m_i = A * (1 - x_i) + g * (b * x_i),    x_i = T^i,  A = g * c
//
// which is linear in (A, g) once T is fixed. The references and priors are rows of the same system:
//
//     white:        g * w_true    = w_measured   (WEIGHT_WHITE)
//     colour prior: A - g * c_pre = 0            (WEIGHT_COLOR_PRIOR)
//     gain prior:   g             = 1            (WEIGHT_GAIN_PRIOR)
//
// so the whole thing is a weighted 2 x 2 least squares per channel, solved exactly. The two priors
// make the normal matrix positive definite whatever the data, so there is always a solution.
struct FitAt
{
    double td   = 0.;
    double cost = std::numeric_limits<double>::infinity();
    Lin    A{ 0., 0., 0. };
    Lin    g{ 1., 1., 1. };
};

struct FitInput
{
    std::vector<Lin> measured; // linear, step 1 first
    Lin              base;
    Lin              prior;
    bool             has_white = false;
    Lin              white_measured{ 0., 0., 0. };
    Lin              white_true{ 0., 0., 0. };
    float            layer_height_mm = 0.08f;
};

FitAt fit_at(const FitInput &in, double td)
{
    FitAt        fit;
    fit.td       = td;
    fit.cost     = 0.;
    const double t = std::exp(-double(chroma_layer_density(float(td), in.layer_height_mm)));
    std::vector<double> x(in.measured.size());
    double              xi = 1.;
    for (size_t i = 0; i < x.size(); ++i) {
        xi *= t;
        x[i] = xi;
    }

    for (size_t c = 0; c < 3; ++c) {
        // Rows of (weight, coefficient of A, coefficient of g, target).
        struct Row
        {
            double w, a, g, y;
        };
        std::vector<Row> rows;
        rows.reserve(x.size() + 3);
        for (size_t i = 0; i < x.size(); ++i)
            rows.push_back({ 1., 1. - x[i], in.base[c] * x[i], in.measured[i][c] });
        if (in.has_white)
            rows.push_back({ WEIGHT_WHITE, 0., in.white_true[c], in.white_measured[c] });
        rows.push_back({ WEIGHT_COLOR_PRIOR, 1., -in.prior[c], 0. });
        rows.push_back({ WEIGHT_GAIN_PRIOR, 0., 1., 1. });

        double saa = 0., sag = 0., sgg = 0., say = 0., sgy = 0.;
        for (const Row &r : rows) {
            saa += r.w * r.a * r.a;
            sag += r.w * r.a * r.g;
            sgg += r.w * r.g * r.g;
            say += r.w * r.a * r.y;
            sgy += r.w * r.g * r.y;
        }
        const double det = saa * sgg - sag * sag;
        double       A = 0., g = 1.;
        if (det > 1e-18) {
            A = (sgg * say - sag * sgy) / det;
            g = (saa * sgy - sag * say) / det;
        }
        fit.A[c] = A;
        fit.g[c] = g;
        for (const Row &r : rows) {
            const double e = r.y - r.a * A - r.g * g;
            fit.cost += r.w * e * e;
        }
    }
    return fit;
}

FitAt fit_best(const FitInput &in)
{
    const double lo = std::log(TD_SEARCH_MIN_MM), hi = std::log(TD_SEARCH_MAX_MM);
    const auto   at = [&](int k) { return lo + (hi - lo) * double(k) / double(TD_SCAN_POINTS - 1); };

    FitAt best;
    int   best_k = 0;
    for (int k = 0; k < TD_SCAN_POINTS; ++k) {
        FitAt f = fit_at(in, std::exp(at(k)));
        if (f.cost < best.cost) {
            best   = f;
            best_k = k;
        }
    }

    // Golden section between the best point's neighbours, in log TD: the cost is smooth there and the
    // scan has already excluded every other valley.
    double       a = at(std::max(0, best_k - 1)), b = at(std::min(TD_SCAN_POINTS - 1, best_k + 1));
    const double phi = 0.5 * (std::sqrt(5.) - 1.);
    double       x1 = b - phi * (b - a), x2 = a + phi * (b - a);
    FitAt        f1 = fit_at(in, std::exp(x1)), f2 = fit_at(in, std::exp(x2));
    for (int it = 0; it < TD_REFINE_ITERATIONS; ++it) {
        if (f1.cost < f2.cost) {
            b  = x2;
            x2 = x1;
            f2 = f1;
            x1 = b - phi * (b - a);
            f1 = fit_at(in, std::exp(x1));
        } else {
            a  = x1;
            x1 = x2;
            f1 = f2;
            x2 = a + phi * (b - a);
            f2 = fit_at(in, std::exp(x2));
        }
    }
    const FitAt &refined = f1.cost < f2.cost ? f1 : f2;
    return refined.cost < best.cost ? refined : best;
}

// The fit and its cost, which chroma_calibrate_from_photo() compares between the two directions.
ChromaCalibration fit_wedge(const std::vector<ColorRGB> &measured, const ChromaCalibrationSetup &setup,
                            const ColorRGB *white, double &cost)
{
    cost = std::numeric_limits<double>::infinity();
    ChromaCalibration out;
    if (measured.size() < 3) {
        out.error = ChromaCalibrationError::TooFewSteps;
        return out;
    }

    // Steps that all look alike say nothing about TD, and they cannot be told from a wedge printed in one
    // colour over the same colour. When the presets say the two filaments differ, a flat photo is still
    // a reading - a filament that covers in a single layer - and the fit is left to say so.
    float range = 0.f;
    for (const ColorRGB &m : measured)
        range = std::max(range, delta_e(m, measured.front()));
    if (range < FLAT_STEPS_DE && delta_e(setup.base.color, setup.filament.color) < SIMILAR_PRESETS_DE) {
        out.error = ChromaCalibrationError::NoContrast;
        return out;
    }

    FitInput in;
    in.layer_height_mm = setup.wedge.layer_height_mm > 0.f ? setup.wedge.layer_height_mm : 0.08f;
    in.base            = to_linear(setup.base.color);
    in.prior           = to_linear(setup.filament.color);
    for (const ColorRGB &m : measured)
        in.measured.push_back(to_linear(m));
    if (white != nullptr) {
        in.has_white      = true;
        in.white_measured = to_linear(*white);
        in.white_true     = to_linear(setup.white_color);
    }

    const FitAt fit = fit_best(in);
    cost            = fit.cost;

    Lin color;
    for (size_t c = 0; c < 3; ++c) {
        out.gain[c] = float(fit.g[c]);
        color[c]    = fit.g[c] > 1e-6 ? std::clamp(fit.A[c] / fit.g[c], 0., 1.) : in.prior[c];
    }
    out.color = to_srgb(color);
    out.td_mm = float(std::clamp(fit.td, TD_SEARCH_MIN_MM, TD_SEARCH_MAX_MM));

    // Which reference the gain of each channel leans on, by how much each one constrains it: the
    // extrapolated base through the steps where it still shows, the white patch, and the colour prior
    // through its coupling to the well-measured A. The colour is called measured only when no channel
    // of it came from the preset.
    const double t   = std::exp(-double(chroma_layer_density(out.td_mm, in.layer_height_mm)));
    double       sx2 = 0., xi = 1.;
    for (size_t i = 0; i < measured.size(); ++i) {
        xi *= t;
        sx2 += xi * xi;
    }
    bool any_preset = false, any_base = false;
    for (size_t c = 0; c < 3; ++c) {
        const double base_info   = in.base[c] * in.base[c] * sx2;
        const double white_info  = in.has_white ? WEIGHT_WHITE * in.white_true[c] * in.white_true[c] : 0.;
        const double preset_info = WEIGHT_COLOR_PRIOR * in.prior[c] * in.prior[c];
        if (preset_info >= base_info && preset_info >= white_info)
            any_preset = true;
        else if (base_info > white_info)
            any_base = true;
    }
    out.reference = any_preset ? ChromaCalibrationReference::Preset :
                    any_base   ? ChromaCalibrationReference::Base :
                                 ChromaCalibrationReference::White;

    // The predictions come from chroma_palette() itself rather than from the closed form above, which
    // is the same arithmetic: the numbers the user is shown are then the card's own.
    ChromaFilament fitted = setup.filament;
    fitted.color          = out.color;
    fitted.td_mm          = out.td_mm;
    ChromaStack stack;
    stack.layer_height_mm = in.layer_height_mm;
    stack.base_layers     = std::max(1, setup.wedge.base_layers);
    stack.bands.push_back(ChromaBand{ setup.base, 0 });
    stack.bands.push_back(ChromaBand{ fitted, int(measured.size()) });
    const std::vector<ColorRGB> palette = chroma_palette(stack);

    double sum = 0.;
    for (size_t i = 0; i < measured.size(); ++i) {
        ChromaCalibrationStep step;
        Lin                   balanced;
        for (size_t c = 0; c < 3; ++c)
            balanced[c] = fit.g[c] > 1e-6 ? in.measured[i][c] / fit.g[c] : in.measured[i][c];
        step.measured  = to_srgb(balanced);
        const size_t k = size_t(stack.base_layers) + i + 1;
        step.predicted = k < palette.size() ? palette[k] : out.color;
        step.delta_e   = delta_e(step.measured, step.predicted);
        sum += step.delta_e;
        out.max_delta_e = std::max(out.max_delta_e, step.delta_e);
        out.steps.push_back(step);
    }
    out.mean_delta_e = float(sum / double(measured.size()));

    const float opaque = chroma_layers_to_opaque(out.td_mm, in.layer_height_mm);
    const int   covers = std::max(1, int(std::ceil(double(opaque) - 1e-4)));
    out.covered_step   = covers <= int(measured.size()) ? covers : 0;
    return out;
}

} // namespace

bool chroma_homography_unit_square(const std::array<Vec2d, 4> &quad, ChromaHomography &out)
{
    // Heckbert's square-to-quad: the projective terms g and h come from how far the quad is from a
    // parallelogram, and are zero for one.
    const double x0 = quad[0].x(), y0 = quad[0].y(), x1 = quad[1].x(), y1 = quad[1].y();
    const double x2 = quad[2].x(), y2 = quad[2].y(), x3 = quad[3].x(), y3 = quad[3].y();
    const double dx1 = x1 - x2, dx2 = x3 - x2, dx3 = x0 - x1 + x2 - x3;
    const double dy1 = y1 - y2, dy2 = y3 - y2, dy3 = y0 - y1 + y2 - y3;
    const double det = dx1 * dy2 - dx2 * dy1;
    const double scale = std::max({ std::abs(dx1), std::abs(dx2), std::abs(dy1), std::abs(dy2), 1e-300 });
    if (std::abs(det) <= 1e-12 * scale * scale)
        return false;
    const double g = (dx3 * dy2 - dx2 * dy3) / det;
    const double h = (dx1 * dy3 - dx3 * dy1) / det;
    out = { x1 - x0 + g * x1, x3 - x0 + h * x3, x0,
            y1 - y0 + g * y1, y3 - y0 + h * y3, y0,
            g,                h,                1. };
    // The first three corners on one line make the map singular even when the formula above did not
    // divide by zero.
    ChromaHomography inv;
    return chroma_homography_invert(out, inv);
}

bool chroma_homography_invert(const ChromaHomography &m, ChromaHomography &out)
{
    // The adjugate over the determinant: a 3 x 3 needs nothing more.
    const double a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7], i = m[8];
    const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const double det = a * A + b * B + c * C;
    double       norm = 0.;
    for (const double v : m)
        norm = std::max(norm, std::abs(v));
    if (!(std::abs(det) > 1e-14 * norm * norm * norm))
        return false;
    const double k = 1. / det;
    out = { A * k, -(b * i - c * h) * k, (b * f - c * e) * k,
            B * k, (a * i - c * g) * k,  -(a * f - c * d) * k,
            C * k, -(a * h - b * g) * k, (a * e - b * d) * k };
    return true;
}

Vec2d chroma_homography_apply(const ChromaHomography &h, const Vec2d &p)
{
    const double w = h[6] * p.x() + h[7] * p.y() + h[8];
    if (std::abs(w) < 1e-300)
        return p;
    return Vec2d((h[0] * p.x() + h[1] * p.y() + h[2]) / w, (h[3] * p.x() + h[4] * p.y() + h[5]) / w);
}

ChromaPatchSample chroma_sample_patch(const uint8_t *rgb, int width, int height, const ChromaHomography &unit_to_photo,
                                      double u0, double v0, double u1, double v1)
{
    if (rgb == nullptr || width <= 0 || height <= 0)
        return {};
    // As many samples as the patch has pixels, up to a grid that is plenty for a mean: a phone photo
    // gives a step thousands of pixels, and averaging all of them buys nothing over a few hundred.
    const Vec2d p00 = chroma_homography_apply(unit_to_photo, Vec2d(u0, v0));
    const Vec2d p10 = chroma_homography_apply(unit_to_photo, Vec2d(u1, v0));
    const Vec2d p01 = chroma_homography_apply(unit_to_photo, Vec2d(u0, v1));
    const Vec2d p11 = chroma_homography_apply(unit_to_photo, Vec2d(u1, v1));
    const double len_u = std::max((p10 - p00).norm(), (p11 - p01).norm());
    const double len_v = std::max((p01 - p00).norm(), (p11 - p10).norm());
    const int    nu    = std::clamp(int(std::ceil(len_u)), 2, 40);
    const int    nv    = std::clamp(int(std::ceil(len_v)), 2, 40);

    std::vector<Lin> samples;
    samples.reserve(size_t(nu) * size_t(nv));
    for (int j = 0; j < nv; ++j)
        for (int i = 0; i < nu; ++i) {
            const double u = u0 + (u1 - u0) * (double(i) + 0.5) / double(nu);
            const double v = v0 + (v1 - v0) * (double(j) + 0.5) / double(nv);
            const Vec2d  p = chroma_homography_apply(unit_to_photo, Vec2d(u, v));
            Lin          s;
            if (sample_photo(rgb, width, height, p.x(), p.y(), s))
                samples.push_back(s);
        }
    return reduce_samples(samples);
}

ChromaPatchSample chroma_sample_disc(const uint8_t *rgb, int width, int height, const Vec2d &center, double radius_px)
{
    if (rgb == nullptr || width <= 0 || height <= 0 || !(radius_px > 0.))
        return {};
    const int        n = std::clamp(int(std::ceil(2. * radius_px)), 2, 40);
    std::vector<Lin> samples;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const double dx = radius_px * (2. * (double(i) + 0.5) / double(n) - 1.);
            const double dy = radius_px * (2. * (double(j) + 0.5) / double(n) - 1.);
            if (dx * dx + dy * dy > radius_px * radius_px)
                continue;
            Lin s;
            if (sample_photo(rgb, width, height, center.x() + dx, center.y() + dy, s))
                samples.push_back(s);
        }
    return reduce_samples(samples);
}

std::vector<ChromaPatchSample> chroma_sample_wedge(const uint8_t *rgb, int width, int height,
                                                   const std::array<Vec2d, 4> &corners, int steps)
{
    ChromaHomography h;
    if (rgb == nullptr || width <= 0 || height <= 0 || steps <= 0 || !usable_quad(corners) ||
        !chroma_homography_unit_square(corners, h))
        return {};
    std::vector<ChromaPatchSample> out;
    out.reserve(size_t(steps));
    for (int i = 0; i < steps; ++i) {
        const double v0 = (double(i) + STEP_MARGIN_ALONG) / double(steps);
        const double v1 = (double(i) + 1. - STEP_MARGIN_ALONG) / double(steps);
        out.push_back(chroma_sample_patch(rgb, width, height, h, STEP_MARGIN_ACROSS, v0, 1. - STEP_MARGIN_ACROSS, v1));
    }
    return out;
}

ChromaCalibration chroma_fit_wedge(const std::vector<ColorRGB> &measured, const ChromaCalibrationSetup &setup,
                                   const ColorRGB *white)
{
    double cost = 0.;
    return fit_wedge(measured, setup, white, cost);
}

ChromaCalibration chroma_calibrate_from_photo(const uint8_t *rgb, int width, int height, const ChromaWedgeMarks &marks,
                                              const ChromaCalibrationSetup &setup)
{
    ChromaCalibration out;
    if (rgb == nullptr || width <= 0 || height <= 0) {
        out.error = ChromaCalibrationError::NoPhoto;
        return out;
    }
    const int steps = std::clamp(setup.wedge.steps, 1, 100); // as chroma_wedge_mesh() clamps it
    if (steps < 3) {
        out.error = ChromaCalibrationError::TooFewSteps;
        return out;
    }
    // A corner off the photo would put the patches next to it off the photo as well, and a step read
    // from half its samples is a step read from the wrong place.
    for (const Vec2d &p : marks.corners)
        if (!(p.x() >= 0. && p.y() >= 0. && p.x() <= double(width) && p.y() <= double(height))) {
            out.error = ChromaCalibrationError::BadCorners;
            return out;
        }

    const std::vector<ChromaPatchSample> patches = chroma_sample_wedge(rgb, width, height, marks.corners, steps);
    if (patches.size() != size_t(steps) ||
        std::any_of(patches.begin(), patches.end(), [](const ChromaPatchSample &p) { return p.samples == 0; })) {
        out.error = ChromaCalibrationError::BadCorners;
        return out;
    }

    ColorRGB        white_color;
    const ColorRGB *white = nullptr;
    if (marks.has_white) {
        const ChromaPatchSample w = chroma_sample_disc(rgb, width, height, marks.white_center, marks.white_radius_px);
        if (w.samples > 0) {
            white_color = w.color;
            white       = &white_color;
        }
    }

    std::vector<ColorRGB> forward, backward;
    for (const ChromaPatchSample &p : patches)
        forward.push_back(p.color);
    backward.assign(forward.rbegin(), forward.rend());

    double            cost_fwd = 0., cost_back = 0.;
    ChromaCalibration fwd  = fit_wedge(forward, setup, white, cost_fwd);
    ChromaCalibration back = fit_wedge(backward, setup, white, cost_back);
    const bool        use_back = back.ok() && (!fwd.ok() || cost_back < REVERSE_ADVANTAGE * cost_fwd);
    out                        = use_back ? std::move(back) : std::move(fwd);
    out.reversed               = use_back;
    for (size_t i = 0; i < out.steps.size(); ++i)
        out.steps[i].spread = patches[use_back ? patches.size() - 1 - i : i].spread;
    return out;
}

ChromaCalibration chroma_calibration_by_eye(const ChromaCalibrationSetup &setup, int covered_step)
{
    ChromaCalibration out;
    const int         steps = std::clamp(setup.wedge.steps, 1, 100); // as chroma_wedge_mesh() clamps it
    if (covered_step < 1 || covered_step > steps) {
        out.error = ChromaCalibrationError::TooFewSteps;
        return out;
    }
    out.td_mm        = chroma_td_from_step(covered_step, setup.wedge.layer_height_mm);
    out.color        = setup.filament.color;
    out.reference    = ChromaCalibrationReference::Preset;
    out.covered_step = covered_step;
    return out;
}

float chroma_delta_e76(const ColorRGB &a, const ColorRGB &b) { return delta_e(a, b); }

ColorRGB chroma_color_from_photo(const ColorRGB &patch, const ColorRGB *white_measured, const ColorRGB &white_true)
{
    if (white_measured == nullptr)
        return patch;
    const Lin p = to_linear(patch), w = to_linear(*white_measured), t = to_linear(white_true);
    Lin       out{};
    for (size_t c = 0; c < 3; ++c)
        // A white that photographed black says nothing about this channel, and dividing by it would.
        out[c] = std::clamp(w[c] > 1e-3 ? p[c] * t[c] / w[c] : p[c], 0., 1.);
    return to_srgb(out);
}

} // namespace Slic3r
