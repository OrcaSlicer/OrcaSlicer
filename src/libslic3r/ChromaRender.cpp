#include "ChromaRender.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <math.h>
#include <string>
#include <vector>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include "ChromaStack.hpp"

namespace Slic3r {

namespace {
float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float linear_to_srgb(float c)
{
    c = std::clamp(c, 0.f, 1.f);
    return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
}

// How a finish answers a highlight: its strength and how tight it is. A matte filament scatters the
// light and shows none; a silk throws a narrow bright one.
struct Sheen
{
    float strength = 0.f;
    float exponent = 1.f;
};
Sheen sheen_of(ChromaFinish finish)
{
    switch (finish) {
    case ChromaFinish::Matte: return { 0.03f, 8.f };
    case ChromaFinish::Glossy: return { 0.35f, 60.f };
    case ChromaFinish::Standard:
    default: return { 0.12f, 24.f };
    }
}
} // namespace

std::vector<uint8_t> chroma_render_lit(const uint8_t *prediction, const uint8_t *relief, int width, int height,
                                       const ChromaStack &stack, const ChromaLitOptions &options)
{
    if (prediction == nullptr || width <= 0 || height <= 0)
        return {};
    const size_t         n = size_t(width) * size_t(height);
    std::vector<uint8_t> out(prediction, prediction + n * 3);

    const int   relief_layers = stack.relief_layers();
    const float lh            = std::max(1e-3f, stack.layer_height_mm);
    // Face down, the picture's face is the one printed against the build plate: as flat as the plate,
    // with the relief inside the slab behind it. There is nothing to light but the colours.
    const bool face_down = stack.plate.generated && stack.plate.orientation == ChromaOrientation::FaceDown;
    if (relief == nullptr || relief_layers <= 0 || stack.bands.empty() || face_down)
        return out;

    // How much of the relief a viewer sees. Lit from behind, the light comes through the stack and the
    // steps are almost invisible against it; lit from both sides, partly.
    const float relief_weight = stack.lighting == ChromaLighting::BackLit ? 0.25f :
                                stack.lighting == ChromaLighting::BothLit ? 0.6f :
                                                                            1.f;

    // The finish of the band each relief level ends in: the top layer is the surface the highlight is on.
    std::vector<Sheen> sheen_at(size_t(relief_layers) + 1);
    {
        int    acc  = 0;
        size_t band = 0;
        for (int level = 0; level <= relief_layers; ++level) {
            while (band + 1 < stack.bands.size() && level > acc + std::max(0, stack.bands[band].layers)) {
                acc += std::max(0, stack.bands[band].layers);
                ++band;
            }
            sheen_at[size_t(level)] = sheen_of(chroma_finish_from_name(stack.bands[band].filament.name));
        }
    }

    std::array<float, 256> to_linear{};
    for (int i = 0; i < 256; ++i)
        to_linear[size_t(i)] = srgb_to_linear(float(i) / 255.f);

    const float px_mm = std::max(1e-4f, options.picture_mm / float(width));
    const float depth = float(relief_layers) * lh;
    const auto  z_at  = [&](int x, int y) {
        x = std::clamp(x, 0, width - 1);
        y = std::clamp(y, 0, height - 1);
        return depth * float(relief[size_t(y) * size_t(width) + size_t(x)]) / 255.f;
    };

    const float az = options.light_azimuth_deg * float(M_PI) / 180.f;
    const float el = std::clamp(options.light_elevation_deg, 5.f, 90.f) * float(M_PI) / 180.f;
    // +y is up the picture, which is up the image too: rows run downward, so a row's y is negated below.
    const float lx = std::cos(az) * std::cos(el), ly = std::sin(az) * std::cos(el), lz = std::sin(el);
    float       hx = lx, hy = ly, hz = lz + 1.f; // halfway between the light and a viewer straight above
    const float hl = std::sqrt(hx * hx + hy * hy + hz * hz);
    hx /= hl, hy /= hl, hz /= hl;

    // The top layer's extrusion lines, at 45 degrees as most top infill is laid, only where the grid is
    // fine enough to draw them: coarser than half a line, they would alias into stripes that are not there.
    const bool  lines    = px_mm < 0.5f * options.line_width_mm && options.line_width_mm > 0.f;
    const float line_k   = 2.f * float(M_PI) / std::max(1e-3f, options.line_width_mm);
    const float diagonal = std::sqrt(0.5f);

    tbb::parallel_for(tbb::blocked_range<int>(0, height), [&](const tbb::blocked_range<int> &rows) {
        for (int y = rows.begin(); y < rows.end(); ++y)
            for (int x = 0; x < width; ++x) {
                const size_t px   = size_t(y) * size_t(width) + size_t(x);
                const float  dzdx = (z_at(x + 1, y) - z_at(x - 1, y)) / (2.f * px_mm);
                const float  dzdy = (z_at(x, y - 1) - z_at(x, y + 1)) / (2.f * px_mm);
                const float  nl   = std::sqrt(dzdx * dzdx + dzdy * dzdy + 1.f);
                const float  nx = -dzdx / nl, ny = -dzdy / nl, nz = 1.f / nl;

                // Lambert, relative to a flat surface: flat is 1, so a flat print is its prediction.
                const float diffuse = std::max(0.f, nx * lx + ny * ly + nz * lz) / lz;
                float       shade   = 1.f + relief_weight * 0.45f * (diffuse - 1.f);

                // The highlight, also relative to flat: a flat surface's own sheen is part of how its colour
                // was measured, so only an edge turned towards the light adds to it.
                const int   level = std::clamp(int(std::lround(float(relief[px]) / 255.f * float(relief_layers))), 0,
                                               relief_layers);
                const Sheen sh    = sheen_at[size_t(level)];
                const float spec  = relief_weight * sh.strength *
                                   std::max(0.f, std::pow(std::max(0.f, nx * hx + ny * hy + nz * hz), sh.exponent) -
                                                     std::pow(hz, sh.exponent));

                if (lines) {
                    const float u = (float(x) + float(y)) * diagonal * px_mm;
                    shade *= 1.f + 0.035f * relief_weight * std::cos(u * line_k);
                }

                for (int c = 0; c < 3; ++c) {
                    const float v = to_linear[prediction[px * 3 + size_t(c)]] * shade + spec;
                    out[px * 3 + size_t(c)] = uint8_t(std::lround(255.f * linear_to_srgb(v)));
                }
            }
    });
    return out;
}

namespace {
// The filament whose surface the light goes into on a stack printed `layers` layers up: the band that
// layer prints in, the base being the bottom band's. The finished print's is the last band, as the
// Texture tool's view takes it.
const ChromaFilament &filament_on_top(const ChromaStack &stack, int layers)
{
    const int total = stack.total_layers();
    if (layers <= 0 || layers >= total)
        return stack.bands.back().filament;
    const int relief = layers - std::max(0, stack.base_layers);
    for (int band = 0; band < int(stack.bands.size()); ++band)
        if (relief <= chroma_band_top(stack, band))
            return stack.bands[size_t(band)].filament;
    return stack.bands.back().filament;
}
} // namespace

float chroma_scatter_radius_mm(const ChromaStack &stack, int layers)
{
    if (stack.bands.empty())
        return 0.f;
    const float radius = CHROMA_TD_OPAQUE_FRACTION * std::max(0.2f, filament_on_top(stack, layers).td_mm);
    if (stack.lighting == ChromaLighting::FrontLit)
        return radius;
    const int printed = (layers <= 0 || layers >= stack.total_layers()) ? stack.total_layers() : layers;
    return std::max(radius, float(printed) * stack.layer_height_mm);
}

float chroma_scatter_strength(const ChromaStack &stack, int layers)
{
    if (stack.bands.empty())
        return 0.f;
    const float td = std::clamp(filament_on_top(stack, layers).td_mm, 0.5f, 12.f);
    return std::clamp((td - 1.f) / 7.f, 0.f, 1.f);
}

std::vector<uint8_t> chroma_scatter_field(const uint16_t *visible, int width, int height, float cell_mm,
                                          const std::vector<std::array<uint8_t, 3>> &layer_colors, float radius_mm,
                                          float strength)
{
    if (visible == nullptr || width <= 0 || height <= 0 || layer_colors.empty())
        return {};
    const size_t count = size_t(width) * size_t(height);
    std::vector<uint8_t> out(count * 3, 0);
    const int levels = int(layer_colors.size());
    for (size_t i = 0; i < count; ++i)
        if (visible[i] != 0) {
            const std::array<uint8_t, 3> &c = layer_colors[size_t(std::min<int>(visible[i], levels) - 1)];
            out[i * 3]     = c[0];
            out[i * 3 + 1] = c[1];
            out[i * 3 + 2] = c[2];
        }

    // The Texture tool's thirteen taps on two rings have a second moment of 0.265 r^2, which a gaussian
    // matches with sigma = 0.364 r. A gaussian is what the taps approximate, and on a grid it is
    // separable, so its cost does not grow with the number of taps a large radius would need.
    const float sigma = cell_mm > 0.f ? 0.364f * radius_mm / cell_mm : 0.f;
    strength          = std::clamp(strength, 0.f, 1.f);
    if (sigma < 0.25f || strength <= 0.f)
        return out;
    const int          reach = std::min(int(std::ceil(3.f * sigma)), 48);
    std::vector<float> kernel(size_t(2 * reach + 1));
    for (int d = -reach; d <= reach; ++d)
        kernel[size_t(d + reach)] = std::exp(-0.5f * float(d * d) / (sigma * sigma));

    // Colour and coverage are blurred together and divided afterwards, so an empty cell counts for
    // nothing rather than for black.
    std::vector<std::array<float, 4>> plane(count, std::array<float, 4>{ 0.f, 0.f, 0.f, 0.f });
    for (size_t i = 0; i < count; ++i)
        if (visible[i] != 0)
            plane[i] = { float(out[i * 3]), float(out[i * 3 + 1]), float(out[i * 3 + 2]), 1.f };
    std::vector<std::array<float, 4>> pass(count);
    const auto blur = [&](const std::vector<std::array<float, 4>> &src, std::vector<std::array<float, 4>> &dst, bool along_x) {
        tbb::parallel_for(tbb::blocked_range<int>(0, height), [&](const tbb::blocked_range<int> &rows) {
            for (int y = rows.begin(); y < rows.end(); ++y)
                for (int x = 0; x < width; ++x) {
                    std::array<float, 4> sum{ 0.f, 0.f, 0.f, 0.f };
                    for (int d = -reach; d <= reach; ++d) {
                        const int sx = along_x ? x + d : x;
                        const int sy = along_x ? y : y + d;
                        if (sx < 0 || sx >= width || sy < 0 || sy >= height)
                            continue;
                        const std::array<float, 4> &v = src[size_t(sy) * size_t(width) + size_t(sx)];
                        const float                 w = kernel[size_t(d + reach)];
                        for (size_t c = 0; c < 4; ++c)
                            sum[c] += v[c] * w;
                    }
                    dst[size_t(y) * size_t(width) + size_t(x)] = sum;
                }
        });
    };
    blur(plane, pass, true);
    blur(pass, plane, false);

    for (size_t i = 0; i < count; ++i) {
        if (visible[i] == 0 || plane[i][3] <= 0.f)
            continue;
        for (size_t c = 0; c < 3; ++c) {
            const float own  = float(out[i * 3 + c]);
            const float soft = plane[i][c] / plane[i][3];
            out[i * 3 + c]   = uint8_t(std::clamp(std::lround(own + (soft - own) * strength), 0L, 255L));
        }
    }
    return out;
}

} // namespace Slic3r
