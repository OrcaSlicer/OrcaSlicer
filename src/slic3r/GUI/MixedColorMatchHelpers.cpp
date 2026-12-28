#include "MixedColorMatchHelpers.hpp"
#include <boost/filesystem.hpp>
#include "libslic3r/FullSpectrumKSPairResidual.hpp"
#include "libslic3r/MixedFilamentColorPrediction.hpp"
#include "MixedGradientSelector.hpp"
#include <unordered_map>
#include <unordered_set>
#include <ColorSpaceConvert.hpp>
#include "MixedFilamentColorMapPanel.hpp"
#include "GUI_App.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/PresetBundle.hpp"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <set>
#include <queue>
#include <sstream>
#include <mutex>
#include <limits>
#include <boost/log/trivial.hpp>
#include "nlohmann/json.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/SupportFilamentRules.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/FilamentColorLibrary.hpp" // GetFilamentMatchName (family preset scan)
// Vendor bundle name used by color-match rules (fork had it as PresetBundle::SM_BUNDLE).
constexpr const char* SnapmakerRuleVendorBundle = "Snapmaker";

// ---------------------------------------------------------------------------
// Compatibility shim: the fork's PresetBundle carries a MixedFilamentManager
// member (`mixed_filaments`); upstream main does not. When ORCA_MIXED_FILAMENT_MANAGER
// is defined, route through the real member; otherwise provide an empty stand-in so
// this file compiles against main until the manager lands upstream.
// ---------------------------------------------------------------------------
#ifdef ORCA_MIXED_FILAMENT_MANAGER
#define MIXED_FILAMENT_MEMBER_OK 1
#else
namespace Slic3r { struct EmptyMixedFilamentStub {
    void clear() {}
    template<class T> void push_back(T&&) {}
    const MixedFilament* mixed_filament_from_id(unsigned int, unsigned int) const { return nullptr; }
    size_t total_filaments(size_t physical) const { return physical; }
}; }
#endif

#ifdef MIXED_FILAMENT_MEMBER_OK
#define MIXED_FS (wxGetApp().preset_bundle->mixed_filaments)
#else
#define MIXED_FS (Slic3r::EmptyMixedFilamentStub())
#endif



namespace Slic3r { namespace GUI {
namespace {
std::shared_ptr<const MixedFilamentDisplayContext> preview_color_context;

// What the preview blends for one color: its hex, plus the material and transmission
// distance of the palette slot that has this color when the palette agrees on one.
MixedFilamentColorInput preview_color_input(const MixedFilamentDisplayContext* context, const wxColour& requested, int percent)
{
    const wxColour          color = requested.IsOk() ? requested : wxColour("#26A69A");
    MixedFilamentColorInput input{color.GetAsString(wxC2S_HTML_SYNTAX).ToStdString(), percent};
    if (context) {
        bool found = false, ambiguous = false;
        for (size_t slot = 0; slot < context->physical_colors.size(); ++slot) {
            if (wxColour(context->physical_colors[slot]) != color)
                continue;
            const std::string id = slot < context->physical_material_ids.size() ? context->physical_material_ids[slot] : std::string();
            const double      td = slot < context->physical_tds.size() ? context->physical_tds[slot] : 0.0;
            if (found && (input.material_id.value_or("") != id || input.td_mm.value_or(0.0) != td)) {
                ambiguous = true;
                break;
            }
            found = true;
            if (!id.empty())
                input.material_id = id;
            if (td > 0.0)
                input.td_mm = td;
        }
        // Equal RGB does not establish identity when two active materials disagree.
        if (ambiguous) {
            input.material_id = "uncalibrated:ambiguous";
            input.td_mm.reset();
        }
    }
    return input;
}

MixedFilamentColorEngine preview_color_engine(const MixedFilamentDisplayContext* context)
{
    return context && context->color_engine ? *context->color_engine : MixedFilamentManager::color_engine();
}
} // namespace

wxColour blend_preview_colors(const std::vector<wxColour>& colors, const std::vector<double>& weights)
{
    const auto                           context = std::atomic_load(&preview_color_context);
    std::vector<MixedFilamentColorInput> inputs;
    for (size_t i = 0; i < colors.size() && i < weights.size(); ++i) {
        if (!std::isfinite(weights[i]) || weights[i] <= 0)
            continue;
        inputs.push_back(preview_color_input(context.get(), colors[i], int(std::lround(weights[i] * 10000))));
    }
    return wxColour(blend_mixed_color_inputs_auto(inputs, preview_color_engine(context.get())));
}

std::string blend_preview_key(const std::vector<wxColour>& colors)
{
    const auto         context = std::atomic_load(&preview_color_context);
    std::ostringstream key;
    key << std::setprecision(17) << int(preview_color_engine(context.get()));
    for (const wxColour& color : colors) {
        const MixedFilamentColorInput input = preview_color_input(context.get(), color, 0);
        key << '|' << input.color_hex << ';' << input.material_id.value_or("") << ';' << input.td_mm.value_or(0.0);
    }
    return key.str();
}

wxColour parse_mixed_color(const std::string& value)
{
    wxColour color(value);
    if (!color.IsOk())
        color = wxColour("#26A69A");
    return color;
}

wxString normalize_color_match_hex(const wxString& value)
{
    wxString normalized = value;
    normalized.Trim(true);
    normalized.Trim(false);
    normalized.MakeUpper();
    if (!normalized.empty() && normalized[0] != '#')
        normalized.Prepend("#");
    // #RRGGBBAA → #RRGGBB (drop alpha; only RGB is used for matching)
    if (normalized.length() == 9)
        normalized = normalized.Mid(0, 7);
    return normalized;
}

bool try_parse_color_match_hex(const wxString& value, wxColour& color_out)
{
    const wxString normalized = normalize_color_match_hex(value);
    if (normalized.length() != 7)
        return false;

    for (size_t idx = 1; idx < normalized.length(); ++idx) {
        const unsigned char ch = static_cast<unsigned char>(normalized[idx]);
        if (!std::isxdigit(ch))
            return false;
    }

    wxColour parsed(normalized);
    if (!parsed.IsOk())
        return false;

    color_out = parsed;
    return true;
}

std::vector<int> normalize_color_match_weights(const std::vector<int>& weights, size_t count)
{
    // Guard against count == 0: the remainder-fill loop below would otherwise
    // run with an empty `out`/`remainders` and write out[0] out of bounds.
    if (count == 0)
        return {};
    std::vector<int> out = weights;
    if (out.size() != count)
        out.assign(count, int(100 / count));

    int sum = 0;
    for (int& value : out) {
        value = std::max(0, value);
        sum += value;
    }
    if (sum <= 0 && count > 0) {
        out.assign(count, 0);
        out[0] = 100;
        return out;
    }

    std::vector<double> remainders(count, 0.0);
    int                 assigned = 0;
    for (size_t idx = 0; idx < count; ++idx) {
        const double exact = 100.0 * double(out[idx]) / double(sum);
        out[idx]           = int(std::floor(exact));
        remainders[idx]    = exact - double(out[idx]);
        assigned += out[idx];
    }

    int missing = std::max(0, 100 - assigned);
    while (missing > 0) {
        size_t best_idx       = 0;
        double best_remainder = -1.0;
        for (size_t idx = 0; idx < remainders.size(); ++idx) {
            if (remainders[idx] > best_remainder) {
                best_remainder = remainders[idx];
                best_idx       = idx;
            }
        }
        ++out[best_idx];
        remainders[best_idx] = 0.0;
        --missing;
    }

    return out;
}

std::vector<int> clamp_color_match_weights_to_minimum(const std::vector<int> &weights, int min_component_percent)
{
    const int minimum = std::clamp(min_component_percent, 0, 50);
    std::vector<int> constrained(weights.size(), 0);
    std::vector<unsigned char> supplied(weights.size(), 0);
    if (constrained.empty())
        return constrained;

    // Barycentric coordinates are negative when the mouse is outside the
    // triangle. Apply the lower bound before normalization, as the original
    // triangle drag logic did. Exact zeros remain excluded so repeated calls do
    // not resurrect a component that participant reduction has already removed.
    size_t supplied_participants = 0;
    for (size_t idx = 0; idx < weights.size(); ++idx) {
        if (weights[idx] < 0) {
            constrained[idx] = minimum;
            supplied[idx] = 1;
            ++supplied_participants;
        } else if (weights[idx] > 0) {
            constrained[idx] = std::max(weights[idx], minimum);
            supplied[idx] = 1;
            ++supplied_participants;
        }
    }

    // A valid mix needs at least two participating colors. Preserve the legacy
    // vertex behavior by lifting every zero when the supplied input contains
    // fewer than two participants (100/0/0 becomes 70/15/15 at a 15% minimum).
    if (minimum > 0 && supplied_participants < 2) {
        for (size_t idx = 0; idx < weights.size(); ++idx)
            if (weights[idx] == 0) {
                constrained[idx] = minimum;
                supplied[idx] = 1;
            }
    }

    constrained = normalize_color_match_weights(constrained, constrained.size());
    if (minimum <= 0)
        return constrained;

    // If the selected minimum cannot support all supplied colors (for example,
    // three colors with a minimum above 33%), retain only the strongest colors
    // and constrain those participating colors to a valid ratio.
    std::vector<size_t> active;
    active.reserve(constrained.size());
    for (size_t idx = 0; idx < constrained.size(); ++idx)
        if (supplied[idx])
            active.emplace_back(idx);
    std::sort(active.begin(), active.end(), [&weights](size_t lhs, size_t rhs) {
        if (weights[lhs] != weights[rhs])
            return weights[lhs] > weights[rhs];
        return lhs < rhs;
    });
    const size_t max_active = std::min<size_t>(active.size(), size_t(100 / minimum));
    if (max_active < 2)
        return constrained;
    active.resize(max_active);

    std::vector<unsigned char> participating(constrained.size(), 0);
    int                        excess_total = 0;
    for (const size_t idx : active) {
        participating[idx] = 1;
        excess_total += std::max(0, constrained[idx] - minimum);
    }

    // Redistribute only the excess weight. This keeps the resulting sum at 100
    // without normalizing a component back below the configured minimum.
    std::vector<double> exact(constrained.size(), 0.0);
    std::vector<double> remainders(constrained.size(), 0.0);
    const int           budget   = 100 - int(max_active) * minimum;
    int                 assigned = 0;
    for (size_t idx = 0; idx < constrained.size(); ++idx) {
        if (!participating[idx]) {
            constrained[idx] = 0;
            continue;
        }
        const int excess = std::max(0, constrained[idx] - minimum);
        exact[idx] = double(minimum) + (excess_total > 0 ? double(budget) * double(excess) / double(excess_total) : 0.0);
        constrained[idx] = int(std::floor(exact[idx]));
        remainders[idx] = exact[idx] - double(constrained[idx]);
        assigned += constrained[idx];
    }

    for (int missing = 100 - assigned; missing > 0; --missing) {
        size_t best_idx = size_t(-1);
        double best_remainder = -1.0;
        for (const size_t idx : active) {
            if (remainders[idx] > best_remainder) {
                best_remainder = remainders[idx];
                best_idx = idx;
            }
        }
        if (best_idx == size_t(-1))
            break;
        ++constrained[best_idx];
        remainders[best_idx] = 0.0;
    }

    return constrained;
}

std::vector<int> expand_color_match_recipe_weights(const MixedColorMatchRecipeResult& recipe, size_t num_physical)
{
    std::vector<int> weights(num_physical, 0);
    if (!recipe.valid || num_physical == 0)
        return weights;

    if (!recipe.gradient_component_ids.empty()) {
        const std::vector<unsigned int> ids = MixedFilamentManager::decode_gradient_component_ids(recipe.gradient_component_ids);
        const std::vector<int>          raw_weights =
            normalize_color_match_weights(decode_color_match_gradient_weights(recipe.gradient_component_weights, ids.size()), ids.size());
        if (ids.size() != raw_weights.size())
            return weights;
        for (size_t idx = 0; idx < ids.size(); ++idx) {
            if (ids[idx] >= 1 && ids[idx] <= num_physical)
                weights[ids[idx] - 1] = raw_weights[idx];
        }
        return weights;
    }

    if (recipe.component_a >= 1 && recipe.component_a <= num_physical)
        weights[recipe.component_a - 1] = std::max(0, 100 - std::clamp(recipe.mix_b_percent, 0, 100));
    if (recipe.component_b >= 1 && recipe.component_b <= num_physical)
        weights[recipe.component_b - 1] = std::max(0, std::clamp(recipe.mix_b_percent, 0, 100));
    return weights;
}

std::string summarize_color_match_recipe(const MixedColorMatchRecipeResult& recipe)
{
    if (!recipe.valid)
        return {};

    std::vector<unsigned int> ids;
    std::vector<int>          weights;
    if (!recipe.gradient_component_ids.empty()) {
        ids     = MixedFilamentManager::decode_gradient_component_ids(recipe.gradient_component_ids);
        weights = normalize_color_match_weights(decode_color_match_gradient_weights(recipe.gradient_component_weights, ids.size()),
                                                ids.size());
    } else {
        ids     = {recipe.component_a, recipe.component_b};
        weights = {std::max(0, 100 - std::clamp(recipe.mix_b_percent, 0, 100)), std::max(0, std::clamp(recipe.mix_b_percent, 0, 100))};
    }
    if (ids.empty() || ids.size() != weights.size())
        return {};

    std::ostringstream out;
    for (size_t idx = 0; idx < ids.size(); ++idx) {
        if (idx > 0)
            out << '/';
        out << 'F' << ids[idx];
    }
    out << ' ';
    for (size_t idx = 0; idx < weights.size(); ++idx) {
        if (idx > 0)
            out << '/';
        out << weights[idx] << '%';
    }
    return out.str();
}

wxBitmap make_color_match_swatch_bitmap(const wxColour& color, const wxSize& size)
{
    wxBitmap   bmp(size.GetWidth(), size.GetHeight());
    wxMemoryDC dc(bmp);
    dc.SetBackground(wxBrush(wxColour(255, 255, 255)));
    dc.Clear();
    dc.SetPen(wxPen(wxColour(120, 120, 120), 1));
    dc.SetBrush(wxBrush(color.IsOk() ? color : wxColour("#26A69A")));
    dc.DrawRectangle(0, 0, size.GetWidth(), size.GetHeight());
    dc.SelectObject(wxNullBitmap);
    return bmp;
}

static std::vector<std::vector<bool>> build_compatibility_matrix(size_t n)
{
    std::vector<std::vector<bool>> m(n, std::vector<bool>(n, false));
    for (size_t i = 0; i < n; ++i) {
        m[i][i] = true;
        for (size_t j = i + 1; j < n; ++j) {
            bool ok = is_filament_compatible(std::vector<unsigned int>{(unsigned int)i, (unsigned int)j});
            m[i][j] = m[j][i] = ok;
        }
    }
    return m;
}

std::vector<MixedColorMatchRecipeResult> build_color_match_presets(const std::vector<std::string>& physical_colors,
                                                                   int                             min_component_percent)
{
    std::vector<MixedColorMatchRecipeResult> presets;
    if (physical_colors.size() < 2)
        return presets;

    std::vector<wxColour> palette;
    palette.reserve(physical_colors.size());
    for (const std::string& hex : physical_colors)
        palette.emplace_back(parse_mixed_color(hex));

    constexpr size_t                k_max_presets = 9999;  // effectively unlimited
    std::unordered_set<std::string> seen_colors;
    auto                            add_candidate = [&presets, &seen_colors](MixedColorMatchRecipeResult candidate) {
        if (!candidate.valid)
            return;
        const std::string color_key = normalize_color_match_hex(candidate.preview_color.GetAsString(wxC2S_HTML_SYNTAX)).ToStdString();
        if (color_key.empty() || !seen_colors.insert(color_key).second)
            return;
        presets.emplace_back(std::move(candidate));
    };

    // Only generate 50:50 ratio for two-color combinations
    auto compat = build_compatibility_matrix(palette.size());
    for (size_t left_idx = 0; left_idx < palette.size() && presets.size() < k_max_presets; ++left_idx) {
        for (size_t right_idx = left_idx + 1; right_idx < palette.size() && presets.size() < k_max_presets; ++right_idx) {
            if (!compat[left_idx][right_idx]) continue;
            add_candidate(build_pair_color_match_candidate(palette, unsigned(left_idx + 1), unsigned(right_idx + 1), 50,
                                                           min_component_percent));
        }
    }

    const size_t           triple_limit         = std::min<size_t>(palette.size(), 6);
    const std::vector<int> equal_triple_weights = normalize_color_match_weights({1, 1, 1}, 3);
    for (size_t first_idx = 0; first_idx + 2 < triple_limit && presets.size() < k_max_presets; ++first_idx) {
        for (size_t second_idx = first_idx + 1; second_idx + 1 < triple_limit && presets.size() < k_max_presets; ++second_idx) {
            for (size_t third_idx = second_idx + 1; third_idx < triple_limit && presets.size() < k_max_presets; ++third_idx) {
                if (!compat[first_idx][second_idx] || !compat[second_idx][third_idx] || !compat[first_idx][third_idx]) continue;
                const std::vector<unsigned int> ids = {unsigned(first_idx + 1), unsigned(second_idx + 1), unsigned(third_idx + 1)};
                add_candidate(build_multi_color_match_candidate(palette, ids, equal_triple_weights, min_component_percent));
                for (size_t dominant_idx = 0; dominant_idx < ids.size() && presets.size() < k_max_presets; ++dominant_idx) {
                    std::vector<int> dominant_weights(ids.size(), 25);
                    dominant_weights[dominant_idx] = 50;
                    add_candidate(build_multi_color_match_candidate(palette, ids, dominant_weights, min_component_percent));
                }
            }
        }
    }

#if 0 // four-color presets: disabled
    const size_t quad_limit = std::min<size_t>(palette.size(), 5);
    for (size_t first_idx = 0; first_idx + 3 < quad_limit && presets.size() < k_max_presets; ++first_idx) {
        for (size_t second_idx = first_idx + 1; second_idx + 2 < quad_limit && presets.size() < k_max_presets; ++second_idx) {
            for (size_t third_idx = second_idx + 1; third_idx + 1 < quad_limit && presets.size() < k_max_presets; ++third_idx) {
                for (size_t fourth_idx = third_idx + 1; fourth_idx < quad_limit && presets.size() < k_max_presets; ++fourth_idx) {
                    add_candidate(build_multi_color_match_candidate(palette,
                                                                    {unsigned(first_idx + 1), unsigned(second_idx + 1),
                                                                     unsigned(third_idx + 1), unsigned(fourth_idx + 1)},
                                                                    {25, 25, 25, 25}, min_component_percent));
                }
            }
        }
    }
#endif

    return presets;
}

// ---- BlendLUT ----

BlendLUT::BlendLUT(size_t n) : m_n(n)
{
    if (n < 2) {
        m_n = 0;
        return;
    }
    // Store only b >= a entries; m_pair[a][b - a] for b in [a, n)
    m_pair.resize(n);
    for (size_t a = 0; a < n; ++a) {
        m_pair[a].resize(n - a);
        for (size_t b = a; b < n; ++b)
            m_pair[a][b - a].resize(101);
    }
}

// ---- CIELAB conversion & helpers ----

CIELab sRGB_to_CIELab(const wxColour& c)
{
    double r = c.Red()   / 255.0;
    double g = c.Green() / 255.0;
    double b = c.Blue()  / 255.0;
    float lab[3];
    RGB2Lab(float(r), float(g), float(b), &lab[0], &lab[1], &lab[2]);
    return { double(lab[0]), double(lab[1]), double(lab[2]) };
}

double delta_e_lab(const CIELab& a, const CIELab& b)
{
    return double(DeltaE00(float(a.L), float(a.a), float(a.b),
                           float(b.L), float(b.a), float(b.b)));
}

BlendLUT build_blend_lut(const std::vector<wxColour>& palette, const MixedFilamentDisplayContext* context)
{
    const size_t n = palette.size();
    BlendLUT lut(n);
    if (lut.empty()) return lut;

    for (size_t a = 0; a < n; ++a) {
        for (size_t b = a; b < n; ++b) {
            for (int pct = 0; pct <= 100; ++pct) {
                wxColour blended          = context ?
                                                wxColour(blend_mixed_components({unsigned(a + 1), unsigned(b + 1)}, {100 - pct, pct}, *context)) :
                                                blend_pair_filament_mixer(palette[a], palette[b], float(pct) / 100.f);
                lut.m_pair[a][b - a][pct] = sRGB_to_CIELab(blended);
            }
        }
    }
    return lut;
}

CIELab blend_weighted_lab_accurate(const std::vector<wxColour>&       palette,
                                   const std::vector<unsigned int>&   ids,
                                   const std::vector<int>&            weights,
                                   const MixedFilamentDisplayContext* context)
{
    if (context)
        return sRGB_to_CIELab(wxColour(blend_mixed_components(ids, weights, *context)));
    if (ids.size() != weights.size() || ids.empty())
        return { 50.0, 0.0, 0.0 };

    // Sort by filament ID ascending — matches blend_display_color_from_sequence
    // which iterates IDs from 1..n. Sequential lerp order matters.
    std::vector<std::pair<unsigned int, int>> sorted;
    sorted.reserve(ids.size());
    for (size_t i = 0; i < ids.size(); ++i)
        sorted.emplace_back(ids[i], weights[i]);
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    std::vector<wxColour> colors;
    std::vector<double>   dweights;
    colors.reserve(sorted.size());
    dweights.reserve(sorted.size());
    for (const auto& [id, w] : sorted) {
        if (id == 0 || id > palette.size()) continue;
        colors.push_back(palette[id - 1]);
        dweights.push_back(double(std::max(0, w)));
    }

    wxColour blended = blend_multi_filament_mixer(colors, dweights);
    return sRGB_to_CIELab(blended);
}

// ---- ΔE2000 ----

double color_delta_e00(const wxColour& lhs, const wxColour& rhs)
{
    float lhs_l = 0.f, lhs_a = 0.f, lhs_b = 0.f;
    float rhs_l = 0.f, rhs_a = 0.f, rhs_b = 0.f;
    RGB2Lab(float(lhs.Red()) / 255.f, float(lhs.Green()) / 255.f, float(lhs.Blue()) / 255.f, &lhs_l, &lhs_a, &lhs_b);
    RGB2Lab(float(rhs.Red()) / 255.f, float(rhs.Green()) / 255.f, float(rhs.Blue()) / 255.f, &rhs_l, &rhs_a, &rhs_b);
    return double(DeltaE00(lhs_l, lhs_a, lhs_b, rhs_l, rhs_a, rhs_b));
}

MixedColorMatchRecipeResult build_best_color_match_recipe(const std::vector<std::string>&    physical_colors,
                                                          const wxColour&                    target_color,
                                                          int                                min_component_percent,
                                                          int                                max_component_percent,
                                                          bool                               check_compatible,
                                                          const MixedFilamentDisplayContext* context)
{
    MixedColorMatchRecipeResult best;
    if (!target_color.IsOk() || physical_colors.size() < 2)
        return best;

    // Validate max_component_percent symmetrically with batch_match_model_colors's
    // min check. Range [50, 100]: the floor matches loop_min_weight's clamp ceiling
    // (a max < the effective min makes the search window empty and silently yields no
    // recipe); 100 is the physical cap. Out-of-range input returns an invalid result
    // rather than letting the search loops run with nonsensical bounds (e.g. a value
    // >100 would widen the upper bound past 100% and silently bypass the cap).
    if (max_component_percent < 50 || max_component_percent > 100) {
        BOOST_LOG_TRIVIAL(warning)
            << "build_best_color_match_recipe: max_component_percent=" << max_component_percent
            << " out of [50, 100]; returning invalid recipe";
        return best;
    }

    // ---- Step 1: build palette & pre-convert to Lab ----
    const size_t n = physical_colors.size();
    std::vector<wxColour> palette;
    std::vector<CIELab>   palette_lab;
    palette.reserve(n);
    palette_lab.reserve(n);
    for (const std::string& hex : physical_colors) {
        wxColour c = parse_mixed_color(hex);
        palette.emplace_back(c);
        palette_lab.emplace_back(sRGB_to_CIELab(c));
    }
    const CIELab target_lab = sRGB_to_CIELab(target_color);

    const int  loop_min_weight      = std::max(1, std::clamp(min_component_percent, 0, 50));

    // check_compatible=false (manual batch mode) bypasses the category filter so
    // cross-type mixes (e.g. PLA+PETG) can be computed and stored. The downstream
    // slice gate (Plater::has_incompatible_mixed_filament_in_use) still blocks
    // incompatible mixes at slice time — this only widens the candidate pool during
    // recipe search. All `if (!compat[i][j]) continue;` sites below stay unchanged;
    // an all-true matrix makes them no-ops.
    std::vector<std::vector<bool>> compat;
    if (check_compatible) {
        compat = context && context->compatible_filaments.size() == n ? context->compatible_filaments : build_compatibility_matrix(n);
    } else {
        compat.assign(n, std::vector<bool>(n, true));
    }

    // Helper: encode filament IDs as gradient_component_ids string.
    // Legacy format (all IDs ≤ 9): concatenated single chars, e.g. "123".
    // Extended format (any ID > 9): '/' separated decimals, e.g. "1/12/3".
    // Single-ID extended format uses leading '/' to disambiguate from legacy: "/12".
    auto encode_gradient_ids = [](const std::vector<unsigned int>& ids) -> std::string {
        return MixedFilamentManager::encode_gradient_component_ids(ids);
    };

    auto encode_gradient_weights = [](const std::vector<int>& weights) -> std::string {
        std::ostringstream ss;
        for (size_t i = 0; i < weights.size(); ++i) {
            if (i > 0) ss << '/';
            ss << weights[i];
        }
        return ss.str();
    };

    // ---- Step 2: build pair Blend LUT (polynomial mixing → Lab) ----
    const BlendLUT lut = build_blend_lut(palette, context);
    if (lut.empty()) return best;

    // ---- helper: update best from a pair candidate ----
    auto update_best_pair = [&](unsigned int a, unsigned int b, int pct, double de) {
        if (!best.valid || de + 1e-6 < best.delta_e) {
            best.valid         = true;
            best.component_a   = a;
            best.component_b   = b;
            best.mix_b_percent = pct;
            best.preview_color = context ? wxColour(blend_mixed_components({a, b}, {100 - pct, pct}, *context)) :
                                           blend_pair_filament_mixer(palette[a - 1], palette[b - 1], float(pct) / 100.f);
            best.delta_e       = de;
            best.gradient_component_ids.clear();
            best.gradient_component_weights.clear();
            best.manual_pattern.clear();
        }
    };

    // ---- Step 3: pair coarse scan (step=5%) ----
    constexpr int k_coarse_step = 5;
    constexpr int k_top_coarse  = 30;

    // max-heap of (ΔE, a, b, percent) — keeps top-k LOWEST ΔE, worst at top
    using HeapEntry = std::tuple<double, unsigned int, unsigned int, int>;
    auto cmp = [](const HeapEntry& x, const HeapEntry& y) { return std::get<0>(x) < std::get<0>(y); };
    std::priority_queue<HeapEntry, std::vector<HeapEntry>, decltype(cmp)> heap(cmp);

    for (size_t a = 0; a < n; ++a) {
        for (size_t b = a + 1; b < n; ++b) {
            if (!compat[a][b]) continue;
            for (int pct = std::max(loop_min_weight, 100 - max_component_percent); pct <= std::min(100 - loop_min_weight, max_component_percent); pct += k_coarse_step) {
                const CIELab& blended_lab = lut.get(a, b, pct);
                double de = delta_e_lab(target_lab, blended_lab);
                update_best_pair(unsigned(a + 1), unsigned(b + 1), pct, de);
                if (heap.size() < k_top_coarse) {
                    heap.emplace(de, unsigned(a + 1), unsigned(b + 1), pct);
                } else if (de < std::get<0>(heap.top())) {
                    heap.pop();
                    heap.emplace(de, unsigned(a + 1), unsigned(b + 1), pct);
                }
            }
        }
    }

    // ---- Step 4: pair fine search (step=1%, top-N from coarse) ----
    while (!heap.empty()) {
        auto [de, a, b, coarse_pct] = heap.top();
        heap.pop();
        int fine_min = std::max(std::max(loop_min_weight, 100 - max_component_percent), coarse_pct - k_coarse_step + 1);
        int fine_max = std::min(std::min(100 - loop_min_weight, max_component_percent), coarse_pct + k_coarse_step - 1);
        for (int pct = fine_min; pct <= fine_max; ++pct) {
            if ((pct - loop_min_weight) % k_coarse_step == 0) continue; // already evaluated in coarse
            const CIELab& blended_lab = lut.get(a - 1, b - 1, pct);
            update_best_pair(a, b, pct, delta_e_lab(target_lab, blended_lab));
        }
    }

    // ---- save best pair (before triple search may overwrite) ----
    MixedColorMatchRecipeResult best_pair = best;

    // ---- Step 5: early termination ----
    if (best_pair.valid && best_pair.delta_e <= 0.5)
        return best_pair;

    // ---- Step 6: adaptive candidate pool (top-N by single-color ΔE) ----
    std::vector<std::pair<double, unsigned int>> ranked_ids;
    ranked_ids.reserve(n);
    for (size_t idx = 0; idx < n; ++idx)
        ranked_ids.emplace_back(delta_e_lab(target_lab, palette_lab[idx]), unsigned(idx + 1));
    std::sort(ranked_ids.begin(), ranked_ids.end(), [](const auto& x, const auto& y) {
        if (x.first != y.first) return x.first < y.first;
        return x.second < y.second;
    });

    const size_t pool_size = std::min<size_t>(n, 8);
    std::vector<unsigned int> candidate_pool;
    candidate_pool.reserve(pool_size);
    for (size_t i = 0; i < pool_size; ++i)
        candidate_pool.emplace_back(ranked_ids[i].second);

    if (candidate_pool.size() < 3)
        return best;

    std::sort(candidate_pool.begin(), candidate_pool.end());

    // ---- Step 7: triple layered search ----
    constexpr int k_triple_coarse_step = 10;
    constexpr int k_top_triple        = 20;

    struct TripleEntry {
        double       de;
        unsigned int a, b, c;
        int          wa, wb;
        bool operator<(const TripleEntry& o) const { return de < o.de; }
    };
    std::priority_queue<TripleEntry> triple_heap;

    // Coarse (step=10%)
    for (size_t fi = 0; fi + 2 < candidate_pool.size(); ++fi) {
        for (size_t fj = fi + 1; fj + 1 < candidate_pool.size(); ++fj) {
            for (size_t fk = fj + 1; fk < candidate_pool.size(); ++fk) {
                unsigned int a = candidate_pool[fi], b = candidate_pool[fj], c = candidate_pool[fk];
                if (!compat[a - 1][b - 1] || !compat[b - 1][c - 1] || !compat[a - 1][c - 1]) continue;

                for (int wa = loop_min_weight; wa <= std::min(100 - 2 * loop_min_weight, max_component_percent); wa += k_triple_coarse_step) {
                    for (int wb = loop_min_weight; wb <= std::min(100 - wa - loop_min_weight, max_component_percent); wb += k_triple_coarse_step) {
                        int wc = 100 - wa - wb;
                        if (wc < loop_min_weight || wc > max_component_percent) continue;
                        CIELab  blended = blend_weighted_lab_accurate(palette, {a, b, c}, {wa, wb, wc}, context);
                        double  de      = delta_e_lab(target_lab, blended);
                        // Update best triple
                        if (!best.valid || de + 1e-6 < best.delta_e) {
                            best.valid     = true;
                            best.component_a = a;
                            best.component_b = b;
                            best.mix_b_percent = wa + wb > 0 ? int(std::lround(100.0 * double(wb) / double(wa + wb))) : 50;
                            best.gradient_component_ids     = encode_gradient_ids({a, b, c});
                            best.gradient_component_weights = encode_gradient_weights({wa, wb, wc});
                            best.preview_color = context ? wxColour(blend_mixed_components({a, b, c}, {wa, wb, wc}, *context)) :
                                                           blend_multi_filament_mixer({palette[a - 1], palette[b - 1], palette[c - 1]},
                                                                                      {double(wa), double(wb), double(wc)});
                            best.delta_e = de;
                            best.manual_pattern.clear();
                        }
                        if (triple_heap.size() < k_top_triple) {
                            triple_heap.push({de, a, b, c, wa, wb});
                        } else if (de < triple_heap.top().de) {
                            triple_heap.pop();
                            triple_heap.push({de, a, b, c, wa, wb});
                        }
                    }
                }
            }
        }
    }

    // Fine (step=1%, refine ±5 window around coarse center)
    while (!triple_heap.empty()) {
        TripleEntry te = triple_heap.top();
        triple_heap.pop();
        int wa_min = std::max(loop_min_weight, te.wa - k_triple_coarse_step + 1);
        int wa_max = std::min(std::min(100 - 2 * loop_min_weight, max_component_percent), te.wa + k_triple_coarse_step - 1);
        for (int wa = wa_min; wa <= wa_max; ++wa) {
            if ((wa - loop_min_weight) % k_triple_coarse_step == 0) continue;
            int wb_min = std::max(loop_min_weight, te.wb - k_triple_coarse_step + 1);
            int wb_max = std::min(std::min(100 - wa - loop_min_weight, max_component_percent), te.wb + k_triple_coarse_step - 1);
            for (int wb = wb_min; wb <= wb_max; ++wb) {
                if ((wb - loop_min_weight) % k_triple_coarse_step == 0) continue;
                int wc = 100 - wa - wb;
                if (wc < loop_min_weight || wc > max_component_percent) continue;
                CIELab  blended = blend_weighted_lab_accurate(palette, {te.a, te.b, te.c}, {wa, wb, wc}, context);
                double  de2    = delta_e_lab(target_lab, blended);
                if (!best.valid || de2 + 1e-6 < best.delta_e) {
                    best.valid     = true;
                    best.component_a = te.a;
                    best.component_b = te.b;
                    best.mix_b_percent = wa + wb > 0 ? int(std::lround(100.0 * double(wb) / double(wa + wb))) : 50;
                    best.gradient_component_ids     = encode_gradient_ids({te.a, te.b, te.c});
                    best.gradient_component_weights = encode_gradient_weights({wa, wb, wc});
                    best.preview_color = context ? wxColour(blend_mixed_components({te.a, te.b, te.c}, {wa, wb, wc}, *context)) :
                                                   blend_multi_filament_mixer({palette[te.a - 1], palette[te.b - 1], palette[te.c - 1]},
                                                                              {double(wa), double(wb), double(wc)});
                    best.delta_e = de2;
                    best.manual_pattern.clear();
                }
            }
        }
    }

    // ---- final normalization: re-evaluate ΔE with consistent color_delta_e00 ----
    // Pair and triple search may use different evaluation paths (LUT vs on-the-fly
    // blend_multi_filament_mixer); re-evaluate both via the same pipeline for a fair
    // comparison, then prefer the simpler (pair) recipe when ΔE gain is negligible.
    if (best.valid)
        best.delta_e = color_delta_e00(target_color, best.preview_color);
    if (best_pair.valid) {
        best_pair.delta_e = color_delta_e00(target_color, best_pair.preview_color);
        // Pick the true winner under unified evaluation
        if (!best.valid || best_pair.delta_e + 1e-6 < best.delta_e)
            best = std::move(best_pair);
        // Prefer simpler recipe when multi-color ΔE advantage is imperceptible
        else if (!best.gradient_component_ids.empty() &&
                 best_pair.delta_e <= best.delta_e + 0.5)
            best = std::move(best_pair);
    }

    // Search four-component recipes with the same calibrated evaluator used
    // for cards. A coarse simplex scan followed by local refinement keeps the
    // dialog responsive without treating nonlinear KM mixtures as RGB averages.
    if (n >= 4 && context) {
        std::vector<unsigned int> quad_ids;
        std::vector<int>          quad_weights;
        double                    quad_error    = std::numeric_limits<double>::max();
        auto                      consider_quad = [&](const std::vector<unsigned int>& ids, const std::vector<int>& weights) {
            for (int weight : weights)
                if (weight < loop_min_weight || weight > max_component_percent)
                    return;
            const wxColour predicted(blend_mixed_components(ids, weights, *context));
            const double   error = color_delta_e00(target_color, predicted);
            if (error < quad_error) {
                quad_error   = error;
                quad_ids     = ids;
                quad_weights = weights;
            }
            const bool best_is_quad = MixedFilamentManager::decode_gradient_component_ids(best.gradient_component_ids).size() == 4;
            if (best.valid && error + (best_is_quad ? 1e-9 : 0.5) >= best.delta_e)
                return;
            best.valid                      = true;
            best.component_a                = ids[0];
            best.component_b                = ids[1];
            best.mix_b_percent              = 50;
            best.gradient_component_ids     = encode_gradient_ids(ids);
            best.gradient_component_weights = encode_gradient_weights(weights);
            best.manual_pattern.clear();
            best.preview_color = predicted;
            best.delta_e       = error;
        };
        for (unsigned int a = 1; a <= n; ++a)
            for (unsigned int b = a + 1; b <= n; ++b)
                for (unsigned int c = b + 1; c <= n; ++c)
                    for (unsigned int d = c + 1; d <= n; ++d) {
                        if (!compat[a - 1][b - 1] || !compat[a - 1][c - 1] || !compat[a - 1][d - 1] || !compat[b - 1][c - 1] ||
                            !compat[b - 1][d - 1] || !compat[c - 1][d - 1])
                            continue;
                        for (int wa = loop_min_weight; wa <= 100 - 3 * loop_min_weight; wa += 10)
                            for (int wb = loop_min_weight; wb <= 100 - wa - 2 * loop_min_weight; wb += 10)
                                for (int wc = loop_min_weight; wc <= 100 - wa - wb - loop_min_weight; wc += 10)
                                    consider_quad({a, b, c, d}, {wa, wb, wc, 100 - wa - wb - wc});
                    }
        for (const auto [radius, step] : {std::pair<int, int>{9, 3}, {2, 1}}) {
            if (quad_weights.size() != 4)
                break;
            const auto ids    = quad_ids;
            const auto center = quad_weights;
            for (int wa = center[0] - radius; wa <= center[0] + radius; wa += step)
                for (int wb = center[1] - radius; wb <= center[1] + radius; wb += step)
                    for (int wc = center[2] - radius; wc <= center[2] + radius; wc += step)
                        consider_quad(ids, {wa, wb, wc, 100 - wa - wb - wc});
        }
    }

    return best;
}

// Shared constants + helpers for Full Spectrum preset-name resolution. Kept in
// an anonymous namespace so the table is not visible outside this TU (these are
// pure implementation details of the two functions below).
namespace {
constexpr const char*  kFullSpectrumBase  = "Snapmaker PLA Full Spectrum @U1 ";
constexpr double       kFallbackNozzle    = 0.4;   // the only SKU shipped historically
constexpr double       kMinNozzle         = 0.05;  // matches build_mixed_filament_display_context

// Format a nozzle diameter the same way the preset JSON names do ("0.4", "0.2"):
// two decimals, trailing zeros and a dangling dot stripped.
std::string format_nozzle_label(double mm)
{
    std::string s = float_to_string_decimal_point(mm, 2);
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

// Read the current printer's nozzle_diameter from preset_bundle with the same
// null-check + kMinNozzle clamp as build_mixed_filament_display_context. Falls
// back to kFallbackNozzle when preset_bundle / the option is unavailable.
double current_nozzle_diameter()
{
    double nozzle = kFallbackNozzle;
    auto*  pb     = wxGetApp().preset_bundle;
    if (pb != nullptr) {
        if (const auto* opt = pb->printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter");
            opt != nullptr && !opt->values.empty()) {
            // (C) clamp to sane physical range -- matches build_mixed_filament_display_context
            nozzle = std::max(kMinNozzle, opt->values.front());
        }
    } else {
        BOOST_LOG_TRIVIAL(warning)
            << "full_spectrum nozzle resolution: preset_bundle null; falling back to "
            << kFullSpectrumBase << format_nozzle_label(kFallbackNozzle) << " nozzle";
    }
    return nozzle;
}
} // namespace

// Full Spectrum preset name, with nozzle diameter resolved from the current
// printer's nozzle_diameter (mirrors PresetComboBoxes.cpp's @U1 <nozzle> nozzle
// convention). Falls back to the canonical 0.4 SKU when no matching preset
// exists for the current nozzle. Follows the same preset_bundle-access pattern
// as build_mixed_filament_display_context below (null-check + warning log +
// std::max clamp) -- see the header doc for the UI-thread convention.
//
// NOTE: because this function falls back to the 0.4 name on a miss, its return
// value alone cannot tell you whether the *current* nozzle actually has a preset
// -- use full_spectrum_preset_exists_for_current_nozzle() for that.
std::string full_spectrum_preset_name()
{
    const double  nozzle    = current_nozzle_diameter();
    auto*         pb        = wxGetApp().preset_bundle;
    const std::string candidate = std::string(kFullSpectrumBase) + format_nozzle_label(nozzle) + " nozzle";

    // Candidate for the current nozzle; verify the preset actually exists.
    if (pb != nullptr && pb->filaments.find_preset(candidate) != nullptr)
        return candidate;

    // Fallback: the canonical 0.4 SKU (shipped today). If even that is missing
    // (profile not loaded), return the literal name so upstream fallback chains
    // (load_recommended_palette -> canonical palette) take over.
    return std::string(kFullSpectrumBase) + format_nozzle_label(kFallbackNozzle) + " nozzle";
}

// True iff a Full Spectrum preset exists for the printer's *current* nozzle
// diameter (no fallback). Used by the batch-match guard to decide whether
// Recommended mode is available, instead of hard-coding 0.4 mm: shipping a new
// nozzle variant (e.g. 0.2/0.6/0.8) just requires adding its preset JSON under
// resources/profiles/Snapmaker/filament/, and this returns true automatically.
bool full_spectrum_preset_exists_for_current_nozzle()
{
    const double     nozzle    = current_nozzle_diameter();
    auto*            pb        = wxGetApp().preset_bundle;
    const std::string candidate = std::string(kFullSpectrumBase) + format_nozzle_label(nozzle) + " nozzle";
    return pb != nullptr && pb->filaments.find_preset(candidate) != nullptr;
}

std::string find_selectable_full_spectrum_family_preset(const std::string& family_name)
{
    if (family_name.empty())
        return std::string();
    auto* pb = wxGetApp().preset_bundle;
    if (pb == nullptr)
        return std::string();

    // Scan by MATCH IDENTITY (GetFilamentMatchName strips the "<diameter> nozzle"
    // suffix), never by name composition: composing "family + nozzle + nozzle" would
    // re-encode the naming convention and inherit its case-sensitivity pitfalls
    // (see #742, the U1 preset filename case mismatch).
    // Normalize BOTH sides: FullSpectrumPaletteEntry::family_name comes verbatim from
    // filaments_colours.json ("... @U1"), which GetFilamentMatchName would strip from the
    // preset side ("... @U1 0.4 nozzle" -> "..."). Without this the raw-vs-normalized
    // comparison never matches and every family is reported as not configured (the
    // Confirm-time note in MixedFilamentBatchDialog fired unconditionally).
    const std::string family_match_name = GetFilamentMatchName(family_name);
    if (family_match_name.empty())
        return std::string();

    const double nozzle = current_nozzle_diameter();
    std::string fallback_sku;   // 0.4 SKU of the family, if present (selectable or not)
    std::string first_match;    // first visible+compatible match, lowest preference
    for (const Preset& preset : pb->filaments) {
        if (GetFilamentMatchName(preset.name) != family_match_name)
            continue;
        const bool selectable = preset.is_visible && preset.is_compatible;
        if (!selectable)
            continue;
        const bool current_nozzle = preset.name.find(format_nozzle_label(nozzle) + " nozzle") != std::string::npos;
        const bool fallback_nozzle = preset.name.find(format_nozzle_label(kFallbackNozzle) + " nozzle") != std::string::npos;
        if (current_nozzle)
            return preset.name;              // highest preference: current nozzle SKU
        if (fallback_nozzle)
            fallback_sku = preset.name;      // second preference: 0.4 SKU
        else if (first_match.empty())
            first_match = preset.name;       // lowest preference: any other SKU
    }
    if (!fallback_sku.empty())
        return fallback_sku;
    return first_match;
}

MixedFilamentDisplayContext build_mixed_filament_display_context(const std::vector<std::string>& physical_colors)
{
    MixedFilamentDisplayContext context;
    context.num_physical    = physical_colors.size();
    context.physical_colors = physical_colors;
    context.nozzle_diameters.assign(context.num_physical, 0.4);

    auto* preset_bundle = wxGetApp().preset_bundle;
    if (preset_bundle == nullptr)
        return context;

    DynamicPrintConfig* print_cfg = &preset_bundle->prints.get_edited_preset().config;
    if (const ConfigOptionFloats* opt = preset_bundle->printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter")) {
        const size_t opt_count = opt->values.size();
        if (opt_count > 0) {
            for (size_t i = 0; i < context.num_physical; ++i)
                context.nozzle_diameters[i] = std::max(0.05, opt->get_at(unsigned(std::min(i, opt_count - 1))));
        }
    }

    auto get_mixed_bool = [preset_bundle, print_cfg](const std::string& key, bool fallback) {
        if (const ConfigOptionBool* opt = preset_bundle->project_config.option<ConfigOptionBool>(key))
            return opt->value;
        if (const ConfigOptionInt* opt = preset_bundle->project_config.option<ConfigOptionInt>(key))
            return opt->value != 0;
        if (print_cfg != nullptr) {
            if (const ConfigOptionBool* opt = print_cfg->option<ConfigOptionBool>(key))
                return opt->value;
            if (const ConfigOptionInt* opt = print_cfg->option<ConfigOptionInt>(key))
                return opt->value != 0;
        }
        return fallback;
    };
    context.preview_settings       = mixed_filament_preview_settings(preset_bundle->project_config, print_cfg);
    const auto& printer_config     = preset_bundle->printers.get_edited_preset().config;
    context.preview_settings.nozzle_min_layer_heights.resize(context.num_physical);
    context.preview_settings.nozzle_max_layer_heights.resize(context.num_physical);
    for (size_t i = 0; i < context.num_physical; ++i) {
        context.preview_settings.nozzle_min_layer_heights[i] = Slicing::min_layer_height_from_nozzle(printer_config, int(i + 1));
        context.preview_settings.nozzle_max_layer_heights[i] = Slicing::max_layer_height_from_nozzle(printer_config, int(i + 1));
    }
    context.component_bias_enabled = get_mixed_bool("mixed_filament_component_bias_enabled", false);
    if (const auto* opt = preset_bundle->project_config.option<ConfigOptionFloats>("filament_transmission_distance"))
        context.physical_tds = opt->values;
    if (const auto* opt = preset_bundle->project_config.option<ConfigOptionStrings>("filament_full_spectrum_material_id")) {
        // A legacy ID and its short form must agree when matching slots by color.
        context.physical_material_ids.reserve(opt->values.size());
        for (const auto& id : opt->values)
            context.physical_material_ids.emplace_back(full_spectrum_ks_canonical_material_id(id));
    }
    MixedFilamentManager::set_color_engine(MixedFilamentColorEngine::FullSpectrumKSPairResidual);

    // A subset or a reordered palette must not inherit per-slot identities by index.
    if (const auto* project_colors = preset_bundle->project_config.option<ConfigOptionStrings>("filament_colour")) {
        if (project_colors->values != physical_colors) {
            const auto tds          = context.physical_tds;
            const auto material_ids = context.physical_material_ids;
            context.physical_tds.assign(physical_colors.size(), 0.0);
            context.physical_material_ids.assign(physical_colors.size(), "");
            for (size_t i = 0; i < physical_colors.size(); ++i) {
                bool matched = false;
                for (size_t j = 0; j < project_colors->values.size(); ++j) {
                    if (NormalizeFilamentHexColor(physical_colors[i]) != NormalizeFilamentHexColor(project_colors->values[j]))
                        continue;
                    const double td = j < tds.size() ? tds[j] : 0.0;
                    const std::string id = j < material_ids.size() ? material_ids[j] : std::string();
                    if (matched && (context.physical_tds[i] != td || context.physical_material_ids[i] != id)) {
                        // RGB alone cannot distinguish these materials. Avoid borrowing a calibration.
                        context.physical_tds[i] = 0.0;
                        context.physical_material_ids[i] = "unrecognized:ambiguous";
                        break;
                    }
                    context.physical_tds[i] = td;
                    context.physical_material_ids[i] = id;
                    matched = true;
                }
            }
        }
    }
    context.compatible_filaments                              = build_compatibility_matrix(context.num_physical);
    context.color_engine                                      = MixedFilamentManager::color_engine();
    std::atomic_store(&preview_color_context, std::make_shared<const MixedFilamentDisplayContext>(context));
    return context;
}

wxColour compute_color_match_recipe_display_color(const MixedColorMatchRecipeResult& recipe, const MixedFilamentDisplayContext& context)
{
    if (!recipe.valid)
        return recipe.preview_color.IsOk() ? recipe.preview_color : wxColour("#26A69A");

    MixedFilament entry;
    entry.component_a                = recipe.component_a;
    entry.component_b                = recipe.component_b;
    entry.mix_b_percent              = recipe.mix_b_percent;
    entry.manual_pattern             = recipe.manual_pattern;
    entry.gradient_component_ids     = recipe.gradient_component_ids;
    entry.gradient_component_weights = recipe.gradient_component_weights;
    entry.distribution_mode          = recipe.gradient_component_ids.empty() ? int(MixedFilament::Simple) : int(MixedFilament::LayerCycle);

    return parse_mixed_color(compute_mixed_filament_display_color(entry, context));
}

std::vector<int> decode_color_match_gradient_weights(const std::string& value, size_t expected_components)
{
    std::vector<int> weights;
    if (value.empty() || expected_components == 0)
        return weights;

    std::string token;
    for (const char ch : value) {
        if (ch >= '0' && ch <= '9') {
            token.push_back(ch);
            continue;
        }
        if (!token.empty()) {
            weights.emplace_back(std::max(0, std::atoi(token.c_str())));
            token.clear();
        }
    }
    if (!token.empty())
        weights.emplace_back(std::max(0, std::atoi(token.c_str())));
    if (weights.size() != expected_components)
        weights.clear();
    return weights;
}

MixedColorMatchRecipeResult build_pair_color_match_candidate(
    const std::vector<wxColour>& palette, unsigned int component_a, unsigned int component_b, int mix_b_percent, int min_component_percent)
{
    MixedColorMatchRecipeResult candidate;
    if (component_a == 0 || component_b == 0 || component_a == component_b)
        return candidate;
    if (component_a > palette.size() || component_b > palette.size())
        return candidate;
    if (!color_match_weights_within_range({100 - std::clamp(mix_b_percent, 0, 100), std::clamp(mix_b_percent, 0, 100)},
                                          min_component_percent))
        return candidate;

    candidate.valid         = true;
    candidate.component_a   = component_a;
    candidate.component_b   = component_b;
    candidate.mix_b_percent = std::clamp(mix_b_percent, 0, 100);
    candidate.preview_color = blend_pair_filament_mixer(palette[component_a - 1], palette[component_b - 1],
                                                        float(candidate.mix_b_percent) / 100.f);
    return candidate;
}

MixedColorMatchRecipeResult build_multi_color_match_candidate(const std::vector<wxColour>&     palette,
                                                              const std::vector<unsigned int>& ids,
                                                              const std::vector<int>&          weights,
                                                              int                              min_component_percent)
{
    MixedColorMatchRecipeResult candidate;
    if (ids.size() < 3 || ids.size() != weights.size())
        return candidate;
    if (!color_match_weights_within_range(weights, min_component_percent))
        return candidate;

    std::vector<std::pair<int, unsigned int>> weighted_ids;
    weighted_ids.reserve(ids.size());
    for (size_t idx = 0; idx < ids.size(); ++idx) {
        if (ids[idx] == 0 || ids[idx] > palette.size())
            return candidate;
        if (weights[idx] <= 0)
            continue;
        weighted_ids.emplace_back(weights[idx], ids[idx]);
    }
    if (weighted_ids.size() < 3)
        return candidate;

    std::sort(weighted_ids.begin(), weighted_ids.end(), [](const auto& lhs, const auto& rhs) {
        if (lhs.first != rhs.first)
            return lhs.first > rhs.first;
        return lhs.second < rhs.second;
    });

    std::vector<unsigned int> ordered_ids;
    std::vector<int>          ordered_weights;
    ordered_ids.reserve(weighted_ids.size());
    ordered_weights.reserve(weighted_ids.size());
    for (const auto& [weight, filament_id] : weighted_ids) {
        ordered_ids.emplace_back(filament_id);
        ordered_weights.emplace_back(weight);
    }

    const std::vector<unsigned int> sequence = build_color_match_sequence(ordered_ids, ordered_weights);
    if (sequence.empty())
        return candidate;

    candidate.valid             = true;
    candidate.component_a       = ordered_ids[0];
    candidate.component_b       = ordered_ids[1];
    const int pair_weight_total = ordered_weights[0] + ordered_weights[1];
    candidate.mix_b_percent     = pair_weight_total > 0 ?
                                      std::clamp(int(std::lround(100.0 * double(ordered_weights[1]) / double(pair_weight_total))), 0, 100) :
                                      50;
    candidate.gradient_component_ids = MixedFilamentManager::encode_gradient_component_ids(ordered_ids);
    {
        std::ostringstream weights_ss;
        for (size_t weight_idx = 0; weight_idx < ordered_weights.size(); ++weight_idx) {
            if (weight_idx > 0)
                weights_ss << '/';
            weights_ss << ordered_weights[weight_idx];
        }
        candidate.gradient_component_weights = weights_ss.str();
    }
    candidate.preview_color = blend_sequence_filament_mixer(palette, sequence);
    return candidate;
}

bool color_match_weights_within_range(const std::vector<int>& weights, int min_component_percent)
{
    if (min_component_percent <= 0)
        return true;

    const int min_allowed       = std::clamp(min_component_percent, 0, 50);
    int       active_components = 0;
    for (const int weight : weights) {
        if (weight <= 0)
            continue;
        ++active_components;
        if (weight < min_allowed)
            return false;
    }
    return active_components >= 2;
}

std::vector<unsigned int> build_color_match_sequence(const std::vector<unsigned int>& ids, const std::vector<int>& weights)
{
    if (ids.empty() || ids.size() != weights.size())
        return {};

    constexpr int k_max_cycle = 48;

    std::vector<unsigned int> filtered_ids;
    std::vector<int>          counts;
    filtered_ids.reserve(ids.size());
    counts.reserve(weights.size());
    for (size_t idx = 0; idx < ids.size(); ++idx) {
        const int weight = std::max(0, weights[idx]);
        if (weight <= 0)
            continue;
        filtered_ids.emplace_back(ids[idx]);
        counts.emplace_back(std::max(1, int(std::round((double(weight) / 100.0) * k_max_cycle))));
    }

    if (filtered_ids.empty())
        return {};

    int cycle = std::accumulate(counts.begin(), counts.end(), 0);
    while (cycle > k_max_cycle) {
        auto it = std::max_element(counts.begin(), counts.end());
        if (it == counts.end() || *it <= 1)
            break;
        --(*it);
        --cycle;
    }

    if (cycle <= 0)
        return {};

    std::vector<unsigned int> sequence;
    sequence.reserve(size_t(cycle));
    std::vector<int> emitted(counts.size(), 0);
    for (int pos = 0; pos < cycle; ++pos) {
        size_t best_idx   = 0;
        double best_score = -1e9;
        for (size_t idx = 0; idx < counts.size(); ++idx) {
            const double target = double((pos + 1) * counts[idx]) / double(std::max(1, cycle));
            const double score  = target - double(emitted[idx]);
            if (score > best_score) {
                best_score = score;
                best_idx   = idx;
            }
        }
        ++emitted[best_idx];
        sequence.emplace_back(filtered_ids[best_idx]);
    }

    return sequence;
}

wxColour blend_sequence_filament_mixer(const std::vector<wxColour>& palette, const std::vector<unsigned int>& sequence)
{
    if (palette.empty() || sequence.empty())
        return wxColour("#26A69A");

    std::vector<int> counts(palette.size() + 1, 0);
    for (const unsigned int filament_id : sequence) {
        if (filament_id == 0 || filament_id > palette.size())
            continue;
        ++counts[filament_id];
    }

    std::vector<wxColour> colors;
    std::vector<double>   weights;
    colors.reserve(palette.size());
    weights.reserve(palette.size());
    for (size_t filament_id = 1; filament_id <= palette.size(); ++filament_id) {
        if (counts[filament_id] <= 0)
            continue;
        colors.emplace_back(palette[filament_id - 1]);
        weights.emplace_back(double(counts[filament_id]));
    }

    return blend_multi_filament_mixer(colors, weights);
}

// ---------------------------------------------------------------------------
// Material compatibility
// ---------------------------------------------------------------------------

enum class FilamentCategory : uint8_t {
    PLA, PETG, TPU, PET, ABS, ASA, PC, PA, SUPPORT,
    UNKNOWN
};

static constexpr const char* k_category_names[] = {
    "PLA", "PETG", "TPU", "PET", "ABS", "ASA", "PC", "PA", "SUPPORT"
};
static constexpr size_t k_category_count = sizeof(k_category_names) / sizeof(k_category_names[0]);
// Matrix dimension covers all valid categories + UNKNOWN sentinel
static constexpr size_t k_compat_dim = static_cast<size_t>(FilamentCategory::UNKNOWN) + 1;

static FilamentCategory filament_category_from_name(const std::string& name)
{
    for (size_t i = 0; i < k_category_count; ++i) {
        if (name == k_category_names[i])
            return static_cast<FilamentCategory>(i);
    }
    return FilamentCategory::UNKNOWN;
}

// 2D compatibility matrix. Dimension is tied to the enum so adding a category
// to FilamentCategory automatically grows the table.
static std::vector<std::vector<bool>> s_compat;
// atomic, not plain bool: the unlocked first read below and the locked write in
// load_filament_compatibility() would otherwise be a data race (classic non-atomic
// double-checked locking). acquire/release is sufficient — the mutex inside provides
// the heavy lifting; this flag only needs to publish "already loaded" without a race.
static std::atomic<bool>              s_compat_loaded{false};
static std::mutex                     s_compat_mutex;

static void load_filament_compatibility()
{
    if (s_compat_loaded.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(s_compat_mutex);
    if (s_compat_loaded.load(std::memory_order_acquire)) return;

    // Default: each category compatible only with itself
    s_compat.assign(k_compat_dim, std::vector<bool>(k_compat_dim, false));
    for (size_t i = 0; i < k_category_count; ++i)
        s_compat[i][i] = true;

    try {
        // Prefer user data dir (where PresetUpdater deploys updates), fall back to bundled resources
        const boost::filesystem::path user_path = (boost::filesystem::path(Slic3r::data_dir()) / PRESET_SYSTEM_DIR
                                                    / SnapmakerRuleVendorBundle / "filament"
                                                    / "filament_compatibility.json").make_preferred();
        const boost::filesystem::path rsrc_path = (boost::filesystem::path(Slic3r::resources_dir()) / "profiles"
                                                    / SnapmakerRuleVendorBundle / "filament"
                                                    / "filament_compatibility.json").make_preferred();
        const std::string path = (boost::filesystem::exists(user_path) ? user_path : rsrc_path).string();

        std::ifstream ifs(path);
        if (!ifs.is_open()) {
            BOOST_LOG_TRIVIAL(error) << "Failed to open filament compatibility config: " << path;
            return;
        }
        nlohmann::json j;
        ifs >> j;

        if (!j.contains("compatibility")) {
            BOOST_LOG_TRIVIAL(error) << "Missing 'compatibility' key in " << path;
            return;
        }

        for (auto& [cat_a_str, partner_list] : j["compatibility"].items()) {
            FilamentCategory cat_a = filament_category_from_name(cat_a_str);
            if (cat_a == FilamentCategory::UNKNOWN) {
                BOOST_LOG_TRIVIAL(warning) << "Unknown category '" << cat_a_str << "' in compatibility config";
                continue;
            }

            if (!partner_list.is_array()) {
                BOOST_LOG_TRIVIAL(warning) << "Expected array for category '" << cat_a_str << "'";
                continue;
            }

            for (auto& cat_b_val : partner_list) {
                const std::string cat_b_str = cat_b_val.get<std::string>();
                FilamentCategory   cat_b     = filament_category_from_name(cat_b_str);
                if (cat_b == FilamentCategory::UNKNOWN) {
                    BOOST_LOG_TRIVIAL(warning) << "Unknown category '" << cat_b_str << "' in compatibility config";
                    continue;
                }
                s_compat[static_cast<size_t>(cat_a)][static_cast<size_t>(cat_b)] = true;
                s_compat[static_cast<size_t>(cat_b)][static_cast<size_t>(cat_a)] = true;
            }
        }
        s_compat_loaded.store(true, std::memory_order_release);
        BOOST_LOG_TRIVIAL(info) << "Loaded filament compatibility matrix from " << path;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Failed to parse filament compatibility config: " << e.what();
    }
}

static bool is_category_compatible(FilamentCategory a, FilamentCategory b)
{
    return s_compat[static_cast<size_t>(a)][static_cast<size_t>(b)];
}

struct ResolvedFilamentCategory {
    unsigned int     filament_id;
    FilamentCategory category;
    std::string      type;
};

static bool is_resolved_filament_compatible(const ResolvedFilamentCategory& a, const ResolvedFilamentCategory& b)
{
    if (a.category == FilamentCategory::SUPPORT && b.category == FilamentCategory::SUPPORT)
        return support_filament_types_compatible(a.type, b.type);
    return is_category_compatible(a.category, b.category);
}

static FilamentCategory get_filament_category(const std::string& filament_type);
static std::string      normalize_filament_type(const std::string& type);

// Resolves a set of 0-based filament IDs into their (id, category) pairs.
// Skips IDs that cannot be resolved (out of range, missing preset, missing type).
// Caller must have called load_filament_compatibility() first.
static std::vector<ResolvedFilamentCategory> resolve_filament_categories(
    const std::vector<unsigned int>& filament_ids,
    PresetBundle*                    preset_bundle)
{
    std::vector<ResolvedFilamentCategory> result;
    if (!preset_bundle) return result;

    const auto& filament_presets = preset_bundle->filament_presets;
    result.reserve(filament_ids.size());

    for (unsigned int id : filament_ids) {
        if (id >= filament_presets.size()) continue;
        const Preset* preset = preset_bundle->filaments.find_preset(filament_presets[id]);
        if (!preset) continue;
        auto* type_opt = dynamic_cast<const ConfigOptionStrings*>(preset->config.option("filament_type"));
        if (!type_opt || type_opt->values.empty()) continue;

        const std::string filament_type = normalize_filament_type(type_opt->values[0]);
        const SupportFilamentKind support_kind = classify_support_filament(preset->config);
        // A support preset is a support material even when its filament_type is
        // not in the category map. Keep support/model pairs incompatible, and let
        // support/support pairs be checked by exact filament type below.
        FilamentCategory cat = support_kind == SupportFilamentKind::None ?
            get_filament_category(filament_type) :
            FilamentCategory::SUPPORT;
        result.push_back({id, cat, filament_type});
    }
    return result;
}

// Hardcoded filament_type → category. New filament types should be added here.
static const std::unordered_map<std::string, FilamentCategory>& filament_type_category_map()
{
    static const std::unordered_map<std::string, FilamentCategory> m = {
        // PLA family — from classification table
        {"PLA", FilamentCategory::PLA}, {"PLA-CF", FilamentCategory::PLA},
        // ABS
        {"ABS", FilamentCategory::ABS},
        // ASA
        {"ASA", FilamentCategory::ASA},
        // PETG family — from classification table
        {"PETG", FilamentCategory::PETG}, {"PETG-CF", FilamentCategory::PETG}, {"PCTG", FilamentCategory::PETG},
        // TPU
        {"TPU", FilamentCategory::TPU},
        // PET — from compatibility matrix
        {"PET", FilamentCategory::PET},
        // PA
        {"PA", FilamentCategory::PA}, {"PA-CF", FilamentCategory::PA},
        // PC
        {"PC", FilamentCategory::PC},
        // Support materials — from classification table
        {"BVOH", FilamentCategory::SUPPORT}, {"PVA", FilamentCategory::SUPPORT},
    };
    return m;
}

static std::string normalize_filament_type(const std::string& type)
{
    std::string normalized = type;
    size_t start = normalized.find_first_not_of(" \t\r\n");
    size_t end   = normalized.find_last_not_of(" \t\r\n");
    if (start != std::string::npos && end != std::string::npos)
        normalized = normalized.substr(start, end - start + 1);
    // toupper from <cctype> requires an argument in [0, UCHAR_MAX] or EOF; passing a
    // negative char (signed byte >= 0x80, e.g. a non-ASCII filament_type) is UB. The lambda
    // forces the unsigned char conversion the C API expects.
    std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                   [](unsigned char c) { return std::toupper(c); });
    return normalized;
}

static FilamentCategory get_filament_category(const std::string& filament_type)
{
    const std::string normalized = normalize_filament_type(filament_type);
    const auto&       m          = filament_type_category_map();
    auto              it         = m.find(normalized);
    if (it != m.end()) return it->second;
    return FilamentCategory::UNKNOWN;
}

bool is_filament_compatible(const std::vector<unsigned int>& filament_ids)
{
    if (filament_ids.size() <= 1) return true;

    load_filament_compatibility();

    PresetBundle* preset_bundle = wxGetApp().preset_bundle;
    if (!preset_bundle) {
        BOOST_LOG_TRIVIAL(error) << "PresetBundle is null in filament compatibility check";
        return false;
    }

    auto resolved = resolve_filament_categories(filament_ids, preset_bundle);

    for (const auto& r : resolved) {
        if (r.category == FilamentCategory::UNKNOWN) {
            BOOST_LOG_TRIVIAL(info) << "Filament type at index " << r.filament_id
                                    << " not in compatibility table, treating as incompatible";
            return false;
        }
    }

    if (resolved.size() <= 1) return true;

    for (size_t i = 0; i < resolved.size(); ++i) {
        for (size_t j = i + 1; j < resolved.size(); ++j) {
            if (!is_resolved_filament_compatible(resolved[i], resolved[j])) {
                BOOST_LOG_TRIVIAL(info) << "Incompatible filament categories: '"
                                        << k_category_names[static_cast<size_t>(resolved[i].category)]
                                        << "' vs '"
                                        << k_category_names[static_cast<size_t>(resolved[j].category)] << "'";
                return false;
            }
        }
    }

    return true;
}

bool is_filament_compatible(const MixedFilament& mf)
{
    std::vector<unsigned int> fids;

    if (!mf.manual_pattern.empty()) {
        // Cycle / pattern mode: the pattern tokens encode all participating
        // filaments. component_a / component_b are not added separately —
        // in cycle mode they are hardcoded to 1 and 2 and would introduce
        // phantom filaments into the compatibility check.
        const std::string norm = MixedFilamentManager::normalize_manual_pattern(mf.manual_pattern);
        if (norm.empty()) {
            BOOST_LOG_TRIVIAL(warning)
                << "Mixed filament compatibility: manual_pattern '"
                << mf.manual_pattern << "' normalized to empty, malformed pattern";
            return false;
        }

        PresetBundle* preset_bundle = wxGetApp().preset_bundle;
        if (!preset_bundle || preset_bundle->filament_presets.empty()) {
            BOOST_LOG_TRIVIAL(error)
                << "Mixed filament compatibility: PresetBundle is "
                << (preset_bundle ? "empty (no filament presets)" : "null")
                << ", cannot resolve pattern '" << mf.manual_pattern << "'";
            return false;
        }

        const size_t num_physical = preset_bundle->filament_presets.size();
        const auto groups = MixedFilamentManager::split_pattern_groups(norm);
        for (const auto& group : groups) {
            const auto tokens = MixedFilamentManager::split_pattern_group_to_tokens(group, num_physical);
            for (const auto& token : tokens) {
                const unsigned int eid = MixedFilamentManager::physical_filament_from_token(token, mf, num_physical);
                if (eid >= 1 && eid <= num_physical)
                    fids.push_back(eid - 1);
            }
        }
    } else {
        if (mf.component_a >= 1) fids.push_back(mf.component_a - 1);
        if (mf.component_b >= 1) fids.push_back(mf.component_b - 1);
        if (!mf.gradient_component_ids.empty()) {
            for (unsigned int fid : MixedFilamentManager::decode_gradient_component_ids(mf.gradient_component_ids))
                if (fid >= 1) fids.push_back(fid - 1);
        }
    }

    if (fids.empty()) {
        BOOST_LOG_TRIVIAL(warning)
            << "Mixed filament compatibility: no valid filament IDs extracted"
            << " (component_a=" << mf.component_a
            << ", component_b=" << mf.component_b
            << ", manual_pattern='" << mf.manual_pattern
            << "', gradient_component_ids='" << mf.gradient_component_ids << "')"
            << " — treating as incompatible";
        return false;
    }

    return is_filament_compatible(fids);
}

std::optional<std::pair<unsigned int, unsigned int>> find_incompatible_filament_pair(const std::vector<unsigned int>& filament_ids)
{
    if (filament_ids.size() <= 1) return std::nullopt;

    load_filament_compatibility();

    PresetBundle* preset_bundle = wxGetApp().preset_bundle;
    if (!preset_bundle) {
        BOOST_LOG_TRIVIAL(error) << "PresetBundle is null in filament incompatibility search";
        return std::nullopt;
    }

    auto resolved = resolve_filament_categories(filament_ids, preset_bundle);

    // Treat UNKNOWN filament types as incompatible, consistent with is_filament_compatible().
    for (const auto& r : resolved) {
        if (r.category == FilamentCategory::UNKNOWN) {
            BOOST_LOG_TRIVIAL(info) << "Filament type at index " << r.filament_id
                                    << " not in compatibility table, treating as incompatible";
            // Return this UNKNOWN paired with the first other resolved filament.
            for (const auto& other : resolved) {
                if (other.filament_id != r.filament_id)
                    return std::make_pair(r.filament_id + 1, other.filament_id + 1);
            }
        }
    }

    if (resolved.size() <= 1) return std::nullopt;

    for (size_t i = 0; i < resolved.size(); ++i) {
        for (size_t j = i + 1; j < resolved.size(); ++j) {
            if (!is_resolved_filament_compatible(resolved[i], resolved[j]))
                return std::make_pair(
                    resolved[i].filament_id + 1,
                    resolved[j].filament_id + 1);
        }
    }

    return std::nullopt;
}

CyclePatternParseResult parse_cycle_pattern(const std::string& normalized_pattern, int num_physical)
{
    CyclePatternParseResult result;
    if (normalized_pattern.empty() || num_physical <= 0) return result;

    const auto groups = MixedFilamentManager::split_pattern_groups(normalized_pattern);
    for (const auto& group : groups) {
        const auto tokens = MixedFilamentManager::split_pattern_group_to_tokens(group, num_physical);
        for (const auto& token : tokens) {
            ++result.total_tokens;
            char* end = nullptr;
            unsigned long id = std::strtoul(token.c_str(), &end, 10);
            if (!end || *end != '\0') {
                if (result.invalid_token.empty()) result.invalid_token = token;
                continue;
            }
            if (id < 1 || id > (unsigned long)num_physical) {
                if (result.invalid_id == 0) result.invalid_id = (unsigned int)id;
                continue;
            }
            result.ids.push_back((unsigned int)id);
        }
    }
    return result;
}

std::string summarize_cycle_pattern_text(const std::string& normalized_pattern,
                                         const MixedFilament& entry,
                                         int num_physical)
{
    if (normalized_pattern.empty() || num_physical <= 0)
        return {};

    const auto groups = MixedFilamentManager::split_pattern_groups(normalized_pattern);
    if (groups.empty())
        return {};

    std::map<unsigned int, int> counts;
    int                         total = 0;
    for (const auto& group : groups) {
        const auto tokens = MixedFilamentManager::split_pattern_group_to_tokens(group, num_physical);
        for (const auto& token : tokens) {
            unsigned int eid = MixedFilamentManager::physical_filament_from_token(token, entry, num_physical);
            if (eid >= 1 && eid <= static_cast<unsigned>(num_physical)) {
                counts[eid]++;
                total++;
            }
        }
    }

    if (total <= 0 || counts.empty())
        return {};

    std::vector<std::pair<unsigned int, int>> sorted(counts.begin(), counts.end());
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    // Compute floor percentages; distribute remainder via largest remainders.
    std::vector<int> pcts(sorted.size());
    int              sum_pct = 0;
    for (size_t i = 0; i < sorted.size(); ++i) {
        pcts[i]  = int((static_cast<long long>(sorted[i].second) * 100) / total);
        sum_pct += pcts[i];
    }

    if (sum_pct < 100) {
        // Remainder indexed by original position, value = count * 100 % total
        std::vector<std::pair<size_t, int>> rem;
        rem.reserve(sorted.size());
        for (size_t i = 0; i < sorted.size(); ++i)
            rem.emplace_back(i, int((static_cast<long long>(sorted[i].second) * 100) % total));
        // Sort descending by remainder, then by original index for stability
        std::sort(rem.begin(), rem.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second) return a.second > b.second;
            return a.first < b.first;
        });
        for (int extra = 100 - sum_pct; extra > 0; --extra) {
            pcts[rem.front().first]++;
            rem.erase(rem.begin());
        }
    }

    std::ostringstream out;
    for (size_t i = 0; i < sorted.size(); ++i) {
        if (i > 0)
            out << '+';
        out << 'F' << sorted[i].first << ' ' << pcts[i] << '%';
    }
    return out.str();
}

// ---- Batch Match Mapping ----

std::vector<ModelColorEntry> extract_model_colors(const Print& print)
{
    std::vector<ModelColorEntry> colors;
    // Volume extruder ids cover physical slots and virtual mixed recipes.
    static constexpr int    MAX_EXTRUDER_ID = int((int(Slic3r::EnforcerBlockerType::ExtruderMax)+1));
    static constexpr size_t MAX_COLORS      = (int(Slic3r::EnforcerBlockerType::ExtruderMax)+1);

    auto& filament_colours = print.config().filament_colour.values;

    // Also read mixed-filament display colors for virtual ID lookup.
    // NOTE: Do NOT bind a reference via a ternary with a temporary on one branch —
    // the temporary would be destroyed at the end of the full expression, leaving
    // a dangling reference (use-after-scope UB). Use the raw pointer and null-check
    // it only at the virtual-lookup call site; the physical-colour path does not
    // depend on preset_bundle at all.
    auto* pb = wxGetApp().preset_bundle;
    // Log the null-preset_bundle condition ONCE here (not per virtual-ID iteration
    // inside the loop below) — otherwise a model with N virtual-painted faces would
    // emit N identical warnings. pb is loop-invariant, so the inner check can stay
    // a silent `continue`.
    if (pb == nullptr) {
        BOOST_LOG_TRIVIAL(warning)
            << "extract_model_colors: preset_bundle null; virtual filament colors will be skipped";
    }

    for (const PrintObject* obj : print.objects()) {
        if (!obj) continue;
        const ModelObject* model_obj = obj->model_object();
        if (!model_obj) continue;

        for (const ModelVolume* vol : model_obj->volumes) {
            if (!vol || vol->type() != ModelVolumeType::MODEL_PART) continue;

            for (int eid : vol->get_extruders()) {
                if (eid < 1 || eid > MAX_EXTRUDER_ID) continue;
                size_t idx = size_t(eid - 1);

                std::string color_hex;
                if (idx < filament_colours.size()) {
                    // Physical filament color
                    color_hex = filament_colours[idx];
                } else {
                    // Virtual mixed filament — look up its display_color.
                    // pb null is already logged once above the loop; skip silently here.
                    if (pb == nullptr) {
                        continue;
                    }
                    const MixedFilament* mf = MIXED_FS.mixed_filament_from_id(
                        static_cast<unsigned int>(eid), filament_colours.size());
                    if (mf && !mf->display_color.empty())
                        color_hex = mf->display_color;
                }
                if (color_hex.empty()) continue;

                wxColour c;
                if (!try_parse_color_match_hex(color_hex, c)) {
                    BOOST_LOG_TRIVIAL(warning)
                        << "extract_model_colors: invalid color for extruder "
                        << eid << " = '" << color_hex << "', skipping";
                    continue;
                }

                // Deduplicate by NORMALIZED hex value — same RGB written differently
                // (e.g. "#ff0000" vs "#FF0000", "FF0000" vs "#FF0000", or alpha variants
                // "#RRGGBBAA" vs "#RRGGBB") must collapse to one entry. Comparing raw
                // strings would double-count such colors and waste virtual slots. Mirrors
                // the normalized dedup in build_color_match_presets (line ~213). The
                // stored hex_value keeps its original form for display.
                const std::string color_key = normalize_color_match_hex(color_hex).ToStdString();
                auto it = std::find_if(colors.begin(), colors.end(),
                    [&](const ModelColorEntry& e) {
                        return normalize_color_match_hex(e.hex_value).ToStdString() == color_key;
                    });
                if (it != colors.end()) {
                    it->extruder_ids.push_back(static_cast<unsigned int>(eid));
                    continue;
                }

                colors.push_back({
                    static_cast<unsigned int>(colors.size() + 1),
                    c,
                    color_hex,
                    {static_cast<unsigned int>(eid)}
                });
            }
        }
    }

    if (colors.size() > MAX_COLORS) {
        BOOST_LOG_TRIVIAL(warning)
            << "extract_model_colors: truncating " << colors.size() << " colors to " << MAX_COLORS;
        colors.resize(MAX_COLORS);
    }

    BOOST_LOG_TRIVIAL(info)
        << "extract_model_colors: extracted " << colors.size() << " unique model colors";
    return colors;
}

// ---- Batch Match Algorithm ----

#if 0 // Dead code — no deduplication is performed (explicit policy since phase2)
std::vector<ColorMappingEntry> deduplicate_batch_mappings(
    const std::vector<ColorMappingEntry>& raw_mappings,
    double                                 merge_threshold)
{
    if (merge_threshold <= 0.0 || merge_threshold > 100.0) {
        BOOST_LOG_TRIVIAL(warning)
            << "deduplicate_batch_mappings: invalid threshold " << merge_threshold
            << ", returning unmodified";
        return raw_mappings;
    }
    std::vector<ColorMappingEntry> result;

    for (const auto& mapping : raw_mappings) {
        bool merged = false;
        for (auto& existing : result) {
            if (color_delta_e00(existing.matched_color, mapping.matched_color) < merge_threshold) {
                existing.merged_model_indices.push_back(mapping.model_color_index);
                existing.source_extruder_ids.insert(
                    existing.source_extruder_ids.end(),
                    mapping.source_extruder_ids.begin(),
                    mapping.source_extruder_ids.end());
                merged = true;
                break;
            }
        }
        if (!merged) {
            result.push_back(mapping);
        }
    }
    BOOST_LOG_TRIVIAL(debug)
        << "deduplicate_batch_mappings: " << raw_mappings.size()
        << " -> " << result.size() << " (threshold DeltaE<" << merge_threshold << ")";
    return result;
}
#endif // 0

void assign_batch_virtual_filament_ids(
    BatchMatchResult& result,
    size_t             num_physical,
    size_t             existing_mixed_count)
{
    if (num_physical < 1) {
        BOOST_LOG_TRIVIAL(error)
            << "assign_batch_virtual_filament_ids: invalid num_physical=" << num_physical;
        return;
    }
    unsigned int next_virtual_id = static_cast<unsigned int>(num_physical + existing_mixed_count + 1);

    for (auto& mapping : result.mappings) {
        if (mapping.is_pure_recipe) {
            if (mapping.recipe.component_a < 1 || mapping.recipe.component_a > num_physical) {
                BOOST_LOG_TRIVIAL(warning)
                    << "assign_batch_virtual_filament_ids: component_a="
                    << mapping.recipe.component_a << " out of range [1," << num_physical
                    << "], treating as mixed";
                mapping.target_filament_id = next_virtual_id++;
                continue;
            }
            mapping.target_filament_id = mapping.recipe.component_a;
        } else {
            mapping.target_filament_id = next_virtual_id++;
        }
    }
}

std::vector<ColorMappingEntry> merge_duplicate_recipe_mappings(
    const std::vector<ColorMappingEntry>& mappings)
{
    if (mappings.size() < 2) return mappings;

    // Fingerprint: the recipe fields that define which physical filaments are mixed and in
    // what ratio. Two recipes with the same fingerprint produce the same blend, so they must
    // share one virtual slot. Derived fields (preview_color, delta_e, display_color) are
    // excluded — they are deterministic functions of the identity fields.
    auto fingerprint = [](const MixedColorMatchRecipeResult& r) {
        std::ostringstream oss;
        // Use '|' as a field separator so (a=1,b=12) != (a=11,b=2); the ints alone would
        // collide if concatenated without a delimiter.
        oss << r.component_a << '|' << r.component_b << '|' << r.mix_b_percent << '|'
            << r.manual_pattern << '|' << r.gradient_component_ids << '|'
            << r.gradient_component_weights;
        return oss.str();
    };

    std::vector<ColorMappingEntry> result;
    result.reserve(mappings.size());
    // recipe fingerprint → index into result. Only non-pure mappings are tracked: pure
    // recipes target existing physical IDs and never allocate a new slot, so deduping them
    // is both unnecessary and semantically wrong (two pure recipes hitting the same physical
    // is the normal, expected case — they share the ID already).
    std::unordered_map<std::string, size_t> seen;

    for (const ColorMappingEntry& m : mappings) {
        if (m.is_pure_recipe) {
            result.push_back(m);
            continue;
        }
        const std::string key = fingerprint(m.recipe);
        auto it = seen.find(key);
        if (it != seen.end()) {
            // Merge into the first occurrence: union source_extruder_ids (so apply still
            // remaps every source extruder to this target) and accumulate merged_model_indices
            // for traceability. The survivor keeps its own target_filament_id — the merged-in
            // mapping's target is discarded (it was a duplicate slot allocation).
            ColorMappingEntry& survivor = result[it->second];
            survivor.source_extruder_ids.insert(survivor.source_extruder_ids.end(),
                                                m.source_extruder_ids.begin(),
                                                m.source_extruder_ids.end());
            survivor.merged_model_indices.insert(survivor.merged_model_indices.end(),
                                                 m.merged_model_indices.begin(),
                                                 m.merged_model_indices.end());
        } else {
            seen.emplace(key, result.size());
            result.push_back(m);
        }
    }

    // The merge above unions source_extruder_ids / merged_model_indices by appending.
    // The two are normally disjoint across merged mappings (extract_model_colors
    // aggregates extruders by unique color), but sort+unique defensively so
    // survivor.source_extruder_ids stays idempotent for apply_batch_match_to_model
    // (unordered_map) and merged_model_indices doesn't double-count in traceability.
    // Only runs when a merge actually happened; the common no-merge path is untouched.
    if (result.size() != mappings.size()) {
        for (ColorMappingEntry& e : result) {
            if (e.is_pure_recipe) continue;
            std::sort(e.source_extruder_ids.begin(), e.source_extruder_ids.end());
            e.source_extruder_ids.erase(
                std::unique(e.source_extruder_ids.begin(), e.source_extruder_ids.end()),
                e.source_extruder_ids.end());
            std::sort(e.merged_model_indices.begin(), e.merged_model_indices.end());
            e.merged_model_indices.erase(
                std::unique(e.merged_model_indices.begin(), e.merged_model_indices.end()),
                e.merged_model_indices.end());
        }
    }

    if (result.size() != mappings.size()) {
        BOOST_LOG_TRIVIAL(info)
            << "merge_duplicate_recipe_mappings: " << mappings.size()
            << " -> " << result.size() << " (merged " << (mappings.size() - result.size())
            << " duplicate recipe mappings)";
    }
    return result;
}

BatchMatchResult batch_match_model_colors(const std::vector<ModelColorEntry>& model_colors,
                                          const std::vector<std::string>&     physical_colors,
                                          int                                 min_component_percent,
                                          int                                 max_component_percent,
                                          std::shared_ptr<std::atomic<bool>>  cancel_token,
                                          std::function<void(int, int)>       progress_callback,
                                          bool                                check_compatible,
                                          const MixedFilamentDisplayContext*  context)
{
    BatchMatchResult result;
    result.success = true;

    if (min_component_percent < 0 || min_component_percent > 50) {
        result.success = false;
        result.error_message = "min_component_percent must be in [0, 50]";
        return result;
    }
    // Symmetric with build_best_color_match_recipe's max check (see line ~375). Without this,
    // an out-of-range max would be forwarded per-recipe and silently rejected by the inner
    // function, surfacing to the user as the misleading "No valid recipes found" instead of
    // a parameter error.
    if (max_component_percent < 50 || max_component_percent > 100) {
        result.success = false;
        result.error_message = "max_component_percent must be in [50, 100]";
        return result;
    }
    if (model_colors.empty()) {
        result.success = false;
        result.error_message = "No model colors to match";
        return result;
    }
    if (physical_colors.size() < 2) {
        result.success = false;
        result.error_message = "Need at least 2 physical filaments";
        return result;
    }

    const int total_count = static_cast<int>(model_colors.size());
    for (size_t i = 0; i < model_colors.size(); ++i) {
        if (cancel_token && cancel_token->load()) {
            // User cancellation (Stop Matching) — not an error. error_message is intentionally
            // empty: handle_batch_match_result treats error_code==2 as a silent rollback and
            // never displays it. See BatchMatchResult.error_code docs.
            result.success    = false;
            result.error_code = 2;
            return result;
        }

        const auto& entry = model_colors[i];
        MixedColorMatchRecipeResult recipe = build_best_color_match_recipe(physical_colors, entry.color, min_component_percent,
                                                                           max_component_percent, check_compatible, context);

        if (!recipe.valid) {
            BOOST_LOG_TRIVIAL(warning)
                << "batch_match: no valid recipe for color " << entry.color_index
                << " (" << entry.hex_value << ")";
            continue;
        }

        ColorMappingEntry mapping;
        mapping.model_color_index   = entry.color_index;
        mapping.source_color         = entry.color;
        mapping.recipe               = recipe;
        mapping.delta_e              = recipe.delta_e;
        mapping.matched_color        = recipe.preview_color;
        mapping.is_pure_recipe       = (recipe.mix_b_percent == 0);
        mapping.pure_delta_e         = recipe.delta_e;
        mapping.merged_model_indices = {entry.color_index};
        mapping.source_extruder_ids  = entry.extruder_ids;
        result.mappings.push_back(mapping);

        if (progress_callback)
            progress_callback(static_cast<int>(i) + 1, total_count);
    }

    if (result.mappings.empty()) {
        result.success = false;
        result.error_message = "No valid recipes found for any model color";
        result.error_code = 1;
        return result;
    }

    // Each model color always gets its own mapping entry — no deduplication.
    // Merging by matched_color would lose distinct model-source colors whose
    // recipes happen to produce similar output shades.

    double sum_de = 0.0;
    for (const auto& m : result.mappings)
        sum_de += m.delta_e;
    result.avg_delta_e = sum_de / double(result.mappings.size());

    result.selected_physical_ids.clear();
    for (size_t i = 1; i <= physical_colors.size(); ++i)
        result.selected_physical_ids.push_back(static_cast<unsigned int>(i));

    BOOST_LOG_TRIVIAL(info)
        << "batch_match: " << total_count << " model colors -> "
        << result.mappings.size() << " unique recipes, avg DeltaE=" << result.avg_delta_e;
    return result;
}

void populate_mixed_filaments_from_mappings(
    BatchMatchResult&                           result,
    const MixedFilamentDisplayContext&          context)
{
    result.mixed_filaments.clear();

    for (const auto& mapping : result.mappings) {
        if (mapping.is_pure_recipe) continue;

        MixedFilament mf;
        mf.component_a    = mapping.recipe.component_a;
        mf.component_b    = mapping.recipe.component_b;
        mf.mix_b_percent  = mapping.recipe.mix_b_percent;
        mf.manual_pattern = mapping.recipe.manual_pattern;
        mf.stable_id      = 0; // filled by add_batch_custom_filaments
        mf.ratio_a        = 1;
        mf.ratio_b        = 1;
        mf.gradient_component_ids     = mapping.recipe.gradient_component_ids;
        mf.gradient_component_weights = mapping.recipe.gradient_component_weights;
        // 4-color matches are stored as cycle rows (weights -> manual pattern),
        // mirroring add_batch_custom_filaments.
        const size_t component_count = mf.gradient_component_ids.empty()
            ? 2u : MixedFilamentManager::decode_gradient_component_ids(mf.gradient_component_ids).size();
        if (component_count >= 4 && mf.manual_pattern.empty()) {
            const std::string cycle_pattern = mixed_filament_cycle_pattern_from_weighted_recipe(
                mf.gradient_component_ids, mf.gradient_component_weights);
            if (!cycle_pattern.empty()) {
                // Cycle-mode invariant (component_a==1, component_b==2).
                mf.component_a    = 1;
                mf.component_b    = 2;
                mf.manual_pattern = cycle_pattern;
                mf.gradient_component_ids.clear();
                mf.gradient_component_weights.clear();
            }
        }
        mf.distribution_mode = mf.gradient_component_ids.empty()
            ? int(MixedFilament::Simple) : int(MixedFilament::LayerCycle);
        mf.enabled        = true;
        mf.deleted        = false;
        mf.custom         = true;
        mf.origin_auto    = false;
        // RATIO for 2-color, MATCH for 3-color, CYCLE for 4-color recipes.
        mf.ui_mode = mf.manual_pattern.empty()
            ? mixed_filament_ui_mode_from_component_count(component_count) : 1;
        mf.display_color  = mapping.matched_color.GetAsString(wxC2S_HTML_SYNTAX).ToStdString();

        result.mixed_filaments.push_back(std::move(mf));
    }
}

void apply_batch_match_to_model(const BatchMatchResult& result)
{
    if (!result.success || result.mappings.empty()) return;

    // Direct mapping: each mapping entry carries the model extruder IDs that
    // need remapping to the target_filament_id.  No color hex comparison needed.
    std::unordered_map<int, unsigned int> extruder_remap;
    for (const auto& mapping : result.mappings) {
        for (unsigned int src_eid : mapping.source_extruder_ids) {
            if (mapping.target_filament_id != src_eid)
                extruder_remap[static_cast<int>(src_eid)] = mapping.target_filament_id;
        }
    }
    if (extruder_remap.empty()) return;

    // Compute total filaments: physical + all mixed (including newly created).
    // Use project_config filament_colour — same source as Plater callback `colors`.
    PresetBundle* pb = wxGetApp().preset_bundle;
    if (!pb) return;
    ConfigOptionStrings* co = pb->project_config.option<ConfigOptionStrings>("filament_colour");
    if (!co || co->values.empty()) return;
    const size_t num_physical    = co->values.size();
    const size_t total_filaments = MIXED_FS.total_filaments(num_physical);

    // Build EnforcerBlockerStateMap: identity by default, remap where needed
    constexpr size_t MAX_EBT = static_cast<size_t>(EnforcerBlockerType::ExtruderMax);
    EnforcerBlockerStateMap state_map;
    for (size_t i = 0; i <= MAX_EBT; ++i)
        state_map[i] = static_cast<EnforcerBlockerType>(i);
    for (const auto& [eid, target] : extruder_remap) {
        if (eid <= static_cast<int>(MAX_EBT) && target <= static_cast<unsigned int>(MAX_EBT)) {
            state_map[static_cast<size_t>(eid)] = static_cast<EnforcerBlockerType>(target);
        } else if (target > static_cast<unsigned int>(MAX_EBT)) {
            BOOST_LOG_TRIVIAL(warning)
                << "apply_batch_match: cannot remap extruder " << eid
                << " -> " << target << " (target exceeds EnforcerBlockerType::ExtruderMax="
                << MAX_EBT << "), triangle-level remap skipped for this entry";
        }
    }

    // Apply remap at two levels independently:
    //   1) MMU-painted: triangle-level extruder data via remap_extruder_ids
    //      (only MODEL_PART volumes carry paint data)
    //   2) Config-level: volume/object config extruder assignment
    //      Applies to MODEL_PART AND PARAMETER_MODIFIER (modifier) volumes.
    //      A modifier keeps the colour the user picked in the object list; if
    //      that colour's extruder is remapped by the match (e.g. physical slot
    //      3 -> virtual mixed filament 7), the modifier must follow so its
    //      displayed/printed colour stays the same hue.  Previously the loop
    //      early-continued on non-MODEL_PART, dropping the modifier's colour
    //      (it then fell back to the object's extruder, which itself may have
    //      been remapped — surfacing as "colour reset to extruder 1").
    for (ModelObject* mo : wxGetApp().model().objects) {
        // Pre-read the object's effective extruder ONCE, before iterating volumes.
        // ModelVolume::extruder_id() falls back to the OBJECT config when a volume
        // has no own "extruder", and this loop rewrites that object config — so
        // calling extruder_id() again mid-loop would return the just-written value
        // for later inheriting volumes, making two volumes that share the same
        // source resolve different targets (order-dependent). Snapshotting the
        // original object extruder eliminates that hazard: every inheriting volume
        // (part or modifier) follows the same target, so their colours stay
        // consistent — which is the whole point of including modifiers here.
        const ConfigOption* obj_opt     = mo->config.option("extruder");
        const int           orig_obj_eid = (obj_opt ? obj_opt->getInt() : 0);
        auto                obj_it       = extruder_remap.find(orig_obj_eid);
        const bool          obj_remap    = (orig_obj_eid > 0 && obj_it != extruder_remap.end());
        // Remap the object-level filament independently of the volume loop.
        // Multi-part objects where EVERY volume owns its own extruder (e.g.
        // Creality 3mf exports) used to keep the parent row on its stale
        // filament: the object was only rewritten inside the "volume
        // inherits" branch below, which never runs when no volume inherits.
        // Write the object whenever its extruder is in the remap table so
        // the parent follows the match; inheriting volumes resolve through
        // the (already rewritten) object config.
        if (obj_remap) {
            mo->config.set_key_value("extruder", new ConfigOptionInt(static_cast<int>(obj_it->second)));
        } else if (orig_obj_eid <= 0) {
            // An absent/zero object extruder means "default", which the model
            // resolves as physical filament 1. A batch match can therefore map
            // source filament 1 to a mixed slot. The Color Mapping list also
            // contains unused palette slots, so write the object only when an
            // inheriting volume consumes that default. A MODEL_PART consumes it
            // through actual NONE triangles; a PARAMETER_MODIFIER has no paint
            // state and always consumes the object's inherited filament. A
            // fully-painted part without such a modifier must not gain a
            // misleading explicit object assignment.
            const auto default_it = extruder_remap.find(1);
            if (default_it != extruder_remap.end()) {
                for (const ModelVolume* mv : mo->volumes) {
                    const ModelVolumeType vt          = mv->type();
                    const bool            is_part     = (vt == ModelVolumeType::MODEL_PART);
                    const bool            is_modifier = (vt == ModelVolumeType::PARAMETER_MODIFIER);
                    if (!is_part && !is_modifier)
                        continue;

                    const ConfigOption* vol_opt = mv->config.option("extruder");
                    if (vol_opt && vol_opt->getInt() > 0)
                        continue; // owns a non-default filament

                    // Fork-only API has_facets_including_implicit_none; conservative stand-in.
#ifdef ORCA_MIXED_FILAMENT_MANAGER
                    const bool has_default_regions =
                        !is_part || mv->mmu_segmentation_facets.empty() ||
                        mv->mmu_segmentation_facets.has_facets_including_implicit_none(*mv);
#else
                    const bool has_default_regions =
                        !is_part || mv->mmu_segmentation_facets.empty();
#endif
                    if (!has_default_regions)
                        continue;

                    mo->config.set_key_value("extruder", new ConfigOptionInt(static_cast<int>(default_it->second)));
                    break;
                }
            }
        }

        for (ModelVolume* mv : mo->volumes) {
            const ModelVolumeType vt = mv->type();
            const bool is_part      = (vt == ModelVolumeType::MODEL_PART);
            const bool is_modifier  = (vt == ModelVolumeType::PARAMETER_MODIFIER);

            // Level 1: triangle-level MMU data (MODEL_PART only — modifiers
            // carry no paint data).
            if (is_part && !mv->mmu_segmentation_facets.empty()) {
#ifdef ORCA_MIXED_FILAMENT_MANAGER
                mv->remap_extruder_ids(total_filaments, state_map);
#endif
            }

            // Level 2: config-level extruder for parts and modifiers.
            if (!is_part && !is_modifier) continue;

            const ConfigOption* vol_opt = mv->config.option("extruder");
            if (vol_opt && vol_opt->getInt() > 0) {
                // Volume owns its extruder — remap it on the volume alone.
                auto it = extruder_remap.find(vol_opt->getInt());
                if (it != extruder_remap.end())
                    mv->config.set_key_value("extruder", new ConfigOptionInt(static_cast<int>(it->second)));
            }
            // Volumes without their own extruder inherit the object's extruder,
            // which was already remapped above — no per-volume action needed.
        }

        // Level 3: layer-object extruder (layer_config_ranges). A layer object
        // holds the user-assigned filament for a height range; remap it with
        // the same table used for volumes so it follows the match instead of
        // being stranded on a physical slot that cleanup deletes
        // (→ "layer filament >N reset to default").
        for (auto& lr : mo->layer_config_ranges) {
            ModelConfig&         lcfg = lr.second;
            const ConfigOption*  lopt = lcfg.option("extruder");
            if (!lopt) continue;
            const int old_eid = lopt->getInt();
            if (old_eid <= 0) continue;
            auto lit = extruder_remap.find(old_eid);
            if (lit == extruder_remap.end()) continue;
            lcfg.set_key_value("extruder", new ConfigOptionInt(static_cast<int>(lit->second)));
        }
    }

    BOOST_LOG_TRIVIAL(info)
        << "apply_batch_match: remapped " << extruder_remap.size()
        << " extruder IDs across all volumes (total_filaments=" << total_filaments << ")";
}

}} // namespace Slic3r::GUI
